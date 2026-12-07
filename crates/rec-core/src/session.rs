//! One durable folder/schema for Standard and Minimal Mode.
//!
//! Timeline offsets count captured frames, not wall time, and therefore exclude
//! pauses. Segment commits precede JSON commits. Recovery adopts finalized orphan
//! files from the rename→JSON crash window and reports uncommitted `.partial` files.

use std::fs::{self, File};
use std::io::Read;
use std::path::{Path, PathBuf};

use chrono::{DateTime, SecondsFormat, Utc};
use serde::{Deserialize, Serialize};

use crate::config::{DspMode, MinimalRecConfig, SavePolicy};
use crate::flac_writer::{
    inspect_streaminfo, validate_pcm, FlacFormat, SegmentInfo, SegmentedFlacWriter,
};
use crate::{storage, Error, Result};

/// Shared device recording root.
pub fn recordings_root_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::State, "recordings") }

/// Session origin, without changing its storage format.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum RecordingMode {
    /// Normal graphical recorder.
    Standard,
    /// Low-power recorder.
    Minimal,
}

/// Optional externally supplied location, including future BLE-phone GPS.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Location {
    /// Latitude in degrees.
    pub lat: f64,
    /// Longitude in degrees.
    pub lon: f64,
    /// Horizontal accuracy in metres.
    pub accuracy_m: f64,
    /// Provider, e.g. ble_phone.
    pub source: String,
    /// ISO-8601 UTC capture time.
    pub captured_utc: String,
}

/// Environmental metadata; unknown values remain null rather than fabricated.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize, Default)]
pub struct Environment {
    /// Initial battery state.
    pub battery_start_pct: Option<u8>,
    /// Final battery state.
    pub battery_end_pct: Option<u8>,
    /// Connected Wi-Fi name.
    pub wifi_ssid: Option<String>,
    /// Connected access point MAC.
    pub wifi_bssid: Option<String>,
    /// Optional position.
    pub location: Option<Location>,
}

impl Environment {
    fn validate(&self) -> Result<()> {
        if self.battery_start_pct.is_some_and(|pct| pct > 100)
            || self.battery_end_pct.is_some_and(|pct| pct > 100)
        {
            return Err(Error::Invalid("battery percentage must be 0..=100".into()));
        }
        if let Some(location) = &self.location {
            if !location.lat.is_finite()
                || !(-90.0..=90.0).contains(&location.lat)
                || !location.lon.is_finite()
                || !(-180.0..=180.0).contains(&location.lon)
                || !location.accuracy_m.is_finite()
                || location.accuracy_m < 0.0
            {
                return Err(Error::Invalid(
                    "invalid location coordinates/accuracy".into(),
                ));
            }
            chrono::DateTime::parse_from_rfc3339(&location.captured_utc)
                .map_err(|_| Error::Invalid("location captured_utc must be ISO-8601".into()))?;
        }
        Ok(())
    }
}

/// Creation settings, shared across both modes.
#[derive(Debug, Clone)]
pub struct SessionOptions {
    /// Standard or Minimal.
    pub mode: RecordingMode,
    /// Durable recorder format and scene policy.
    pub config: MinimalRecConfig,
    /// One mono or two stereo processed channels.
    pub processed_channels: u8,
    /// Initial environment.
    pub environment: Environment,
}

impl Default for SessionOptions {
    fn default() -> Self {
        Self {
            mode: RecordingMode::Standard,
            config: MinimalRecConfig::default(),
            processed_channels: 1,
            environment: Environment::default(),
        }
    }
}

/// Absolute start/end and active audio duration.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Timestamps {
    /// ISO-8601 UTC creation time.
    pub started_utc: String,
    /// ISO-8601 UTC stop time; null for interrupted/running sessions.
    pub ended_utc: Option<String>,
    /// Accepted audio duration, excluding pauses.
    pub duration_ms: u64,
}

/// Lifecycle/rotation event type.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum EventKind {
    /// Capture starts.
    Start,
    /// Capture pauses.
    Pause,
    /// Capture resumes.
    Resume,
    /// One or both streams committed a segment.
    SegmentRoll,
    /// Capture stops.
    Stop,
}

/// Ordered event with absolute and audio-relative time.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SessionEvent {
    /// Event type.
    pub kind: EventKind,
    /// ISO-8601 UTC timestamp.
    pub utc: String,
    /// Active recording timeline.
    pub offset_ms: u64,
}

/// User MARK with contemporaneous direction telemetry.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Mark {
    /// One-based marker index.
    pub index: u32,
    /// ISO-8601 UTC timestamp.
    pub utc: String,
    /// Active recording timeline.
    pub offset_ms: u64,
    /// Direction in degrees, null when unavailable.
    pub doa_deg: Option<f32>,
    /// Confidence 0..=1, null when unavailable.
    pub doa_conf: Option<f32>,
    /// Optional user label.
    pub label: Option<String>,
}

/// Independent stream segment inventories.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, Default)]
pub struct Segments {
    /// Mono/stereo frontend files.
    pub processed: Vec<SegmentInfo>,
    /// Native, uncalibrated eight-channel capture files.
    pub raw_8ch: Vec<SegmentInfo>,
}

/// Complete version-1 session.json.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct SessionMetadata {
    /// Schema version, currently 1.
    pub schema_version: u32,
    /// Random session identifier.
    pub session_id: String,
    /// Session origin.
    pub mode: RecordingMode,
    /// Enabled streams.
    pub save_policy: SavePolicy,
    /// Shared input/output rate.
    pub sample_rate_hz: u32,
    /// Always 24.
    pub bits_per_sample: u8,
    /// Compression level.
    pub flac_level: u8,
    /// Scene policy.
    pub dsp_mode: DspMode,
    /// Wall-clock times and audio duration.
    pub timestamps: Timestamps,
    /// Ordered capture events.
    pub events: Vec<SessionEvent>,
    /// User bookmarks.
    pub marks: Vec<Mark>,
    /// Committed segment inventories.
    pub segments: Segments,
    /// Environmental context.
    pub environment: Environment,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum State {
    Recording,
    Paused,
    Stopped,
    Failed,
}

/// Owned recorder session; capture/device/UI policy stays with the caller.
pub struct Session {
    directory: PathBuf,
    metadata: SessionMetadata,
    processed: Option<SegmentedFlacWriter>,
    raw: Option<SegmentedFlacWriter>,
    processed_channels: usize,
    frames: u64,
    checkpoint_frames: u64,
    state: State,
}

impl Session {
    /// Create `<YYYYMMDD_HHMMSS>_<id>/session.json` with durable start metadata.
    pub fn create(root: impl AsRef<Path>, options: SessionOptions) -> Result<Self> {
        Self::create_inner(root.as_ref(), options, false)
    }

    /// Recorder CLI layout: `<YYYYMMDD_HHMMSS>/` and `denoised_NNNN.flac`.
    /// A simultaneous same-second session is rejected rather than overwritten.
    pub fn create_recorder(root: impl AsRef<Path>, options: SessionOptions) -> Result<Self> {
        Self::create_inner(root.as_ref(), options, true)
    }

    fn create_inner(root: &Path, options: SessionOptions, recorder: bool) -> Result<Self> {
        options.config.validate()?;
        options.environment.validate()?;
        if !matches!(options.processed_channels, 1 | 2) {
            return Err(Error::Invalid("processed_channels must be 1 or 2".into()));
        }
        fs::create_dir_all(root)?;
        let mut random = [0_u8; 8];
        File::open("/dev/urandom")?.read_exact(&mut random)?;
        let session_id = format!("{:016x}", u64::from_ne_bytes(random));
        let now = Utc::now();
        let started_utc = now.to_rfc3339_opts(SecondsFormat::Millis, true);
        let directory = root.join(if recorder {
            now.format("%Y%m%d_%H%M%S").to_string()
        } else {
            format!("{}_{}", now.format("%Y%m%d_%H%M%S"), session_id)
        });
        fs::create_dir(&directory)?;
        storage::sync_dir(root)?;
        let format = FlacFormat {
            channels: options.processed_channels,
            sample_rate_hz: options.config.sample_rate_hz,
            compression_level: options.config.flac_level,
        };
        let processed = if options.config.save_policy.processed() {
            Some(SegmentedFlacWriter::with_prefix(
                &directory,
                format,
                options.config.segment_secs,
                if recorder { "denoised" } else { "seg" },
                false,
            )?)
        } else {
            None
        };
        let raw = if options.config.save_policy.raw() {
            Some(SegmentedFlacWriter::new(
                &directory,
                FlacFormat {
                    channels: 8,
                    ..format
                },
                options.config.segment_secs,
                true,
            )?)
        } else {
            None
        };
        let metadata = SessionMetadata {
            schema_version: 1,
            session_id,
            mode: options.mode,
            save_policy: options.config.save_policy,
            sample_rate_hz: options.config.sample_rate_hz,
            bits_per_sample: 24,
            flac_level: options.config.flac_level,
            dsp_mode: options.config.dsp_mode,
            timestamps: Timestamps {
                started_utc: started_utc.clone(),
                ended_utc: None,
                duration_ms: 0,
            },
            events: vec![SessionEvent {
                kind: EventKind::Start,
                utc: started_utc,
                offset_ms: 0,
            }],
            marks: Vec::new(),
            segments: Segments::default(),
            environment: options.environment,
        };
        storage::atomic_json(&directory.join("session.json"), &metadata)?;
        Ok(Self {
            directory,
            metadata,
            processed,
            raw,
            processed_channels: options.processed_channels.into(),
            frames: 0,
            checkpoint_frames: 0,
            state: State::Recording,
        })
    }

    /// Create under the shared device recording root.
    pub fn create_default(options: SessionOptions) -> Result<Self> {
        Self::create(recordings_root_path(), options)
    }

    /// Session folder path.
    pub fn directory(&self) -> &Path {
        &self.directory
    }

    /// Current in-memory metadata.
    pub fn metadata(&self) -> &SessionMetadata {
        &self.metadata
    }

    /// Active audio offset, never advanced by pause duration.
    pub fn offset_ms(&self) -> u64 {
        self.frames * 1000 / u64::from(self.metadata.sample_rate_hz)
    }

    fn event(&mut self, kind: EventKind) {
        self.event_at(kind, Utc::now());
    }

    fn event_at(&mut self, kind: EventKind, now: DateTime<Utc>) {
        self.metadata.events.push(SessionEvent {
            kind,
            utc: now.to_rfc3339_opts(SecondsFormat::Nanos, true),
            offset_ms: self.offset_ms(),
        });
    }

    /// Persist metadata periodically (also automatic every second of audio).
    pub fn checkpoint(&mut self) -> Result<()> {
        if self.state == State::Failed {
            return Err(Error::State("session failed; recover from disk"));
        }
        self.metadata.timestamps.duration_ms = self.offset_ms();
        if let Err(error) =
            storage::atomic_json(&self.directory.join("session.json"), &self.metadata)
        {
            self.state = State::Failed;
            return Err(error);
        }
        self.checkpoint_frames = self.frames;
        Ok(())
    }

    /// Accept synchronized enabled streams; disabled streams must be `None`.
    ///
    /// Raw input must be native PCM, before calibration. Dual inputs must have
    /// identical frame counts. Invalid buffers are rejected before either write.
    pub fn write_audio(
        &mut self,
        processed: Option<&[i32]>,
        raw_8ch: Option<&[i32]>,
    ) -> Result<()> {
        if self.state != State::Recording {
            return Err(Error::State("session is not recording"));
        }
        if processed.is_some() != self.processed.is_some()
            || raw_8ch.is_some() != self.raw.is_some()
        {
            return Err(Error::Invalid(
                "audio streams do not match save_policy".into(),
            ));
        }
        if let Some(samples) = processed {
            validate_pcm(samples, self.processed_channels)?;
        }
        if let Some(samples) = raw_8ch {
            validate_pcm(samples, 8)?;
        }
        let count = processed.map_or_else(
            || raw_8ch.map_or(0, |s| s.len() / 8),
            |s| s.len() / self.processed_channels,
        );
        if raw_8ch.is_some_and(|s| s.len() / 8 != count) {
            return Err(Error::Invalid(
                "dual streams have different frame counts".into(),
            ));
        }
        let result = self.write_validated(processed, raw_8ch, count);
        if result.is_err() {
            self.state = State::Failed;
        }
        result
    }

    fn write_validated(
        &mut self,
        processed: Option<&[i32]>,
        raw: Option<&[i32]>,
        count: usize,
    ) -> Result<()> {
        let mut offset = 0;
        while offset < count {
            let until_roll = self
                .processed
                .as_ref()
                .or(self.raw.as_ref())
                .map_or(count as u64, SegmentedFlacWriter::frames_until_roll);
            let until_checkpoint =
                u64::from(self.metadata.sample_rate_hz) - (self.frames - self.checkpoint_frames);
            let frames = (count - offset)
                .min(until_roll as usize)
                .min(until_checkpoint as usize);
            let mut rolled = false;
            if let (Some(writer), Some(samples)) = (&mut self.raw, raw) {
                let committed =
                    writer.write_interleaved(&samples[offset * 8..(offset + frames) * 8])?;
                rolled |= !committed.is_empty();
                self.metadata.segments.raw_8ch.extend(committed);
            }
            if let (Some(writer), Some(samples)) = (&mut self.processed, processed) {
                let channels = self.processed_channels;
                let committed = writer
                    .write_interleaved(&samples[offset * channels..(offset + frames) * channels])?;
                rolled |= !committed.is_empty();
                self.metadata.segments.processed.extend(committed);
            }
            self.frames += frames as u64;
            offset += frames;
            if rolled {
                self.event(EventKind::SegmentRoll);
            }
            if rolled
                || self.frames - self.checkpoint_frames >= u64::from(self.metadata.sample_rate_hz)
            {
                self.checkpoint()?;
            }
        }
        Ok(())
    }

    fn finish_segments(&mut self) -> Result<()> {
        let result = (|| {
            let mut rolled = false;
            if let Some(writer) = &mut self.raw {
                if let Some(info) = writer.finish_segment()? {
                    self.metadata.segments.raw_8ch.push(info);
                    rolled = true;
                }
            }
            if let Some(writer) = &mut self.processed {
                if let Some(info) = writer.finish_segment()? {
                    self.metadata.segments.processed.push(info);
                    rolled = true;
                }
            }
            if rolled {
                self.event(EventKind::SegmentRoll);
            }
            Ok(())
        })();
        if result.is_err() {
            self.state = State::Failed;
        }
        result
    }

    /// Commit the active tail and pause; further writes are rejected.
    pub fn pause(&mut self) -> Result<()> {
        self.pause_at(Utc::now())
    }

    /// Pause at the control event's observation time, before encoder finalization.
    pub fn pause_at(&mut self, now: DateTime<Utc>) -> Result<()> {
        if self.state != State::Recording {
            return Err(Error::State("pause requires recording state"));
        }
        self.finish_segments()?;
        self.state = State::Paused;
        self.event_at(EventKind::Pause, now);
        self.checkpoint()
    }

    /// Resume with a new segment at the same audio timeline offset.
    pub fn resume(&mut self) -> Result<()> {
        self.resume_at(Utc::now())
    }

    /// Resume at the control event's observation time.
    pub fn resume_at(&mut self, now: DateTime<Utc>) -> Result<()> {
        if self.state != State::Paused {
            return Err(Error::State("resume requires paused state"));
        }
        self.state = State::Recording;
        self.event_at(EventKind::Resume, now);
        self.checkpoint()
    }

    /// Durably append a MARK while recording or paused.
    pub fn mark(
        &mut self,
        doa_deg: Option<f32>,
        doa_conf: Option<f32>,
        label: Option<String>,
    ) -> Result<Mark> {
        self.mark_at(Utc::now(), doa_deg, doa_conf, label)
    }

    /// MARK at the signal's observation time and current active-audio offset.
    pub fn mark_at(
        &mut self,
        now: DateTime<Utc>,
        doa_deg: Option<f32>,
        doa_conf: Option<f32>,
        label: Option<String>,
    ) -> Result<Mark> {
        if !matches!(self.state, State::Recording | State::Paused) {
            return Err(Error::State("mark requires recording or paused state"));
        }
        if doa_deg.is_some_and(|v| !v.is_finite() || !(0.0..360.0).contains(&v))
            || doa_conf.is_some_and(|v| !v.is_finite() || !(0.0..=1.0).contains(&v))
        {
            return Err(Error::Invalid("invalid MARK direction/confidence".into()));
        }
        let mark = Mark {
            index: self.metadata.marks.len() as u32 + 1,
            utc: now.to_rfc3339_opts(SecondsFormat::Nanos, true),
            offset_ms: self.offset_ms(),
            doa_deg,
            doa_conf,
            label,
        };
        self.metadata.marks.push(mark.clone());
        self.checkpoint()?;
        Ok(mark)
    }

    /// Finalize enabled streams and persist stop time/battery.
    pub fn stop(&mut self, battery_end_pct: Option<u8>) -> Result<()> {
        self.stop_at(Utc::now(), battery_end_pct)
    }

    /// Finalize using the stop signal's observation time.
    pub fn stop_at(&mut self, now: DateTime<Utc>, battery_end_pct: Option<u8>) -> Result<()> {
        if !matches!(self.state, State::Recording | State::Paused) {
            return Err(Error::State("stop requires recording or paused state"));
        }
        if battery_end_pct.is_some_and(|v| v > 100) {
            return Err(Error::Invalid("battery percentage must be 0..=100".into()));
        }
        self.finish_segments()?;
        self.event_at(EventKind::Stop, now);
        self.metadata.timestamps.ended_utc =
            self.metadata.events.last().map(|event| event.utc.clone());
        self.metadata.environment.battery_end_pct = battery_end_pct;
        self.state = State::Stopped;
        self.checkpoint()
    }

    /// Load/check committed segments and adopt valid finalized orphan segments.
    ///
    /// Call only after the recorder has stopped/crashed, never concurrently with
    /// a live session. Incomplete files are preserved and reported, not promoted.
    pub fn recover(directory: impl AsRef<Path>) -> Result<RecoveryReport> {
        let directory = directory.as_ref();
        let mut metadata: SessionMetadata =
            serde_json::from_slice(&fs::read(directory.join("session.json"))?)?;
        if metadata.schema_version != 1 || metadata.bits_per_sample != 24 {
            return Err(Error::Corrupt(
                "unsupported session schema or bit depth".into(),
            ));
        }
        MinimalRecConfig {
            sample_rate_hz: metadata.sample_rate_hz,
            save_policy: metadata.save_policy,
            flac_level: metadata.flac_level,
            dsp_mode: metadata.dsp_mode,
            segment_secs: 1,
            ..MinimalRecConfig::default()
        }
        .validate()?;
        let checkpoint_offset_ms = metadata.timestamps.duration_ms;
        let mut adopted_files = Vec::new();
        let processed_prefix = if metadata
            .segments
            .processed
            .first()
            .is_some_and(|segment| segment.file.starts_with("denoised_"))
            || fs::read_dir(directory)?.any(|entry| {
                entry
                    .is_ok_and(|entry| entry.file_name().to_string_lossy().starts_with("denoised_"))
            }) {
            "denoised"
        } else {
            "seg"
        };
        let processed_duration = recover_stream(
            directory,
            processed_prefix,
            &mut metadata.segments.processed,
            metadata.sample_rate_hz,
            false,
            metadata.save_policy.processed(),
            &mut adopted_files,
        )?;
        let raw_duration = recover_stream(
            directory,
            "raw",
            &mut metadata.segments.raw_8ch,
            metadata.sample_rate_hz,
            true,
            metadata.save_policy.raw(),
            &mut adopted_files,
        )?;
        let durable_duration_ms = processed_duration.max(raw_duration);
        metadata.timestamps.duration_ms = metadata.timestamps.duration_ms.max(durable_duration_ms);
        let mut incomplete_files = Vec::new();
        for entry in fs::read_dir(directory)? {
            let name = entry?.file_name().to_string_lossy().into_owned();
            if name.ends_with(".flac.partial") {
                incomplete_files.push(name);
            }
        }
        incomplete_files.sort();
        if !adopted_files.is_empty() {
            storage::atomic_json(&directory.join("session.json"), &metadata)?;
        }
        Ok(RecoveryReport {
            metadata,
            adopted_files,
            incomplete_files,
            checkpoint_offset_ms,
            durable_duration_ms,
        })
    }
}

/// Recovery preserves original events/MARKs and distinguishes accepted vs durable audio.
#[derive(Debug)]
pub struct RecoveryReport {
    /// Reconciled segment inventory.
    pub metadata: SessionMetadata,
    /// Finalized files recovered from the rename→JSON crash window.
    pub adopted_files: Vec<String>,
    /// Uncommitted tails; never treated as complete segments.
    pub incomplete_files: Vec<String>,
    /// Last persisted active timeline offset.
    pub checkpoint_offset_ms: u64,
    /// Longest stream's finalized audio duration. Dual streams can differ after a crash.
    pub durable_duration_ms: u64,
}

fn recover_stream(
    directory: &Path,
    prefix: &str,
    segments: &mut Vec<SegmentInfo>,
    rate: u32,
    raw: bool,
    enabled: bool,
    adopted: &mut Vec<String>,
) -> Result<u64> {
    let mut total_frames = 0_u64;
    for (position, segment) in segments.iter().enumerate() {
        let index = position as u32 + 1;
        if segment.index != index || segment.file != format!("{prefix}_{index:04}.flac") {
            return Err(Error::Corrupt("noncanonical segment name/index".into()));
        }
        let path = directory.join(&segment.file);
        let info = inspect_streaminfo(&path)?;
        check_stream(info, rate, raw)?;
        let expected_start = total_frames * 1000 / u64::from(rate);
        let expected_duration =
            (total_frames + info.total_frames) * 1000 / u64::from(rate) - expected_start;
        if segment.start_offset_ms != expected_start
            || segment.duration_ms != expected_duration
            || fs::metadata(&path)?.len() != segment.bytes
            || storage::sha256_file(&path)? != segment.sha256
        {
            return Err(Error::Corrupt(format!(
                "segment integrity mismatch: {}",
                segment.file
            )));
        }
        total_frames += info.total_frames;
    }
    let mut orphans = Vec::new();
    for entry in fs::read_dir(directory)? {
        let name = entry?.file_name().to_string_lossy().into_owned();
        if let Some(index) = name
            .strip_prefix(&format!("{prefix}_"))
            .and_then(|name| name.strip_suffix(".flac"))
            .and_then(|index| index.parse::<u32>().ok())
        {
            if name != format!("{prefix}_{index:04}.flac") {
                return Err(Error::Corrupt(format!(
                    "noncanonical orphan segment: {name}"
                )));
            }
            if index > segments.len() as u32 {
                orphans.push((index, name));
            }
        }
    }
    if !enabled && (!segments.is_empty() || !orphans.is_empty()) {
        return Err(Error::Corrupt("segments exist for disabled stream".into()));
    }
    orphans.sort();
    for (index, name) in orphans {
        if index != segments.len() as u32 + 1 {
            return Err(Error::Corrupt("gap in segment inventory".into()));
        }
        let path = directory.join(&name);
        let info = inspect_streaminfo(&path)?;
        check_stream(info, rate, raw)?;
        let start = total_frames * 1000 / u64::from(rate);
        let end = (total_frames + info.total_frames) * 1000 / u64::from(rate);
        segments.push(SegmentInfo {
            file: name.clone(),
            index,
            start_offset_ms: start,
            duration_ms: end - start,
            bytes: fs::metadata(&path)?.len(),
            sha256: storage::sha256_file(&path)?,
        });
        total_frames += info.total_frames;
        adopted.push(name);
    }
    Ok(total_frames * 1000 / u64::from(rate))
}

fn check_stream(info: crate::flac_writer::StreamInfo, rate: u32, raw: bool) -> Result<()> {
    if info.sample_rate_hz != rate
        || info.bits_per_sample != 24
        || info.total_frames == 0
        || (raw && info.channels != 8)
        || (!raw && !matches!(info.channels, 1 | 2))
    {
        return Err(Error::Corrupt(
            "segment format/total frames mismatch".into(),
        ));
    }
    Ok(())
}
