//! Single-threaded libFLAC throughput benchmark; run this binary on the E1 at
//! 408 MHz to measure that budget, rather than scaling unrelated host clocks.

use std::fs;
use std::time::Instant;

use rec_core::flac_writer::{FlacFormat, FlacWriter};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    const RATE: usize = 48000;
    const CHANNELS: usize = 8;
    const SECONDS: usize = 10;
    let dir = tempfile::Builder::new()
        .prefix("e1-flac-bench-")
        .tempdir()?;
    let mut noise = 0x1234_5678_u32;
    let samples: Vec<i32> = (0..RATE * SECONDS)
        .flat_map(|frame| {
            let common = (std::f64::consts::TAU * 233.0 * frame as f64 / RATE as f64).sin()
                * 1_000_000.0
                + (std::f64::consts::TAU * 997.0 * frame as f64 / RATE as f64).sin() * 250_000.0;
            (0..CHANNELS).map(move |channel| (frame, channel, common))
        })
        .map(|(frame, channel, common)| {
            noise = noise.wrapping_mul(1664525).wrapping_add(1013904223);
            let independent_noise = ((noise >> 16) as i32 - 32768) * 2;
            let channel_tone =
                (std::f64::consts::TAU * (410.0 + channel as f64 * 37.0) * frame as f64
                    / RATE as f64)
                    .sin()
                    * 30_000.0;
            let pad = if channel >= 6 {
                10.0_f64.powf(-18.06 / 20.0)
            } else {
                1.0
            };
            ((common + channel_tone + f64::from(independent_noise)) * pad) as i32
        })
        .collect();
    let raw_bytes = samples.len() * 3;
    println!(
        "host_arch={} format=8ch/48000Hz/24bit duration_s={SECONDS} raw_bytes={raw_bytes}",
        std::env::consts::ARCH
    );
    println!("fixture=deterministic correlated two-tone + channel tones + independent noise; AC107 -18.06dB pad");
    println!("one encoder thread; median of 3 runs; timing includes encoder init, streaming, finish and file fsync");
    println!("level,compressed_bytes,raw_over_flac,flac_pct,elapsed_s,frames_per_s,packed_mib_per_s,audio_s_per_wall_s,wall_s_per_audio_s,busy_ms_per_audio_s");
    for level in [0, 1, 2, 5] {
        let mut runs = Vec::new();
        for repeat in 0..3 {
            let path = dir.path().join(format!("level_{level}_{repeat}.flac"));
            let started = Instant::now();
            let mut writer = FlacWriter::create(
                &path,
                FlacFormat {
                    channels: 8,
                    sample_rate_hz: RATE as u32,
                    compression_level: level,
                },
            )?;
            for block in samples.chunks(1024 * CHANNELS) {
                writer.write_interleaved(block)?;
            }
            writer.finish()?;
            let elapsed = started.elapsed().as_secs_f64();
            let bytes = fs::metadata(&path)?.len();
            runs.push((elapsed, bytes));
        }
        runs.sort_by(|left, right| left.0.total_cmp(&right.0));
        let (elapsed, compressed) = runs[1];
        println!(
            "{level},{compressed},{:.6},{:.6},{elapsed:.6},{:.3},{:.6},{:.6},{:.8},{:.6}",
            raw_bytes as f64 / compressed as f64,
            compressed as f64 * 100.0 / raw_bytes as f64,
            (RATE * SECONDS) as f64 / elapsed,
            raw_bytes as f64 / 1048576.0 / elapsed,
            SECONDS as f64 / elapsed,
            elapsed / SECONDS as f64,
            elapsed * 1000.0 / SECONDS as f64
        );
    }
    println!("408MHz Cortex-A35 feasibility: run unchanged on target with its CPU governor/frequency fixed; host timing is not a target estimate.");
    Ok(())
}
