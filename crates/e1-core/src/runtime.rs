use crate::linux;
use anyhow::{Context, Result, bail};
use serde::Serialize;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::os::fd::AsRawFd;
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;
use std::process::{Command, ExitCode};

pub fn atomic(path: &Path, mode: u32, bytes: &[u8]) -> Result<()> {
    let parent = path.parent().context("missing parent directory")?;
    fs::create_dir_all(parent)?;
    let mut tmp = tempfile::Builder::new()
        .prefix(".e1-")
        .permissions(std::os::unix::fs::PermissionsExt::from_mode(mode))
        .tempfile_in(parent)?;
    tmp.write_all(bytes)?;
    tmp.as_file().sync_all()?;
    tmp.persist(path)?;
    File::open(parent)?.sync_all()?;
    Ok(())
}

pub fn json_file(path: &Path, value: &impl Serialize) -> Result<()> {
    let mut data = serde_json::to_vec(value)?;
    data.push(b'\n');
    atomic(path, 0o644, &data)
}

pub fn optional_text(path: impl AsRef<Path>) -> Result<Option<String>> {
    let path = path.as_ref();
    match fs::read_to_string(path) {
        Ok(data) => Ok(Some(data)),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(error) => Err(error).with_context(|| path.display().to_string()),
    }
}

pub fn remove(path: impl AsRef<Path>) -> Result<()> {
    match fs::remove_file(path) {
        Ok(()) => Ok(()),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(error.into()),
    }
}

pub fn lock(path: &Path, nonblocking: bool) -> Result<File> {
    fs::create_dir_all(path.parent().context("missing lock parent")?)?;
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .mode(0o600)
        .open(path)?;
    let flags = libc::LOCK_EX | if nonblocking { libc::LOCK_NB } else { 0 };
    // File owns a CLOEXEC descriptor; the lock ends when it is dropped.
    linux::cvt(unsafe { libc::flock(file.as_raw_fd(), flags) })?;
    Ok(file)
}

pub fn output(cmd: &mut Command) -> Result<String> {
    let result = cmd
        .env("LC_ALL", "C")
        .env("TERM", "dumb")
        .output()
        .with_context(|| cmd.get_program().to_string_lossy().into_owned())?;
    if !result.status.success() {
        let stderr = String::from_utf8_lossy(&result.stderr);
        let stdout = String::from_utf8_lossy(&result.stdout);
        let diagnostic = if stderr.trim().is_empty() {
            stdout.trim()
        } else {
            stderr.trim()
        };
        bail!("{:?}: {} ({diagnostic})", cmd.get_program(), result.status)
    }
    Ok(String::from_utf8_lossy(&result.stdout).into_owned())
}

pub fn cmd(program: &str, args: &[&str]) -> Result<String> {
    output(Command::new(program).args(args))
}

pub fn timed(seconds: u32, program: &str, args: &[&str]) -> Result<String> {
    output(
        Command::new("timeout")
            .args(["-k", "2"])
            .arg(seconds.to_string())
            .arg(program)
            .args(args),
    )
}

pub fn on_off(arg: &str) -> Result<bool> {
    match arg {
        "on" => Ok(true),
        "off" => Ok(false),
        _ => bail!("expected on or off"),
    }
}

pub fn json_cli(result: Result<serde_json::Value>) -> ExitCode {
    match result {
        Ok(value) => {
            println!("{value}");
            ExitCode::SUCCESS
        }
        Err(error) => {
            println!(
                "{}",
                serde_json::json!({"ok": false, "message": format!("{error:#}")})
            );
            ExitCode::FAILURE
        }
    }
}
/// Readiness marker removed when its owning service exits.
pub struct Marker(std::path::PathBuf);
impl Marker {
    pub fn new(path: &str) -> anyhow::Result<Self> {
        atomic(std::path::Path::new(path), 0o644, b"")?;
        Ok(Self(path.into()))
    }
}
impl Drop for Marker {
    fn drop(&mut self) {
        let _ = remove(&self.0);
    }
}
#[derive(Clone, Debug)]
pub struct Paths {
    pub state_dir: std::path::PathBuf,
    pub runtime_dir: std::path::PathBuf,
    pub config_dir: std::path::PathBuf,
    pub prefix_dir: std::path::PathBuf,
    pub os_release: std::path::PathBuf,
}
impl Paths {
    pub fn load() -> Self {
        let defaults = crate::Board::load().expect("invalid board manifest").paths;
        let value = |name: &str, default: std::path::PathBuf| std::env::var_os(name).map(std::path::PathBuf::from).unwrap_or(default);
        Self {
            state_dir: value("E1_STATE_DIR", defaults.state_dir),
            runtime_dir: value("E1_RUNTIME_DIR", defaults.runtime_dir),
            config_dir: value("E1_CONFIG_DIR", defaults.config_dir),
            prefix_dir: value("E1_PREFIX_DIR", defaults.prefix_dir),
            os_release: value("E1_OS_RELEASE", defaults.os_release),
        }
    }
    pub fn socket(&self) -> std::path::PathBuf { self.runtime_dir.join("system-server.sock") }
    pub fn recordings(&self) -> std::path::PathBuf { self.state_dir.join("recordings") }
    pub fn recorder_config(&self) -> std::path::PathBuf { self.state_dir.join("recorder_config.json") }
    pub fn ui_ready(&self) -> std::path::PathBuf { self.runtime_dir.join("ui-ready") }
    pub fn bootanim_active(&self) -> std::path::PathBuf { self.runtime_dir.join("bootanim.active") }
    pub fn bootanim_done(&self) -> std::path::PathBuf { self.runtime_dir.join("bootanim.done") }
    pub fn build_prop(&self) -> std::path::PathBuf { self.config_dir.join("build.prop") }
    pub fn os_release(&self) -> &std::path::Path { &self.os_release }
    pub fn bin(&self) -> std::path::PathBuf { self.prefix_dir.join("bin") }
}
static PATHS: std::sync::LazyLock<Paths> = std::sync::LazyLock::new(Paths::load);
pub fn paths() -> &'static Paths { &PATHS }

#[derive(Clone, Copy, Hash, PartialEq, Eq)]
pub enum PathRoot { State, Runtime, Config, Prefix, Etc, VarLib }
/// Cache immutable board-derived paths for APIs that accept borrowed string argv.
/// Each key is a compiled-in suffix; storage is bounded by the program's paths.
pub fn fhs(root: PathRoot, suffix: &'static str) -> &'static str {
    static CACHE: std::sync::LazyLock<std::sync::Mutex<std::collections::HashMap<(PathRoot, &'static str), &'static str>>> = std::sync::LazyLock::new(Default::default);
    let mut cache = CACHE.lock().expect("runtime path cache poisoned");
    cache.entry((root, suffix)).or_insert_with(|| {
        let paths = paths();
        let directory = match root {
            PathRoot::State => paths.state_dir.clone(), PathRoot::Runtime => paths.runtime_dir.clone(),
            PathRoot::Config | PathRoot::Etc => paths.config_dir.clone(), PathRoot::Prefix => paths.prefix_dir.clone(),
            PathRoot::VarLib => crate::Board::load().expect("invalid system paths").paths.system_state_dir,
        };
        Box::leak(directory.join(suffix).to_string_lossy().into_owned().into_boxed_str())
    })
}
pub fn run_dir() -> &'static str { fhs(PathRoot::Runtime, "") }
pub fn state_dir() -> &'static str { fhs(PathRoot::State, "") }
pub fn system_socket() -> &'static str { fhs(PathRoot::Runtime, "system-server.sock") }
pub fn recordings_dir() -> &'static str { fhs(PathRoot::State, "recordings") }
pub fn config_dir() -> &'static str { fhs(PathRoot::State, "config") }
pub fn usb_dir() -> &'static str { fhs(PathRoot::State, "usb") }
pub fn ota_dir() -> &'static str { fhs(PathRoot::State, "ota") }
pub fn build_prop() -> &'static str { fhs(PathRoot::Config, "build.prop") }
pub fn bin_dir() -> &'static str { fhs(PathRoot::Prefix, "bin") }
