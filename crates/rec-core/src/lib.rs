//! Shared Standard/Minimal recording core, independent of UI and capture devices.
//!
//! PCM passed to the encoder is signed, right-aligned 24-bit interleaved `i32`.
//! Archive raw capture **before** calibration or DSP. See [`session::Session`] and
//! [`array_dsp::ArrayDsp`] for the two independent paths.

pub mod array_dsp;
pub mod config;
pub mod denoiser;
#[cfg(feature = "dfn3-native")]
pub mod dfn3_native;
#[cfg(feature = "fastenhancer-native")]
pub mod fastenhancer_native;
#[cfg(feature = "flac")]
pub mod flac_writer;
#[cfg(feature = "gtcrn-native")]
pub mod gtcrn_native;
#[cfg(any(feature = "fastenhancer-native", feature = "ulunas-native"))]
mod native_audio;
#[cfg(feature = "native-flac")]
mod native_flac;
#[cfg(any(feature = "fastenhancer-native", feature = "ulunas-native"))]
mod native_graph;
pub mod odas;
#[cfg(all(feature = "all-native-denoisers", target_os = "linux"))]
pub mod recorder;
#[cfg(feature = "flac")]
pub mod session;
mod storage;
#[cfg(all(
    feature = "onnx",
    any(feature = "fastenhancer-native", feature = "ulunas-native")
))]
pub mod streaming_reference;
#[cfg(feature = "ulunas-native")]
pub mod ulunas_native;

/// Errors preserve I/O, serialization and encoder failures for the caller.
#[derive(Debug, thiserror::Error)]
pub enum Error {
    /// Filesystem failure.
    #[error(transparent)]
    Io(#[from] std::io::Error),
    /// Malformed metadata/configuration.
    #[error(transparent)]
    Json(#[from] serde_json::Error),
    /// Invalid audio format, configuration or input.
    #[error("invalid input: {0}")]
    Invalid(String),
    /// libFLAC initialization/processing/finalization failure.
    #[error("libFLAC: {0}")]
    Flac(String),
    /// Operation incompatible with session lifecycle.
    #[error("invalid session state: {0}")]
    State(&'static str),
    /// Stored segment disagrees with committed metadata.
    #[error("corrupt recording: {0}")]
    Corrupt(String),
    /// Model import, operator, shape or inference failure.
    #[error("denoiser: {0}")]
    Denoiser(String),
}

/// Recording-core result.
pub type Result<T> = std::result::Result<T, Error>;

/// Convert MSB-aligned 24-bit ALSA S32_LE words to encoder PCM.
///
/// The capture adapter must confirm the driver's alignment; use right-aligned
/// samples directly when that is what the driver supplies.
pub fn s32_msb_to_pcm24(input: &[i32], output: &mut [i32]) -> Result<()> {
    if input.len() != output.len() {
        return Err(Error::Invalid(
            "PCM conversion buffer lengths differ".into(),
        ));
    }
    for (source, destination) in input.iter().zip(output) {
        *destination = *source >> 8;
    }
    Ok(())
}
