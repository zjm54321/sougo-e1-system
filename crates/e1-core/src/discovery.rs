use anyhow::{Context, Result, bail, ensure};
use sha2::{Digest, Sha256};
use std::{fs, os::fd::AsRawFd, os::unix::fs::FileTypeExt, path::{Path, PathBuf}};
use crate::Board;

pub fn fb_device() -> Result<PathBuf> {
    Ok(std::env::var_os("E1_FB_DEV").map(PathBuf::from)
        .unwrap_or(PathBuf::from(Board::load()?.display.framebuffer)))
}
#[repr(C)]
#[derive(Default)]
pub(crate) struct FbVariable {
    pub xres: u32, pub yres: u32,
    pub xres_virtual: u32, pub yres_virtual: u32,
    pub xoffset: u32, pub yoffset: u32, pub bits_per_pixel: u32,
    pub grayscale: u32, pub red: [u32; 3], pub green: [u32; 3],
    pub blue: [u32; 3], pub alpha: [u32; 3], pub rest: [u32; 20],
}
const _: () = assert!(size_of::<FbVariable>() == 160);
pub fn fb_dimensions(fb_path: impl AsRef<Path>) -> Result<(u32, u32)> {
    let file = fs::File::open(fb_path)?;
    let mut info = FbVariable::default();
    // SAFETY: FBIOGET_VSCREENINFO writes the ABI-sized initialized structure.
    crate::linux::cvt(unsafe { libc::ioctl(file.as_raw_fd(), 0x4600, &mut info) })?;
    ensure!(info.xres > 0 && info.yres > 0, "empty framebuffer dimensions");
    Ok((info.xres, info.yres))
}
pub fn parse_alsa_cards(text: &str, match_str: &str) -> Result<String> {
    let needle = match_str.to_ascii_lowercase();
    let mut current = None;
    for line in text.lines() {
        let first = line.split_whitespace().next().unwrap_or("");
        if first.parse::<u32>().is_ok() && line.contains('[') { current = Some(first.to_owned()); }
        if line.to_ascii_lowercase().contains(&needle) {
            if let Some(card) = &current { return Ok(card.clone()); }
        }
    }
    bail!("ALSA card matching {match_str:?} not found")
}
pub fn find_alsa_card(match_str: &str, env_override: &str) -> Result<String> {
    if let Ok(value) = std::env::var(env_override) {
        ensure!(!value.is_empty(), "{env_override} is empty");
        return Ok(value);
    }
    parse_alsa_cards(&fs::read_to_string("/proc/asound/cards")?, match_str)
}
pub fn capture_device() -> Result<String> {
    let board = Board::load()?;
    let card = find_alsa_card(&board.audio.capture_card_match, "E1_CAPTURE_CARD")?;
    Ok(std::env::var("E1_CAPTURE_DEV").unwrap_or_else(|_| format!("hw:{card},0")))
}
pub fn find_wifi_iface(env_override: &str) -> Result<String> {
    if let Ok(value) = std::env::var(env_override) {
        ensure!(!value.is_empty() && !value.contains('/'), "invalid {env_override}");
        return Ok(value);
    }
    find_wifi_in(Path::new("/sys/class/net"))
}
pub fn find_wifi_in(root: &Path) -> Result<String> {
    let mut paths = fs::read_dir(root)?.map(|e| e.map(|e| e.path())).collect::<std::io::Result<Vec<_>>>()?;
    paths.sort();
    paths.into_iter().find(|p| p.join("wireless").is_dir())
        .and_then(|p| p.file_name().map(|s| s.to_string_lossy().into_owned()))
        .context("wireless interface not found")
}
pub fn find_partition_by_label(label: &str) -> Result<PathBuf> {
    ensure!(!label.is_empty() && !label.contains('/'), "invalid partition label");
    let path = Path::new("/dev/disk/by-partlabel").join(label);
    if fs::metadata(&path).is_ok_and(|m| m.file_type().is_block_device()) { return Ok(path); }
    for disk in fs::read_dir("/sys/block")? {
        let disk = disk?;
        for entry in fs::read_dir(disk.path())? {
            let path = entry?.path();
            let Ok(text) = fs::read_to_string(path.join("uevent")) else { continue };
            if text.lines().any(|line| line.strip_prefix("PARTNAME=") == Some(label)) {
                if let Some(name) = text.lines().find_map(|line| line.strip_prefix("DEVNAME=")) {
                    ensure!(!name.contains('/'), "invalid partition DEVNAME");
                    let device = Path::new("/dev").join(name);
                    if fs::metadata(&device).is_ok_and(|m| m.file_type().is_block_device()) { return Ok(device); }
                }
            }
        }
    }
    bail!("partition with PARTLABEL={label} not found")
}
pub fn device_serial() -> Result<String> {
    for path in ["/etc/machine-id", "/sys/firmware/devicetree/base/serial-number"] {
        match fs::read_to_string(path) {
            Ok(text) => {
                let text = text.trim_matches(|c: char| c == '\0' || c.is_whitespace());
                if !text.is_empty() { return Ok(text.to_owned()); }
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => return Err(e.into()),
        }
    }
    bail!("device has neither machine-id nor device-tree serial-number")
}
pub fn local_mac_for(serial: &str) -> [u8; 6] {
    let digest = Sha256::digest(format!("e1-local-mac:{serial}").as_bytes());
    let mut mac = [0; 6];
    mac.copy_from_slice(&digest[..6]);
    mac[0] = (mac[0] & 0xfc) | 0x02;
    mac
}
pub fn derive_local_mac() -> Result<String> {
    Ok(local_mac_for(&device_serial()?).iter().map(|v| format!("{v:02x}")).collect::<Vec<_>>().join(":"))
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn alsa_matches_continuation_without_fixed_card_number() {
        assert_eq!(parse_alsa_cards(" 7 [board]: board\n  Rockchip PDM capture\n", "pdm").unwrap(), "7");
    }
    #[test]
    fn mac_is_stable_local_unicast_and_device_specific() {
        let mac = local_mac_for("a");
        assert_eq!(mac[0] & 3, 2);
        assert_eq!(mac, local_mac_for("a"));
        assert_ne!(mac, local_mac_for("b"));
    }
    #[test]
    fn wireless_interface_is_discovered_by_class_directory() {
        let root = tempfile::tempdir().unwrap();
        fs::create_dir_all(root.path().join("wlx0123/wireless")).unwrap();
        assert_eq!(find_wifi_in(root.path()).unwrap(), "wlx0123");
    }
}
