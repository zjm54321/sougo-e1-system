/* Sogou E1 minimal-mode init and raw PCM recorder. SPDX-License-Identifier: MIT */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <inttypes.h>
#include <linux/fb.h>
#include <linux/i2c-dev.h>
#include <linux/input.h>
#include <linux/reboot.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>
#include "pixel_cjk.h"

enum { WIDTH = 320, HEIGHT = 320, RATE = 48000, CHANNELS = 8, FRAME = CHANNELS * 3,
       MAX_PERIOD = 2400, WAV_HEADER = 44, MAX_KEYS = 8 };
enum { SCREEN_MS = 3000, IDLE_MS = 5000, DOUBLE_MS = 400, HOLD_MS = 1500,
       WAKE_FILTER_MS = 700, METER_MS = 125 };
#define NEVER UINT64_MAX
#define DATA "/data"
#define RECORDINGS DATA "/recordings"
#ifndef LED
#define LED "/sys/class/leds/key_led"
#endif
#ifndef SYS_ROOT
#define SYS_ROOT "/sys"
#endif
#ifndef DEV_ROOT
#define DEV_ROOT "/dev"
#endif
#ifndef FW_ENV_CONFIG
#define FW_ENV_CONFIG "/tmp/fw_env.config"
#endif
#ifndef FW_SETENV
#define FW_SETENV "/usr/bin/fw_setenv"
#endif
#define KEY_LED_PAUSE_PATTERN "255 120 255 0 0 120 0 0 255 120 255 0 0 650 0 0\n"
#define PCM "/dev/snd/pcmC1D0c" /* hw:1,0 capture */

typedef enum { IDLE, RECORDING, PAUSED } State;
typedef enum { NOTHING, PLAY, MARK, STOP, SUSPEND, NORMAL, POWER_OFF } Action;
typedef enum {
    LED_UNKNOWN = -1,
    LED_OFF = 0,
    LED_REC = 1,
    LED_PAUSE_PAT = 2,
    LED_PAUSE_SW_ON = 3,
    LED_PAUSE_SW_OFF = 4,
} LedMode;

typedef struct {
    uint64_t screen_end, idle_end, power_down, last_short, ignore_until;
    bool screen, menu, held, long_handled, second;
} Controls;

typedef struct {
    int fd, dir;
    char name[32], marks_name[48];
    uint64_t bytes, *marks;
    unsigned count, capacity;
} Recorder;

typedef struct {
    int fd;
    bool packed;
    unsigned period;
} Capture;

typedef struct {
    int fd, brightness;
    char backlight[300];
    unsigned char *map;
    size_t size, stride, start;
    struct fb_var_screeninfo var;
    bool lit;
} Display;

typedef struct {
    Controls control;
    Recorder rec;
    Capture pcm;
    Display fb;
    State state;
    int keys[MAX_KEYS], nkeys, rumble, effect;
    LedMode led_mode;
    bool led_pattern_failed;
    bool data_mounted, dirty, codec_ready, error, saved;
    uint64_t pause_at, draw_at, info_at;
    unsigned peak;
    int battery;
    uint64_t storage;
#ifdef SOGOU_HOST_TEST
    bool simulated;
    unsigned suspends;
#endif
} App;

static uint64_t ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (unsigned long)t.tv_nsec / 1000000;
}

static void nap_ms(unsigned ms)
{
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000};
    while (nanosleep(&t, &t) < 0 && errno == EINTR) {}
}

static bool write_all(int fd, const void *buffer, size_t len, size_t *written)
{
    const unsigned char *p = buffer;
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, p + done, len - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n == 0) errno = EIO;
            break;
        }
        done += (size_t)n;
    }
    if (written) *written = done;
    return done == len;
}

static bool write_sys(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t len = strlen(value);
    ssize_t n;
    do { n = write(fd, value, len); } while (n < 0 && errno == EINTR);
    int err = n < 0 ? errno : EIO;
    close(fd);
    if (n == (ssize_t)len) return true;
    errno = err;
    return false;
}

static void optional_sys(const char *path, const char *value)
{
    if (!write_sys(path, value) && errno != ENOENT) perror(path);
}

static int read_int(const char *path, int fallback)
{
    FILE *fp = fopen(path, "r");
    if (!fp) return fallback;
    int value;
    int n = fscanf(fp, "%d", &value);
    fclose(fp);
    return n == 1 ? value : fallback;
}

static bool i2c_regs(const char *bus, int addr, const unsigned char regs[][2], size_t count)
{
    int fd = open(bus, O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = ioctl(fd, I2C_SLAVE_FORCE, addr) == 0;
    for (size_t i = 0; ok && i < count; ++i) {
        ssize_t n = write(fd, regs[i], 2);
        if (n != 2) {
            if (n >= 0) errno = EIO;
            ok = false;
        }
    }
    int err = errno;
    close(fd);
    errno = err;
    return ok;
}

static bool ac107_config(void)
{
    /* Same 48 kHz PDM register sequence as packages/dsp/sogou_audio_dsp.c. */
    static const unsigned char regs[][2] = {
        {0x13, 0xa0}, {0x60, 0x08}, {0x20, 0xa9}, {0x30, 0x15}, {0x36, 0x61},
        {0x59, 0x01}, {0x61, 0x07}, {0xa4, 0x40}, {0xa9, 0x40},
    };
    if (!i2c_regs("/dev/i2c-1", 0x36, regs, sizeof regs / sizeof regs[0])) {
        perror("AC107 i2c-1 0x36");
        return false;
    }
    nap_ms(20);
    return true;
}

static void peripherals_off(void)
{
    optional_sys("/sys/bus/platform/drivers/dwmmc_rockchip/unbind", "ff4a0000.mmc");
    optional_sys("/sys/bus/platform/drivers/dw-apb-uart/unbind", "ff0e0000.serial");
    optional_sys("/sys/bus/platform/drivers/dwc2/unbind", "ff400000.usb");
    optional_sys("/sys/bus/i2c/drivers/st1232_ts/unbind", "2-0055");
    optional_sys("/sys/class/leds/red/trigger", "none\n");
    optional_sys("/sys/class/leds/green/trigger", "none\n");
    optional_sys("/sys/class/leds/blue/trigger", "none\n");
    optional_sys("/sys/class/leds/red/brightness", "0\n");
    optional_sys("/sys/class/leds/green/brightness", "0\n");
    optional_sys("/sys/class/leds/blue/brightness", "0\n");
    static const unsigned char shutdown[][2] = {{0x01, 0x00}};
    if (!i2c_regs("/dev/i2c-2", 0x45, shutdown, 1) && errno != ENOENT)
        perror("AW2015 shutdown");
    optional_sys("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "powersave\n");
    optional_sys("/sys/power/mem_sleep", "deep\n");
}

static bool mmc_part_device(const char *sys, const char *dev, const char *partname,
                            char *source, size_t size)
{
    char pattern[512];
    snprintf(pattern, sizeof pattern, "%s/block/mmcblk*/mmcblk*p*/uevent", sys);
    glob_t partitions = {0};
    bool found = false;
    if (glob(pattern, 0, NULL, &partitions) == 0) {
        for (size_t i = 0; i < partitions.gl_pathc && !found; ++i) {
            FILE *fp = fopen(partitions.gl_pathv[i], "r");
            if (!fp) continue;
            char line[256], name[128] = "";
            bool match = false;
            while (fgets(line, sizeof line, fp)) {
                if (!strncmp(line, "PARTNAME=", 9)) {
                    line[strcspn(line, "\r\n")] = '\0';
                    match = !strcmp(line + 9, partname);
                }
                if (!strncmp(line, "DEVNAME=", 8))
                    sscanf(line + 8, "%127s", name);
            }
            fclose(fp);
            if (match && name[0]) {
                snprintf(source, size, "%s/%s", dev, name);
                found = true;
            }
        }
    }
    globfree(&partitions);
    return found;
}

static bool data_device(const char *sys, const char *dev, char *source, size_t size)
{
    snprintf(source, size, "%s/disk/by-partlabel/data", dev);
    if (access(source, F_OK) == 0) return true;
    return mmc_part_device(sys, dev, "data", source, size);
}

static const char *find_mmc_part(const char *partname)
{
    static char source[512];
    if (mmc_part_device(SYS_ROOT, DEV_ROOT, partname, source, sizeof source))
        return source;
    if (!strcmp(partname, "uboot_env")) {
        for (unsigned i = 0; i < 2; ++i) {
            snprintf(source, sizeof source, DEV_ROOT "/mmcblk%up4", i);
            if (access(source, F_OK) == 0) return source;
        }
    }
    return NULL;
}

static bool mount_data(void)
{
    uint64_t deadline = ms_now() + 2000;
    for (;;) {
        char source[512];
        if (data_device("/sys", "/dev", source, sizeof source)) {
            if (mount(source, DATA, "ext4", MS_NOATIME | MS_NODEV | MS_NOSUID, NULL) == 0)
                return true;
            if (errno != ENOENT && errno != ENXIO && errno != ENODEV) return false;
        } else {
            const char *fallback[] = {"/dev/mmcblk0p12", "/dev/mmcblk1p12", "/dev/mmcblk2p12"};
            for (size_t i = 0; i < sizeof fallback / sizeof fallback[0]; ++i)
                if (mount(fallback[i], DATA, "ext4", MS_NOATIME | MS_NODEV | MS_NOSUID, NULL) == 0)
                    return true;
        }
        if (ms_now() >= deadline) return false;
        nap_ms(50);
    }
}

static void mount_init(App *a)
{
    const struct { const char *path, *type; } mounts[] = {
        {"/proc", "proc"}, {"/sys", "sysfs"}, {"/dev", "devtmpfs"}, {"/run", "tmpfs"},
        {"/tmp", "tmpfs"},
    };
    for (size_t i = 0; i < sizeof mounts / sizeof mounts[0]; ++i) {
        if (mkdir(mounts[i].path, 0755) < 0 && errno != EEXIST) perror(mounts[i].path);
        if (mount(mounts[i].type, mounts[i].path, mounts[i].type, MS_NOSUID, NULL) < 0 &&
            errno != EBUSY) perror(mounts[i].path);
    }
    if (chmod("/tmp", 01777) < 0) perror("/tmp permissions");
    /* Debian's /var/lock points here; fw_setenv uses its environment lock. */
    if (mkdir("/run/lock", 0755) < 0 && errno != EEXIST) perror("/run/lock");
    if (mkdir(DATA, 0755) < 0 && errno != EEXIST) {
        perror(DATA);
        return;
    }
    a->data_mounted = mount_data();
    if (!a->data_mounted) {
        perror("mount " DATA);
        return;
    }
    if (mkdir(RECORDINGS, 0755) < 0 && errno != EEXIST) {
        perror(RECORDINGS);
        return;
    }
    a->rec.dir = open(RECORDINGS, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (a->rec.dir < 0) perror(RECORDINGS);
}

static void putle(unsigned char *p, uint32_t n, unsigned width)
{
    for (unsigned i = 0; i < width; ++i) p[i] = (unsigned char)(n >> (8 * i));
}

static bool wav_header(Recorder *r)
{
    unsigned char h[WAV_HEADER] = {0};
    memcpy(h, "RIFF", 4);
    putle(h + 4, (uint32_t)r->bytes + WAV_HEADER - 8, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    putle(h + 16, 16, 4);
    putle(h + 20, 1, 2); /* integer PCM; channels in hardware capture order */
    putle(h + 22, CHANNELS, 2);
    putle(h + 24, RATE, 4);
    putle(h + 28, RATE * FRAME, 4);
    putle(h + 32, FRAME, 2);
    putle(h + 34, 24, 2);
    memcpy(h + 36, "data", 4);
    putle(h + 40, (uint32_t)r->bytes, 4);
    return lseek(r->fd, 0, SEEK_SET) == 0 && write_all(r->fd, h, sizeof h, NULL);
}

static bool rec_begin(Recorder *r, time_t now)
{
    struct tm local;
    if (!localtime_r(&now, &local) ||
        !strftime(r->name, sizeof r->name, "MIN_%Y%m%d_%H%M%S.wav", &local)) return false;
    snprintf(r->marks_name, sizeof r->marks_name, "%s.marks.json", r->name);
    r->fd = openat(r->dir, r->name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (r->fd < 0) return false;
    r->bytes = 0;
    r->count = 0;
    if (wav_header(r)) return true;
    int err = errno;
    close(r->fd);
    r->fd = -1;
    unlinkat(r->dir, r->name, 0);
    errno = err;
    return false;
}

static bool rec_write(Recorder *r, const unsigned char *bytes, unsigned frames)
{
    size_t len = (size_t)frames * FRAME, written;
    if (r->bytes + len > UINT32_MAX - (WAV_HEADER - 8)) {
        errno = EFBIG;
        return false;
    }
    bool ok = write_all(r->fd, bytes, len, &written);
    r->bytes += written / FRAME * FRAME;
    return ok;
}

static uint64_t elapsed_ms(const Recorder *r)
{
    return r->bytes / FRAME * 1000 / RATE;
}

static bool rec_mark(Recorder *r)
{
    if (r->count == r->capacity) {
        unsigned cap = r->capacity ? r->capacity * 2 : 8;
        uint64_t *marks = realloc(r->marks, (size_t)cap * sizeof *marks);
        if (!marks) return false;
        r->marks = marks;
        r->capacity = cap;
    }
    char tmp[56];
    snprintf(tmp, sizeof tmp, "%s.tmp", r->marks_name);
    int fd = openat(r->dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    FILE *fp = fdopen(fd, "w");
    bool ok = fp != NULL;
    r->marks[r->count] = elapsed_ms(r);
    if (fp) {
        ok = fputc('[', fp) != EOF;
        for (unsigned i = 0; ok && i <= r->count; ++i)
            ok = fprintf(fp, "%s{\"id\":%u,\"ms\":%" PRIu64 "}", i ? "," : "", i + 1,
                         r->marks[i]) >= 0;
        if (fputs("]\n", fp) == EOF || ferror(fp)) ok = false;
        if (fclose(fp) != 0) ok = false;
    } else {
        close(fd);
    }
    if (ok && renameat(r->dir, tmp, r->dir, r->marks_name) == 0) {
        ++r->count;
        return true;
    }
    int err = errno;
    unlinkat(r->dir, tmp, 0);
    errno = err;
    return false;
}

static bool rec_finish(Recorder *r)
{
    if (r->fd < 0) return true;
    bool ok = true;
    /* If a failed write added a partial frame, exclude it from the file. */
    if (ftruncate(r->fd, (off_t)(WAV_HEADER + r->bytes)) || !wav_header(r)) ok = false;
    if (fsync(r->fd) != 0) ok = false;
    if (close(r->fd) != 0) ok = false;
    r->fd = -1;
    if (r->count) {
        int fd = openat(r->dir, r->marks_name, O_RDWR | O_CLOEXEC);
        if (fd < 0) ok = false;
        else {
            if (fsync(fd) != 0) ok = false;
            if (close(fd) != 0) ok = false;
        }
    }
    if (fsync(r->dir) != 0) ok = false;
    return ok;
}

static void pcm_mask(struct snd_pcm_hw_params *p, unsigned var, unsigned value)
{
    struct snd_mask *m = &p->masks[var - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m, 0, sizeof *m);
    m->bits[value / 32] = 1u << (value % 32);
}

static struct snd_interval *pcm_interval(struct snd_pcm_hw_params *p, unsigned var)
{
    return &p->intervals[var - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
}

static bool pcm_config(Capture *pcm, bool packed)
{
    struct snd_pcm_hw_params p = {.rmask = UINT32_MAX, .flags = SNDRV_PCM_HW_PARAMS_NORESAMPLE};
    memset(p.masks, 0xff, sizeof p.masks);
    for (unsigned i = 0; i < sizeof p.intervals / sizeof p.intervals[0]; ++i)
        p.intervals[i].max = UINT32_MAX;
    pcm_mask(&p, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    pcm_mask(&p, SNDRV_PCM_HW_PARAM_FORMAT, packed ? SNDRV_PCM_FORMAT_S24_3LE
                                                  : SNDRV_PCM_FORMAT_S32_LE);
    pcm_mask(&p, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    *pcm_interval(&p, SNDRV_PCM_HW_PARAM_CHANNELS) = (struct snd_interval){CHANNELS, CHANNELS, .integer = 1};
    *pcm_interval(&p, SNDRV_PCM_HW_PARAM_RATE) = (struct snd_interval){RATE, RATE, .integer = 1};
    *pcm_interval(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE) = (struct snd_interval){480, MAX_PERIOD, .integer = 1};
    *pcm_interval(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE) = (struct snd_interval){1440, 8192, .integer = 1};
    if (ioctl(pcm->fd, SNDRV_PCM_IOCTL_HW_PARAMS, &p) < 0) return false;
    pcm->packed = packed;
    pcm->period = pcm_interval(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min;
    snd_pcm_uframes_t buffer = pcm_interval(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
    struct snd_pcm_sw_params sw = {
        .period_step = 1, .avail_min = pcm->period, .xfer_align = 1,
        .start_threshold = 1, .stop_threshold = buffer, .boundary = buffer,
    };
    while (sw.boundary <= (unsigned long)(INT64_MAX / 2) - buffer) sw.boundary *= 2;
    return ioctl(pcm->fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) == 0 &&
           ioctl(pcm->fd, SNDRV_PCM_IOCTL_PREPARE) == 0;
}

static void pcm_close(Capture *pcm)
{
    if (pcm->fd < 0) return;
    ioctl(pcm->fd, SNDRV_PCM_IOCTL_DROP);
    close(pcm->fd);
    pcm->fd = -1;
}

static bool pcm_open(Capture *pcm)
{
    pcm->fd = open(PCM, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (pcm->fd < 0) return false;
    if (pcm_config(pcm, true)) return true;
    ioctl(pcm->fd, SNDRV_PCM_IOCTL_HW_FREE);
    if (pcm_config(pcm, false)) return true;
    int err = errno;
    pcm_close(pcm);
    errno = err;
    return false;
}

static void pack_s32(unsigned char *dst, const unsigned char *src, unsigned frames)
{
    /* RK3308 S32_LE: keep the high 24 bits, in the original channel order. */
    for (size_t i = 0; i < (size_t)frames * CHANNELS; ++i) {
        dst[i * 3] = src[i * 4 + 1];
        dst[i * 3 + 1] = src[i * 4 + 2];
        dst[i * 3 + 2] = src[i * 4 + 3];
    }
}

static unsigned pcm_peak(const unsigned char *data, unsigned frames)
{
    unsigned peak = 0;
    for (size_t i = 0; i < (size_t)frames * FRAME; i += 3) {
        unsigned x = data[i + 1] | (unsigned)data[i + 2] << 8;
        unsigned mag = (x & 0x8000) ? 0x10000 - x : x;
        if (mag > peak) peak = mag;
    }
    return peak;
}

static bool pcm_save(App *a)
{
    unsigned char capture[MAX_PERIOD * CHANNELS * 4], packed[MAX_PERIOD * FRAME];
    struct snd_xferi x = {.buf = capture, .frames = a->pcm.period};
    if (ioctl(a->pcm.fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x) < 0) {
        if (errno == EAGAIN || errno == EINTR) return true;
        perror("raw ALSA read");
        return false;
    }
    if (x.result <= 0) return x.result == 0;
    unsigned frames = (unsigned)x.result;
    const unsigned char *data = capture;
    if (!a->pcm.packed) {
        pack_s32(packed, capture, frames);
        data = packed;
    }
    if (a->control.screen && !a->control.menu) {
        unsigned level = pcm_peak(data, frames);
        if (level > a->peak) a->peak = level;
    }
    if (rec_write(&a->rec, data, frames)) return true;
    perror("raw WAV write");
    return false;
}

static void screen_on(Controls *c, uint64_t now)
{
    c->screen = true;
    c->screen_end = now + SCREEN_MS;
}

static void show_menu(Controls *c, uint64_t now)
{
    c->menu = true;
    c->long_handled = true;
    c->last_short = NEVER;
    screen_on(c, now);
}

static void controls_init(Controls *c, uint64_t now)
{
    *c = (Controls){.idle_end = now + IDLE_MS, .last_short = NEVER};
    screen_on(c, now);
}

static Action key_event(Controls *c, State state, unsigned key, int value, uint64_t now)
{
    if (now < c->ignore_until || (value != 0 && value != 1)) return NOTHING;
    if (key == KEY_POWER) {
        if (value == 1 && !c->held) {
            c->held = true;
            c->long_handled = false;
            c->power_down = now;
            c->second = c->last_short != NEVER && now - c->last_short <= DOUBLE_MS;
            c->idle_end = now + IDLE_MS;
        } else if (value == 0 && c->held) {
            c->held = false;
            c->idle_end = now + IDLE_MS;
            if (c->long_handled) return NOTHING;
            if (now - c->power_down >= HOLD_MS) {
                show_menu(c, now);
                return NOTHING;
            }
            if (c->menu) {
                c->menu = false;
                c->last_short = NEVER;
                screen_on(c, now);
            } else if (c->second && state != RECORDING) {
                return SUSPEND;
            } else {
                if (c->screen) c->screen = false;
                else screen_on(c, now);
                c->last_short = c->second ? NEVER : now;
            }
        }
        return NOTHING;
    }
    if (value != 1) return NOTHING;
    c->idle_end = now + IDLE_MS;
    c->last_short = NEVER;
    if (c->menu) {
        if (key == KEY_VOLUMEUP) return NORMAL;
        if (key == KEY_VOLUMEDOWN) return POWER_OFF;
        return NOTHING;
    }
    if (key == KEY_PLAY) return PLAY;
    if (key == KEY_MODE && state != IDLE) return MARK;
    if (key == KEY_MICMUTE && state != IDLE) return STOP;
    return NOTHING;
}

static Action controls_tick(Controls *c, State state, uint64_t now)
{
    if (c->held && !c->long_handled && now >= c->power_down + HOLD_MS)
        show_menu(c, now);
    if (c->screen && now >= c->screen_end) c->screen = c->menu = false;
    if (state != RECORDING && !c->held && now >= c->idle_end) return SUSPEND;
    return NOTHING;
}

static void controls_resume(Controls *c, uint64_t now)
{
    *c = (Controls){.idle_end = now + IDLE_MS, .last_short = NEVER,
                    .ignore_until = now + WAKE_FILTER_MS};
}

typedef uint32_t Canvas[HEIGHT][WIDTH];
static Canvas pixels;
enum {
    COL_BG          = 0x000000,
    COL_WHITE       = 0xf2f4f8,
    COL_SILVER      = 0x94a0b2,
    COL_HINT        = 0x687385,
    COL_DIM         = 0x464e5c,
    COL_RULE        = 0x242a34,
    COL_TRACK       = 0x1a2029,
    COL_TRACK_DOT   = 0x2a3342,
    COL_CYAN        = 0x60a5fa,
    COL_CYAN_BG     = 0x0d1b2d,
    COL_RED         = 0xff3b30,
    COL_RED_BG      = 0x2f0b0a,
    COL_AMBER       = 0xffb020,
    COL_AMBER_BG    = 0x2f2006,
    COL_GREEN       = 0x34d399,
    COL_GREEN_BG    = 0x092b20,
};

static void rect(int x, int y, int w, int h, uint32_t color)
{
    for (int j = y; j < y + h && j < HEIGHT; ++j)
        for (int i = x; i < x + w && i < WIDTH; ++i)
            if (i >= 0 && j >= 0) pixels[j][i] = color;
}

static void chamfer_box(int x, int y, int w, int h, uint32_t fill, uint32_t border)
{
    if (w < 4 || h < 4) return;
    rect(x + 1, y + 1, w - 2, h - 2, fill);
    rect(x + 1, y, w - 2, 1, border);
    rect(x + 1, y + h - 1, w - 2, 1, border);
    rect(x, y + 1, 1, h - 2, border);
    rect(x + w - 1, y + 1, 1, h - 2, border);
}

static void dashed_rule(int x, int y, int w, uint32_t color)
{
    for (int i = 0; i < w; i += 4)
        rect(x + i, y, (i + 2 <= w) ? 2 : (w - i), 1, color);
}

static uint32_t utf8_next(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    if (!*p) return 0;
    if (*p < 0x80) { *s += 1; return *p; }
    if ((*p & 0xe0) == 0xc0 && p[1]) {
        uint32_t cp = ((uint32_t)(p[0] & 0x1f) << 6) | (uint32_t)(p[1] & 0x3f);
        *s += 2;
        return cp;
    }
    if ((*p & 0xf0) == 0xe0 && p[1] && p[2]) {
        uint32_t cp = ((uint32_t)(p[0] & 0x0f) << 12) |
                      ((uint32_t)(p[1] & 0x3f) << 6) | (uint32_t)(p[2] & 0x3f);
        *s += 3;
        return cp;
    }
    if ((*p & 0xf8) == 0xf0 && p[1] && p[2] && p[3]) {
        uint32_t cp = ((uint32_t)(p[0] & 0x07) << 18) |
                      ((uint32_t)(p[1] & 0x3f) << 12) |
                      ((uint32_t)(p[2] & 0x3f) << 6) | (uint32_t)(p[3] & 0x3f);
        *s += 4;
        return cp;
    }
    *s += 1;
    return '?';
}

static const PixelAscii16 *find_ascii_glyph(uint8_t ch)
{
    size_t lo = 0, hi = PIXEL_ASCII_COUNT;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (PIXEL_ASCII_GLYPHS[mid].ch == ch) return &PIXEL_ASCII_GLYPHS[mid];
        if (PIXEL_ASCII_GLYPHS[mid].ch < ch) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

static const PixelGlyph16 *find_cjk_glyph(uint32_t cp)
{
    size_t lo = 0, hi = PIXEL_CJK_COUNT;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (PIXEL_CJK_GLYPHS[mid].cp == cp) return &PIXEL_CJK_GLYPHS[mid];
        if (PIXEL_CJK_GLYPHS[mid].cp < cp) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

static int glyph_advance_utf8(uint32_t cp, int scale)
{
    if (cp < 0x80) {
        const PixelAscii16 *a = find_ascii_glyph((uint8_t)cp);
        return (a ? (int)a->width : 8) * scale;
    }
    if (cp == 0x00b7) return 8 * scale; /* centered middle dot */
    return 16 * scale;
}

static int measure_text_utf8(const char *text, int scale)
{
    int w = 0;
    const char *p = text;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        w += glyph_advance_utf8(cp, scale);
    }
    return w;
}

static void draw_text_utf8(int x, int y, const char *text, int scale, uint32_t color)
{
    const char *p = text;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        if (cp < 0x80) {
            const PixelAscii16 *a = find_ascii_glyph((uint8_t)cp);
            if (a) {
                for (int r = 0; r < 16; ++r) {
                    uint8_t bits = a->rows[r];
                    if (!bits) continue;
                    for (int c = 0; c < 8; ++c)
                        if ((bits >> (7 - c)) & 1)
                            rect(x + c * scale, y + r * scale, scale, scale, color);
                }
            }
        } else {
            const PixelGlyph16 *g = find_cjk_glyph(cp);
            if (g) {
                for (int r = 0; r < 16; ++r) {
                    uint16_t bits = g->rows[r];
                    if (!bits) continue;
                    for (int c = 0; c < 16; ++c)
                        if ((bits >> (15 - c)) & 1)
                            rect(x + c * scale, y + r * scale, scale, scale, color);
                }
            }
        }
        x += glyph_advance_utf8(cp, scale);
    }
}

static void draw_text_utf8_center(int y, const char *text, int scale, uint32_t color)
{
    draw_text_utf8((WIDTH - measure_text_utf8(text, scale)) / 2, y, text, scale, color);
}

static void draw_battery_icon(int x, int y, int pct)
{
    /* 22x12 pixel battery body + 2x6 terminal nub (total 24x12). */
    chamfer_box(x, y, 22, 12, COL_BG, COL_SILVER);
    rect(x + 22, y + 3, 2, 6, COL_SILVER);
    if (pct < 0) {
        rect(x + 6, y + 5, 10, 2, COL_DIM);
        return;
    }
    int clamped = pct > 100 ? 100 : pct;
    int fill_w = (clamped * 16 + 50) / 100;
    if (clamped > 0 && fill_w < 2) fill_w = 2;
    uint32_t col = clamped < 15 ? COL_RED : clamped < 25 ? COL_AMBER : COL_GREEN;
    rect(x + 3, y + 3, fill_w, 6, col);
}

static void draw_header(const App *a)
{
    /* Mini 3-bar pixel emblem + "极简模式" on left; "97%" + battery icon on right. */
    rect(20, 24, 2, 6, COL_CYAN);
    rect(24, 20, 2, 10, COL_WHITE);
    rect(28, 22, 2, 8, COL_CYAN);
    draw_text_utf8(36, 17, "极简模式", 1, COL_WHITE);

    char bat[16];
    if (a->battery >= 0) snprintf(bat, sizeof bat, "%d%%", a->battery);
    else snprintf(bat, sizeof bat, "--%%");
    int bat_w = measure_text_utf8(bat, 1);
    draw_battery_icon(276, 19, a->battery);
    draw_text_utf8(270 - bat_w, 17, bat, 1, COL_WHITE);

    dashed_rule(20, 44, 280, COL_RULE);
}

static void draw_badge_icon(int x, int y, int kind, uint32_t color)
{
    if (kind == 1) { /* recording chamfered dot 8x8 */
        rect(x + 1, y, 6, 8, color);
        rect(x, y + 1, 8, 6, color);
    } else if (kind == 2) { /* pause twin bars 8x10 */
        rect(x, y - 1, 3, 10, color);
        rect(x + 5, y - 1, 3, 10, color);
    } else if (kind == 3) { /* saved pixel checkmark 9x8 */
        rect(x, y + 4, 2, 2, color);
        rect(x + 2, y + 6, 2, 2, color);
        rect(x + 4, y + 4, 2, 2, color);
        rect(x + 6, y + 2, 2, 2, color);
        rect(x + 8, y, 2, 2, color);
    } else if (kind == 4) { /* error exclamation */
        rect(x + 3, y - 1, 2, 6, color);
        rect(x + 3, y + 7, 2, 2, color);
    } else { /* standby crisp hollow square 8x8 */
        chamfer_box(x, y, 8, 8, COL_BG, color);
        rect(x + 3, y + 3, 2, 2, color);
    }
}

static void draw_status_badge(const App *a)
{
    const char *label = "待机";
    uint32_t fill = COL_CYAN_BG, border = COL_DIM, icon_col = COL_CYAN, text_col = COL_WHITE;
    int icon_kind = 0;

    if (a->error) {
        label = "录音异常";
        fill = COL_RED_BG; border = COL_RED; icon_col = COL_RED; text_col = COL_RED;
        icon_kind = 4;
    } else if (a->state == RECORDING) {
        label = "录音中";
        fill = COL_RED_BG; border = COL_RED; icon_col = COL_RED; text_col = COL_WHITE;
        icon_kind = 1;
    } else if (a->state == PAUSED) {
        label = "已暂停";
        fill = COL_AMBER_BG; border = COL_AMBER; icon_col = COL_AMBER; text_col = COL_WHITE;
        icon_kind = 2;
    } else if (a->saved) {
        label = "已保存";
        fill = COL_GREEN_BG; border = COL_GREEN; icon_col = COL_GREEN; text_col = COL_WHITE;
        icon_kind = 3;
    }

    int text_w = measure_text_utf8(label, 1);
    int icon_w = (icon_kind == 3) ? 10 : 8;
    int gap = 8;
    int pad_x = 16;
    int box_w = pad_x * 2 + icon_w + gap + text_w;
    int box_x = (WIDTH - box_w) / 2;
    int box_y = 60;
    int box_h = 30;

    chamfer_box(box_x, box_y, box_w, box_h, fill, border);
    draw_badge_icon(box_x + pad_x, box_y + 11, icon_kind, icon_col);
    draw_text_utf8(box_x + pad_x + icon_w + gap, box_y + 7, label, 1, text_col);
}

static void draw_timer(int y, const char *text, uint32_t digit_col, uint32_t colon_col)
{
    enum { SCALE = 4, DIGIT_W = 8 * SCALE, COLON_W = 4 * SCALE, GAP = 5 };
    int total_w = 0;
    for (const char *p = text; *p; ++p) {
        if (p != text) total_w += GAP;
        total_w += (*p == ':') ? COLON_W : DIGIT_W;
    }
    int x = (WIDTH - total_w) / 2;
    for (const char *p = text; *p; ++p) {
        if (p != text) x += GAP;
        int idx = (*p >= '0' && *p <= '9') ? (*p - '0') : (*p == ':' ? 10 : -1);
        if (idx < 0) continue;
        int cw = (*p == ':') ? COLON_W : DIGIT_W;
        uint32_t col = (*p == ':') ? colon_col : digit_col;
        int col_off = (*p == ':') ? 2 : 0;
        int col_end = (*p == ':') ? 6 : 8;
        for (int r = 0; r < 14; ++r) {
            uint8_t bits = PIXEL_TIMER_GLYPHS[idx][r];
            if (!bits) continue;
            for (int c = col_off; c < col_end; ++c)
                if ((bits >> (7 - c)) & 1)
                    rect(x + (c - col_off) * SCALE, y + r * SCALE, SCALE, SCALE, col);
        }
        x += cw;
    }
}

static unsigned vu_segments(unsigned peak)
{
    /* 20*log10(peak/32768), -56..0 dBFS in 2 dB steps. Integer thresholds
     * keep the PID1 recorder libc-only; recorded PCM is never amplified. */
    static const unsigned thresholds[] = {
        52, 65, 82, 104, 130, 164, 207, 260, 328, 413, 519, 654, 823, 1036,
        1305, 1642, 2068, 2603, 3277, 4125, 5193, 6538, 8231, 10362,
        13045, 16423, 20675, 26029,
    };
    unsigned filled = 0;
    while (filled < sizeof thresholds / sizeof thresholds[0] &&
           peak >= thresholds[filled]) ++filled;
    return filled;
}

static void draw_vu_meter(int y, unsigned peak, bool active)
{
    enum { SEGS = 28, SEG_W = 7, SEG_H = 14, GAP = 3 };
    int total_w = SEGS * SEG_W + (SEGS - 1) * GAP;
    int x0 = (WIDTH - total_w) / 2;
    unsigned filled = active ? vu_segments(peak) : 0;
    for (unsigned i = 0; i < SEGS; ++i) {
        int sx = x0 + (int)i * (SEG_W + GAP);
        if (i < filled) {
            uint32_t col = i < 18 ? COL_GREEN : i < 24 ? COL_AMBER : COL_RED;
            rect(sx, y, SEG_W, SEG_H, col);
        } else {
            rect(sx, y, SEG_W, SEG_H, COL_TRACK);
            rect(sx + 2, y + 6, 3, 2, COL_TRACK_DOT);
        }
    }
}

static void draw_status(const App *a)
{
    memset(pixels, 0, sizeof pixels);
    draw_header(a);

    if (a->control.menu) {
        draw_text_utf8_center(68, "退出极简模式", 1, COL_WHITE);

        chamfer_box(24, 104, 272, 48, COL_CYAN_BG, COL_CYAN);
        draw_text_utf8(72, 120, "[音量+]", 1, COL_CYAN);
        draw_text_utf8(146, 120, "返回完整系统", 1, COL_WHITE);

        chamfer_box(24, 168, 272, 48, COL_RED_BG, COL_RED);
        draw_text_utf8(72, 184, "[音量-]", 1, COL_RED);
        draw_text_utf8(146, 184, "安全保存关机", 1, COL_WHITE);

        dashed_rule(20, 252, 280, COL_RULE);
        draw_text_utf8_center(274, "短按电源键 返回", 1, COL_SILVER);
        return;
    }

    draw_status_badge(a);

    char line[48];
    unsigned sec = (unsigned)(elapsed_ms(&a->rec) / 1000);
    snprintf(line, sizeof line, "%02u:%02u:%02u", sec / 3600, sec / 60 % 60, sec % 60);
    uint32_t colon_col = a->state == RECORDING ? COL_RED :
                         a->state == PAUSED ? COL_AMBER :
                         a->saved ? COL_GREEN : COL_DIM;
    draw_timer(110, line, COL_WHITE, colon_col);

    draw_vu_meter(186, a->peak, a->state == RECORDING);

    /* Remaining recording hours (8ch 48kHz 24-bit WAV = 4.1472 GB/h) + marks / format. */
    draw_text_utf8(20, 214, "剩 ", 1, COL_SILVER);
    int rem_x = 20 + measure_text_utf8("剩 ", 1);
    if (a->storage != NEVER) {
        uint64_t tenths_h = a->storage * 1000ULL / 4147ULL;
        snprintf(line, sizeof line, "%" PRIu64 ".%" PRIu64 "h", tenths_h / 10, tenths_h % 10);
        draw_text_utf8(rem_x, 214, line, 1, COL_WHITE);
    } else {
        draw_text_utf8(rem_x, 214, "--h", 1, COL_DIM);
    }

    if (a->rec.count > 0) {
        snprintf(line, sizeof line, "标记 %u", a->rec.count);
        draw_text_utf8(300 - measure_text_utf8(line, 1), 214, line, 1, COL_AMBER);
    } else {
        const char *spec = "8通道 48k";
        draw_text_utf8(300 - measure_text_utf8(spec, 1), 214, spec, 1, COL_SILVER);
    }

    dashed_rule(20, 248, 280, COL_RULE);
    draw_text_utf8_center(264, "录音键 开始/暂停 · 停止键 保存", 1, COL_SILVER);
    draw_text_utf8_center(288, "长按电源 退出极简 · 双击休眠", 1, COL_HINT);
}

static void backlight_find(Display *fb)
{
    DIR *dir = opendir("/sys/class/backlight");
    if (!dir) return;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.') continue;
        char max_path[300];
        int n = snprintf(max_path, sizeof max_path, "/sys/class/backlight/%s/max_brightness",
                         entry->d_name);
        if (n < 0 || (size_t)n >= sizeof max_path) continue;
        int maximum = read_int(max_path, 0);
        if (maximum <= 0) continue;
        snprintf(fb->backlight, sizeof fb->backlight, "/sys/class/backlight/%s/brightness",
                 entry->d_name);
        fb->brightness = read_int(fb->backlight, maximum);
        if (fb->brightness <= 0 || fb->brightness > maximum) fb->brightness = maximum;
        break;
    }
    closedir(dir);
}

static bool fb_open(Display *fb)
{
    fb->fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fb->fd < 0) return false;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo *v = &fb->var;
    if (ioctl(fb->fd, FBIOGET_FSCREENINFO, &fix) < 0 ||
        ioctl(fb->fd, FBIOGET_VSCREENINFO, v) < 0) goto fail;
    bool is32 = v->bits_per_pixel == 32 && v->red.length == 8 && v->green.length == 8 &&
                v->blue.length == 8 && v->green.offset == 8 &&
                (v->transp.length == 0 || (v->transp.length == 8 && v->transp.offset == 24)) &&
                ((v->red.offset == 16 && v->blue.offset == 0) ||
                 (v->red.offset == 0 && v->blue.offset == 16));
    bool is16 = v->bits_per_pixel == 16 && v->red.length == 5 && v->green.length == 6 &&
                v->blue.length == 5 && v->green.offset == 5 &&
                ((v->red.offset == 11 && v->blue.offset == 0) ||
                 (v->red.offset == 0 && v->blue.offset == 11));
    size_t bpp = v->bits_per_pixel / 8;
    fb->stride = fix.line_length;
    fb->size = fix.smem_len;
    fb->start = (size_t)v->yoffset * fb->stride + (size_t)v->xoffset * bpp;
    if ((!is16 && !is32) || v->xres != WIDTH || v->yres != HEIGHT ||
        ((size_t)v->xoffset + WIDTH) * bpp > fb->stride ||
        fb->start + fb->stride * (HEIGHT - 1) + WIDTH * bpp > fb->size) {
        errno = EINVAL;
        goto fail;
    }
    void *map = mmap(NULL, fb->size, PROT_READ | PROT_WRITE, MAP_SHARED, fb->fd, 0);
    if (map == MAP_FAILED) goto fail;
    fb->map = map;
    return true;
fail: {
        int err = errno;
        close(fb->fd);
        fb->fd = -1;
        errno = err;
        return false;
    }
}

static void fb_copy(const Display *fb)
{
    if (!fb->map) return;
    bool swap = fb->var.red.offset == 0;
    bool wide = fb->var.bits_per_pixel == 32;
    uint32_t alpha = fb->var.transp.length == 8 ? 0xff000000u : 0;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        unsigned char *row = fb->map + fb->start + y * fb->stride;
        if (wide && !swap && !alpha) {
            memcpy(row, pixels[y], sizeof pixels[y]);
            continue;
        }
        for (unsigned x = 0; x < WIDTH; ++x) {
            uint32_t rgb = pixels[y][x];
            uint32_t r = rgb >> 16, g = (rgb >> 8) & 255, b = rgb & 255;
            if (swap) { uint32_t tmp = r; r = b; b = tmp; }
            if (wide) {
                uint32_t p = alpha | (r << 16) | (g << 8) | b;
                memcpy(row + x * 4, &p, sizeof p);
            } else {
                uint16_t p = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
                memcpy(row + x * 2, &p, sizeof p);
            }
        }
    }
}

static void display_power(Display *fb, bool on)
{
    if (!on && fb->backlight[0]) optional_sys(fb->backlight, "0\n");
    /* MCU-8080 VOP must keep running: FBIOBLANK powerdown hangs recording. */
    if (on) fb_copy(fb);
    else if (fb->map) memset(fb->map, 0, fb->size);
    if (on && fb->backlight[0]) {
        char brightness[16];
        snprintf(brightness, sizeof brightness, "%d\n", fb->brightness);
        optional_sys(fb->backlight, brightness);
    }
    fb->lit = on;
}

static void set_led_off(App *a)
{
    if (a->led_mode == LED_OFF) return;
    bool ok = write_sys(LED "/trigger", "none\n");
    ok = write_sys(LED "/brightness", "0\n") && ok;
    a->led_mode = ok ? LED_OFF : LED_UNKNOWN;
}

static void set_led_recording(App *a, bool force)
{
    if (!force && a->led_mode == LED_REC) return;
    bool ok = write_sys(LED "/trigger", "none\n");
    int max = read_int(LED "/max_brightness", 255);
    char brightness[16];
    snprintf(brightness, sizeof brightness, "%d\n", max);
    ok = write_sys(LED "/brightness", brightness) && ok;
    /* A failed/deferred sysfs write must be retried, not cached as ON. */
    a->led_mode = ok ? LED_REC : LED_UNKNOWN;
}

static void update_screen(App *a, uint64_t now)
{
    if (!a->control.screen) {
        if (a->fb.lit) {
            display_power(&a->fb, false);
            /* Keep bottom red recording LED solid ON when screen auto-blanks during recording. */
            if (a->state == RECORDING) set_led_recording(a, true);
        }
        a->peak = 0;
        return;
    }
    if (a->fb.lit && !a->dirty && (a->state != RECORDING || a->control.menu ||
                                  now < a->draw_at)) return;
    if (!a->control.menu && (!a->fb.lit || now >= a->info_at)) {
        a->battery = read_int("/sys/class/power_supply/battery/capacity", -1);
        struct statvfs st;
        a->storage = a->data_mounted && statvfs(DATA, &st) == 0
                   ? (uint64_t)st.f_bavail * st.f_frsize / 100000000 : NEVER;
        a->info_at = now + 1000;
    }
    draw_status(a);
    fb_copy(&a->fb);
    if (!a->fb.lit) display_power(&a->fb, true);
    a->dirty = false;
    a->peak = 0;
    a->draw_at = now + METER_MS;
}

#define WORD_BITS (sizeof(unsigned long) * 8)
#define BIT_WORDS(max) ((max) / WORD_BITS + 1)

static bool has_bit(const unsigned long *p, unsigned bit)
{
    return p[bit / WORD_BITS] & (1ul << (bit % WORD_BITS));
}

static bool board_key(unsigned code)
{
    return code == KEY_POWER || code == KEY_PLAY || code == KEY_MODE ||
           code == KEY_MICMUTE || code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN;
}

static void input_open(App *a)
{
    DIR *dir = opendir("/dev/input");
    if (!dir) { perror("/dev/input"); return; }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strncmp(entry->d_name, "event", 5)) continue;
        char path[64];
        int n = snprintf(path, sizeof path, "/dev/input/%s", entry->d_name);
        if (n < 0 || (size_t)n >= sizeof path) continue;
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        unsigned long events[BIT_WORDS(EV_MAX)] = {0};
        if (ioctl(fd, EVIOCGBIT(0, sizeof events), events) < 0) { close(fd); continue; }
        if (has_bit(events, EV_KEY) && !has_bit(events, EV_ABS) && a->nkeys < MAX_KEYS) {
            unsigned long keys[BIT_WORDS(KEY_MAX)] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) >= 0) {
                bool match = false;
                for (unsigned k = 0; k <= KEY_MAX; ++k)
                    if (board_key(k) && has_bit(keys, k)) { match = true; break; }
                if (match) {
                    a->keys[a->nkeys++] = fd;
                    continue;
                }
            }
        }
        if (a->rumble < 0 && has_bit(events, EV_FF)) {
            unsigned long ff[BIT_WORDS(FF_MAX)] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_FF, sizeof ff), ff) >= 0 && has_bit(ff, FF_RUMBLE)) {
                int motor = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
                struct ff_effect effect = {
                    .type = FF_RUMBLE, .id = -1, .replay.length = 24,
                    .u.rumble = {.strong_magnitude = 0x8000, .weak_magnitude = 0x8000},
                };
                if (motor >= 0) {
                    if (ioctl(motor, EVIOCSFF, &effect) >= 0) {
                        a->rumble = motor;
                        a->effect = effect.id;
                    } else {
                        perror("vibrator EVIOCSFF");
                        close(motor);
                    }
                }
            }
        }
        close(fd);
    }
    closedir(dir);
    if (!a->nkeys) fputs("No physical keys found\n", stderr);
}

static void haptic(const App *a)
{
    if (a->rumble < 0) return;
    struct input_event pulse = {.type = EV_FF, .code = (uint16_t)a->effect, .value = 1};
    if (write(a->rumble, &pulse, sizeof pulse) != (ssize_t)sizeof pulse) perror("MARK haptic");
}

static int led_state(const App *a, uint64_t now, uint64_t *deadline)
{
    /* Recording indication is strictly independent of screen blanking/wake filtering. */
    if (a->state == RECORDING) return 255; /* solid bright red on key_led */
    if (a->state == IDLE) return 0;
    unsigned phase = (unsigned)((now - a->pause_at) % 1010);
    unsigned next = phase < 120 ? 120 : phase < 240 ? 240 : phase < 360 ? 360 : 1010;
    *deadline = now + next - phase;
    return next == 120 || next == 360 ? 255 : 0;
}

static bool set_led_pause_pattern(App *a)
{
    if (a->led_mode == LED_PAUSE_PAT) return true;
    optional_sys(LED "/trigger", "none\n");
    optional_sys(LED "/brightness", "0\n");
    if (!write_sys(LED "/trigger", "pattern\n")) return false;
    optional_sys(LED "/repeat", "-1\n");
    const char *pat_path = access(LED "/hw_pattern", W_OK) == 0
                         ? LED "/hw_pattern" : LED "/pattern";
    if (!write_sys(pat_path, KEY_LED_PAUSE_PATTERN)) {
        optional_sys(LED "/trigger", "none\n");
        return false;
    }
    a->led_mode = LED_PAUSE_PAT;
    return true;
}

static void sync_led(App *a, uint64_t now, uint64_t *deadline)
{
    if (a->state == RECORDING) {
        set_led_recording(a, false);
        if (a->led_mode == LED_UNKNOWN && now + 100 < *deadline)
            *deadline = now + 100;
        return;
    }
    if (a->state == IDLE) {
        set_led_off(a);
        if (a->led_mode == LED_UNKNOWN && now + 100 < *deadline)
            *deadline = now + 100;
        return;
    }
    /* PAUSED: prefer kernel pattern trigger (zero CPU wakeups), fallback to software double-blink. */
    if (!a->led_pattern_failed) {
        if (set_led_pause_pattern(a)) return;
        a->led_pattern_failed = true;
    }
    int val = led_state(a, now, deadline);
    LedMode want = val ? LED_PAUSE_SW_ON : LED_PAUSE_SW_OFF;
    if (a->led_mode != want) {
        if (a->led_mode != LED_PAUSE_SW_ON && a->led_mode != LED_PAUSE_SW_OFF)
            optional_sys(LED "/trigger", "none\n");
        a->led_mode = write_sys(LED "/brightness", val ? "255\n" : "0\n")
                    ? want : LED_UNKNOWN;
    }
}

static void stop_recording(App *a)
{
    pcm_close(&a->pcm);
    if (!rec_finish(&a->rec)) {
        perror("recording finalization");
        a->error = true;
    }
    a->state = IDLE;
}

static bool start_pcm(App *a)
{
#ifdef SOGOU_HOST_TEST
    if (a->simulated) return true;
#endif
    if (!a->codec_ready) a->codec_ready = ac107_config();
    if (!a->codec_ready) return false;
    if (pcm_open(&a->pcm)) return true;
    perror(PCM);
    return false;
}

static bool capture_start(App *a)
{
#ifdef SOGOU_HOST_TEST
    if (a->simulated) return true;
#endif
    if (ioctl(a->pcm.fd, SNDRV_PCM_IOCTL_START) == 0) return true;
    perror("ALSA capture start");
    pcm_close(&a->pcm);
    return false;
}

static void suspend_now(App *a)
{
#ifdef SOGOU_HOST_TEST
    if (a->simulated) { a->led_mode = LED_OFF; ++a->suspends; return; }
#endif
    display_power(&a->fb, false);
    /* Turn key_led off when entering deep suspend (only IDLE/PAUSED can suspend). */
    set_led_off(a);
    sync();
    if (!write_sys("/sys/power/state", "mem\n")) perror("suspend mem");
    uint64_t now = ms_now();
    controls_resume(&a->control, now);
    if (a->state == IDLE) a->saved = false;
    a->pause_at = now + WAKE_FILTER_MS;
    a->peak = 0;
}

static bool select_normal(void)
{
    const char *device = find_mmc_part("uboot_env");
    if (!device) {
        fputs("Unable to find uboot_env partition\n", stderr);
        return false;
    }
    FILE *config = fopen(FW_ENV_CONFIG, "w");
    if (!config) { perror(FW_ENV_CONFIG); return false; }
    bool ok = fprintf(config, "%s 0x0000 0x8000\n%s 0x8000 0x8000\n",
                      device, device) > 0;
    if (fclose(config) != 0) ok = false;
    if (!ok) { perror(FW_ENV_CONFIG); return false; }
    pid_t child = fork();
    if (!child) {
        execl(FW_SETENV, "fw_setenv", "-c", FW_ENV_CONFIG,
              "sogou_mode", "normal", (char *)NULL);
        perror(FW_SETENV);
        _exit(127);
    }
    if (child < 0) { perror("fork fw_setenv"); return false; }
    int status;
    pid_t result;
    do { result = waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
    if (result == child && WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
    fputs("Unable to set sogou_mode normal\n", stderr);
    return false;
}

static bool shutdown_now(App *a, bool normal)
{
    stop_recording(a);
    if (normal && !select_normal())
        fputs("Warning: fw_setenv failed; rebooting with U-Boot's consumed one-shot normal mode\n",
              stderr);
    if (a->rec.dir >= 0) { close(a->rec.dir); a->rec.dir = -1; }
    sync();
    if (a->data_mounted) {
        if (umount(DATA) < 0) {
            perror("unmount " DATA);
            a->rec.dir = open(RECORDINGS, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            return false;
        }
        a->data_mounted = false;
    }
    display_power(&a->fb, false);
    set_led_off(a);
    reboot(normal ? LINUX_REBOOT_CMD_RESTART : LINUX_REBOOT_CMD_POWER_OFF);
    perror("reboot");
    return false;
}

static void apply_action(App *a, Action action, uint64_t now, time_t wall)
{
    switch (action) {
    case PLAY:
        a->error = false;
        a->saved = false;
        if (a->state == RECORDING) {
            pcm_close(&a->pcm);
            a->state = PAUSED;
            a->pause_at = now;
        } else if (a->rec.dir < 0) {
            fputs("No mounted recordings directory\n", stderr);
            a->error = true;
        } else if (!start_pcm(a)) {
            a->error = true;
        } else if (a->state == IDLE && !rec_begin(&a->rec, wall)) {
            perror("recording start");
            pcm_close(&a->pcm);
            a->error = true;
        } else if (capture_start(a)) {
            a->state = RECORDING;
        } else {
            stop_recording(a);
            a->error = true;
        }
        a->peak = 0;
        screen_on(&a->control, now);
        break;
    case MARK:
        if (rec_mark(&a->rec)) { a->error = false; haptic(a); }
        else { perror("recording mark"); a->error = true; }
        screen_on(&a->control, now);
        break;
    case STOP:
        a->error = false;
        stop_recording(a);
        a->saved = !a->error;
        screen_on(&a->control, now);
        break;
    case SUSPEND:
        suspend_now(a);
        return;
    case NORMAL:
    case POWER_OFF:
        a->error = !shutdown_now(a, action == NORMAL);
        a->control.menu = false;
        a->control.idle_end = now + IDLE_MS;
        screen_on(&a->control, now);
        break;
    case NOTHING:
        return;
    }
    a->dirty = true;
}

static void process_key(App *a, unsigned code, int value, uint64_t now, time_t wall)
{
    bool menu = a->control.menu;
    Action action = key_event(&a->control, a->state, code, value, now);
    if (menu != a->control.menu) a->dirty = true;
    apply_action(a, action, now, wall);
}

static int timeout_ms(const App *a, uint64_t now, uint64_t led_deadline)
{
    const Controls *c = &a->control;
    uint64_t deadline = led_deadline;
    if (c->screen && c->screen_end < deadline) deadline = c->screen_end;
    if (c->screen && a->state == RECORDING && !c->menu && a->draw_at < deadline)
        deadline = a->draw_at;
    if (c->held && !c->long_handled && c->power_down + HOLD_MS < deadline)
        deadline = c->power_down + HOLD_MS;
    if (!c->held && a->state != RECORDING && c->idle_end < deadline) deadline = c->idle_end;
    if (now < c->ignore_until && c->ignore_until < deadline) deadline = c->ignore_until;
    return deadline == NEVER ? -1 : deadline <= now ? 0 : (int)(deadline - now);
}

static _Noreturn void event_loop(App *a)
{
    for (;;) {
        uint64_t now = ms_now(), led_deadline = NEVER;
        bool menu = a->control.menu;
        Action action = controls_tick(&a->control, a->state, now);
        if (menu != a->control.menu) a->dirty = true;
        if (action == SUSPEND) { suspend_now(a); continue; }
        update_screen(a, now);
        sync_led(a, now, &led_deadline);

        struct pollfd fds[MAX_KEYS + 1];
        int count = a->nkeys;
        for (int i = 0; i < a->nkeys; ++i) fds[i] = (struct pollfd){a->keys[i], POLLIN, 0};
        if (a->pcm.fd >= 0) fds[count++] = (struct pollfd){a->pcm.fd, POLLIN, 0};
        if (poll(fds, (nfds_t)count, timeout_ms(a, ms_now(), led_deadline)) < 0) {
            if (errno != EINTR) { perror("poll"); nap_ms(100); }
            continue;
        }
        if (count > a->nkeys && fds[count - 1].revents && !pcm_save(a)) {
            stop_recording(a);
            a->error = a->dirty = true;
            a->control.idle_end = ms_now() + IDLE_MS;
        }
        for (int i = 0; i < a->nkeys; ++i) {
            if (!(fds[i].revents & POLLIN)) continue;
            struct input_event event;
            while (read(fds[i].fd, &event, sizeof event) == (ssize_t)sizeof event) {
                if (event.type == EV_KEY && board_key(event.code))
                    process_key(a, event.code, event.value, ms_now(), time(NULL));
            }
        }
    }
}

int main(void)
{
    if (getpid() != 1) { fputs("sogou-minimal must run as PID 1\n", stderr); return 2; }
    App a = {.rec = {.fd = -1, .dir = -1}, .pcm.fd = -1, .fb.fd = -1,
             .rumble = -1, .led_mode = LED_UNKNOWN};
    mount_init(&a);
    peripherals_off();
    set_led_off(&a);
    a.codec_ready = ac107_config();
    backlight_find(&a.fb);
    if (!fb_open(&a.fb)) perror("/dev/fb0");
    input_open(&a);
    controls_init(&a.control, ms_now());
    event_loop(&a);
}
