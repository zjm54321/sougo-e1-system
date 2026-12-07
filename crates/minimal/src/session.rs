use anyhow::{Context, Result, ensure};
use chrono::{DateTime, SecondsFormat, Utc};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use e1_core::{
    atomic, optional_text,
    pcm::{CHANNELS, FRAME},
};
use std::fs::{self, File};
use std::io::{self, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

#[derive(Clone, Copy, Debug, Default, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Format {
    #[default]
    Flac,
    Wav,
}

#[derive(Clone, Copy, Deserialize)]
#[serde(default)]
pub struct Settings {
    #[serde(alias = "sample_rate", alias = "default_sample_rate")]
    pub sample_rate_hz: u32,
    pub segment_secs: u32,
    #[serde(alias = "format")]
    pub audio_format: Format,
    pub auto_blank: bool,
    pub auto_blank_ms: u64,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            sample_rate_hz: 96_000,
            segment_secs: 600,
            audio_format: Format::Flac,
            auto_blank: true,
            auto_blank_ms: 3000,
        }
    }
}

impl Settings {
    pub fn load(path: &Path) -> Result<Self> {
        let prefs = match optional_text(path)? {
            Some(text) => serde_json::from_str(&text)?,
            None => Self::default(),
        };
        prefs.validate()?;
        Ok(prefs)
    }

    fn validate(self) -> Result<()> {
        ensure!(
            matches!(self.sample_rate_hz, 16_000 | 48_000 | 96_000),
            "unsupported sample rate"
        );
        ensure!(
            self.segment_secs != 0
                && (self.segment_secs as u64) * (self.sample_rate_hz as u64) * (FRAME as u64)
                    <= u32::MAX as u64 - 44,
            "segment duration outside RIFF/FLAC limits"
        );
        Ok(())
    }
}

fn stamp(t: DateTime<Utc>) -> String {
    t.to_rfc3339_opts(SecondsFormat::Millis, true)
}

#[derive(Serialize)]
struct Segment {
    file: String,
    index: u32,
    start_offset_ms: u64,
    duration_ms: u64,
    bytes: u64,
    sha256: String,
}

const BLOCK: usize = 1024;

struct Chunk {
    file: File,
    path: PathBuf,
    count: u64,
    expected: u64,
    settings: Settings,
    frame_number: u32,
    pcm: Vec<u8>,
    encoded: Vec<u8>,
    sha: Sha256,
}

fn wav_header(rate: u32, frames: u64) -> Vec<u8> {
    let len = (frames * FRAME as u64) as u32;
    let mut h = b"RIFF".to_vec();
    h.extend_from_slice(&(len + 36).to_le_bytes());
    h.extend_from_slice(b"WAVEfmt \x10\0\0\0\x01\0");
    h.extend_from_slice(&(CHANNELS as u16).to_le_bytes());
    h.extend_from_slice(&rate.to_le_bytes());
    h.extend_from_slice(&(rate * FRAME as u32).to_le_bytes());
    h.extend_from_slice(&(FRAME as u16).to_le_bytes());
    h.extend_from_slice(&24u16.to_le_bytes());
    h.extend_from_slice(b"data");
    h.extend_from_slice(&len.to_le_bytes());
    h
}

fn flac_header(rate: u32, frames: u64) -> Vec<u8> {
    let mut header = b"fLaC\x80\0\0\x22".to_vec(); // one last STREAMINFO block, 34 bytes
    // Fixed 1024-frame blocks; FLAC permits the final block to be shorter.
    header.extend_from_slice(&(BLOCK as u16).to_be_bytes());
    header.extend_from_slice(&(BLOCK as u16).to_be_bytes());
    header.extend_from_slice(&[0; 6]); // min/max encoded block lengths optional
    let packed = ((rate as u64) << 44) | (((CHANNELS - 1) as u64) << 41) | (23 << 36) | frames;
    header.extend_from_slice(&packed.to_be_bytes());
    header.extend_from_slice(&[0; 16]); // optional whole decoded-stream MD5
    header
}

fn flac_number(out: &mut Vec<u8>, n: u32) {
    if n <= 0x7f {
        out.push(n as u8);
        return;
    }
    let bits = u32::BITS - n.leading_zeros();
    let octets = (2..=6).find(|&length| bits <= length * 5 + 1).unwrap_or(6);
    let rest = (octets - 1) * 6;
    out.push((0xffu8 << (8 - octets)) | (n >> rest) as u8);
    for shift in (0..octets - 1).rev() {
        out.push(0x80 | ((n >> (shift * 6)) & 0x3f) as u8);
    }
}

fn crc8(bytes: &[u8]) -> u8 {
    bytes.iter().fold(0, |mut sum, &b| {
        sum ^= b;
        for _ in 0..8 {
            sum = (sum << 1) ^ if sum & 0x80 != 0 { 0x07 } else { 0 };
        }
        sum
    })
}
const fn crc16_table() -> [u16; 256] {
    let mut table = [0; 256];
    let mut i = 0;
    while i < table.len() {
        let mut reg = (i as u16) << 8;
        let mut bit = 0;
        while bit < 8 {
            reg = (reg << 1) ^ if reg & 0x8000 != 0 { 0x8005 } else { 0 };
            bit += 1;
        }
        table[i] = reg;
        i += 1;
    }
    table
}
const CRC16: [u16; 256] = crc16_table();

fn flac_frame(out: &mut Vec<u8>, pcm: &[u8], number: u32) {
    out.clear();
    let n = pcm.len() / FRAME;
    // Fixed block stream, explicit 16-bit block length, STREAMINFO rate,
    // independent 8-channel samples, explicit 24-bit depth.
    out.extend_from_slice(&[0xff, 0xf8, 0x70, 0x7c]);
    flac_number(out, number);
    out.extend_from_slice(&((n - 1) as u16).to_be_bytes());
    out.push(crc8(out));
    // Verbatim subframes are lossless and bounded-cost at 408 MHz.
    for ch in 0..CHANNELS {
        out.push(0x02);
        let at = ch * 3;
        for row in pcm.chunks_exact(FRAME) {
            out.extend_from_slice(&[row[at + 2], row[at + 1], row[at]]);
        }
    }
    let sum = out.iter().fold(0u16, |sum, &b| {
        (sum << 8) ^ CRC16[((sum >> 8) as u8 ^ b) as usize]
    });
    out.extend_from_slice(&sum.to_be_bytes());
}

impl Chunk {
    fn header(&self, frames: u64) -> Vec<u8> {
        match self.settings.audio_format {
            Format::Flac => flac_header(self.settings.sample_rate_hz, frames),
            Format::Wav => wav_header(self.settings.sample_rate_hz, frames),
        }
    }
    fn new(path: PathBuf, settings: Settings, expected: u64) -> Result<Self> {
        let file = File::options()
            .create_new(true)
            .read(true)
            .write(true)
            .open(&path)?;
        let mut chunk = Self {
            file,
            path,
            count: 0,
            expected,
            settings,
            frame_number: 0,
            pcm: Vec::with_capacity(BLOCK * FRAME),
            encoded: Vec::with_capacity(BLOCK * FRAME + 32),
            sha: Sha256::new(),
        };
        let header = chunk.header(expected);
        chunk.file.write_all(&header)?;
        chunk.sha.update(&header);
        Ok(chunk)
    }
    fn write_frame(&mut self) -> Result<()> {
        if self.pcm.is_empty() {
            return Ok(());
        }
        flac_frame(&mut self.encoded, &self.pcm, self.frame_number);
        self.file.write_all(&self.encoded)?;
        self.sha.update(&self.encoded);
        self.frame_number += 1;
        self.pcm.clear();
        Ok(())
    }
    fn append(&mut self, mut data: &[u8]) -> Result<()> {
        let frames = data.len() as u64 / FRAME as u64;
        if self.settings.audio_format == Format::Wav {
            self.file.write_all(data)?;
            self.sha.update(data);
        } else {
            while !data.is_empty() {
                let n = data.len().min(BLOCK * FRAME - self.pcm.len());
                self.pcm.extend_from_slice(&data[..n]);
                data = &data[n..];
                if self.pcm.len() == BLOCK * FRAME {
                    self.write_frame()?;
                }
            }
        }
        self.count += frames;
        Ok(())
    }
    fn finish(mut self, final_path: &Path) -> Result<(u64, String)> {
        self.write_frame()?;
        let bytes = self.file.metadata()?.len();
        let sha = if self.count == self.expected {
            self.sha.finalize()
        } else {
            let header = self.header(self.count);
            self.file.seek(SeekFrom::Start(0))?;
            self.file.write_all(&header)?;
            self.file.seek(SeekFrom::Start(0))?;
            // Only the short final chunk needs rehashing; full rotations hash
            // online so an in-progress recording never rereads gigabytes.
            let mut sha = Sha256::new();
            io::copy(&mut self.file, &mut sha)?;
            sha.finalize()
        };
        self.file.sync_all()?;
        fs::rename(self.path, final_path)?;
        File::open(final_path.parent().context("missing segment directory")?)?.sync_all()?;
        Ok((bytes, hex::encode(sha)))
    }
}

pub struct Session {
    directory: PathBuf,
    settings: Settings,
    started: String,
    ended: Option<String>,
    battery_start: Option<u8>,
    battery_end: Option<u8>,
    frames: u64,
    events: Vec<Value>,
    marks: Vec<Value>,
    segments: Vec<Segment>,
    current: Option<Chunk>,
}

impl Session {
    pub fn start(
        root: &Path,
        prefs: Settings,
        now: DateTime<Utc>,
        battery: Option<u8>,
    ) -> Result<Self> {
        prefs.validate()?;
        let directory = root.join(format!("{}_MIN", now.format("%Y%m%d_%H%M%S")));
        fs::create_dir(&directory)?;
        File::open(root)?.sync_all()?;
        let mut s = Self {
            directory,
            settings: prefs,
            started: stamp(now),
            ended: None,
            battery_start: battery,
            battery_end: None,
            frames: 0,
            events: vec![],
            marks: vec![],
            segments: vec![],
            current: None,
        };
        s.event("start", now)?;
        Ok(s)
    }
    pub fn duration_ms(&self) -> u64 {
        self.millis(self.frames)
    }
    pub fn marks(&self) -> usize {
        self.marks.len()
    }
    fn millis(&self, frames: u64) -> u64 {
        frames * 1000 / u64::from(self.settings.sample_rate_hz)
    }
    fn name(&self) -> String {
        let ext = match self.settings.audio_format {
            Format::Flac => "flac",
            Format::Wav => "wav",
        };
        format!("raw_{:04}.{ext}", self.segments.len() + 1)
    }
    fn metadata(&self) -> Result<()> {
        let value = json!({
            "schema_version": 1, "session_id": "MIN", "mode": "minimal", "save_policy": "raw_8ch_only",
            "sample_rate_hz": self.settings.sample_rate_hz, "bits_per_sample": 24, "flac_level": 0, "dsp_mode": "raw",
            "timestamps": {"started_utc": self.started, "ended_utc": self.ended, "duration_ms": self.duration_ms()},
            "events": self.events, "marks": self.marks, "segments": {"processed": [], "raw_8ch": self.segments},
            "environment": {"battery_start_pct": self.battery_start, "battery_end_pct": self.battery_end,
                "wifi_ssid": null, "wifi_bssid": null, "location": null}
        });
        atomic(
            &self.directory.join("session.json"),
            0o644,
            &serde_json::to_vec_pretty(&value)?,
        )
    }
    pub fn event(&mut self, kind: &str, now: DateTime<Utc>) -> Result<()> {
        self.events
            .push(json!({"kind": kind, "utc": stamp(now), "offset_ms": self.duration_ms()}));
        self.metadata()
    }
    pub fn mark(&mut self, now: DateTime<Utc>) -> Result<()> {
        self.marks.push(json!({"index": self.marks.len() + 1, "utc": stamp(now), "offset_ms": self.duration_ms(),
            "doa_deg": null, "doa_conf": null, "label": null}));
        self.metadata()
    }
    pub fn append(&mut self, mut data: &[u8]) -> Result<()> {
        ensure!(
            data.len().is_multiple_of(FRAME),
            "unaligned packed recording data"
        );
        let expected =
            u64::from(self.settings.segment_secs) * u64::from(self.settings.sample_rate_hz);
        while !data.is_empty() {
            if self.current.is_none() {
                let partial = self.directory.join(format!("{}.partial", self.name()));
                self.current = Some(Chunk::new(partial, self.settings, expected)?);
            }
            let chunk = self.current.as_mut().context("missing open segment")?;
            let n = (data.len() / FRAME).min((expected - chunk.count) as usize);
            chunk.append(&data[..n * FRAME])?;
            self.frames += n as u64;
            data = &data[n * FRAME..];
            if chunk.count == expected {
                self.finish_chunk()?;
                self.event("segment_roll", Utc::now())?;
            }
        }
        Ok(())
    }
    fn finish_chunk(&mut self) -> Result<()> {
        if let Some(chunk) = self.current.take() {
            let name = self.name();
            let start = self.millis(self.frames - chunk.count);
            let index = self.segments.len() as u32 + 1;
            let (bytes, sha256) = chunk.finish(&self.directory.join(&name))?;
            self.segments.push(Segment {
                file: name,
                index,
                start_offset_ms: start,
                duration_ms: self.duration_ms() - start,
                bytes,
                sha256,
            });
        }
        Ok(())
    }
    pub fn finish(mut self, now: DateTime<Utc>, battery: Option<u8>) -> Result<()> {
        self.finish_chunk()?;
        self.ended = Some(stamp(now));
        self.battery_end = battery;
        self.event("stop", now)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn absent_recorder_config_defaults_to_hires_96khz() {
        let dir = tempfile::tempdir().unwrap();
        assert_eq!(Settings::load(&dir.path().join("recorder_config.json")).unwrap().sample_rate_hz, 96_000);
    }

    #[test]
    fn flac_segments_roll_with_correct_timeline_and_checksum() {
        let tmp = tempfile::tempdir().unwrap();
        let t = DateTime::parse_from_rfc3339("2026-12-07T12:34:56Z")
            .unwrap()
            .with_timezone(&Utc);
        let settings = Settings {
            sample_rate_hz: 16_000,
            segment_secs: 1,
            ..Settings::default()
        };
        let mut session = Session::start(tmp.path(), settings, t, Some(94)).unwrap();
        session.append(&vec![0; FRAME * 16_000]).unwrap();
        session.event("pause", t).unwrap();
        session.mark(t).unwrap();
        session.event("resume", t).unwrap();
        session.append(&vec![0; FRAME * 8000]).unwrap();
        session.finish(t, Some(92)).unwrap();
        let p = tmp.path().join("20261207_123456_MIN");
        let data: Value =
            serde_json::from_slice(&fs::read(p.join("session.json")).unwrap()).unwrap();
        assert_eq!(data["timestamps"]["duration_ms"], 1500);
        assert_eq!(data["marks"][0]["offset_ms"], 1000);
        assert_eq!(data["segments"]["raw_8ch"][1]["start_offset_ms"], 1000);
        let file = fs::read(p.join("raw_0002.flac")).unwrap();
        assert_eq!(&file[..4], b"fLaC");
        assert_eq!(
            u64::from_be_bytes(file[18..26].try_into().unwrap()) & ((1 << 36) - 1),
            8000
        );
        assert_eq!(
            data["segments"]["raw_8ch"][1]["sha256"],
            hex::encode(Sha256::digest(&file))
        );
    }

    #[test]
    fn wave_header_remains_24_bit_interleaved_and_matches_final_length() {
        let h = wav_header(96_000, 1000);
        assert_eq!(h.len(), 44);
        assert_eq!(&h[22..24], &8u16.to_le_bytes());
        assert_eq!(&h[34..36], &24u16.to_le_bytes());
        assert_eq!(&h[40..44], &24_000u32.to_le_bytes());
    }

    #[test]
    fn flac_frame_number_matches_multibyte_encoding() {
        let mut bytes = vec![];
        flac_number(&mut bytes, 0x800);
        assert_eq!(bytes, [0xe0, 0xa0, 0x80]);
    }
}
