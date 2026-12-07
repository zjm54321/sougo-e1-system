//! Direct Linux ALSA PCM capture for the RK3308, without libasound or child processes.
use crate::linux::cvt;
use anyhow::{Result, ensure};
use std::fs::{File, OpenOptions};
use std::io::{self, Write};
use std::os::fd::{AsRawFd, RawFd};
use std::os::unix::fs::OpenOptionsExt;

pub const CHANNELS: usize = 8;
pub const FRAME: usize = CHANNELS * 3;
const MAX_PERIOD: usize = 2400;

#[repr(C)]
#[derive(Clone, Copy)]
struct Interval {
    min: u32,
    max: u32,
    flags: u32,
}

#[repr(C)]
struct Hardware {
    flags: u32,
    masks: [[u32; 8]; 3],
    reserved_masks: [[u32; 8]; 5],
    intervals: [Interval; 12],
    reserved_intervals: [Interval; 9],
    rmask: u32,
    cmask: u32,
    info: u32,
    msbits: u32,
    rate_num: u32,
    rate_den: u32,
    fifo_size: libc::c_ulong,
    sync: [u8; 16],
    reserved: [u8; 48],
}
#[repr(C)]
struct Software {
    tstamp_mode: i32,
    period_step: u32,
    sleep_min: u32,
    avail_min: libc::c_ulong,
    xfer_align: libc::c_ulong,
    start_threshold: libc::c_ulong,
    stop_threshold: libc::c_ulong,
    silence_threshold: libc::c_ulong,
    silence_size: libc::c_ulong,
    boundary: libc::c_ulong,
    proto: u32,
    tstamp_type: u32,
    reserved: [u8; 56],
}
#[repr(C)]
struct Transfer {
    result: libc::c_long,
    buffer: *mut u8,
    frames: libc::c_ulong,
}

const fn request<T>(direction: u32, cmd: u8) -> libc::Ioctl {
    ((direction << 30) | ((size_of::<T>() as u32) << 16) | (b'A' as u32) << 8 | cmd as u32)
        as libc::Ioctl
}

fn ioctl(fd: RawFd, command: u8) -> io::Result<()> {
    // None of the command-only ALSA ioctls takes an argument.
    cvt(unsafe { libc::ioctl(fd, request::<()>(0, command)) })
}

pub fn i2c_registers(bus: &str, address: u16, registers: &[[u8; 2]]) -> Result<()> {
    let mut file = OpenOptions::new().read(true).write(true).open(bus)?;
    // I2C_SLAVE_FORCE sets the address on this descriptor only.
    cvt(unsafe { libc::ioctl(file.as_raw_fd(), 0x0706, libc::c_ulong::from(address)) })?;
    for pair in registers {
        ensure!(
            file.write(pair)? == pair.len(),
            "incomplete I2C register write"
        );
    }
    Ok(())
}

pub fn codec(rate: u32) -> Result<()> {
    let pll = if rate == 96_000 { 0x50 } else { 0xa0 };
    i2c_registers(
        "/dev/i2c-1",
        0x36,
        &[
            [0x13, pll],
            [0x60, 0x08],
            [0x20, 0xa9],
            [0x30, 0x15],
            [0x36, 0x61],
            [0x59, 0x01],
            [0x61, 0x07],
            [0xa4, 0x40],
            [0xa9, 0x40],
        ],
    )?;
    std::thread::sleep(std::time::Duration::from_millis(20));
    Ok(())
}

fn capture_config(fd: RawFd, rate: u32, format: usize) -> io::Result<usize> {
    configure(fd, rate, format, CHANNELS as u32)
}
fn configure(fd: RawFd, rate: u32, format: usize, channels: u32) -> io::Result<usize> {
    // ALSA UAPI structures contain only integers; zero seeds reserved fields.
    let mut hw: Hardware = unsafe { std::mem::zeroed() };
    hw.flags = 1; // SNDRV_PCM_HW_PARAMS_NORESAMPLE
    hw.rmask = u32::MAX;
    for (mask, bit) in hw.masks.iter_mut().zip([3, format, 0]) {
        mask[bit / 32] = 1 << (bit % 32);
    }
    hw.intervals.fill(Interval {
        min: 0,
        max: u32::MAX,
        flags: 0,
    });
    for (param, min, max) in [
        (10, channels, channels),
        (11, rate, rate),
        (13, rate / 100, MAX_PERIOD as u32),
        (17, rate * 3 / 100, 8192),
    ] {
        hw.intervals[param - 8] = Interval {
            min,
            max,
            flags: 1 << 2,
        };
    }
    cvt(unsafe { libc::ioctl(fd, request::<Hardware>(3, 0x11), &mut hw) })?;
    let period = hw.intervals[13 - 8].min as libc::c_ulong;
    let buffer = hw.intervals[17 - 8].min as libc::c_ulong;
    if period == 0 || buffer == 0 || period as usize > MAX_PERIOD {
        return Err(io::Error::from_raw_os_error(libc::EINVAL));
    }
    let mut sw: Software = unsafe { std::mem::zeroed() };
    sw.period_step = 1;
    sw.avail_min = period;
    sw.xfer_align = 1;
    sw.start_threshold = 1;
    sw.stop_threshold = buffer;
    sw.boundary = buffer;
    while sw.boundary <= (libc::c_long::MAX as libc::c_ulong / 2) - buffer {
        sw.boundary *= 2;
    }
    cvt(unsafe { libc::ioctl(fd, request::<Software>(3, 0x13), &mut sw) })?;
    ioctl(fd, 0x40)?;
    Ok(period as usize)
}

pub struct Capture {
    device: File,
    packed: bool,
    period: usize,
    input: Vec<u8>,
    output: Vec<u8>,
}

impl Capture {
    pub fn open(rate: u32) -> Result<Self> {
        let device = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NONBLOCK)
            .open({
                let board = crate::Board::load()?;
                let card = crate::find_alsa_card(&board.audio.capture_card_match, "E1_CAPTURE_CARD")?;
                std::env::var("E1_CAPTURE_PCM").unwrap_or_else(|_| format!("/dev/snd/pcmC{card}D0c"))
            })?;
        let fd = device.as_raw_fd();
        let (packed, period) = match capture_config(fd, rate, 32) {
            Ok(period) => (true, period),
            Err(_) => {
                let _ = ioctl(fd, 0x12); // HW_FREE before switching to S32_LE.
                (false, capture_config(fd, rate, 10)?)
            }
        };
        ioctl(fd, 0x42)?;
        Ok(Self {
            device,
            packed,
            period,
            input: vec![0; period * CHANNELS * 4],
            output: vec![0; period * FRAME],
        })
    }

    pub fn read(&mut self) -> io::Result<&[u8]> {
        let mut transfer = Transfer {
            result: 0,
            buffer: self.input.as_mut_ptr(),
            frames: self.period as libc::c_ulong,
        };
        let result = cvt(unsafe {
            libc::ioctl(
                self.as_raw_fd(),
                request::<Transfer>(2, 0x51),
                &mut transfer,
            )
        });
        let error = match result {
            Ok(()) if transfer.result >= 0 => None,
            Ok(()) => Some(io::Error::from_raw_os_error(-transfer.result as i32)),
            Err(e) => Some(e),
        };
        if let Some(error) = error {
            return match error.raw_os_error() {
                Some(libc::EAGAIN | libc::EINTR) => Ok(&[]),
                _ => Err(error),
            };
        }
        let frames = transfer.result as usize;
        if frames > self.period {
            return Err(io::Error::from_raw_os_error(libc::EIO));
        }
        if self.packed {
            return Ok(&self.input[..frames * FRAME]);
        }
        for (src, dst) in self.input[..frames * CHANNELS * 4]
            .chunks_exact(4)
            .zip(self.output.chunks_exact_mut(3))
        {
            // Keep the high 24 bits of RK3308 S32_LE, in native channel order.
            dst.copy_from_slice(&src[1..]);
        }
        Ok(&self.output[..frames * FRAME])
    }
}

impl AsRawFd for Capture {
    fn as_raw_fd(&self) -> RawFd {
        self.device.as_raw_fd()
    }
}

impl Drop for Capture {
    fn drop(&mut self) {
        let _ = ioctl(self.as_raw_fd(), 0x43);
    }
}

/// Mono packed S24_3LE playback into the discovered UAC2 gadget PCM.
pub struct Playback(File, u32);
impl Playback {
    pub fn open(card: u32, rate: u32) -> Result<Self> {
        ensure!(matches!(rate, 48000 | 96000), "unsupported UAC2 rate");
        Self::open_channels(card, rate, 1)
    }
    pub fn open_channels(card: u32, rate: u32, channels: u32) -> Result<Self> {
        ensure!(channels > 0 && channels <= 8, "unsupported playback channel count");
        let file = OpenOptions::new().write(true).custom_flags(libc::O_NONBLOCK)
            .open(format!("/dev/snd/pcmC{card}D0p"))?;
        configure(file.as_raw_fd(), rate, 32, channels)?;
        Ok(Self(file, channels))
    }
    pub fn write(&mut self, bytes: &mut [u8]) -> io::Result<()> {
        let frame = self.1 as usize * 3;
        if bytes.len() % frame != 0 { return Err(io::Error::from_raw_os_error(libc::EINVAL)); }
        let mut offset = 0;
        while offset < bytes.len() {
            let mut transfer = Transfer { result: 0, buffer: bytes[offset..].as_mut_ptr(), frames: ((bytes.len() - offset) / frame) as libc::c_ulong };
            let result = cvt(unsafe { libc::ioctl(self.0.as_raw_fd(), request::<Transfer>(2, 0x50), &mut transfer) });
            let error = match result {
                Err(error) => Some(error),
                Ok(()) if transfer.result < 0 => Some(io::Error::from_raw_os_error(-transfer.result as i32)),
                Ok(()) => None,
            };
            if let Some(error) = error {
                match error.raw_os_error() {
                    Some(libc::EAGAIN | libc::EINTR) => {
                        let mut poll = libc::pollfd { fd: self.0.as_raw_fd(), events: libc::POLLOUT, revents: 0 };
                        if unsafe { libc::poll(&mut poll, 1, 200) } == 0 { return Err(io::Error::from_raw_os_error(libc::ETIMEDOUT)); }
                        continue;
                    }
                    Some(libc::EPIPE) => { ioctl(self.0.as_raw_fd(), 0x40)?; continue; }
                    _ => return Err(error),
                }
            }
            if transfer.result == 0 || transfer.result > transfer.frames as libc::c_long { return Err(io::Error::from_raw_os_error(libc::EIO)); }
            offset += transfer.result as usize * frame;
        }
        Ok(())
    }
}
impl Drop for Playback {
    fn drop(&mut self) { let _ = ioctl(self.0.as_raw_fd(), 0x43); }
}

#[repr(C)]
struct ControlId { numid: u32, iface: i32, device: u32, subdevice: u32, name: [u8; 44], index: u32 }
#[repr(C)]
struct ControlValue { id: ControlId, indirect: u32, value: [libc::c_long; 128], reserved: [u8; 128] }
pub fn playback_rate(card: u32) -> Result<u32> {
    let file = File::open(format!("/dev/snd/controlC{card}"))?;
    // SAFETY: all fields of the ALSA control UAPI structure are integers.
    let mut value: ControlValue = unsafe { std::mem::zeroed() };
    value.id.iface = 3;
    let name = b"Playback Rate";
    value.id.name[..name.len()].copy_from_slice(name);
    let request = ((3u32 << 30) | ((size_of::<ControlValue>() as u32) << 16) | ((b'U' as u32) << 8) | 0x12) as libc::Ioctl;
    cvt(unsafe { libc::ioctl(file.as_raw_fd(), request, &mut value) })?;
    Ok(u32::try_from(value.value[0])?)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[cfg(target_pointer_width = "64")]
    fn ioctl_layout_matches_64_bit_alsa_uapi() {
        assert_eq!(size_of::<Hardware>(), 608);
        assert_eq!(size_of::<Software>(), 136);
        assert_eq!(size_of::<Transfer>(), 24);
    }
}
