# Sogou E1 · Material 3 UI

LVGL **9.2**, 320×320, software-only fbdev renderer. Dark tonal indigo / teal
and crisp light palettes; four independently scrollable pages and a fixed
Material navigation bar. English Montserrat labels and LVGL symbol glyphs only.

## Build and preview

```sh
cd /home/ming/sogou-e1-debian13/ui
bash scripts/build-ui.sh cross
bash scripts/build-ui.sh host
```

LVGL is read from `/tmp/opencode/sogou-e1-build/lvgl` and never modified.
Override `LVGL_DIR`, `UI_OUT`, or `UI_JOBS` as needed. Target executable:
`/tmp/opencode/sogou-e1-build/out/sogou-m3-ui`. The build script clears Nix
RPATH injection and sets `/lib/ld-linux-aarch64.so.1` for standard Debian.
Only libc / libm / libpthread are runtime libraries. RUNPATH is removed with
`patchelf` after linking; the target never needs a Nix store.

Host smoke test writes `m3_preview.ppm`, previews of each of the four pages,
and `m3_preview_light.ppm` in the output directory. These are real LVGL
software-rendered frames, with clearly identified mock telemetry on hardware
pages; smoke mode never opens inputs, writes sysfs, runs helpers or power actions.

```sh
sogou-m3-ui --smoke-test --page 1 --preview /tmp/hardware.ppm
sogou-m3-ui --light                 # live device, light palette
```

## Run on Debian 13 aarch64

Install the binary as `/usr/local/bin/sogou-m3-ui` and run it as root, or grant
the necessary framebuffer/input/sysfs and system-power permissions. Optional
helper packages: `alsa-utils` for live volume, tone and device enumeration;
`network-manager` for Wi-Fi scans. Missing nodes/helpers produce an on-screen
notice and do not terminate the UI. No external font or image files are needed.
Ensure this program is the sole framebuffer owner and hardware power-key policy
owner (disable another service's handling of the same keys).

- fbdev automatically chooses RGB565 or XRGB8888 and honors framebuffer stride.
- Input discovery uses `EVIOCGBIT` and `EVIOCGNAME`, with absolute-axis scaling,
  multitouch tracking, nonblocking event reads and bounded per-poll work.
- VOL+/VOL- adjust a discovered playback-volume ALSA simple control in 5% steps.
- A PWR press shorter than 800 ms blanks/restores the backlight. Touch wakes;
  the wake gesture is consumed to prevent an accidental action. A long press is
  intentionally not mapped to a shutdown. All six key events appear live.
- Timeout is 0 (never) or 30–300 seconds, default 120 seconds. The brightness
  slider has a 1% floor; only an explicit sleep operation sets brightness to 0.
  The LVGL refresh timer is paused while asleep.
- FF_RUMBLE is never started at launch. Explicit tests upload and play a bounded
  80 ms effect; shutdown stops/removes the effect and restores a sleeping screen.
- Rainbow is a modest 600 ms sysfs preset cycle, not a CPU-heavy animation.
- Stats, audio enumeration, test tones and Wi-Fi run on a helper worker. ALSA
  volume has a separate coalescing worker so scans never delay live VOL keys.
  Subprocesses have output limits and deadlines; no worker touches LVGL.
- Reboot, `reboot loader`, and poweroff require a second tap within 4 seconds.
  Loader support depends on the device reboot command/kernel implementation;
  failure is reported, never silently substituted with an ordinary reboot.

SIGINT / SIGTERM cleanly stop the worker, turn off app-controlled LEDs and
rumble, and restore backlight if the app put it to sleep. Settings are
session-local; the application does not rewrite system configuration.
