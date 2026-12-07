# ODAS 6+2 and switchable AI denoising

## Configuration and model provenance

`MinimalRecConfig::denoiser_backend` and `DspConfig::denoiser_backend` serialize
as `off`, `gtcrn`, `gtcrn_native`, `deep_filter_net3_ll`, or `wiener`. Old settings default to
Wiener. `ArrayDspConfig::from_minimal` applies persisted selection;
`ArrayDsp::set_denoiser(backend, cache)` switches at a frame boundary. A failed
load leaves the current backend installed. Changing backend does not alter raw
eight-channel archival. Music/raw scene modes still bypass mono filtering/AGC.

GTCRN requires **16 kHz**; DFN3-LL requires **48 kHz**. Off/Wiener support the
existing 16/48/96 kHz rates. Neural selection at the wrong rate returns an
actionable error: adapters must explicitly choose the native rate or resample.
The shipped ODAS configuration is 48 kHz and therefore directly pairs with
DFN3-LL. To pair it with GTCRN, change raw and both SSS rates to 16000 and their
hop sizes to 160; the ODAS internal analysis rate remains 16000.

`onnx` and `gtcrn-native` are enabled by default, alongside `flac`. `--no-default-features` retains
Off/Wiener and ODAS without neural dependencies or FLAC linkage. To preserve
recording but omit neural inference, use `--no-default-features --features flac`.
The standalone neural benchmark needs only `--no-default-features --features onnx`.
For the allocation-free GTCRN engine without tract or FLAC, use
`--no-default-features --features gtcrn-native` and benchmark `--backend gtcrn-native`.
See [GTCRN_NATIVE.md](GTCRN_NATIVE.md) for parity, host measurements and the
585,352-byte static Cortex-A35 build.

Official pinned model URLs, SHA-256 hashes, sizes, formats and licenses are in
[`models.json`](models.json). Download/cache without committing binary weights:

```sh
# Requires curl, jq and sha256sum.
bash crates/rec-core/examples/fetch_models.sh
# Optional explicit cache:
bash crates/rec-core/examples/fetch_models.sh /path/to/models
```

Existing cache files and downloads must match the manifest hashes. Neural
audio adapters verify hashes again before import. `GtcrnModel::load(path)` is
the lower-level spectrum adapter for alternative compatible ONNX exports;
the manifest-controlled audio adapter uses the official `gtcrn_simple.onnx`.
This is the simplified streaming export of the upstream DNS3 checkpoint.

GTCRN retains `conv_cache`, `tra_cache` and `inter_cache` after every 256-sample
hop. Its actual 512-point sqrt-periodic-Hann STFT, complex-spectrum inference,
Hermitian synthesis and overlap-add run in Rust. DFN3-LL uses the pinned
**official** libDF pure-Rust tract-pulse implementation for all three ONNX
graphs, recurrent state, 32-band ERB normalization, 960-point STFT and
order-5/96-bin complex deep filtering. No ONNX Runtime, Python or model embedding
is required.

The tract family is coherently pinned to **0.21.4**. Later 0.21 versions changed
`ndarray` and `Graph::symbol_table` incompatibly with the pinned official libDF.
The crate-local `Cargo.lock` is retained for reproducible benchmark/cross builds.
This tract version has non-Send `Rc`/operator state. The Send `PostFilter`
adapter constructs and owns inference on one worker thread with bounded
one-frame handoffs; it does not use an unsafe Send assertion. Native-hop
benchmarking measures inference directly, excluding worker scheduling/copies.
The 10-ms audio adapter adds one hop of initial priming to model STFT delay
(GTCRN total 32 ms; DFN3-LL total 20 ms with the shipped zero-lookahead model).

## Real ODAS integration

[`config/e1_e1_odas.cfg`](config/e1_e1_odas.cfg) is ODAS **libconfig**, not
a JSON approximation. It selects `sst` Kalman tracking and `sss` **dmvdr**;
`dds` and `dgss` are accepted geometric alternatives. The external AI filter
consumes the **separated** stream, not ODAS's legacy postfilter stream.

- PDM channels 0..5 use the exact six factory U-coordinates, centered around
  `(46.3333333333333,16)` mm and converted to metres. `(0,0,1)` direction and
  `(180,180)` ODAS half-angles give full 360° omnidirectional coverage.
- AC107 channels 6..7 face `(1,0,0)`, with narrower `(60,120)` cones.
  ODAS's cone is a logistic directivity approximation, not an exact cardioid.
  Core calibration reverses the known **-18.06 dB** pad with **+18.06 dB** gain,
  before ODAS. There is no invented ODAS sensitivity key or second compensation.
- Top phase-center positions are explicitly **configurable, unmeasured
  centroid placeholders**. Measure/replace them before precision DOA deployment.
  Pickup-cone limits likewise remain a model, not measured polar calibration.
- One tracked source ensures separated PCM slot 0 matches SST JSON `src[0]`.
  More simultaneous sources require a separately designed slot-aware interface.

Core listens on loopback **9002 raw**, **9000 SST**, **9001 SSS**. ODAS is the
TCP client for all three, including its raw input. Example composition:

```rust
use std::{path::Path, process::Command, time::Duration};
use rec_core::{
    array_dsp::{ArrayDsp, ArrayDspConfig},
    config::DenoiserBackend,
    denoiser::create_post_filter,
    odas::{OdasConfig, OdasListeners, FACTORY_CONFIG},
};

# fn connect() -> Result<(), Box<dyn std::error::Error>> {
let odas_config = OdasConfig::parse(FACTORY_CONFIG)?;
let listeners = OdasListeners::bind(&odas_config)?; // bind BEFORE launching
let mut child = Command::new("odaslive")
    .args(["-c", "crates/rec-core/config/e1_e1_odas.cfg"])
    .spawn()?;
let frontend = match listeners.accept(Duration::from_secs(10)) {
    Ok(frontend) => frontend,
    Err(error) => {
        child.kill()?;
        child.wait()?;
        return Err(error.into());
    }
};
let config = ArrayDspConfig {
    denoiser_backend: DenoiserBackend::DeepFilterNet3Ll,
    ..Default::default()
};
let filter = create_post_filter(config.denoiser_backend, config.sample_rate_hz,
    Path::new("/tmp/opencode/e1-models"))?;
let mut dsp = ArrayDsp::with_backends(config, Box::new(frontend), filter)?;
// Archive untouched raw capture, then feed dsp.process(&raw_24bit_frame)
// every 10 ms. The application owns child lifecycle and device capture.
# let _ = (&mut dsp, &mut child);
# Ok(())
# }
```

Raw and separated transports are signed **S32_LE**, eight-channel interleaved
input and mono output, normalized by `2^31`. SST is real ODAS pretty-printed,
concatenated JSON; fragmented objects/PCM samples are buffered. Track IDs,
activity and xyz yield live azimuth/confidence for existing DSP telemetry.
DOA older than 500 ms becomes unconfident. PCM buffering is independent of JSON
framing and includes exactly 30 ms startup priming; after priming, underrun,
EOF, malformed JSON, reversed timestamps and 200-ms queue overflow are errors.
Caller must service ODAS at real-time cadence; `process` never blocks waiting
for separated samples or replaces missing audio with a fake beamformer.

For FIFOs, configure ODAS's corresponding interfaces as `type="file"` with
explicit paths, open the endpoints concurrently, and pass **nonblocking**
readers/writer to `OdasFrontend::from_io(rate, raw_writer, sst_reader, sss_reader)`.
The core does not silently open blocking FIFOs or spawn a subprocess.

## Tests and real host benchmark

```sh
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run \
  'cargo test --manifest-path crates/rec-core/Cargo.toml'
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run \
  'cargo run --release --manifest-path crates/rec-core/Cargo.toml --example bench_denoiser -- --backend all --seconds 10'
```

The CLI imports real verified weights. It emits **RTF = wall seconds / actual
audio seconds**, mean/p50/p95/max milliseconds per native hop, model-load time,
Linux RSS baseline/warm/delta and process peak RSS. `all` launches an isolated
process per model so peaks are not inherited. Fixture generation, model load and
32-hop warmup are outside the timer; streaming STFT/neural/synthesis, checksum
and timing overhead are inside. Input is a deterministic noisy multi-tone
fixture, not a speech-quality test.

DFN3's normal LSNR policy can correctly silence this non-speech fixture. To
measure **all neural stages**, the benchmark explicitly uses LSNR thresholds
`(-100,100,100)` dB instead of normal `(-10,30,20)` dB. It never fabricates
timings or swaps a failed backend for Wiener. Import/inference errors retain
tract's node/operator context and produce a nonzero exit status.

### Measured host results — 2026-12-06

Intel Core i5-13600KF, x86_64 Linux; rustc 1.99.1, release profile, tract 0.21.4.
The command above exited **0**. Each model processed exactly 10.0 seconds after
32 warmup hops, in an isolated process:

| Model | Rate / hop | Frames | Wall seconds | RTF | Mean ms/hop | p95 ms/hop | Warm RSS KiB | Peak RSS KiB |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| GTCRN | 16000 / 256 | 625 | 4.388785701 | 0.4388785701 | 7.0220571216 | 7.711233 | 29056 | 29056 |
| DFN3-LL | 48000 / 480 | 1000 | 2.113161697 | 0.2113161697 | 2.113161697 | 2.577206 | 95700 | 112848 |

GTCRN p50/max = 6.919446/10.005719 ms; load = 723.116805 ms; RSS baseline/delta =
4536/24520 KiB; finite nonzero output-energy checksum = 0.7574929875162006.
DFN3-LL p50/max = 2.04988/3.639674 ms; load = 426.223167 ms; RSS baseline/delta =
4472/91228 KiB; output-energy checksum = 0.05093655467915435.

Both official models imported and ran without unsupported operators. The initial
normal-gating DFN3 experiment silenced the non-speech fixture; the all-stage
measurement above disables LSNR early exits as disclosed, rather than reporting
encoder-only timing or fabricated speech output.

The assigned `cargo test` command exited **0**: all **19 existing + 5 new = 24**
integration tests passed (8 array DSP, 11 recording, 2 backend selection, 3 ODAS
config/fragmented JSON/PCM tests) in that earlier reference-only run.
The default suite now additionally runs mandatory native/reference streaming
parity and zero-allocation tests; it requires the pinned GTCRN model in the
default cache (missing weights fail, rather than silently skipping parity).

## Cross-compile and run on E1 Recorder

Use a musl target so Android does not need the host's glibc/FLAC/ONNX libraries.
The benchmark intentionally omits the `flac` feature; full recording builds
still require **target** libFLAC and target pkg-config configuration.

```sh
nix-shell -p rustup zig cargo-zigbuild --run \
  'rustup toolchain install 1.99.1 --profile minimal --target aarch64-unknown-linux-musl'
nix-shell -p rustup zig cargo-zigbuild --run \
  'CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C target-cpu=cortex-a35" rustup run 1.99.1 cargo zigbuild --release --locked --manifest-path crates/rec-core/Cargo.toml --example bench_denoiser --no-default-features --features onnx --target aarch64-unknown-linux-musl'

adb shell 'mkdir -p /data/local/tmp/e1-models'
adb push crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser /data/local/tmp/bench_denoiser
adb push /tmp/opencode/e1-models/gtcrn_simple.onnx /data/local/tmp/e1-models/
adb push /tmp/opencode/e1-models/DeepFilterNet3_ll_onnx.tar.gz /data/local/tmp/e1-models/
adb shell 'chmod 755 /data/local/tmp/bench_denoiser'
adb shell '/data/local/tmp/bench_denoiser --backend all --seconds 30 --cache /data/local/tmp/e1-models'
```

Only an actual device run determines the 4×Cortex-A35 runtime budget. Host RTF
is measured independently; no host-to-A35 performance extrapolation is used.

### Verified cross-build

The exact cross-build command above exited **0** with rustup 1.99.1,
cargo-zigbuild 0.23.4 and Zig 0.17.1. `file` and `readelf -h/-l/-d` confirmed a
stripped, little-endian, statically linked **AArch64 ELF64 executable**, with no
interpreter or dynamic section. Zig emitted only:
`linker stderr: ignoring deprecated linker optimization setting "1"`.
The standalone target needs no libFLAC or ONNX runtime shared library.

Skipped: on-device timing and actual ODAS/hardware capture execution. The
assigned lane validates host inference, transport parsing and cross-compilation;
the deployment commands above are ready for the device owner.
