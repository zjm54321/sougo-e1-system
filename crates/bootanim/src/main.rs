use anyhow::{Context, Result, ensure};
use flate2::{Decompress, FlushDecompress, Status};
use e1_core::{atomic, Marker, linux, lock, remove};
use std::fs::File;
use std::io::{BufReader, Read, Seek, SeekFrom};
use std::path::Path;
use std::process::ExitCode;
use std::time::{Duration, Instant};

const OUTRO: u32 = 38;
const FRAMES: u32 = 118;
const FRAME_PERIOD: Duration = Duration::from_millis(40);
fn active_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "bootanim.active") }
fn ready_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "ui-ready") }
fn done_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "bootanim.done") }

struct Animation<R> {
    width: usize,
    height: usize,
    reader: R,
    compressed: Vec<u8>,
    pixels: Vec<u8>,
    decoder: Decompress,
}

impl<R: Read + Seek> Animation<R> {
    fn open(mut reader: R) -> Result<Self> {
        let mut hdr = [0; 16];
        reader.read_exact(&mut hdr)?;
        let fps = u32::from_le_bytes([hdr[8], hdr[9], hdr[10], hdr[11]]);
        let frames = u32::from_le_bytes([hdr[12], hdr[13], hdr[14], hdr[15]]);
        let width = u16::from_le_bytes([hdr[4], hdr[5]]) as usize;
        let height = u16::from_le_bytes([hdr[6], hdr[7]]) as usize;
        ensure!(
            &hdr[..4] == b"SBA1"
                && width > 0 && height > 0
                && matches!(fps, 25 | 50)
                && frames == FRAMES,
            "invalid SBA1 header"
        );
        Ok(Self {
            width,
            height,
            reader,
            compressed: Vec::new(),
            pixels: vec![0; width * height * 2 + 1],
            decoder: Decompress::new(true),
        })
    }

    fn rewind(&mut self) -> Result<()> {
        self.reader.seek(SeekFrom::Start(16))?;
        Ok(())
    }

    fn frame(&mut self) -> Result<&[u8]> {
        let mut len = [0; 4];
        self.reader.read_exact(&mut len)?;
        let len = u32::from_le_bytes(len) as usize;
        ensure!(
            (1..=self.pixels.len() + 255).contains(&len),
            "invalid SBA1 compressed frame length"
        );
        self.compressed.resize(len, 0);
        self.reader.read_exact(&mut self.compressed)?;
        self.decoder.reset(true);
        let status =
            self.decoder
                .decompress(&self.compressed, &mut self.pixels, FlushDecompress::Finish)?;
        ensure!(
            status == Status::StreamEnd
                && self.decoder.total_in() == len as u64
                && self.decoder.total_out() == (self.pixels.len() - 1) as u64,
            "invalid SBA1 zlib frame"
        );
        Ok(&self.pixels[..self.pixels.len() - 1])
    }
}

fn expand(raw: &[u8], pixels: &mut [u32]) {
    for (src, dst) in raw.chunks_exact(2).zip(pixels) {
        let p = u32::from(u16::from_le_bytes([src[0], src[1]]));
        let (r, g, b) = (p >> 11, (p >> 5) & 63, p & 31);
        *dst = ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
    }
}

fn play(path: &Path) -> Result<()> {
    let mut anim = Animation::open(BufReader::new(File::open(path)?))?;
    let until = Instant::now() + Duration::from_secs(3);
    let mut framebuffer = loop {
        match linux::Framebuffer::open() {
            Ok(fb) => break fb,
            Err(error) if Instant::now() >= until => return Err(error).context("/dev/fb0"),
            Err(_) => std::thread::sleep(Duration::from_millis(10)),
        }
    };
    linux::graphics_console();
    let mut pixels = vec![0u32; anim.width * anim.height];
    let mut next = Instant::now();
    let mut index = 0;
    while index < FRAMES {
        expand(
            anim.frame()
                .with_context(|| format!("decode SBA1 frame {index}"))?,
            &mut pixels,
        );
        std::thread::sleep(next.saturating_duration_since(Instant::now()));
        framebuffer.draw_canvas(&pixels, anim.width, anim.height);
        let now = Instant::now();
        // No accelerated catch-up after a long scheduling delay.
        next = if now.duration_since(next) < FRAME_PERIOD {
            next + FRAME_PERIOD
        } else {
            now + FRAME_PERIOD
        };
        index += 1;
        if index == OUTRO && !Path::new(ready_path()).exists() {
            index = 0;
            anim.rewind()?;
        }
    }
    std::thread::sleep(next.saturating_duration_since(Instant::now()));
    // Drop the mapping without clearing pixels; the UI replaces the final frame.
    Ok(())
}

fn run() -> Result<()> {
    let mut args = std::env::args_os().skip(1);
    let path = args
        .next()
        .unwrap_or_else(|| e1_core::runtime::fhs(e1_core::runtime::PathRoot::Prefix, "share/e1/boot_anim.sba").into());
    ensure!(
        args.next().is_none(),
        "usage: bootanim [boot_anim.sba]"
    );
    let _lock = lock(Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "bootanim.lock")), false)?;
    remove(done_path())?;
    let active = Marker::new(active_path())?;
    let result = play(Path::new(&path));
    // Publish completion even on an unreadable asset or display failure so
    // a failed animation does not keep the UI waiting for framebuffer ownership.
    let done = atomic(Path::new(done_path()), 0o644, b"");
    drop(active);
    result.and(done)
}

fn main() -> ExitCode {
    if let Err(error) = run() {
        eprintln!("bootanim: {error:#}");
        return ExitCode::FAILURE;
    }
    ExitCode::SUCCESS
}

#[cfg(test)]
mod tests {
    const RAW_BYTES: usize = 320 * 320 * 2;
    use super::*;
    use flate2::{Compression, write::ZlibEncoder};
    use std::io::{Cursor, Write};

    fn fixture(bytes: &[u8]) -> Vec<u8> {
        let mut encoder = ZlibEncoder::new(Vec::new(), Compression::fast());
        encoder.write_all(bytes).unwrap();
        let compressed = encoder.finish().unwrap();
        let mut file = b"SBA1\x40\x01\x40\x01\x32\x00\x00\x00\x76\x00\x00\x00".to_vec();
        file.extend_from_slice(&(compressed.len() as u32).to_le_bytes());
        file.extend_from_slice(&compressed);
        file
    }

    #[test]
    fn accepts_50fps_asset_and_expands_rgb565() {
        let mut raw = vec![0; RAW_BYTES];
        raw[..6].copy_from_slice(&[0x00, 0xf8, 0xe0, 0x07, 0x1f, 0x00]);
        let mut anim = Animation::open(Cursor::new(fixture(&raw))).unwrap();
        let mut pixels = [0; 3];
        expand(anim.frame().unwrap(), &mut pixels);
        assert_eq!(pixels, [0xff0000, 0x00ff00, 0x0000ff]);
        anim.rewind().unwrap();
        assert_eq!(anim.frame().unwrap(), raw);
    }

    #[test]
    fn rejects_overlong_zlib_output() {
        let raw = vec![0; RAW_BYTES + 1];
        let mut anim = Animation::open(Cursor::new(fixture(&raw))).unwrap();
        assert!(anim.frame().is_err());
    }
}
