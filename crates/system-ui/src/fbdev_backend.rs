//! Linux framebuffer/evdev backend, without DRM, GL, X11, or Wayland.

use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::{Duration, Instant};
use std::sync::atomic::{AtomicBool, Ordering};

use slint::platform::software_renderer::{MinimalSoftwareWindow, RepaintBufferType};
use slint::{PhysicalSize, Rgb8Pixel};

use crate::gesture::Point;
use crate::hw_hal::{self, UeventListener};

const FBIOGET_VSCREENINFO: libc::c_ulong = 0x4600;
static STOP: AtomicBool = AtomicBool::new(false);

extern "C" fn stop_signal(_: libc::c_int) { STOP.store(true, Ordering::Relaxed); }
pub const KEY_VOLUMEUP: u16 = 115;
pub const KEY_VOLUMEDOWN: u16 = 114;
pub const KEY_PLAY: u16 = 207;
pub const KEY_MODE: u16 = 373;
pub const KEY_MICMUTE: u16 = 248;
pub const KEY_POWER: u16 = 116;

const fn ioctl_code(direction: u32, number: u32, size: usize) -> libc::Ioctl {
    // musl's ioctl request is signed int; glibc's is unsigned long. Preserve
    // the Linux request bits while matching the selected libc ABI.
    ((direction << 30) | ((size as u32) << 16) | (b'E' as u32) << 8 | number) as libc::Ioctl
}

#[repr(C)]
#[derive(Default)]
struct FbBitfield { offset: u32, length: u32, msb_right: u32 }

#[repr(C)]
#[derive(Default)]
struct FbVar {
    xres: u32, yres: u32, xres_virtual: u32, yres_virtual: u32,
    xoffset: u32, yoffset: u32, bits_per_pixel: u32, grayscale: u32,
    red: FbBitfield, green: FbBitfield, blue: FbBitfield, transp: FbBitfield,
    nonstd: u32, activate: u32, height: u32, width: u32, accel_flags: u32,
    pixclock: u32, left_margin: u32, right_margin: u32, upper_margin: u32,
    lower_margin: u32, hsync_len: u32, vsync_len: u32, sync: u32, vmode: u32,
    rotate: u32, colorspace: u32, reserved: [u32; 4],
}

#[repr(C)]
#[derive(Default)]
struct FbFix {
    id: [u8; 16], smem_start: libc::c_ulong, smem_len: u32, type_: u32,
    type_aux: u32, visual: u32, xpanstep: u16, ypanstep: u16, ywrapstep: u16,
    line_length: u32, mmio_start: libc::c_ulong, mmio_len: u32, accel: u32,
    capabilities: u16, reserved: [u16; 2],
}

struct Framebuffer {
    _file: File,
    mapping: *mut u8,
    length: usize,
    stride: usize,
    origin: usize,
    format: FbVar,
    width: usize,
    height: usize,
    _vt: VirtualTerminal,
}

impl Framebuffer {
    fn open() -> io::Result<Self> {
        let vt = VirtualTerminal::lock()?;
        let file = OpenOptions::new().read(true).write(true).open(framebuffer_device())?;
        let mut format = FbVar::default();
        let mut fixed = FbFix::default();
        // SAFETY: both ioctl destinations match the Linux framebuffer UAPI layout.
        if unsafe { libc::ioctl(file.as_raw_fd(), FBIOGET_VSCREENINFO as _, &mut format) } < 0
            || unsafe { libc::ioctl(file.as_raw_fd(), 0x4602, &mut fixed) } < 0
        { return Err(io::Error::last_os_error()); }
        let rgb565 = format.bits_per_pixel == 16 && format.red.offset == 11 && format.red.length == 5
            && format.green.offset == 5 && format.green.length == 6 && format.blue.offset == 0 && format.blue.length == 5;
        let xrgb8888 = format.bits_per_pixel == 32 && format.red.offset == 16 && format.red.length == 8
            && format.green.offset == 8 && format.green.length == 8 && format.blue.offset == 0 && format.blue.length == 8;
        if format.xres == 0 || format.yres == 0 || fixed.type_ != 0 || fixed.visual != 2
            || format.grayscale != 0 || format.nonstd != 0
            || format.red.msb_right != 0 || format.green.msb_right != 0 || format.blue.msb_right != 0
            || !(rgb565 || xrgb8888)
        { return Err(io::Error::new(io::ErrorKind::Unsupported, "framebuffer must be packed truecolor RGB565 or XRGB8888")); }
        let width = format.xres as usize;
        let height = format.yres as usize;
        let bytes = format.bits_per_pixel as usize / 8;
        let stride = fixed.line_length as usize;
        let origin = format.yoffset as usize * stride + format.xoffset as usize * bytes;
        let length = fixed.smem_len as usize;
        if stride < (format.xoffset as usize + width) * bytes
            || origin.checked_add((height - 1) * stride + width * bytes).is_none_or(|end| end > length)
        { return Err(io::Error::new(io::ErrorKind::InvalidData, "framebuffer stride/offset exceeds mapped memory")); }
        // SAFETY: map the owned framebuffer fd for exactly its advertised memory length.
        let mapping = unsafe { libc::mmap(std::ptr::null_mut(), length, libc::PROT_READ | libc::PROT_WRITE, libc::MAP_SHARED, file.as_raw_fd(), 0) };
        if mapping == libc::MAP_FAILED { return Err(io::Error::last_os_error()); }
        Ok(Self { _file: file, mapping: mapping.cast(), length, stride, origin, format, width, height, _vt: vt })
    }

    fn paint(&mut self, pixels: &[Rgb8Pixel]) {
        let bytes = self.format.bits_per_pixel as usize / 8;
        // SAFETY: open validated every row fits this exclusive mmap.
        let mapping = unsafe { std::slice::from_raw_parts_mut(self.mapping, self.length) };
        for (y, row) in pixels.chunks_exact(self.width).take(self.height).enumerate() {
            let start = self.origin + y * self.stride;
            let target = &mut mapping[start..start + self.width * bytes];
            if bytes == 2 {
                for (pixel, out) in row.iter().zip(target.chunks_exact_mut(2)) {
                    let value = ((u16::from(pixel.r) >> 3) << 11) | ((u16::from(pixel.g) >> 2) << 5) | (u16::from(pixel.b) >> 3);
                    out.copy_from_slice(&value.to_ne_bytes());
                }
            } else {
                for (pixel, out) in row.iter().zip(target.chunks_exact_mut(4)) {
                    let value = 0xff00_0000 | (u32::from(pixel.r) << 16) | (u32::from(pixel.g) << 8) | u32::from(pixel.b);
                    out.copy_from_slice(&value.to_ne_bytes());
                }
            }
        }
    }
}

impl Drop for Framebuffer {
    fn drop(&mut self) {
        // SAFETY: unmap the exact mapping created by open, once.
        unsafe { libc::munmap(self.mapping.cast(), self.length); }
    }
}

struct VirtualTerminal { file: File, previous_mode: libc::c_int }

impl VirtualTerminal {
    fn lock() -> io::Result<Self> {
        let file = OpenOptions::new().read(true).write(true).custom_flags(libc::O_NOCTTY).open("/dev/tty1")?;
        let mut previous_mode = 0;
        // SAFETY: KDGETMODE writes one int; remaining ioctls take scalar UAPI arguments.
        if unsafe { libc::ioctl(file.as_raw_fd(), 0x4b3b, &mut previous_mode) } < 0 {
            return Err(io::Error::last_os_error());
        }
        let vt = Self { file, previous_mode };
        for (code, value) in [(0x5606, 1), (0x5607, 1), (0x4b3a, 1), (0x560b, 0)] {
            if unsafe { libc::ioctl(vt.file.as_raw_fd(), code, value) } < 0 { return Err(io::Error::last_os_error()); }
        }
        Ok(vt)
    }
}

impl Drop for VirtualTerminal {
    fn drop(&mut self) {
        // SAFETY: release only the owned VT; best-effort cleanup cannot throw.
        unsafe {
            libc::ioctl(self.file.as_raw_fd(), 0x560c, 0);
            libc::ioctl(self.file.as_raw_fd(), 0x4b3a, self.previous_mode);
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub enum Input {
    Touch { phase: u8, position: Point, contacts: u8 },
    Key { code: u16, down: bool, repeat: bool },
    PowerSupplyChanged,
}

#[derive(Clone, Copy, Default)]
struct Contact { x: i32, y: i32, active: bool }

struct InputDevice {
    file: File,
    sysfs: PathBuf,
    touch: bool,
    mt: bool,
    has_slots: bool,
    has_tracking: bool,
    has_btn_touch: bool,
    btn_touch: bool,
    axes: [(i32, i32); 2],
    slot: usize,
    contacts: [Contact; 16],
    previous: Point,
    was_down: bool,
    dropped: bool,
}

impl InputDevice {
    fn read(&mut self, emit: &mut impl FnMut(Input)) -> io::Result<()> {
        loop {
            // SAFETY: input_event is the libc Linux ABI struct; read fills all bytes.
            let mut event: libc::input_event = unsafe { std::mem::zeroed() };
            let n = unsafe { libc::read(self.file.as_raw_fd(), (&mut event as *mut libc::input_event).cast(), std::mem::size_of_val(&event)) };
            if n < 0 {
                let e = io::Error::last_os_error();
                if e.kind() == io::ErrorKind::WouldBlock { return Ok(()); }
                if e.kind() == io::ErrorKind::Interrupted { continue; }
                return Err(e);
            }
            if n == 0 { return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "evdev disconnected")); }
            if n as usize != std::mem::size_of_val(&event) { return Err(io::Error::new(io::ErrorKind::InvalidData, "partial evdev event")); }
            if event.type_ == 0 && event.code == 3 { self.dropped = true; continue; }
            if self.dropped {
                if event.type_ == 0 && event.code == 0 {
                    self.dropped = false;
                    self.resync()?;
                    self.emit_touch(emit);
                }
                continue;
            }
            match (event.type_, event.code) {
                (1, 330) if self.touch => { self.btn_touch = event.value != 0; self.contacts[0].active = self.btn_touch; }
                (1, code) => emit(Input::Key { code, down: event.value != 0, repeat: event.value == 2 }),
                (3, 47) if self.touch && self.mt => { self.slot = event.value.clamp(0, 15) as usize; }
                (3, 57) if self.touch => { self.contacts[self.slot].active = event.value >= 0; }
                (3, 53 | 0) if self.touch => {
                    if event.code == 53 || !self.mt { self.contacts[self.slot].x = event.value; }
                    if self.mt && !self.has_tracking { self.contacts[self.slot].active = true; }
                }
                (3, 54 | 1) if self.touch => {
                    if event.code == 54 || !self.mt { self.contacts[self.slot].y = event.value; }
                }
                (0, 2) if self.touch && self.mt && !self.has_slots => { self.slot = (self.slot + 1).min(15); }
                (0, 0) if self.touch => {
                    self.emit_touch(emit);
                    if self.mt && !self.has_slots {
                        self.slot = 0;
                        self.contacts.fill(Contact::default());
                    }
                }
                _ => {}
            }
        }
    }

    fn emit_touch(&mut self, emit: &mut impl FnMut(Input)) {
        let count = if self.has_btn_touch && !self.btn_touch { 0 } else {
            self.contacts.iter().filter(|p| p.active).count() as u8
        };
        let down = count != 0;
        let position = self.contacts.iter().find(|p| p.active).map(|p| Point {
            x: scaled(p.x, self.axes[0]), y: scaled(p.y, self.axes[1]),
        }).unwrap_or(self.previous);
        if down || self.was_down {
            emit(Input::Touch { phase: if !down { 2 } else if !self.was_down { 0 } else { 1 }, position, contacts: count });
        }
        self.was_down = down;
        self.previous = position;
    }

    fn resync(&mut self) -> io::Result<()> {
        self.contacts.fill(Contact::default());
        if self.mt && self.has_slots {
            for code in [57, 53, 54] {
                let mut values = [0i32; 17];
                values[0] = code;
                // SAFETY: EVIOCGMTSLOTS writes the requested 16 slots after the axis code.
                if unsafe { libc::ioctl(self.file.as_raw_fd(), ioctl_code(2, 0x0a, std::mem::size_of_val(&values)), values.as_mut_ptr()) } < 0 {
                    return Err(io::Error::last_os_error());
                }
                for (contact, value) in self.contacts.iter_mut().zip(values[1..].iter().copied()) {
                    match code { 57 => contact.active = value >= 0, 53 => contact.x = value, _ => contact.y = value }
                }
            }
        } else {
            self.contacts[0].x = axis_info(self.file.as_raw_fd(), if self.mt { 53 } else { 0 })?.value;
            self.contacts[0].y = axis_info(self.file.as_raw_fd(), if self.mt { 54 } else { 1 })?.value;
        }
        if self.has_btn_touch {
            let mut keys = [0u8; 96];
            if unsafe { libc::ioctl(self.file.as_raw_fd(), ioctl_code(2, 0x18, keys.len()), keys.as_mut_ptr()) } < 0 {
                return Err(io::Error::last_os_error());
            }
            self.btn_touch = bit(&keys, 330);
            if !self.mt { self.contacts[0].active = self.btn_touch; }
        }
        Ok(())
    }
}

fn scaled(value: i32, range: (i32, i32)) -> f32 {
    if range.1 <= range.0 { return value.clamp(0, 319) as f32; }
    (((i64::from(value) - i64::from(range.0)) * 319) as f32 / (i64::from(range.1) - i64::from(range.0)) as f32).clamp(0.0, 319.0)
}

fn bit(bits: &[u8], code: u16) -> bool {
    bits.get(code as usize / 8).is_some_and(|byte| byte & (1 << (code % 8)) != 0)
}

fn capabilities<const N: usize>(fd: libc::c_int, event: u32) -> io::Result<[u8; N]> {
    let mut bits = [0u8; N];
    // SAFETY: EVIOCGBIT writes no more than N bytes to this array.
    if unsafe { libc::ioctl(fd, ioctl_code(2, 0x20 + event, N), bits.as_mut_ptr()) } < 0 { return Err(io::Error::last_os_error()); }
    Ok(bits)
}

fn axis_info(fd: libc::c_int, axis: u32) -> io::Result<libc::input_absinfo> {
    let mut info = unsafe { std::mem::zeroed::<libc::input_absinfo>() };
    if unsafe { libc::ioctl(fd, ioctl_code(2, 0x40 + axis, std::mem::size_of_val(&info)), &mut info) } < 0 { return Err(io::Error::last_os_error()); }
    Ok(info)
}

pub struct Inputs {
    devices: Vec<InputDevice>,
}

impl Inputs {
    pub fn discover() -> io::Result<Self> {
        let mut devices = Vec::new();
        for entry in fs::read_dir("/dev/input")? {
            let path = entry?.path();
            if !path.file_name().is_some_and(|s| s.to_string_lossy().starts_with("event")) { continue; }
            let file = OpenOptions::new().read(true).custom_flags(libc::O_NONBLOCK | libc::O_CLOEXEC).open(&path)?;
            let fd = file.as_raw_fd();
            let abs = capabilities::<8>(fd, 3)?;
            let keys = capabilities::<96>(fd, 1)?;
            let mt = bit(&abs, 53) && bit(&abs, 54);
            let touch = mt || (bit(&abs, 0) && bit(&abs, 1) && bit(&keys, 330));
            let physical = [KEY_VOLUMEUP, KEY_VOLUMEDOWN, KEY_PLAY, KEY_MODE, KEY_MICMUTE, KEY_POWER].into_iter().any(|key| bit(&keys, key));
            if !touch && !physical { continue; }
            // Exclusive ownership prevents a second UI or console consuming physical keys.
            if unsafe { libc::ioctl(fd, ioctl_code(1, 0x90, std::mem::size_of::<libc::c_int>()), 1) } < 0 {
                return Err(io::Error::last_os_error());
            }
            let mut axes = [(0, 319); 2];
            if touch {
                for (axis, code) in axes.iter_mut().zip(if mt { [53, 54] } else { [0, 1] }) {
                    let info = axis_info(fd, code)?;
                    *axis = (info.minimum, info.maximum);
                }
            }
            devices.push(InputDevice {
                sysfs: Path::new("/sys/class/input").join(path.file_name().ok_or_else(|| io::Error::other("input name missing"))?).join("device/inhibited"),
                file, touch, mt, has_slots: bit(&abs, 47), has_tracking: bit(&abs, 57),
                has_btn_touch: bit(&keys, 330), btn_touch: false, axes, slot: 0,
                contacts: [Contact::default(); 16], previous: Point::default(), was_down: false, dropped: false,
            });
        }
        if devices.is_empty() { return Err(io::Error::new(io::ErrorKind::NotFound, "no E1 touch/key evdev devices")); }
        Ok(Self { devices })
    }

    pub fn set_sleeping(&mut self, sleeping: bool) -> io::Result<()> {
        for device in &mut self.devices {
            if device.touch {
                // input_inhibit closes the driver; touchscreen cannot wake SystemUI.
                fs::write(&device.sysfs, if sleeping { "1\n" } else { "0\n" })?;
                device.was_down = false;
                device.btn_touch = false;
                device.contacts.fill(Contact::default());
            }
        }
        Ok(())
    }
}

impl Drop for Inputs {
    fn drop(&mut self) {
        for device in &self.devices {
            if device.touch { let _ = fs::write(&device.sysfs, "0\n"); }
        }
    }
}

fn framebuffer_device() -> PathBuf {
    std::env::var_os("E1_FB_DEV").map(PathBuf::from).unwrap_or_else(|| PathBuf::from("/dev/fb0"))
}

pub fn screen_size() -> io::Result<PhysicalSize> {
    let file = File::open(framebuffer_device())?;
    let mut format = FbVar::default();
    // SAFETY: format matches the Linux framebuffer variable-info UAPI.
    if unsafe { libc::ioctl(file.as_raw_fd(), FBIOGET_VSCREENINFO as _, &mut format) } < 0 { return Err(io::Error::last_os_error()); }
    if format.xres == 0 || format.yres == 0 { return Err(io::Error::new(io::ErrorKind::InvalidData, "empty framebuffer dimensions")); }
    Ok(PhysicalSize::new(format.xres, format.yres))
}

/// Uses the board's card identity, not a fixed ALSA index.
pub fn alsa_playback_device() -> hw_hal::Result<String> {
    if let Ok(device) = std::env::var("E1_ALSA_PLAYBACK") { return Ok(device); }
    let identity = e1_core::Board::load()?.audio.playback_card_match;
    let cards = fs::read_to_string("/proc/asound/cards")?;
    let card = playback_card(&cards, &identity).ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "ALSA playback card not found"))?;
    Ok(format!("hw:{card},0"))
}

fn playback_card(cards: &str, identity: &str) -> Option<u32> {
    cards.lines().find_map(|line| {
        if !line.contains(identity) { return None; }
        line.split_whitespace().next()?.parse().ok()
    })
}

struct FbPlatform { window: Rc<MinimalSoftwareWindow> }

impl slint::platform::Platform for FbPlatform {
    fn create_window_adapter(&self) -> std::result::Result<Rc<dyn slint::platform::WindowAdapter>, slint::PlatformError> {
        Ok(self.window.clone())
    }
}

pub fn install() -> hw_hal::Result<Rc<MinimalSoftwareWindow>> {
    let window = MinimalSoftwareWindow::new(RepaintBufferType::ReusedBuffer);
    slint::platform::set_platform(Box::new(FbPlatform { window: window.clone() }))?;
    let size = screen_size()?;
    window.set_size(size);
    window.dispatch_event(slint::platform::WindowEvent::ScaleFactorChanged {
        scale_factor: size.width.min(size.height) as f32 / 320.0
    });
    Ok(window)
}

/// Absolute frame deadlines prevent render/input time accumulating into a 30 FPS loop.
/// Idle waits on evdev/netlink, with Slint's next timer as the only wake deadline.
pub fn run_loop(
    window: Rc<MinimalSoftwareWindow>,
    mut frame: impl FnMut(f32, &mut Inputs) -> hw_hal::Result<bool>,
    mut input: impl FnMut(Input),
) -> hw_hal::Result<()> {
    STOP.store(false, Ordering::Relaxed);
    // SAFETY: handlers only store to a lock-free atomic; no allocation or syscalls.
    unsafe {
        libc::signal(libc::SIGTERM, stop_signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGINT, stop_signal as *const () as libc::sighandler_t);
    }
    let mut inputs = Inputs::discover()?;
    let uevents = UeventListener::new()?;
    let size = screen_size()?;
    let width = size.width as usize;
    let height = size.height as usize;
    window.set_size(size);
    let mut pixels = vec![Rgb8Pixel::new(0, 0, 0); width * height];
    slint::platform::update_timers_and_animations();
    window.request_redraw();
    if !window.draw_if_needed(|renderer| { renderer.render(&mut pixels, width); }) {
        return Err(io::Error::other("first software frame was not painted").into());
    }
    hw_hal::boot_handoff()?;
    let mut fb = Framebuffer::open()?;
    fb.paint(&pixels);
    let cadence = Duration::from_nanos(1_000_000_000 / 60);
    let mut last_frame = Instant::now();
    let mut next_frame = last_frame + cadence;
    let mut active = true;
    while !STOP.load(Ordering::Relaxed) {
        let now = Instant::now();
        if now >= next_frame {
            slint::platform::update_timers_and_animations();
            active = frame(now.duration_since(last_frame).as_secs_f32(), &mut inputs)? || window.has_active_animations();
            last_frame = now;
            if window.draw_if_needed(|renderer| { renderer.render(&mut pixels, width); }) {
                fb.paint(&pixels);
            }
            next_frame += cadence;
            if next_frame <= Instant::now() { next_frame = Instant::now() + cadence; }
        }
        let timer = slint::platform::duration_until_next_timer_update();
        let timeout = if active {
            Some(next_frame.saturating_duration_since(Instant::now()))
        } else { timer };
        let mut fds: Vec<libc::pollfd> = inputs.devices.iter().map(|d| libc::pollfd { fd: d.file.as_raw_fd(), events: libc::POLLIN, revents: 0 }).collect();
        fds.push(libc::pollfd { fd: uevents.fd(), events: libc::POLLIN, revents: 0 });
        let ms = timeout.map_or(-1, |d| d.as_millis().saturating_add(u128::from(d.subsec_nanos() % 1_000_000 != 0)).min(i32::MAX as u128) as i32);
        let n = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as _, ms) };
        if n < 0 {
            let error = io::Error::last_os_error();
            if error.kind() == io::ErrorKind::Interrupted { continue; }
            return Err(error.into());
        }
        for (device, fd) in inputs.devices.iter_mut().zip(&fds) {
            if fd.revents & (libc::POLLHUP | libc::POLLERR | libc::POLLNVAL) != 0 {
                return Err(io::Error::other("evdev device disconnected").into());
            }
            if fd.revents & libc::POLLIN != 0 { device.read(&mut input)?; }
        }
        if uevents.drain_power_changes()? { input(Input::PowerSupplyChanged); }
        if !active { next_frame = Instant::now(); }
    }
    Ok(())
}
