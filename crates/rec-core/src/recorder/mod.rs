//! Linux recorder CLI runtime, shared session schema and native mono denoisers.
mod pcm;
mod resample;
mod signals;

use std::fs;
use std::io;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use chrono::Utc;
use serde::{Deserialize, Serialize};

use crate::array_dsp::{ArrayDsp, ArrayDspConfig, DelayAndSumFrontend, SpatialFrontend};
use crate::config::{DenoiserBackend, DspMode, MinimalRecConfig, SavePolicy};
use crate::odas::{OdasConfig, OdasListeners, FACTORY_CONFIG};
use crate::session::{Environment, RecordingMode, Session, SessionOptions};
use crate::{storage, Error, Result};
use signals::Signals;
pub use resample::load as native_filter;

/// CLI paths and optional wall-paced synthetic capture duration.
#[derive(Debug)]
pub struct Arguments {
    /// UI settings JSON.
    pub config: PathBuf,
    /// Atomic live status JSON.
    pub status: PathBuf,
    /// Session root.
    pub output_dir: PathBuf,
    /// Verified native model directory.
    pub models_dir: PathBuf,
    /// Linux ALSA hardware PCM name.
    pub alsa_device: String,
    /// Deterministic synthetic input duration, paced against wall time.
    pub mock_secs: Option<f32>,
}
impl Default for Arguments {
    fn default() -> Self {
        Self {
            config: e1_core::runtime::fhs(e1_core::runtime::PathRoot::State, "config/recorder.json").into(),
            status: e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "recorder-status.json").into(),
            output_dir: e1_core::RECORDINGS().into(),
            models_dir: crate::denoiser::default_model_cache(),
            alsa_device: String::new(),
            mock_secs: None,
        }
    }
}
impl Arguments {
    /// Parse exact argv pairs. `--help` is handled by the binary.
    pub fn parse(args: impl IntoIterator<Item = std::ffi::OsString>) -> Result<Self> {
        let mut options = Self::default();
        let mut args = args.into_iter();
        while let Some(flag) = args.next() {
            let value = args.next().ok_or_else(|| {
                Error::Invalid(format!("{} requires a value", flag.to_string_lossy()))
            })?;
            match flag.to_str() {
                Some("--config") => options.config = value.into(),
                Some("--status") => options.status = value.into(),
                Some("--output-dir") => options.output_dir = value.into(),
                Some("--models-dir") => options.models_dir = value.into(),
                Some("--alsa-device") => {
                    options.alsa_device = value
                        .into_string()
                        .map_err(|_| Error::Invalid("ALSA name must be UTF-8".into()))?
                }
                Some("--mock-secs") => {
                    let seconds: f32 = value
                        .to_str()
                        .and_then(|text| text.parse().ok())
                        .ok_or_else(|| Error::Invalid("invalid --mock-secs".into()))?;
                    if !seconds.is_finite() || seconds <= 0.0 || seconds > 86_400.0 {
                        return Err(Error::Invalid(
                            "--mock-secs must be finite and in (0, 86400]".into(),
                        ));
                    }
                    options.mock_secs = Some(seconds);
                }
                _ => {
                    return Err(Error::Invalid(format!(
                        "unknown argument {}",
                        flag.to_string_lossy()
                    )))
                }
            }
        }
        Ok(options)
    }
}

/// UI configuration, with canonical CLI names and compatibility aliases.
#[derive(Debug, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct RecorderConfig {
    /// Capture/archive/output rate, never silently downgraded for a model.
    pub sample_rate: u32,
    /// both/raw/processed.
    pub save_tracks: String,
    /// Native neural model selection.
    pub denoiser: String,
    /// Persisted UI policy; display ownership remains with UI/minimal mode.
    pub minimal_auto_blank: bool,
}
impl Default for RecorderConfig {
    fn default() -> Self {
        Self {
            sample_rate: 96_000,
            save_tracks: "both".into(),
            denoiser: "off".into(),
            minimal_auto_blank: true,
        }
    }
}
impl RecorderConfig {
    fn load(path: &Path) -> Result<Self> {
        let config: Self = match fs::read(path) {
            Ok(bytes) => serde_json::from_slice(&bytes)?,
            Err(error) if error.kind() == io::ErrorKind::NotFound => Self::default(),
            Err(error) => return Err(error.into()),
        };
        if !matches!(config.sample_rate, 16_000 | 48_000 | 96_000) {
            return Err(Error::Invalid(
                "sample_rate must be 16000, 48000 or 96000".into(),
            ));
        }
        config.policy()?;
        config.backend()?;
        Ok(config)
    }
    fn policy(&self) -> Result<SavePolicy> {
        match self.save_tracks.as_str() {
            "both" => Ok(SavePolicy::Dual),
            "raw" => Ok(SavePolicy::Raw8chOnly),
            "processed" => Ok(SavePolicy::ProcessedOnly),
            _ => Err(Error::Invalid(
                "save_tracks must be both, raw or processed".into(),
            )),
        }
    }
    fn backend(&self) -> Result<(DenoiserBackend, &'static str)> {
        Ok(match self.denoiser.as_str() {
            "off" => (DenoiserBackend::Off, "off"),
            "gtcrn" => (DenoiserBackend::GtcrnNative, "gtcrn"),
            "ulunas" => (DenoiserBackend::UlUnas16k, "ulunas"),
            "fastenhancer-t48k" | "fastenhancer_t" => {
                (DenoiserBackend::FastEnhancerT48k, "fastenhancer-t48k")
            }
            "fastenhancer-b16k" | "fastenhancer_b16" => {
                (DenoiserBackend::FastEnhancerB16k, "fastenhancer-b16k")
            }
            "fastenhancer-b48k" | "fastenhancer_b48" => {
                (DenoiserBackend::FastEnhancerB48k, "fastenhancer-b48k")
            }
            "dfn3" | "dfn3_ll" => (DenoiserBackend::Dfn3Native, "dfn3"),
            _ => return Err(Error::Invalid("unsupported native denoiser".into())),
        })
    }
}

#[derive(Serialize)]
struct Status {
    recording: bool,
    paused: bool,
    elapsed_ms: u64,
    doa_deg: f32,
    doa_conf: f32,
    db_fs: f32,
    marks: u32,
    session_dir: String,
    sample_rate: u32,
    denoiser: &'static str,
}
impl Status {
    fn write(&mut self, path: &Path, session: &Session) -> Result<()> {
        self.elapsed_ms = session.offset_ms();
        self.marks = session.metadata().marks.len() as u32;
        storage::atomic_json(path, self)
    }
}

struct OdasChild(Child);
impl Drop for OdasChild {
    fn drop(&mut self) {
        // The TCP descriptors close before the child is reaped. Only our child
        // is killed; no process-group/pkill or externally owned ODAS is touched.
        if self.0.try_wait().is_ok_and(|status| status.is_none()) {
            let _ = self.0.kill();
        }
        let _ = self.0.wait();
    }
}
fn odas(rate: u32, directory: &Path) -> Result<(OdasChild, Box<dyn SpatialFrontend>)> {
    let mut text = FACTORY_CONFIG.replace(
        "fS = 48000; hopSize = 480",
        &format!("fS = {rate}; hopSize = {}", rate / 100),
    );
    let mut config = OdasConfig::parse(&text)?;
    let original = config.clone();
    let listeners = OdasListeners::bind_ephemeral(&mut config)?;
    for (old, address) in [
        (original.raw_socket.port(), config.raw_socket),
        (original.tracked_socket.port(), config.tracked_socket),
        (original.separated_socket.port(), config.separated_socket),
    ] {
        text = text.replace(
            &format!("port = {old};"),
            &format!("port = {};", address.port()),
        );
    }
    let path = directory.join("odas.cfg");
    fs::write(&path, text)?;
    let binary = Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Prefix, "bin/odaslive"));
    let mut command = Command::new(if binary.is_file() {
        binary.as_os_str()
    } else {
        std::ffi::OsStr::new("odaslive")
    });
    command
        .arg("-c")
        .arg(&path)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::inherit());
    // SAFETY: after fork, only async-signal-safe libc mask operations are used.
    // ODAS must not inherit our blocked SIGTERM/SIGINT control mask.
    unsafe {
        command.pre_exec(|| {
            let mut mask: libc::sigset_t = std::mem::zeroed();
            libc::sigemptyset(&mut mask);
            let code = libc::pthread_sigmask(libc::SIG_SETMASK, &mask, std::ptr::null_mut());
            if code == 0 {
                Ok(())
            } else {
                Err(io::Error::from_raw_os_error(code))
            }
        });
    }
    let child = OdasChild(command.spawn()?);
    let frontend = listeners.accept(Duration::from_secs(3))?;
    Ok((child, Box::new(frontend)))
}

fn battery() -> Option<u8> {
    fs::read_dir("/sys/class/power_supply")
        .ok()?
        .filter_map(|entry| entry.ok())
        .find_map(|entry| {
            let path = entry.path();
            if fs::read_to_string(path.join("type")).ok()?.trim() != "Battery" {
                return None;
            }
            fs::read_to_string(path.join("capacity"))
                .ok()?
                .trim()
                .parse::<u8>()
                .ok()
                .filter(|&value| value <= 100)
        })
}
fn environment() -> Environment {
    let link = wifi_link();
    let ssid = link
        .as_ref()
        .and_then(|text| {
            text.lines()
                .find_map(|line| line.trim_start().strip_prefix("SSID: "))
        })
        .map(str::to_owned);
    let bssid = link
        .as_ref()
        .and_then(|text| {
            text.lines().find_map(|line| {
                line.strip_prefix("Connected to ")?
                    .split_whitespace()
                    .next()
            })
        })
        .map(str::to_owned);
    Environment {
        battery_start_pct: battery(),
        wifi_ssid: ssid,
        wifi_bssid: bssid,
        ..Environment::default()
    }
}
fn wifi_link() -> Option<String> {
    // Same wlan0/iw contract as system-server, only at session start, bounded
    // to 500ms. No blocking child process is launched in the audio loop.
    let mut child = Command::new("iw")
        .args(["dev", "wlan0", "link"])
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .ok()?;
    let deadline = Instant::now() + Duration::from_millis(500);
    loop {
        match child.try_wait() {
            Ok(Some(exit)) if exit.success() => {
                return child
                    .wait_with_output()
                    .ok()
                    .and_then(|output| String::from_utf8(output.stdout).ok());
            }
            Ok(Some(_)) => return None,
            Ok(None) if Instant::now() < deadline => std::thread::sleep(Duration::from_millis(5)),
            _ => {
                let _ = child.kill();
                let _ = child.wait();
                return None;
            }
        }
    }
}

/// Deterministic delayed far-field voice-like source, physical 6+2 channel order.
fn mock_block(samples: &mut [i32], first: u64, rate: u32) {
    let positions = crate::array_dsp::centered_pdm_mm();
    let angle = 65.0_f64.to_radians();
    for (index, frame) in samples.chunks_exact_mut(8).enumerate() {
        for (channel, sample) in frame.iter_mut().enumerate() {
            let delay = if channel < 6 {
                (f64::from(positions[channel][0]) * angle.cos()
                    + f64::from(positions[channel][1]) * angle.sin())
                    / 343_000.0
            } else {
                0.0
            };
            let time = (first + index as u64) as f64 / f64::from(rate) + delay;
            let signal = [311.0, 719.0, 1253.0, 2081.0]
                .iter()
                .map(|hz| (std::f64::consts::TAU * hz * time).sin())
                .sum::<f64>()
                * 0.025;
            let pad = if channel >= 6 {
                10.0_f64.powf(-18.06 / 20.0)
            } else {
                1.0
            };
            *sample = (signal * pad * 8_388_608.0).round() as i32;
        }
    }
}

/// Run until EOF/mock deadline or a clean stop signal; recording errors finalize
/// whatever is still committable and publish `recording:false` before returning.
pub fn run(args: Arguments) -> Result<()> {
    run_controlled(args, Control::Signals(Signals::new()?))
}

/// Embedded controls never alter the resident process's signal mask.
pub fn run_embedded(args: Arguments, commands: std::sync::mpsc::Receiver<e1_core::ipc::RecorderAction>) -> Result<()> {
    run_controlled(args, Control::Channel(commands))
}

enum Control {
    Signals(Signals),
    Channel(std::sync::mpsc::Receiver<e1_core::ipc::RecorderAction>),
}
impl Control {
    fn next(&self) -> io::Result<Option<i32>> {
        use e1_core::ipc::RecorderAction;
        match self {
            Self::Signals(signals) => signals.next(),
            Self::Channel(commands) => Ok(match commands.try_recv() {
                Ok(RecorderAction::Pause) => Some(libc::SIGUSR1),
                Ok(RecorderAction::Mark) => Some(libc::SIGUSR2),
                Ok(RecorderAction::Stop) | Err(std::sync::mpsc::TryRecvError::Disconnected) => Some(libc::SIGTERM),
                Ok(RecorderAction::Start) | Err(std::sync::mpsc::TryRecvError::Empty) => None,
            }),
        }
    }
    fn wait(&self, millis: i32) -> io::Result<()> {
        match self {
            Self::Signals(signals) => signals.wait(millis),
            Self::Channel(_) => {
                std::thread::sleep(Duration::from_millis(millis as u64));
                Ok(())
            }
        }
    }
}

fn run_controlled(args: Arguments, signals: Control) -> Result<()> {
    let config = RecorderConfig::load(&args.config)?;
    let policy = config.policy()?;
    let (backend, name) = config.backend()?;
    let status_parent = args
        .status
        .parent()
        .filter(|path| !path.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    fs::create_dir_all(status_parent)?;
    let mut status = Status {
        recording: false,
        paused: false,
        elapsed_ms: 0,
        doa_deg: 0.0,
        doa_conf: 0.0,
        db_fs: -120.0,
        marks: 0,
        session_dir: String::new(),
        sample_rate: config.sample_rate,
        denoiser: name,
    };
    storage::atomic_json(&args.status, &status)?;
    let filter = resample::load(backend, config.sample_rate, &args.models_dir)?;
    let dsp_config = ArrayDspConfig {
        sample_rate_hz: config.sample_rate,
        denoiser_backend: backend,
        ..ArrayDspConfig::default()
    };
    let mut capture = if args.mock_secs.is_some() {
        None
    } else {
        let device = if args.alsa_device.is_empty() {
            e1_core::capture_device().map_err(|error| Error::Invalid(error.to_string()))?
        } else {
            args.alsa_device.clone()
        };
        Some(pcm::Capture::open(&device, config.sample_rate)?)
    };
    let mut session = Session::create_recorder(
        &args.output_dir,
        SessionOptions {
            mode: RecordingMode::Standard,
            config: MinimalRecConfig {
                sample_rate_hz: config.sample_rate,
                save_policy: policy,
                flac_level: 0,
                dsp_mode: DspMode::Auto,
                denoiser_backend: backend,
                // Bound the finalization/checksum work on the Cortex-A35.
                segment_secs: 60,
            },
            processed_channels: 1,
            environment: environment(),
        },
    )?;
    status.session_dir = session.directory().to_string_lossy().into_owned();
    let mut child = None;
    let initialization = (|| {
        let spatial: Box<dyn SpatialFrontend> = if args.mock_secs.is_some() {
            Box::new(DelayAndSumFrontend::new(dsp_config.clone())?)
        } else {
            let (owned, spatial) = odas(config.sample_rate, session.directory())?;
            child = Some(owned);
            spatial
        };
        ArrayDsp::with_backends(dsp_config, spatial, filter)
    })();
    let result = match initialization {
        Ok(mut dsp) => (|| {
            if let Some(capture) = &capture {
                capture.start()?;
            }
            status.recording = true;
            status.write(&args.status, &session)?;
            record(
                &args,
                &signals,
                &mut capture,
                &mut child,
                &mut dsp,
                &mut session,
                &mut status,
                policy,
            )
        })(),
        Err(error) => Err(error),
    };
    // A stop during bounded ODAS startup is a clean cancellation too.
    let mut cancelled = false;
    if let Some(signal) = signals.next()? {
        cancelled = matches!(signal, libc::SIGTERM | libc::SIGINT);
    }
    let finalize = if session.metadata().timestamps.ended_utc.is_some() {
        Ok(())
    } else {
        session.stop(battery())
    };
    status.recording = false;
    status.paused = false;
    let publish = status.write(&args.status, &session);
    drop(capture);
    drop(child);
    finalize?;
    publish?;
    if cancelled {
        Ok(())
    } else {
        result
    }
}

fn record(
    args: &Arguments,
    signals: &Control,
    capture: &mut Option<pcm::Capture>,
    child: &mut Option<OdasChild>,
    dsp: &mut ArrayDsp,
    session: &mut Session,
    status: &mut Status,
    policy: SavePolicy,
) -> Result<()> {
    let rate = status.sample_rate;
    let frames = rate as usize / 100;
    let mut raw = vec![0; frames * 8];
    let mut mono = vec![0; frames];
    let mut filled = 0;
    let mut input_frames = 0u64;
    let started = Instant::now();
    let mut status_at = started;
    let mut mock_at = started;
    let mock_limit = args
        .mock_secs
        .map(|seconds| (f64::from(seconds) * f64::from(rate)).round() as u64);
    loop {
        while let Some(signal) = signals.next()? {
            let now = Utc::now();
            match signal {
                libc::SIGTERM | libc::SIGINT => {
                    if filled > 0 && !status.paused {
                        raw[filled * 8..].fill(0);
                        process_block(dsp, session, status, policy, &raw, &mut mono, filled)?;
                    }
                    session.stop_at(now, battery())?;
                    return Ok(());
                }
                libc::SIGUSR1 => {
                    if filled > 0 && !status.paused {
                        raw[filled * 8..].fill(0);
                        process_block(dsp, session, status, policy, &raw, &mut mono, filled)?;
                    }
                    filled = 0;
                    if status.paused {
                        session.resume_at(now)?;
                    } else {
                        session.pause_at(now)?;
                    }
                    status.paused = !status.paused;
                    status.write(&args.status, session)?;
                }
                libc::SIGUSR2 => {
                    session.mark_at(now, Some(status.doa_deg), Some(status.doa_conf), None)?;
                    status.write(&args.status, session)?;
                }
                _ => {}
            }
        }
        let now = Instant::now();
        if mock_limit.is_some_and(|frames| input_frames >= frames) {
            break;
        }
        if now.duration_since(status_at) >= Duration::from_millis(100) {
            status.write(&args.status, session)?;
            status_at = now;
        }
        if let Some(child) = child {
            if let Some(exit) = child.0.try_wait()? {
                return Err(Error::Denoiser(format!("odaslive exited: {exit}")));
            }
        }
        if args.mock_secs.is_some() {
            if now < mock_at {
                signals.wait((mock_at - now).as_millis().clamp(1, 10) as i32)?;
                continue;
            }
            mock_block(&mut raw, input_frames, rate);
            let count = mock_limit.map_or(frames, |limit| {
                (limit - input_frames).min(frames as u64) as usize
            });
            input_frames += count as u64;
            process_block(dsp, session, status, policy, &raw, &mut mono, count)?;
            mock_at += Duration::from_millis(10);
        } else if let Some(capture) = capture {
            let samples = capture.read()?;
            if samples.is_empty() {
                signals.wait(2)?;
                continue;
            }
            for sample_frame in samples.chunks_exact(8) {
                raw[filled * 8..(filled + 1) * 8].copy_from_slice(sample_frame);
                filled += 1;
                if filled == frames {
                    process_block(dsp, session, status, policy, &raw, &mut mono, frames)?;
                    filled = 0;
                }
            }
        }
    }
    // Preserve a final sub-10ms native capture tail without archiving padding.
    if filled > 0 && !status.paused {
        raw[filled * 8..].fill(0);
        process_block(dsp, session, status, policy, &raw, &mut mono, filled)?;
    }
    Ok(())
}

fn process_block(
    dsp: &mut ArrayDsp,
    session: &mut Session,
    status: &mut Status,
    policy: SavePolicy,
    raw: &[i32],
    mono: &mut [i32],
    frames: usize,
) -> Result<()> {
    if let Some(telemetry) = dsp.process_into(raw, mono)? {
        status.doa_deg = telemetry.doa_deg;
        status.doa_conf = telemetry.doa_conf;
        status.db_fs = telemetry.db_fs;
    }
    // Continue servicing ODAS while paused, but never archive the paused audio.
    if !status.paused {
        session.write_audio(
            policy.processed().then_some(&mono[..frames]),
            policy.raw().then_some(&raw[..frames * 8]),
        )?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn ui_backend_aliases_select_native_models() {
        for (alias, canonical) in [
            ("fastenhancer_t", "fastenhancer-t48k"),
            ("fastenhancer_b16", "fastenhancer-b16k"),
            ("fastenhancer_b48", "fastenhancer-b48k"),
            ("dfn3_ll", "dfn3"),
        ] {
            assert_eq!(
                RecorderConfig {
                    denoiser: alias.into(),
                    ..RecorderConfig::default()
                }
                .backend()
                .unwrap()
                .1,
                canonical
            );
        }
    }
}
