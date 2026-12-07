//! Release-mode, complete native-hop DSP/inference benchmark; no mock models.
use std::time::Instant;

use rec_core::config::DenoiserBackend;
#[cfg(feature = "onnx")]
use rec_core::denoiser::OnnxPostFilter;
use rec_core::denoiser::default_model_cache;
#[cfg(feature = "dfn3-native")]
use rec_core::dfn3_native::Dfn3Native;
#[cfg(feature = "fastenhancer-native")]
use rec_core::fastenhancer_native::FastEnhancerNative;
#[cfg(feature = "gtcrn-native")]
use rec_core::gtcrn_native::GtcrnNativeAudio;
#[cfg(feature = "ulunas-native")]
use rec_core::ulunas_native::UlUnasNative;

enum Filter {
    #[cfg(feature = "onnx")]
    Onnx(OnnxPostFilter),
    #[cfg(feature = "gtcrn-native")]
    Native(GtcrnNativeAudio),
    #[cfg(feature = "dfn3-native")]
    Dfn3(Dfn3Native),
    #[cfg(feature = "fastenhancer-native")]
    FastEnhancer(FastEnhancerNative),
    #[cfg(feature = "ulunas-native")]
    UlUnas(UlUnasNative),
}

impl Filter {
    fn load(
        backend: DenoiserBackend,
        cache: &std::path::Path,
        gating: bool,
    ) -> Result<Self, Box<dyn std::error::Error>> {
        match backend {
            #[cfg(feature = "fastenhancer-native")]
            DenoiserBackend::FastEnhancerT48k
            | DenoiserBackend::FastEnhancerB48k
            | DenoiserBackend::FastEnhancerB16k => Ok(Self::FastEnhancer(
                FastEnhancerNative::load(backend, cache)?,
            )),
            #[cfg(feature = "ulunas-native")]
            DenoiserBackend::UlUnas16k => Ok(Self::UlUnas(UlUnasNative::load(cache)?)),
            #[cfg(feature = "gtcrn-native")]
            DenoiserBackend::GtcrnNative => Ok(Self::Native(GtcrnNativeAudio::load(cache)?)),
            #[cfg(feature = "dfn3-native")]
            DenoiserBackend::Dfn3Native => Ok(Self::Dfn3(if gating {
                Dfn3Native::load(cache)?
            } else {
                Dfn3Native::load_full_inference(cache)?
            })),
            #[cfg(feature = "onnx")]
            DenoiserBackend::Gtcrn | DenoiserBackend::DeepFilterNet3Ll => {
                Ok(Self::Onnx(if gating {
                    OnnxPostFilter::load(backend, cache)?
                } else {
                    OnnxPostFilter::load_full_inference(backend, cache)?
                }))
            }
            _ => {
                let _ = (cache, gating);
                Err("selected backend is not enabled in this build".into())
            }
        }
    }
    fn sample_rate_hz(&self) -> u32 {
        match self {
            #[cfg(feature = "onnx")]
            Self::Onnx(f) => f.sample_rate_hz(),
            #[cfg(feature = "gtcrn-native")]
            Self::Native(f) => f.sample_rate_hz(),
            #[cfg(feature = "dfn3-native")]
            Self::Dfn3(f) => f.sample_rate_hz(),
            #[cfg(feature = "fastenhancer-native")]
            Self::FastEnhancer(f) => f.sample_rate_hz(),
            #[cfg(feature = "ulunas-native")]
            Self::UlUnas(f) => f.sample_rate_hz(),
        }
    }
    fn hop_samples(&self) -> usize {
        match self {
            #[cfg(feature = "onnx")]
            Self::Onnx(f) => f.hop_samples(),
            #[cfg(feature = "gtcrn-native")]
            Self::Native(f) => f.hop_samples(),
            #[cfg(feature = "dfn3-native")]
            Self::Dfn3(f) => f.hop_samples(),
            #[cfg(feature = "fastenhancer-native")]
            Self::FastEnhancer(f) => f.hop_samples(),
            #[cfg(feature = "ulunas-native")]
            Self::UlUnas(f) => f.hop_samples(),
        }
    }
    fn process_native_hop(
        &mut self,
        input: &[f32],
        output: &mut [f32],
    ) -> rec_core::Result<()> {
        match self {
            #[cfg(feature = "onnx")]
            Self::Onnx(f) => f.process_native_hop(input, output),
            #[cfg(feature = "gtcrn-native")]
            Self::Native(f) => f.process_native_hop(input, output),
            #[cfg(feature = "dfn3-native")]
            Self::Dfn3(f) => f.process_native_hop(input, output),
            #[cfg(feature = "fastenhancer-native")]
            Self::FastEnhancer(f) => f.process_native_hop(input, output),
            #[cfg(feature = "ulunas-native")]
            Self::UlUnas(f) => f.process_native_hop(input, output),
        }
    }
    fn stage_counts(&self) -> Option<serde_json::Value> {
        match self {
            #[cfg(feature = "dfn3-native")]
            Self::Dfn3(f) => Some(serde_json::json!(f.stage_counts())),
            #[cfg(feature = "onnx")]
            Self::Onnx(_) => None,
            #[cfg(feature = "gtcrn-native")]
            Self::Native(_) => None,
            #[cfg(feature = "fastenhancer-native")]
            Self::FastEnhancer(_) => None,
            #[cfg(feature = "ulunas-native")]
            Self::UlUnas(_) => None,
        }
    }
}

fn memory_kib(field: &str) -> Option<u64> {
    std::fs::read_to_string("/proc/self/status")
        .ok()?
        .lines()
        .find_map(|line| {
            let tail = line.strip_prefix(field)?;
            tail.split_whitespace().next()?.parse().ok()
        })
}

fn benchmark(
    backend: DenoiserBackend,
    cache: &std::path::Path,
    seconds: f64,
    gating: bool,
) -> Result<(), Box<dyn std::error::Error>> {
    let baseline = memory_kib("VmRSS:");
    let load = Instant::now();
    let mut filter = Filter::load(backend, cache, gating)?;
    let load_ms = load.elapsed().as_secs_f64() * 1000.0;
    let rate = filter.sample_rate_hz();
    let hop = filter.hop_samples();
    let frames = (seconds * rate as f64 / hop as f64).ceil() as usize;
    let audio_seconds = frames as f64 * hop as f64 / rate as f64;
    // Deterministic non-silent noisy multi-tone fixture. This measures runtime,
    // not denoising quality; no quality score is inferred from this signal.
    let mut rng = 0x12345678_u32;
    let fixture: Vec<f32> = (0..frames * hop)
        .map(|index| {
            rng = rng.wrapping_mul(1664525).wrapping_add(1013904223);
            let noise = (rng as f64 / u32::MAX as f64 * 2.0 - 1.0) as f32;
            let t = index as f32 / rate as f32;
            0.12 * (std::f32::consts::TAU * 173.0 * t).sin()
                + 0.04 * (std::f32::consts::TAU * 997.0 * t).sin()
                + 0.025 * noise
        })
        .collect();
    let mut output = vec![0.0; hop];
    for frame in fixture.chunks_exact(hop).take(32) {
        filter.process_native_hop(frame, &mut output)?;
    }
    let warm_rss = memory_kib("VmRSS:");
    let mut latencies = Vec::with_capacity(frames);
    let mut checksum = 0.0_f64;
    let start = Instant::now();
    for frame in fixture.chunks_exact(hop) {
        let frame_start = Instant::now();
        filter.process_native_hop(frame, &mut output)?;
        latencies.push(frame_start.elapsed().as_secs_f64() * 1000.0);
        checksum += output
            .iter()
            .map(|&v| f64::from(v) * f64::from(v))
            .sum::<f64>();
    }
    let wall_seconds = start.elapsed().as_secs_f64();
    let intentional_zero_mask = gating
        && matches!(
            backend,
            DenoiserBackend::Dfn3Native | DenoiserBackend::DeepFilterNet3Ll
        );
    if !checksum.is_finite() || (checksum == 0.0 && !intentional_zero_mask) {
        return Err("model produced no finite nonzero audio".into());
    }
    latencies.sort_by(f64::total_cmp);
    println!(
        "{}",
        serde_json::to_string_pretty(&serde_json::json!({
            "backend": backend, "arch": std::env::consts::ARCH,
            "fixture": "deterministic noisy multi-tone, not speech-quality evaluation",
        "path": "native-hop streaming STFT + neural inference + synthesis, no resampling",
            "dfn3_lsnr_gating": if matches!(backend, DenoiserBackend::Dfn3Native | DenoiserBackend::DeepFilterNet3Ll) {
                if gating { "official (-10,30,20) dB thresholds" } else { "disabled (-100,100,100) dB thresholds; all stages" }
            } else { "not applicable" },
            "stage_counts_including_warmup": filter.stage_counts(),
            "sample_rate_hz": rate, "hop_samples": hop, "frames": frames,
            "warmup_frames": 32, "audio_seconds": audio_seconds, "wall_seconds": wall_seconds,
            "rtf": wall_seconds / audio_seconds,
            "mean_ms_per_frame": wall_seconds * 1000.0 / frames as f64,
            "p50_ms_per_frame": latencies[frames / 2],
            "p95_ms_per_frame": latencies[((frames - 1) as f64 * 0.95).ceil() as usize],
            "max_ms_per_frame": latencies[frames - 1],
            "load_ms": load_ms,
            "rss_baseline_kib": baseline, "rss_warm_kib": warm_rss,
            "rss_delta_kib": warm_rss.zip(baseline).map(|(a,b)| a.saturating_sub(b)),
            "process_peak_rss_kib": memory_kib("VmHWM:"),
            "output_energy_checksum": checksum,
            "output_is_all_zero": checksum == 0.0
        }))?
    );
    Ok(())
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut cache = default_model_cache();
    let mut seconds = 10.0_f64;
    let mut backend = "all".to_string();
    let mut gating = true;
    let mut args = std::env::args().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--cache" => cache = args.next().ok_or("--cache requires a directory")?.into(),
            "--seconds" => seconds = args.next().ok_or("--seconds requires a number")?.parse()?,
            "--backend" => {
                backend = args.next().ok_or(
                    "--backend requires gtcrn-native, dfn3-native, fastenhancer-t48k, fastenhancer-b48k, fastenhancer-b16k, ulunas-native, gtcrn, deepfilternet3-ll or all",
                )?
            }
            "--disable-lsnr-gating" => gating = false,
            "--help" => {
                println!("bench_denoiser [--backend gtcrn-native|dfn3-native|fastenhancer-t48k|fastenhancer-b48k|fastenhancer-b16k|ulunas-native|gtcrn|deepfilternet3-ll|all] [--seconds 10] [--cache DIR] [--disable-lsnr-gating]\n--backend all reports both normal and full-stage DFN3 modes unless gating is explicitly disabled.");
                return Ok(());
            }
            _ => return Err(format!("unknown argument {arg}").into()),
        }
    }
    if !seconds.is_finite() || !(0.1..=3600.0).contains(&seconds) {
        return Err("--seconds must be finite and between 0.1 and 3600".into());
    }
    if backend == "all" {
        // Isolate allocator and VmHWM per backend, instead of reporting a peak
        // inherited from a previously loaded (potentially larger) model.
        let executable = std::env::current_exe()?;
        let mut failed = false;
        let backends: &[&str] = &[
            #[cfg(feature = "gtcrn-native")]
            "gtcrn-native",
            #[cfg(feature = "ulunas-native")]
            "ulunas-native",
            #[cfg(feature = "fastenhancer-native")]
            "fastenhancer-t48k",
            #[cfg(feature = "fastenhancer-native")]
            "fastenhancer-b16k",
            #[cfg(feature = "fastenhancer-native")]
            "fastenhancer-b48k",
            #[cfg(feature = "dfn3-native")]
            "dfn3-native",
            #[cfg(feature = "onnx")]
            "gtcrn",
            #[cfg(feature = "onnx")]
            "deepfilternet3-ll",
        ];
        for backend in backends {
            let modes: &[bool] =
                if gating && matches!(*backend, "dfn3-native" | "deepfilternet3-ll") {
                    &[true, false]
                } else {
                    &[gating]
                };
            for &mode in modes {
                let mut command = std::process::Command::new(&executable);
                command
                    .args([
                        "--backend",
                        *backend,
                        "--seconds",
                        &seconds.to_string(),
                        "--cache",
                    ])
                    .arg(&cache);
                if !mode {
                    command.arg("--disable-lsnr-gating");
                }
                let status = command.status()?;
                failed |= !status.success();
            }
        }
        if failed {
            return Err("one or more real model benchmarks failed".into());
        }
        return Ok(());
    }
    let choices: &[DenoiserBackend] = match backend.as_str() {
        "gtcrn" => &[DenoiserBackend::Gtcrn],
        "gtcrn-native" => &[DenoiserBackend::GtcrnNative],
        "dfn3-native" => &[DenoiserBackend::Dfn3Native],
        "fastenhancer-t48k" => &[DenoiserBackend::FastEnhancerT48k],
        "fastenhancer-b48k" => &[DenoiserBackend::FastEnhancerB48k],
        "fastenhancer-b16k" => &[DenoiserBackend::FastEnhancerB16k],
        "ulunas-native" => &[DenoiserBackend::UlUnas16k],
        "deepfilternet3-ll" => &[DenoiserBackend::DeepFilterNet3Ll],
        _ => return Err(
            "unknown backend; choose gtcrn-native, dfn3-native, fastenhancer-t48k, fastenhancer-b48k, fastenhancer-b16k, ulunas-native, gtcrn, deepfilternet3-ll or all"
                .into(),
        ),
    };
    let mut failed = false;
    for &choice in choices {
        if let Err(error) = benchmark(choice, &cache, seconds, gating) {
            eprintln!("{choice:?} FAILED (no substituted/fabricated benchmark): {error:#}");
            failed = true;
        }
    }
    if failed {
        return Err("one or more real model benchmarks failed".into());
    }
    Ok(())
}
