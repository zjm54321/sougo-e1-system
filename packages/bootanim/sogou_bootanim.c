#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

enum {
    WIDTH = 320, HEIGHT = 320, FPS = 50, OUTRO = 38, FRAMES = 118,
    RAW_SIZE = WIDTH * HEIGHT * 2,
    IDLE_PERIOD_NS = 40000000, OUTRO_PERIOD_NS = 1000000000 / FPS,
    IDLE_REST_NS = 240000000,
};

struct screen {
    int fd;
    uint8_t *base;
    size_t size, stride, origin;
    unsigned bytes;
};

static uint32_t u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void wait_until(int64_t ns)
{
    struct timespec ts = { .tv_sec = ns / 1000000000, .tv_nsec = ns % 1000000000 };
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}

#ifndef BOOTANIM_HOST_TEST
static int open_fb(void)
{
    int64_t until = now_ns() + 3000000000LL;
    for (;;) {
        int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
        if (fd >= 0 || now_ns() >= until)
            return fd;
        wait_until(now_ns() + 10000000);
    }
}
#endif

static int map_screen(struct screen *s, const char *host_fb)
{
#ifdef BOOTANIM_HOST_TEST
    s->bytes = 4;
    s->stride = WIDTH * s->bytes;
    s->size = s->stride * HEIGHT;
    s->fd = open(host_fb, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (s->fd < 0 || ftruncate(s->fd, (off_t)s->size) < 0)
        return -1;
#else
    (void)host_fb;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo var;
    s->fd = open_fb();
    if (s->fd < 0 || ioctl(s->fd, FBIOGET_FSCREENINFO, &fix) < 0 ||
        ioctl(s->fd, FBIOGET_VSCREENINFO, &var) < 0)
        return -1;

    unsigned bpp = var.bits_per_pixel;
    if ((bpp != 16 && bpp != 32) || var.xres < WIDTH || var.yres < HEIGHT ||
        var.red.offset != (bpp == 16 ? 11u : 16u) ||
        var.green.offset != (bpp == 16 ? 5u : 8u) || var.blue.offset != 0 ||
        var.red.length != (bpp == 16 ? 5u : 8u) ||
        var.green.length != (bpp == 16 ? 6u : 8u) ||
        var.blue.length != (bpp == 16 ? 5u : 8u)) {
        errno = ENOTSUP;
        return -1;
    }
    s->bytes = bpp / 8;
    s->stride = fix.line_length;
    s->size = fix.smem_len ? fix.smem_len : s->stride * var.yres_virtual;
    size_t xoff = (size_t)var.xoffset * s->bytes;
    s->origin = (size_t)var.yoffset * s->stride + xoff;
    if (xoff + WIDTH * s->bytes > s->stride ||
        s->origin + (HEIGHT - 1) * s->stride + WIDTH * s->bytes > s->size) {
        errno = EINVAL;
        return -1;
    }
#endif
    s->base = mmap(NULL, s->size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, 0);
    return s->base == MAP_FAILED ? -1 : 0;
}

static void draw(const struct screen *s, const uint8_t *pixels)
{
    for (size_t y = 0; y < HEIGHT; ++y) {
        uint8_t *dst = s->base + s->origin + y * s->stride;
        const uint8_t *src = pixels + y * WIDTH * 2;
        if (s->bytes == 2) {
            memcpy(dst, src, WIDTH * 2);
        } else {
            for (size_t x = 0; x < WIDTH; ++x) {
                unsigned p = src[2 * x] | ((unsigned)src[2 * x + 1] << 8);
                unsigned r = p >> 11, g = (p >> 5) & 63, b = p & 31;
                dst[4 * x] = (uint8_t)((b << 3) | (b >> 2));
                dst[4 * x + 1] = (uint8_t)((g << 2) | (g >> 4));
                dst[4 * x + 2] = (uint8_t)((r << 3) | (r >> 2));
                dst[4 * x + 3] = 255;
            }
        }
    }
}

static int play(FILE *sba, const struct screen *s, const char *ready)
{
    uint8_t hdr[16], len[4];
    if (fread(hdr, 1, sizeof(hdr), sba) != sizeof(hdr) ||
        memcmp(hdr, "SBA1", 4) || u32le(hdr + 4) != (WIDTH | (HEIGHT << 16)) ||
        u32le(hdr + 8) != FPS || u32le(hdr + 12) != FRAMES) {
        fprintf(stderr, "invalid SBA1 header (expected 320x320, 50 fps, 118 frames)\n");
        return -1;
    }

    uLong zcap = compressBound(RAW_SIZE);
    uint8_t *compressed = malloc(zcap), *pixels = malloc(RAW_SIZE);
    unsigned frame = 0;
    int rc = -1;
    int64_t next = 0, timeout = 0;
    int finish_beat = 0, resting = 0;
    if (!compressed || !pixels) {
        perror("allocate SBA1 frame buffers");
        goto out;
    }
    for (;;) {
        if (fread(len, 1, sizeof(len), sba) != sizeof(len))
            break;
        uint32_t zlen = u32le(len);
        uLongf raw_len = RAW_SIZE;
        if (!zlen || zlen > zcap || fread(compressed, 1, zlen, sba) != zlen ||
            uncompress(pixels, &raw_len, compressed, zlen) != Z_OK || raw_len != RAW_SIZE)
            break;

        if (next)
            wait_until(next);
        draw(s, pixels);
#ifdef BOOTANIM_HOST_TEST
        printf("%u %lld\n", frame, (long long)now_ns());
        fflush(stdout);
#endif
        int64_t now = now_ns();
        if (!timeout)
            timeout = now + 12000000000LL;
        int64_t period = frame < OUTRO ? IDLE_PERIOD_NS : OUTRO_PERIOD_NS;
        /* Hold the identical f000 resting pose between complete two-beat loops. */
        if (resting) { period += IDLE_REST_NS; resting = 0; }
        next = next && now - next < period ? next + period : now + period;
        if (frame < OUTRO && (now >= timeout || access(ready, F_OK) == 0))
            finish_beat = 1;
        if (++frame == FRAMES) {
            wait_until(next);
            rc = 0;
            goto out;
        }
        if (frame == OUTRO && !finish_beat) {
            /* Frame 37 is pixel-identical to frame 0; rest on f000 after wrapping. */
            if (now_ns() < timeout && access(ready, F_OK) != 0) {
                if (fseek(sba, (long)sizeof(hdr), SEEK_SET) != 0)
                    break;
                frame = 0;
                resting = 1;
            }
        }
    }
    fprintf(stderr, "could not read SBA1 frame %u\n", frame);
out:
    free(pixels);
    free(compressed);
    return rc;
}

int main(int argc, char **argv)
{
    const char *ready = "/run/sogou/ui-ready", *done = "/run/sogou/bootanim.done";
    const char *host_fb = NULL;
#ifdef BOOTANIM_HOST_TEST
    if (argc != 5) {
        fprintf(stderr, "usage: %s FILE.sba UI_READY BOOTANIM_DONE HOST_FB\n", argv[0]);
        return 2;
    }
    ready = argv[2];
    done = argv[3];
    host_fb = argv[4];
#else
    const char *active = "/run/sogou/bootanim.active";
    const char *lock_path = "/run/sogou/bootanim.lock";
    if (argc != 2) {
        fprintf(stderr, "usage: %s FILE.sba\n", argv[0]);
        return 2;
    }
    /* Publish ownership before opening either the animation or the framebuffer. */
    if (mkdir("/run/sogou", 0755) < 0 && errno != EEXIST) {
        perror("/run/sogou");
        return 1;
    }
    int lock_fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX) < 0) {
        perror(lock_path);
        if (lock_fd >= 0) close(lock_fd);
        return 1;
    }
    if (unlink(done) < 0 && errno != ENOENT) {
        perror(done);
        close(lock_fd);
        return 1;
    }
    int active_fd = open(active, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (active_fd < 0) {
        perror(active);
        close(lock_fd);
        return 1;
    }
    close(active_fd);
#endif
    struct screen s = { .fd = -1, .base = MAP_FAILED };
    int status = 1;
    FILE *sba = fopen(argv[1], "rb");
    if (!sba) {
        perror(argv[1]);
        goto out;
    }
    if (map_screen(&s, host_fb) < 0) {
        perror(host_fb ? host_fb : "/dev/fb0");
        goto out;
    }
#ifndef BOOTANIM_HOST_TEST
    /* Stop fbcon from repainting while ownership transfers to SystemUI. */
    int tty = open("/dev/tty0", O_RDWR | O_CLOEXEC | O_NOCTTY);
    if (tty >= 0) {
        if (ioctl(tty, KDSETMODE, KD_GRAPHICS) < 0)
            perror("KD_GRAPHICS");
        close(tty);
    }
#endif
    if (play(sba, &s, ready) == 0)
        status = 0;
out:
    if (s.base != MAP_FAILED)
        munmap(s.base, s.size);
    if (s.fd >= 0)
        close(s.fd);
    if (sba)
        fclose(sba);
    if (status == 0) {
        int marker = open(done, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
        if (marker < 0) {
            perror(done);
            status = 1;
        } else {
            close(marker);
        }
    }
#ifndef BOOTANIM_HOST_TEST
    unlink(active);
    close(lock_fd);
#endif
    return status;
}
