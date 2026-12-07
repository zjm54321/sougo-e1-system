//! Specialized, allocation-free streaming forward pass for official GTCRN 16 kHz.
//!
//! The SHA-pinned graph is lowered into fused kernels at load time, not interpreted
//! per frame. Features are frequency-major, keeping each small channel dot product
//! contiguous. ONNX GRU weights use z/r/h order and linear-before-reset.
use rustfft::{algorithm::Radix4, num_complex::Complex32, Fft, FftDirection};
use sha2::{Digest, Sha256};
use std::path::Path;

use crate::array_dsp::{PostFilter, PostFilterStatus};
use crate::{Error, Result};

#[path = "gtcrn_onnx.rs"]
mod onnx;

const WIDTH: usize = 33;
const CHANNELS: usize = 16;
const FEATURES: usize = WIDTH * CHANNELS;

fn bad(message: impl Into<String>) -> Error {
    Error::Denoiser(message.into())
}

fn tensor(model: &onnx::Model, name: &str, dims: &[usize]) -> Result<Vec<f32>> {
    let t = model
        .tensors
        .get(name)
        .ok_or_else(|| bad(format!("missing initializer {name}")))?;
    if t.dims != dims {
        return Err(bad(format!(
            "initializer {name}: expected {dims:?}, got {:?}",
            t.dims
        )));
    }
    Ok(t.values.clone())
}

fn input<'a>(model: &'a onnx::Model, node: &str, index: usize) -> Result<&'a str> {
    model
        .nodes
        .iter()
        .find(|n| n.name == node)
        .and_then(|n| n.inputs.get(index))
        .map(String::as_str)
        .ok_or_else(|| bad(format!("missing node/input {node}:{index}")))
}

#[inline]
fn dot(a: &[f32], b: &[f32]) -> f32 {
    debug_assert_eq!(a.len(), b.len());
    #[cfg(target_arch = "aarch64")]
    {
        use std::arch::aarch64::*;
        // SAFETY: AArch64 guarantees Advanced SIMD. Both loads are bounded by
        // the common slice length; the scalar tail handles non-multiples of four.
        unsafe {
            let mut sum = vdupq_n_f32(0.0);
            let mut i = 0;
            while i + 4 <= a.len() {
                sum = vfmaq_f32(
                    sum,
                    vld1q_f32(a.as_ptr().add(i)),
                    vld1q_f32(b.as_ptr().add(i)),
                );
                i += 4;
            }
            let mut result = vaddvq_f32(sum);
            while i < a.len() {
                result += a[i] * b[i];
                i += 1;
            }
            result
        }
    }
    #[cfg(target_arch = "x86_64")]
    {
        use std::arch::x86_64::*;
        // SAFETY: SSE2 is part of the x86-64 baseline. Loads cover only full
        // four-element chunks, and the scalar loop handles the remainder.
        unsafe {
            let mut sum = _mm_setzero_ps();
            let mut i = 0;
            while i + 4 <= a.len() {
                sum = _mm_add_ps(
                    sum,
                    _mm_mul_ps(
                        _mm_loadu_ps(a.as_ptr().add(i)),
                        _mm_loadu_ps(b.as_ptr().add(i)),
                    ),
                );
                i += 4;
            }
            let mut lanes = [0.0; 4];
            _mm_storeu_ps(lanes.as_mut_ptr(), sum);
            let mut result = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
            while i < a.len() {
                result += a[i] * b[i];
                i += 1;
            }
            result
        }
    }
    #[cfg(not(any(target_arch = "aarch64", target_arch = "x86_64")))]
    {
        let mut lanes = [0.0; 4];
        let n = a.len() / 4 * 4;
        for (a, b) in a[..n].chunks_exact(4).zip(b[..n].chunks_exact(4)) {
            for i in 0..4 {
                lanes[i] += a[i] * b[i];
            }
        }
        let mut sum = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
        for i in n..a.len() {
            sum += a[i] * b[i];
        }
        sum
    }
}

#[inline]
fn sigmoid(x: f32) -> f32 {
    1.0 / (1.0 + (-x).exp())
}

#[inline]
fn prelu(x: f32, slope: f32) -> f32 {
    if x >= 0.0 {
        x
    } else {
        x * slope
    }
}

struct Linear {
    weights: Vec<f32>,
    bias: Vec<f32>,
    inputs: usize,
}

impl Linear {
    fn load(model: &onnx::Model, node: &str, bias: &str, ni: usize, no: usize) -> Result<Self> {
        let raw = tensor(model, input(model, node, 1)?, &[ni, no])?;
        let mut weights = vec![0.0; ni * no];
        for o in 0..no {
            for i in 0..ni {
                weights[o * ni + i] = raw[i * no + o];
            }
        }
        Ok(Self {
            weights,
            bias: tensor(model, bias, &[no])?,
            inputs: ni,
        })
    }
    fn run(&self, x: &[f32], y: &mut [f32]) {
        for (o, out) in y.iter_mut().enumerate() {
            *out = self.bias[o] + dot(x, &self.weights[o * self.inputs..(o + 1) * self.inputs]);
        }
    }
}

struct Gru {
    w: Vec<f32>,
    r: Vec<f32>,
    b: Vec<f32>,
    inputs: usize,
    hidden: usize,
}

impl Gru {
    fn load(
        model: &onnx::Model,
        node: &str,
        inputs: usize,
        hidden: usize,
        directions: usize,
    ) -> Result<Self> {
        Ok(Self {
            w: tensor(
                model,
                input(model, node, 1)?,
                &[directions, 3 * hidden, inputs],
            )?,
            r: tensor(
                model,
                input(model, node, 2)?,
                &[directions, 3 * hidden, hidden],
            )?,
            b: tensor(model, input(model, node, 3)?, &[directions, 6 * hidden])?,
            inputs,
            hidden,
        })
    }
    fn step(&self, direction: usize, x: &[f32], h: &mut [f32]) {
        let n = self.hidden;
        let w = &self.w[direction * 3 * n * self.inputs..][..3 * n * self.inputs];
        let r = &self.r[direction * 3 * n * n..][..3 * n * n];
        let b = &self.b[direction * 6 * n..][..6 * n];
        let mut next = [0.0; 16];
        for i in 0..n {
            let gate = |g: usize| {
                let row = g * n + i;
                (
                    dot(x, &w[row * self.inputs..(row + 1) * self.inputs]) + b[row],
                    dot(h, &r[row * n..(row + 1) * n]) + b[3 * n + row],
                )
            };
            let (wx, rh) = gate(0);
            let z = sigmoid(wx + rh);
            let (wx, rh) = gate(1);
            let reset = sigmoid(wx + rh);
            let (wx, rh) = gate(2);
            let candidate = (wx + reset * rh).tanh();
            next[i] = (1.0 - z) * candidate + z * h[i];
        }
        h.copy_from_slice(&next[..n]);
    }
}

struct Conv {
    weights: Vec<f32>,
    bias: Vec<f32>,
    ni: usize,
    no: usize,
    groups: usize,
    kernel: usize,
    transpose: bool,
    slope: Option<f32>,
    last: bool,
}

impl Conv {
    fn load(
        model: &onnx::Model,
        node: &str,
        ni: usize,
        no: usize,
        kernel: usize,
        groups: usize,
        bn: Option<&str>,
        slope: Option<&str>,
        last: bool,
    ) -> Result<Self> {
        let transpose = node.starts_with("ConvTranspose");
        let dims = if transpose {
            vec![ni, no / groups, 1, kernel]
        } else {
            vec![no, ni / groups, 1, kernel]
        };
        let raw = tensor(model, input(model, node, 1)?, &dims)?;
        let mut weights = vec![0.0; no * (ni / groups) * kernel];
        for o in 0..no {
            for i in 0..ni / groups {
                for k in 0..kernel {
                    let ix = if transpose {
                        ((o / (no / groups) * (ni / groups) + i) * (no / groups)
                            + o % (no / groups))
                            * kernel
                            + k
                    } else {
                        (o * (ni / groups) + i) * kernel + k
                    };
                    weights[(o * (ni / groups) + i) * kernel + k] = raw[ix];
                }
            }
        }
        let mut bias = tensor(model, input(model, node, 2)?, &[no])?;
        if let Some(prefix) = bn {
            fold_bn(model, prefix, &mut weights, &mut bias)?;
        }
        let slope = match slope {
            Some(node) => Some(tensor(model, input(model, node, 1)?, &[1, 1, 1])?[0]),
            None => None,
        };
        Ok(Self {
            weights,
            bias,
            ni,
            no,
            groups,
            kernel,
            transpose,
            slope,
            last,
        })
    }
    fn run(&self, x: &[f32], y: &mut [f32], in_width: usize, out_width: usize, stride: usize) {
        let mut patch = [0.0; 120];
        let ni = self.ni / self.groups;
        let rows = ni * self.kernel;
        for f in 0..out_width {
            for group in 0..self.groups {
                for i in 0..ni {
                    for k in 0..self.kernel {
                        let index = if self.transpose {
                            let index = f as isize + (self.kernel / 2) as isize - k as isize;
                            if index % stride as isize == 0 {
                                index / stride as isize
                            } else {
                                -1
                            }
                        } else {
                            (f * stride + k) as isize - (self.kernel / 2) as isize
                        };
                        patch[i * self.kernel + k] = if index >= 0 && (index as usize) < in_width {
                            x[index as usize * self.ni + group * ni + i]
                        } else {
                            0.0
                        };
                    }
                }
                for o in group * (self.no / self.groups)..(group + 1) * (self.no / self.groups) {
                    let value =
                        self.bias[o] + dot(&patch[..rows], &self.weights[o * rows..(o + 1) * rows]);
                    y[f * self.no + o] = if self.last {
                        value.tanh()
                    } else if let Some(slope) = self.slope {
                        prelu(value, slope)
                    } else {
                        value
                    };
                }
            }
        }
    }
}

fn fold_bn(model: &onnx::Model, prefix: &str, weights: &mut [f32], bias: &mut [f32]) -> Result<()> {
    let dims = &[bias.len()];
    let gamma = tensor(model, &format!("{prefix}.weight"), dims)?;
    let beta = tensor(model, &format!("{prefix}.bias"), dims)?;
    let mean = tensor(model, &format!("{prefix}.running_mean"), dims)?;
    let var = tensor(model, &format!("{prefix}.running_var"), dims)?;
    let row = weights.len() / bias.len();
    for o in 0..bias.len() {
        let scale = gamma[o] / (var[o] + 1e-5).sqrt();
        for w in &mut weights[o * row..(o + 1) * row] {
            *w *= scale;
        }
        bias[o] = (bias[o] - mean[o]) * scale + beta[o];
    }
    Ok(())
}

struct TemporalBlock {
    point1: Conv,
    depth: Vec<f32>,
    bias: Vec<f32>,
    slope: f32,
    point2: Conv,
    gru: Gru,
    attention: Linear,
    dilation: usize,
    cache: Vec<f32>,
    hidden: [f32; 16],
}

impl TemporalBlock {
    fn load(
        model: &onnx::Model,
        nodes: [&str; 7],
        bn: Option<&str>,
        dilation: usize,
    ) -> Result<Self> {
        let p1_bn = bn.map(|s| format!("{s}.point_bn1"));
        let p2_bn = bn.map(|s| format!("{s}.point_bn2"));
        let point1 = Conv::load(
            model,
            nodes[0],
            24,
            16,
            1,
            1,
            p1_bn.as_deref(),
            Some(nodes[1]),
            false,
        )?;
        let point2 = Conv::load(model, nodes[4], 16, 8, 1, 1, p2_bn.as_deref(), None, false)?;
        let mut depth = tensor(model, input(model, nodes[2], 1)?, &[16, 1, 3, 3])?;
        let mut bias = tensor(model, input(model, nodes[2], 2)?, &[16])?;
        if let Some(prefix) = bn {
            fold_bn(model, &format!("{prefix}.depth_bn"), &mut depth, &mut bias)?;
            // ConvTranspose with time pad=2*dilation on [cache,current] is a
            // causal convolution with both spatial kernel dimensions reversed.
            for row in depth.chunks_exact_mut(9) {
                row.reverse();
            }
        }
        let slope = tensor(model, input(model, nodes[3], 1)?, &[1, 1, 1])?[0];
        let bias_prefix = bn.unwrap_or_else(|| match dilation {
            1 => "encoder.en_convs.2",
            2 => "encoder.en_convs.3",
            _ => "encoder.en_convs.4",
        });
        Ok(Self {
            point1,
            depth,
            bias,
            slope,
            point2,
            gru: Gru::load(model, nodes[5], 8, 16, 1)?,
            attention: Linear::load(
                model,
                nodes[6],
                &format!("{bias_prefix}.tra.att_fc.bias"),
                16,
                8,
            )?,
            dilation,
            cache: vec![0.0; 2 * dilation * FEATURES],
            hidden: [0.0; 16],
        })
    }
    fn run(&mut self, x: &[f32], y: &mut [f32], a: &mut [f32], b: &mut [f32], c: &mut [f32]) {
        sfe(x, a, 8, 16, WIDTH);
        self.point1.run(&a[..24 * WIDTH], b, WIDTH, WIDTH, 1);
        for f in 0..WIDTH {
            for ch in 0..16 {
                let mut sum = self.bias[ch];
                for t in 0..3 {
                    for k in 0..3 {
                        let freq = f as isize + k as isize - 1;
                        if !(0..WIDTH as isize).contains(&freq) {
                            continue;
                        }
                        let ix = freq as usize * 16 + ch;
                        let value = if t == 2 {
                            b[ix]
                        } else {
                            self.cache[t * self.dilation * FEATURES + ix]
                        };
                        sum += value * self.depth[ch * 9 + t * 3 + k];
                    }
                }
                c[f * 16 + ch] = prelu(sum, self.slope);
            }
        }
        self.cache.copy_within(FEATURES.., 0);
        let tail = self.cache.len() - FEATURES;
        self.cache[tail..].copy_from_slice(&b[..FEATURES]);
        self.point2.run(&c[..FEATURES], a, WIDTH, WIDTH, 1);
        let mut energy = [0.0; 8];
        for frame in a[..8 * WIDTH].chunks_exact(8) {
            for i in 0..8 {
                energy[i] += frame[i] * frame[i];
            }
        }
        for value in &mut energy {
            *value /= WIDTH as f32;
        }
        self.gru.step(0, &energy, &mut self.hidden);
        let mut attention = [0.0; 8];
        self.attention.run(&self.hidden, &mut attention);
        for value in &mut attention {
            *value = sigmoid(*value);
        }
        for f in 0..WIDTH {
            for ch in 0..8 {
                y[f * 16 + ch * 2] = a[f * 8 + ch] * attention[ch];
                y[f * 16 + ch * 2 + 1] = x[f * 16 + ch + 8];
            }
        }
    }
}

fn sfe(x: &[f32], y: &mut [f32], channels: usize, stride: usize, width: usize) {
    for f in 0..width {
        for c in 0..channels {
            for k in 0..3 {
                let freq = f as isize + k as isize - 1;
                y[f * channels * 3 + c * 3 + k] = if (0..width as isize).contains(&freq) {
                    x[freq as usize * stride + c]
                } else {
                    0.0
                };
            }
        }
    }
}

struct DualPath {
    intra: [Gru; 2],
    inter: [Gru; 2],
    intra_fc: Linear,
    inter_fc: Linear,
    intra_gamma: Vec<f32>,
    intra_beta: Vec<f32>,
    inter_gamma: Vec<f32>,
    inter_beta: Vec<f32>,
    cache: Vec<f32>,
}

impl DualPath {
    fn load(model: &onnx::Model, prefix: &str, nodes: [&str; 6]) -> Result<Self> {
        Ok(Self {
            intra: [
                Gru::load(model, nodes[0], 8, 4, 2)?,
                Gru::load(model, nodes[1], 8, 4, 2)?,
            ],
            inter: [
                Gru::load(model, nodes[3], 8, 8, 1)?,
                Gru::load(model, nodes[4], 8, 8, 1)?,
            ],
            intra_fc: Linear::load(model, nodes[2], &format!("{prefix}.intra_fc.bias"), 16, 16)?,
            inter_fc: Linear::load(model, nodes[5], &format!("{prefix}.inter_fc.bias"), 16, 16)?,
            intra_gamma: tensor(model, &format!("{prefix}.intra_ln.weight"), &[33, 16])?,
            intra_beta: tensor(model, &format!("{prefix}.intra_ln.bias"), &[33, 16])?,
            inter_gamma: tensor(model, &format!("{prefix}.inter_ln.weight"), &[33, 16])?,
            inter_beta: tensor(model, &format!("{prefix}.inter_ln.bias"), &[33, 16])?,
            cache: vec![0.0; FEATURES],
        })
    }
    fn run(&mut self, x: &mut [f32], a: &mut [f32], b: &mut [f32]) {
        for group in 0..2 {
            for direction in 0..2 {
                let mut h = [0.0; 4];
                for step in 0..WIDTH {
                    let f = if direction == 0 {
                        step
                    } else {
                        WIDTH - 1 - step
                    };
                    self.intra[group].step(direction, &x[f * 16 + group * 8..][..8], &mut h);
                    a[f * 16 + group * 8 + direction * 4..][..4].copy_from_slice(&h);
                }
            }
        }
        for f in 0..WIDTH {
            self.intra_fc
                .run(&a[f * 16..][..16], &mut b[f * 16..][..16]);
        }
        layer_norm(&mut b[..FEATURES], &self.intra_gamma, &self.intra_beta);
        for i in 0..FEATURES {
            x[i] += b[i];
        }
        for f in 0..WIDTH {
            for group in 0..2 {
                let h = &mut self.cache[f * 16 + group * 8..][..8];
                self.inter[group].step(0, &x[f * 16 + group * 8..][..8], h);
                a[f * 16 + group * 8..][..8].copy_from_slice(h);
            }
            self.inter_fc
                .run(&a[f * 16..][..16], &mut b[f * 16..][..16]);
        }
        layer_norm(&mut b[..FEATURES], &self.inter_gamma, &self.inter_beta);
        for i in 0..FEATURES {
            x[i] += b[i];
        }
    }
}

fn layer_norm(x: &mut [f32], gamma: &[f32], beta: &[f32]) {
    let mean = x.iter().sum::<f32>() / x.len() as f32;
    let variance = x.iter().map(|v| (v - mean) * (v - mean)).sum::<f32>() / x.len() as f32;
    let scale = 1.0 / (variance + 1e-8).sqrt();
    for i in 0..x.len() {
        x[i] = (x[i] - mean) * scale * gamma[i] + beta[i];
    }
}

/// Native GTCRN spectrum engine. All weights, caches and workspaces are owned
/// once; successful [`Self::process_spectrum`] calls perform no heap allocation.
pub struct GtcrnNative {
    erb: Vec<Vec<(usize, f32)>>,
    inverse_erb: Vec<Vec<(usize, f32)>>,
    encoder: [Conv; 2],
    en_temporal: [TemporalBlock; 3],
    dual: [DualPath; 2],
    de_temporal: [TemporalBlock; 3],
    decoder: [Conv; 2],
    skips: [Vec<f32>; 5],
    x: Vec<f32>,
    y: Vec<f32>,
    a: Vec<f32>,
    b: Vec<f32>,
    c: Vec<f32>,
}

impl GtcrnNative {
    /// Read and SHA-256 verify the exact official simplified ONNX artifact.
    /// No tract, Python, C or C++ inference runtime is used.
    pub fn load(path: &Path) -> Result<Self> {
        let (_, expected) = crate::denoiser::model_artifact(crate::config::DenoiserBackend::Gtcrn)?;
        let bytes = std::fs::read(path)?;
        let actual = format!("{:x}", Sha256::digest(&bytes));
        if actual != expected {
            return Err(bad(format!(
                "model {} SHA-256 mismatch: expected {expected}, got {actual}",
                path.display()
            )));
        }
        let m = onnx::Model::parse(&bytes)?;
        let raw = tensor(&m, "onnx::MatMul_3414", &[192, 64])?;
        // ERB banks are triangular and overwhelmingly zero. Lower only nonzero
        // coefficients, preserving their original frequency accumulation order.
        let erb = (0..64)
            .map(|o| {
                (0..192)
                    .filter_map(|i| {
                        let w = raw[i * 64 + o];
                        (w != 0.0).then_some((i, w))
                    })
                    .collect()
            })
            .collect();
        let raw = tensor(&m, "onnx::MatMul_3932", &[64, 192])?;
        let inverse_erb = (0..192)
            .map(|o| {
                (0..64)
                    .filter_map(|i| {
                        let w = raw[i * 192 + o];
                        (w != 0.0).then_some((i, w))
                    })
                    .collect()
            })
            .collect();
        Ok(Self {
            erb,
            inverse_erb,
            encoder: [
                Conv::load(&m, "Conv_75", 9, 16, 5, 1, None, Some("PRelu_76"), false)?,
                Conv::load(&m, "Conv_77", 16, 16, 5, 2, None, Some("PRelu_78"), false)?,
            ],
            en_temporal: [
                TemporalBlock::load(
                    &m,
                    [
                        "Conv_139",
                        "PRelu_140",
                        "Conv_147",
                        "PRelu_148",
                        "Conv_149",
                        "GRU_153",
                        "MatMul_156",
                    ],
                    None,
                    1,
                )?,
                TemporalBlock::load(
                    &m,
                    [
                        "Conv_329",
                        "PRelu_330",
                        "Conv_337",
                        "PRelu_338",
                        "Conv_339",
                        "GRU_343",
                        "MatMul_346",
                    ],
                    None,
                    2,
                )?,
                TemporalBlock::load(
                    &m,
                    [
                        "Conv_519",
                        "PRelu_520",
                        "Conv_527",
                        "PRelu_528",
                        "Conv_529",
                        "GRU_533",
                        "MatMul_536",
                    ],
                    None,
                    5,
                )?,
            ],
            dual: [
                DualPath::load(
                    &m,
                    "dpgrnn1",
                    [
                        "GRU_700",
                        "GRU_706",
                        "MatMul_712",
                        "GRU_780",
                        "GRU_784",
                        "MatMul_789",
                    ],
                )?,
                DualPath::load(
                    &m,
                    "dpgrnn2",
                    [
                        "GRU_877",
                        "GRU_883",
                        "MatMul_889",
                        "GRU_957",
                        "GRU_961",
                        "MatMul_966",
                    ],
                )?,
            ],
            de_temporal: [
                TemporalBlock::load(
                    &m,
                    [
                        "ConvTranspose_1094",
                        "PRelu_1096",
                        "ConvTranspose_1098",
                        "PRelu_1105",
                        "ConvTranspose_1106",
                        "GRU_1111",
                        "MatMul_1114",
                    ],
                    Some("decoder.de_convs.0"),
                    5,
                )?,
                TemporalBlock::load(
                    &m,
                    [
                        "ConvTranspose_1331",
                        "PRelu_1333",
                        "ConvTranspose_1335",
                        "PRelu_1342",
                        "ConvTranspose_1343",
                        "GRU_1348",
                        "MatMul_1351",
                    ],
                    Some("decoder.de_convs.1"),
                    2,
                )?,
                TemporalBlock::load(
                    &m,
                    [
                        "ConvTranspose_1568",
                        "PRelu_1570",
                        "ConvTranspose_1572",
                        "PRelu_1579",
                        "ConvTranspose_1580",
                        "GRU_1585",
                        "MatMul_1588",
                    ],
                    Some("decoder.de_convs.2"),
                    1,
                )?,
            ],
            decoder: [
                Conv::load(
                    &m,
                    "ConvTranspose_1716",
                    16,
                    16,
                    5,
                    2,
                    Some("decoder.de_convs.3.bn"),
                    Some("PRelu_1718"),
                    false,
                )?,
                Conv::load(
                    &m,
                    "ConvTranspose_1720",
                    16,
                    2,
                    5,
                    1,
                    Some("decoder.de_convs.4.bn"),
                    None,
                    true,
                )?,
            ],
            skips: std::array::from_fn(|i| vec![0.0; if i == 0 { 65 * 16 } else { FEATURES }]),
            x: vec![0.0; 16 * 129],
            y: vec![0.0; 16 * 129],
            a: vec![0.0; 24 * 129],
            b: vec![0.0; 16 * 129],
            c: vec![0.0; 16 * 129],
        })
    }

    /// Enhance exactly 257 complex FFT bins, committing all recurrent caches.
    pub fn process_spectrum(&mut self, spectrum: &mut [Complex32]) -> Result<()> {
        if spectrum.len() != 257
            || spectrum
                .iter()
                .any(|v| !v.re.is_finite() || !v.im.is_finite())
        {
            return Err(Error::Invalid(
                "GTCRN requires 257 finite complex bins".into(),
            ));
        }
        let mut high = [0.0; 192];
        for channel in 0..3 {
            let value = |v: Complex32| match channel {
                0 => (v.re * v.re + v.im * v.im + 1e-12).sqrt(),
                1 => v.re,
                _ => v.im,
            };
            for f in 0..65 {
                self.x[f * 3 + channel] = value(spectrum[f]);
            }
            for f in 0..192 {
                high[f] = value(spectrum[f + 65]);
            }
            for f in 0..64 {
                self.x[(f + 65) * 3 + channel] =
                    self.erb[f].iter().map(|&(i, w)| high[i] * w).sum();
            }
        }
        sfe(&self.x, &mut self.a, 3, 3, 129);
        self.encoder[0].run(&self.a[..9 * 129], &mut self.x, 129, 65, 2);
        self.skips[0].copy_from_slice(&self.x[..65 * 16]);
        self.encoder[1].run(&self.x[..65 * 16], &mut self.y, 65, 33, 2);
        std::mem::swap(&mut self.x, &mut self.y);
        self.skips[1].copy_from_slice(&self.x[..FEATURES]);
        for i in 0..3 {
            self.en_temporal[i].run(&self.x, &mut self.y, &mut self.a, &mut self.b, &mut self.c);
            std::mem::swap(&mut self.x, &mut self.y);
            self.skips[i + 2].copy_from_slice(&self.x[..FEATURES]);
        }
        for dual in &mut self.dual {
            dual.run(&mut self.x[..FEATURES], &mut self.a, &mut self.b);
        }
        for i in 0..3 {
            for j in 0..FEATURES {
                self.x[j] += self.skips[4 - i][j];
            }
            self.de_temporal[i].run(&self.x, &mut self.y, &mut self.a, &mut self.b, &mut self.c);
            std::mem::swap(&mut self.x, &mut self.y);
        }
        for j in 0..FEATURES {
            self.x[j] += self.skips[1][j];
        }
        self.decoder[0].run(&self.x[..FEATURES], &mut self.y, 33, 65, 2);
        for j in 0..65 * 16 {
            self.y[j] += self.skips[0][j];
        }
        self.decoder[1].run(&self.y[..65 * 16], &mut self.x, 65, 129, 2);
        let mut mask = [[0.0; 257]; 2];
        for ch in 0..2 {
            for f in 0..65 {
                mask[ch][f] = self.x[f * 2 + ch];
            }
            for f in 0..64 {
                high[f] = self.x[(f + 65) * 2 + ch];
            }
            for f in 0..192 {
                mask[ch][f + 65] = self.inverse_erb[f].iter().map(|&(i, w)| high[i] * w).sum();
            }
        }
        for f in 0..257 {
            let v = spectrum[f];
            spectrum[f] = Complex32::new(
                v.re * mask[0][f] - v.im * mask[1][f],
                v.im * mask[0][f] + v.re * mask[1][f],
            );
        }
        if spectrum
            .iter()
            .any(|v| !v.re.is_finite() || !v.im.is_finite())
        {
            return Err(bad("GTCRN returned a nonfinite spectrum"));
        }
        Ok(())
    }
}

/// Allocation-free 512-point sqrt-Hann STFT / 256-sample hop audio adapter.
/// Includes a fixed-size arbitrary-block adapter for the recording frontend.
pub struct GtcrnNativeAudio {
    model: GtcrnNative,
    forward: Radix4<f32>,
    inverse: Radix4<f32>,
    scratch: Vec<Complex32>,
    fft: Vec<Complex32>,
    window: Vec<f32>,
    history: Vec<f32>,
    overlap: Vec<f32>,
    input: [f32; 256],
    output: [f32; 256],
    position: usize,
}

impl GtcrnNativeAudio {
    /// Load `gtcrn_simple.onnx` from the caller's model cache.
    pub fn load(cache: &Path) -> Result<Self> {
        // The model contract fixes the FFT length at 512. Instantiating the
        // power-of-two kernel directly avoids linking the general FFT planner
        // and its unused prime/mixed-radix algorithms into the device binary.
        let forward = Radix4::new(512, FftDirection::Forward);
        let inverse = Radix4::new(512, FftDirection::Inverse);
        let scratch_len = forward
            .get_inplace_scratch_len()
            .max(inverse.get_inplace_scratch_len());
        Ok(Self {
            model: GtcrnNative::load(&cache.join(crate::denoiser::model_artifact(crate::config::DenoiserBackend::Gtcrn)?.0))?,
            forward,
            inverse,
            scratch: vec![Complex32::default(); scratch_len],
            fft: vec![Complex32::default(); 512],
            window: (0..512)
                .map(|n| (0.5 - 0.5 * (std::f32::consts::TAU * n as f32 / 512.0).cos()).sqrt())
                .collect(),
            history: vec![0.0; 512],
            overlap: vec![0.0; 512],
            input: [0.0; 256],
            output: [0.0; 256],
            position: 0,
        })
    }
    /// Native model sample rate.
    pub fn sample_rate_hz(&self) -> u32 {
        16000
    }
    /// Native inference hop.
    pub fn hop_samples(&self) -> usize {
        256
    }
    /// Process one hop, without heap allocations (including FFT and synthesis).
    pub fn process_frame(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        self.process_native_hop(input, output)
    }
    /// Process one finite 256-sample hop.
    pub fn process_native_hop(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        if input.len() != 256 || output.len() != 256 || input.iter().any(|v| !v.is_finite()) {
            return Err(Error::Invalid(
                "GTCRN requires one finite 256-sample hop".into(),
            ));
        }
        self.history.copy_within(256.., 0);
        self.history[256..].copy_from_slice(input);
        for i in 0..512 {
            self.fft[i] = Complex32::new(self.history[i] * self.window[i], 0.0);
        }
        self.forward
            .process_with_scratch(&mut self.fft, &mut self.scratch);
        self.model.process_spectrum(&mut self.fft[..257])?;
        self.fft[0].im = 0.0;
        self.fft[256].im = 0.0;
        for f in 257..512 {
            self.fft[f] = self.fft[512 - f].conj();
        }
        self.inverse
            .process_with_scratch(&mut self.fft, &mut self.scratch);
        for i in 0..512 {
            self.overlap[i] += self.fft[i].re * self.window[i] / 512.0;
        }
        output.copy_from_slice(&self.overlap[..256]);
        self.overlap.copy_within(256.., 0);
        self.overlap[256..].fill(0.0);
        Ok(())
    }
}

impl PostFilter for GtcrnNativeAudio {
    fn validate_format(&self, rate: u32, samples: usize) -> Result<()> {
        if rate != 16000 || samples == 0 {
            return Err(Error::Invalid(
                "GTCRN native requires 16000 Hz and a nonempty block".into(),
            ));
        }
        Ok(())
    }
    fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
        if mono.iter().any(|v| !v.is_finite()) {
            return Err(Error::Invalid(
                "GTCRN input contains nonfinite audio".into(),
            ));
        }
        for sample in mono {
            self.input[self.position] = *sample;
            *sample = self.output[self.position];
            self.position += 1;
            if self.position == 256 {
                // Fixed stack handoff avoids aliasing self during inference.
                let input = self.input;
                let mut output = [0.0; 256];
                self.process_native_hop(&input, &mut output)?;
                self.output = output;
                self.position = 0;
            }
        }
        Ok(PostFilterStatus::default())
    }
}
