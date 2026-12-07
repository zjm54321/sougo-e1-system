//! Plan B: fixed calibration → six-PDM GCC-PHAT → delay-and-sum →
//! directional AC107 fusion → pluggable mono post-filter → gated AGC/limiter.
//!
//! No per-channel dynamic AGC or neural filtering precedes spatial filtering.
//! Azimuth is measured counterclockwise from factory +x; 90° is factory +y.
//! Input is synchronized, right-aligned signed 24-bit PCM. Archive it separately.

use std::collections::VecDeque;
use std::sync::Arc;

use rustfft::{num_complex::Complex32, Fft, FftPlanner};
use serde::{Deserialize, Serialize};

use crate::config::{DenoiserBackend, DspMode, MinimalRecConfig};
#[cfg(feature = "flac")]
use crate::flac_writer::validate_pcm;
use crate::{Error, Result};

/// Stock mvdr.conf ch0..ch5 coordinates, in millimetres.
pub static FACTORY_PDM_MM: std::sync::LazyLock<[[f32; 2]; 6]> = std::sync::LazyLock::new(|| {
    let board = e1_core::Board::load().expect("invalid microphone geometry");
    std::array::from_fn(|channel| {
        let position = board.audio.mic_geometry[channel].position_mm;
        [position[0], position[1]]
    })
});

/// Factory positions translated to the true six-microphone centroid.
pub fn centered_pdm_mm() -> [[f32; 2]; 6] {
    let center = FACTORY_PDM_MM.iter().fold([0.0, 0.0], |sum, point| {
        [sum[0] + point[0], sum[1] + point[1]]
    });
    FACTORY_PDM_MM.map(|point| [point[0] - center[0] / 6.0, point[1] - center[1] / 6.0])
}

/// Fixed, measured channel correction, never a dynamic per-channel AGC.
#[derive(Debug, Clone, Copy)]
pub struct ChannelCalibration {
    /// Fixed gain including pad compensation and measured sensitivity correction.
    pub gain_db: f32,
    /// +1 or -1.
    pub polarity: i8,
    /// Nonnegative added delay at the configured sample rate (fractional supported).
    pub delay_samples: f32,
}

impl Default for ChannelCalibration {
    fn default() -> Self {
        Self {
            gain_db: 0.0,
            polarity: 1,
            delay_samples: 0.0,
        }
    }
}

/// Directional microphone acoustic model, independent of six-PDM localization.
#[derive(Debug, Clone, Copy)]
pub struct DirectionalMic {
    /// Centroid-relative acoustic phase center in mm.
    ///
    /// Default [0,0] is an unmeasured phase-center approximation, not a factory
    /// coordinate. Replace with measured top-microphone positions for coherent fusion.
    pub position_mm: [f32; 2],
    /// Direction of maximum sensitivity in the same coordinate frame.
    pub facing_deg: f32,
    /// Maximum contribution relative to one PDM channel, 0..=1.
    pub fusion_weight: f32,
}

impl Default for DirectionalMic {
    fn default() -> Self {
        Self {
            position_mm: [0.0, 0.0],
            facing_deg: 0.0,
            fusion_weight: 0.5,
        }
    }
}

/// Calibrated frontend setup.
#[derive(Debug, Clone)]
pub struct ArrayDspConfig {
    /// 16000, 48000 or 96000.
    pub sample_rate_hz: u32,
    /// Explicit scene policy.
    pub mode: DspMode,
    /// Mono denoiser after spatial separation.
    pub denoiser_backend: DenoiserBackend,
    /// ch0..5 PDM and ch6..7 AC107.
    pub calibration: [ChannelCalibration; 8],
    /// Directional models for ch6..7.
    pub directional: [DirectionalMic; 2],
    /// Sound speed, metres/second.
    pub sound_speed_m_s: f32,
}

impl Default for ArrayDspConfig {
    fn default() -> Self {
        let mut calibration = [ChannelCalibration::default(); 8];
        // Reverse the known AC107 -18.06 dB pad; sensitivity is an additional
        // measured correction. This value is not a claim of full acoustic calibration.
        calibration[6].gain_db = 18.06;
        calibration[7].gain_db = 18.06;
        Self {
            sample_rate_hz: 48000,
            mode: DspMode::Auto,
            denoiser_backend: DenoiserBackend::Wiener,
            calibration,
            directional: [DirectionalMic::default(); 2],
            sound_speed_m_s: 343.0,
        }
    }
}

impl ArrayDspConfig {
    /// Apply persisted settings while retaining factory calibration defaults.
    pub fn from_minimal(config: &MinimalRecConfig) -> Self {
        Self {
            sample_rate_hz: config.sample_rate_hz,
            mode: config.dsp_mode,
            denoiser_backend: config.denoiser_backend,
            ..Self::default()
        }
    }

    /// Reject nonfinite coefficients and unsupported formats before capture.
    pub fn validate(&self) -> Result<()> {
        if !matches!(self.sample_rate_hz, 16000 | 48000 | 96000)
            || !self.sound_speed_m_s.is_finite()
            || !(300.0..=380.0).contains(&self.sound_speed_m_s)
        {
            return Err(Error::Invalid("unsupported DSP rate/sound speed".into()));
        }
        for channel in self.calibration {
            if !channel.gain_db.is_finite()
                || !(-60.0..=60.0).contains(&channel.gain_db)
                || !matches!(channel.polarity, -1 | 1)
                || !channel.delay_samples.is_finite()
                || !(0.0..=4096.0).contains(&channel.delay_samples)
            {
                return Err(Error::Invalid("invalid fixed channel calibration".into()));
            }
        }
        for mic in self.directional {
            if mic
                .position_mm
                .iter()
                .any(|v| !v.is_finite() || v.abs() > 1000.0)
                || !mic.facing_deg.is_finite()
                || !mic.fusion_weight.is_finite()
                || !(0.0..=1.0).contains(&mic.fusion_weight)
            {
                return Err(Error::Invalid(
                    "invalid directional microphone model".into(),
                ));
            }
        }
        Ok(())
    }
}

/// Source direction from a tracker.
#[derive(Debug, Clone, Copy, Default, Serialize, Deserialize)]
pub struct Direction {
    /// Azimuth 0..360.
    pub doa_deg: f32,
    /// Spatial coherence confidence 0..1.
    pub doa_conf: f32,
}

/// UI/USB/Bluetooth telemetry, emitted once per ten 10-ms frames.
#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
pub struct DspTelemetry {
    /// Tracked azimuth.
    pub doa_deg: f32,
    /// Direction confidence.
    pub doa_conf: f32,
    /// Output RMS dBFS, floored at -120 dB.
    pub db_fs: f32,
    /// Output peak 0..100 percent.
    pub peak_pct: f32,
    /// Active scene policy.
    pub scene: DspMode,
    /// Voice activity gate.
    pub vad: bool,
}

/// One 10-ms processed PCM block plus optional 10-Hz telemetry.
#[derive(Debug)]
pub struct DspOutput {
    /// Signed 24-bit mono, same frame count as input (pipeline latency applies).
    pub mono: Vec<i32>,
    /// Exactly one update every 100 ms.
    pub telemetry: Option<DspTelemetry>,
}

/// ODAS or another spatial backend can implement this boundary without touching
/// capture, archive storage, fixed calibration, or mono postprocessing.
pub trait SpatialFrontend: Send {
    /// Process a calibrated 10-ms eight-channel block into normalized mono.
    fn process(&mut self, calibrated: &[[f32; 8]], output: &mut [f32]) -> Result<Direction>;
}

/// Optional voice probability returned by a mono post-filter.
#[derive(Debug, Clone, Copy, Default)]
pub struct PostFilterStatus {
    /// Probability 0..1; None leaves the energy-based VAD in charge.
    pub voice_probability: Option<f32>,
}

/// Mono-only plugin boundary suitable for pretrained RNNoise or Wiener filters.
pub trait PostFilter: Send {
    /// Reject unsupported rates/frame sizes at construction.
    fn validate_format(&self, sample_rate_hz: u32, frame_samples: usize) -> Result<()>;
    /// Process normalized mono in place; spatial relationships are already resolved.
    fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus>;
}

/// Unfiltered mono backend, useful for music and backend comparisons.
pub struct NoPostFilter;

impl PostFilter for NoPostFilter {
    fn validate_format(&self, _: u32, _: usize) -> Result<()> {
        Ok(())
    }
    fn process(&mut self, _: &mut [f32]) -> Result<PostFilterStatus> {
        Ok(PostFilterStatus::default())
    }
}

struct DelayLine {
    samples: Vec<f32>,
    position: usize,
}

impl DelayLine {
    fn new(max_delay: usize) -> Self {
        Self {
            samples: vec![0.0; max_delay + 3],
            position: 0,
        }
    }
    fn push(&mut self, value: f32) {
        self.position = (self.position + 1) % self.samples.len();
        self.samples[self.position] = value;
    }
    fn read(&self, delay: f32) -> f32 {
        let integer = delay.floor() as usize;
        let fraction = delay - integer as f32;
        let length = self.samples.len();
        let newest = self.samples[(self.position + length - integer % length) % length];
        let previous = self.samples[(self.position + length - (integer + 1) % length) % length];
        newest * (1.0 - fraction) + previous * fraction
    }
}

/// SRP search over all 15 GCC-PHAT pairs of the six homogeneous PDM channels.
pub struct GccPhatDoa {
    rate: u32,
    speed: f32,
    window_samples: usize,
    fft_len: usize,
    forward: Arc<dyn Fft<f32>>,
    inverse: Arc<dyn Fft<f32>>,
    spectra: [Vec<Complex32>; 6],
    scratch: Vec<Complex32>,
    cross: Vec<Complex32>,
}

impl GccPhatDoa {
    /// Configure a ~32-ms analysis window, zero-padded for linear correlation.
    pub fn new(sample_rate_hz: u32, sound_speed_m_s: f32) -> Result<Self> {
        let config = ArrayDspConfig {
            sample_rate_hz,
            sound_speed_m_s,
            ..ArrayDspConfig::default()
        };
        config.validate()?;
        let window_samples = (sample_rate_hz as usize * 32 / 1000).next_power_of_two();
        let fft_len = window_samples * 2;
        let mut planner = FftPlanner::new();
        let forward = planner.plan_fft_forward(fft_len);
        let inverse = planner.plan_fft_inverse(fft_len);
        let scratch_len = forward
            .get_inplace_scratch_len()
            .max(inverse.get_inplace_scratch_len());
        Ok(Self {
            rate: sample_rate_hz,
            speed: sound_speed_m_s,
            window_samples,
            fft_len,
            forward,
            inverse,
            spectra: std::array::from_fn(|_| vec![Complex32::default(); fft_len]),
            scratch: vec![Complex32::default(); scratch_len],
            cross: vec![Complex32::default(); fft_len],
        })
    }

    /// Required number of calibrated samples per channel.
    pub fn window_samples(&self) -> usize {
        self.window_samples
    }

    /// Estimate far-field azimuth; silence produces zero confidence.
    pub fn estimate(&mut self, samples: &[[f32; 8]]) -> Result<Direction> {
        if samples.len() != self.window_samples
            || samples.iter().flatten().any(|value| !value.is_finite())
        {
            return Err(Error::Invalid(
                "GCC-PHAT requires one finite analysis window".into(),
            ));
        }
        let energy = samples
            .iter()
            .map(|frame| frame[..6].iter().map(|v| v * v).sum::<f32>())
            .sum::<f32>()
            / (samples.len() * 6) as f32;
        if energy < 1e-10 {
            return Ok(Direction::default());
        }
        for channel in 0..6 {
            self.spectra[channel].fill(Complex32::default());
            let mean =
                samples.iter().map(|frame| frame[channel]).sum::<f32>() / samples.len() as f32;
            for (index, frame) in samples.iter().enumerate() {
                let hann = 0.5
                    - 0.5
                        * (std::f32::consts::TAU * index as f32 / (samples.len() - 1) as f32).cos();
                self.spectra[channel][index].re = (frame[channel] - mean) * hann;
            }
            self.forward
                .process_with_scratch(&mut self.spectra[channel], &mut self.scratch);
        }
        let positions = centered_pdm_mm();
        let mut scores = [0.0_f32; 360];
        let mut normalizer = 0.0;
        for i in 0..6 {
            for j in (i + 1)..6 {
                for bin in 0..self.fft_len {
                    let hz =
                        bin.min(self.fft_len - bin) as f32 * self.rate as f32 / self.fft_len as f32;
                    let product = self.spectra[i][bin] * self.spectra[j][bin].conj();
                    self.cross[bin] = if (250.0..=4000.0).contains(&hz) && product.norm() > 1e-12 {
                        product / product.norm()
                    } else {
                        Complex32::default()
                    };
                }
                self.inverse
                    .process_with_scratch(&mut self.cross, &mut self.scratch);
                let dx = (positions[j][0] - positions[i][0]) / 1000.0;
                let dy = (positions[j][1] - positions[i][1]) / 1000.0;
                let maximum =
                    ((dx * dx + dy * dy).sqrt() * self.rate as f32 / self.speed).ceil() as i32 + 1;
                let pair_peak = (-maximum..=maximum)
                    .map(|lag| self.correlation(lag as f32))
                    .fold(0.0_f32, f32::max);
                normalizer += pair_peak;
                for (angle, score) in scores.iter_mut().enumerate() {
                    let radians = (angle as f32).to_radians();
                    // Xi*conj(Xj) peaks at geometric arrival advance_j-advance_i.
                    let lag =
                        (dx * radians.cos() + dy * radians.sin()) * self.rate as f32 / self.speed;
                    *score += self.correlation(lag);
                }
            }
        }
        let mut best_angle = 0;
        for angle in 1..360 {
            if scores[angle] > scores[best_angle] {
                best_angle = angle;
            }
        }
        let confidence = (scores[best_angle] / normalizer.max(1e-12)).clamp(0.0, 1.0);
        Ok(Direction {
            doa_deg: best_angle as f32,
            doa_conf: confidence,
        })
    }

    fn correlation(&self, lag: f32) -> f32 {
        let left = lag.floor() as i32;
        let fraction = lag - left as f32;
        let at = |index: i32| self.cross[index.rem_euclid(self.fft_len as i32) as usize].re;
        (at(left) * (1.0 - fraction) + at(left + 1) * fraction) / self.fft_len as f32
    }
}

/// Low-cost streaming six-PDM delay-and-sum with calibrated directional fusion.
pub struct DelayAndSumFrontend {
    config: ArrayDspConfig,
    tracker: GccPhatDoa,
    analysis: VecDeque<[f32; 8]>,
    lines: [DelayLine; 8],
    base_delay: f32,
    frames_since_tracking: usize,
    direction: Direction,
}

impl DelayAndSumFrontend {
    /// Construct the built-in Plan B spatial backend.
    pub fn new(config: ArrayDspConfig) -> Result<Self> {
        config.validate()?;
        let tracker = GccPhatDoa::new(config.sample_rate_hz, config.sound_speed_m_s)?;
        let pdm_radius = centered_pdm_mm()
            .iter()
            .map(|p| p[0].hypot(p[1]))
            .fold(0.0_f32, f32::max);
        let radius = config
            .directional
            .iter()
            .map(|mic| mic.position_mm[0].hypot(mic.position_mm[1]))
            .fold(pdm_radius, f32::max);
        let base_delay =
            (radius * config.sample_rate_hz as f32 / (1000.0 * config.sound_speed_m_s)).ceil()
                + 2.0;
        Ok(Self {
            analysis: VecDeque::with_capacity(tracker.window_samples()),
            tracker,
            lines: std::array::from_fn(|_| DelayLine::new((base_delay * 2.0).ceil() as usize)),
            config,
            base_delay,
            frames_since_tracking: 0,
            direction: Direction {
                doa_deg: 90.0,
                doa_conf: 0.0,
            },
        })
    }
}

impl SpatialFrontend for DelayAndSumFrontend {
    fn process(&mut self, calibrated: &[[f32; 8]], output: &mut [f32]) -> Result<Direction> {
        if output.len() != calibrated.len() {
            return Err(Error::Invalid("spatial output length differs".into()));
        }
        for frame in calibrated {
            if self.analysis.len() == self.tracker.window_samples() {
                self.analysis.pop_front();
            }
            self.analysis.push_back(*frame);
        }
        self.frames_since_tracking += calibrated.len();
        if self.frames_since_tracking >= self.config.sample_rate_hz as usize / 10
            && self.analysis.len() == self.tracker.window_samples()
        {
            let direction = self.tracker.estimate(self.analysis.make_contiguous())?;
            if direction.doa_conf >= 0.25 {
                let difference =
                    (direction.doa_deg - self.direction.doa_deg + 180.0).rem_euclid(360.0) - 180.0;
                let alpha = if self.direction.doa_conf == 0.0 {
                    1.0
                } else {
                    0.35
                };
                self.direction.doa_deg =
                    (self.direction.doa_deg + alpha * difference).rem_euclid(360.0);
            }
            self.direction.doa_conf = direction.doa_conf;
            self.frames_since_tracking %= self.config.sample_rate_hz as usize / 10;
        }
        let angle = self.direction.doa_deg.to_radians();
        let positions = centered_pdm_mm();
        let mut delays = [self.base_delay; 8];
        for channel in 0..8 {
            let position = if channel < 6 {
                positions[channel]
            } else {
                self.config.directional[channel - 6].position_mm
            };
            delays[channel] += (position[0] * angle.cos() + position[1] * angle.sin())
                * self.config.sample_rate_hz as f32
                / (1000.0 * self.config.sound_speed_m_s);
        }
        let weights = self.config.directional.map(|mic| {
            let cardioid = (0.5 + 0.5 * (angle - mic.facing_deg.to_radians()).cos()).max(0.0);
            mic.fusion_weight * cardioid * self.direction.doa_conf
        });
        for (frame, mono) in calibrated.iter().zip(output) {
            for (line, value) in self.lines.iter_mut().zip(frame) {
                line.push(*value);
            }
            if self.config.mode == DspMode::Raw {
                *mono = frame[0];
            } else if self.config.mode == DspMode::MusicLive {
                *mono = (self.lines[6].read(self.base_delay) + self.lines[7].read(self.base_delay))
                    * 0.5;
            } else if self.config.mode == DspMode::Conference {
                // Wide pickup uses unsteered PDM sum, but no per-channel AGC.
                *mono = self.lines[..6]
                    .iter()
                    .map(|line| line.read(self.base_delay))
                    .sum::<f32>()
                    / 6.0;
            } else {
                let pdm = (0..6)
                    .map(|ch| self.lines[ch].read(delays[ch]))
                    .sum::<f32>();
                let directional = self.lines[6].read(delays[6]) * weights[0]
                    + self.lines[7].read(delays[7]) * weights[1];
                *mono = (pdm + directional) / (6.0 + weights[0] + weights[1]);
            }
        }
        Ok(self.direction)
    }
}

/// Streaming 50%-overlap Hann STFT Wiener spectral subtraction.
///
/// Uses a slowly adapting noise spectrum and a -20 dB gain floor. It never
/// touches individual microphone signals. Latency is one FFT window.
pub struct WienerPostFilter {
    rate: u32,
    length: usize,
    hop: usize,
    forward: Arc<dyn Fft<f32>>,
    inverse: Arc<dyn Fft<f32>>,
    fft: Vec<Complex32>,
    scratch: Vec<Complex32>,
    window: Vec<f32>,
    noise: Vec<f32>,
    input: VecDeque<f32>,
    output: VecDeque<f32>,
    overlap: Vec<f32>,
    hop_count: usize,
}

impl WienerPostFilter {
    /// Create a pure traditional mono filter for the chosen rate.
    pub fn new(sample_rate_hz: u32) -> Result<Self> {
        if !matches!(sample_rate_hz, 16000 | 48000 | 96000) {
            return Err(Error::Invalid("unsupported Wiener sample rate".into()));
        }
        let length = (sample_rate_hz as usize / 100).next_power_of_two() * 2;
        let mut planner = FftPlanner::new();
        let forward = planner.plan_fft_forward(length);
        let inverse = planner.plan_fft_inverse(length);
        let scratch_len = forward
            .get_inplace_scratch_len()
            .max(inverse.get_inplace_scratch_len());
        Ok(Self {
            rate: sample_rate_hz,
            length,
            hop: length / 2,
            forward,
            inverse,
            fft: vec![Complex32::default(); length],
            scratch: vec![Complex32::default(); scratch_len],
            window: (0..length)
                .map(|n| {
                    (0.5 - 0.5 * (std::f32::consts::TAU * n as f32 / length as f32).cos()).sqrt()
                })
                .collect(),
            noise: vec![1e-8; length],
            input: VecDeque::with_capacity(length),
            output: VecDeque::with_capacity(length),
            overlap: vec![0.0; length],
            hop_count: 0,
        })
    }

    fn transform(&mut self) {
        let rms = (self.input.iter().map(|v| v * v).sum::<f32>() / self.length as f32).sqrt();
        for (index, sample) in self.input.iter().enumerate() {
            self.fft[index] = Complex32::new(sample * self.window[index], 0.0);
        }
        self.forward
            .process_with_scratch(&mut self.fft, &mut self.scratch);
        for (bin, noise) in self.fft.iter_mut().zip(&mut self.noise) {
            let power = bin.norm_sqr();
            let alpha = if power < *noise {
                0.2
            } else if rms < 0.003 {
                0.04
            } else {
                0.0002
            };
            *noise += alpha * (power - *noise);
            let gain = ((power - *noise).max(0.0) / power.max(1e-20))
                .sqrt()
                .max(0.1);
            *bin *= gain;
        }
        self.inverse
            .process_with_scratch(&mut self.fft, &mut self.scratch);
        for index in 0..self.length {
            self.overlap[index] += self.fft[index].re * self.window[index] / self.length as f32;
        }
        self.output.extend(&self.overlap[..self.hop]);
        self.overlap.copy_within(self.hop.., 0);
        self.overlap[self.hop..].fill(0.0);
    }
}

impl PostFilter for WienerPostFilter {
    fn validate_format(&self, sample_rate_hz: u32, _: usize) -> Result<()> {
        if sample_rate_hz != self.rate {
            return Err(Error::Invalid("Wiener sample rate mismatch".into()));
        }
        Ok(())
    }
    fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
        for sample in mono {
            if self.input.len() == self.length {
                self.input.pop_front();
            }
            self.input.push_back(*sample);
            self.hop_count += 1;
            if self.input.len() == self.length && self.hop_count >= self.hop {
                self.transform();
                self.hop_count = 0;
            }
            *sample = self.output.pop_front().unwrap_or(0.0);
        }
        Ok(PostFilterStatus::default())
    }
}

/// Shared recording, USB UAC2 and BT HFP-HF frontend, with 10-ms frame contract.
pub struct ArrayDsp {
    config: ArrayDspConfig,
    calibration_lines: [DelayLine; 8],
    spatial: Box<dyn SpatialFrontend>,
    post_filter: Box<dyn PostFilter>,
    calibrated: Vec<[f32; 8]>,
    mono: Vec<f32>,
    gain: f32,
    blocks: usize,
    telemetry_energy: f64,
    telemetry_peak: f32,
    telemetry_vad: bool,
}

impl ArrayDsp {
    /// Use built-in spatial processing and the selected mono denoiser.
    pub fn new(config: ArrayDspConfig) -> Result<Self> {
        let spatial = Box::new(DelayAndSumFrontend::new(config.clone())?);
        let filter = crate::denoiser::create_post_filter(
            config.denoiser_backend,
            config.sample_rate_hz,
            &crate::denoiser::default_model_cache(),
        )?;
        Self::with_backends(config, spatial, filter)
    }

    /// Switch at a frame boundary; a failed load leaves the current backend intact.
    pub fn set_denoiser(
        &mut self,
        backend: DenoiserBackend,
        model_cache: &std::path::Path,
    ) -> Result<()> {
        let filter =
            crate::denoiser::create_post_filter(backend, self.config.sample_rate_hz, model_cache)?;
        filter.validate_format(self.config.sample_rate_hz, self.mono.len())?;
        self.post_filter = filter;
        self.config.denoiser_backend = backend;
        Ok(())
    }

    /// Install ODAS/spatial and mono post-filter plugins at clean boundaries.
    pub fn with_backends(
        config: ArrayDspConfig,
        spatial: Box<dyn SpatialFrontend>,
        post_filter: Box<dyn PostFilter>,
    ) -> Result<Self> {
        config.validate()?;
        let frames = config.sample_rate_hz as usize / 100;
        post_filter.validate_format(config.sample_rate_hz, frames)?;
        let calibration_lines = std::array::from_fn(|ch| {
            DelayLine::new(config.calibration[ch].delay_samples.ceil() as usize)
        });
        Ok(Self {
            config,
            calibration_lines,
            spatial,
            post_filter,
            calibrated: vec![[0.0; 8]; frames],
            mono: vec![0.0; frames],
            gain: 1.0,
            blocks: 0,
            telemetry_energy: 0.0,
            telemetry_peak: 0.0,
            telemetry_vad: false,
        })
    }

    /// Process exactly 10 ms of synchronized eight-channel native PCM.
    pub fn process(&mut self, interleaved: &[i32]) -> Result<DspOutput> {
        let mut mono = vec![0; self.mono.len()];
        let telemetry = self.process_into(interleaved, &mut mono)?;
        Ok(DspOutput { mono, telemetry })
    }

    /// Process into caller-owned mono PCM; no output allocation in the audio path.
    pub fn process_into(
        &mut self,
        interleaved: &[i32],
        output: &mut [i32],
    ) -> Result<Option<DspTelemetry>> {
        #[cfg(feature = "flac")]
        validate_pcm(interleaved, 8)?;
        #[cfg(not(feature = "flac"))]
        if interleaved.len() % 8 != 0
            || interleaved
                .iter()
                .any(|s| !(-8388608..=8388607).contains(s))
        {
            return Err(Error::Invalid(
                "expected signed 24-bit eight-channel PCM".into(),
            ));
        }
        if interleaved.len() != self.calibrated.len() * 8 || output.len() != self.mono.len() {
            return Err(Error::Invalid(
                "ArrayDsp expects exactly one 10-ms eight-channel block".into(),
            ));
        }
        let gains = self
            .config
            .calibration
            .map(|c| 10.0_f32.powf(c.gain_db / 20.0) * c.polarity as f32);
        for (source, destination) in interleaved.chunks_exact(8).zip(&mut self.calibrated) {
            for channel in 0..8 {
                self.calibration_lines[channel]
                    .push(source[channel] as f32 / 8388608.0 * gains[channel]);
                destination[channel] = self.calibration_lines[channel]
                    .read(self.config.calibration[channel].delay_samples);
            }
        }
        let direction = self.spatial.process(&self.calibrated, &mut self.mono)?;
        if !direction.doa_deg.is_finite()
            || !(0.0..360.0).contains(&direction.doa_deg)
            || !direction.doa_conf.is_finite()
            || !(0.0..=1.0).contains(&direction.doa_conf)
            || self.mono.iter().any(|value| !value.is_finite())
        {
            return Err(Error::Invalid(
                "spatial backend returned invalid audio/telemetry".into(),
            ));
        }
        let rms = (self.mono.iter().map(|s| s * s).sum::<f32>() / self.mono.len() as f32).sqrt();
        let preserve_dynamics = matches!(self.config.mode, DspMode::MusicLive | DspMode::Raw);
        let filter_status = if preserve_dynamics {
            PostFilterStatus::default()
        } else {
            self.post_filter.process(&mut self.mono)?
        };
        if filter_status
            .voice_probability
            .is_some_and(|v| !v.is_finite() || !(0.0..=1.0).contains(&v))
            || self.mono.iter().any(|value| !value.is_finite())
        {
            return Err(Error::Invalid(
                "post-filter returned invalid audio/VAD".into(),
            ));
        }
        let vad = filter_status
            .voice_probability
            .map_or(rms >= 0.003, |probability| probability >= 0.5);
        // One mono AGC after spatial filtering, frozen while the noise gate is shut.
        if !preserve_dynamics && vad {
            let target_gain = (0.12 / rms.max(1e-6)).clamp(0.25, 8.0);
            let alpha = if target_gain < self.gain { 0.2 } else { 0.02 };
            self.gain += alpha * (target_gain - self.gain);
        }
        let gate = if preserve_dynamics || vad { 1.0 } else { 0.1 };
        let gain = if preserve_dynamics {
            1.0
        } else {
            self.gain * gate
        };
        for (sample, destination) in self.mono.iter().zip(output) {
            let limited = (sample * gain).clamp(-1.0, 8388607.0 / 8388608.0);
            self.telemetry_peak = self.telemetry_peak.max(limited.abs());
            self.telemetry_energy += f64::from(limited) * f64::from(limited);
            *destination = (limited * 8388608.0).round().clamp(-8388608.0, 8388607.0) as i32;
        }
        self.telemetry_vad |= vad;
        self.blocks += 1;
        let telemetry = if self.blocks == 10 {
            let rms = (self.telemetry_energy / (self.mono.len() * 10) as f64).sqrt() as f32;
            let result = DspTelemetry {
                doa_deg: direction.doa_deg,
                doa_conf: direction.doa_conf,
                db_fs: 20.0 * rms.max(1e-6).log10(),
                peak_pct: self.telemetry_peak * 100.0,
                scene: self.config.mode,
                vad: self.telemetry_vad,
            };
            self.blocks = 0;
            self.telemetry_energy = 0.0;
            self.telemetry_peak = 0.0;
            self.telemetry_vad = false;
            Some(result)
        } else {
            None
        };
        Ok(telemetry)
    }
}
