//! Only the processed mono path changes rate for a native-rate neural network.
//! The raw archive and processed FLAC retain the requested capture/output rate.
use crate::array_dsp::{PostFilter, PostFilterStatus};
use crate::config::DenoiserBackend;
use crate::{Error, Result};
use std::path::Path;

const TAPS: usize = 96;

/// Causal windowed-sinc rational SRC, with precomputed polyphase coefficients.
struct Resampler {
    input_rate: u32,
    output_rate: u32,
    step: u32,
    phase: u32,
    coefficients: Vec<[f32; TAPS]>,
    history: [f32; TAPS],
    position: usize,
}
impl Resampler {
    fn new(input_rate: u32, output_rate: u32) -> Self {
        let step = gcd(input_rate, output_rate);
        let cutoff = (output_rate as f64 / input_rate as f64).min(1.0) * 0.45;
        let coefficients = (0..output_rate / step)
            .map(|phase| {
                let fraction = f64::from(phase * step) / f64::from(output_rate);
                let mut coefficients = std::array::from_fn(|tap| {
                    let x = tap as f64 - (TAPS - 1) as f64 / 2.0 + fraction;
                    let sinc = if x.abs() < 1e-12 {
                        2.0 * cutoff
                    } else {
                        (std::f64::consts::TAU * cutoff * x).sin() / (std::f64::consts::PI * x)
                    };
                    let window = 0.42
                        - 0.5 * (std::f64::consts::TAU * tap as f64 / (TAPS - 1) as f64).cos()
                        + 0.08
                            * (2.0 * std::f64::consts::TAU * tap as f64 / (TAPS - 1) as f64).cos();
                    (sinc * window) as f32
                });
                let sum = coefficients.iter().sum::<f32>();
                for coefficient in &mut coefficients {
                    *coefficient /= sum;
                }
                coefficients
            })
            .collect();
        Self {
            input_rate,
            output_rate,
            step,
            phase: 0,
            coefficients,
            history: [0.0; TAPS],
            position: 0,
        }
    }
    fn process(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        let mut filled = 0;
        for &sample in input {
            self.position = (self.position + 1) % TAPS;
            self.history[self.position] = sample;
            self.phase += self.output_rate;
            while self.phase >= self.input_rate {
                self.phase -= self.input_rate;
                let coefficients = &self.coefficients[(self.phase / self.step) as usize];
                let destination = output
                    .get_mut(filled)
                    .ok_or_else(|| Error::Invalid("SRC output overflow".into()))?;
                *destination = coefficients
                    .iter()
                    .enumerate()
                    .map(|(tap, &coefficient)| {
                        coefficient * self.history[(self.position + TAPS - tap) % TAPS]
                    })
                    .sum();
                filled += 1;
            }
        }
        if filled != output.len() {
            return Err(Error::Invalid("SRC output length mismatch".into()));
        }
        Ok(())
    }
}
fn gcd(mut a: u32, mut b: u32) -> u32 {
    while b != 0 {
        (a, b) = (b, a % b);
    }
    a
}

struct NativeRateFilter {
    rate: u32,
    filter: Box<dyn PostFilter>,
    down: Resampler,
    up: Resampler,
    native: Vec<f32>,
}
impl PostFilter for NativeRateFilter {
    fn validate_format(&self, sample_rate_hz: u32, frame_samples: usize) -> Result<()> {
        if sample_rate_hz != self.rate || frame_samples != self.rate as usize / 100 {
            return Err(Error::Invalid(
                "recorder SRC requires one 10 ms capture block".into(),
            ));
        }
        Ok(())
    }
    fn process(&mut self, mono: &mut [f32]) -> Result<PostFilterStatus> {
        self.down.process(mono, &mut self.native)?;
        let status = self.filter.process(&mut self.native)?;
        self.up.process(&self.native, mono)?;
        Ok(status)
    }
}
pub fn load(
    backend: DenoiserBackend,
    rate: u32,
    models: &Path,
) -> Result<Box<dyn PostFilter>> {
    let native_rate = match backend {
        DenoiserBackend::Off => rate,
        DenoiserBackend::GtcrnNative
        | DenoiserBackend::UlUnas16k
        | DenoiserBackend::FastEnhancerB16k => 16_000,
        DenoiserBackend::Dfn3Native
        | DenoiserBackend::FastEnhancerT48k
        | DenoiserBackend::FastEnhancerB48k => 48_000,
        _ => return Err(Error::Invalid("recorder requires a native denoiser".into())),
    };
    let filter = crate::denoiser::create_post_filter(backend, native_rate, models)?;
    if native_rate == rate {
        return Ok(filter);
    }
    Ok(Box::new(NativeRateFilter {
        rate,
        filter,
        down: Resampler::new(rate, native_rate),
        up: Resampler::new(native_rate, rate),
        native: vec![0.0; native_rate as usize / 100],
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rational_src_preserves_duration_and_dc_at_all_capture_model_rates() {
        for capture in [16_000, 48_000, 96_000] {
            for native in [16_000, 48_000] {
                let mut src = Resampler::new(capture, native);
                let mut output = vec![0.0; native as usize / 100];
                for _ in 0..10 {
                    src.process(&vec![0.25; capture as usize / 100], &mut output)
                        .unwrap();
                }
                assert!(output.iter().all(|&sample| (sample - 0.25).abs() < 1e-5));
            }
        }
    }
}
