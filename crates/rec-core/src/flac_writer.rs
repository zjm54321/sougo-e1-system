//! Lossless 24-bit encoding and sample-exact, durable segment rotation.

use std::fs::{self, File};
use std::io::Read;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use crate::{storage, Error, Result};

#[cfg(not(feature = "native-flac"))]
mod system_encoder {
    use std::ffi::{c_char, c_int, c_void};

    #[repr(C)]
    pub(super) struct Encoder {
        _private: [u8; 0],
    }

    pub(super) type ProgressCallback =
        unsafe extern "C" fn(*const Encoder, u64, u64, u32, u32, *mut c_void);

    // Signatures mirror FLAC/stream_encoder.h; FLAC__bool is C int.
    unsafe extern "C" {
        pub(super) fn FLAC__stream_encoder_new() -> *mut Encoder;
        pub(super) fn FLAC__stream_encoder_delete(encoder: *mut Encoder);
        pub(super) fn FLAC__stream_encoder_set_channels(encoder: *mut Encoder, value: u32)
            -> c_int;
        pub(super) fn FLAC__stream_encoder_set_bits_per_sample(
            encoder: *mut Encoder,
            value: u32,
        ) -> c_int;
        pub(super) fn FLAC__stream_encoder_set_sample_rate(
            encoder: *mut Encoder,
            value: u32,
        ) -> c_int;
        pub(super) fn FLAC__stream_encoder_set_compression_level(
            encoder: *mut Encoder,
            value: u32,
        ) -> c_int;
        pub(super) fn FLAC__stream_encoder_init_file(
            encoder: *mut Encoder,
            filename: *const c_char,
            progress_callback: Option<ProgressCallback>,
            client_data: *mut c_void,
        ) -> c_int;
        pub(super) fn FLAC__stream_encoder_process_interleaved(
            encoder: *mut Encoder,
            buffer: *const i32,
            samples: u32,
        ) -> c_int;
        pub(super) fn FLAC__stream_encoder_finish(encoder: *mut Encoder) -> c_int;
        pub(super) fn FLAC__stream_encoder_get_resolved_state_string(
            encoder: *const Encoder,
        ) -> *const c_char;
    }
}

#[cfg(feature = "native-flac")]
pub use crate::native_flac::FlacWriter;
#[cfg(not(feature = "native-flac"))]
pub use system_writer::FlacWriter;

/// Supported lossless format. Samples always carry 24 significant signed bits.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FlacFormat {
    /// One processed mono, two stereo or eight raw channels.
    pub channels: u8,
    /// 16000, 48000 or 96000.
    pub sample_rate_hz: u32,
    /// Compression level 0..=8.
    pub compression_level: u8,
}

impl FlacFormat {
    /// Validate the recording format before opening output.
    pub fn validate(self) -> Result<()> {
        if !matches!(self.channels, 1 | 2 | 8) {
            return Err(Error::Invalid("FLAC channels must be 1, 2 or 8".into()));
        }
        if !matches!(self.sample_rate_hz, 16000 | 48000 | 96000) || self.compression_level > 8 {
            return Err(Error::Invalid(
                "unsupported FLAC sample rate or compression level".into(),
            ));
        }
        Ok(())
    }
}

#[cfg(not(feature = "native-flac"))]
mod system_writer {
    use super::system_encoder::*;
    use super::*;
    use std::ffi::CString;
    use std::fs::OpenOptions;
    use std::os::unix::ffi::OsStrExt;
    use std::ptr::NonNull;

    /// Single FLAC file; callers must explicitly finish to observe finalization errors.
    pub struct FlacWriter {
        encoder: NonNull<Encoder>,
        format: FlacFormat,
        pub(crate) path: PathBuf,
        frames: u64,
        finished: bool,
    }

    // SAFETY: the encoder has exclusive ownership and libFLAC uses no thread-affine
    // callbacks here. Moving ownership is safe; shared concurrent access is not exposed.
    unsafe impl Send for FlacWriter {}

    impl FlacWriter {
        /// Create a new output, refusing to overwrite an existing file.
        pub fn create(path: impl AsRef<Path>, format: FlacFormat) -> Result<Self> {
            format.validate()?;
            let path = path.as_ref();
            let filename = CString::new(path.as_os_str().as_bytes())
                .map_err(|_| Error::Invalid("FLAC path contains NUL".into()))?;
            OpenOptions::new().create_new(true).write(true).open(path)?;
            // SAFETY: allocation returns an opaque uniquely-owned libFLAC instance.
            let encoder = NonNull::new(unsafe { FLAC__stream_encoder_new() })
                .ok_or_else(|| Error::Flac("encoder allocation failed".into()))?;
            let writer = Self {
                encoder,
                format,
                path: path.to_owned(),
                frames: 0,
                finished: false,
            };
            // SAFETY: all setters receive the valid, uninitialized instance.
            let configured = unsafe {
                FLAC__stream_encoder_set_compression_level(
                    encoder.as_ptr(),
                    format.compression_level.into(),
                ) != 0
                    && FLAC__stream_encoder_set_channels(encoder.as_ptr(), format.channels.into())
                        != 0
                    && FLAC__stream_encoder_set_bits_per_sample(encoder.as_ptr(), 24) != 0
                    && FLAC__stream_encoder_set_sample_rate(encoder.as_ptr(), format.sample_rate_hz)
                        != 0
            };
            if !configured {
                return Err(writer.encoder_error());
            }
            // SAFETY: filename is a live NUL-terminated byte string; no callbacks/data.
            let status = unsafe {
                FLAC__stream_encoder_init_file(
                    encoder.as_ptr(),
                    filename.as_ptr(),
                    None,
                    std::ptr::null_mut(),
                )
            };
            if status != 0 {
                return Err(Error::Flac(format!("init_file status {status}")));
            }
            Ok(writer)
        }

        fn encoder_error(&self) -> Error {
            // SAFETY: libFLAC returns a static, NUL-terminated state description.
            let description = unsafe {
                std::ffi::CStr::from_ptr(FLAC__stream_encoder_get_resolved_state_string(
                    self.encoder.as_ptr(),
                ))
            };
            Error::Flac(description.to_string_lossy().into_owned())
        }

        /// Encode arbitrary frame-aligned chunks without lossy quantization.
        pub fn write_interleaved(&mut self, samples: &[i32]) -> Result<()> {
            if self.finished {
                return Err(Error::State("encoder already finished"));
            }
            let channels = usize::from(self.format.channels);
            validate_pcm(samples, channels)?;
            for chunk in samples.chunks((u32::MAX as usize / channels) * channels) {
                let frames = (chunk.len() / channels) as u32;
                // SAFETY: chunk contains exactly frames*channels valid i32 values.
                if unsafe {
                    FLAC__stream_encoder_process_interleaved(
                        self.encoder.as_ptr(),
                        chunk.as_ptr(),
                        frames,
                    )
                } == 0
                {
                    return Err(self.encoder_error());
                }
                self.frames += u64::from(frames);
            }
            Ok(())
        }

        /// Encode remaining frames, update STREAMINFO/MD5, close and fsync the file.
        pub fn finish(&mut self) -> Result<()> {
            if self.finished {
                return Ok(());
            }
            // SAFETY: instance remains live, uniquely borrowed, and initialized.
            let success = unsafe { FLAC__stream_encoder_finish(self.encoder.as_ptr()) };
            self.finished = true;
            if success == 0 {
                return Err(self.encoder_error());
            }
            File::open(&self.path)?.sync_all()?;
            Ok(())
        }

        /// Number of encoded frames per channel.
        pub fn frames_written(&self) -> u64 {
            self.frames
        }
    }

    impl Drop for FlacWriter {
        fn drop(&mut self) {
            // Deletion closes the temporary stream, but never commits a segment.
            // SAFETY: this is the only owner; the pointer is used exactly once here.
            unsafe {
                FLAC__stream_encoder_delete(self.encoder.as_ptr());
            }
        }
    }
}

pub(crate) fn validate_pcm(samples: &[i32], channels: usize) -> Result<()> {
    if samples.len() % channels != 0 {
        return Err(Error::Invalid(
            "PCM buffer is not channel/frame aligned".into(),
        ));
    }
    if samples
        .iter()
        .any(|sample| !(-8388608..=8388607).contains(sample))
    {
        return Err(Error::Invalid(
            "PCM sample exceeds signed 24-bit range".into(),
        ));
    }
    Ok(())
}

/// A fully committed segment. Only these files belong in session.json.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SegmentInfo {
    /// Relative filename, seg_NNNN.flac or raw_NNNN.flac.
    pub file: String,
    /// One-based stream-local segment index.
    pub index: u32,
    /// Start on the active recording timeline (pauses excluded).
    pub start_offset_ms: u64,
    /// Audio duration.
    pub duration_ms: u64,
    /// Final file size.
    pub bytes: u64,
    /// Hexadecimal SHA-256 of the finalized file.
    pub sha256: String,
}

/// Automatically rotates at exact sample boundaries, with atomic durable commit.
pub struct SegmentedFlacWriter {
    directory: PathBuf,
    prefix: &'static str,
    format: FlacFormat,
    segment_frames: u64,
    next_index: u32,
    total_frames: u64,
    current: Option<FlacWriter>,
    failed: bool,
}

impl SegmentedFlacWriter {
    /// Create processed (`raw=false`) or raw (`raw=true`) segment output.
    pub fn new(
        directory: impl AsRef<Path>,
        format: FlacFormat,
        segment_secs: u32,
        raw: bool,
    ) -> Result<Self> {
        Self::with_prefix(
            directory,
            format,
            segment_secs,
            if raw { "raw" } else { "seg" },
            raw,
        )
    }

    pub(crate) fn with_prefix(
        directory: impl AsRef<Path>,
        format: FlacFormat,
        segment_secs: u32,
        prefix: &'static str,
        raw: bool,
    ) -> Result<Self> {
        format.validate()?;
        if segment_secs == 0 || (raw && format.channels != 8) {
            return Err(Error::Invalid("invalid segment duration/raw format".into()));
        }
        fs::create_dir_all(directory.as_ref())?;
        Ok(Self {
            directory: directory.as_ref().to_owned(),
            prefix,
            format,
            segment_frames: u64::from(segment_secs) * u64::from(format.sample_rate_hz),
            next_index: 1,
            total_frames: 0,
            current: None,
            failed: false,
        })
    }

    /// Frames that fit before rotation. Useful for synchronized dual output.
    pub fn frames_until_roll(&self) -> u64 {
        self.segment_frames - self.current.as_ref().map_or(0, FlacWriter::frames_written)
    }

    /// Write and return newly committed segments; empty writes create no file.
    pub fn write_interleaved(&mut self, samples: &[i32]) -> Result<Vec<SegmentInfo>> {
        if self.failed {
            return Err(Error::State("segment writer failed; recover session"));
        }
        validate_pcm(samples, self.format.channels.into())?;
        let result = self.write_validated(samples);
        if result.is_err() {
            self.failed = true;
        }
        result
    }

    fn write_validated(&mut self, mut samples: &[i32]) -> Result<Vec<SegmentInfo>> {
        let mut committed = Vec::new();
        let channels = usize::from(self.format.channels);
        while !samples.is_empty() {
            if self.current.is_none() {
                let temporary = self.directory.join(format!(
                    "{}_{:04}.flac.partial",
                    self.prefix, self.next_index
                ));
                self.current = Some(FlacWriter::create(temporary, self.format)?);
            }
            let count = (samples.len() / channels).min(self.frames_until_roll() as usize);
            if let Some(writer) = &mut self.current {
                writer.write_interleaved(&samples[..count * channels])?;
            }
            samples = &samples[count * channels..];
            if self.frames_until_roll() == 0 {
                if let Some(info) = self.finish_segment()? {
                    committed.push(info);
                }
            }
        }
        Ok(committed)
    }

    /// Commit a partially filled segment at pause/stop, without padding.
    pub fn finish_segment(&mut self) -> Result<Option<SegmentInfo>> {
        if self.failed {
            return Err(Error::State("segment writer failed; recover session"));
        }
        let result = self.commit_current();
        if result.is_err() {
            self.failed = true;
        }
        result
    }

    fn commit_current(&mut self) -> Result<Option<SegmentInfo>> {
        let Some(mut writer) = self.current.take() else {
            return Ok(None);
        };
        writer.finish()?;
        let frames = writer.frames_written();
        let file = format!("{}_{:04}.flac", self.prefix, self.next_index);
        let final_path = self.directory.join(&file);
        if final_path.exists() {
            return Err(Error::Invalid("segment already exists".into()));
        }
        let sha256 = storage::sha256_file(&writer.path)?;
        let bytes = fs::metadata(&writer.path)?.len();
        fs::rename(&writer.path, &final_path)?;
        storage::sync_dir(&self.directory)?;
        let rate = u64::from(self.format.sample_rate_hz);
        let info = SegmentInfo {
            file,
            index: self.next_index,
            start_offset_ms: self.total_frames * 1000 / rate,
            duration_ms: (self.total_frames + frames) * 1000 / rate
                - self.total_frames * 1000 / rate,
            bytes,
            sha256,
        };
        self.total_frames += frames;
        self.next_index += 1;
        Ok(Some(info))
    }
}

/// STREAMINFO readback for committed-file recovery (not an audio decoder).
#[derive(Debug, Clone, Copy)]
pub struct StreamInfo {
    /// Number of audio channels.
    pub channels: u8,
    /// Sample rate encoded in the file.
    pub sample_rate_hz: u32,
    /// Audio bit depth.
    pub bits_per_sample: u8,
    /// Total frames; finalized recording segments must have a nonzero value.
    pub total_frames: u64,
}

/// Read native FLAC's mandatory first metadata block.
pub fn inspect_streaminfo(path: impl AsRef<Path>) -> Result<StreamInfo> {
    let mut header = [0_u8; 42];
    File::open(path)?.read_exact(&mut header)?;
    if &header[..4] != b"fLaC" || header[4] & 0x7f != 0 || header[5..8] != [0, 0, 34] {
        return Err(Error::Corrupt("invalid native FLAC STREAMINFO".into()));
    }
    let mut packed_bytes = [0; 8];
    packed_bytes.copy_from_slice(&header[18..26]);
    let packed = u64::from_be_bytes(packed_bytes);
    Ok(StreamInfo {
        sample_rate_hz: (packed >> 44) as u32,
        channels: ((packed >> 41) & 7) as u8 + 1,
        bits_per_sample: ((packed >> 36) & 31) as u8 + 1,
        total_frames: packed & 0x0000_000f_ffff_ffff,
    })
}
