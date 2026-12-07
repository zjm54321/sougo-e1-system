#![cfg(target_os = "linux")]

use std::fs;
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use serde_json::{json, Value};
use rec_core::flac_writer::inspect_streaminfo;
use rec_core::session::{EventKind, Session, SessionMetadata};

struct RecorderChild(Child);
impl Drop for RecorderChild {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}
fn wait_status(child: &mut Child, path: &Path, predicate: impl Fn(&Value) -> bool) -> Value {
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        if let Ok(bytes) = fs::read(path) {
            // Every observed replacement must be complete, parseable JSON.
            let value: Value = serde_json::from_slice(&bytes).unwrap();
            if predicate(&value) {
                return value;
            }
        }
        assert!(
            child.try_wait().unwrap().is_none(),
            "recorder exited before requested status"
        );
        assert!(
            Instant::now() < deadline,
            "timed out waiting for recorder status"
        );
        std::thread::sleep(Duration::from_millis(5));
    }
}
fn signal(child: &Child, signal: i32) {
    // SAFETY: only this test's still-owned positive child PID is signalled.
    assert_eq!(unsafe { libc::kill(child.id() as libc::pid_t, signal) }, 0);
}
fn wait_exit(child: &mut Child) {
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        if let Some(exit) = child.try_wait().unwrap() {
            assert_eq!(exit.code(), Some(0));
            return;
        }
        assert!(
            Instant::now() < deadline,
            "recorder did not finalize within UI shutdown deadline"
        );
        std::thread::sleep(Duration::from_millis(5));
    }
}
fn decode(path: &Path) -> Vec<u8> {
    let output = Command::new("flac")
        .args([
            "-d",
            "-s",
            "--force-raw-format",
            "--endian=little",
            "--sign=signed",
            "-c",
        ])
        .arg(path)
        .output()
        .unwrap();
    assert!(
        output.status.success(),
        "{}",
        String::from_utf8_lossy(&output.stderr)
    );
    assert!(
        output.stderr.is_empty(),
        "FLAC warning: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    output.stdout
}

#[test]
fn mock_recorder_handles_pause_resume_mark_and_term_with_lossless_96khz_flac() {
    let temp = tempfile::Builder::new()
        .prefix("recorder-e2e-")
        .tempdir()
        .unwrap();
    let status_path = temp.path().join("run/status.json");
    let config_path = temp.path().join("config.json");
    fs::write(&config_path, serde_json::to_vec(&json!({"sample_rate": 96000, "save_tracks": "both", "denoiser": "off", "minimal_auto_blank": true})).unwrap()).unwrap();
    let mut child = RecorderChild(
        Command::new(env!("CARGO_BIN_EXE_system-server"))
            .arg("--record")
            .arg("--config")
            .arg(&config_path)
            .arg("--status")
            .arg(&status_path)
            .arg("--output-dir")
            .arg(temp.path().join("recordings"))
            .args(["--mock-secs", "1.5"])
            .stdout(Stdio::null())
            .stderr(Stdio::piped())
            .spawn()
            .unwrap(),
    );
    let initial = wait_status(&mut child.0, &status_path, |value| {
        value["recording"] == true && value["elapsed_ms"].as_u64().unwrap() >= 100
    });
    let session_dir = std::path::PathBuf::from(initial["session_dir"].as_str().unwrap());
    assert_eq!(session_dir.file_name().unwrap().to_str().unwrap().len(), 15);
    let paused_before = chrono::Utc::now();
    signal(&child.0, libc::SIGUSR1);
    let paused = wait_status(&mut child.0, &status_path, |value| value["paused"] == true);
    let paused_after = chrono::Utc::now();
    signal(&child.0, libc::SIGUSR2);
    let marked = wait_status(&mut child.0, &status_path, |value| value["marks"] == 1);
    assert_eq!(marked["elapsed_ms"], paused["elapsed_ms"]);
    std::thread::sleep(Duration::from_millis(120));
    let stable: Value = serde_json::from_slice(&fs::read(&status_path).unwrap()).unwrap();
    assert_eq!(stable["elapsed_ms"], paused["elapsed_ms"]);
    signal(&child.0, libc::SIGUSR1);
    wait_status(&mut child.0, &status_path, |value| {
        value["paused"] == false
            && value["elapsed_ms"].as_u64().unwrap() > paused["elapsed_ms"].as_u64().unwrap()
    });
    signal(&child.0, libc::SIGTERM);
    wait_exit(&mut child.0);
    let final_status: Value = serde_json::from_slice(&fs::read(&status_path).unwrap()).unwrap();
    assert_eq!(final_status["recording"], false);
    assert_eq!(final_status["paused"], false);
    assert_eq!(final_status["sample_rate"], 96000);
    assert_eq!(final_status["denoiser"], "off");
    assert!(final_status["db_fs"].as_f64().unwrap().is_finite());
    let metadata: SessionMetadata =
        serde_json::from_slice(&fs::read(session_dir.join("session.json")).unwrap()).unwrap();
    assert!(metadata.timestamps.ended_utc.is_some());
    let pause = metadata
        .events
        .iter()
        .find(|event| event.kind == EventKind::Pause)
        .unwrap();
    let resume = metadata
        .events
        .iter()
        .find(|event| event.kind == EventKind::Resume)
        .unwrap();
    let pause_time = chrono::DateTime::parse_from_rfc3339(&pause.utc).unwrap();
    assert!(pause_time >= paused_before && pause_time <= paused_after);
    assert_eq!(pause.offset_ms, resume.offset_ms);
    assert_eq!(metadata.marks[0].offset_ms, pause.offset_ms);
    assert_eq!(
        metadata.marks[0].doa_deg,
        Some(marked["doa_deg"].as_f64().unwrap() as f32)
    );
    assert_eq!(
        metadata.timestamps.duration_ms,
        final_status["elapsed_ms"].as_u64().unwrap()
    );
    assert_eq!(metadata.segments.raw_8ch.len(), 2);
    assert_eq!(metadata.segments.processed.len(), 2);
    for (segments, channels, prefix) in [
        (&metadata.segments.raw_8ch, 8, "raw_"),
        (&metadata.segments.processed, 1, "denoised_"),
    ] {
        let mut total_frames = 0;
        for segment in segments {
            assert!(segment.file.starts_with(prefix));
            let path = session_dir.join(&segment.file);
            let info = inspect_streaminfo(&path).unwrap();
            assert_eq!(
                (info.sample_rate_hz, info.bits_per_sample, info.channels),
                (96000, 24, channels)
            );
            let decoded = decode(&path);
            assert_eq!(
                decoded.len() as u64,
                info.total_frames * u64::from(channels) * 3
            );
            assert!(
                decoded.iter().any(|&value| value != 0),
                "synthetic audio must not be all silence"
            );
            total_frames += info.total_frames;
        }
        assert_eq!(total_frames * 1000 / 96000, metadata.timestamps.duration_ms);
    }
    assert_eq!(Session::recover(&session_dir).unwrap().metadata, metadata);
    assert!(fs::read_dir(&session_dir).unwrap().all(|entry| !entry
        .unwrap()
        .file_name()
        .to_string_lossy()
        .ends_with(".partial")));
}

#[test]
fn mock_deadline_finishes_raw_only_and_sigint_finishes_processed_only() {
    for (rate, tracks, stop) in [
        (16000, "raw", None),
        (48000, "processed", Some(libc::SIGINT)),
    ] {
        let temp = tempfile::Builder::new()
            .prefix("recorder-stop-")
            .tempdir()
            .unwrap();
        let config = temp.path().join("config.json");
        let status = temp.path().join("status.json");
        fs::write(&config, serde_json::to_vec(&json!({"sample_rate": rate, "save_tracks": tracks, "denoiser": "off", "minimal_auto_blank": true})).unwrap()).unwrap();
        let mut child = RecorderChild(
            Command::new(env!("CARGO_BIN_EXE_system-server"))
                .arg("--record")
                .arg("--config")
                .arg(config)
                .arg("--status")
                .arg(&status)
                .arg("--output-dir")
                .arg(temp.path().join("recordings"))
                .args(["--mock-secs", "1.5"])
                .stdout(Stdio::null())
                .stderr(Stdio::piped())
                .spawn()
                .unwrap(),
        );
        let running = wait_status(&mut child.0, &status, |value| {
            value["recording"] == true && value["elapsed_ms"].as_u64().unwrap() >= 100
        });
        if let Some(stop) = stop {
            signal(&child.0, stop);
        }
        wait_exit(&mut child.0);
        let directory = Path::new(running["session_dir"].as_str().unwrap());
        let recovered = Session::recover(directory).unwrap();
        assert!(recovered.metadata.timestamps.ended_utc.is_some());
        assert_eq!(
            recovered.metadata.segments.raw_8ch.is_empty(),
            tracks != "raw"
        );
        assert_eq!(
            recovered.metadata.segments.processed.is_empty(),
            tracks != "processed"
        );
        if stop.is_none() {
            assert_eq!(recovered.metadata.timestamps.duration_ms, 1500);
        }
        let final_status: Value = serde_json::from_slice(&fs::read(&status).unwrap()).unwrap();
        assert_eq!(final_status["recording"], false);
    }
}
