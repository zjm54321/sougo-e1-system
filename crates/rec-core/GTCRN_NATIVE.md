# Native GTCRN — 2026-12-06

The official SHA-pinned `gtcrn_simple.onnx` now runs through a specialized
pure-Rust engine, retaining `gtcrn`/tract as the reference. Select
`DenoiserBackend::GtcrnNative` (JSON `gtcrn_native`) or CLI `--backend gtcrn-native`.
`all` runs every compiled-in neural backend in separate processes.

## Implementation

- Load-time-only, zero-dependency protobuf initializer/graph reader; SHA-256
  `b4718df6228e7bdf1a8a435cf98f838636eb2fd331acabf86ba87c5192ebcb87`.
  Weights remain external, not embedded.
- Exact export: **415 nodes**, **48,228 float initializer elements** (including
  fixed ERB banks and BN statistics), **433 value-shape records**; 11 Conv,
  11 ConvTranspose, 14 GRU, 12 MatMul, 11 BatchNormalization and 15 PReLU.
- Frequency-major contiguous channel kernels; encoder BN is already folded in
  the ONNX export, decoder BN is folded while loading (epsilon `1e-5`).
- Sparse exact ERB compression/decompression, SFE, two encoder convolutions,
  three encoder and three decoder GTConv/TRA blocks, two grouped dual-path GRUs,
  two final transposed convolutions, skip connections and complex masking.
- ONNX GRU z/r/h gate ordering, linear-before-reset, bidirectional intra-GRU and
  persistent inter-GRU; full 33×16 LayerNorm with epsilon `1e-8`.
- AArch64 baseline NEON `vfmaq_f32` dot products, x86-64 baseline SSE2 dot
  products, portable scalar fallback. No approximate sigmoid/tanh.
- Fixed 512-point Radix4 sqrt-Hann STFT/ISTFT, 256-sample hop at 16 kHz.
  Direct FFT construction removes unused general-planner code from the ELF.
- All weights, state and workspaces allocated at load; **zero heap allocations**
  across 64 audio-frame calls and arbitrary 137-sample block processing,
  verified by a thread-local counting allocator.

Exact graph, all float initializer dimensions, ONNX value shapes and attributes:

```sh
nix-shell -p rustc cargo stdenv.cc --run \
  'cargo run --manifest-path crates/rec-core/Cargo.toml --no-default-features --example inspect_gtcrn -- /tmp/opencode/e1-models/gtcrn_simple.onnx'
```

Spectrum API: `gtcrn_native::GtcrnNative::load(path)` /
`process_spectrum(&mut bins)`. Audio API:
`gtcrn_native::GtcrnNativeAudio::load(cache)` /
`process_frame(input, output)` or `process_native_hop(input, output)`.
The `PostFilter` implementation buffers arbitrary blocks using fixed arrays,
with one-hop priming, no worker thread and no block allocations.

## Tests and host measurement

```sh
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run \
  'cargo test --manifest-path crates/rec-core/Cargo.toml -- --nocapture'
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run \
  'cargo run --release --manifest-path crates/rec-core/Cargo.toml --example bench_denoiser -- --backend all --seconds 10'
```

Both commands exited **0**, with **zero warnings**. All **26 tests** passed.
Mandatory 64-frame same-stream audio parity:

- Maximum absolute difference: **8.754432e-8** (limit `<1e-3`).
- Worst-frame RMS difference: **4.820807925432459e-8** (limit `<1e-4`).
- Frame-processing and arbitrary-block heap allocations: **0**.

Intel Core i5-13600KF / Linux x86-64, Rust 1.99.1, release;
625 measured hops = 10 seconds, 32 warmup hops, identical deterministic noisy
multi-tone fixture, complete STFT + neural forward + synthesis:

| Backend | Mean ms/frame | RTF | Load ms | Peak RSS KiB |
|---|---:|---:|---:|---:|
| GTCRN native | 0.1840121424 | 0.0115007589 | 0.907047 | 6984 |
| GTCRN tract 0.21.4 | 7.0526246016 | 0.4407890376 | 707.872296 | 28632 |

Native is **38.33× faster**, meeting the assigned `≥20×`, `RTF<0.02`,
`load<50 ms` and `peak RSS<10 MiB` host targets.
Native p50/p95/max = 0.177953/0.226879/0.378195 ms.
Output-energy checksums: native 0.7574943966733544;
reference 0.7574929875162006. This fixture measures throughput, not speech quality.

The unchanged DFN3 reference also ran under `all`: 2.134286673 ms/frame,
RTF 0.2134286673, load 406.592496 ms, peak RSS 112632 KiB.
DFN3 native implementation remains assigned separately.

## Static Cortex-A35 artifact

The originally supplied flags (`-C lto=fat` alone) failed with exit **101**:
`options -C embed-bitcode=no and -C lto are incompatible`.
Corrected build, preserving Cortex-A35 / opt-level 3 / fat LTO:

```sh
nix-shell -p rustup zig cargo-zigbuild --run \
  'CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C target-cpu=cortex-a35 -C opt-level=3 -C lto=fat -C embed-bitcode=yes -C strip=symbols -C panic=abort -C codegen-units=1" rustup run 1.99.1 cargo zigbuild --release --manifest-path crates/rec-core/Cargo.toml --example bench_denoiser --no-default-features --features gtcrn-native --target aarch64-unknown-linux-musl'
nix-shell -p file binutils --run \
  'file crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser; stat -c "%s bytes" crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser; readelf -h -l -d crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser'
```

Build and ELF checks exited **0**. Artifact:
`crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser`.
Size **585,352 bytes**; stripped little-endian ELF64 **EXEC / AArch64**;
statically linked, no `INTERP`, no dynamic section or dynamic dependencies.
No tract, DFN3, FLAC or C++ inference dependency in this build.
Zig emits one external toolchain warning:
`linker stderr: ignoring deprecated linker optimization setting "1"`.

Ready for the device owner:

```sh
adb push crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser /data/local/tmp/bench_denoiser
adb push /tmp/opencode/e1-models/gtcrn_simple.onnx /data/local/tmp/e1-models/
adb shell 'chmod 755 /data/local/tmp/bench_denoiser'
adb shell '/data/local/tmp/bench_denoiser --backend gtcrn-native --seconds 30 --cache /data/local/tmp/e1-models'
```

Skipped: on-device timing and ARM-side numerical/allocation tests; the parent
owns hardware deployment. Host results and cross-build do not supply those measurements.
