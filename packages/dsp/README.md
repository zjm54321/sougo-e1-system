# sogou-audio-dsp

C11 ALSA/RNNoise 0.2 audio engine for the RK3308 Sogou E1.

```sh
bash packages/dsp/build.sh
bash packages/dsp/build.sh verify
```

Target outputs: `/tmp/opencode/sogou-e1-build/out/sogou-audio-dsp` and
`/tmp/opencode/sogou-e1-build/out/lib/librnnoise.so.0`. Install respectively in
`/opt/sogou/bin/` and `/opt/sogou/lib/`. The host test executable is
`packages/dsp/sogou-audio-dsp-host`; its Nix libraries are only used on the host.
Target RUNPATH is `/opt/sogou/lib`, RNNoise has no RPATH, and both require
at most GLIBC_2.38 (the measured executable requirement remains GLIBC_2.35).
Compilation treats every warning as an error.

## Record or stream

```sh
sogou-audio-dsp --output /data/session.wav --raw-8ch /data/raw.wav \
  --status-file /run/sogou-dsp.json
sogou-audio-dsp --stream-alsa plughw:2,0 --stream-rate 16000
sogou-audio-dsp --output /data/session.wav --stream-alsa plughw:2,0 \
  --stream-rate 48000 --nr off --gain-db 22
sogou-audio-dsp --stream-stdout --stream-rate 16000 > mic.s16le
sogou-audio-dsp --stream-alsa plughw:2,0 --stream-rate 48000 --stream-bits 24
sogou-audio-dsp --stream-stdout --stream-rate 48000 --stream-bits 24 > mic.s24le
```

`--mode auto` is the default. `voice-nr`, `directional`, `conference`, and `hires`
remain accepted, as do `--out`, `--in`, `--raw-out`, and `--no-nr`.
`--nr on|off` defaults to on. `--gain-db` accepts −24..+36 dB and defaults
to +22 dB. AGC targets −16 dBFS RMS with a **+36 dB total gain cap**, as approved
after the initial +30 dB requirement could not lift −50 dBFS to the target.
Neural speech VAD gates AGC increases, with a 200 ms speech hold and smooth
gain transitions; settled silence receives only the fixed input preamp.
The smooth tanh soft knee has unity gain below −3 dBFS and approaches −1 dBFS.

Processed WAV uses uncompressed packed 24-bit PCM: 48 kHz mono for auto,
voice-nr and conference; 48 kHz stereo for directional; 96 kHz stereo for hires.
“Lossless” describes PCM storage, not an unchanged signal: gain, filtering,
beamforming and optional neural suppression deliberately alter audio.
`--raw-8ch` archives input before processing as 8ch/24-bit WAV, at the capture
rate (48 kHz ordinarily, 96 kHz for hires). It preserves 24-bit input exactly;
32-bit input is quantized to 24 bits. Output, raw and MARK sidecar files must
be new; the program refuses existing recording paths. Classic RIFF stops
before 4 GiB with a finalized header and a nonzero exit.

Offline `--in`/`--input` accepts bounded 8ch integer PCM WAV at the mode rate:
16, 24 or 32 bits, including PCM WAVE_FORMAT_EXTENSIBLE. It makes no I2C or
ALSA capture calls. `--realtime` paces offline frames for signal/stream tests.
Playback is enabled only by `--stream-alsa`; simultaneous recording and
streaming are supported. `hires` cannot stream through the 48 kHz bridge.

## Auto scenes and direction

Every 100 ms, 1024-point FFT/GCC-PHAT estimates spectral and spatial features.
Three consecutive matching decisions provide approximately 300 ms hysteresis;
silence holds the prior scene. Filter, spatial-width and neural-wet changes
are smoothed rather than resetting filter state.

* `outdoor_wind`: sub-150 Hz energy fraction >0.55 and reliable speech-band
  pitch periodicity <0.55; 140 Hz second-order Butterworth HPF and full RNNoise.
* `music_live`: sustained envelope, significant >4 kHz energy and tonal
  speech-band spectrum; 20 Hz HPF, wide capture and RNNoise wet mix 0.15.
* `single_voice`: prominent pairwise GCC-PHAT peaks that agree with a plane-wave
  direction; fractional-delay coherent beam and full RNNoise.
* `conference`: diffuse/inconsistent pair peaks; smooth wide all-active-mic
  omni mix and balanced 0.65 neural wet mix.

Auto and conference include all eight channels when the AC107 pair is active;
missing top channels are excluded by the preserved RMS hysteresis.
Voice mode preserves the six-array/top-pair normalized blend.
Directional mode preserves independent top-mic stereo with a 60 Hz HPF.
Hires preserves the 20 Hz stereo path and fallback array mix without RNNoise
or speech AGC; use `--gain-db 0` for unity-gain legacy hires capture.

**DOA geometry remains provisional:** the six array mics are assumed to lie on
a 35 mm radius hexagon and the top pair on a 50 mm x-axis baseline.
No measured hardware coordinates were supplied. `geometry_calibrated:false`
is always emitted. Steering delays come from audio; physical azimuth requires
measured coordinates/orientation. Pair-fit residuals reject diffuse peaks.

The preserved AC107 setup uses `/dev/i2c-1`, address 0x36, `I2C_SLAVE_FORCE`
with ordinary-slave fallback, PLL_CTRL4 0xa0/0x50 at 48/96 kHz and the
existing PDM/ADC clock register sequence. Capture requests exact-rate 8ch
S32_LE on `hw:1,0` or `--device`. Failed configuration is fatal.

## Signals, marks and telemetry

* SIGINT/SIGTERM finalize recordings and flush delayed audio.
* SIGUSR1 pauses; SIGUSR2 resumes. Live capture is dropped while paused.
* SIGRTMIN+1 toggles NR. The neural state stays warm even when bypassed;
  the dry path has matched two-frame delay, so toggles keep the timeline.
* SIGHUP atomically updates `<output>.marks.json`, a JSON array:
  `[{"id":1,"ms":400,"scene":"single_voice","doa_deg":42.0}]`.
  In live or paced-offline mode, `ms` comes from the signal handler's monotonic
  timestamp minus recording start and paused time, at millisecond resolution.
  Unpaced offline processing uses its sample-count timeline. Pauses do not
  advance marks. Without recording, MARK logs that no sidecar is available.

Telemetry is compact single-line JSON every 100 ms of audio (and about
100 ms wall time while paused), also on controls/start/finalization:

```json
{"scene":"single_voice","doa_deg":42,"doa_conf":0.84,"db_fs":-14.2,"peak_pct":68,"nr_on":true,"paused":false,"elapsed_ms":14280,"mark_count":3}
```

Extra compatibility/diagnostic fields include mode/rate/bits/channels, genuine
neural VAD, geometry calibration, top-channel activity, gain and spectral ratios.
`db_fs` is processed latest-frame RMS, not SPL. `noise_db` is a low-VAD
pre-denoiser mixed-level estimate, not an isolated noise measurement.
`--status-file` uses same-directory temporary write, fsync and atomic rename.
Telemetry goes to stdout normally and **stderr with `--stream-stdout`**;
stdout then contains only mono signed little-endian PCM at the selected width.
`--stream-bits 16|24` defaults to 16 for Bluetooth HFP. Selecting 24 uses
packed signed little-endian three-byte PCM (`SND_PCM_FORMAT_S24_3LE` for ALSA),
matching USB UAC2 `c_ssize=3`. Stdout is raw PCM without a WAV header;
48 kHz/24-bit mono contains exactly 144,000 bytes per second.

The 16 kHz stream uses a stateful 127-tap Blackman-windowed sinc and 3:1
decimation; the 48 kHz stream does not resample. The FIR adds 63 input samples
(1.3125 ms). ALSA playback requests a 10 ms latency budget. Source framing
is 10 ms; the pinned RNNoise model adds 960 samples/20 ms lookahead, retained
in the matched dry bypass as well. Startup zeros are omitted and the tail is
flushed, preserving WAV/stream sample counts. This corrects file alignment,
not wall-clock latency. The beam adds eight samples/0.1667 ms.
End-to-end latency below 30 ms is not established by the offline checks:
framing, the neural delay, playback buffering and wireless transport matter.

## Focused validation

`build.sh verify` runs `verify_production.py` using NumPy/SciPy in the existing
Nix build environment. Source/test code and retained fixture/output directories
stay under `packages/dsp/`; only the assigned target binary/library are written under
the shared build output directory.

The bench reports exact commands/exit statuses in `packages/dsp/validation.log` when
redirected there, and metrics in `packages/dsp/validation-report.json`. It checks four
synthetic scenes, −50 dBFS speech gain, limiter, NR on/off, clean linear bypass,
mono 16 kHz PCM/telemetry, runtime pause/toggle and atomic marks.
It processes `/mnt/c/tmp/sogou_noisy_speech.wav` when present, and uses the
separate `/mnt/c/tmp/sogou_clean_speech.wav` reference for an independently
noised eight-channel real Chinese speech measurement. Unavailable fixtures
are recorded as skips, not synthetic substitutes.

Live I2C/ALSA, physical DOA calibration, RK3308 CPU/latency and Bluetooth/USB
transport need device measurements. RNNoise and AGC metrics are fixture-specific.
