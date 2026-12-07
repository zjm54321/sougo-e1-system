use std::sync::{Arc, Mutex};

use rec_core::array_dsp::{
    centered_pdm_mm, ArrayDsp, ArrayDspConfig, Direction, GccPhatDoa, NoPostFilter, PostFilter,
    SpatialFrontend, WienerPostFilter, FACTORY_PDM_MM,
};
use rec_core::config::DspMode;
use rec_core::Result;

fn plane_wave(angle: f32, rate: u32, frames: usize) -> Vec<[f32; 8]> {
    let positions = centered_pdm_mm();
    let direction = angle.to_radians();
    (0..frames)
        .map(|frame| {
            std::array::from_fn(|channel| {
                let position = if channel < 6 {
                    positions[channel]
                } else {
                    [0.0, 0.0]
                };
                let advance = (position[0] * direction.cos() + position[1] * direction.sin())
                    / (1000.0 * 343.0);
                let time = frame as f32 / rate as f32 + advance;
                // Deterministic broadband, fractionally delayed analytic source; no
                // integer-delay quantization can accidentally favor cardinal angles.
                (0..64)
                    .map(|bin| {
                        let frequency = 330.0 + bin as f32 * 53.71;
                        let phase = (bin * bin * 37 % 101) as f32 * 0.31;
                        (std::f32::consts::TAU * frequency * time + phase).sin() * 0.005
                    })
                    .sum::<f32>()
            })
        })
        .collect()
}

fn circular_error(left: f32, right: f32) -> f32 {
    ((left - right + 180.0).rem_euclid(360.0) - 180.0).abs()
}

#[test]
fn factory_u_array_is_exact_and_centered_on_its_centroid() {
    assert_eq!(
        *FACTORY_PDM_MM,
        [
            [92.1, 32.0],
            [46.9, 32.0],
            [0.0, 32.0],
            [0.0, 0.0],
            [46.9, 0.0],
            [92.1, 0.0]
        ]
    );
    let positions = centered_pdm_mm();
    assert!(positions.iter().map(|p| p[0]).sum::<f32>().abs() < 0.0001);
    assert!(positions.iter().map(|p| p[1]).sum::<f32>().abs() < 0.0001);
}

#[test]
fn six_pdm_gcc_phat_has_under_five_degree_error_for_cardinal_sources() {
    for rate in [16000, 48000, 96000] {
        let mut tracker = GccPhatDoa::new(rate, 343.0).unwrap();
        for angle in [0.0, 90.0, 180.0, 270.0, 37.0, 143.0] {
            let samples = plane_wave(angle, rate, tracker.window_samples());
            let direction = tracker.estimate(&samples).unwrap();
            assert!(
                circular_error(direction.doa_deg, angle) < 5.0,
                "{rate}Hz source={angle} estimate={} confidence={}",
                direction.doa_deg,
                direction.doa_conf
            );
            assert!(direction.doa_conf > 0.5);
        }
    }
}

#[test]
fn silence_never_reports_a_confident_source() {
    let mut tracker = GccPhatDoa::new(48000, 343.0).unwrap();
    let direction = tracker
        .estimate(&vec![[0.0; 8]; tracker.window_samples()])
        .unwrap();
    assert_eq!(direction.doa_conf, 0.0);
}

#[test]
fn streaming_frontend_emits_ten_hz_telemetry_and_bounded_24bit_mono() {
    let rate = 48000;
    let mut dsp = ArrayDsp::new(ArrayDspConfig::default()).unwrap();
    let wave = plane_wave(270.0, rate, rate as usize / 2);
    let mut updates = Vec::new();
    for (index, block) in wave.chunks_exact(480).enumerate() {
        let input: Vec<i32> = block
            .iter()
            .flat_map(|frame| {
                frame.iter().enumerate().map(|(channel, value)| {
                    let pad = if channel >= 6 {
                        10.0_f32.powf(-18.06 / 20.0)
                    } else {
                        1.0
                    };
                    (value * pad * 8388608.0) as i32
                })
            })
            .collect();
        let output = dsp.process(&input).unwrap();
        assert_eq!(output.mono.len(), 480);
        assert!(output.mono.iter().all(|s| (-8388608..=8388607).contains(s)));
        assert_eq!(output.telemetry.is_some(), (index + 1) % 10 == 0);
        if let Some(telemetry) = output.telemetry {
            updates.push(telemetry);
        }
    }
    assert_eq!(updates.len(), 5);
    assert!(circular_error(updates.last().unwrap().doa_deg, 270.0) < 5.0);
    assert!(updates.last().unwrap().doa_conf > 0.5);
    assert!(updates.last().unwrap().db_fs.is_finite());
    assert!(updates.last().unwrap().peak_pct <= 100.0);
}

struct InspectSpatial {
    seen: Arc<Mutex<Vec<[f32; 8]>>>,
}

impl SpatialFrontend for InspectSpatial {
    fn process(&mut self, input: &[[f32; 8]], output: &mut [f32]) -> Result<Direction> {
        self.seen.lock().unwrap().extend_from_slice(input);
        for (frame, sample) in input.iter().zip(output) {
            *sample = frame[0];
        }
        Ok(Direction::default())
    }
}

#[test]
fn fixed_gain_polarity_and_fractional_delay_precede_spatial_filtering() {
    let seen = Arc::new(Mutex::new(Vec::new()));
    let mut config = ArrayDspConfig {
        sample_rate_hz: 16000,
        mode: DspMode::Raw,
        ..ArrayDspConfig::default()
    };
    config.calibration[0].polarity = -1;
    config.calibration[0].delay_samples = 1.5;
    let mut dsp = ArrayDsp::with_backends(
        config,
        Box::new(InspectSpatial { seen: seen.clone() }),
        Box::new(NoPostFilter),
    )
    .unwrap();
    let mut samples = vec![0; 160 * 8];
    samples[0] = 4194304;
    samples[6] = (4194304.0 * 10.0_f32.powf(-18.06 / 20.0)) as i32;
    dsp.process(&samples).unwrap();
    let captured = seen.lock().unwrap();
    assert_eq!(captured[0][0], 0.0);
    assert!((captured[1][0] + 0.25).abs() < 1e-6);
    assert!((captured[2][0] + 0.25).abs() < 1e-6);
    assert!((captured[0][6] - 0.5).abs() < 2e-6);
}

#[test]
fn mono_limiter_protects_output_and_raw_mode_preserves_dynamics() {
    let seen = Arc::new(Mutex::new(Vec::new()));
    let mut config = ArrayDspConfig {
        sample_rate_hz: 16000,
        mode: DspMode::Raw,
        ..ArrayDspConfig::default()
    };
    config.calibration[0].gain_db = 20.0;
    let mut dsp = ArrayDsp::with_backends(
        config,
        Box::new(InspectSpatial { seen }),
        Box::new(NoPostFilter),
    )
    .unwrap();
    let mut input = vec![0; 160 * 8];
    for frame in input.chunks_exact_mut(8) {
        frame[0] = 4194304;
    }
    assert!(dsp
        .process(&input)
        .unwrap()
        .mono
        .iter()
        .all(|sample| *sample == 8388607));
}

#[test]
fn wiener_filter_is_streaming_finite_and_leaves_silence_silent() {
    let mut filter = WienerPostFilter::new(48000).unwrap();
    for _ in 0..20 {
        let mut silence = [0.0; 480];
        filter.process(&mut silence).unwrap();
        assert!(silence.iter().all(|sample| *sample == 0.0));
    }
    for _ in 0..20 {
        let mut frame = [0.01; 480];
        filter.process(&mut frame).unwrap();
        assert!(frame
            .iter()
            .all(|sample| sample.is_finite() && sample.abs() <= 0.011));
    }
}
