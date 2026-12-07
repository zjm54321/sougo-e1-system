//! Atomic Minimal Mode settings, also editable by the Standard Mode UI.

use std::fs;
use std::path::Path;

use serde::{Deserialize, Serialize};

use crate::{storage, Error, Result};

/// Device-wide Minimal Mode configuration location.
pub fn minimal_config_path_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::State, "minimal_rec.json") }

/// Independently select the archival and processed streams.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "snake_case")]
pub enum SavePolicy {
    /// Save mono/stereo frontend output.
    ProcessedOnly,
    /// Preserve all eight native channels.
    #[default]
    #[serde(rename = "raw_8ch_only")]
    Raw8chOnly,
    /// Save both streams.
    Dual,
}

impl SavePolicy {
    /// Whether processed audio is enabled.
    pub fn processed(self) -> bool {
        matches!(self, Self::ProcessedOnly | Self::Dual)
    }
    /// Whether unmodified eight-channel audio is enabled.
    pub fn raw(self) -> bool {
        matches!(self, Self::Raw8chOnly | Self::Dual)
    }
}

/// Frontend scene policy.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "snake_case")]
pub enum DspMode {
    /// Track a dominant voice automatically.
    #[default]
    Auto,
    /// Focus on a single speaker.
    SingleVoice,
    /// Wider conference pickup.
    Conference,
    /// Preserve music dynamics; disable voice filtering/AGC.
    MusicLive,
    /// Unenhanced output.
    Raw,
}

/// Persisted mono-only post-filter selection. No implicit backend fallback.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "snake_case")]
pub enum DenoiserBackend {
    /// Preserve spatial output.
    Off,
    /// Official streaming GTCRN, native 16 kHz.
    Gtcrn,
    /// Specialized allocation-free pure-Rust GTCRN, native 16 kHz.
    GtcrnNative,
    /// Official DeepFilterNet3 low-latency model, native 48 kHz.
    #[serde(rename = "deep_filter_net3_ll")]
    DeepFilterNet3Ll,
    /// Allocation-free pure-Rust DeepFilterNet3-LL, native 48 kHz.
    Dfn3Native,
    /// Official FastEnhancer-T, native 48 kHz.
    FastEnhancerT48k,
    /// Official FastEnhancer-B, native 48 kHz.
    FastEnhancerB48k,
    /// Official FastEnhancer-B DNS, native 16 kHz.
    FastEnhancerB16k,
    /// Official streaming UL-UNAS DNS3, native 16 kHz.
    UlUnas16k,
    /// Traditional low-cost filter; preserves previous configuration behavior.
    #[default]
    Wiener,
}

/// Serializable DSP settings shared by settings clients and the recording core.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(default)]
pub struct DspConfig {
    /// Mono post-filter selection.
    pub denoiser_backend: DenoiserBackend,
}

/// Durable settings with low-CPU archival defaults.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct MinimalRecConfig {
    /// 16000, 48000 or 96000.
    pub sample_rate_hz: u32,
    /// Enabled output streams.
    pub save_policy: SavePolicy,
    /// libFLAC compression 0..=8, default 2.
    pub flac_level: u8,
    /// Scene policy for the shared frontend.
    pub dsp_mode: DspMode,
    /// User-selectable mono denoiser, independent of scene policy.
    pub denoiser_backend: DenoiserBackend,
    /// Maximum segment duration in seconds.
    pub segment_secs: u32,
}

impl Default for MinimalRecConfig {
    fn default() -> Self {
        Self {
            sample_rate_hz: 48000,
            save_policy: SavePolicy::Raw8chOnly,
            flac_level: 2,
            dsp_mode: DspMode::Auto,
            denoiser_backend: DenoiserBackend::Wiener,
            segment_secs: 600,
        }
    }
}

impl MinimalRecConfig {
    /// Reject unsupported rates, compression levels and zero-length segments.
    pub fn validate(&self) -> Result<()> {
        if !matches!(self.sample_rate_hz, 16000 | 48000 | 96000) {
            return Err(Error::Invalid(
                "sample_rate_hz must be 16000, 48000 or 96000".into(),
            ));
        }
        if self.flac_level > 8 {
            return Err(Error::Invalid("flac_level must be 0..=8".into()));
        }
        if self.segment_secs == 0 {
            return Err(Error::Invalid("segment_secs must be positive".into()));
        }
        Ok(())
    }

    /// Missing files use defaults; malformed existing files return an error.
    pub fn load(path: impl AsRef<Path>) -> Result<Self> {
        let config = match fs::read(path) {
            Ok(bytes) => serde_json::from_slice(&bytes)?,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => Self::default(),
            Err(error) => return Err(error.into()),
        };
        config.validate()?;
        Ok(config)
    }

    /// Persist through temporary-file fsync, atomic rename and directory fsync.
    pub fn save(&self, path: impl AsRef<Path>) -> Result<()> {
        self.validate()?;
        let path = path.as_ref();
        let parent = path
            .parent()
            .ok_or_else(|| Error::Invalid("config has no parent".into()))?;
        fs::create_dir_all(parent)?;
        storage::atomic_json(path, self)
    }

    /// Load the device-wide configuration.
    pub fn load_default_path() -> Result<Self> {
        Self::load(minimal_config_path_path())
    }

    /// Save the device-wide configuration.
    pub fn save_default_path(&self) -> Result<()> {
        self.save(minimal_config_path_path())
    }
}
