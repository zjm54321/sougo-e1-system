#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

if ! command -v cc >/dev/null; then
    printf -v command 'exec bash %q' "$PWD/test-host.sh"
    exec nix-shell -p stdenv.cc --run "$command"
fi

out=${BUILD:-/tmp/opencode/sogou-e1-build}/out
mkdir -p -- "$out"
work=$(mktemp -d -- "$out/minimal-test.XXXXXXXX")
cat > "$work/test.c" <<'C'
#define SOGOU_HOST_TEST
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
    assert(a->state == RECORDING && a->rec.fd >= 0 && !a->error);
    assert(!strcmp(a->rec.name, "MIN_20250101_000000.wav"));
    assert(rec_write(&a->rec, packed, 480));
    tap(a, KEY_MODE, 1150, wall);
    assert(a->rec.count == 1);
    tap(a, KEY_PLAY, 1200, wall);
    assert(a->state == PAUSED && elapsed_ms(&a->rec) == 10);
    uint64_t end;
    assert(led_state(a, 1200, &end) == 32 && end == 1320);
    assert(led_state(a, 1320, &end) == 0 && end == 1440);
    assert(led_state(a, 1440, &end) == 32 && end == 1560);
    assert(led_state(a, 1560, &end) == 0 && end == 2210);
    tap(a, KEY_MODE, 1300, wall);
    assert(a->rec.count == 2);
    tap(a, KEY_PLAY, 1400, wall);
    assert(a->state == RECORDING);
    assert(rec_write(&a->rec, packed, 960));
    tap(a, KEY_MICMUTE, 1500, wall);
    assert(a->state == IDLE && a->rec.fd == -1 && !a->error && elapsed_ms(&a->rec) == 30);
    assert(led_state(a, 1500, &end) == 0);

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
    puts("PASS REC/PAUSE/MARK/RESUME/STOP, Sony double-blink, exact 8-channel 48 kHz 24-bit PCM and marks");
}

static void verify_framebuffer(App *a)
{
    a->control.menu = false;
    a->state = RECORDING;
    a->rec.bytes = 868ULL * RATE * FRAME;
    a->battery = 86;
    a->storage = 245;
    a->peak = 22000;
    draw_status(a);
    assert(pixels[0][0] == 0 && pixels[300][300] == 0);
    assert(pixels[82][134] == RED && pixels[231][45] == BLUE && pixels[231][275] == MUTED);

    static uint16_t rgb565[HEIGHT][WIDTH];
    Display d = {.map = (unsigned char *)rgb565, .stride = sizeof rgb565[0],
                 .var = {.bits_per_pixel = 16, .red.offset = 11}};
    fb_copy(&d);
    assert(rgb565[0][0] == 0 && rgb565[231][45] == 0xae3f);

    int fd = openat(a->rec.dir, "preview.ppm", O_WRONLY | O_CREAT | O_EXCL, 0644);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "wb");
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
    puts("PASS pure-black 320×320 status renderer, RGB565 conversion, and PPM preview");
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    App a = {.rec = {.fd = -1, .dir = open(argv[1], O_RDONLY | O_DIRECTORY)},
             .pcm.fd = -1, .fb.fd = -1, .rumble = -1, .simulated = true};
    assert(a.rec.dir >= 0);
    verify_power();
    verify_recording(&a);
    verify_framebuffer(&a);
    close(a.rec.dir);
    free(a.rec.marks);
    return 0;
}
C

cc -std=c11 -Os -Wall -Wextra -Werror -I "$PWD" "$work/test.c" -o "$work/test"
TZ=UTC "$work/test" "$work"
printf 'Preview and recording fixtures: %s\n' "$work"
bash "$PWD/test-mode-switch-host.sh"
