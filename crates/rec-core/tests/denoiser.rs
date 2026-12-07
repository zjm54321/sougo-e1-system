use rec_core::array_dsp::{ArrayDsp, ArrayDspConfig};
use rec_core::config::{DenoiserBackend, DspConfig, MinimalRecConfig};
use rec_core::denoiser::create_post_filter;

#[test]
fn backend_selection_persists_and_old_settings_keep_wiener() {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("settings.json");
    for backend in [
        DenoiserBackend::Off,
        DenoiserBackend::Gtcrn,
        DenoiserBackend::GtcrnNative,
        DenoiserBackend::DeepFilterNet3Ll,
        DenoiserBackend::Dfn3Native,
        DenoiserBackend::FastEnhancerT48k,
        DenoiserBackend::FastEnhancerB48k,
        DenoiserBackend::FastEnhancerB16k,
        DenoiserBackend::UlUnas16k,
        DenoiserBackend::Wiener,
    ] {
        let config = MinimalRecConfig {
            denoiser_backend: backend,
            ..Default::default()
        };
        config.save(&path).unwrap();
        assert_eq!(
            MinimalRecConfig::load(&path).unwrap().denoiser_backend,
            backend
        );
        let dsp = DspConfig {
            denoiser_backend: backend,
        };
        assert_eq!(
            serde_json::from_str::<DspConfig>(&serde_json::to_string(&dsp).unwrap()).unwrap(),
            dsp
        );
        assert_eq!(
            ArrayDspConfig::from_minimal(&config).denoiser_backend,
            backend
        );
    }
    assert_eq!(
        serde_json::from_str::<MinimalRecConfig>("{}")
            .unwrap()
            .denoiser_backend,
        DenoiserBackend::Wiener
    );
    assert_eq!(
        serde_json::to_string(&DenoiserBackend::DeepFilterNet3Ll).unwrap(),
        "\"deep_filter_net3_ll\""
    );
    assert!(serde_json::from_str::<DenoiserBackend>("\"unavailable\"").is_err());
}

#[cfg(all(feature = "onnx", feature = "gtcrn-native"))]
#[test]
fn native_gtcrn_matches_tract_over_64_streaming_audio_frames() {
    use rec_core::denoiser::{OnnxPostFilter, default_model_cache};
    use rec_core::gtcrn_native::GtcrnNativeAudio;
    let owned_cache = default_model_cache();
    let cache = owned_cache.as_path();
    // Mandatory parity: missing model is a failure, never an ignored test.
    let mut reference = OnnxPostFilter::load(DenoiserBackend::Gtcrn, cache).unwrap();
    let mut native = GtcrnNativeAudio::load(cache).unwrap();
    let mut rng = 0x12345678_u32;
    let mut input = [0.0; 256];
    let mut a = [0.0; 256];
    let mut b = [0.0; 256];
    let mut worst_max = 0.0_f32;
    let mut worst_rms = 0.0_f64;
    for frame in 0..64 {
        for (i, value) in input.iter_mut().enumerate() {
            rng = rng.wrapping_mul(1664525).wrapping_add(1013904223);
            let noise = (rng as f64 / u32::MAX as f64 * 2.0 - 1.0) as f32;
            let t = (frame * 256 + i) as f32 / 16000.0;
            *value = 0.12 * (std::f32::consts::TAU * 173.0 * t).sin()
                + 0.04 * (std::f32::consts::TAU * 997.0 * t).sin()
                + 0.025 * noise;
        }
        reference.process_native_hop(&input, &mut a).unwrap();
        native.process_frame(&input, &mut b).unwrap();
        let max = a
            .iter()
            .zip(b)
            .map(|(a, b)| (a - b).abs())
            .fold(0.0_f32, f32::max);
        let rms = (a
            .iter()
            .zip(b)
            .map(|(a, b)| f64::from(a - b).powi(2))
            .sum::<f64>()
            / 256.0)
            .sqrt();
        worst_max = worst_max.max(max);
        worst_rms = worst_rms.max(rms);
        assert!(
            max < 1e-3 && rms < 1e-4,
            "frame {frame}: max_abs_diff={max:e}, rms_diff={rms:e}"
        );
    }
    eprintln!(
        "GTCRN 64-frame parity: max_abs_diff={worst_max:e}, worst_frame_rms_diff={worst_rms:e}"
    );
}

#[cfg(any(
    feature = "gtcrn-native",
    feature = "dfn3-native",
    feature = "fastenhancer-native",
    feature = "ulunas-native"
))]
mod allocation_check {
    #[cfg(feature = "onnx")]
    use super::DenoiserBackend;
    use std::alloc::{GlobalAlloc, Layout, System};
    use std::cell::Cell;
    thread_local! {
        static COUNT: Cell<Option<usize>> = const { Cell::new(None) };
    }
    struct CountingAllocator;
    #[global_allocator]
    static ALLOCATOR: CountingAllocator = CountingAllocator;
    unsafe impl GlobalAlloc for CountingAllocator {
        unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
            let _ = COUNT.try_with(|count| {
                if let Some(n) = count.get() {
                    count.set(Some(n + 1));
                }
            });
            // SAFETY: Forward the allocator contract unchanged to System.
            unsafe { System.alloc(layout) }
        }
        unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
            // SAFETY: Pointer and layout originate from System.
            unsafe { System.dealloc(ptr, layout) }
        }
        unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, size: usize) -> *mut u8 {
            let _ = COUNT.try_with(|count| {
                if let Some(n) = count.get() {
                    count.set(Some(n + 1));
                }
            });
            // SAFETY: Forward the allocator contract unchanged to System.
            unsafe { System.realloc(ptr, layout, size) }
        }
    }
    #[test]
    #[cfg(feature = "gtcrn-native")]
    fn native_audio_frame_and_arbitrary_blocks_allocate_nothing() {
        use rec_core::array_dsp::PostFilter;
        use rec_core::denoiser::default_model_cache;
        use rec_core::gtcrn_native::GtcrnNativeAudio;
        let mut filter = GtcrnNativeAudio::load(&default_model_cache()).unwrap();
        let input = [0.025; 256];
        let mut output = [0.0; 256];
        let mut block = [0.025; 137];
        COUNT.with(|count| count.set(Some(0)));
        for _ in 0..64 {
            filter.process_frame(&input, &mut output).unwrap();
            filter.process(&mut block).unwrap();
        }
        let allocations = COUNT.with(|count| count.replace(None)).unwrap();
        assert_eq!(allocations, 0);
    }

    #[cfg(all(feature = "onnx", feature = "dfn3-native"))]
    #[test]
    fn native_dfn3_matches_tract_and_allocates_nothing_over_streaming_audio() {
        use rec_core::config::DenoiserBackend;
        use rec_core::denoiser::{OnnxPostFilter, default_model_cache};
        use rec_core::dfn3_native::Dfn3Native;
        let owned_cache = default_model_cache();
        let cache = owned_cache.as_path();
        // Both normal gating and forced full-stage execution are mandatory.
        for gating in [true, false] {
            let mut reference = if gating {
                OnnxPostFilter::load(DenoiserBackend::DeepFilterNet3Ll, cache)
            } else {
                OnnxPostFilter::load_full_inference(DenoiserBackend::DeepFilterNet3Ll, cache)
            }
            .unwrap();
            let mut native = if gating {
                Dfn3Native::load(cache)
            } else {
                Dfn3Native::load_full_inference(cache)
            }
            .unwrap();
            let mut rng = 0x12345678_u32;
            let mut input = [0.0; 480];
            let mut a = [0.0; 480];
            let mut b = [0.0; 480];
            let mut worst = 0.0_f32;
            for frame in 0..80 {
                for (i, value) in input.iter_mut().enumerate() {
                    rng = rng.wrapping_mul(1664525).wrapping_add(1013904223);
                    let noise = (rng as f64 / u32::MAX as f64 * 2.0 - 1.0) as f32;
                    let t = (frame * 480 + i) as f32 / 48000.0;
                    *value = if frame >= 64 && frame < 74 {
                        0.0
                    } else {
                        0.12 * (std::f32::consts::TAU * 173.0 * t).sin()
                            + 0.04 * (std::f32::consts::TAU * 997.0 * t).sin()
                            + 0.025 * noise
                    };
                }
                reference.process_native_hop(&input, &mut a).unwrap();
                COUNT.with(|count| count.set(Some(0)));
                let result = native.process_frame(&input, &mut b);
                let allocations = COUNT.with(|count| count.replace(None)).unwrap();
                result.unwrap();
                assert_eq!(allocations, 0, "frame {frame}, gating={gating}");
                let max = a
                    .iter()
                    .zip(b)
                    .map(|(a, b)| (a - b).abs())
                    .fold(0.0_f32, f32::max);
                worst = worst.max(max);
                assert!(
                    max < 1e-3,
                    "frame {frame}, gating={gating}: max_abs_diff={max:e}"
                );
            }
            eprintln!("DFN3 80-frame parity gating={gating}: max_abs_diff={worst:e}, 0 allocations/frame, counts={:?}", native.stage_counts());
            if !gating {
                assert_eq!(
                    native.stage_counts().df_decoder,
                    native.stage_counts().encoder
                );
            }
        }
    }

    #[cfg(feature = "dfn3-native")]
    #[test]
    fn native_dfn3_arbitrary_blocks_allocate_nothing() {
        use rec_core::array_dsp::PostFilter;
        use rec_core::denoiser::default_model_cache;
        use rec_core::dfn3_native::Dfn3Native;
        let mut filter =
            Dfn3Native::load_full_inference(&default_model_cache()).unwrap();
        let mut block = [0.025; 137];
        COUNT.with(|count| count.set(Some(0)));
        for _ in 0..64 {
            block.fill(0.025);
            filter.process(&mut block).unwrap();
        }
        let allocations = COUNT.with(|count| count.replace(None)).unwrap();
        assert_eq!(allocations, 0);
    }

    #[cfg(all(
        feature = "onnx",
        any(feature = "fastenhancer-native", feature = "ulunas-native")
    ))]
    fn streaming_parity(backend: rec_core::config::DenoiserBackend) {
        use rec_core::array_dsp::PostFilter;
        use rec_core::denoiser::default_model_cache;
        use rec_core::streaming_reference::StreamingReference;
        let owned_cache = default_model_cache();
        let cache = owned_cache.as_path();
        enum Native {
            #[cfg(feature = "fastenhancer-native")]
            Fast(rec_core::fastenhancer_native::FastEnhancerNative),
            #[cfg(feature = "ulunas-native")]
            Ul(rec_core::ulunas_native::UlUnasNative),
        }
        impl Native {
            fn load(backend: DenoiserBackend, cache: &std::path::Path) -> Self {
                match backend {
                    #[cfg(feature = "ulunas-native")]
                    DenoiserBackend::UlUnas16k => {
                        Self::Ul(rec_core::ulunas_native::UlUnasNative::load(cache).unwrap())
                    }
                    #[cfg(feature = "fastenhancer-native")]
                    DenoiserBackend::FastEnhancerT48k
                    | DenoiserBackend::FastEnhancerB48k
                    | DenoiserBackend::FastEnhancerB16k => Self::Fast(
                        rec_core::fastenhancer_native::FastEnhancerNative::load(
                            backend, cache,
                        )
                        .unwrap(),
                    ),
                    _ => panic!("not a new native backend"),
                }
            }
            fn frame(&mut self, input: &[f32], out: &mut [f32]) -> rec_core::Result<()> {
                match self {
                    #[cfg(feature = "fastenhancer-native")]
                    Self::Fast(f) => f.process_frame(input, out),
                    #[cfg(feature = "ulunas-native")]
                    Self::Ul(f) => f.process_frame(input, out),
                }
            }
            fn spectrum(&mut self, spec: &mut [f32]) -> rec_core::Result<()> {
                match self {
                    #[cfg(feature = "fastenhancer-native")]
                    Self::Fast(f) => f.process_spectrum(spec),
                    #[cfg(feature = "ulunas-native")]
                    Self::Ul(f) => f.process_spectrum(spec),
                }
            }
            fn cache(&self, index: usize) -> &[f32] {
                match self {
                    #[cfg(feature = "fastenhancer-native")]
                    Self::Fast(f) => f.cache(index),
                    #[cfg(feature = "ulunas-native")]
                    Self::Ul(f) => f.cache(index),
                }
            }
            fn block(&mut self, block: &mut [f32]) -> rec_core::Result<()> {
                match self {
                    #[cfg(feature = "fastenhancer-native")]
                    Self::Fast(f) => f.process(block).map(|_| ()),
                    #[cfg(feature = "ulunas-native")]
                    Self::Ul(f) => f.process(block).map(|_| ()),
                }
            }
        }
        let hop = if matches!(
            backend,
            DenoiserBackend::FastEnhancerT48k | DenoiserBackend::FastEnhancerB48k
        ) {
            512
        } else {
            256
        };
        let rate = if hop == 512 { 48000.0 } else { 16000.0 };
        let caches = if backend == DenoiserBackend::FastEnhancerT48k {
            2
        } else {
            3
        };
        let mut native = Native::load(backend, cache);
        let mut reference = StreamingReference::load(backend, cache).unwrap();
        let mut native_spec = Native::load(backend, cache);
        let mut reference_spec = StreamingReference::load(backend, cache).unwrap();
        let mut input = vec![0.0; hop];
        let mut a = vec![0.0; hop];
        let mut b = vec![0.0; hop];
        let mut sa = vec![0.0; 2 * (hop + 1)];
        let mut sb = sa.clone();
        let mut rng = 0x12345678_u32;
        let (mut audio_max, mut spectral_max, mut cache_max) = (0.0_f32, 0.0_f32, 0.0_f32);
        let difference = |a: &[f32], b: &[f32]| {
            assert_eq!(a.len(), b.len());
            a.iter()
                .zip(b)
                .map(|(&a, &b)| {
                    assert!(a.is_finite() && b.is_finite());
                    (a - b).abs()
                })
                .fold(0.0_f32, f32::max)
        };
        for frame in 0..64 {
            for (i, v) in input.iter_mut().enumerate() {
                rng = rng.wrapping_mul(1664525).wrapping_add(1013904223);
                let noise = (rng as f64 / u32::MAX as f64 * 2.0 - 1.0) as f32;
                let t = (frame * hop + i) as f32 / rate;
                *v = if (48..56).contains(&frame) {
                    0.0
                } else {
                    0.12 * (std::f32::consts::TAU * 173.0 * t).sin()
                        + 0.04 * (std::f32::consts::TAU * 997.0 * t).sin()
                        + 0.025 * noise
                };
            }
            reference.process_frame(&input, &mut a).unwrap();
            COUNT.with(|c| c.set(Some(0)));
            let result = native.frame(&input, &mut b);
            let allocations = COUNT.with(|c| c.replace(None)).unwrap();
            result.unwrap();
            assert_eq!(allocations, 0, "{backend:?} audio frame {frame}");
            audio_max = audio_max.max(difference(&a, &b));
            let spectrum_len = sa.len();
            for (i, v) in sa.iter_mut().enumerate() {
                rng = rng.wrapping_mul(1664525).wrapping_add(1013904223);
                *v = if (48..56).contains(&frame) {
                    0.0
                } else {
                    (rng as f64 / u32::MAX as f64 * 2.0 - 1.0) as f32
                        * (1.0 + i as f32 / spectrum_len as f32)
                };
            }
            sb.copy_from_slice(&sa);
            reference_spec.process_spectrum(&mut sa).unwrap();
            COUNT.with(|c| c.set(Some(0)));
            let result = native_spec.spectrum(&mut sb);
            let allocations = COUNT.with(|c| c.replace(None)).unwrap();
            result.unwrap();
            assert_eq!(allocations, 0, "{backend:?} spectral frame {frame}");
            spectral_max = spectral_max.max(difference(&sa, &sb));
            for i in 0..caches {
                cache_max =
                    cache_max.max(difference(reference_spec.cache(i), native_spec.cache(i)));
            }
            assert!(audio_max < 1e-3 && spectral_max < 1e-3 && cache_max < 1e-3,
                "{backend:?} frame {frame}: audio={audio_max:e}, spectrum={spectral_max:e}, caches={cache_max:e}");
        }
        let mut block = [0.025; 137];
        COUNT.with(|c| c.set(Some(0)));
        for _ in 0..32 {
            native.block(&mut block).unwrap();
            block.fill(0.025);
        }
        let allocations = COUNT.with(|c| c.replace(None)).unwrap();
        assert_eq!(allocations, 0);
        // Direct stderr preserves exact successful parity metrics even when
        // libtest captures println/eprintln in the assigned cargo-test command.
        use std::io::Write;
        writeln!(std::io::stderr(), "{backend:?} 64-frame parity: audio={audio_max:e}, spectrum={spectral_max:e}, caches={cache_max:e}, 0 allocations/frame and arbitrary block").unwrap();
    }
    #[cfg(all(feature = "onnx", feature = "fastenhancer-native"))]
    #[test]
    fn fastenhancer_t48k_parity_and_zero_allocations() {
        streaming_parity(DenoiserBackend::FastEnhancerT48k);
    }
    #[cfg(all(feature = "onnx", feature = "fastenhancer-native"))]
    #[test]
    fn fastenhancer_b48k_parity_and_zero_allocations() {
        streaming_parity(DenoiserBackend::FastEnhancerB48k);
    }
    #[cfg(all(feature = "onnx", feature = "fastenhancer-native"))]
    #[test]
    fn fastenhancer_b16k_parity_and_zero_allocations() {
        streaming_parity(DenoiserBackend::FastEnhancerB16k);
    }
    #[cfg(all(feature = "onnx", feature = "ulunas-native"))]
    #[test]
    fn ulunas16k_parity_and_zero_allocations() {
        streaming_parity(DenoiserBackend::UlUnas16k);
    }
}

#[test]
fn off_is_bit_preserving_and_wiener_is_switchable_without_models() {
    let factory = ArrayDspConfig::default();
    for channel in 6..8 {
        assert_eq!(factory.calibration[channel].gain_db, 18.06);
        assert_eq!(factory.directional[channel - 6].facing_deg, 0.0);
    }
    let directory = tempfile::tempdir().unwrap();
    let mut off = create_post_filter(DenoiserBackend::Off, 48000, directory.path()).unwrap();
    let mut audio = vec![0.0, 0.125, -0.25, 0.5];
    let original = audio.clone();
    off.process(&mut audio).unwrap();
    assert_eq!(audio, original);
    let mut dsp = ArrayDsp::new(ArrayDspConfig::default()).unwrap();
    dsp.set_denoiser(DenoiserBackend::Off, directory.path())
        .unwrap();
    dsp.set_denoiser(DenoiserBackend::Wiener, directory.path())
        .unwrap();
    assert!(dsp
        .set_denoiser(DenoiserBackend::Gtcrn, directory.path())
        .is_err());
    // A failed model load leaves the existing working filter installed.
    let frame = vec![0_i32; 480 * 8];
    assert_eq!(dsp.process(&frame).unwrap().mono.len(), 480);
}
