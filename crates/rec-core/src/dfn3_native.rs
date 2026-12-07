//! Specialized streaming DeepFilterNet3-LL inference, including the official DSP.
//!
//! The SHA-pinned export is lowered at load time: layout/shape operations disappear,
//! grouped matrices become contiguous output rows, and causal convolutions retain
//! fixed ring buffers. No graph interpreter or tract is linked by `dfn3-native`.
use std::io::Read;
use std::path::Path;
use std::sync::Arc;

use rustfft::algorithm::{
    butterflies::{Butterfly3, Butterfly5},
    MixedRadix, Radix4,
};
use rustfft::{num_complex::Complex32, Fft, FftDirection};
use sha2::{Digest, Sha256};

use crate::array_dsp::{PostFilter, PostFilterStatus};
use crate::{Error, Result};

// Reuse the existing load-time protobuf reader without changing GTCRN's importer.
#[path = "gtcrn_onnx.rs"]
mod onnx;

const HOP: usize = 480;
const FFT: usize = 960;
const BINS: usize = 481;
const HIDDEN: usize = 512;
const DF_BINS: usize = 96;
const ORDER: usize = 5;

fn bad(message: impl Into<String>) -> Error {
    Error::Denoiser(message.into())
}

fn tensor(model: &onnx::Model, name: &str, dims: &[usize]) -> Result<Vec<f32>> {
    let t = model
        .tensors
        .get(name)
        .ok_or_else(|| bad(format!("missing DFN3 tensor {name}")))?;
    if t.dims != dims {
        return Err(bad(format!(
            "DFN3 tensor {name}: expected {dims:?}, got {:?}",
            t.dims
        )));
    }
    Ok(t.values.clone())
}

fn node<'a>(model: &'a onnx::Model, name: &str) -> Result<&'a onnx::Node> {
    model
        .nodes
        .iter()
        .find(|n| n.name == name)
        .ok_or_else(|| bad(format!("missing DFN3 node {name}")))
}

fn input<'a>(model: &'a onnx::Model, name: &str, index: usize) -> Result<&'a str> {
    node(model, name)?
        .inputs
        .get(index)
        .map(String::as_str)
        .ok_or_else(|| bad(format!("missing DFN3 node input {name}:{index}")))
}

fn protobuf_bytes(out: &mut Vec<u8>, key: u8, bytes: &[u8]) {
    out.push(key);
    let mut n = bytes.len();
    while n >= 128 {
        out.push((n as u8 & 127) | 128);
        n >>= 7;
    }
    out.push(n as u8);
    out.extend_from_slice(bytes);
}

fn load_graph(bytes: &[u8]) -> Result<onnx::Model> {
    let mut model = onnx::Model::parse(bytes)?;
    let graph = onnx::fields(bytes)?
        .into_iter()
        .find(|(id, _)| *id == 7)
        .ok_or_else(|| bad("missing DFN3 graph"))?
        .1
        .bytes()?;
    // PyTorch exports three encoder/ERB GRU matrices as Constant attributes,
    // not initializers. Wrap these tensors in a temporary GraphProto so that
    // the shared reader still owns all float/dimension decoding and validation.
    let mut initializers = Vec::new();
    for (id, value) in onnx::fields(graph)? {
        if id != 1 {
            continue;
        }
        let fields = onnx::fields(value.bytes()?)?;
        if fields
            .iter()
            .find(|(id, _)| *id == 4)
            .map(|(_, v)| v.text())
            .transpose()?
            != Some("Constant")
        {
            continue;
        }
        let name = fields
            .iter()
            .find(|(id, _)| *id == 2)
            .ok_or_else(|| bad("constant has no output"))?
            .1
            .text()?;
        for (_, value) in fields.iter().filter(|(id, _)| *id == 5) {
            for (id, value) in onnx::fields(value.bytes()?)? {
                if id == 5 {
                    let mut t = value.bytes()?.to_vec();
                    protobuf_bytes(&mut t, 66, name.as_bytes());
                    protobuf_bytes(&mut initializers, 42, &t);
                }
            }
        }
    }
    let mut wrapper = Vec::new();
    protobuf_bytes(&mut wrapper, 58, &initializers);
    model.tensors.extend(onnx::Model::parse(&wrapper)?.tensors);
    Ok(model)
}

#[inline]
fn dot(a: &[f32], b: &[f32]) -> f32 {
    debug_assert_eq!(a.len(), b.len());
    #[cfg(target_arch = "aarch64")]
    {
        use std::arch::aarch64::*;
        // SAFETY: NEON is the AArch64 baseline; full vector loads remain within
        // both slices. Four accumulators avoid the FMA dependency bottleneck.
        unsafe {
            let mut s0 = vdupq_n_f32(0.0);
            let mut s1 = s0;
            let mut s2 = s0;
            let mut s3 = s0;
            let mut i = 0;
            while i + 16 <= a.len() {
                s0 = vfmaq_f32(
                    s0,
                    vld1q_f32(a.as_ptr().add(i)),
                    vld1q_f32(b.as_ptr().add(i)),
                );
                s1 = vfmaq_f32(
                    s1,
                    vld1q_f32(a.as_ptr().add(i + 4)),
                    vld1q_f32(b.as_ptr().add(i + 4)),
                );
                s2 = vfmaq_f32(
                    s2,
                    vld1q_f32(a.as_ptr().add(i + 8)),
                    vld1q_f32(b.as_ptr().add(i + 8)),
                );
                s3 = vfmaq_f32(
                    s3,
                    vld1q_f32(a.as_ptr().add(i + 12)),
                    vld1q_f32(b.as_ptr().add(i + 12)),
                );
                i += 16;
            }
            s0 = vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3));
            while i + 4 <= a.len() {
                s0 = vfmaq_f32(
                    s0,
                    vld1q_f32(a.as_ptr().add(i)),
                    vld1q_f32(b.as_ptr().add(i)),
                );
                i += 4;
            }
            let mut sum = vaddvq_f32(s0);
            while i < a.len() {
                sum += a[i] * b[i];
                i += 1;
            }
            sum
        }
    }
    #[cfg(target_arch = "x86_64")]
    {
        if std::arch::is_x86_feature_detected!("avx2") && std::arch::is_x86_feature_detected!("fma")
        {
            // SAFETY: the standard library caches CPUID detection without
            // allocation; the feature guard covers every AVX/FMA instruction.
            return unsafe { dot_avx(a, b) };
        }
        use std::arch::x86_64::*;
        // SAFETY: SSE2 is guaranteed on x86-64; all unaligned loads are bounded.
        unsafe {
            let mut s0 = _mm_setzero_ps();
            let mut s1 = s0;
            let mut s2 = s0;
            let mut s3 = s0;
            let mut i = 0;
            while i + 16 <= a.len() {
                s0 = _mm_add_ps(
                    s0,
                    _mm_mul_ps(
                        _mm_loadu_ps(a.as_ptr().add(i)),
                        _mm_loadu_ps(b.as_ptr().add(i)),
                    ),
                );
                s1 = _mm_add_ps(
                    s1,
                    _mm_mul_ps(
                        _mm_loadu_ps(a.as_ptr().add(i + 4)),
                        _mm_loadu_ps(b.as_ptr().add(i + 4)),
                    ),
                );
                s2 = _mm_add_ps(
                    s2,
                    _mm_mul_ps(
                        _mm_loadu_ps(a.as_ptr().add(i + 8)),
                        _mm_loadu_ps(b.as_ptr().add(i + 8)),
                    ),
                );
                s3 = _mm_add_ps(
                    s3,
                    _mm_mul_ps(
                        _mm_loadu_ps(a.as_ptr().add(i + 12)),
                        _mm_loadu_ps(b.as_ptr().add(i + 12)),
                    ),
                );
                i += 16;
            }
            s0 = _mm_add_ps(_mm_add_ps(s0, s1), _mm_add_ps(s2, s3));
            while i + 4 <= a.len() {
                s0 = _mm_add_ps(
                    s0,
                    _mm_mul_ps(
                        _mm_loadu_ps(a.as_ptr().add(i)),
                        _mm_loadu_ps(b.as_ptr().add(i)),
                    ),
                );
                i += 4;
            }
            let mut lanes = [0.0; 4];
            _mm_storeu_ps(lanes.as_mut_ptr(), s0);
            let mut sum = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
            while i < a.len() {
                sum += a[i] * b[i];
                i += 1;
            }
            sum
        }
    }
    #[cfg(not(any(target_arch = "aarch64", target_arch = "x86_64")))]
    {
        a.iter().zip(b).map(|(x, w)| x * w).sum()
    }
}

#[cfg(target_arch = "x86_64")]
#[target_feature(enable = "avx2,fma")]
unsafe fn dot_avx(a: &[f32], b: &[f32]) -> f32 {
    use std::arch::x86_64::*;
    // SAFETY: caller checks CPU features; every load is bounded by both slices.
    unsafe {
        let mut s0 = _mm256_setzero_ps();
        let mut s1 = s0;
        let mut s2 = s0;
        let mut s3 = s0;
        let mut i = 0;
        while i + 32 <= a.len() {
            s0 = _mm256_fmadd_ps(
                _mm256_loadu_ps(a.as_ptr().add(i)),
                _mm256_loadu_ps(b.as_ptr().add(i)),
                s0,
            );
            s1 = _mm256_fmadd_ps(
                _mm256_loadu_ps(a.as_ptr().add(i + 8)),
                _mm256_loadu_ps(b.as_ptr().add(i + 8)),
                s1,
            );
            s2 = _mm256_fmadd_ps(
                _mm256_loadu_ps(a.as_ptr().add(i + 16)),
                _mm256_loadu_ps(b.as_ptr().add(i + 16)),
                s2,
            );
            s3 = _mm256_fmadd_ps(
                _mm256_loadu_ps(a.as_ptr().add(i + 24)),
                _mm256_loadu_ps(b.as_ptr().add(i + 24)),
                s3,
            );
            i += 32;
        }
        s0 = _mm256_add_ps(_mm256_add_ps(s0, s1), _mm256_add_ps(s2, s3));
        while i + 8 <= a.len() {
            s0 = _mm256_fmadd_ps(
                _mm256_loadu_ps(a.as_ptr().add(i)),
                _mm256_loadu_ps(b.as_ptr().add(i)),
                s0,
            );
            i += 8;
        }
        let mut lanes = [0.0; 8];
        _mm256_storeu_ps(lanes.as_mut_ptr(), s0);
        let mut sum = lanes.iter().sum::<f32>();
        while i < a.len() {
            sum += a[i] * b[i];
            i += 1;
        }
        sum
    }
}

#[inline]
fn channel_fma(y: &mut [f32], x: &[f32], w: &[f32]) {
    debug_assert_eq!(y.len(), x.len());
    debug_assert_eq!(x.len(), w.len());
    let mut i = 0;
    #[cfg(target_arch = "aarch64")]
    {
        use std::arch::aarch64::*;
        // SAFETY: NEON is baseline; checked slice lengths bound all loads/stores.
        unsafe {
            while i + 4 <= y.len() {
                vst1q_f32(
                    y.as_mut_ptr().add(i),
                    vfmaq_f32(
                        vld1q_f32(y.as_ptr().add(i)),
                        vld1q_f32(x.as_ptr().add(i)),
                        vld1q_f32(w.as_ptr().add(i)),
                    ),
                );
                i += 4;
            }
        }
    }
    #[cfg(target_arch = "x86_64")]
    {
        use std::arch::x86_64::*;
        // SAFETY: SSE2 is baseline; checked slice lengths bound all loads/stores.
        unsafe {
            while i + 4 <= y.len() {
                _mm_storeu_ps(
                    y.as_mut_ptr().add(i),
                    _mm_add_ps(
                        _mm_loadu_ps(y.as_ptr().add(i)),
                        _mm_mul_ps(
                            _mm_loadu_ps(x.as_ptr().add(i)),
                            _mm_loadu_ps(w.as_ptr().add(i)),
                        ),
                    ),
                );
                i += 4;
            }
        }
    }
    while i < y.len() {
        y[i] += x[i] * w[i];
        i += 1;
    }
}

#[inline]
fn sigmoid(x: f32) -> f32 {
    1.0 / (1.0 + (-x).exp())
}

#[derive(Clone, Copy)]
enum Act {
    None,
    Relu,
    Sigmoid,
    Tanh,
}

impl Act {
    #[inline]
    fn apply(self, x: f32) -> f32 {
        match self {
            Self::None => x,
            Self::Relu => x.max(0.0),
            Self::Sigmoid => sigmoid(x),
            Self::Tanh => x.tanh(),
        }
    }
}

struct GroupedLinear {
    weights: Vec<f32>,
    inputs: usize,
    outputs: usize,
    groups: usize,
    act: Act,
}

impl GroupedLinear {
    fn load(
        m: &onnx::Model,
        name: &str,
        groups: usize,
        ni: usize,
        no: usize,
        act: Act,
    ) -> Result<Self> {
        let raw = tensor(m, name, &[groups, ni / groups, no / groups])?;
        let mut weights = vec![0.0; raw.len()];
        for g in 0..groups {
            for o in 0..no / groups {
                for i in 0..ni / groups {
                    weights[(g * (no / groups) + o) * (ni / groups) + i] =
                        raw[(g * (ni / groups) + i) * (no / groups) + o];
                }
            }
        }
        Ok(Self {
            weights,
            inputs: ni / groups,
            outputs: no / groups,
            groups,
            act,
        })
    }
    fn run(&self, x: &[f32], y: &mut [f32]) {
        for g in 0..self.groups {
            let x = &x[g * self.inputs..][..self.inputs];
            for o in 0..self.outputs {
                let row = g * self.outputs + o;
                y[row] = self
                    .act
                    .apply(dot(x, &self.weights[row * self.inputs..][..self.inputs]));
            }
        }
    }
}

struct Gru {
    weights: Vec<f32>,
    b: Vec<f32>,
    h: Vec<f32>,
    next: Vec<f32>,
    context: Vec<f32>,
    gates: Vec<f32>,
}

impl Gru {
    fn load(m: &onnx::Model, name: &str) -> Result<Self> {
        if node(m, name)?.op != "GRU" {
            return Err(bad("expected DFN3 GRU"));
        }
        let w = tensor(m, input(m, name, 1)?, &[1, 3 * HIDDEN, HIDDEN])?;
        let r = tensor(m, input(m, name, 2)?, &[1, 3 * HIDDEN, HIDDEN])?;
        let mut weights = vec![0.0; w.len() + r.len()];
        for row in 0..3 * HIDDEN {
            weights[row * 2 * HIDDEN..][..HIDDEN].copy_from_slice(&w[row * HIDDEN..][..HIDDEN]);
            weights[row * 2 * HIDDEN + HIDDEN..][..HIDDEN]
                .copy_from_slice(&r[row * HIDDEN..][..HIDDEN]);
        }
        Ok(Self {
            weights,
            b: tensor(m, input(m, name, 3)?, &[1, 6 * HIDDEN])?,
            h: vec![0.0; HIDDEN],
            next: vec![0.0; HIDDEN],
            context: vec![0.0; 2 * HIDDEN],
            gates: vec![0.0; 2 * HIDDEN],
        })
    }
    fn step(&mut self, x: &[f32], y: &mut [f32]) {
        // ONNX z/r/h order, linear_before_reset=1. Interleave W/R rows
        // and walk gates sequentially so six multi-MB streams become one.
        self.context[..HIDDEN].copy_from_slice(x);
        self.context[HIDDEN..].copy_from_slice(&self.h);
        for row in 0..2 * HIDDEN {
            self.gates[row] = sigmoid(
                dot(
                    &self.context,
                    &self.weights[row * 2 * HIDDEN..][..2 * HIDDEN],
                ) + self.b[row]
                    + self.b[3 * HIDDEN + row],
            );
        }
        for i in 0..HIDDEN {
            let row = 2 * HIDDEN + i;
            let weights = &self.weights[row * 2 * HIDDEN..][..2 * HIDDEN];
            let wx = dot(x, &weights[..HIDDEN]) + self.b[row];
            let rh = dot(&self.h, &weights[HIDDEN..]) + self.b[3 * HIDDEN + row];
            let z = self.gates[i];
            let reset = self.gates[HIDDEN + i];
            self.next[i] = (1.0 - z) * (wx + reset * rh).tanh() + z * self.h[i];
        }
        std::mem::swap(&mut self.h, &mut self.next);
        y.copy_from_slice(&self.h);
    }
}

struct Conv {
    weights: Vec<f32>,
    depth_weights: Vec<f32>,
    bias: Vec<f32>,
    ni: usize,
    no: usize,
    groups: usize,
    kt: usize,
    kf: usize,
    width: usize,
    stride: usize,
    transpose: bool,
    act: Act,
    cache: Vec<f32>,
    position: usize,
    patch: Vec<f32>,
}

impl Conv {
    fn load(
        m: &onnx::Model,
        name: &str,
        width: usize,
        stride: usize,
        groups: usize,
        act: Act,
    ) -> Result<Self> {
        let n = node(m, name)?;
        let transpose = n.op == "ConvTranspose";
        if n.op != "Conv" && !transpose {
            return Err(bad("expected DFN3 convolution"));
        }
        let raw = m
            .tensors
            .get(input(m, name, 1)?)
            .ok_or_else(|| bad("missing convolution weights"))?;
        if raw.dims.len() != 4 {
            return Err(bad("expected rank-four convolution weights"));
        }
        let (no, ni, kt, kf) = if transpose {
            (raw.dims[1] * groups, raw.dims[0], raw.dims[2], raw.dims[3])
        } else {
            (raw.dims[0], raw.dims[1] * groups, raw.dims[2], raw.dims[3])
        };
        // This export's transposed layers are depthwise, with no temporal axis.
        if transpose && (ni != groups || no != groups || kt != 1) {
            return Err(bad("unexpected DFN3 transposed convolution contract"));
        }
        let rows = ni / groups * kt * kf;
        let mut weights = vec![0.0; no * rows];
        for o in 0..no {
            for i in 0..ni / groups {
                for t in 0..kt {
                    for f in 0..kf {
                        weights[o * rows + (t * kf + f) * (ni / groups) + i] =
                            raw.values[((o * (ni / groups) + i) * kt + t) * kf + f];
                    }
                }
            }
        }
        // All exported BN affine/statistics have already been folded into these
        // Conv_* weights and biases by PyTorch; folding a second time is wrong.
        let bias = if n.inputs.len() > 2 {
            tensor(m, &n.inputs[2], &[no])?
        } else {
            vec![0.0; no]
        };
        let depth_weights = if ni == groups && no == groups {
            let mut packed = vec![0.0; raw.values.len()];
            for o in 0..no {
                for k in 0..kt * kf {
                    packed[k * no + o] = raw.values[o * kt * kf + k];
                }
            }
            packed
        } else {
            Vec::new()
        };
        Ok(Self {
            weights,
            depth_weights,
            bias,
            ni,
            no,
            groups,
            kt,
            kf,
            width,
            stride,
            transpose,
            act,
            cache: vec![0.0; kt * width * ni],
            position: 0,
            patch: vec![0.0; rows],
        })
    }
    fn run(&mut self, x: &[f32], y: &mut [f32]) {
        let frame = self.width * self.ni;
        self.cache[self.position * frame..][..frame].copy_from_slice(&x[..frame]);
        let ow = if self.transpose {
            self.width * self.stride
        } else {
            self.width.div_ceil(self.stride)
        };
        let ni = self.ni / self.groups;
        let no = self.no / self.groups;
        let rows = ni * self.kt * self.kf;
        if !self.depth_weights.is_empty() {
            for f in 0..ow {
                let out = &mut y[f * self.no..][..self.no];
                out.copy_from_slice(&self.bias);
                for t in 0..self.kt {
                    let time = (self.position + 1 + t) % self.kt;
                    for k in 0..self.kf {
                        let index = if self.transpose {
                            let v = f as isize + (self.kf / 2) as isize - k as isize;
                            if v % self.stride as isize == 0 {
                                v / self.stride as isize
                            } else {
                                -1
                            }
                        } else {
                            (f * self.stride + k) as isize - (self.kf / 2) as isize
                        };
                        if index >= 0 && (index as usize) < self.width {
                            channel_fma(
                                out,
                                &self.cache[time * frame + index as usize * self.ni..][..self.ni],
                                &self.depth_weights[(t * self.kf + k) * self.no..][..self.no],
                            );
                        }
                    }
                }
                for value in out {
                    *value = self.act.apply(*value);
                }
            }
            self.position = (self.position + 1) % self.kt;
            return;
        }
        for f in 0..ow {
            for g in 0..self.groups {
                for t in 0..self.kt {
                    let time = (self.position + 1 + t) % self.kt;
                    for k in 0..self.kf {
                        let index = if self.transpose {
                            let v = f as isize + (self.kf / 2) as isize - k as isize;
                            if v % self.stride as isize == 0 {
                                v / self.stride as isize
                            } else {
                                -1
                            }
                        } else {
                            (f * self.stride + k) as isize - (self.kf / 2) as isize
                        };
                        let patch = &mut self.patch[(t * self.kf + k) * ni..][..ni];
                        if index >= 0 && (index as usize) < self.width {
                            patch.copy_from_slice(
                                &self.cache[time * frame + index as usize * self.ni + g * ni..]
                                    [..ni],
                            );
                        } else {
                            patch.fill(0.0);
                        }
                    }
                }
                for o in g * no..(g + 1) * no {
                    y[f * self.no + o] = self
                        .act
                        .apply(self.bias[o] + dot(&self.patch, &self.weights[o * rows..][..rows]));
                }
            }
        }
        self.position = (self.position + 1) % self.kt;
    }
}

struct Encoder {
    erb: [Conv; 7],
    df: [Conv; 4],
    df_fc: GroupedLinear,
    linear_in: GroupedLinear,
    gru: Gru,
    linear_out: GroupedLinear,
    lsnr_w: Vec<f32>,
    lsnr_b: f32,
    e: [Vec<f32>; 4],
    c0: Vec<f32>,
    emb: Vec<f32>,
    a: Vec<f32>,
    b: Vec<f32>,
}

impl Encoder {
    fn load(m: &onnx::Model) -> Result<Self> {
        Ok(Self {
            erb: [
                Conv::load(m, "/erb_conv0/1/Conv", 32, 1, 1, Act::Relu)?,
                Conv::load(m, "/erb_conv1/1/Conv", 32, 2, 64, Act::None)?,
                Conv::load(m, "/erb_conv1/2/Conv", 16, 1, 1, Act::Relu)?,
                Conv::load(m, "/erb_conv2/Conv", 16, 2, 64, Act::None)?,
                Conv::load(m, "/erb_conv2/Conv_1", 8, 1, 1, Act::Relu)?,
                Conv::load(m, "/erb_conv3/1/Conv", 8, 1, 64, Act::None)?,
                Conv::load(m, "/erb_conv3/2/Conv", 8, 1, 1, Act::Relu)?,
            ],
            df: [
                Conv::load(m, "/df_conv0/1/Conv", 96, 1, 2, Act::None)?,
                Conv::load(m, "/df_conv0/2/Conv", 96, 1, 1, Act::Relu)?,
                Conv::load(m, "/df_conv1/Conv", 96, 2, 64, Act::None)?,
                Conv::load(m, "/df_conv1/Conv_1", 48, 1, 1, Act::Relu)?,
            ],
            df_fc: GroupedLinear::load(m, "df_fc_emb.0.weight", 16, 3072, 512, Act::Relu)?,
            linear_in: GroupedLinear::load(
                m,
                "emb_gru.linear_in.0.weight",
                16,
                512,
                512,
                Act::Relu,
            )?,
            gru: Gru::load(m, "/emb_gru/GRU")?,
            linear_out: GroupedLinear::load(
                m,
                "emb_gru.linear_out.0.weight",
                16,
                512,
                512,
                Act::Relu,
            )?,
            lsnr_w: tensor(m, "onnx::MatMul_450", &[512, 1])?,
            lsnr_b: tensor(m, "lsnr_fc.0.bias", &[1])?[0],
            e: [
                vec![0.0; 2048],
                vec![0.0; 1024],
                vec![0.0; 512],
                vec![0.0; 512],
            ],
            c0: vec![0.0; 6144],
            emb: vec![0.0; 512],
            a: vec![0.0; 6144],
            b: vec![0.0; 6144],
        })
    }
    fn run(&mut self, erb: &[f32], cplx: &[f32], range: [f32; 2]) -> f32 {
        self.erb[0].run(erb, &mut self.e[0]);
        for i in 0..3 {
            self.erb[1 + i * 2].run(&self.e[i], &mut self.a);
            self.erb[2 + i * 2].run(&self.a, &mut self.e[i + 1]);
        }
        self.df[0].run(cplx, &mut self.a);
        self.df[1].run(&self.a, &mut self.c0);
        self.df[2].run(&self.c0, &mut self.a);
        self.df[3].run(&self.a, &mut self.b);
        self.df_fc.run(&self.b[..3072], &mut self.a[..512]);
        for i in 0..512 {
            self.a[i] += self.e[3][i];
        }
        self.linear_in.run(&self.a[..512], &mut self.b[..512]);
        self.gru.step(&self.b[..512], &mut self.a[..512]);
        self.linear_out.run(&self.a[..512], &mut self.emb);
        sigmoid(self.lsnr_b + dot(&self.emb, &self.lsnr_w)) * (range[1] - range[0]) + range[0]
    }
}

struct ErbDecoder {
    linear_in: GroupedLinear,
    gru: [Gru; 2],
    linear_out: GroupedLinear,
    pathways: [Conv; 4],
    convs: [Conv; 7],
    a: Vec<f32>,
    b: Vec<f32>,
    c: Vec<f32>,
    mask: [f32; 32],
}

impl ErbDecoder {
    fn load(m: &onnx::Model) -> Result<Self> {
        Ok(Self {
            linear_in: GroupedLinear::load(
                m,
                "emb_gru.linear_in.0.weight",
                16,
                512,
                512,
                Act::Relu,
            )?,
            gru: [
                Gru::load(m, "/emb_gru/GRU")?,
                Gru::load(m, "/emb_gru/GRU_1")?,
            ],
            linear_out: GroupedLinear::load(
                m,
                "emb_gru.linear_out.0.weight",
                16,
                512,
                512,
                Act::Relu,
            )?,
            pathways: [
                Conv::load(m, "/conv3p/0/Conv", 8, 1, 64, Act::Relu)?,
                Conv::load(m, "/conv2p/Conv", 8, 1, 64, Act::Relu)?,
                Conv::load(m, "/conv1p/Conv", 16, 1, 64, Act::Relu)?,
                Conv::load(m, "/conv0p/Conv", 32, 1, 64, Act::Relu)?,
            ],
            convs: [
                Conv::load(m, "/convt3/Conv", 8, 1, 64, Act::None)?,
                Conv::load(m, "/convt3/Conv_1", 8, 1, 1, Act::Relu)?,
                Conv::load(m, "/convt2/0/ConvTranspose", 8, 2, 64, Act::None)?,
                Conv::load(m, "/convt2/1/Conv", 16, 1, 1, Act::Relu)?,
                Conv::load(m, "/convt1/ConvTranspose", 16, 2, 64, Act::None)?,
                Conv::load(m, "/convt1/Conv", 32, 1, 1, Act::Relu)?,
                Conv::load(m, "/conv0_out/1/Conv", 32, 1, 1, Act::Sigmoid)?,
            ],
            a: vec![0.0; 2048],
            b: vec![0.0; 2048],
            c: vec![0.0; 2048],
            mask: [0.0; 32],
        })
    }
    fn run(&mut self, enc: &Encoder) {
        self.linear_in.run(&enc.emb, &mut self.a[..512]);
        self.gru[0].step(&self.a[..512], &mut self.b[..512]);
        self.gru[1].step(&self.b[..512], &mut self.a[..512]);
        self.linear_out.run(&self.a[..512], &mut self.b[..512]);
        for i in 0..4 {
            let n = enc.e[3 - i].len();
            self.pathways[i].run(&enc.e[3 - i], &mut self.a);
            for j in 0..n {
                self.a[j] += self.b[j];
            }
            if i < 3 {
                self.convs[i * 2].run(&self.a, &mut self.c);
                self.convs[i * 2 + 1].run(&self.c, &mut self.b);
            } else {
                self.convs[6].run(&self.a, &mut self.mask);
            }
        }
    }
}

struct DfDecoder {
    linear_in: GroupedLinear,
    gru: [Gru; 3],
    skip: GroupedLinear,
    linear_out: GroupedLinear,
    pathway: [Conv; 2],
    a: Vec<f32>,
    b: Vec<f32>,
    c: Vec<f32>,
    coefficients: Vec<f32>,
}

impl DfDecoder {
    fn load(m: &onnx::Model) -> Result<Self> {
        Ok(Self {
            linear_in: GroupedLinear::load(m, "df_gru.linear_in.0.weight", 8, 512, 512, Act::Relu)?,
            gru: [
                Gru::load(m, "/df_gru/gru/GRU")?,
                Gru::load(m, "/df_gru/gru/GRU_1")?,
                Gru::load(m, "/df_gru/gru/GRU_2")?,
            ],
            skip: GroupedLinear::load(m, "df_skip.weight", 16, 512, 512, Act::None)?,
            linear_out: GroupedLinear::load(m, "df_out.0.weight", 16, 512, 960, Act::Tanh)?,
            pathway: [
                Conv::load(m, "/df_convp/df_convp.1/Conv", 96, 1, 2, Act::None)?,
                Conv::load(m, "/df_convp/df_convp.2/Conv", 96, 1, 1, Act::Relu)?,
            ],
            a: vec![0.0; 960],
            b: vec![0.0; 960],
            c: vec![0.0; 960],
            coefficients: vec![0.0; 960],
        })
    }
    fn run(&mut self, enc: &Encoder) {
        self.linear_in.run(&enc.emb, &mut self.a[..512]);
        self.gru[0].step(&self.a[..512], &mut self.b[..512]);
        self.gru[1].step(&self.b[..512], &mut self.a[..512]);
        self.gru[2].step(&self.a[..512], &mut self.b[..512]);
        self.skip.run(&enc.emb, &mut self.a[..512]);
        for i in 0..512 {
            self.b[i] += self.a[i];
        }
        self.linear_out.run(&self.b[..512], &mut self.coefficients);
        self.pathway[0].run(&enc.c0, &mut self.a);
        self.pathway[1].run(&self.a, &mut self.c);
        for i in 0..960 {
            self.coefficients[i] += self.c[i];
        }
        // The unused df_fc_a output is pruned by official tract's coefs outlet.
    }
}

/// Number of frames executed by each stage (useful for distinguishing gated RTF).
#[derive(Debug, Clone, Copy, Default, serde::Serialize)]
pub struct Dfn3StageCounts {
    /// Encoder frames, including LSNR estimation.
    pub encoder: u64,
    /// ERB-mask decoder frames.
    pub erb_decoder: u64,
    /// Deep-filter decoder frames.
    pub df_decoder: u64,
    /// Official low-energy early exits.
    pub silence_skips: u64,
}

/// Allocation-free 48 kHz / 480-hop official DFN3-LL audio engine.
pub struct Dfn3Native {
    enc: Encoder,
    erb_dec: ErbDecoder,
    df_dec: DfDecoder,
    forward: MixedRadix<f32>,
    inverse: MixedRadix<f32>,
    fft: Vec<Complex32>,
    scratch: Vec<Complex32>,
    window: Vec<f32>,
    history: Vec<f32>,
    overlap: Vec<f32>,
    spectrum_ring: Vec<Complex32>,
    spectrum_position: usize,
    erb_widths: [usize; 32],
    mean: [f32; 32],
    unit: [f32; 96],
    range: [f32; 2],
    thresholds: [f32; 3],
    alpha: f32,
    gating: bool,
    skip_counter: usize,
    last_lsnr: f32,
    counts: Dfn3StageCounts,
    input: [f32; HOP],
    output: [f32; HOP],
    position: usize,
}

impl Dfn3Native {
    /// Verify and load the official archive from a model cache directory (or
    /// accept the archive path directly). All weights and scratch are allocated here.
    pub fn load(path: &Path) -> Result<Self> {
        Self::load_with_gating(path, true)
    }

    /// Load with LSNR thresholds disabled for full-stage benchmark/parity.
    /// The official low-energy early exit remains unchanged.
    pub fn load_full_inference(path: &Path) -> Result<Self> {
        Self::load_with_gating(path, false)
    }

    fn load_with_gating(path: &Path, gating: bool) -> Result<Self> {
        let (filename, expected) = crate::denoiser::model_artifact(crate::config::DenoiserBackend::DeepFilterNet3Ll)?;
        let path = if path.is_dir() {
            path.join(filename)
        } else {
            path.to_owned()
        };
        let bytes = std::fs::read(&path)?;
        let actual = format!("{:x}", Sha256::digest(&bytes));
        if actual != expected {
            return Err(bad(format!(
                "DFN3 archive SHA-256 mismatch: expected {expected}, got {actual}"
            )));
        }
        let mut archive = tar::Archive::new(flate2::read::GzDecoder::new(bytes.as_slice()));
        let mut enc = None;
        let mut erb_dec = None;
        let mut df_dec = None;
        let mut config = String::new();
        for entry in archive.entries()? {
            let mut entry = entry?;
            let path = entry.path()?.into_owned();
            if path.ends_with("config.ini") {
                entry.read_to_string(&mut config)?;
            } else {
                let target = if path.ends_with("enc.onnx") {
                    &mut enc
                } else if path.ends_with("erb_dec.onnx") {
                    &mut erb_dec
                } else if path.ends_with("df_dec.onnx") {
                    &mut df_dec
                } else {
                    continue;
                };
                let mut bytes = Vec::new();
                entry.read_to_end(&mut bytes)?;
                *target = Some(load_graph(&bytes)?);
            }
        }
        let value = |section: &str, key: &str| -> Result<f32> {
            let mut current = "";
            for line in config.lines().map(str::trim) {
                if line.starts_with('[') && line.ends_with(']') {
                    current = &line[1..line.len() - 1];
                }
                if current == section {
                    if let Some((k, v)) = line.split_once('=') {
                        if k.trim() == key {
                            return v
                                .trim()
                                .parse()
                                .map_err(|_| bad(format!("invalid config [{section}] {key}")));
                        }
                    }
                }
            }
            Err(bad(format!("missing config [{section}] {key}")))
        };
        for (section, key, expected) in [
            ("df", "sr", 48000.0),
            ("df", "fft_size", 960.0),
            ("df", "hop_size", 480.0),
            ("df", "nb_erb", 32.0),
            ("df", "nb_df", 96.0),
            ("df", "df_order", 5.0),
            ("df", "df_lookahead", 0.0),
            ("df", "min_nb_erb_freqs", 2.0),
            ("deepfilternet", "conv_lookahead", 0.0),
        ] {
            if value(section, key)? != expected {
                return Err(bad(format!("unexpected DFN3 config [{section}] {key}")));
            }
        }
        let range = [value("df", "lsnr_min")?, value("df", "lsnr_max")?];
        let alpha =
            ((-(HOP as f32 / 48000.0) / value("df", "norm_tau")?).exp() * 1000.0).round() / 1000.0;
        // Direct 15×64 FFT instantiation avoids linking the general planner and
        // its unused kernels into the static Cortex-A35 executable.
        let fft = |direction| {
            MixedRadix::new(
                Arc::new(MixedRadix::new(
                    Arc::new(Butterfly3::new(direction)),
                    Arc::new(Butterfly5::new(direction)),
                )),
                Arc::new(Radix4::new(64, direction)),
            )
        };
        let forward = fft(FftDirection::Forward);
        let inverse = fft(FftDirection::Inverse);
        let scratch = forward
            .get_inplace_scratch_len()
            .max(inverse.get_inplace_scratch_len());
        Ok(Self {
            enc: Encoder::load(&enc.ok_or_else(|| bad("archive missing enc.onnx"))?)?,
            erb_dec: ErbDecoder::load(
                &erb_dec.ok_or_else(|| bad("archive missing erb_dec.onnx"))?,
            )?,
            df_dec: DfDecoder::load(&df_dec.ok_or_else(|| bad("archive missing df_dec.onnx"))?)?,
            forward,
            inverse,
            fft: vec![Complex32::default(); FFT],
            scratch: vec![Complex32::default(); scratch],
            window: (0..FFT)
                .map(|n| {
                    let sin = (std::f64::consts::PI * (n as f64 + 0.5) / FFT as f64).sin();
                    (0.5 * std::f64::consts::PI * sin * sin).sin() as f32
                })
                .collect(),
            history: vec![0.0; HOP],
            overlap: vec![0.0; HOP],
            spectrum_ring: vec![Complex32::default(); ORDER * BINS],
            spectrum_position: 0,
            erb_widths: erb_widths(),
            mean: std::array::from_fn(|i| -60.0 + i as f32 * (-30.0 / 31.0)),
            unit: std::array::from_fn(|i| 0.001 + i as f32 * ((0.0001 - 0.001) / 95.0)),
            range,
            alpha,
            thresholds: if gating {
                [-10.0, 30.0, 20.0]
            } else {
                [-100.0, 100.0, 100.0]
            },
            gating,
            skip_counter: 0,
            last_lsnr: range[0],
            counts: Dfn3StageCounts::default(),
            input: [0.0; HOP],
            output: [0.0; HOP],
            position: 0,
        })
    }

    /// Native model sample rate.
    pub fn sample_rate_hz(&self) -> u32 {
        48000
    }
    /// Native inference hop.
    pub fn hop_samples(&self) -> usize {
        HOP
    }
    /// Whether the official runtime LSNR early exits are enabled.
    pub fn lsnr_gating_enabled(&self) -> bool {
        self.gating
    }
    /// Most recent local SNR estimate in dB.
    pub fn last_lsnr_db(&self) -> f32 {
        self.last_lsnr
    }
    /// Accumulated stage execution counts, including warmup.
    pub fn stage_counts(&self) -> Dfn3StageCounts {
        self.counts
    }

    /// Process one finite 480-sample frame, allocating nothing on success.
    pub fn process_frame(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        if input.len() != HOP || output.len() != HOP || input.iter().any(|x| !x.is_finite()) {
            return Err(Error::Invalid(
                "DFN3 requires one finite 480-sample hop".into(),
            ));
        }
        if input.iter().map(|x| x * x).sum::<f32>() / (HOP as f32) < 1e-7 {
            self.skip_counter += 1;
        } else {
            self.skip_counter = 0;
        }
        if self.skip_counter > 5 {
            output.fill(0.0);
            self.last_lsnr = -15.0;
            self.counts.silence_skips += 1;
            return Ok(());
        }
        for i in 0..HOP {
            self.fft[i] = Complex32::new(self.history[i] * self.window[i], 0.0);
            self.fft[HOP + i] = Complex32::new(input[i] * self.window[HOP + i], 0.0);
        }
        self.history.copy_from_slice(input);
        self.forward
            .process_with_scratch(&mut self.fft, &mut self.scratch);
        for x in &mut self.fft[..BINS] {
            *x *= 1.0 / 960.0;
        }
        let current = self.spectrum_position;
        self.spectrum_ring[current * BINS..][..BINS].copy_from_slice(&self.fft[..BINS]);
        let mut erb = [0.0; 32];
        let mut cplx = [0.0; 192];
        let mut start = 0;
        for (i, &width) in self.erb_widths.iter().enumerate() {
            let k = 1.0 / width as f32;
            let mut power = 0.0;
            for s in &self.fft[start..start + width] {
                power += (s.re * s.re + s.im * s.im) * k;
            }
            let db = (power + 1e-10).log10() * 10.0;
            self.mean[i] = db * (1.0 - self.alpha) + self.mean[i] * self.alpha;
            erb[i] = (db - self.mean[i]) / 40.0;
            start += width;
        }
        for i in 0..DF_BINS {
            self.unit[i] = self.fft[i].norm() * (1.0 - self.alpha) + self.unit[i] * self.alpha;
            let norm = self.unit[i].sqrt();
            cplx[i * 2] = self.fft[i].re / norm;
            cplx[i * 2 + 1] = self.fft[i].im / norm;
        }
        let lsnr = self.enc.run(&erb, &cplx, self.range);
        self.last_lsnr = lsnr;
        self.counts.encoder += 1;
        let [min, max_erb, max_df] = self.thresholds;
        let (gains, zeros, df) = if lsnr < min {
            (false, true, false)
        } else if lsnr > max_erb {
            (false, false, false)
        } else if lsnr > max_df {
            (true, false, false)
        } else {
            (true, false, true)
        };
        if gains {
            self.erb_dec.run(&self.enc);
            self.counts.erb_decoder += 1;
        }
        if gains || zeros {
            let mut start = 0;
            for i in 0..32 {
                let gain = if zeros { 0.0 } else { self.erb_dec.mask[i] };
                for s in &mut self.fft[start..start + self.erb_widths[i]] {
                    *s *= gain;
                }
                start += self.erb_widths[i];
            }
            self.skip_counter = 0;
        } else {
            self.skip_counter += 1;
        }
        if df {
            self.df_dec.run(&self.enc);
            self.counts.df_decoder += 1;
            self.fft[..DF_BINS].fill(Complex32::default());
            for t in 0..ORDER {
                let time = (current + 1 + t) % ORDER;
                for f in 0..DF_BINS {
                    let ix = f * ORDER * 2 + t * 2;
                    let coef = Complex32::new(
                        self.df_dec.coefficients[ix],
                        self.df_dec.coefficients[ix + 1],
                    );
                    self.fft[f] += self.spectrum_ring[time * BINS + f] * coef;
                }
            }
        }
        self.spectrum_position = (current + 1) % ORDER;
        self.fft[0].im = 0.0;
        self.fft[BINS - 1].im = 0.0;
        for f in BINS..FFT {
            self.fft[f] = self.fft[FFT - f].conj();
        }
        self.inverse
            .process_with_scratch(&mut self.fft, &mut self.scratch);
        for i in 0..HOP {
            output[i] = self.fft[i].re * self.window[i] + self.overlap[i];
            self.overlap[i] = self.fft[HOP + i].re * self.window[HOP + i];
        }
        if output.iter().any(|v| !v.is_finite()) {
            return Err(bad("DFN3 returned nonfinite audio"));
        }
        Ok(())
    }

    /// Alias used by the benchmark and other native-hop adapters.
    pub fn process_native_hop(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        self.process_frame(input, output)
    }
}

fn erb_widths() -> [usize; 32] {
    // Match libDF's single-precision ERB boundaries and minimum-bin carry.
    let high = 9.265_f32 * (24000.0_f32 / (24.7 * 9.265)).ln_1p();
    let step = high / 32.0;
    let mut widths = [0; 32];
    let mut previous = 0_i32;
    let mut over = 0_i32;
    for i in 1..=32 {
        let f = 24.7 * 9.265 * ((i as f32 * step / 9.265).exp() - 1.0);
        let fb = (f / 50.0).round() as i32;
        let mut n = fb - previous - over;
        if n < 2 {
            over = 2 - n;
            n = 2;
        } else {
            over = 0;
        }
        widths[i - 1] = n as usize;
        previous = fb;
    }
    widths[31] += 1;
    widths[31] -= widths.iter().sum::<usize>() - BINS;
    widths
}

impl PostFilter for Dfn3Native {
    fn validate_format(&self, rate: u32, samples: usize) -> Result<()> {
        if rate != 48000 || samples == 0 {
            return Err(Error::Invalid(
                "DFN3 native requires 48000 Hz and a nonempty block".into(),
            ));
        }
        Ok(())
    }
    fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
        if mono.iter().any(|v| !v.is_finite()) {
            return Err(Error::Invalid("DFN3 input contains nonfinite audio".into()));
        }
        for sample in mono {
            self.input[self.position] = *sample;
            *sample = self.output[self.position];
            self.position += 1;
            if self.position == HOP {
                let input = self.input;
                let mut output = [0.0; HOP];
                self.process_frame(&input, &mut output)?;
                self.output = output;
                self.position = 0;
            }
        }
        Ok(PostFilterStatus::default())
    }
}
