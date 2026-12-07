# FastEnhancer and UL-UNAS native engines

## Implementation

`FastEnhancerNative::load(backend, cache)` handles `FastEnhancerT48k`,
`FastEnhancerB48k`, and `FastEnhancerB16k` with one parameterized engine.
`UlUnasNative::load(cache)` handles the official simplified streaming DNS3
checkpoint. Models stay in `/tmp/opencode/e1-models/`; filenames, URLs,
sizes, and SHA-256 pins are in `models.json`. No model binaries are embedded.

`native_graph.rs` reuses `gtcrn_onnx.rs` for FLOAT initializers and supplements
it with static shape, integer parameter, and attribute parsing. Load-time
lowering creates fixed tensor slots, broadcast/transpose/slice/pad mappings,
packed matrix rows, convolution gather mappings, and recurrent scratch.
Convolution BatchNorm is folded at load time, including BN after temporal
ConvTranspose output slicing. Dot products use AArch64 `vfmaq_f32`,
x86-64 baseline SSE2, or a portable Rust fallback. No tract dependency is
enabled by `all-native-denoisers`.

`native_audio.rs` preallocates FFT scratch and all streaming/block queues.
All four `process_frame()` implementations and arbitrary-block adapters
allocate zero times, including their first call. No resampling or band
splitting is performed. Existing `gtcrn_native.rs` and `dfn3_native.rs` were
not edited.

Framing verified from:

- FastEnhancer source at
  `aask1357/fastenhancer@85d98a689a85b956dec384f258b075859ca50263`,
  `functional/audio_modules.py` (`ONNXSTFT`) and the default model:
  periodic Hann, unnormalized forward FFT, normalized inverse FFT,
  window-square COLA synthesis, zero-initialized analysis/synthesis history.
  48k uses FFT/hop 1024/512; DNS16k uses 512/256.
- UL-UNAS source at
  `Xiaobin-Rong/ul-unas@00f7c700da43d38347f30a6ccebd86fcbc798e07`,
  `ulunas_onnx/stream/ulunas_stream.py`: periodic Hann, FFT/hop 512/256,
  centered reflection at startup, window-square-normalized overlap-add.
  The first output hop is latency silence. Explicit graph caches contain
  5358 convolution, 402 TFA, and 1056 inter-GRU values.

Both spectral and native-hop APIs advance the same recurrent state; use one
input interface per stream. The arbitrary-block adapter adds one hop of
queue latency. End-of-stream flushing is not part of the existing `PostFilter`
interface.

## Assigned validation

### Full crate tests

```sh
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run 'cargo test --manifest-path crates/rec-core/Cargo.toml'
```

**Exit 0: 32 tests passed (28 existing + 4 new), 0 ignored, 0 warnings.**
Each new test checks 64 streaming audio and independent spectral frames,
all explicit recurrent caches, silence/resumption, and zero heap
allocations in native audio/spectral processing and arbitrary blocks.

| Model | Maximum audio diff | Maximum spectral diff | Maximum cache diff | Native allocations |
|---|---:|---:|---:|---:|
| FastEnhancer T48k | 1.6018748e-7 | 4.2840838e-7 | 8.165836e-6 | 0 |
| FastEnhancer B48k | 8.940697e-8 | 6.631017e-7 | 7.8082085e-6 | 0 |
| FastEnhancer B16k | 1.5366822e-8 | 1.5497208e-6 | 6.914139e-6 | 0 |
| UL-UNAS 16k | 4.656613e-7 | 4.9322844e-6 | 1.5449524e-4 | 0 |

All audio and spectral results meet the target `<1e-5`; all cache results
meet the mandatory `<1e-3`. Reference inference runs the official weights
through tract, not native kernels. tract 0.21.4 incorrectly requires Pad's
optional third input; the reference materializes the ONNX-defined default
zero in memory before import. Cached model bytes remain unchanged.

The first test attempt exited 101 due to this tract Pad importer issue and
BN folding through UL-UNAS temporal slices; both were repaired before the
passing run.

### Host release benchmark

```sh
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run 'cargo run --release --manifest-path crates/rec-core/Cargo.toml --example bench_denoiser -- --backend all --seconds 10'
```

**Exit 0, 0 warnings; x86-64 host.** Isolated process per backend, 32 warmup
hops, deterministic noisy multitone fixture. The 48k models process 938 hops
(10.005333333333333 s); 16k models process 625 hops (10 s).

| Backend | Mean ms/hop | p50 ms/hop | p95 ms/hop | RTF | Load ms | Warm RSS KiB |
|---|---:|---:|---:|---:|---:|---:|
| GTCRN native | 0.1825511712 | 0.177872 | 0.206444 | 0.0114094482 | 0.894098 | 7336 |
| UL-UNAS native | 0.7059576384 | 0.684609 | 0.859537 | 0.0441223524 | 19.746516 | 16372 |
| FastEnhancer T48k | 0.5016042217484009 | 0.478060 | 0.651851 | 0.047025395788912586 | 9.925199 | 12520 |
| FastEnhancer B16k | 0.7174177632 | 0.698541 | 0.835357 | 0.0448386102 | 11.339480 | 12720 |
| FastEnhancer B48k | 1.3939035095948826 | 1.352135 | 1.595796 | 0.13067845402452027 | 20.459968 | 18288 |

All new engines emitted finite nonzero audio. UL-UNAS is approximately
3.87× slower per hop than the existing specialized GTCRN implementation on
this host; the shared fixed-buffer lowering preserves the full official
graph but is not yet as tightly fused as GTCRN. RSS includes fixtures and
allocator-retained load-time buffers.

The existing `all` benchmark modes were preserved:

| Existing backend/mode | Mean ms/hop | RTF | Warm RSS KiB |
|---|---:|---:|---:|
| DFN3 native, official gating | 0.201304903 | 0.0201304903 | 89716 |
| DFN3 native, full stages | 1.694105819 | 0.1694105819 | 89660 |
| GTCRN tract | 7.4062364208 | 0.4628897763 | 28776 |
| DFN3 tract, official gating | 0.239525263 | 0.0239525263 | 95508 |
| DFN3 tract, full stages | 1.639056226 | 0.1639056226 | 96284 |

Existing official DFN3 gating yields zero audio on this fixture; full-stage
DFN3 runs produce nonzero audio. Fixture timing is not a speech-quality score.

### Static stripped Cortex-A35 binary

```sh
nix-shell -p rustup zig cargo-zigbuild --run 'CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C target-cpu=cortex-a35 -C opt-level=3 -C lto=fat -C embed-bitcode=yes -C strip=symbols -C panic=abort -C codegen-units=1" rustup run 1.99.1 cargo zigbuild --release --manifest-path crates/rec-core/Cargo.toml --example bench_denoiser --no-default-features --features all-native-denoisers --target aarch64-unknown-linux-musl'
```

**Exit 0.** One external Zig/LLD warning:
`linker stderr: ignoring deprecated linker optimization setting "1"`.
The first build attempt exited 101 because `storage::sha256_file` was gated
to FLAC/ONNX; the gate now also enables it for the two new native features.

Output:
`crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser`

- Exact ELF size: **903056 bytes** (881.890625 KiB).
- `file`: ELF 64-bit LSB executable, ARM aarch64, statically linked, stripped.
- `readelf -h -l -d`: AArch64 `EXEC`, no interpreter, no dynamic section.
- Build fingerprint enables exactly `all-native-denoisers`, `dfn3-native`,
  `fastenhancer-native`, `gtcrn-native`, `ulunas-native`.
- Library dependencies: thiserror, rustfft, serde, build script, serde_json,
  sha2, chrono, flate2, tar. **No tract or deep_filter**.
- Fingerprint records all requested Cortex-A35, optimization, LTO,
  embedded-bitcode, stripping, panic-abort, and codegen-unit flags.

Artifact inspection:

```sh
stat -c '%s' crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser
nix-shell -p file binutils --run 'file crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser; readelf -h -l -d crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser'
```

Both exit 0. Initial bare `file`/`readelf` lookup failed because these tools
were outside PATH; the Nix-shell inspection above succeeded.

No unrelated validation or target-device execution was run. AArch64 runtime
latency and NEON numerical parity on hardware remain unmeasured.
