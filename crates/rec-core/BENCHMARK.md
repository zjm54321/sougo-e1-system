# Host FLAC benchmark — 2026-12-06

Command (exit **0**):

```sh
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run 'cargo run --release --manifest-path crates/rec-core/Cargo.toml --example bench_flac'
```

Host architecture: **x86_64**. System libFLAC: **1.5.0**. One encoder thread.
10 seconds of 8-channel, 48 kHz, signed 24-bit audio: **11,520,000 packed PCM
bytes**. Fixture combines correlated two-tone audio, per-channel tones and
independent noise, with the AC107 -18.06 dB pad on channels 6–7.
Each row is the median of three runs. Timing includes encoder initialization,
streaming, finish and file fsync; excludes fixture generation, SHA-256 and session
JSON I/O. Compression ratio means raw packed PCM bytes divided by FLAC bytes.

| Level | FLAC bytes | Ratio | FLAC % of PCM | Elapsed s | Frames/s | Packed MiB/s | Audio s / wall s | Wall s / audio s | Busy ms / audio s |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 8329509 | 1.383035 | 72.304766 | 0.037986 | 12636391.750 | 289.224054 | 263.258161 | 0.00379855 | 3.798553 |
| 1 | 8329509 | 1.383035 | 72.304766 | 0.038016 | 12626135.422 | 288.989306 | 263.044488 | 0.00380164 | 3.801638 |
| 2 | 8329509 | 1.383035 | 72.304766 | 0.035986 | 13338659.164 | 305.297680 | 277.888733 | 0.00359856 | 3.598563 |
| 5 | 8211915 | 1.402840 | 71.283984 | 0.041891 | 11458408.305 | 262.262153 | 238.716840 | 0.00418906 | 4.189064 |

Level 2 remains the low-CPU default. This synthetic fixture encoded identically
at levels 0, 1 and 2. Level 5 saved another 117,594 bytes while taking longer.

**408 MHz Cortex-A35 result: unavailable without target execution.** Run this
same benchmark with the device fixed at 408 MHz, recording its governor and
frequency. Its `busy_ms_per_audio_s` directly measures the single-core recording
budget; host-clock scaling would not account for microarchitecture or storage.

## Assigned tests

```sh
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run 'cargo test --manifest-path crates/rec-core/Cargo.toml'
```

Exit **0**, **19 integration tests passed**, zero failures/warnings:
8 DSP tests and 11 recording tests. Coverage includes 0-bit-difference FLAC CLI
decoding, exact segment rotation, pause/resume/MARK offsets, an abrupt subprocess
`_exit(91)` with the encoder live, orphan segment recovery, integrity rejection,
atomic configuration, fixed gain/polarity/fractional-delay calibration, synthetic
six-PDM DOA error below 5° at 0/90/180/270° (plus 37/143°) at all three rates,
10-Hz telemetry, limiting, Wiener continuity/silence and the RNNoise ABI contract.

No target cross-build, hardware/power-cut test, installed RNNoise model test or
ODAS runtime test was assigned/run. The RNNoise test uses an explicit ABI stub.
