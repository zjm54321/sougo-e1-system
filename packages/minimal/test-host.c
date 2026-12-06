#define SOGOU_HOST_TEST
#define LED "led"
#define SYS_ROOT "sys"
#define DEV_ROOT "dev"
#define FW_ENV_CONFIG "fw_env.config"
#define FW_SETENV "./fw_setenv"
#define main sogou_device_main
#include "sogou_minimal.c"
#undef main
#include <assert.h>

static unsigned getle(const unsigned char *bytes, unsigned width)
{
    unsigned n = 0;
    for (unsigned i = 0; i < width; ++i) n |= (unsigned)bytes[i] << (8 * i);
    return n;
}

static void tap(App *a, unsigned key, uint64_t now, time_t wall)
{
    process_key(a, key, 1, now, wall);
    process_key(a, key, 0, now + 30, wall);
}

static void write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    assert(f && fprintf(f, "P6\n%d %d\n255\n", WIDTH, HEIGHT) > 0);
    for (unsigned y = 0; y < HEIGHT; ++y) {
        unsigned char line[WIDTH * 3];
        for (unsigned x = 0; x < WIDTH; ++x) {
            uint32_t p = pixels[y][x];
            line[3 * x] = (unsigned char)(p >> 16);
            line[3 * x + 1] = (unsigned char)(p >> 8);
            line[3 * x + 2] = (unsigned char)p;
        }
        assert(fwrite(line, 1, sizeof line, f) == sizeof line);
    }
    assert(fclose(f) == 0);
}

static void verify_power(void)
{
    Controls c;
    controls_init(&c, 1000);
    assert(controls_tick(&c, IDLE, 3999) == NOTHING && c.screen);
    assert(controls_tick(&c, IDLE, 4000) == NOTHING && !c.screen);
    assert(controls_tick(&c, IDLE, 5999) == NOTHING);
    assert(controls_tick(&c, IDLE, 6000) == SUSPEND);
    assert(controls_tick(&c, RECORDING, 6000) == NOTHING);
    puts("PASS screen auto-off at 3000 ms; idle suspend at 5000 ms; recording inhibits sleep");

    controls_init(&c, 1000);
    assert(key_event(&c, IDLE, KEY_POWER, 1, 1200) == NOTHING);
    assert(key_event(&c, IDLE, KEY_POWER, 0, 1230) == NOTHING && !c.screen);
    assert(key_event(&c, IDLE, KEY_POWER, 1, 1700) == NOTHING);
    assert(key_event(&c, IDLE, KEY_POWER, 0, 1730) == NOTHING && c.screen);
    assert(c.screen_end == 4730);
    assert(key_event(&c, IDLE, KEY_POWER, 1, 2130) == NOTHING);
    assert(key_event(&c, IDLE, KEY_POWER, 0, 2160) == SUSPEND);
    controls_resume(&c, 3000);
    assert(key_event(&c, IDLE, KEY_PLAY, 1, 3699) == NOTHING);
    assert(key_event(&c, IDLE, KEY_PLAY, 1, 3700) == PLAY);
    puts("PASS short Power toggles the screen; double Power triggers suspend; resume filters 700 ms");

    controls_init(&c, 1000);
    assert(key_event(&c, RECORDING, KEY_POWER, 1, 1200) == NOTHING);
    assert(controls_tick(&c, RECORDING, 2699) == NOTHING && !c.menu);
    assert(controls_tick(&c, RECORDING, 2700) == NOTHING && c.menu && c.screen);
    assert(key_event(&c, RECORDING, KEY_POWER, 0, 2710) == NOTHING && c.menu);
    assert(key_event(&c, RECORDING, KEY_VOLUMEUP, 1, 2800) == NORMAL);
    assert(key_event(&c, RECORDING, KEY_VOLUMEDOWN, 1, 2810) == POWER_OFF);
    assert(key_event(&c, RECORDING, KEY_POWER, 1, 2900) == NOTHING);
    assert(key_event(&c, RECORDING, KEY_POWER, 0, 2940) == NOTHING && !c.menu);
    puts("PASS 1500 ms Power hold, VOL+/VOL- exit choices, and Power cancel");
}

static void assert_led_value(const char *path, const char *expected)
{
    char text[96];
    FILE *file = fopen(path, "r");
    assert(file && fgets(text, sizeof text, file) && fclose(file) == 0);
    assert(strcmp(text, expected) == 0);
}

static void verify_minimal_hardware(void)
{
    char expected[512], first[512], second[512];
    assert(select_normal());
    FILE *config = fopen(FW_ENV_CONFIG, "r");
    assert(config && fgets(first, sizeof first, config) && fgets(second, sizeof second, config));
    assert(fclose(config) == 0);
    snprintf(expected, sizeof expected, DEV_ROOT "/mmcblk1p4 0x0000 0x8000\n");
    assert(!strcmp(first, expected));
    snprintf(expected, sizeof expected, DEV_ROOT "/mmcblk1p4 0x8000 0x8000\n");
    assert(!strcmp(second, expected));
    assert(setenv("SOGOU_FW_SETENV_EXIT", "1", 1) == 0);
    assert(!select_normal());
    assert(unsetenv("SOGOU_FW_SETENV_EXIT") == 0);
    assert(unlink(SYS_ROOT "/block/mmcblk1/mmcblk1p4/uevent") == 0);
    assert(!strcmp(find_mmc_part("uboot_env"), DEV_ROOT "/mmcblk0p4"));
    assert(unlink(DEV_ROOT "/mmcblk0p4") == 0);
    assert(!strcmp(find_mmc_part("uboot_env"), DEV_ROOT "/mmcblk1p4"));
    puts("PASS select_normal: dynamic PARTNAME=uboot_env, redundant temp fw_env.config, -c invocation, both p4 fallbacks, failure reported");

    assert(vu_segments(0) == 0 && vu_segments(51) == 0);
    assert(vu_segments(52) == 1 && vu_segments(32768) == 28);
    assert(vu_segments(519) == 11 && vu_segments(4096) == 19);
    assert(vu_segments(8192) == 22);
    for (unsigned peak = 1; peak <= 32768; ++peak)
        assert(vu_segments(peak) >= vu_segments(peak - 1));
    puts("PASS VU: -56..0 dBFS logarithmic scale; speech peaks 519..8192 light 11..22 segments");

    App led = {.state = RECORDING, .led_mode = LED_UNKNOWN};
    uint64_t deadline = NEVER;
    sync_led(&led, 1000, &deadline);
    assert(led.led_mode == LED_REC_PAT && deadline == NEVER);
    assert_led_value(LED "/trigger", "pattern\n");
    assert_led_value(LED "/pattern", "20 900 255 900 20 300\n");
    assert(unlink(LED "/pattern") == 0);
    set_led_off(&led);
    sync_led(&led, 1100, &deadline);
    assert(led.led_mode == LED_REC_SOLID && read_int(LED "/brightness", -1) == 255);
    assert_led_value(LED "/trigger", "none\n");
    led.state = PAUSED;
    sync_led(&led, 1200, &deadline);
    assert(led.led_mode == LED_PAUSE_DIM && read_int(LED "/brightness", -1) == 20 && deadline == NEVER);

    assert(unlink(LED "/brightness") == 0);
    led.state = RECORDING;
    sync_led(&led, 2000, &deadline);
    assert(deadline == 2100 && led.led_mode == LED_UNKNOWN);
    FILE *brightness = fopen(LED "/brightness", "w");
    assert(brightness && fclose(brightness) == 0);
    sync_led(&led, 2100, &deadline);
    assert(led.led_mode == LED_REC_SOLID && read_int(LED "/brightness", -1) == 255);
    set_led_off(&led);
    assert(led.led_mode == LED_OFF && read_int(LED "/brightness", -1) == 0);
    FILE *pattern = fopen(LED "/pattern", "w");
    assert(pattern && fclose(pattern) == 0);
    puts("PASS key_led: recording breathing, solid/dim fallback on missing pattern, failed brightness retries");
}

static void verify_recording(App *a)
{
    time_t wall = 1735689600; /* 2025-01-01, tested with TZ=UTC */
    unsigned char raw[960 * CHANNELS * 4], packed[960 * FRAME];
    for (size_t i = 0; i < sizeof raw; ++i) raw[i] = (unsigned char)(i * 37 + i / 256);
    pack_s32(packed, raw, 960);
    for (size_t i = 0; i < 960 * CHANNELS; ++i)
        assert(memcmp(packed + 3 * i, raw + 4 * i + 1, 3) == 0);

    controls_init(&a->control, 1000);
    tap(a, KEY_MODE, 1010, wall);
    assert(a->rec.count == 0 && a->state == IDLE);
    tap(a, KEY_PLAY, 1100, wall);
    assert(a->state == RECORDING && a->rec.fd >= 0 && !a->error && !a->saved);
    assert(!strcmp(a->rec.name, "MIN_20250101_000000.wav"));

    /* Screen blanking must not restart or turn off the recording pattern. */
    uint64_t end = NEVER;
    a->fb.lit = true;
    sync_led(a, 1100, &end);
    assert(a->led_mode == LED_REC_PAT && end == NEVER);
    assert(controls_tick(&a->control, a->state, 4200) == NOTHING && !a->control.screen);
    update_screen(a, 4200);
    sync_led(a, 4200, &end);
    assert(!a->fb.lit && a->led_mode == LED_REC_PAT && end == NEVER);
    assert_led_value(LED "/pattern", "20 900 255 900 20 300\n");

    assert(rec_write(&a->rec, packed, 480));
    tap(a, KEY_MODE, 4300, wall);
    assert(a->rec.count == 1);
    tap(a, KEY_PLAY, 4400, wall);
    assert(a->state == PAUSED && elapsed_ms(&a->rec) == 10);
    sync_led(a, 4400, &end);
    assert(a->led_mode == LED_PAUSE_PAT && end == NEVER);
    assert_led_value(LED "/pattern", "255 120 255 0 0 120 0 0 255 120 255 0 0 650 0 0\n");
    tap(a, KEY_MODE, 4500, wall);
    assert(a->rec.count == 2);
    tap(a, KEY_PLAY, 4600, wall);
    assert(a->state == RECORDING);
    sync_led(a, 4600, &end);
    assert(a->led_mode == LED_REC_PAT && end == NEVER);
    assert_led_value(LED "/pattern", "20 900 255 900 20 300\n");
    assert(rec_write(&a->rec, packed, 960));
    tap(a, KEY_MICMUTE, 4700, wall);
    assert(a->state == IDLE && a->saved && a->rec.fd == -1 && !a->error && elapsed_ms(&a->rec) == 30);
    sync_led(a, 4700, &end);
    assert(a->led_mode == LED_OFF && read_int(LED "/brightness", -1) == 0);

    int fd = openat(a->rec.dir, a->rec.name, O_RDONLY);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "rb");
    unsigned char header[WAV_HEADER], actual[960 * FRAME];
    assert(f && fread(header, 1, sizeof header, f) == sizeof header);
    assert(!memcmp(header, "RIFF", 4) && getle(header + 4, 4) == 36 + 1440 * FRAME);
    assert(!memcmp(header + 8, "WAVEfmt ", 8) && getle(header + 16, 4) == 16);
    assert(getle(header + 20, 2) == 1 && getle(header + 22, 2) == 8);
    assert(getle(header + 24, 4) == 48000 && getle(header + 28, 4) == 1152000);
    assert(getle(header + 32, 2) == 24 && getle(header + 34, 2) == 24);
    assert(!memcmp(header + 36, "data", 4) && getle(header + 40, 4) == 1440 * FRAME);
    assert(fread(actual, FRAME, 480, f) == 480 && !memcmp(actual, packed, 480 * FRAME));
    assert(fread(actual, FRAME, 960, f) == 960 && !memcmp(actual, packed, 960 * FRAME));
    assert(fgetc(f) == EOF && fclose(f) == 0);

    fd = openat(a->rec.dir, a->rec.marks_name, O_RDONLY);
    assert(fd >= 0);
    char json[128] = {0};
    assert(read(fd, json, sizeof json - 1) > 0 && close(fd) == 0);
    assert(!strcmp(json, "[{\"id\":1,\"ms\":10},{\"id\":2,\"ms\":10}]\n"));
    puts("PASS REC/PAUSE/MARK/RESUME/STOP, key_led breathing during screen-off rec, Sony double-blink, exact 8ch PCM & marks");
}

static void verify_glyphs(void)
{
    static const char *const ui_strings[] = {
        "极简模式", "待机", "录音中", "已暂停", "已保存", "录音异常",
        "剩 18.4h", "标记 2", "8通道 48k",
        "录音键 开始/暂停 · 停止键 保存",
        "长按电源 退出极简 · 双击休眠",
        "退出极简模式", "[音量+]", "返回完整系统", "[音量-]", "安全保存关机", "短按电源键 返回",
    };
    for (size_t i = 0; i < sizeof ui_strings / sizeof ui_strings[0]; ++i) {
        const char *p = ui_strings[i];
        while (*p) {
            uint32_t cp = utf8_next(&p);
            if (cp < 0x80) assert(find_ascii_glyph((uint8_t)cp) != NULL);
            else assert(find_cjk_glyph(cp) != NULL);
        }
    }
    puts("PASS all Chinese & ASCII UI strings have 0 missing glyphs in pixel_cjk.h");
}

static void verify_framebuffer(App *a, const char *dir)
{
    char path[512];

    /* 1. Standby preview */
    a->control.menu = false;
    a->state = IDLE;
    a->saved = false;
    a->error = false;
    a->rec.bytes = 0;
    a->rec.count = 0;
    a->battery = 97;
    a->storage = 764; /* 76.4 GB -> 18.4h */
    a->peak = 0;
    draw_status(a);
    assert(pixels[0][0] == 0 && pixels[319][319] == 0);
    snprintf(path, sizeof path, "%s/minimal_preview_standby.ppm", dir);
    write_ppm(path);

    /* 2. Recording preview */
    a->state = RECORDING;
    a->rec.bytes = 868ULL * RATE * FRAME; /* 00:14:28 */
    a->rec.count = 0;
    a->battery = 97;
    a->storage = 764; /* 18.4h */
    a->peak = 4096;  /* -18 dBFS: 19/28 segments (green into amber) */
    draw_status(a);
    assert(pixels[0][0] == 0 && pixels[319][319] == 0);
    assert(pixels[188][24] == COL_GREEN && pixels[188][292] == COL_TRACK);

    static uint16_t rgb565[HEIGHT][WIDTH];
    Display d = {.fd = -1, .map = (unsigned char *)rgb565, .size = sizeof rgb565, .stride = sizeof rgb565[0],
                 .var = {.bits_per_pixel = 16, .red.offset = 11}};
    fb_copy(&d);
    assert(rgb565[0][0] == 0 && rgb565[188][24] != 0);
    uint16_t saved_pixel = rgb565[188][24];
    display_power(&d, false);
    assert(!d.lit);
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x) assert(rgb565[y][x] == 0);
    display_power(&d, true);
    assert(d.lit && rgb565[188][24] == saved_pixel);
    puts("PASS screen-off clears framebuffer without FBIOBLANK; wake restores saved pixels");
    snprintf(path, sizeof path, "%s/minimal_preview_rec.ppm", dir);
    write_ppm(path);

    /* 3. Paused preview */
    a->state = PAUSED;
    a->rec.count = 2;
    a->peak = 0;
    draw_status(a);
    snprintf(path, sizeof path, "%s/minimal_preview_paused.ppm", dir);
    write_ppm(path);

    /* 4. Saved preview */
    a->state = IDLE;
    a->saved = true;
    a->rec.count = 2;
    draw_status(a);
    snprintf(path, sizeof path, "%s/minimal_preview_saved.ppm", dir);
    write_ppm(path);

    /* 5. Power / exit menu preview */
    a->control.menu = true;
    draw_status(a);
    snprintf(path, sizeof path, "%s/minimal_preview_menu.ppm", dir);
    write_ppm(path);

    puts("PASS pure-black 320x320 Chinese pixel renderer, RGB565 conversion, and preview renders");
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    App a = {.rec = {.fd = -1, .dir = open(argv[1], O_RDONLY | O_DIRECTORY)},
             .pcm.fd = -1, .fb.fd = -1, .rumble = -1, .led_mode = LED_UNKNOWN, .simulated = true};
    assert(a.rec.dir >= 0);
    verify_power();
    verify_minimal_hardware();
    verify_recording(&a);
    verify_glyphs();
    verify_framebuffer(&a, argv[1]);
    char sys[512], dev[512], source[512], expected[512];
    snprintf(sys, sizeof sys, "%s/sys", argv[1]);
    snprintf(dev, sizeof dev, "%s/dev", argv[1]);
    assert(data_device(sys, dev, source, sizeof source));
    snprintf(expected, sizeof expected, "%s/dev/mmcblk1p12", argv[1]);
    assert(!strcmp(source, expected));
    puts("PASS PID1 data discovery: PARTNAME=data finds mmcblk1p12 without udev");
    close(a.rec.dir);
    free(a.rec.marks);
    return 0;
}
