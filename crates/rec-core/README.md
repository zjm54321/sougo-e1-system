# rec-core

Shared Standard/Minimal lossless recording storage and a decoupled 6+2 microphone
frontend. Default and `all-native-denoisers` builds encode FLAC in pure Rust;
`--no-default-features --features flac` instead uses system `libFLAC` and
`pkg-config`. Tests require the `flac` CLI.

## Production recorder

```sh
cargo build --release --bin recorder --features all-native-denoisers
recorder --config /var/lib/e1/recorder_config.json \
  --status /run/e1/recorder-status.json \
  --output-dir /var/lib/e1/recordings
```

The binary is also available with default features. Linux capture directly uses
ALSA PCM UAPI (`hw:1,0`, eight channels, S32_LE with 24 significant MSB-aligned
bits), without `libasound`. Hardware spatial processing requires
`/opt/e1/bin/odaslive` (or `odaslive` on PATH); its exact factory configuration
and private loopback ports are saved in the session folder. Native models use
`--models-dir /opt/e1/models`, with `/tmp/opencode/e1-models` as the fallback
when that default directory is absent. Models are SHA-256 verified at load.

The JSON defaults are `{"sample_rate":96000,"save_tracks":"both","denoiser":"off",
"minimal_auto_blank":true}`. Rates 16000, 48000 and 96000, policies both/raw/processed,
and off/gtcrn/ulunas/fastenhancer-t48k/fastenhancer-b16k/fastenhancer-b48k/dfn3
are accepted, including existing UI denoiser aliases. Raw PCM is untouched;
only processed mono is sample-rate converted to/from a model's native rate.
Processed bandwidth follows the model; raw 96-kHz capture retains all 24 bits.
Display blanking remains owned by UI/minimal mode.

Each UTC `YYYYMMDD_HHMMSS` folder contains one-minute lossless 24-bit
`raw_NNNN.flac` and/or `denoised_NNNN.flac` segments and the shared `session.json`.
Same-second directory collisions fail without overwriting recordings. The pure
Rust encoder uses bounded-cost verbatim FLAC (level 0), exact sample counts,
frame CRCs and decoded-PCM MD5. Session metadata includes nullable battery
start/end percentages and connected Wi-Fi SSID/BSSID (`iw dev wlan0 link`,
bounded at startup). Atomic status publishes recording/pause, active-audio
elapsed time, DOA/confidence, dBFS, marks, session path, sample rate and denoiser
at approximately 10 Hz.

SIGUSR1 toggles pause/resume, SIGUSR2 adds a MARK with the current DOA, and
SIGTERM/SIGINT finalize segments and metadata, publish `recording:false` and exit
zero. Control events store nanosecond UTC observation timestamps and
sample-derived relative offsets; pauses exclude captured-but-unsaved audio.
`--mock-secs 1.5` substitutes deterministic, wall-paced eight-channel synthetic
input and the core GCC-PHAT/delay-and-sum frontend (no ALSA or ODAS required).

## Recording contract

```rust
use rec_core::config::{MinimalRecConfig, SavePolicy};
use rec_core::session::{Session, SessionOptions};

# fn example() -> rec_core::Result<()> {
let config = MinimalRecConfig {
    save_policy: SavePolicy::Dual,
    ..MinimalRecConfig::default()
};
let mut session = Session::create_default(SessionOptions {
    config,
    ..SessionOptions::default()
})?;
// For 480 frames at 48 kHz: processed mono has 480 values, raw has 3840.
session.write_audio(Some(&[0; 480]), Some(&[0; 3840]))?;
session.mark(Some(90.0), Some(0.9), Some("speaker".into()))?;
session.pause()?;
session.resume()?;
session.stop(Some(70))?;
# Ok(())
# }
```

Encoder PCM is signed right-aligned 24-bit in `i32`; retain all significant bits.
`s32_msb_to_pcm24` converts a driver confirmed to return MSB-aligned 24-bit S32_LE.
The session API accepts synchronized PCM; the recorder binary owns `hw:1,0` capture.

`MinimalRecConfig::load_default_path` / `save_default_path` use
`/var/lib/e1/minimal_rec.json`. Missing settings use 48 kHz, raw-only, FLAC level
2, auto DSP and 600-second segments. Invalid existing JSON/settings return errors.
Both recording modes use `/var/lib/e1/recordings/YYYYMMDD_HHMMSS_<random-id>/`.

`Session::write_audio(processed, raw_8ch)` requires exactly the enabled streams,
with equal frame counts in dual mode. Raw capture must be archived **before**
calibration/DSP. Processed channels are explicitly one or two. Empty writes do
not create segments. Pause closes a partial segment; resume starts another at the
same active-audio offset. Offsets exclude paused wall time and derive from exact
frame counts, with integer milliseconds only at serialization boundaries.

Each segment is encoded as `.flac.partial`, finished (including FLAC MD5),
fsynced, renamed to `seg_NNNN.flac` / `raw_NNNN.flac`, and its directory fsynced.
SHA-256 and file size describe the finalized file. `session.json` uses a unique
temporary file, file fsync, rename and directory fsync on starts, rolls,
pause/resume, MARKs, stop, and each second of audio.

`Session::recover(folder)` verifies committed hashes, frame counts and formats,
adopts contiguous finalized orphans from the segment-rename/JSON-commit crash
window, and reports (without promoting/deleting) incomplete `.partial` tails.
Run recovery only after capture stops. Earlier committed segments survive a
crash; the active uncommitted tail may be lost. An interrupted dual commit can
leave different durable stream lengths. The report separates the last metadata
checkpoint offset from finalized audio duration; MARKs/events remain preserved
even if their audio fell in the lost tail. Drop does not imply stop.

## Plan B frontend

`ArrayDsp::new(ArrayDspConfig)` processes 10-ms synchronized 8-channel blocks,
returns mono 24-bit PCM and emits `DspTelemetry` every 100 ms.
USB UAC2, BT HFP-HF and recording reuse this same frontend; transport-specific
resampling and device scheduling remain with their adapters.

- Exact stock PDM U-coordinates: `(92.1,32)`, `(46.9,32)`, `(0,32)`, `(0,0)`,
  `(46.9,0)`, `(92.1,0)` mm, centered on the actual centroid.
- Fixed gain, polarity and fractional sample delays precede any spatial stage.
  Default AC107 gain reverses the known -18.06 dB pad. Measured microphone
  sensitivities, polarities and chain delays must be supplied in calibration.
- Six-PDM, 15-pair GCC-PHAT with a 250–4000 Hz localization band; 360-angle
  SRP search and circular temporal smoothing.
- Sample-streaming delay-and-sum, cardioid-weighted directional fusion.
  AC107 phase centers default to an explicitly **unmeasured** `[0,0]`
   approximation and facing +x (top axis); replace with measured phase centers.
- Mono Wiener spectral subtraction with overlapping STFT, followed by a
  voice/noise-gated mono AGC and hard limiter. Music/raw bypass filtering/AGC;
  conference uses wide PDM pickup. No independent channel AGC is ever applied.

`SpatialFrontend` is the ODAS integration boundary; `PostFilter` supports Wiener
and all six native Rust neural denoisers. The resident recorder and UAC2 feeder
use rational sample-rate conversion around each model's native rate. No legacy
C DSP adapter is used.

## Modern ODAS + neural denoising

See [DENOISING.md](DENOISING.md) for the actual ODAS socket/pipe contract,
persisted `DenoiserBackend`, verified official model downloads, real inference
benchmarks and aarch64-musl deployment. `all-native-denoisers` is the default
feature. Optional ONNX reference inference is not used by the resident backend.
Neural model filenames, URLs and SHA-256 values come only from `models.json`.
`E1_MODEL_DIR` overrides the board-derived `/usr/share/e1/models` directory.
`cargo xtask test` prepares verified model fixtures in `.work/models`; the Nix
check and development shell provide immutable model fixtures automatically.

## Validation and benchmark

```sh
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run 'cargo test --manifest-path crates/rec-core/Cargo.toml'
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run 'cargo run --release --manifest-path crates/rec-core/Cargo.toml --example bench_flac'
```

The benchmark measures a single-threaded 10-second 8ch/48kHz/24-bit synthetic
fixture at levels 0, 1, 2, 5, median of three runs; reports packed-24-bit
compression ratio, throughput, both real-time-factor conventions and busy
milliseconds per audio second. Encode initialization, finish and file fsync are
included; fixture generation and SHA-256/session metadata costs are excluded.
Compression depends on real recordings' noise floor. Run the same benchmark on
the Cortex-A35 at 408 MHz to determine its actual single-core budget: host CPU
frequency scaling is not a valid hardware feasibility measurement.

Cross compilation requires target libFLAC and target pkg-config
`PKG_CONFIG_SYSROOT_DIR` / `PKG_CONFIG_LIBDIR`, never host libraries.
