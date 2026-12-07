//! Bounded-cost RFC 9639 verbatim FLAC, without C libraries or subprocesses.
//! Compression level is accepted for API compatibility; this backend uses level 0.

use std::fs::{File, OpenOptions};
use std::io::{Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

use md5::{Digest, Md5};

use crate::flac_writer::{validate_pcm, FlacFormat};
use crate::{Error, Result};

const BLOCK: usize = 1024;

/// Pure-Rust streaming 24-bit encoder. Explicitly finish to commit STREAMINFO/MD5.
pub struct FlacWriter {
    file: File,
    pub(crate) path: PathBuf,
    format: FlacFormat,
    pending: Vec<i32>,
    encoded: Vec<u8>,
    digest: Md5,
    frames: u64,
    number: u32,
    finished: bool,
}

impl FlacWriter {
    /// Open a new stream, never overwriting another recording.
    pub fn create(path: impl AsRef<Path>, format: FlacFormat) -> Result<Self> {
        format.validate()?;
        let path = path.as_ref();
        let mut file = OpenOptions::new().create_new(true).write(true).open(path)?;
        file.write_all(&header(format, 0, &[0; 16]))?;
        Ok(Self {
            file,
            path: path.to_owned(),
            format,
            pending: Vec::with_capacity(BLOCK * usize::from(format.channels)),
            encoded: Vec::with_capacity(BLOCK * usize::from(format.channels) * 3 + 32),
            digest: Md5::new(),
            frames: 0,
            number: 0,
            finished: false,
        })
    }

    /// Encode frame-aligned, right-aligned signed 24-bit PCM without quantization.
    pub fn write_interleaved(&mut self, mut samples: &[i32]) -> Result<()> {
        if self.finished {
            return Err(Error::State("encoder already finished"));
        }
        validate_pcm(samples, usize::from(self.format.channels))?;
        let frames = (samples.len() / usize::from(self.format.channels)) as u64;
        if self.frames + frames >= 1 << 36 {
            return Err(Error::Invalid(
                "FLAC STREAMINFO sample count overflow".into(),
            ));
        }
        for sample in samples {
            self.digest.update(&sample.to_le_bytes()[..3]);
        }
        self.frames += frames;
        while !samples.is_empty() {
            let count = samples
                .len()
                .min(BLOCK * usize::from(self.format.channels) - self.pending.len());
            self.pending.extend_from_slice(&samples[..count]);
            samples = &samples[count..];
            if self.pending.len() == BLOCK * usize::from(self.format.channels) {
                self.flush_block()?;
            }
        }
        Ok(())
    }

    fn flush_block(&mut self) -> Result<()> {
        if self.pending.is_empty() {
            return Ok(());
        }
        let channels = usize::from(self.format.channels);
        let count = self.pending.len() / channels;
        self.encoded.clear();
        // Fixed-block strategy, explicit block length, STREAMINFO rate, 24 bits.
        self.encoded
            .extend_from_slice(&[0xff, 0xf8, 0x70, ((channels - 1) as u8) << 4 | 0x0c]);
        frame_number(&mut self.encoded, self.number);
        self.encoded
            .extend_from_slice(&((count - 1) as u16).to_be_bytes());
        self.encoded.push(crc8(&self.encoded));
        for channel in 0..channels {
            self.encoded.push(0x02); // independent verbatim subframe, no wasted bits
            for frame in self.pending.chunks_exact(channels) {
                self.encoded
                    .extend_from_slice(&frame[channel].to_be_bytes()[1..]);
            }
        }
        let crc = self.encoded.iter().fold(0u16, |sum, &byte| {
            (sum << 8) ^ CRC16[((sum >> 8) as u8 ^ byte) as usize]
        });
        self.encoded.extend_from_slice(&crc.to_be_bytes());
        self.file.write_all(&self.encoded)?;
        self.number += 1;
        self.pending.clear();
        Ok(())
    }

    /// Flush the short final block, write exact frame count and decoded PCM MD5, fsync.
    pub fn finish(&mut self) -> Result<()> {
        if !self.finished {
            self.flush_block()?;
            let digest: [u8; 16] = self.digest.clone().finalize().into();
            self.file.seek(SeekFrom::Start(0))?;
            self.file
                .write_all(&header(self.format, self.frames, &digest))?;
            self.file.sync_all()?;
            self.finished = true;
        }
        Ok(())
    }

    /// Accepted frames per channel.
    pub fn frames_written(&self) -> u64 {
        self.frames
    }
}

fn header(format: FlacFormat, frames: u64, digest: &[u8; 16]) -> [u8; 42] {
    let mut header = [0; 42];
    header[..8].copy_from_slice(b"fLaC\x80\0\0\x22");
    header[8..10].copy_from_slice(&(BLOCK as u16).to_be_bytes());
    header[10..12].copy_from_slice(&(BLOCK as u16).to_be_bytes());
    let packed = u64::from(format.sample_rate_hz) << 44
        | u64::from(format.channels - 1) << 41
        | 23 << 36
        | frames;
    header[18..26].copy_from_slice(&packed.to_be_bytes());
    header[26..].copy_from_slice(digest);
    header
}

fn frame_number(out: &mut Vec<u8>, number: u32) {
    if number <= 0x7f {
        out.push(number as u8);
    } else {
        let bits = u32::BITS - number.leading_zeros();
        let octets = (2..=6).find(|&length| bits <= length * 5 + 1).unwrap_or(6);
        out.push((0xffu8 << (8 - octets)) | (number >> ((octets - 1) * 6)) as u8);
        for shift in (0..octets - 1).rev() {
            out.push(0x80 | ((number >> (shift * 6)) & 0x3f) as u8);
        }
    }
}

fn crc8(bytes: &[u8]) -> u8 {
    bytes.iter().fold(0, |mut sum, &byte| {
        sum ^= byte;
        for _ in 0..8 {
            sum = (sum << 1) ^ if sum & 0x80 != 0 { 0x07 } else { 0 };
        }
        sum
    })
}

const CRC16: [u16; 256] = {
    let mut table = [0; 256];
    let mut index = 0;
    while index < 256 {
        let mut sum = (index as u16) << 8;
        let mut bit = 0;
        while bit < 8 {
            sum = (sum << 1) ^ if sum & 0x8000 != 0 { 0x8005 } else { 0 };
            bit += 1;
        }
        table[index] = sum;
        index += 1;
    }
    table
};
