# Linux 6.12 AC107 port

Source fetched from `niguang1/Tina-linux-T113`, `sound/soc/codecs/ac107.{c,h}`.
The original GPLv2 sources are preserved in `vendor/`. SHA-256:

- `ac107.c`: `7abe6dee49b90126de45ea432392acf11b8deb6445d3200e5a045a2c3f0927df`
- `ac107.h`: `ce55cf59cad0925a88855517cd15cf7d8b19697ff17dee1e13213b3967c0f5cf`

The port retains register definitions, analog initialization, channel mapping,
and rate encodings, and replaces Sunxi GPIO/platform assumptions, global client
arrays, raw debug sysfs, and obsolete I2C callbacks with per-device regmap,
managed supplies/reset, standard controls, and Linux 6.12 component APIs.
Only the E1's single stereo chip, I2S/left-justified slave mode and external
256fs MCLK are supported. The unused multi-chip/PLL/DMIC modes are not advertised.
Capture uses fixed 32-bit slots and 16/24/32-bit samples. Hardware audio testing
is required; the reference DTs do not identify the AC107 serial wiring.
