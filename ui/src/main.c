#include "app.h"
#include "hw_hal.h"
#include "m3_theme.h"
#include "lvgl.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t running = 1;
static uint8_t preview_pixels[320 * 320 * 3];
static uint8_t draw_buffer[320 * 40 * 4] __attribute__((aligned(4)));
static unsigned flush_count;

static void stop(int signal_number)
{
    (void)signal_number;
    running = 0;
}

static void memory_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    int width = lv_area_get_width(area);
    for(int y = area->y1; y <= area->y2; y++) {
        for(int x = area->x1; x <= area->x2; x++) {
            size_t src = ((size_t)(y - area->y1) * (size_t)width + (size_t)(x - area->x1)) * 4;
            size_t dst = ((size_t)y * 320 + (size_t)x) * 3;
            preview_pixels[dst]     = pixels[src + 2];
            preview_pixels[dst + 1] = pixels[src + 1];
            preview_pixels[dst + 2] = pixels[src];
        }
    }
    flush_count++;
    lv_display_flush_ready(display);
}

static bool write_preview(const char *path, lv_display_t *display)
{
    lv_obj_update_layout(lv_screen_active());
    lv_obj_invalidate(lv_screen_active());
    unsigned before = flush_count;
    lv_refr_now(display);
    if(flush_count == before) {
        fprintf(stderr, "No frame rendered for %s\n", path);
        return false;
    }
    FILE *file = fopen(path, "wb");
    if(!file) { perror(path); return false; }
    bool ok = fprintf(file, "P6\n320 320\n255\n") > 0;
    if(fwrite(preview_pixels, 1, sizeof(preview_pixels), file) != sizeof(preview_pixels)) ok = false;
    if(fclose(file) != 0) ok = false;
    if(ok) printf("Rendered 320x320 preview: %s\n", path);
    return ok;
}

static int smoke_test(lv_display_t *display, const char *preview_dir, const char *legacy_path, int selected, bool light)
{
    char out[1100];
    if(preview_dir && preview_dir[0]) {
        mkdir(preview_dir, 0755);

        /* 00: Dark Watch Face + Recorder */
        app_set_light(false);
        app_show_power_modal(false);
        app_select_page(0);
        snprintf(out, sizeof(out), "%s/00_watch_home.ppm", preview_dir);
        if(!write_preview(out, display)) return 1;

        /* 01: Dark Wear OS Control Center */
        app_select_page(1);
        snprintf(out, sizeof(out), "%s/01_control_center.ppm", preview_dir);
        if(!write_preview(out, display)) return 1;

        /* 02: Dark Hardware & Audio Lab */
        app_select_page(2);
        snprintf(out, sizeof(out), "%s/02_hardware_lab.ppm", preview_dir);
        if(!write_preview(out, display)) return 1;

        /* 03: Dark Watch Settings & System */
        app_select_page(3);
        snprintf(out, sizeof(out), "%s/03_watch_settings.ppm", preview_dir);
        if(!write_preview(out, display)) return 1;

        /* 04: Dark Long-Press Power Menu Modal */
        app_select_page(0);
        app_show_power_modal(true);
        snprintf(out, sizeof(out), "%s/04_power_modal.ppm", preview_dir);
        if(!write_preview(out, display)) return 1;
        app_show_power_modal(false);

        /* 05: Light Watch Face + Recorder */
        app_set_light(true);
        app_select_page(0);
        snprintf(out, sizeof(out), "%s/05_watch_home_light.ppm", preview_dir);
        if(!write_preview(out, display)) return 1;

        printf("Smoke test passed: 6 Wear OS M3 Expressive screens rendered.\n");
        return 0;
    }

    if(!write_preview(legacy_path, display)) return 1;
    app_set_light(!light);
    app_select_page(selected);
    printf("Smoke test passed.\n");
    return 0;
}

int main(int argc, char **argv)
{
    bool smoke = false, light = false;
    int page = 0;
    const char *preview = "/tmp/opencode/sogou-e1-build/out/m3_preview.ppm";
    const char *preview_dir = NULL;

    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "--smoke-test") == 0) smoke = true;
        else if(strcmp(argv[i], "--light") == 0) light = true;
        else if(strcmp(argv[i], "--preview") == 0 && i + 1 < argc) preview = argv[++i];
        else if(strcmp(argv[i], "--preview-dir") == 0 && i + 1 < argc) preview_dir = argv[++i];
        else if(strcmp(argv[i], "--page") == 0 && i + 1 < argc) {
            char *end; long number = strtol(argv[++i], &end, 10);
            if(*end || number < 0 || number > 3) { fprintf(stderr, "--page must be 0..3\n"); return 2; }
            page = (int)number;
        } else {
            fprintf(stderr, "Usage: %s [--smoke-test] [--light] [--page 0..3] [--preview FILE.ppm] [--preview-dir DIR]\n", argv[0]);
            return strcmp(argv[i], "--help") == 0 ? 0 : 2;
        }
    }

    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    lv_init();
    lv_tick_set_cb(hw_millis);

    lv_display_t *display;
    int tty_fd = -1;
    if(smoke) {
        display = lv_display_create(320, 320);
        lv_display_set_color_format(display, LV_COLOR_FORMAT_XRGB8888);
        lv_display_set_buffers(display, draw_buffer, NULL, sizeof(draw_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(display, memory_flush);
    } else {
        tty_fd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
        if(tty_fd < 0) tty_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
        if(tty_fd >= 0 && ioctl(tty_fd, KDSETMODE, KD_GRAPHICS) < 0) {
            close(tty_fd);
            tty_fd = -1;
        }
        int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
        struct fb_var_screeninfo variable;
        if(fd < 0) {
            if(tty_fd >= 0) { ioctl(tty_fd, KDSETMODE, KD_TEXT); close(tty_fd); }
            perror("/dev/fb0");
            return 1;
        }
        int rc = ioctl(fd, FBIOGET_VSCREENINFO, &variable);
        close(fd);
        if(rc < 0 || variable.xres != 320 || variable.yres != 320 ||
           (variable.bits_per_pixel != 16 && variable.bits_per_pixel != 32)) {
            if(tty_fd >= 0) { ioctl(tty_fd, KDSETMODE, KD_TEXT); close(tty_fd); }
            fprintf(stderr, "Expected /dev/fb0: 320x320 RGB565 or XRGB8888\n");
            return 1;
        }
        display = lv_linux_fbdev_create();
        if(!display) {
            if(tty_fd >= 0) { ioctl(tty_fd, KDSETMODE, KD_TEXT); close(tty_fd); }
            fprintf(stderr, "Cannot create fbdev display\n");
            return 1;
        }
        lv_linux_fbdev_set_file(display, "/dev/fb0");
        if(lv_display_get_horizontal_resolution(display) != 320 ||
           lv_display_get_vertical_resolution(display) != 320) {
            if(tty_fd >= 0) { ioctl(tty_fd, KDSETMODE, KD_TEXT); close(tty_fd); }
            fprintf(stderr, "fbdev initialization failed\n");
            return 1;
        }
    }

    lv_display_set_dpi(display, 160);
    if(hw_init(smoke, app_key) != 0) {
        hw_shutdown();
        if(tty_fd >= 0) { ioctl(tty_fd, KDSETMODE, KD_TEXT); close(tty_fd); }
        return 1;
    }

    app_create(smoke, light, page);

    int result = 0;
    if(smoke) {
        result = smoke_test(display, preview_dir, preview, page, light);
    } else {
        lv_indev_t *pointer = lv_indev_create();
        lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(pointer, display);
        lv_indev_set_read_cb(pointer, hw_pointer_read);
        lv_indev_set_scroll_limit(pointer, 8);
        while(running) {
            hw_poll_input();
            app_tick();
            uint32_t wait = lv_timer_handler();
            uint32_t cap = hw_is_asleep() ? 80U : 4U;
            if(wait > cap) wait = cap;
            if(wait < 1) wait = 1;
            struct timespec delay = { .tv_sec = 0, .tv_nsec = (long)wait * 1000000L };
            nanosleep(&delay, NULL);
        }
    }

    hw_shutdown();
    lv_deinit();
    if(tty_fd >= 0) { ioctl(tty_fd, KDSETMODE, KD_TEXT); close(tty_fd); }
    return result;
}
