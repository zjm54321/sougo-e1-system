//! Typed command-line and build-profile contracts.
use std::{ffi::OsString, fmt, path::PathBuf};

use clap::{Args, Parser, Subcommand, ValueEnum};
use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Default, Deserialize, PartialEq, Eq, Serialize, ValueEnum)]
#[serde(rename_all = "lowercase")]
pub enum Profile {
    #[default]
    Debug,
    Release,
}

impl Profile {
    pub fn build_type(self) -> &'static str {
        match self {
            Self::Debug => "userdebug",
            Self::Release => "user",
        }
    }
}

impl fmt::Display for Profile {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Debug => "debug",
            Self::Release => "release",
        })
    }
}

#[derive(Debug, Parser)]
#[command(name = "xtask", about = "Native rootless E1 firmware build orchestrator")]
pub struct Cli {
    #[arg(long, global = true)]
    pub repo: Option<PathBuf>,
    #[arg(long, global = true, env = "E1_WORK_DIR")]
    pub work: Option<PathBuf>,
    #[arg(long, global = true, env = "E1_OUT_DIR")]
    pub out: Option<PathBuf>,
    #[command(subcommand)]
    pub command: Command,
}

#[derive(Debug, Subcommand)]
pub enum Command {
    /// Run the complete host Cargo workspace test suite.
    Test(ForwardArgs),
    /// Launch the desktop UI preview.
    Preview(ForwardArgs),
    /// Fetch the exact upstream Git commits recorded in flake.lock.
    Fetch { #[arg(long)] dry_run: bool },
    /// Remove only the explicitly configured work/output trees.
    Clean,
    /// Build/stage all device Rust applications and native C externals.
    Packages(RootfsArgs),
    Version(VersionArgs),
    Kernel(KernelArgs),
    Uboot(UbootArgs),
    Rootfs(RootfsArgs),
    Ota(OtaArgs),
    Gpt(GptArgs),
    /// Build the Windows net48 flasher outside its source directory.
    Flasher,
    /// Package the clean A/B layout and images for E1Flasher.
    FlashBundle,
    #[command(name = "__filesystem", hide = true)]
    Filesystem(FilesystemArgs),
}

#[derive(Debug, Args)]
pub struct ForwardArgs {
    #[arg(last = true)]
    pub args: Vec<OsString>,
}

#[derive(Clone, Copy, Debug, Default, ValueEnum)]
pub enum VersionFormat {
    #[default]
    Json,
    Plain,
    Tag,
}

#[derive(Debug, Args)]
pub struct VersionArgs {
    #[arg(long, value_enum, default_value = "debug", env = "E1_PROFILE")]
    pub profile: Profile,
    #[arg(long, value_enum, default_value = "json")]
    pub format: VersionFormat,
    #[arg(long, env = "E1_DATE_YYMMDD")]
    pub date: Option<String>,
}

#[derive(Debug, Args)]
pub struct KernelArgs {
    #[arg(long)]
    pub clean: bool,
    #[arg(long, default_value = "4", env = "JOBS", value_parser = clap::value_parser!(u32).range(1..))]
    pub jobs: u32,
    #[arg(long, env = "E1_KERNEL_SRC")]
    pub source: Option<PathBuf>,
}

#[derive(Debug, Args)]
pub struct UbootArgs {
    #[arg(long, value_enum, default_value = "spl-ab")]
    pub mode: UbootMode,
    /// Pristine or patched mainline U-Boot checkout from flake.lock.
    #[arg(long, env = "E1_UBOOT_SRC")]
    pub source: Option<PathBuf>,
    /// Stock BL31 ELF; PT_LOAD segments are extracted without Python helpers.
    #[arg(long, env = "BL31")]
    pub bl31: Option<PathBuf>,
    /// RK3308 DDR init binary for mkimage rksd (required only for spl-ab).
    #[arg(long, env = "E1_DDR")]
    pub ddr: Option<PathBuf>,
    #[arg(long, default_value = "4", env = "JOBS", value_parser = clap::value_parser!(u32).range(1..))]
    pub jobs: u32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, ValueEnum)]
pub enum UbootMode {
    StockIdb,
    #[default]
    SplAb,
}

#[derive(Debug, Args)]
pub struct RootfsArgs {
    #[arg(long, value_enum, default_value = "debug", env = "E1_PROFILE")]
    pub profile: Profile,
    #[arg(long, default_value = "https://dl-cdn.alpinelinux.org/alpine/edge")]
    pub repository: String,
    /// Stage already-built musl binaries instead of invoking Cargo and C builds.
    #[arg(long)]
    pub prebuilt: bool,
}

#[derive(Debug, Args)]
pub struct OtaArgs {
    #[arg(long, value_enum, default_value = "debug", env = "E1_PROFILE")]
    pub profile: Profile,
    #[arg(long, env = "RAUC_SIGNING_KEY")]
    pub key: Option<PathBuf>,
    #[arg(long, env = "RAUC_SIGNING_CERT")]
    pub cert: Option<PathBuf>,
    #[arg(long, env = "UBOOT_ELF")]
    pub uboot_elf: Option<PathBuf>,
}

#[derive(Clone, Copy, Debug, Default, ValueEnum)]
pub enum Layout {
    #[default]
    Clean,
    LegacyAb,
}

#[derive(Debug, Args)]
pub struct GptArgs {
    #[arg(long, value_enum, default_value = "clean")]
    pub layout: Layout,
    #[arg(long, default_value = "60620800")]
    pub sectors: u64,
}

#[derive(Debug, Args)]
pub struct FilesystemArgs {
    #[arg(long)]
    pub stage: PathBuf,
    #[arg(long)]
    pub image: PathBuf,
    #[arg(long)]
    pub label: String,
    #[arg(long)]
    pub bytes: u64,
    #[arg(long, value_enum)]
    pub profile: Profile,
    #[arg(long)]
    pub boot: bool,
}
