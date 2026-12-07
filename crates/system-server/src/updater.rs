use anyhow::{Context, Result, bail, ensure};
use reqwest::blocking::{Client, Response};
use serde::Deserialize;
use serde_json::{Value, json};
use crate::{cmd, json_file, lock, optional_text, timed};
use std::fs;
use std::io::Read;
use std::path::Path;
 
use std::time::Duration;

const REPO: &str = "zjm54321/sougo-e1-system";
fn status_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "ota-status.json") }
fn legacy_status_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "ota_status.json") }

#[derive(Debug, PartialEq, Eq, PartialOrd, Ord)]
struct Build(u32, u32);

fn build(tag: &str) -> Result<Build> {
    let tag = tag
        .strip_prefix("SE1A.")
        .context("expected SE1A.YYMMDD.NNN")?;
    let (date, seq) = tag.split_once('.').context("expected SE1A.YYMMDD.NNN")?;
    ensure!(
        date.len() == 6
            && seq.len() == 3
            && date.bytes().chain(seq.bytes()).all(|b| b.is_ascii_digit()),
        "expected SE1A.YYMMDD.NNN"
    );
    let y = date[..2].parse::<i32>()?;
    let m = date[2..4].parse()?;
    let d = date[4..].parse()?;
    ensure!(
        chrono::NaiveDate::from_ymd_opt(2000 + y, m, d).is_some(),
        "invalid OTA date"
    );
    Ok(Build(date.parse()?, seq.parse()?))
}

#[derive(Deserialize)]
struct Asset {
    name: String,
    size: u64,
    browser_download_url: String,
    digest: Option<String>,
}
#[derive(Deserialize)]
struct Release {
    tag_name: String,
    body: Option<String>,
    assets: Vec<Asset>,
}

fn get(client: &Client, url: &str) -> Result<Response> {
    ensure!(url.starts_with("https://"), "OTA URLs must use HTTPS");
    Ok(client.get(url).send()?.error_for_status()?)
}

fn install_target(target: &str) -> Result<String> {
    if target.starts_with("https://") {
        let url = reqwest::Url::parse(target)?;
        ensure!(url.path().ends_with(".raucb"), "OTA URL must point to a .raucb bundle");
        return Ok(target.to_owned());
    }
    ensure!(!target.contains("://"), "OTA URLs must use HTTPS");
    let path = Path::new(target).canonicalize().context("offline RAUC bundle unavailable")?;
    ensure!(path.is_file() && path.extension().is_some_and(|ext| ext == "raucb"),
        "offline OTA requires a local .raucb file");
    Ok(path.to_str().context("non-UTF-8 offline bundle path")?.to_owned())
}

fn release_bundle(assets: &[Asset]) -> Result<&Asset> {
    assets.iter().find(|asset| asset.name.ends_with(".raucb") && !asset.name.ends_with("-full.raucb"))
        .or_else(|| assets.iter().find(|asset| asset.name.ends_with(".raucb")))
        .context("latest release has no .raucb asset")
}

fn publish(value: &Value) -> Result<()> {
    json_file(Path::new(status_path()), value)?;
    json_file(Path::new(legacy_status_path()), value)
}

fn install(target: &str, status: &mut Value) -> Result<()> {
    let target = install_target(target)?;
    status["state"] = json!("installing");
    status["transport"] = json!(if target.starts_with("https://") { "http-range" } else { "local" });
    status["progress_pct"] = json!(0);
    publish(status)?;
    // RAUC verifies the signed verity bundle. Passing the URL directly lets
    // its native adaptive installer fetch changed blocks instead of the full file.
    cmd("rauc", &["install", &target])?;
    status["state"] = json!("reboot_required");
    status["progress_pct"] = json!(100);
    publish(status)?;
    Ok(())
}

fn initial() -> Result<Value> {
    let props = fs::read_to_string(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Config, "build.prop"))?;
    let build = props
        .lines()
        .find_map(|l| l.strip_prefix("ro.e1.build.id="))
        .context("missing ro.e1.build.id")?;
    let slot = timed(10, "rauc", &["status", "--output-format=json"])
        .ok()
        .and_then(|s| serde_json::from_str::<Value>(&s).ok())
        .and_then(|v| v.get("booted").cloned());
    Ok(
        json!({"state": "idle", "current_build": build, "repo": REPO, "rauc_slot": slot, "progress_pct": 0}),
    )
}

fn release(action: &str, status: &mut Value) -> Result<()> {
    let client = Client::builder()
        .https_only(true)
        .connect_timeout(Duration::from_secs(15))
        .timeout(Duration::from_secs(3600))
        .user_agent("E1E1-OTA/1.0")
        .build()?;
    let api = format!("https://api.github.com/repos/{REPO}/releases/latest");
    let mut data = Vec::new();
    const MAX_METADATA: u64 = 2 * 1024 * 1024;
    get(&client, &api)?
        .take(MAX_METADATA + 1)
        .read_to_end(&mut data)?;
    ensure!(
        data.len() as u64 <= MAX_METADATA,
        "release metadata too large"
    );
    let release: Release = serde_json::from_slice(&data)?;
    let current = status["current_build"]
        .as_str()
        .context("missing current build")?;
    let newer = build(&release.tag_name)? > build(current)?;
    let bundle = release_bundle(&release.assets)?;
    ensure!(bundle.size != 0, "empty release bundle");
    let exact = format!("{}.sha256", bundle.name);
    let sidecar = release
        .assets
        .iter()
        .find(|a| a.name == exact)
        .or_else(|| release.assets.iter().find(|a| a.name == "SHA256SUMS.txt"))
        .or_else(|| release.assets.iter().find(|a| a.name.ends_with(".sha256")));
    status["latest_build"] = json!(release.tag_name);
    status["release_notes"] = json!(release.body.unwrap_or_default());
    status["download_url"] = json!(bundle.browser_download_url);
    status["asset_name"] = json!(bundle.name);
    status["size"] = json!(bundle.size);
    status["sha256_url"] = json!(sidecar.map(|a| &a.browser_download_url));
    status["sha256"] = json!(bundle.digest);
    status["state"] = json!(if newer { "available" } else { "up_to_date" });
    publish(status)?;
    if action == "install" && newer {
        install(&bundle.browser_download_url, status)?;
        cmd("/sbin/reboot", &[])?;
    }
    Ok(())
}

pub fn run(args: &[&str], value: &mut Value) -> Result<()> { let action = match args {
    [] | ["status"] | ["status", "--json"] => "status",
    ["check"] | ["check", "--json"] => "check",
    ["install"] | ["install", _] => "install",
    _ => bail!("usage: system-server update check --json | status --json | install [local.raucb]"),
};
if action == "status" {
    if let Some(status) = optional_text(status_path())? {
        *value = serde_json::from_str(&status)?;
    } else {
        *value = initial()?;
    }
    return Ok(());
}
let _lock =
    lock(Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "ota.lock")), true).context("another OTA operation is active")?;
let result = initial().and_then(|initial| {
    *value = initial;
    if let ["install", path] = args {
        install(path, value)?;
        cmd("/sbin/reboot", &[]).map(drop)
    } else {
        release(action, value)
    }
});
if let Err(error) = &result {
    value["state"] = json!("error");
    value["error"] = json!(format!("{error:#}"));
    publish(value)?;
}
result }

 

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn numeric_builds_sort_by_date_then_sequence() {
        assert!(build("SE1A.261207.001").unwrap() > build("SE1A.261206.999").unwrap());
        assert!(build("SE1A.261207.010").unwrap() > build("SE1A.261207.009").unwrap());
        assert!(build("SE1A.260230.011").is_err());
    }

    #[test]
    fn online_target_passes_https_bundle_directly_to_rauc() {
        let url = "https://github.com/zjm54321/sougo-e1-system/releases/download/SE1A.261207.001/e1.raucb";
        assert_eq!(install_target(url).unwrap(), url);
        assert!(install_target("http://example.com/update.raucb").is_err());
    }

    #[test]
    fn offline_target_is_a_local_bundle_without_network_lookup() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("offline.raucb");
        fs::write(&path, b"local signed bundle").unwrap();
        assert_eq!(install_target(path.to_str().unwrap()).unwrap(), path.canonicalize().unwrap().to_str().unwrap());
    }

    #[test]
    fn online_release_prefers_adaptive_over_full_bundle() {
        let assets: Vec<Asset> = serde_json::from_value(json!([
            {"name": "e1-build-full.raucb", "size": 100, "browser_download_url": "https://example.com/full.raucb"},
            {"name": "e1-build.raucb", "size": 100, "browser_download_url": "https://example.com/adaptive.raucb"}
        ])).unwrap();
        assert_eq!(release_bundle(&assets).unwrap().name, "e1-build.raucb");
    }
}
