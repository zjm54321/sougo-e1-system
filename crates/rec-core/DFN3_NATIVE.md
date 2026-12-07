# DeepFilterNet3-LL native engine

The official 48 kHz model is loaded from
`/tmp/opencode/e1-models/DeepFilterNet3_ll_onnx.tar.gz`, SHA-256
`5998e58e8ba0e09bb76986ef97b84afa065a571ef282d4a1222f341e3251cf3a`.
The native loader verifies this digest before specializing the graph.
Weights remain external to the executable.

## Complete graph audit

All **483 nodes** were inspected: encoder 223, ERB decoder 141, DF decoder 119.
The complete per-node input/output, attribute, initializer-dimension and declared
shape dumps are in `target/dfn3-inspect/tmp/export/{enc,erb_dec,df_dec}.txt`.
ONNX's symbolic declared output widths are resolved below for a batch-one,
one-frame streaming invocation.

| Operation | Encoder | ERB decoder | DF decoder |
|---|---:|---:|---:|
| Constant | 94 | 53 | 45 |
| ConstantOfShape | 7 | 3 | 2 |
| Shape | 9 | 6 | 8 |
| Gather | 7 | 8 | 5 |
| Unsqueeze | 7 | 8 | 9 |
| Concat | 15 | 8 | 9 |
| Reshape | 20 | 9 | 9 |
| Slice | 11 | 6 | 7 |
| Transpose | 10 | 5 | 4 |
| Cast | 6 | 2 | 1 |
| Pad | 6 | 2 | 1 |
| Conv | 11 | 9 | 2 |
| ConvTranspose | 0 | 2 | 0 |
| Einsum / GroupedLinear | 3 | 2 | 3 |
| GRU | 1 | 2 | 3 |
| Squeeze | 1 | 2 | 3 |
| Add | 3 | 4 | 3 |
| MatMul / Linear | 1 | 0 | 1 |
| ReLU | 9 | 9 | 2 |
| Sigmoid | 1 | 1 | 1 |
| Tanh | 0 | 0 | 1 |
| Mul | 1 | 0 | 0 |

**No BatchNorm, LayerNorm or PReLU nodes exist in this export.** PyTorch already
folded every BatchNorm into the `onnx::Conv_*` initializer weights and biases.
The loader uses those folded affine tensors directly; there is no second BN pass.
Shape/constant/layout nodes become fixed dimensions, frequency-major layouts and
causal ring-buffer addressing, with no runtime graph interpreter.

Encoder input shapes are `[1,1,1,32]` ERB and `[1,2,1,96]` complex features.
Outputs are `e0=[1,64,1,32]`, `e1=[1,64,1,16]`,
`e2=e3=[1,64,1,8]`, `c0=[1,64,1,96]`, `emb=[1,1,512]`,
`lsnr=[1,1,1]`. ERB decoder returns `[1,1,1,32]`; DF decoder returns
`coefs=[1,1,96,10]`. The auxiliary `df_fc_a` linear/sigmoid output `302`
is pruned by the reference's `coefs` outlet and is likewise not executed natively.

All six GRUs are **dense**, unidirectional 512→512, not grouped GRUs.
Each has `W=R=[1,1536,512]`, `B=[1,3072]`,
`hidden_size=512`, `linear_before_reset=1`, ONNX gate order z/r/h.
SqueezedGRU consists of grouped input projection, ReLU, dense GRU(s), and,
where present, grouped output projection plus ReLU.
The encoder and two ERB GRU weights are Constant attributes; the three DF GRUs
use initializers. Both are decoded by the unchanged shared protobuf reader.
Grouped weights use `btgi,gih->btgh`, with no group shuffle.

## Exact neural-kernel MACs per full frame

One MAC denotes one weight-product accumulated by a convolution or matrix
kernel, independently of SIMD width. Generic convolution includes products
against its padded zeros; vectorized depthwise kernels skip out-of-range spatial
positions. This counts precisely the steady-state native kernel work, excluding
bias/activation/residual/gate arithmetic, FFT, normalization, and complex filtering.
Temporal history is retained even when initially zero. Disabled LSNR executes
every listed layer on every non-silence-skipped 10 ms frame.

Dimensions below are frequency×channels; convolution weights are
`[out,in/group,time,freq]`. Transpose layers are depthwise with weights
`[in,out/group,1,3]`, stride `[1,2]`, padding `[0,1,0,1]`, output padding `[0,1]`.
All other convolutions have dilation `[1,1]`; frequency padding is one for
three-bin kernels and zero otherwise. Temporal kernels are causal.

| Stage / layer | Input → output; weight shape / groups | MACs/frame |
|---|---|---:|
| enc erb_conv0 | 32×1 → 32×64; 64×1×3×3 / 1 | 18,432 |
| enc erb_conv1 depth | 32×64 → 16×64; 64×1×2×3 / 64 | 6,016 |
| enc erb_conv1 point | 16×64 → 16×64; 64×64×1×1 / 1 | 65,536 |
| enc erb_conv2 depth | 16×64 → 8×64; 64×1×2×3 / 64 | 2,944 |
| enc erb_conv2 point | 8×64 → 8×64; 64×64×1×1 / 1 | 32,768 |
| enc erb_conv3 depth | 8×64 → 8×64; 64×1×2×3 / 64 | 2,816 |
| enc erb_conv3 point | 8×64 → 8×64; 64×64×1×1 / 1 | 32,768 |
| enc df_conv0 grouped | 96×2 → 96×64; 64×1×3×3 / 2 | 55,296 |
| enc df_conv0 point | 96×64 → 96×64; 64×64×1×1 / 1 | 393,216 |
| enc df_conv1 depth | 96×64 → 48×64; 64×1×2×3 / 64 | 18,304 |
| enc df_conv1 point | 48×64 → 48×64; 64×64×1×1 / 1 | 196,608 |
| enc df_fc_emb | 3072→512; 16×192×32 | 98,304 |
| enc emb_gru linear_in | 512→512; 16×32×32 | 16,384 |
| enc emb_gru GRU | 512→512 | 1,572,864 |
| enc emb_gru linear_out | 512→512; 16×32×32 | 16,384 |
| enc lsnr_fc | 512→1; 512×1, bias, sigmoid | 512 |
| **Encoder total** | | **2,529,152** |
| erb emb_gru linear_in | 512→512; 16×32×32 | 16,384 |
| erb emb_gru GRU 0 | 512→512 | 1,572,864 |
| erb emb_gru GRU 1 | 512→512 | 1,572,864 |
| erb emb_gru linear_out | 512→512; 16×32×32 | 16,384 |
| erb conv3p | 8×64 → 8×64; 64×1×1×1 / 64, ReLU | 512 |
| erb convt3 depth | 8×64 → 8×64; 64×1×2×3 / 64 | 2,816 |
| erb convt3 point | 8×64 → 8×64; 64×64×1×1 / 1 | 32,768 |
| erb conv2p | 8×64 → 8×64; 64×1×1×1 / 64, ReLU | 512 |
| erb convt2 transpose | 8×64 → 16×64; 64×1×1×3 / 64 | 1,472 |
| erb convt2 point | 16×64 → 16×64; 64×64×1×1 / 1 | 65,536 |
| erb conv1p | 16×64 → 16×64; 64×1×1×1 / 64, ReLU | 1,024 |
| erb convt1 transpose | 16×64 → 32×64; 64×1×1×3 / 64 | 3,008 |
| erb convt1 point | 32×64 → 32×64; 64×64×1×1 / 1 | 131,072 |
| erb conv0p | 32×64 → 32×64; 64×1×1×1 / 64, ReLU | 2,048 |
| erb conv0_out | 32×64 → 32×1; 1×64×2×3 / 1, sigmoid | 12,288 |
| **ERB decoder total** | | **3,431,552** |
| df df_gru linear_in | 512→512; **8**×64×64 | 32,768 |
| df df_gru GRU 0 | 512→512 | 1,572,864 |
| df df_gru GRU 1 | 512→512 | 1,572,864 |
| df df_gru GRU 2 | 512→512 | 1,572,864 |
| df df_skip | 512→512; 16×32×32 | 16,384 |
| df df_convp grouped | 96×64 → 96×10; 10×32×5×1 / 2 | 153,600 |
| df df_convp point | 96×10 → 96×10; 10×10×1×1 / 1, ReLU | 9,600 |
| df df_out | 512→960; 16×32×60, tanh | 30,720 |
| **DF decoder total** | | **4,961,664** |
| **Full inference total** | | **10,922,368** |

The six dense GRUs account for **9,437,184 MAC/frame (86.40%)**.
Each is `3×512×(512+512)=1,572,864` MAC. For a conventional dense-padded
operation count (including skipped depthwise padding/transpose zeros),
the total is **10,928,000** MAC/frame.

The grouped DF input projection has eight groups despite `linear_groups=16` in
the config: the upstream DF SqueezedGRU uses its default `linear_groups=8`.
ERB pathways are depthwise affine/ReLU operations, not 64×64 dense projections.
These two details are especially important for matching the export.

## Streaming and gating

Native audio uses 960-point Vorbis-window STFT, 480-sample hop, 481 spectrum bins,
32 ERB bands, 96 DF bins, five causal spectrum taps, no lookahead.
FFT decomposition is explicitly 3×5×64, avoiding a general-purpose planner's
unused code in the static binary. Feature normalization matches libDF
(`alpha=0.990`, mean initialization -60→-90 dB, unit initialization
0.001→0.0001). Analysis normalization is 1/960; synthesis overlap-add retains
the preceding 480 windowed samples.

`config.ini` defines LSNR **output range** [-15,35] dB, not runtime skip
thresholds. Normal mode preserves official libDF defaults:
below -10 dB, zero gain mask; above 30 dB, bypass both decoders; above 20 dB,
ERB decoder only; otherwise both decoders. Skipped decoder ring/GRU states do
not advance. `--disable-lsnr-gating` uses [-100,100,100] dB thresholds; it
does not change libDF's independent low-energy early exit.

`Dfn3Native::process_frame()` performs no allocation, including its first frame.
Its PostFilter adapter also accepts arbitrary block boundaries without allocation;
that adapter adds one hop of buffering, as does the reference adapter.
Native-hop benchmarks do not add adapter buffering.

`--backend all` runs both native engines and tract references in fresh subprocesses,
and reports both gated and full-stage DFN3 modes. The existing benchmark fixture
is synthetic noisy multitones, **not speech**. Normal gating can intentionally
produce all-zero output; JSON identifies this rather than treating it as failure.
Stage counts include 32 warmup frames and expose how much decoder work was skipped.

The native feature set is `--no-default-features --features native-denoisers`
(equivalent to `gtcrn-native,dfn3-native`). It links neither tract nor libDF.

## Validation results (2026-12-06, x86_64 host)

All 28 crate tests passed, zero warnings. Over 80 identical 48 kHz streaming
frames per mode, maximum audio difference was **1.4144462e-8 gated** and
**4.9825758e-8 full-stage**, with **zero allocations on every frame**.
Arbitrary 137-sample PostFilter blocks also allocated nothing.
GTCRN's existing parity remained **8.754432e-8**; its source and protobuf reader
retained their original SHA-256 hashes.

The final ten-second benchmark ran without a concurrent test/build workload.

| DFN3 mode | Native ms/frame | tract ms/frame | Native RTF | tract RTF | tract/native |
|---|---:|---:|---:|---:|---:|
| LSNR gated, synthetic non-speech | 0.223008283 | 0.243060233 | 0.0223008283 | 0.0243060233 | 1.090× |
| Full-stage, gating disabled | 1.807307213 | 2.131716829 | 0.1807307213 | 0.2131716829 | 1.179× |

Full-stage p95/max were **2.125505/2.558476 ms**, versus tract
**2.590418/3.458668 ms**. Native load time was **180.644654 ms**, versus tract
**401.966857 ms**. Native full-stage warm/peak RSS was **89,648/124,928 KiB**.
The full-stage energy checksums were native **0.05093779103740152**, tract
**0.05093655467915435**.

In normal mode both engines zero-masked this non-speech fixture. The native
encoder ran 1,032 times; each decoder ran once during warmup and never during
the measured interval. In full-stage mode all three stages ran 1,032 times.
Consequently, the gated number is a **synthetic-noise gating measurement**;
speech-specific gated RTF requires a supplied speech fixture.

The final static stripped Cortex-A35 executable is **769,368 bytes**
(751.34 KiB), at
`target/aarch64-unknown-linux-musl/release/examples/bench_denoiser`.
`readelf` confirms ELF64 AArch64 EXEC, no interpreter/dynamic segment and no
symbol table. The native-feature normal dependency tree contains neither tract
nor `deep_filter`. Both engines are compiled into this executable; weights are
not embedded. AArch64 execution/RTF was not assigned and was not measured.
The exact Zig build succeeds with one toolchain linker warning:
`linker stderr: ignoring deprecated linker optimization setting "1"`.

Commands and final exit codes:

```sh
# Exit 0. RUST_TEST_NOCAPTURE=1 was set to retain successful parity readbacks.
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run \
  'cargo test --manifest-path crates/rec-core/Cargo.toml'

# Exit 0; both DFN3 modes are included automatically.
nix-shell -p rustc cargo flac pkg-config stdenv.cc --run \
  'cargo run --release --manifest-path crates/rec-core/Cargo.toml --example bench_denoiser -- --backend all --seconds 10'

# Exit 0.
nix-shell -p rustup zig cargo-zigbuild --run \
  'CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C target-cpu=cortex-a35 -C opt-level=3 -C lto=fat -C embed-bitcode=yes -C strip=symbols -C panic=abort -C codegen-units=1" rustup run 1.99.1 cargo zigbuild --release --manifest-path crates/rec-core/Cargo.toml --example bench_denoiser --no-default-features --features gtcrn-native,dfn3-native --target aarch64-unknown-linux-musl'

# Exit 0; build-artifact/static-link and feature-tree inspection.
nix-shell -p binutils cargo --run \
  'stat --printf="%s bytes\n" crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser; readelf -h crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser; readelf -l crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser; readelf -S crates/rec-core/target/aarch64-unknown-linux-musl/release/examples/bench_denoiser; cargo tree --manifest-path crates/rec-core/Cargo.toml --no-default-features --features gtcrn-native,dfn3-native --edges normal'
```

Detailed command outputs are retained in `target/dfn3-tests.log`,
`target/dfn3-benchmark.log`, `target/dfn3-aarch64.log`, and
`target/dfn3-elf-and-features.log`.
