#include "boot_anim.h"
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int64_t monotonic_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static void sleep_until_ns(int64_t target_ns)
{
    int64_t now = monotonic_ns();
    if(target_ns <= now) return;
    int64_t diff = target_ns - now;
    struct timespec req = {
        .tv_sec = (time_t)(diff / 1000000000LL),
        .tv_nsec = (long)(diff % 1000000000LL)
    };
    nanosleep(&req, NULL);
}

static void blit_rgb565_to_fb(uint8_t *fb_mem, const struct fb_fix_screeninfo *finfo,
                              const struct fb_var_screeninfo *vinfo,
                              const uint16_t *rgb565, uint16_t w, uint16_t h)
{
    uint32_t copy_w = w < vinfo->xres ? w : vinfo->xres;
    uint32_t copy_h = h < vinfo->yres ? h : vinfo->yres;
    uint32_t bpp = vinfo->bits_per_pixel;
    uint32_t xoff = vinfo->xoffset;
    uint32_t yoff = vinfo->yoffset;

    if(bpp == 16) {
        for(uint32_t y = 0; y < copy_h; y++) {
            uint8_t *dst = fb_mem + (size_t)(y + yoff) * finfo->line_length + (size_t)xoff * 2u;
            memcpy(dst, rgb565 + (size_t)y * w, (size_t)copy_w * 2u);
        }
    } else if(bpp == 32) {
        for(uint32_t y = 0; y < copy_h; y++) {
            uint32_t *dst = (uint32_t *)(void *)(fb_mem + (size_t)(y + yoff) * finfo->line_length + (size_t)xoff * 4u);
            const uint16_t *src = rgb565 + (size_t)y * w;
            for(uint32_t x = 0; x < copy_w; x++) {
                uint16_t px = src[x];
                uint32_t r = ((px >> 11) & 0x1Fu);
                uint32_t g = ((px >> 5) & 0x3Fu);
                uint32_t b = (px & 0x1Fu);
                r = (r << 3) | (r >> 2);
                g = (g << 2) | (g >> 4);
                b = (b << 3) | (b >> 2);
                dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
}

bool boot_anim_play_fb0(const char *sba_path)
{
    const char *path = sba_path;
    if(!path || access(path, R_OK) != 0) {
        if(access("/opt/sogou/boot_anim.sba", R_OK) == 0) path = "/opt/sogou/boot_anim.sba";
        else if(access("/opt/sogou/assets/boot_anim.sba", R_OK) == 0) path = "/opt/sogou/assets/boot_anim.sba";
        else return false;
    }

    FILE *f = fopen(path, "rb");
    if(!f) return false;

    uint8_t hdr[16];
    if(fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || memcmp(hdr, "SBA1", 4) != 0) {
        fclose(f);
        return false;
    }

    uint16_t w = rd_u16le(hdr + 4);
    uint16_t h = rd_u16le(hdr + 6);
    uint32_t fps = rd_u32le(hdr + 8);
    uint32_t nframes = rd_u32le(hdr + 12);
    if(w == 0 || h == 0 || w > 640 || h > 640 || fps == 0 || fps > 120 || nframes == 0 || nframes > 2000) {
        fclose(f);
        return false;
    }

    int fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if(fb_fd < 0) {
        fclose(f);
        return false;
    }

    struct fb_fix_screeninfo finfo;
    struct fb_var_screeninfo vinfo;
    if(ioctl(fb_fd, FBIOGET_FSCREENINFO, &finfo) < 0 ||
       ioctl(fb_fd, FBIOGET_VSCREENINFO, &vinfo) < 0 ||
       (vinfo.bits_per_pixel != 16 && vinfo.bits_per_pixel != 32)) {
        close(fb_fd);
        fclose(f);
        return false;
    }

    size_t fb_size = finfo.smem_len ? (size_t)finfo.smem_len
                                    : (size_t)finfo.line_length * (size_t)vinfo.yres_virtual;
    uint8_t *fb_mem = mmap(NULL, fb_size, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
    if(fb_mem == MAP_FAILED) {
        close(fb_fd);
        fclose(f);
        return false;
    }

    size_t raw_size = (size_t)w * (size_t)h * 2u;
    uint16_t *frame_buf = malloc(raw_size);
    uint8_t *zbuf = NULL;
    size_t zcap = 0;
    if(!frame_buf) {
        munmap(fb_mem, fb_size);
        close(fb_fd);
        fclose(f);
        return false;
    }

    int64_t period_ns = 1000000000LL / (int64_t)fps;
    int64_t next_frame_ns = monotonic_ns();
    bool played = false;

    for(uint32_t i = 0; i < nframes; i++) {
        uint8_t len_raw[4];
        if(fread(len_raw, 1, 4, f) != 4) break;
        uint32_t zlen = rd_u32le(len_raw);
        if(zlen == 0 || zlen > 1024u * 1024u) break;

        if(zlen > zcap) {
            uint8_t *nb = realloc(zbuf, zlen);
            if(!nb) break;
            zbuf = nb;
            zcap = zlen;
        }
        if(fread(zbuf, 1, zlen, f) != zlen) break;

        uLongf dest_len = (uLongf)raw_size;
        if(uncompress((Bytef *)frame_buf, &dest_len, zbuf, (uLong)zlen) != Z_OK ||
           dest_len != (uLongf)raw_size) {
            break;
        }

        if(i > 0) sleep_until_ns(next_frame_ns);
        blit_rgb565_to_fb(fb_mem, &finfo, &vinfo, frame_buf, w, h);
        next_frame_ns += period_ns;
        played = true;
    }

    free(zbuf);
    free(frame_buf);
    munmap(fb_mem, fb_size);
    close(fb_fd);
    fclose(f);
    return played;
}
