use anyhow::{Context, Result, ensure};
use serde::Deserialize;
use std::{fs, path::Path};

pub const DEFAULT_BOARD: &str = include_str!("../../../board/rk3308-e1.toml");

#[derive(Clone, Debug, Deserialize)]
pub struct Board {
    pub board_id: String,
    pub model: String,
    pub hostname: String,
    pub bt_alias: String,
    pub ota_repo: String,
    pub rauc_compatible: String,
    pub user: String,
    pub paths: FhsPaths,
    pub storage: Storage,
    pub usb: Usb,
    pub audio: Audio,
    pub display: Display,
}
#[derive(Clone, Debug, Deserialize)]
pub struct FhsPaths {
    pub state_dir: std::path::PathBuf,
    pub runtime_dir: std::path::PathBuf,
    pub config_dir: std::path::PathBuf,
    pub prefix_dir: std::path::PathBuf,
    pub system_state_dir: std::path::PathBuf,
    pub os_release: std::path::PathBuf,
}
#[derive(Clone, Debug, Deserialize)]
pub struct Storage {
    pub sector_bytes: u64,
    pub disk_sectors: u64,
    pub idb_guard_lba: [u64; 2],
    pub trust_guard_lba: [u64; 2],
    pub uboot_env_offsets: [u64; 2],
    pub uboot_env_size: u64,
    pub partitions: Vec<Partition>,
}
#[derive(Clone, Debug, Deserialize)]
pub struct Partition {
    pub label: String,
    pub first_lba: u64,
    #[serde(default)]
    pub sectors: u64,
    #[serde(default)]
    pub grow: bool,
    pub rauc_class: Option<String>,
    pub bootname: Option<String>,
}
#[derive(Clone, Debug, Deserialize)]
pub struct Usb {
    pub loader: String,
    pub maskrom: String,
    pub gadget_composite: String,
    pub gadget_audio: String,
}
#[derive(Clone, Debug, Deserialize)]
pub struct Audio {
    pub capture_card_match: String,
    pub playback_card_match: String,
    pub pdm_extent_mm: [f32; 2],
    pub mic_geometry: Vec<Microphone>,
}
#[derive(Clone, Debug, Deserialize)]
pub struct Microphone {
    pub channel: usize,
    pub kind: String,
    pub position_mm: [f32; 3],
    pub measured: bool,
}
#[derive(Clone, Debug, Deserialize)]
pub struct Display {
    pub framebuffer: String,
    pub backlight_class: String,
}
impl Board {
    pub fn load() -> Result<Self> {
        match std::env::var_os("E1_BOARD_CONFIG") {
            Some(path) => Self::from_path(Path::new(&path)),
            None => Self::parse(DEFAULT_BOARD),
        }
    }
    pub fn from_path(path: &Path) -> Result<Self> {
        Self::parse(&fs::read_to_string(path).with_context(|| path.display().to_string())?)
    }
    pub fn parse(text: &str) -> Result<Self> {
        let board: Self = toml::from_str(text)?;
        ensure!(board.storage.sector_bytes == 512, "GPT requires 512-byte sectors");
        ensure!(board.audio.mic_geometry.len() == 8, "board requires six PDM and two AC107 microphones");
        for (channel, mic) in board.audio.mic_geometry.iter().enumerate() {
            ensure!(mic.channel == channel && mic.position_mm.iter().all(|v| v.is_finite()),
                "invalid microphone geometry");
        }
        ensure!(!board.storage.partitions.is_empty(), "empty partition table");
        Ok(board)
    }
    pub fn ota_repo(&self) -> String {
        std::env::var("E1_OTA_REPO").unwrap_or_else(|_| self.ota_repo.clone())
    }
    pub fn partition(&self, label: &str) -> Result<&Partition> {
        self.storage.partitions.iter().find(|p| p.label == label)
            .with_context(|| format!("board partition {label} unavailable"))
    }
    pub fn usb_id(value: &str) -> Result<(u16, u16)> {
        let (vid, pid) = value.split_once(':').context("USB ID must be VID:PID")?;
        Ok((u16::from_str_radix(vid, 16)?, u16::from_str_radix(pid, 16)?))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn manifest_has_complete_ab_storage_and_calibration() {
        let b = Board::parse(DEFAULT_BOARD).unwrap();
        assert_eq!(b.storage.partitions.len(), 8);
        assert_eq!(b.audio.mic_geometry.iter().filter(|m| m.measured).count(), 6);
        assert_eq!(b.storage.uboot_env_offsets, [0x900000, 0x908000]);
    }
}
