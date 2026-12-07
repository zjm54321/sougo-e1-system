//! Process execution, scoped staging and checked binary-format primitives.
use std::{
    ffi::OsStr,
    fs::{self, File, OpenOptions},
    io::{Read, Write},
    os::unix::fs::{symlink, PermissionsExt},
    path::{Component, Path, PathBuf},
    process::Command,
};

use anyhow::{bail, ensure, Context, Result};
use sha2::{Digest, Sha256};

use crate::cli::Cli;

pub struct Paths {
    pub repo: PathBuf,
    pub work: PathBuf,
    pub out: PathBuf,
}

impl Paths {
    pub fn new(cli: &Cli) -> Result<Self> {
        let repo = cli.repo.clone().unwrap_or_else(|| {
            Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
        }).canonicalize().context("locate repository root")?;
        let absolute = |path: PathBuf| if path.is_absolute() { path } else { repo.join(path) };
        Ok(Self {
            work: absolute(cli.work.clone().unwrap_or_else(|| repo.join(".work"))),
            out: absolute(cli.out.clone().unwrap_or_else(|| repo.join("out"))),
            repo,
        })
    }

    pub fn prepare(&self) -> Result<()> {
        fs::create_dir_all(&self.work)?;
        fs::create_dir_all(&self.out)?;
        Ok(())
    }
}

pub fn run(command: &mut Command) -> Result<()> {
    eprintln!("+ {command:?}");
    let status = command.status().with_context(|| format!("execute {command:?}"))?;
    ensure!(status.success(), "{command:?} exited with {status}");
    Ok(())
}

pub fn output(command: &mut Command) -> Result<Vec<u8>> {
    eprintln!("+ {command:?}");
    let result = command.output().with_context(|| format!("execute {command:?}"))?;
    ensure!(result.status.success(), "{command:?} exited with {}: {}",
        result.status, String::from_utf8_lossy(&result.stderr));
    Ok(result.stdout)
}

pub fn text(command: &mut Command) -> Result<String> {
    Ok(String::from_utf8(output(command)?)?.trim().to_owned())
}

/// Use the freestanding compiler behind the native Nix libc wrapper.
pub fn raw_clang() -> Result<PathBuf> {
    let version = text(Command::new(tool(&["CLANG", "CC"], "clang")).arg("--version"))?;
    let directory = version.lines().find_map(|line| line.strip_prefix("InstalledDir: "))
        .context("Clang did not report its installed directory")?;
    let compiler = Path::new(directory).join("clang");
    require_file(&compiler)?;
    Ok(compiler)
}

pub fn tool(variables: &[&str], default: &str) -> PathBuf {
    variables.iter().find_map(std::env::var_os).map(PathBuf::from).unwrap_or_else(|| PathBuf::from(default))
}

pub fn llvm_make_tools(command: &mut Command) {
    for (name, variables, default) in [
        ("HOSTCC", &["HOSTCC", "CLANG", "CC"][..], "clang"),
        ("HOSTCXX", &["HOSTCXX", "CLANGXX", "CXX"][..], "clang++"),
        ("LD", &["LLD", "LD"][..], "ld.lld"),
        ("AR", &["LLVM_AR", "AR"][..], "llvm-ar"),
        ("NM", &["LLVM_NM", "NM"][..], "llvm-nm"),
        ("OBJCOPY", &["LLVM_OBJCOPY", "OBJCOPY"][..], "llvm-objcopy"),
        ("OBJDUMP", &["LLVM_OBJDUMP", "OBJDUMP"][..], "llvm-objdump"),
        ("READELF", &["LLVM_READELF", "READELF"][..], "llvm-readelf"),
        ("STRIP", &["LLVM_STRIP", "STRIP"][..], "llvm-strip"),
    ] {
        command.arg(format!("{name}={}", tool(variables, default).display()));
    }
}

pub fn require_file(path: &Path) -> Result<()> {
    ensure!(path.is_file() && fs::metadata(path)?.len() > 0,
        "required input unavailable: {}", path.display());
    Ok(())
}

pub fn write(path: &Path, bytes: impl AsRef<[u8]>) -> Result<()> {
    ensure!(!fs::symlink_metadata(path).is_ok_and(|m| m.file_type().is_symlink()),
        "refusing redirected output: {}", path.display());
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    fs::write(path, bytes).with_context(|| format!("write {}", path.display()))
}

pub fn install(source: &Path, target: &Path, mode: u32) -> Result<()> {
    require_file(source)?;
    write(target, fs::read(source)?)?;
    fs::set_permissions(target, fs::Permissions::from_mode(mode))?;
    Ok(())
}

pub fn link(target: impl AsRef<OsStr>, destination: &Path) -> Result<()> {
    if let Some(parent) = destination.parent() {
        fs::create_dir_all(parent)?;
    }
    ensure!(fs::symlink_metadata(destination).is_err(),
        "refusing to replace existing path: {}", destination.display());
    symlink(Path::new(target.as_ref()), destination)?;
    Ok(())
}

pub fn relative_path(name: &str) -> Result<PathBuf> {
    let path = Path::new(name.trim_start_matches('/'));
    ensure!(!path.as_os_str().is_empty() && path.components().all(|p| matches!(p, Component::Normal(_))),
        "unsafe staging path: {name}");
    Ok(path.to_owned())
}

pub fn walk(root: &Path) -> Result<Vec<PathBuf>> {
    let mut entries = Vec::new();
    fn visit(root: &Path, entries: &mut Vec<PathBuf>) -> Result<()> {
        for item in fs::read_dir(root)? {
            let path = item?.path();
            let metadata = fs::symlink_metadata(&path)?;
            entries.push(path.clone());
            if metadata.is_dir() {
                visit(&path, entries)?;
            }
        }
        Ok(())
    }
    visit(root, &mut entries)?;
    entries.sort();
    Ok(entries)
}

pub fn copy_tree(source: &Path, destination: &Path) -> Result<()> {
    fs::create_dir_all(destination)?;
    for path in walk(source)? {
        let relative = path.strip_prefix(source)?;
        if relative.components().any(|c| c.as_os_str() == ".git") {
            continue;
        }
        let target = destination.join(relative);
        let metadata = fs::symlink_metadata(&path)?;
        if metadata.is_dir() {
            fs::create_dir_all(&target)?;
        } else if metadata.file_type().is_symlink() {
            link(fs::read_link(&path)?, &target)?;
        } else if metadata.is_file() {
            write(&target, fs::read(&path)?)?;
            // Source inputs can be Nix read-only; only the disposable copy is writable.
            fs::set_permissions(&target, fs::Permissions::from_mode(metadata.permissions().mode() | 0o200))?;
        } else {
            bail!("unsupported source entry: {}", path.display());
        }
    }
    Ok(())
}

/// A new private stage avoids destructive cleanup of shared or source directories.
pub fn stage(parent: &Path, name: &str) -> Result<PathBuf> {
    fs::create_dir_all(parent)?;
    let nonce = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_nanos();
    let path = parent.join(format!("{name}-{}-{nonce}", std::process::id()));
    fs::create_dir(&path)?;
    Ok(path)
}

pub fn sha256_file(path: &Path) -> Result<String> {
    let mut input = File::open(path)?;
    let mut digest = Sha256::new();
    let mut buffer = [0u8; 64 * 1024];
    loop {
        let count = input.read(&mut buffer)?;
        if count == 0 { break; }
        digest.update(&buffer[..count]);
    }
    Ok(format!("{:x}", digest.finalize()))
}

pub fn bytes<const N: usize>(data: &[u8], offset: usize) -> Result<[u8; N]> {
    let end = offset.checked_add(N).context("binary offset overflow")?;
    data.get(offset..end).context("truncated binary field")?.try_into().context("invalid binary field")
}

pub fn u32le(data: &[u8], offset: usize) -> Result<u32> { Ok(u32::from_le_bytes(bytes(data, offset)?)) }
pub fn u64le(data: &[u8], offset: usize) -> Result<u64> { Ok(u64::from_le_bytes(bytes(data, offset)?)) }
pub fn u32be(data: &[u8], offset: usize) -> Result<u32> { Ok(u32::from_be_bytes(bytes(data, offset)?)) }

pub fn slice(data: &[u8], offset: u64, size: u64) -> Result<&[u8]> {
    let start = usize::try_from(offset)?;
    let end = usize::try_from(offset.checked_add(size).context("binary size overflow")?)?;
    data.get(start..end).context("truncated binary payload")
}

pub fn patch(source: &Path, patch: &Path) -> Result<()> {
    require_file(patch)?;
    run(Command::new("patch").current_dir(source).args(["--batch", "--forward", "--dry-run", "-p1", "-i"]).arg(patch))?;
    run(Command::new("patch").current_dir(source).args(["--batch", "--forward", "-p1", "-i"]).arg(patch))
}

pub struct Lock { path: PathBuf }
impl Lock {
    pub fn acquire(path: &Path) -> Result<Self> {
        let mut file = OpenOptions::new().create_new(true).write(true).open(path)
            .with_context(|| format!("build lock {}; another build is active (remove only if its recorded PID is no longer running)", path.display()))?;
        writeln!(file, "{}", std::process::id())?;
        Ok(Self { path: path.to_owned() })
    }
}
impl Drop for Lock {
    fn drop(&mut self) { let _ = fs::remove_file(&self.path); }
}

 
