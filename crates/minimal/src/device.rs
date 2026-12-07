use anyhow::{Result, bail};
use e1_core::{cmd, linux, pcm};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use super::controls::KEYS;

const LED: &str = "/sys/class/leds/key_led";
const CPU: &str = "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor";

pub fn fs_init() {
    for (path, kind) in [
        ("/proc", "proc"),
        ("/sys", "sysfs"),
        ("/dev", "devtmpfs"),
        ("/run", "tmpfs"),
        ("/tmp", "tmpfs"),
    ] {
        let result = fs::create_dir_all(path)
            .map_err(anyhow::Error::from)
            .and_then(|()| match linux::mount(kind, path, kind, libc::MS_NOSUID) {
                Err(e)
                    if e.downcast_ref::<io::Error>()
                        .and_then(io::Error::raw_os_error)
                        == Some(libc::EBUSY) =>
                {
                    Ok(())
                }
                result => result,
            });
        if let Err(error) = result {
            eprintln!("init {path}: {error:#}");
        }
    }
    for result in [
        fs::set_permissions("/tmp", fs::Permissions::from_mode(0o1777)),
        fs::create_dir_all("/run/lock"),
    ] {
        if let Err(error) = result {
            eprintln!("init filesystem: {error}");
        }
    }
}

pub fn data_mount() -> Result<()> {
    let data = e1_core::STATE();
    fs::create_dir_all(data)?;
    let until = Instant::now() + Duration::from_secs(2);
    let flags = libc::MS_NOATIME | libc::MS_NODEV | libc::MS_NOSUID;
    loop {
        if linux::mountpoint(data)? {
            return Ok(());
        }
        if let Ok(device) = linux::partition("data") {
            let result = linux::mount(&device.to_string_lossy(), data, "ext4", flags);
            match result {
                Ok(()) => return Ok(()),
                Err(e)
                    if !matches!(
                        e.downcast_ref::<io::Error>()
                            .and_then(io::Error::raw_os_error),
                        Some(libc::ENOENT | libc::ENXIO | libc::ENODEV)
                    ) =>
                {
                    return Err(e);
                }
                _ => (),
            }
        }
        if Instant::now() >= until {
            bail!("data partition not ready");
        }
        std::thread::sleep(Duration::from_millis(50));
    }
}

fn optional(path: &str, value: &str) {
    if let Err(e) = fs::write(path, value)
        && e.kind() != io::ErrorKind::NotFound
    {
        eprintln!("{path}: {e}");
    }
}

pub fn peripherals_off() {
    for (path, id) in [
        (
            "/sys/bus/platform/drivers/dwmmc_rockchip/unbind",
            "ff4a0000.mmc",
        ),
        (
            "/sys/bus/platform/drivers/dw-apb-uart/unbind",
            "ff0e0000.serial",
        ),
        ("/sys/bus/platform/drivers/dwc2/unbind", "ff400000.usb"),
        ("/sys/bus/i2c/drivers/st1232_ts/unbind", "2-0055"),
    ] {
        optional(path, id);
    }
    for color in ["red", "green", "blue"] {
        optional(&format!("/sys/class/leds/{color}/trigger"), "none\n");
        optional(&format!("/sys/class/leds/{color}/brightness"), "0\n");
    }
    optional(CPU, "powersave\n");
    optional("/sys/power/mem_sleep", "deep\n");
}

pub fn battery() -> Option<u8> {
    fs::read_to_string("/sys/class/power_supply/battery/capacity")
        .ok()
        .and_then(|s| s.trim().parse::<u8>().ok())
        .map(|n| n.min(100))
}

pub fn remaining(rate: u32) -> Option<u64> {
    // statvfs initializes the Linux structure on success.
    let mut stat = std::mem::MaybeUninit::<libc::statvfs>::uninit();
    let data = std::ffi::CString::new(e1_core::STATE()).ok()?;
    if unsafe { libc::statvfs(data.as_ptr(), stat.as_mut_ptr()) } < 0 {
        return None;
    }
    let stat = unsafe { stat.assume_init() };
    Some(stat.f_bavail * stat.f_frsize * 10 / (u64::from(rate) * pcm::FRAME as u64 * 3600))
}

pub fn env_normal() -> Result<()> {
    let config = Path::new("/tmp/fw_env.config");
    linux::env_config(config)?;
    let result = cmd(
        "/usr/bin/fw_setenv",
        &["-c", "/tmp/fw_env.config", "e1_mode", "normal"],
    );
    let cleaned = e1_core::remove(config);
    result.and(cleaned.map(|()| String::new()))?;
    Ok(())
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Led {
    Off,
    Recording,
    Paused,
}
pub fn led(state: Led) -> bool {
    optional("/sys/class/leds/red/trigger", "none\n");
    let red = if state == Led::Off { 0 } else {
        fs::read_to_string("/sys/class/leds/red/max_brightness")
            .ok().and_then(|s| s.trim().parse::<u32>().ok()).unwrap_or(255)
    };
    optional("/sys/class/leds/red/brightness", &format!("{red}\n"));
    let pattern = match state {
        Led::Recording => Some("20 900 255 900 20 300\n"),
        Led::Paused => Some("255 120 255 0 0 120 0 0 255 120 255 0 0 650 0 0\n"),
        Led::Off => None,
    };
    let (trigger, brightness) = (format!("{LED}/trigger"), format!("{LED}/brightness"));
    if let Some(pattern) = pattern
        && fs::write(&trigger, "pattern\n").is_ok()
    {
        let _ = fs::write(format!("{LED}/repeat"), "-1\n");
        if fs::write(format!("{LED}/pattern"), pattern).is_ok() {
            return true;
        }
    }
    let value = match state {
        Led::Off => 0,
        Led::Paused => 20,
        Led::Recording => fs::read_to_string(format!("{LED}/max_brightness"))
            .ok()
            .and_then(|s| s.trim().parse::<u32>().ok())
            .unwrap_or(255),
    };
    fs::write(trigger, "none\n").is_ok() && fs::write(brightness, format!("{value}\n")).is_ok()
}

pub struct Backlight {
    path: PathBuf,
    normal: u32,
    level: u32,
    goal: u32,
    next: u64,
}

impl Backlight {
    pub fn discover() -> Option<Self> {
        fs::read_dir("/sys/class/backlight")
            .ok()?
            .filter_map(Result::ok)
            .find_map(|entry| {
                let cap = fs::read_to_string(entry.path().join("max_brightness"))
                    .ok()?
                    .trim()
                    .parse::<u32>()
                    .ok()?;
                if cap == 0 {
                    return None;
                }
                let path = entry.path().join("brightness");
                let level = fs::read_to_string(&path)
                    .ok()?
                    .trim()
                    .parse::<u32>()
                    .ok()?
                    .min(cap);
                let normal = if level == 0 { cap } else { level };
                Some(Self {
                    path,
                    normal,
                    level,
                    goal: level,
                    next: 0,
                })
            })
    }
    pub fn follow(&mut self, lit: bool, now: u64) -> u64 {
        let goal = if lit { self.normal } else { 0 };
        if goal != self.goal {
            self.goal = goal;
            self.next = now;
        }
        if self.level == self.goal {
            return u64::MAX;
        }
        if now >= self.next {
            let step = (self.normal / 8).max(1);
            self.level = if lit {
                (self.level + step).min(self.goal)
            } else {
                self.level.saturating_sub(step)
            };
            if let Err(e) = fs::write(&self.path, format!("{}\n", self.level)) {
                eprintln!("PWM backlight: {e}");
            }
            self.next = now + 15;
        }
        self.next
    }
    pub fn dark(&mut self) {
        let _ = fs::write(&self.path, "0\n");
        self.level = 0;
    }
}

#[repr(C)]
pub struct Input {
    time: libc::timeval,
    pub kind: u16,
    pub code: u16,
    pub value: i32,
}

pub fn read_key(file: &mut File) -> io::Result<Input> {
    let mut event: Input = unsafe { std::mem::zeroed() };
    // The structure is exactly a native evdev event on 64-bit Linux.
    let bytes = unsafe {
        std::slice::from_raw_parts_mut((&mut event as *mut Input).cast(), size_of::<Input>())
    };
    file.read_exact(bytes)?;
    Ok(event)
}

fn mask(fd: libc::c_int, typ: u8, bits: &mut [u8]) -> bool {
    let cmd = (0x8000_4500 | (bits.len() as u32) << 16 | u32::from(0x20 + typ)) as libc::Ioctl;
    (unsafe { libc::ioctl(fd, cmd, bits.as_mut_ptr()) }) >= 0
}

fn bit(data: &[u8], n: u16) -> bool {
    data.get(usize::from(n / 8))
        .is_some_and(|byte| byte & (1 << (n % 8)) != 0)
}

#[repr(C)]
struct Effect {
    kind: u16,
    id: i16,
    direction: u16,
    trigger: [u16; 2],
    replay: [u16; 2],
    // The Linux effect union is aligned on a pointer and holds periodic/condition data.
    data: [u64; 4],
}

pub struct Motor {
    file: File,
    id: u16,
}
impl Motor {
    fn setup(path: &Path) -> Result<Self> {
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .custom_flags(libc::O_NONBLOCK)
            .open(path)?;
        let mut effect = Effect {
            kind: 0x50,
            id: -1,
            direction: 0,
            trigger: [0; 2],
            replay: [24, 0],
            data: [0x8000_8000, 0, 0, 0],
        };
        let request = (0x4000_4580 | (size_of::<Effect>() as u32) << 16) as libc::Ioctl;
        linux::cvt(unsafe { libc::ioctl(file.as_raw_fd(), request, &mut effect) })?;
        Ok(Self {
            file,
            id: effect.id as u16,
        })
    }
    pub fn pulse(&mut self) {
        let event = Input {
            time: libc::timeval {
                tv_sec: 0,
                tv_usec: 0,
            },
            kind: 0x15,
            code: self.id,
            value: 1,
        };
        let bytes = unsafe {
            std::slice::from_raw_parts((&event as *const Input).cast(), size_of::<Input>())
        };
        if let Err(error) = self.file.write_all(bytes) {
            eprintln!("MARK haptic: {error}");
        }
    }
}

pub fn keys() -> Result<(Vec<File>, Option<Motor>)> {
    let mut keys = Vec::new();
    let mut motor = None;
    for entry in fs::read_dir("/dev/input")? {
        let entry = entry?;
        if !entry.file_name().to_string_lossy().starts_with("event") {
            continue;
        }
        let Ok(fd) = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NONBLOCK)
            .open(entry.path())
        else {
            continue;
        };
        let mut events = [0; 8];
        if !mask(fd.as_raw_fd(), 0, &mut events) {
            continue;
        }
        if motor.is_none() && bit(&events, 0x15) {
            let mut ff = [0; 16];
            if mask(fd.as_raw_fd(), 0x15, &mut ff) && bit(&ff, 0x50) {
                motor = Motor::setup(&entry.path()).ok();
            }
        }
        if keys.len() < 8 && bit(&events, 1) && !bit(&events, 3) {
            let mut caps = [0; 96];
            if mask(fd.as_raw_fd(), 1, &mut caps) && KEYS.iter().any(|&code| bit(&caps, code)) {
                keys.push(fd);
            }
        }
    }
    Ok((keys, motor))
}

pub struct Decimator {
    coefficients: [i32; 31],
    history: [[i32; pcm::CHANNELS]; 31],
    offset: usize,
    phase: u8,
    buffer: Vec<u8>,
}

impl Decimator {
    pub fn new() -> Self {
        // Hamming-windowed lowpass, 6.5 kHz cutoff at 48 kHz; coefficients
        // are calculated once and applied in fixed point on the hot path.
        let mut coeffs = [0f64; 31];
        let cutoff = 6500.0 / 48000.0;
        for (i, coeff) in coeffs.iter_mut().enumerate() {
            let n = i as f64 - 15.0;
            let sinc = if n == 0.0 {
                2.0 * cutoff
            } else {
                (2.0 * std::f64::consts::PI * cutoff * n).sin() / (std::f64::consts::PI * n)
            };
            *coeff = sinc * (0.54 - 0.46 * (2.0 * std::f64::consts::PI * i as f64 / 30.0).cos());
        }
        let gain: f64 = coeffs.iter().sum();
        Self {
            coefficients: coeffs.map(|c| (c / gain * f64::from(1 << 20)).round() as i32),
            history: [[0; pcm::CHANNELS]; 31],
            offset: 0,
            phase: 0,
            buffer: Vec::with_capacity(2400 * pcm::FRAME / 3),
        }
    }
    pub fn apply(&mut self, bytes: &[u8]) -> &[u8] {
        self.buffer.clear();
        for frame in bytes.chunks_exact(pcm::FRAME) {
            for (out, sample) in self.history[self.offset]
                .iter_mut()
                .zip(frame.chunks_exact(3))
            {
                *out = i32::from_le_bytes([0, sample[0], sample[1], sample[2]]) >> 8;
            }
            if self.phase == 2 {
                let mut sum = [0i64; pcm::CHANNELS];
                for (index, &coeff) in self.coefficients.iter().enumerate() {
                    let frame = &self.history[(self.offset + 31 - index) % 31];
                    for (sum, &sample) in sum.iter_mut().zip(frame) {
                        *sum += i64::from(sample) * i64::from(coeff);
                    }
                }
                for sum in sum {
                    let bytes = ((sum >> 20).clamp(-8_388_608, 8_388_607) as i32).to_le_bytes();
                    self.buffer.extend_from_slice(&bytes[..3]);
                }
                self.phase = 0;
            } else {
                self.phase += 1;
            }
            self.offset = (self.offset + 1) % 31;
        }
        &self.buffer
    }
}
