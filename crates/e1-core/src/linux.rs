use anyhow::{Context, Result, bail, ensure};
use std::ffi::{CStr, CString};
use std::fs::{self, File};
use std::io;
use std::os::fd::AsRawFd;
use std::path::{Path, PathBuf};
use std::ptr::NonNull;

pub fn cvt(result: libc::c_int) -> io::Result<()> {
    if result < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

pub fn mount(source: &str, target: &str, kind: &str, flags: libc::c_ulong) -> Result<()> {
    let (source_c, target_c, kind_c) = (
        CString::new(source)?,
        CString::new(target)?,
        CString::new(kind)?,
    );
    // The string pointers and optional data remain valid for the syscall.
    cvt(unsafe {
        libc::mount(
            source_c.as_ptr(),
            target_c.as_ptr(),
            kind_c.as_ptr(),
            flags,
            std::ptr::null(),
        )
    })
    .with_context(|| format!("mount {source} on {target}"))
}

pub fn unmount(target: &str) -> Result<()> {
    let c = CString::new(target)?;
    cvt(unsafe { libc::umount(c.as_ptr()) }).with_context(|| format!("unmount {target}"))
}

pub fn mountpoint(path: &str) -> Result<bool> {
    Ok(fs::read_to_string("/proc/self/mountinfo")?
        .lines()
        .any(|line| line.split_ascii_whitespace().nth(4) == Some(path)))
}

pub fn partition(label: &str) -> Result<PathBuf> {
    crate::find_partition_by_label(label)
}

pub fn env_config(path: &Path) -> Result<()> {
    let device = partition("uboot_env")?;
    let d = device.display();
    let board = crate::Board::load()?;
    let base = board.partition("uboot_env")?.first_lba * board.storage.sector_bytes;
    let offsets = board.storage.uboot_env_offsets.map(|value| value - base);
    let size = board.storage.uboot_env_size;
    crate::atomic(
        path,
        0o600,
        format!("{d} {:#x} {size:#x}\n{d} {:#x} {size:#x}\n", offsets[0], offsets[1]).as_bytes(),
    )
}

pub fn reboot(command: libc::c_int, reason: Option<&CStr>) -> Result<()> {
    // RESTART2 passes a live NUL-terminated pointer. Linux requires both magic
    // constants and CAP_SYS_BOOT. No BusyBox reboot argument translation occurs.
    unsafe {
        libc::sync();
        let rc = libc::syscall(
            libc::SYS_reboot,
            0xfee1_dead_u32,
            672_274_793_u32,
            command,
            reason.map_or(std::ptr::null(), CStr::as_ptr),
        );
        if rc < 0 {
            return Err(io::Error::last_os_error()).context("reboot syscall");
        }
    }
    bail!("reboot syscall returned without rebooting")
}

// Linux UAPI linux/fb.h; the fix struct has unsigned-long architecture fields.
#[repr(C)]
#[derive(Default)]
struct Fixed {
    id: [u8; 16],
    smem_start: libc::c_ulong,
    smem_len: u32,
    kind: u32,
    type_aux: u32,
    visual: u32,
    xpanstep: u16,
    ypanstep: u16,
    ywrapstep: u16,
    line_length: u32,
    mmio_start: libc::c_ulong,
    mmio_len: u32,
    accel: u32,
    capabilities: u16,
    reserved: [u16; 2],
}

#[cfg(target_pointer_width = "64")]
const _: () = assert!(size_of::<Fixed>() == 80);

pub struct Framebuffer {
    base: NonNull<u8>,
    size: usize,
    stride: usize,
    start: usize,
    bytes: usize,
    swap: bool,
    pub width: usize,
    pub height: usize,
}

impl Framebuffer {
    pub fn open() -> Result<Self> {
        let device = crate::fb_device()?;
        let (width, height) = crate::fb_dimensions(&device)?;
        let (width, height) = (width as usize, height as usize);
        let f = File::options().read(true).write(true).open(device)?;
        let (mut fix, mut var) = (Fixed::default(), crate::discovery::FbVariable::default());
        // Both ioctls write into initialized, ABI-sized structures.
        cvt(unsafe { libc::ioctl(f.as_raw_fd(), 0x4602, &mut fix) })?;
        cvt(unsafe { libc::ioctl(f.as_raw_fd(), 0x4600, &mut var) })?;
        let (r, g, b) = match var.bits_per_pixel {
            32 => ([16, 8, 0], [8, 8, 0], [0, 8, 0]),
            16 => ([11, 5, 0], [5, 6, 0], [0, 5, 0]),
            n => bail!("unsupported framebuffer depth: {n}"),
        };
        let swap = var.red == b && var.blue == r;
        ensure!(
            (swap || (var.red == r && var.blue == b))
                && var.green == g
                && (var.alpha[1] == 0 || (var.bits_per_pixel == 32 && var.alpha == [24, 8, 0]))
                && var.xres as usize == width
                && var.yres as usize == height,
            "unexpected framebuffer geometry or channels"
        );
        let (bytes, stride) = (var.bits_per_pixel as usize / 8, fix.line_length as usize);
        let size = if fix.smem_len == 0 {
            stride * var.yres_virtual as usize
        } else {
            fix.smem_len as usize
        };
        let x = var.xoffset as usize * bytes;
        let start = var.yoffset as usize * stride + x;
        ensure!(
            x + width * bytes <= stride && start + stride * (height - 1) + width * bytes <= size,
            "invalid framebuffer bounds"
        );
        // Shared mapping survives closing the descriptor and is owned by Self.
        let ptr = unsafe {
            libc::mmap(
                std::ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                f.as_raw_fd(),
                0,
            )
        };
        if ptr == libc::MAP_FAILED {
            return Err(io::Error::last_os_error().into());
        }
        let base = NonNull::new(ptr.cast()).context("null framebuffer mapping")?;
        Ok(Self {
            base,
            size,
            stride,
            start,
            bytes,
            swap,
            width,
            height,
        })
    }

    pub fn draw(&mut self, pixels: &[u32]) {
        self.draw_canvas(pixels, self.width, self.height);
    }

    pub fn draw_canvas(&mut self, pixels: &[u32], width: usize, height: usize) {
        if width == 0 || height == 0 || pixels.len() != width * height {
            return;
        }
        // Size, row stride and origin were checked on open; write each visible row.
        let memory = unsafe { std::slice::from_raw_parts_mut(self.base.as_ptr(), self.size) };
        for y in 0..self.height {
            let src = &pixels[(y * height / self.height) * width..][..width];
            let pos = self.start + y * self.stride;
            let row = &mut memory[pos..pos + self.width * self.bytes];
            for (x, dst) in row.chunks_exact_mut(self.bytes).enumerate() {
                let rgb = src[x * width / self.width];
                let (mut r, g, mut b) = ((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
                if self.swap {
                    std::mem::swap(&mut r, &mut b);
                }
                if self.bytes == 4 {
                    dst.copy_from_slice(&[b as u8, g as u8, r as u8, 255]);
                } else {
                    dst.copy_from_slice(
                        &(((r >> 3) << 11 | (g >> 2) << 5 | b >> 3) as u16).to_le_bytes(),
                    );
                }
            }
        }
    }
}

impl Drop for Framebuffer {
    fn drop(&mut self) {
        // This is the original owned mapping.
        unsafe {
            libc::munmap(self.base.as_ptr().cast(), self.size);
        }
    }
}

pub fn graphics_console() {
    if let Ok(tty) = File::options().read(true).write(true).open("/dev/tty0") {
        // KDSETMODE(KD_GRAPHICS) prevents fbcon repainting the current frame.
        unsafe {
            libc::ioctl(tty.as_raw_fd(), 0x4b3a, 1);
        }
    }
}
