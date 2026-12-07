//! Release packaging; plans never open a block device or write an IDB.
use std::{fs::{self, File}, io::{self, Write}, path::Path, process::Command};

use anyhow::{ensure, Context, Result};
use serde_json::{json, Value};
use zip::{write::FileOptions, CompressionMethod, ZipWriter};

use crate::{cli::Layout, common::{self, Paths}, gpt, loader, uboot};

pub fn flasher(paths: &Paths) -> Result<()> {
    paths.prepare()?;
    let source = paths.repo.join("tools/flasher");
    common::require_file(&source.join("E1Flasher.csproj"))?;
    if cfg!(windows) {
        common::run(Command::new("powershell.exe")
            .args(["-NoProfile", "-ExecutionPolicy", "Bypass", "-File"])
            .arg(source.join("build.ps1")).arg("-OutputDirectory").arg(&paths.out))?;
    } else {
        common::run(Command::new("dotnet").arg("build").arg(source.join("E1Flasher.csproj"))
            .args(["--configuration", "Release", "--output"]).arg(&paths.out)
            .arg("-p:AutomaticallyUseReferenceAssemblyPackages=true")
            .arg(format!("-p:BaseIntermediateOutputPath={}/flasher-obj/", paths.work.display()))
            .arg(format!("-p:BaseOutputPath={}/flasher-bin/", paths.work.display())))?;
    }
    common::require_file(&paths.out.join("E1Flasher.exe"))?;
    println!("Built {}", paths.out.join("E1Flasher.exe").display());
    Ok(())
}

fn row(name: &str, kind: &str, image: &str, start: u64, sectors: u64, max: u64, hash: &str) -> Value {
    json!({
        "name": name, "kind": kind, "image": image,
        "start_lba": start.to_string(), "sectors": sectors.to_string(),
        "max_sectors": max.to_string(), "sha256": hash, "allow_trust": false
    })
}

fn image_for_partition(name: &str) -> Option<&'static str> {
    match name {
        "uboot_env" => Some("uboot_env.img"),
        "uboot_a" | "uboot_b" => Some("u-boot.itb"),
        "boot_a" | "boot_b" => Some("boot_slot.img"),
        "rootfs_a" | "rootfs_b" => Some("rootfs.img"),
        _ => None,
    }
}

pub fn flash_bundle(paths: &Paths) -> Result<()> {
    paths.prepare()?;
    let _lock = common::Lock::acquire(&paths.work.join("flash-bundle.lock"))?;
    let board = e1_core::Board::load()?;
    let metadata: Value = serde_json::from_slice(&fs::read(paths.out.join("uboot.json"))?)?;
    ensure!(metadata["mode"] == "spl-ab", "flash-bundle requires xtask uboot --mode spl-ab");
    for (field, file) in [("fit_sha256", "u-boot.itb"), ("spl_sha256", "u-boot-spl.bin")] {
        ensure!(metadata[field].as_str() == Some(common::sha256_file(&paths.out.join(file))?.as_str()),
            "U-Boot {file} differs from its build manifest");
    }
    uboot::verify_fit(&fs::read(paths.out.join("u-boot.itb"))?)?;
    let idb = fs::read(paths.out.join("idbloader.img"))?;
    let spl = fs::read(paths.out.join("u-boot-spl.bin"))?;
    let idb_manifest = loader::idb_manifest(&idb, &spl)?;
    ensure!(metadata["idb"] == idb_manifest, "IDB differs from its U-Boot build manifest");
    common::write(&paths.out.join("idbloader.json"), serde_json::to_vec_pretty(&idb_manifest)?)?;

    let partitions = gpt::layout(Layout::Clean, board.storage.disk_sectors)?;
    let (primary, backup) = gpt::generate(&partitions, board.storage.disk_sectors)?;
    common::write(&paths.out.join("gpt_primary.bin"), primary)?;
    common::write(&paths.out.join("gpt_backup.bin"), backup)?;
    let mut entries = Vec::new();
    let mut names = std::collections::BTreeSet::new();
    for partition in &partitions {
        let Some(image) = image_for_partition(&partition.name) else { continue; };
        let path = paths.out.join(image);
        common::require_file(&path)?;
        let sectors = fs::metadata(&path)?.len().div_ceil(board.storage.sector_bytes);
        let max = partition.last_lba - partition.first_lba + 1;
        ensure!(sectors <= max, "{image} exceeds {}", partition.name);
        entries.push(row(&partition.name, "partition", image, partition.first_lba, sectors, max,
            &common::sha256_file(&path)?));
        names.insert(image);
    }
    let sectors = (idb.len() as u64).div_ceil(board.storage.sector_bytes);
    entries.push(row("idbloader", "idb", "idbloader.img", 64, sectors, 0x2000 - 64,
        &common::sha256_file(&paths.out.join("idbloader.img"))?));
    for (name, kind, start, sectors) in [
        ("gpt_backup.bin", "gpt_backup", board.storage.disk_sectors - 33, 33),
        ("gpt_primary.bin", "gpt_primary", 0, 34),
    ] {
        entries.push(row(kind, kind, name, start, sectors, sectors,
            &common::sha256_file(&paths.out.join(name))?));
        names.insert(name);
    }
    let plan = json!({
        "version": 1, "total_sectors": board.storage.disk_sectors.to_string(),
        "description": "E1 clean mainline SPL A/B firmware; GPT committed after payloads",
        "warnings": [
            "IDB writes require explicit permission; --skip-idb-if-current retains the existing IDB only when its SPL matches.",
            "This clean GPT layout replaces the stock partition map. Back up the device before installation.",
            "DDR and usbplug RAM bootstrap files are supplied separately; select them in E1Flasher."
        ],
        "entries": entries
    });
    common::write(&paths.out.join("plan.json"), serde_json::to_vec_pretty(&plan)?)?;
    names.extend(["plan.json", "idbloader.img", "idbloader.json"]);
    let mut sums = String::new();
    for name in &names {
        sums.push_str(&format!("{}  {name}\n", common::sha256_file(&paths.out.join(name))?));
    }
    let output = paths.out.join("flash-bundle.zip");
    let file = fs::OpenOptions::new().write(true).create_new(true).open(&output)
        .context("flash-bundle.zip exists or is unavailable; remove the specific old bundle explicitly")?;
    let mut zip = ZipWriter::new(file);
    let options = FileOptions::default().compression_method(CompressionMethod::Deflated)
        .unix_permissions(0o644).large_file(true);
    for name in names {
        zip.start_file(name, options)?;
        io::copy(&mut File::open(paths.out.join(name))?, &mut zip)?;
    }
    zip.start_file("SHA256SUMS.txt", options)?;
    zip.write_all(sums.as_bytes())?;
    zip.finish()?.sync_all()?;
    release_checksums(&paths.out)?;
    println!("Packaged {}", output.display());
    Ok(())
}

fn release_checksums(out: &Path) -> Result<()> {
    let mut names = common::walk(out)?.into_iter().filter(|path| path.parent() == Some(out)
        && path.extension().is_some_and(|ext| ext == "raucb" || ext == "zip" || ext == "exe"))
        .collect::<Vec<_>>();
    names.sort();
    let mut sums = String::new();
    for path in names {
        sums.push_str(&format!("{}  {}\n", common::sha256_file(&path)?,
            path.file_name().context("release basename missing")?.to_string_lossy()));
    }
    common::write(&out.join("SHA256SUMS.txt"), sums)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn plan_rows_match_flasher_schema_and_use_exact_image_sectors() {
        let entry = row("boot_a", "partition", "boot_slot.img", 28672, 32768, 65536, "hash");
        assert_eq!(entry["sectors"], "32768");
        assert_eq!(entry["max_sectors"], "65536");
        assert_eq!(entry["allow_trust"], false);
    }

    #[test]
    fn clean_bundle_reuses_slot_images_and_preserves_data() {
        assert_eq!(image_for_partition("rootfs_a"), image_for_partition("rootfs_b"));
        assert_eq!(image_for_partition("data"), None);
    }
}
