//! Nix and non-Nix builds resolve the same immutable Git objects from flake.lock.
use anyhow::{Context, Result, bail, ensure};
use serde_json::Value;
use serde::Deserialize;
use std::{fs, path::PathBuf, process::Command};
use crate::common::{self, Paths};
pub struct LockedSource { pub url: String, pub rev: String, pub submodules: bool }
#[derive(Deserialize)]
pub struct Vendor { pub path: String, pub url: String, pub rev: String }
pub fn vendors(paths: &Paths) -> Result<Vec<Vendor>> {
    Ok(serde_json::from_slice(&fs::read(paths.repo.join("packages/adbd/vendor.json"))?)?)
}
pub fn locked(paths: &Paths, input: &str) -> Result<LockedSource> {
    let lock: Value = serde_json::from_slice(&fs::read(paths.repo.join("flake.lock"))?)?;
    let root = lock["root"].as_str().context("flake.lock root missing")?;
    let reference = &lock["nodes"][root]["inputs"][input];
    let id = reference.as_str().or_else(|| reference.as_array().and_then(|array| array.last()?.as_str())).with_context(|| format!("flake.lock has no {input} input; run nix flake lock"))?;
    let source = &lock["nodes"][id]["locked"];
    let rev = source["rev"].as_str().context("locked Git revision missing")?;
    ensure!(rev.len() == 40 && rev.bytes().all(|byte| byte.is_ascii_hexdigit()), "invalid locked Git revision");
    let url = match source["type"].as_str() {
        Some("github") => format!("https://github.com/{}/{}.git", source["owner"].as_str().context("owner missing")?, source["repo"].as_str().context("repo missing")?),
        Some("git") => source["url"].as_str().context("Git URL missing")?.to_owned(),
        _ => bail!("input {input} is not a locked Git source"),
    };
    Ok(LockedSource { url, rev: rev.into(), submodules: source["submodules"].as_bool().unwrap_or(false) })
}
pub fn source(paths: &Paths, input: &str, variable: &str) -> PathBuf {
    std::env::var_os(variable).map(PathBuf::from).unwrap_or_else(|| paths.work.join("sources").join(input))
}
pub fn run(paths: &Paths, dry_run: bool) -> Result<()> {
    for input in ["linux-rockchip", "u-boot", "umtprd", "adbd", "odas"] {
        let source = locked(paths, input)?;
        let destination = paths.work.join("sources").join(input);
        checkout(input, &source, &destination, dry_run)?;
    }
    for vendor in vendors(paths)? {
        let destination = paths.work.join("sources/adbd").join(common::relative_path(&vendor.path)?);
        checkout(&vendor.path, &LockedSource { url: vendor.url, rev: vendor.rev, submodules: false }, &destination, dry_run)?;
    }
    Ok(())
}
fn checkout(input: &str, source: &LockedSource, destination: &std::path::Path, dry_run: bool) -> Result<()> {
        println!("{input}: {} @ {} -> {}", source.url, source.rev, destination.display());
        if dry_run { return Ok(()); }
        if destination.join(".git").exists() {
            ensure!(destination.join(".git").exists(), "{} exists and is not a checkout", destination.display());
            ensure!(common::text(Command::new("git").arg("-C").arg(&destination).args(["status", "--porcelain"]))?.is_empty(), "refusing to modify a dirty source checkout");
        } else {
            ensure!(!destination.exists() || fs::read_dir(destination)?.next().is_none(), "refusing to replace non-checkout source {}", destination.display());
            fs::create_dir_all(&destination)?;
            common::run(Command::new("git").arg("init").arg(&destination))?;
            common::run(Command::new("git").arg("-C").arg(&destination).args(["remote", "add", "origin", &source.url]))?;
        }
        ensure!(common::text(Command::new("git").arg("-C").arg(&destination).args(["remote", "get-url", "origin"]))? == source.url, "source remote differs from flake.lock");
        common::run(Command::new("git").arg("-C").arg(&destination).args(["fetch", "--depth=1", "origin", &source.rev]))?;
        common::run(Command::new("git").arg("-C").arg(&destination).args(["checkout", "--detach", &source.rev]))?;
        if source.submodules { common::run(Command::new("git").arg("-C").arg(&destination).args(["submodule", "update", "--init", "--recursive"]))?; }
        ensure!(common::text(Command::new("git").arg("-C").arg(destination).args(["rev-parse", "HEAD"]))? == source.rev, "checkout differs from flake.lock");
    Ok(())
}
