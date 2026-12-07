//! Parameterized native FastEnhancer-T/B engine; official 48k and DNS16k graphs.
//! Dimensions, recurrent cache shapes and attention heads come from ONNX.
//! All graph buffers and FFT scratch are allocated once in `load`.
use crate::array_dsp::{PostFilter, PostFilterStatus};
use crate::config::DenoiserBackend;
use crate::native_audio::{artifact, Audio, NativeSpectrum, Spectrum};
use crate::native_graph::Graph;
use crate::{Error, Result};
use std::path::Path;

/// Zero-allocation, pure Rust + AArch64 NEON / x86-64 SSE2 streaming engine.
pub struct FastEnhancerNative {
    audio: Audio<NativeSpectrum>,
}

impl FastEnhancerNative {
    /// Load one of the three SHA-pinned official streaming spectral exports.
    pub fn load(backend: DenoiserBackend, cache: &Path) -> Result<Self> {
        if !matches!(
            backend,
            DenoiserBackend::FastEnhancerT48k
                | DenoiserBackend::FastEnhancerB48k
                | DenoiserBackend::FastEnhancerB16k
        ) {
            return Err(Error::Denoiser("expected a FastEnhancer backend".into()));
        }
        let (a, path) = artifact(backend, cache)?;
        Ok(Self {
            audio: Audio::new(NativeSpectrum(Graph::load(&path)?), &a),
        })
    }
    /// Native sample rate; no split-band or resampling path.
    pub fn sample_rate_hz(&self) -> u32 {
        self.audio.sample_rate_hz()
    }
    /// Official native hop, 512 at 48k or 256 at 16k.
    pub fn hop_samples(&self) -> usize {
        self.audio.hop_samples()
    }
    /// Streaming STFT, neural graph and overlap-add synthesis; zero allocations.
    pub fn process_frame(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        self.audio.process_frame(input, output)
    }
    /// Benchmark-compatible native-hop interface.
    pub fn process_native_hop(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        self.process_frame(input, output)
    }
    /// In-place [frequency, real/imag] spectral interface, including cache advance.
    pub fn process_spectrum(&mut self, spectrum: &mut [f32]) -> Result<()> {
        self.audio.engine.process_spectrum(spectrum)
    }
    /// Most recent recurrent output cache; index starts at zero.
    pub fn cache(&self, index: usize) -> &[f32] {
        self.audio.engine.cache(index)
    }
}
impl PostFilter for FastEnhancerNative {
    fn validate_format(&self, rate: u32, samples: usize) -> Result<()> {
        self.audio.validate_format(rate, samples)
    }
    fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
        self.audio.process(mono)
    }
}
