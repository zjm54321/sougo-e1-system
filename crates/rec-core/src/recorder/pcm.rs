//! Linux ALSA PCM UAPI, adapted from system-server/src/pcm.rs.
//! No libasound, shell or aplay/arecord dependency.
use std::fs::{File, OpenOptions};
use std::io;
use std::os::fd::{AsRawFd, RawFd};
use std::os::unix::fs::OpenOptionsExt;
use std::path::PathBuf;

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
    buffer: *mut i32,
    frames: libc::c_ulong,
}

const fn request<T>(direction: u32, command: u8) -> libc::Ioctl {
    ((direction << 30) | ((size_of::<T>() as u32) << 16) | (b'A' as u32) << 8 | command as u32)
        as libc::Ioctl
}
fn cvt(code: libc::c_int) -> io::Result<()> {
    if code < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}
fn command(fd: RawFd, cmd: u8) -> io::Result<()> {
    // SAFETY: command-only ALSA ioctl does not take an argument.
    cvt(unsafe { libc::ioctl(fd, request::<()>(0, cmd)) })
}

fn device_path(device: &str) -> io::Result<PathBuf> {
    if device.starts_with('/') {
        return Ok(device.into());
    }
    let parts: Vec<_> = device
        .strip_prefix("hw:")
        .unwrap_or("")
        .split(',')
        .collect();
    if parts.len() == 2 {
        if let (Ok(card), Ok(pcm)) = (parts[0].parse::<u32>(), parts[1].parse::<u32>()) {
            return Ok(format!("/dev/snd/pcmC{card}D{pcm}c").into());
        }
    }
    Err(io::Error::new(
        io::ErrorKind::InvalidInput,
        "ALSA device must be hw:<card>,<device> or an absolute PCM path",
    ))
}

pub(super) struct Capture {
    device: File,
    period: usize,
    input: Vec<i32>,
}
impl Capture {
    pub fn open(device: &str, rate: u32) -> io::Result<Self> {
        let device = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NONBLOCK)
            .open(device_path(device)?)?;
        let fd = device.as_raw_fd();
        // SAFETY: UAPI structures contain integers only; zero initializes reserved fields.
        let mut hw: Hardware = unsafe { std::mem::zeroed() };
        hw.flags = 1; // NORESAMPLE: archive the actual requested hardware rate.
        hw.rmask = u32::MAX;
        for (mask, bit) in hw.masks.iter_mut().zip([3, 10, 0]) {
            mask[bit / 32] = 1 << (bit % 32); // RW_INTERLEAVED, S32_LE, STD
        }
        hw.intervals.fill(Interval {
            min: 0,
            max: u32::MAX,
            flags: 0,
        });
        for (param, min, max) in [
            (10, 8, 8),
            (11, rate, rate),
            (13, rate / 100, 2400),
            (17, rate * 3 / 100, 8192),
        ] {
            hw.intervals[param - 8] = Interval {
                min,
                max,
                flags: 1 << 2,
            };
        }
        // SAFETY: descriptor is live and hw matches snd_pcm_hw_params on Linux.
        cvt(unsafe { libc::ioctl(fd, request::<Hardware>(3, 0x11), &mut hw) })?;
        let period = hw.intervals[5].min as libc::c_ulong;
        let buffer = hw.intervals[9].min as libc::c_ulong;
        if period == 0 || period > 2400 || buffer == 0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "invalid ALSA period/buffer",
            ));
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
        command(fd, 0x40)?; // PREPARE
                            // Start only after ODAS is connected and the durable session is ready.
        Ok(Self {
            device,
            period: period as usize,
            input: vec![0; period as usize * 8],
        })
    }
    pub fn start(&self) -> io::Result<()> {
        command(self.device.as_raw_fd(), 0x42)
    }

    pub fn read(&mut self) -> io::Result<&[i32]> {
        let mut transfer = Transfer {
            result: 0,
            buffer: self.input.as_mut_ptr(),
            frames: self.period as libc::c_ulong,
        };
        // SAFETY: input is writable for period*8 S32_LE words and fd is owned.
        let result = cvt(unsafe {
            libc::ioctl(
                self.device.as_raw_fd(),
                request::<Transfer>(2, 0x51),
                &mut transfer,
            )
        });
        let result = result.and_then(|()| {
            if transfer.result < 0 {
                Err(io::Error::from_raw_os_error(-transfer.result as i32))
            } else {
                Ok(())
            }
        });
        if let Err(error) = result {
            return match error.raw_os_error() {
                Some(libc::EAGAIN | libc::EINTR) => Ok(&[]),
                // XRUN is an explicit recording failure, never silently hidden as continuous PCM.
                _ => Err(error),
            };
        }
        let frames = transfer.result as usize;
        if frames > self.period {
            return Err(io::Error::other("ALSA returned too many frames"));
        }
        for sample in &mut self.input[..frames * 8] {
            *sample = i32::from_le(*sample) >> 8; // RK3308 high 24 significant bits
        }
        Ok(&self.input[..frames * 8])
    }
}
impl Drop for Capture {
    fn drop(&mut self) {
        let _ = command(self.device.as_raw_fd(), 0x43);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn alsa_uapi_matches_64_bit_layout() {
        assert_eq!(
            (
                size_of::<Hardware>(),
                size_of::<Software>(),
                size_of::<Transfer>()
            ),
            (608, 136, 24)
        );
    }
    #[test]
    fn device_names_resolve_without_libasound() {
        assert_eq!(
            device_path("hw:1,0").unwrap(),
            PathBuf::from("/dev/snd/pcmC1D0c")
        );
        assert!(device_path("default").is_err());
    }
}
