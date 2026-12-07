//! Switchable, mono-only inference. Models are loaded from disk, never embedded.
//! GTCRN preserves its three explicit recurrent caches; DFN3 uses the official
//! pure-Rust tract-pulse runtime, including its ERB/STFT/deep-filter state.

use std::path::Path;

use crate::array_dsp::{NoPostFilter, PostFilter, WienerPostFilter};
use crate::config::DenoiserBackend;
#[cfg(any(
    not(feature = "onnx"),
    not(feature = "gtcrn-native"),
    not(feature = "dfn3-native"),
    not(feature = "fastenhancer-native"),
    not(feature = "ulunas-native")
))]
use crate::Error;
use crate::Result;

/// Host download/cache location. Pass an explicit on-device path when deploying.
/// Verified models supplied by the image or a caller-selected cache.
pub fn default_model_cache() -> std::path::PathBuf {
    std::env::var_os("E1_MODEL_DIR").map(std::path::PathBuf::from)
        .unwrap_or_else(|| std::path::PathBuf::from(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Prefix, "share/e1/models")))
}

/// Filename and digest have exactly one source: the checked-in model manifest.
pub(crate) fn model_artifact(backend: DenoiserBackend) -> Result<(String, String)> {
    #[derive(serde::Deserialize)]
    struct Model { backend: DenoiserBackend, filename: String, sha256: String }
    #[derive(serde::Deserialize)]
    struct Manifest { models: Vec<Model> }
    let manifest: Manifest = serde_json::from_str(include_str!("../models.json"))?;
    let model = manifest.models.into_iter().find(|model| model.backend == backend)
        .ok_or_else(|| Error::Denoiser("backend missing from models.json".into()))?;
    Ok((model.filename, model.sha256))
}

/// Construct the requested backend. Missing models/unsupported rates are errors;
/// callers may explicitly select Wiener, but the core never silently substitutes it.
pub fn create_post_filter(
    backend: DenoiserBackend,
    sample_rate_hz: u32,
    model_cache: &Path,
) -> Result<Box<dyn PostFilter>> {
    match backend {
        DenoiserBackend::Off => Ok(Box::new(NoPostFilter)),
        DenoiserBackend::Wiener => Ok(Box::new(WienerPostFilter::new(sample_rate_hz)?)),
        DenoiserBackend::GtcrnNative => {
            #[cfg(feature = "gtcrn-native")]
            {
                let filter = crate::gtcrn_native::GtcrnNativeAudio::load(model_cache)?;
                filter.validate_format(sample_rate_hz, 256)?;
                Ok(Box::new(filter))
            }
            #[cfg(not(feature = "gtcrn-native"))]
            {
                Err(Error::Denoiser(
                    "native GTCRN requires Cargo feature `gtcrn-native`".into(),
                ))
            }
        }
        DenoiserBackend::Dfn3Native => {
            #[cfg(feature = "dfn3-native")]
            {
                let filter = crate::dfn3_native::Dfn3Native::load(model_cache)?;
                filter.validate_format(sample_rate_hz, 480)?;
                Ok(Box::new(filter))
            }
            #[cfg(not(feature = "dfn3-native"))]
            {
                Err(Error::Denoiser(
                    "native DFN3 requires Cargo feature `dfn3-native`".into(),
                ))
            }
        }
        DenoiserBackend::Gtcrn | DenoiserBackend::DeepFilterNet3Ll => {
            #[cfg(feature = "onnx")]
            {
                let filter =
                    inference::WorkerPostFilter::load(backend, sample_rate_hz, model_cache)?;
                Ok(Box::new(filter))
            }
            #[cfg(not(feature = "onnx"))]
            {
                let _ = model_cache;
                Err(Error::Denoiser(
                    "neural backends require Cargo feature `onnx`".into(),
                ))
            }
        }
        DenoiserBackend::FastEnhancerT48k
        | DenoiserBackend::FastEnhancerB48k
        | DenoiserBackend::FastEnhancerB16k => {
            #[cfg(feature = "fastenhancer-native")]
            {
                let filter =
                    crate::fastenhancer_native::FastEnhancerNative::load(backend, model_cache)?;
                filter.validate_format(sample_rate_hz, filter.hop_samples())?;
                Ok(Box::new(filter))
            }
            #[cfg(not(feature = "fastenhancer-native"))]
            {
                Err(Error::Denoiser(
                    "FastEnhancer requires Cargo feature `fastenhancer-native`".into(),
                ))
            }
        }
        DenoiserBackend::UlUnas16k => {
            #[cfg(feature = "ulunas-native")]
            {
                let filter = crate::ulunas_native::UlUnasNative::load(model_cache)?;
                filter.validate_format(sample_rate_hz, filter.hop_samples())?;
                Ok(Box::new(filter))
            }
            #[cfg(not(feature = "ulunas-native"))]
            {
                Err(Error::Denoiser(
                    "UL-UNAS requires Cargo feature `ulunas-native`".into(),
                ))
            }
        }
    }
}

#[cfg(feature = "onnx")]
pub use inference::{GtcrnModel, OnnxPostFilter};

#[cfg(feature = "onnx")]
mod inference {
    use std::collections::VecDeque;
    use std::path::Path;
    use std::sync::Arc;

    use df::tract::{DfParams, DfTract, RuntimeParams};
    use rustfft::{num_complex::Complex32, Fft, FftPlanner};
    use tract_onnx::prelude::*;

    use crate::array_dsp::{PostFilter, PostFilterStatus};
    use crate::config::DenoiserBackend;
    use crate::{Error, Result};

    type Plan = TypedRunnableModel<TypedModel>;

    fn model_error(error: impl std::fmt::Display) -> Error {
        Error::Denoiser(format!("{error:#}"))
    }

    fn verified_model(backend: DenoiserBackend, cache: &Path) -> Result<std::path::PathBuf> {
        #[derive(serde::Deserialize)]
        struct Manifest {
            models: Vec<Artifact>,
        }
        #[derive(serde::Deserialize)]
        struct Artifact {
            backend: DenoiserBackend,
            filename: String,
            sha256: String,
        }
        let manifest: Manifest = serde_json::from_str(include_str!("../models.json"))?;
        let artifact = manifest
            .models
            .into_iter()
            .find(|model| model.backend == backend)
            .ok_or_else(|| Error::Denoiser("backend missing from models.json".into()))?;
        let path = cache.join(artifact.filename);
        let actual = crate::storage::sha256_file(&path).map_err(|error| {
            Error::Denoiser(format!(
                "cannot read model {}: {error}; run examples/fetch_models.sh",
                path.display()
            ))
        })?;
        if actual != artifact.sha256 {
            return Err(Error::Denoiser(format!(
                "model {} SHA-256 mismatch: expected {}, got {actual}",
                path.display(),
                artifact.sha256
            )));
        }
        Ok(path)
    }

    /// Streaming official GTCRN ONNX spectrum model (512-point FFT / 256 hop).
    pub struct GtcrnModel {
        plan: Plan,
        caches: TVec<TValue>,
    }

    impl GtcrnModel {
        /// Import the official simplified model. Errors preserve tract's node/op context.
        pub fn load(path: &Path) -> Result<Self> {
            let model = tract_onnx::onnx()
                .model_for_path(path)
                .map_err(model_error)?
                .with_input_names(["mix", "conv_cache", "tra_cache", "inter_cache"])
                .map_err(model_error)?
                .with_output_names(["enh", "conv_cache_out", "tra_cache_out", "inter_cache_out"])
                .map_err(model_error)?
                .into_optimized()
                .map_err(model_error)?;
            let plan = model.into_runnable().map_err(model_error)?;
            let caches = tvec![
                Tensor::zero::<f32>(&[2, 1, 16, 16, 33])
                    .map_err(model_error)?
                    .into(),
                Tensor::zero::<f32>(&[2, 3, 1, 1, 16])
                    .map_err(model_error)?
                    .into(),
                Tensor::zero::<f32>(&[2, 1, 33, 16])
                    .map_err(model_error)?
                    .into(),
            ];
            Ok(Self { plan, caches })
        }

        /// Enhance 257 complex bins and commit all three recurrent outputs.
        pub fn process_spectrum(&mut self, spectrum: &mut [Complex32]) -> Result<()> {
            if spectrum.len() != 257 {
                return Err(Error::Invalid("GTCRN requires 257 complex bins".into()));
            }
            let values: Vec<f32> = spectrum.iter().flat_map(|v| [v.re, v.im]).collect();
            let input = Tensor::from_shape(&[1, 257, 1, 2], &values).map_err(model_error)?;
            let mut inputs = tvec![input.into()];
            inputs.extend(self.caches.iter().cloned());
            let outputs = self.plan.run(inputs).map_err(model_error)?;
            if outputs.len() != 4 {
                return Err(Error::Denoiser(
                    "GTCRN must return audio and three caches".into(),
                ));
            }
            let enhanced = outputs[0].as_slice::<f32>().map_err(model_error)?;
            if enhanced.len() != 514 || enhanced.iter().any(|v| !v.is_finite()) {
                return Err(Error::Denoiser("GTCRN returned an invalid spectrum".into()));
            }
            for (bin, value) in spectrum.iter_mut().zip(enhanced.chunks_exact(2)) {
                *bin = Complex32::new(value[0], value[1]);
            }
            self.caches = outputs.into_iter().skip(1).collect();
            Ok(())
        }
    }

    struct GtcrnAudio {
        model: GtcrnModel,
        forward: Arc<dyn Fft<f32>>,
        inverse: Arc<dyn Fft<f32>>,
        scratch: Vec<Complex32>,
        fft: Vec<Complex32>,
        window: Vec<f32>,
        history: Vec<f32>,
        overlap: Vec<f32>,
    }

    impl GtcrnAudio {
        fn load(path: &Path) -> Result<Self> {
            let mut planner = FftPlanner::new();
            let forward = planner.plan_fft_forward(512);
            let inverse = planner.plan_fft_inverse(512);
            let scratch_len = forward
                .get_inplace_scratch_len()
                .max(inverse.get_inplace_scratch_len());
            Ok(Self {
                model: GtcrnModel::load(path)?,
                forward,
                inverse,
                scratch: vec![Complex32::default(); scratch_len],
                fft: vec![Complex32::default(); 512],
                window: (0..512)
                    .map(|n| (0.5 - 0.5 * (std::f32::consts::TAU * n as f32 / 512.0).cos()).sqrt())
                    .collect(),
                history: vec![0.0; 512],
                overlap: vec![0.0; 512],
            })
        }

        fn process_hop(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
            self.history.copy_within(256.., 0);
            self.history[256..].copy_from_slice(input);
            for (index, bin) in self.fft.iter_mut().enumerate() {
                *bin = Complex32::new(self.history[index] * self.window[index], 0.0);
            }
            self.forward
                .process_with_scratch(&mut self.fft, &mut self.scratch);
            self.model.process_spectrum(&mut self.fft[..257])?;
            self.fft[0].im = 0.0;
            self.fft[256].im = 0.0;
            for bin in 257..512 {
                self.fft[bin] = self.fft[512 - bin].conj();
            }
            self.inverse
                .process_with_scratch(&mut self.fft, &mut self.scratch);
            for index in 0..512 {
                self.overlap[index] += self.fft[index].re * self.window[index] / 512.0;
            }
            output.copy_from_slice(&self.overlap[..256]);
            self.overlap.copy_within(256.., 0);
            self.overlap[256..].fill(0.0);
            Ok(())
        }
    }

    enum Engine {
        Gtcrn(GtcrnAudio),
        DeepFilterNet3Ll(Box<DfTract>),
    }

    /// Native-rate streaming ONNX audio adapter. Arbitrary finite block sizes are
    /// buffered into the model's hop; no hidden sample-rate conversion.
    pub struct OnnxPostFilter {
        engine: Engine,
        rate: u32,
        hop: usize,
        input: Vec<f32>,
        frame_output: Vec<f32>,
        output: VecDeque<f32>,
    }

    impl OnnxPostFilter {
        /// Load GTCRN at 16 kHz or the official DFN3-LL archive at 48 kHz.
        pub fn load(backend: DenoiserBackend, model_cache: &Path) -> Result<Self> {
            Self::load_with_gating(backend, model_cache, true)
        }

        /// Benchmark every DFN3 network stage even for non-speech fixtures.
        /// Only LSNR early-exit thresholds change: (-100, 100, 100) dB.
        /// Normal `load` retains the official (-10, 30, 20) dB runtime policy.
        pub fn load_full_inference(backend: DenoiserBackend, model_cache: &Path) -> Result<Self> {
            Self::load_with_gating(backend, model_cache, false)
        }

        fn load_with_gating(
            backend: DenoiserBackend,
            model_cache: &Path,
            gating: bool,
        ) -> Result<Self> {
            if !matches!(
                backend,
                DenoiserBackend::Gtcrn | DenoiserBackend::DeepFilterNet3Ll
            ) {
                return Err(Error::Invalid(
                    "ONNX adapter requires a neural backend".into(),
                ));
            }
            let model_path = verified_model(backend, model_cache)?;
            let (engine, rate, hop) = match backend {
                DenoiserBackend::Gtcrn => {
                    (Engine::Gtcrn(GtcrnAudio::load(&model_path)?), 16000, 256)
                }
                DenoiserBackend::DeepFilterNet3Ll => {
                    let params = DfParams::new(model_path).map_err(model_error)?;
                    let runtime_params = if gating {
                        RuntimeParams::default()
                    } else {
                        RuntimeParams::default().with_thresholds(-100.0, 100.0, 100.0)
                    };
                    let runtime = DfTract::new(params, &runtime_params).map_err(model_error)?;
                    if runtime.sr != 48000 || runtime.hop_size != 480 || runtime.lookahead != 0 {
                        return Err(Error::Denoiser(
                            "expected 48 kHz / 480-hop / zero-lookahead DFN3-LL".into(),
                        ));
                    }
                    (Engine::DeepFilterNet3Ll(Box::new(runtime)), 48000, 480)
                }
                _ => {
                    return Err(Error::Invalid(
                        "ONNX adapter requires a neural backend".into(),
                    ))
                }
            };
            Ok(Self {
                engine,
                rate,
                hop,
                input: Vec::with_capacity(hop),
                frame_output: vec![0.0; hop],
                // Whole-hop priming makes latency independent of caller block boundaries.
                output: std::iter::repeat(0.0).take(hop).collect(),
            })
        }

        /// Native model sample rate.
        pub fn sample_rate_hz(&self) -> u32 {
            self.rate
        }

        /// Inference hop size (GTCRN 256 / DFN3-LL 480).
        pub fn hop_samples(&self) -> usize {
            self.hop
        }

        /// Process one native hop with the complete real DSP + neural path.
        pub fn process_native_hop(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
            if input.len() != self.hop
                || output.len() != self.hop
                || input.iter().any(|v| !v.is_finite())
            {
                return Err(Error::Invalid(
                    "neural inference requires one finite native hop".into(),
                ));
            }
            match &mut self.engine {
                Engine::Gtcrn(engine) => engine.process_hop(input, output)?,
                Engine::DeepFilterNet3Ll(engine) => {
                    let input = ndarray::ArrayView2::from_shape((1, self.hop), input)
                        .map_err(model_error)?;
                    let output = ndarray::ArrayViewMut2::from_shape((1, self.hop), output)
                        .map_err(model_error)?;
                    engine.process(input, output).map_err(model_error)?;
                }
            }
            if output.iter().any(|v| !v.is_finite()) {
                return Err(Error::Denoiser("model returned nonfinite audio".into()));
            }
            Ok(())
        }
    }

    impl OnnxPostFilter {
        /// Validate native-rate use before processing.
        pub fn validate_format(&self, sample_rate_hz: u32, frame_samples: usize) -> Result<()> {
            if sample_rate_hz != self.rate || frame_samples == 0 {
                return Err(Error::Invalid(format!(
                    "selected neural denoiser requires {} Hz (got {sample_rate_hz}); select its native rate explicitly",
                    self.rate
                )));
            }
            Ok(())
        }

        /// Buffer a caller block into native streaming hops.
        pub fn process_audio_block(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
            if mono.iter().any(|v| !v.is_finite()) {
                return Err(Error::Invalid(
                    "neural input contains nonfinite audio".into(),
                ));
            }
            for sample in mono {
                self.input.push(*sample);
                if self.input.len() == self.hop {
                    // Move reusable buffers out temporarily to preserve exclusive ownership.
                    let input = std::mem::take(&mut self.input);
                    let mut output = std::mem::take(&mut self.frame_output);
                    let result = self.process_native_hop(&input, &mut output);
                    self.input = input;
                    self.input.clear();
                    self.frame_output = output;
                    result?;
                    self.output.extend(&self.frame_output);
                }
                *sample = self
                    .output
                    .pop_front()
                    .ok_or_else(|| Error::Denoiser("audio queue underrun".into()))?;
            }
            Ok(PostFilterStatus::default())
        }
    }

    /// tract 0.21.4's Rc tensors and OpState are deliberately !Send. Construct
    /// and keep them on one worker thread rather than asserting unsafe Send.
    /// The public PostFilter is Send; bounded one-frame handoffs preserve order.
    pub(super) struct WorkerPostFilter {
        rate: u32,
        request: Option<std::sync::mpsc::SyncSender<Vec<f32>>>,
        response: std::sync::mpsc::Receiver<Result<Vec<f32>>>,
        worker: Option<std::thread::JoinHandle<()>>,
    }

    impl WorkerPostFilter {
        pub(super) fn load(backend: DenoiserBackend, rate: u32, cache: &Path) -> Result<Self> {
            let native_rate = match backend {
                DenoiserBackend::Gtcrn => 16000,
                DenoiserBackend::DeepFilterNet3Ll => 48000,
                _ => return Err(Error::Invalid("worker requires a neural backend".into())),
            };
            if rate != native_rate {
                return Err(Error::Invalid(format!("selected neural denoiser requires {native_rate} Hz (got {rate}); select its native rate explicitly")));
            }
            let cache = cache.to_owned();
            let (request, input) = std::sync::mpsc::sync_channel::<Vec<f32>>(1);
            let (output, response) = std::sync::mpsc::sync_channel(1);
            let (ready, loaded) = std::sync::mpsc::sync_channel(1);
            let worker = std::thread::Builder::new()
                .name(format!("denoiser-{backend:?}"))
                .spawn(move || {
                    let mut filter = match OnnxPostFilter::load(backend, &cache) {
                        Ok(filter) => filter,
                        Err(error) => {
                            let _ = ready.send(Err(error));
                            return;
                        }
                    };
                    if ready.send(Ok(())).is_err() {
                        return;
                    }
                    while let Ok(mut mono) = input.recv() {
                        let result = filter.process_audio_block(&mut mono).map(|_| mono);
                        if output.send(result).is_err() {
                            break;
                        }
                    }
                })?;
            match loaded.recv() {
                Ok(Ok(())) => Ok(Self {
                    rate,
                    request: Some(request),
                    response,
                    worker: Some(worker),
                }),
                Ok(Err(error)) => {
                    let _ = worker.join();
                    Err(error)
                }
                Err(_) => {
                    let _ = worker.join();
                    Err(Error::Denoiser(
                        "inference worker failed during model load".into(),
                    ))
                }
            }
        }
    }

    impl PostFilter for WorkerPostFilter {
        fn validate_format(&self, rate: u32, samples: usize) -> Result<()> {
            if rate != self.rate || samples == 0 {
                return Err(Error::Invalid(format!(
                    "neural backend requires {} Hz and a nonempty block",
                    self.rate
                )));
            }
            Ok(())
        }
        fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
            self.request
                .as_ref()
                .expect("live worker sender")
                .send(mono.to_vec())
                .map_err(|_| Error::Denoiser("inference worker disconnected".into()))?;
            let output = self
                .response
                .recv()
                .map_err(|_| Error::Denoiser("inference worker disconnected".into()))??;
            mono.copy_from_slice(&output);
            Ok(PostFilterStatus::default())
        }
    }

    impl Drop for WorkerPostFilter {
        fn drop(&mut self) {
            self.request.take();
            if let Some(worker) = self.worker.take() {
                let _ = worker.join();
            }
        }
    }
}
