use std::fs;
use std::process::Command;

use rec_core::config::{DspMode, MinimalRecConfig, SavePolicy};
use rec_core::flac_writer::{
    inspect_streaminfo, FlacFormat, FlacWriter, SegmentedFlacWriter,
};
use rec_core::s32_msb_to_pcm24;
use rec_core::session::{
    Environment, EventKind, Location, RecordingMode, Session, SessionMetadata, SessionOptions,
};

fn directory() -> tempfile::TempDir {
    tempfile::Builder::new()
        .prefix("e1-rec-test-")
        .tempdir()
        .unwrap()
}

fn pcm(frames: usize, channels: usize) -> Vec<i32> {
    let mut state = 0x2345_9876_u32;
    (0..frames * channels)
        .map(|index| {
            state = state.wrapping_mul(1664525).wrapping_add(1013904223);
            match index % 53 {
                0 => -8388608,
                1 => 8388607,
                2 => 0,
                3 => -1,
                _ => (state as i32) >> 8,
            }
        })
        .collect()
}

fn packed(samples: &[i32]) -> Vec<u8> {
    samples
        .iter()
        .flat_map(|sample| sample.to_le_bytes()[..3].to_vec())
        .collect()
}

fn decode(path: &std::path::Path) -> Vec<u8> {
    let output = Command::new("flac")
        .args([
            "--decode",
            "--silent",
            "--force-raw-format",
            "--endian=little",
            "--sign=signed",
            "--stdout",
        ])
        .arg(path)
        .output()
        .unwrap();
    assert!(
        output.status.success(),
        "flac decode failed: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    output.stdout
}

#[test]
fn raw_8ch_24bit_round_trip_has_zero_bit_difference_at_48_and_96khz() {
    for rate in [48000, 96000] {
        let dir = directory();
        let path = dir.path().join("native.flac");
        let samples = pcm(rate as usize / 4, 8);
        let mut writer = FlacWriter::create(
            &path,
            FlacFormat {
                channels: 8,
                sample_rate_hz: rate,
                compression_level: 2,
            },
        )
        .unwrap();
        for chunk in samples.chunks(137 * 8) {
            writer.write_interleaved(chunk).unwrap();
        }
        writer.finish().unwrap();
        let info = inspect_streaminfo(&path).unwrap();
        assert_eq!(
            (
                info.channels,
                info.bits_per_sample,
                info.sample_rate_hz,
                info.total_frames
            ),
            (8, 24, rate, (rate / 4).into())
        );
        assert_eq!(
            decode(&path),
            packed(&samples),
            "nonzero bit difference at {rate} Hz"
        );
    }
}

#[test]
fn mono_and_stereo_are_lossless_at_all_supported_rates_and_levels() {
    for rate in [16000, 48000, 96000] {
        for channels in [1, 2] {
            for level in [0, 2, 8] {
                let dir = directory();
                let path = dir.path().join("processed.flac");
                let samples = pcm(1009, channels);
                let mut writer = FlacWriter::create(
                    &path,
                    FlacFormat {
                        channels: channels as u8,
                        sample_rate_hz: rate,
                        compression_level: level,
                    },
                )
                .unwrap();
                writer.write_interleaved(&samples).unwrap();
                writer.finish().unwrap();
                assert_eq!(decode(&path), packed(&samples));
            }
        }
    }
}

#[test]
fn segmented_mono_rotates_sample_exactly_without_padding_or_dropped_bits() {
    let dir = directory();
    let samples = pcm(36007, 1);
    let mut writer = SegmentedFlacWriter::new(
        dir.path(),
        FlacFormat {
            channels: 1,
            sample_rate_hz: 16000,
            compression_level: 2,
        },
        1,
        false,
    )
    .unwrap();
    let mut segments = writer.write_interleaved(&samples).unwrap();
    segments.extend(writer.finish_segment().unwrap());
    assert_eq!(
        segments
            .iter()
            .map(|segment| segment.file.as_str())
            .collect::<Vec<_>>(),
        ["seg_0001.flac", "seg_0002.flac", "seg_0003.flac"]
    );
    assert_eq!(
        segments
            .iter()
            .map(|segment| segment.start_offset_ms)
            .collect::<Vec<_>>(),
        [0, 1000, 2000]
    );
    assert_eq!(
        segments
            .iter()
            .map(|segment| segment.duration_ms)
            .collect::<Vec<_>>(),
        [1000, 1000, 250]
    );
    let decoded: Vec<_> = segments
        .iter()
        .flat_map(|segment| decode(&dir.path().join(&segment.file)))
        .collect();
    assert_eq!(decoded, packed(&samples));
    assert!(!dir.path().join("seg_0003.flac.partial").exists());
}

#[test]
fn dual_session_pause_resume_marks_and_environment_share_the_audio_timeline() {
    let dir = directory();
    let options = SessionOptions {
        mode: RecordingMode::Minimal,
        config: MinimalRecConfig {
            sample_rate_hz: 16000,
            save_policy: SavePolicy::Dual,
            segment_secs: 1,
            ..MinimalRecConfig::default()
        },
        processed_channels: 1,
        environment: Environment {
            battery_start_pct: Some(87),
            wifi_ssid: Some("lab".into()),
            wifi_bssid: Some("02:00:00:00:00:01".into()),
            location: Some(Location {
                lat: 31.2,
                lon: 121.5,
                accuracy_m: 6.0,
                source: "ble_phone".into(),
                captured_utc: "2026-12-06T00:00:00Z".into(),
            }),
            ..Environment::default()
        },
    };
    let mut session = Session::create(dir.path(), options).unwrap();
    let first_mono = pcm(20000, 1);
    let first_raw = pcm(20000, 8);
    session
        .write_audio(Some(&first_mono), Some(&first_raw))
        .unwrap();
    session.pause().unwrap();
    let mark = session
        .mark(Some(90.0), Some(0.97), Some("speaker".into()))
        .unwrap();
    assert_eq!(mark.offset_ms, 1250);
    assert!(session.write_audio(Some(&[0]), Some(&[0; 8])).is_err());
    assert_eq!(session.offset_ms(), 1250);
    session.resume().unwrap();
    let final_mono = pcm(8000, 1);
    let final_raw = pcm(8000, 8);
    session
        .write_audio(Some(&final_mono), Some(&final_raw))
        .unwrap();
    session.stop(Some(82)).unwrap();
    assert!(session.resume().is_err());
    let json: serde_json::Value =
        serde_json::from_slice(&fs::read(session.directory().join("session.json")).unwrap())
            .unwrap();
    assert_eq!(json["mode"], "minimal");
    assert_eq!(json["save_policy"], "dual");
    assert_eq!(json["schema_version"], 1);
    assert_eq!(json["bits_per_sample"], 24);
    assert_eq!(json["timestamps"]["duration_ms"], 1750);
    assert_eq!(json["marks"][0]["label"], "speaker");
    assert_eq!(json["environment"]["battery_end_pct"], 82);
    let metadata: SessionMetadata = serde_json::from_value(json).unwrap();
    assert_eq!(
        metadata
            .events
            .iter()
            .filter(|event| matches!(event.kind, EventKind::Pause | EventKind::Resume))
            .map(|event| event.offset_ms)
            .collect::<Vec<_>>(),
        [1250, 1250]
    );
    assert!(metadata
        .events
        .windows(2)
        .all(|pair| pair[0].offset_ms <= pair[1].offset_ms));
    for event in &metadata.events {
        chrono::DateTime::parse_from_rfc3339(&event.utc).unwrap();
    }
    chrono::DateTime::parse_from_rfc3339(&mark.utc).unwrap();
    assert_eq!(
        metadata
            .segments
            .processed
            .iter()
            .map(|s| s.start_offset_ms)
            .collect::<Vec<_>>(),
        [0, 1000, 1250]
    );
    let processed: Vec<_> = metadata
        .segments
        .processed
        .iter()
        .flat_map(|s| decode(&session.directory().join(&s.file)))
        .collect();
    let raw: Vec<_> = metadata
        .segments
        .raw_8ch
        .iter()
        .flat_map(|s| decode(&session.directory().join(&s.file)))
        .collect();
    assert_eq!(processed, packed(&[first_mono, final_mono].concat()));
    assert_eq!(raw, packed(&[first_raw, final_raw].concat()));
    let recovered = Session::recover(session.directory()).unwrap();
    assert_eq!(recovered.metadata, metadata);
    assert_eq!(recovered.durable_duration_ms, 1750);
}

#[test]
fn both_modes_use_identical_schema_and_raw_policy_names() {
    let dir = directory();
    for mode in [RecordingMode::Standard, RecordingMode::Minimal] {
        let mut session = Session::create(
            dir.path(),
            SessionOptions {
                mode,
                ..SessionOptions::default()
            },
        )
        .unwrap();
        session.write_audio(None, Some(&pcm(512, 8))).unwrap();
        session.stop(None).unwrap();
        let json: serde_json::Value =
            serde_json::from_slice(&fs::read(session.directory().join("session.json")).unwrap())
                .unwrap();
        assert_eq!(json["save_policy"], "raw_8ch_only");
        assert_eq!(json["segments"]["raw_8ch"][0]["file"], "raw_0001.flac");
        assert_eq!(json.as_object().unwrap().len(), 13);
    }
}

#[test]
fn crash_keeps_prior_segments_and_ignores_incomplete_json_and_flac_tails() {
    if let Some(root) = std::env::var_os("E1_CRASH_TEST_ROOT") {
        let mut session = Session::create(
            root,
            SessionOptions {
                config: MinimalRecConfig {
                    sample_rate_hz: 16000,
                    segment_secs: 1,
                    ..MinimalRecConfig::default()
                },
                ..SessionOptions::default()
            },
        )
        .unwrap();
        session.write_audio(None, Some(&pcm(18000, 8))).unwrap();
        session
            .mark(None, None, Some("before power loss".into()))
            .unwrap();
        // Unlike dropping or Rust's process::exit, _exit does not flush C stdio
        // or run destructors: emulate abrupt power loss with the encoder live.
        unsafe extern "C" {
            fn _exit(status: std::ffi::c_int) -> !;
        }
        // SAFETY: terminate only the isolated fixture subprocess.
        unsafe {
            _exit(91);
        }
    }
    let dir = directory();
    let status = Command::new(std::env::current_exe().unwrap())
        .args([
            "--exact",
            "crash_keeps_prior_segments_and_ignores_incomplete_json_and_flac_tails",
            "--nocapture",
        ])
        .env("E1_CRASH_TEST_ROOT", dir.path())
        .status()
        .unwrap();
    assert_eq!(status.code(), Some(91));
    let path = fs::read_dir(dir.path())
        .unwrap()
        .next()
        .unwrap()
        .unwrap()
        .path();
    fs::write(path.join(".session.json.simulated.tmp"), b"{broken").unwrap();
    let recovered = Session::recover(&path).unwrap();
    assert_eq!(recovered.metadata.segments.raw_8ch.len(), 1);
    assert_eq!(recovered.incomplete_files, ["raw_0002.flac.partial"]);
    assert_eq!(recovered.durable_duration_ms, 1000);
    assert_eq!(recovered.checkpoint_offset_ms, 1125);
    assert_eq!(recovered.metadata.marks[0].offset_ms, 1125);
    assert!(recovered.metadata.timestamps.ended_utc.is_none());
    assert_eq!(decode(&path.join("raw_0001.flac")), packed(&pcm(16000, 8)));
}

#[test]
fn recovery_adopts_finalized_orphan_from_segment_rename_before_json_commit() {
    let dir = directory();
    let session = Session::create(dir.path(), SessionOptions::default()).unwrap();
    let path = session.directory().to_owned();
    drop(session);
    let mut orphan = SegmentedFlacWriter::new(
        &path,
        FlacFormat {
            channels: 8,
            sample_rate_hz: 48000,
            compression_level: 2,
        },
        1,
        true,
    )
    .unwrap();
    orphan.write_interleaved(&pcm(48000, 8)).unwrap();
    drop(orphan);
    let recovered = Session::recover(&path).unwrap();
    assert_eq!(recovered.adopted_files, ["raw_0001.flac"]);
    assert_eq!(recovered.metadata.timestamps.duration_ms, 1000);
    assert_eq!(recovered.metadata.segments.raw_8ch[0].sha256.len(), 64);
    let persisted: SessionMetadata =
        serde_json::from_slice(&fs::read(path.join("session.json")).unwrap()).unwrap();
    assert_eq!(persisted, recovered.metadata);
    assert!(Session::recover(&path).unwrap().adopted_files.is_empty());
}

#[test]
fn recovery_rejects_modified_committed_segments() {
    let dir = directory();
    let mut session = Session::create(dir.path(), SessionOptions::default()).unwrap();
    session.write_audio(None, Some(&pcm(1000, 8))).unwrap();
    session.stop(None).unwrap();
    let path = session.directory().join("raw_0001.flac");
    let mut bytes = fs::read(&path).unwrap();
    let last = bytes.len() - 1;
    bytes[last] ^= 1;
    fs::write(path, bytes).unwrap();
    assert!(Session::recover(session.directory())
        .unwrap_err()
        .to_string()
        .contains("segment integrity mismatch"));
}

#[test]
fn invalid_dual_input_is_rejected_before_any_stream_advances() {
    let dir = directory();
    let mut session = Session::create(
        dir.path(),
        SessionOptions {
            config: MinimalRecConfig {
                save_policy: SavePolicy::Dual,
                ..MinimalRecConfig::default()
            },
            ..SessionOptions::default()
        },
    )
    .unwrap();
    assert!(session.write_audio(Some(&[0; 10]), Some(&[0; 8])).is_err());
    assert!(session
        .write_audio(Some(&[8388608]), Some(&[0; 8]))
        .is_err());
    assert_eq!(session.offset_ms(), 0);
    session.write_audio(Some(&[0]), Some(&[0; 8])).unwrap();
    session.stop(None).unwrap();
    assert_eq!(
        inspect_streaminfo(session.directory().join("raw_0001.flac"))
            .unwrap()
            .total_frames,
        1
    );
}

#[test]
fn minimal_config_persists_atomically_with_safe_defaults_and_validation() {
    let dir = directory();
    let path = dir.path().join("minimal_rec.json");
    assert_eq!(
        MinimalRecConfig::load(&path).unwrap(),
        MinimalRecConfig::default()
    );
    let config = MinimalRecConfig {
        sample_rate_hz: 96000,
        save_policy: SavePolicy::Raw8chOnly,
        flac_level: 1,
        dsp_mode: DspMode::MusicLive,
        segment_secs: 120,
        ..MinimalRecConfig::default()
    };
    config.save(&path).unwrap();
    assert_eq!(MinimalRecConfig::load(&path).unwrap(), config);
    assert_eq!(
        serde_json::to_value(config.clone()).unwrap()["save_policy"],
        "raw_8ch_only"
    );
    let invalid = MinimalRecConfig {
        flac_level: 9,
        ..config.clone()
    };
    assert!(invalid.save(&path).is_err());
    assert_eq!(MinimalRecConfig::load(&path).unwrap(), config);
    fs::write(&path, b"{broken").unwrap();
    assert!(MinimalRecConfig::load(&path).is_err());
    fs::write(&path, b"{}").unwrap();
    assert_eq!(
        MinimalRecConfig::load(&path).unwrap(),
        MinimalRecConfig::default()
    );
    assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 1);
}

#[test]
fn s32_conversion_preserves_all_24_significant_bits() {
    let input = [i32::MIN, i32::MAX & !255, -256, 0, 256];
    let mut output = [0; 5];
    s32_msb_to_pcm24(&input, &mut output).unwrap();
    assert_eq!(output, [-8388608, 8388607, -1, 0, 1]);
}
