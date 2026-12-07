//! Native UL-UNAS DNS3: grouped/depthwise convolutions, TFA, dual-path GRUs.
//! BatchNorm is folded into convolution weights at load time.
use crate::array_dsp::{PostFilter, PostFilterStatus};
use crate::config::DenoiserBackend;
use crate::native_audio::{artifact, Audio, NativeSpectrum, Spectrum};
use crate::native_graph::Graph;
use crate::Result;
use std::path::Path;

/// Official 16k streaming engine, pure Rust + AArch64 NEON / x86-64 SSE2.
pub struct UlUnasNative {
    audio: Audio<NativeSpectrum>,
}

impl UlUnasNative {
    /// Load the SHA-pinned official simplified streaming DNS3 export.
    pub fn load(cache: &Path) -> Result<Self> {
        let (a, path) = artifact(DenoiserBackend::UlUnas16k, cache)?;
        Ok(Self {
            audio: Audio::new(NativeSpectrum(Graph::load(&path)?), &a),
        })
    }
    /// Native 16k sample rate.
    pub fn sample_rate_hz(&self) -> u32 {
        self.audio.sample_rate_hz()
    }
    /// Official 256-sample hop.
    pub fn hop_samples(&self) -> usize {
        self.audio.hop_samples()
    }
    /// Centered periodic-Hann STFT and synthesis; first output hop is latency silence.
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
    /// Most recent conv/TFA/inter cache; index starts at zero.
    pub fn cache(&self, index: usize) -> &[f32] {
        self.audio.engine.cache(index)
    }
}
impl PostFilter for UlUnasNative {
    fn validate_format(&self, rate: u32, samples: usize) -> Result<()> {
        self.audio.validate_format(rate, samples)
    }
    fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
        self.audio.process(mono)
    }
}
