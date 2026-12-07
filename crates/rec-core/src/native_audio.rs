//! Framing verified against pinned upstream ONNXSTFT and UL-UNAS streaming demo.
use rustfft::{algorithm::Radix4, num_complex::Complex32, Fft, FftDirection};
use std::path::{Path, PathBuf};

use crate::array_dsp::PostFilterStatus;
use crate::config::DenoiserBackend;
use crate::native_graph::Graph;
use crate::{Error, Result};

#[derive(serde::Deserialize)]
pub(crate) struct Artifact {
    pub backend: DenoiserBackend,
    pub filename: String,
    pub sha256: String,
    pub sample_rate_hz: u32,
    pub fft_samples: usize,
    pub hop_samples: usize,
}

pub(crate) fn artifact(backend: DenoiserBackend, cache: &Path) -> Result<(Artifact, PathBuf)> {
    #[derive(serde::Deserialize)]
    struct Manifest {
        models: Vec<Artifact>,
    }
    let manifest: Manifest = serde_json::from_str(include_str!("../models.json"))?;
    let a = manifest
        .models
        .into_iter()
        .find(|a| a.backend == backend)
        .ok_or_else(|| Error::Denoiser("model missing from models.json".into()))?;
    let path = cache.join(&a.filename);
    let actual = crate::storage::sha256_file(&path)?;
    if actual != a.sha256 {
        return Err(Error::Denoiser(format!(
            "{} SHA-256 mismatch: expected {}, got {actual}",
            path.display(),
            a.sha256
        )));
    }
    Ok((a, path))
}

pub(crate) trait Spectrum {
    fn process_spectrum(&mut self, spectrum: &mut [f32]) -> Result<()>;
    fn cache(&self, index: usize) -> &[f32];
}

pub(crate) struct NativeSpectrum(pub Graph);
impl Spectrum for NativeSpectrum {
    fn process_spectrum(&mut self, spectrum: &mut [f32]) -> Result<()> {
        if self.0.input_mut(0).len() != spectrum.len() {
            return Err(Error::Denoiser("spectrum shape mismatch".into()));
        }
        self.0.input_mut(0).copy_from_slice(spectrum);
        self.0.run();
        spectrum.copy_from_slice(self.0.output(0));
        self.0.advance_caches();
        Ok(())
    }
    fn cache(&self, index: usize) -> &[f32] {
        self.0.output(index + 1)
    }
}

pub(crate) struct Audio<E> {
    pub engine: E,
    rate: u32,
    hop: usize,
    fft: Radix4<f32>,
    ifft: Radix4<f32>,
    scratch: Vec<Complex32>,
    buffer: Vec<Complex32>,
    spectrum: Vec<f32>,
    window: Vec<f32>,
    synthesis: Vec<f32>,
    history: Vec<f32>,
    overlap: Vec<f32>,
    centered: bool,
    started: bool,
    pending: Vec<f32>,
    ready: Vec<f32>,
    filled: usize,
}

impl<E: Spectrum> Audio<E> {
    pub fn new(engine: E, a: &Artifact) -> Self {
        let n = a.fft_samples;
        let hop = a.hop_samples;
        let fft = Radix4::new(n, FftDirection::Forward);
        let ifft = Radix4::new(n, FftDirection::Inverse);
        let scratch_len = fft
            .get_inplace_scratch_len()
            .max(ifft.get_inplace_scratch_len());
        let window: Vec<f32> = (0..n)
            .map(|i| 0.5 - 0.5 * (std::f32::consts::TAU * i as f32 / n as f32).cos())
            .collect();
        let synthesis = window
            .iter()
            .enumerate()
            .map(|(i, &w)| w / (window[i % hop].powi(2) + window[i % hop + hop].powi(2)) / n as f32)
            .collect();
        Self {
            engine,
            rate: a.sample_rate_hz,
            hop,
            fft,
            ifft,
            scratch: vec![Complex32::default(); scratch_len],
            buffer: vec![Complex32::default(); n],
            spectrum: vec![0.0; (n / 2 + 1) * 2],
            window,
            synthesis,
            history: vec![0.0; hop],
            overlap: vec![0.0; hop],
            centered: a.backend == DenoiserBackend::UlUnas16k,
            started: false,
            pending: vec![0.0; hop],
            ready: vec![0.0; hop],
            filled: 0,
        }
    }
    pub fn sample_rate_hz(&self) -> u32 {
        self.rate
    }
    pub fn hop_samples(&self) -> usize {
        self.hop
    }
    pub fn validate_format(&self, rate: u32, samples: usize) -> Result<()> {
        if rate != self.rate || samples == 0 {
            return Err(Error::Denoiser(format!(
                "native denoiser requires {} Hz and a nonempty mono block",
                self.rate
            )));
        }
        Ok(())
    }
    pub fn process_frame(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        if input.len() != self.hop || output.len() != self.hop {
            return Err(Error::Denoiser(
                "native denoiser requires one exact hop".into(),
            ));
        }
        if self.centered && !self.started {
            // torch.stft(center=True, pad_mode="reflect"); the unknown x[hop]
            // multiplies window[0]=0, so the first hop suffices for this frame.
            self.history[0] = 0.0;
            for i in 1..self.hop {
                self.history[i] = input[self.hop - i];
            }
        }
        for (i, &v) in self.history.iter().chain(input).enumerate() {
            self.buffer[i] = Complex32::new(v * self.window[i], 0.0);
        }
        self.history.copy_from_slice(input);
        self.fft
            .process_with_scratch(&mut self.buffer, &mut self.scratch);
        for (s, v) in self.spectrum.chunks_exact_mut(2).zip(&self.buffer) {
            s[0] = v.re;
            s[1] = v.im;
        }
        self.engine.process_spectrum(&mut self.spectrum)?;
        for (v, s) in self.buffer.iter_mut().zip(self.spectrum.chunks_exact(2)) {
            *v = Complex32::new(s[0], s[1]);
        }
        let n = self.buffer.len();
        for i in n / 2 + 1..n {
            self.buffer[i] = self.buffer[n - i].conj();
        }
        self.ifft
            .process_with_scratch(&mut self.buffer, &mut self.scratch);
        for (i, o) in output.iter_mut().enumerate() {
            *o = self.overlap[i] + self.buffer[i].re * self.synthesis[i];
            self.overlap[i] = self.buffer[i + self.hop].re * self.synthesis[i + self.hop];
        }
        if self.centered && !self.started {
            output.fill(0.0);
        }
        self.started = true;
        Ok(())
    }
    pub fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
        // Queue one native hop for arbitrary recorder block sizes. All queues
        // and their output copy scratch exist at load time.
        for sample in mono {
            self.pending[self.filled] = *sample;
            *sample = self.ready[self.filled];
            self.filled += 1;
            if self.filled == self.hop {
                // Move the fixed queues out of self without allocating.
                let mut input = std::mem::take(&mut self.pending);
                let mut output = std::mem::take(&mut self.ready);
                let result = self.process_frame(&input, &mut output);
                input.fill(0.0);
                self.pending = input;
                self.ready = output;
                self.filled = 0;
                result?;
            }
        }
        Ok(PostFilterStatus::default())
    }
}
