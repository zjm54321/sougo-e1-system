//! Native redundant U-Boot environments, boot ext4 slots and signed RAUC bundles.
use std::{collections::BTreeMap, fs, path::Path, process::Command};

use anyhow::{ensure, Context, Result};

use crate::{cli::{OtaArgs, Profile}, common::{self, u32le, Paths}, elf, rootfs, uboot, version::BuildVersion};

#[cfg(test)]
const MIB: u64 = 1024 * 1024;
fn env_size() -> usize { e1_core::Board::load().expect("invalid board manifest").storage.uboot_env_size as usize }
fn partition_bytes(label: &str) -> u64 {
    let board = e1_core::Board::load().expect("invalid board manifest");
    board.partition(label).expect("required partition missing").sectors * board.storage.sector_bytes
}
fn env_image_size() -> usize { partition_bytes("uboot_env") as usize }
fn boot_slot_bytes() -> u64 { partition_bytes("boot_a") }

/// RAUC updates the complete inactive boot/rootfs group.
pub fn system_config() -> String {
    let board = e1_core::Board::load().expect("invalid board manifest");
    let paths = e1_core::runtime::Paths::load();
    let mut config = format!("[system]\ncompatible={}\nbootloader=uboot\ndata-directory={}\nbundle-formats=verity\nboot-attempts=3\nboot-attempts-primary=3\n\n[keyring]\npath={}\ncheck-purpose=any\n", board.rauc_compatible, paths.state_dir.join("rauc").display(), paths.config_dir.join("rauc/ca.cert.pem").display());
    for partition in &board.storage.partitions {
        let Some(class) = &partition.rauc_class else { continue; };
        let index = usize::from(partition.bootname.as_deref() == Some("B"));
        let kind = if class == "boot" { "ext4" } else { "raw" };
        config.push_str(&format!("\n[slot.{class}.{index}]\ndevice=/dev/disk/by-partlabel/{}\ntype={kind}\n", partition.label));
        if class == "rootfs" {
            config.push_str(&format!("bootname={}\n", partition.bootname.as_deref().unwrap()));
        } else if partition.bootname.is_some() { config.push_str(&format!("parent=rootfs.{index}\n")); }
    }
    config
}

pub fn bundle_manifest(build_id: &str, alpine: &str) -> String {
    manifest(build_id, alpine, true)
}

fn manifest(build_id: &str, alpine: &str, adaptive: bool) -> String {
    let adaptive = if adaptive { "adaptive=block-hash-index\n" } else { "" };
    format!("[update]\ncompatible={}\nversion={build_id}\ndescription=Alpine Linux {alpine} (edge, musl) mainline A/B\n\n[bundle]\nformat=verity\n\n[image.uboot]\nfilename=u-boot.itb\n\n[image.boot]\nfilename=boot.ext4\n{adaptive}\n[image.rootfs]\nfilename=rootfs.img\n{adaptive}", e1_core::Board::load().expect("invalid board manifest").rauc_compatible)
}

pub fn parse_environment(data: &[u8]) -> Result<BTreeMap<String, String>> {
    let end = data.windows(2).position(|w| w == [0, 0]).context("environment is not double-NUL terminated")?;
    let mut variables = BTreeMap::new();
    for record in data[..end].split(|&c| c == 0) {
        let text = std::str::from_utf8(record)?;
        let (key, value) = text.split_once('=').context("environment record missing '='")?;
        ensure!(!key.is_empty() && key.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_'), "invalid environment key");
        ensure!(variables.insert(key.into(), value.into()).is_none(), "duplicate environment variable");
    }
    Ok(variables)
}

pub fn redundant_environment(variables: &BTreeMap<String, String>) -> Result<Vec<u8>> {
    ensure!(variables.get("BOOT_ORDER").map(String::as_str) == Some("A B")
        && variables.get("BOOT_A_LEFT").map(String::as_str) == Some("3")
        && variables.get("BOOT_B_LEFT").map(String::as_str) == Some("0"), "incorrect initial RAUC A/B retry state");
    let mut payload = Vec::new();
    for (key, value) in variables {
        ensure!(!key.is_empty() && key.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_')
            && !value.contains('\0'), "invalid U-Boot environment variable");
        payload.extend(format!("{key}={value}").as_bytes());
        payload.push(0);
    }
    payload.push(0);
    ensure!(payload.len() <= env_size() - 5, "U-Boot environment exceeds 0x8000 redundant copy");
    payload.resize(env_size() - 5, 0);
    let crc = crc32fast::hash(&payload);
    let mut image = vec![0xff; env_image_size()];
    for (index, flag) in [1u8, 0].into_iter().enumerate() {
        let start = index * env_size();
        image[start..start + 4].copy_from_slice(&crc.to_le_bytes());
        image[start + 4] = flag;
        image[start + 5..start + env_size()].copy_from_slice(&payload);
    }
    ensure!(verify_redundant_environment(&image)? == *variables, "environment read-back mismatch");
    Ok(image)
}

pub fn verify_redundant_environment(image: &[u8]) -> Result<BTreeMap<String, String>> {
    ensure!(image.len() == env_image_size(), "uboot_env.img must be 1 MiB");
    let mut result = None;
    for (index, flag) in [1u8, 0].into_iter().enumerate() {
        let start = index * env_size();
        let payload = &image[start + 5..start + env_size()];
        ensure!(image[start + 4] == flag, "invalid redundant environment flag");
        ensure!(u32le(image, start)? == crc32fast::hash(payload), "U-Boot environment copy {index} CRC32 mismatch");
        let parsed = parse_environment(payload)?;
        if let Some(previous) = &result { ensure!(*previous == parsed, "redundant environment copies differ"); }
        result = Some(parsed);
    }
    ensure!(image[env_size() * 2..].iter().all(|&c| c == 0xff), "environment image padding must be erased-flash 0xff");
    result.context("no environment copies")
}

pub fn verify_mainline_boot_command(compiled: &str) -> Result<()> {
    ensure!(compiled.contains("part number mmc 0 boot_${script_slot} scriptpart")
        && compiled.contains("/boot.scr") && compiled.contains("source ${scriptaddr}"),
        "mainline bootcmd must load boot.scr by boot slot PARTLABEL");
    Ok(())
}

fn initial_environment(paths: &Paths, elf_path: &Path) -> Result<BTreeMap<String, String>> {
    common::require_file(elf_path)?;
    let default = elf::symbol(&fs::read(elf_path)?, "default_environment")?;
    let packed = fs::read(paths.out.join("u-boot.itb")).context("run xtask uboot before ota")?;
    uboot::verify_fit(&packed)?;
    ensure!(!default.is_empty() && packed.windows(default.len()).any(|window| window == default), "U-Boot ELF default environment does not match mainline u-boot.itb");
    let mut environment = parse_environment(&default)?;
    verify_mainline_boot_command(environment.get("bootcmd").context("compiled mainline U-Boot is missing bootcmd")?)?;
    for (key, value) in [("BOOT_ORDER", "A B"), ("BOOT_A_LEFT", "3"), ("BOOT_B_LEFT", "0"), ("e1_mode", "normal")] {
        environment.insert(key.into(), value.into());
    }
    Ok(environment)
}

pub fn run(paths: &Paths, args: &OtaArgs) -> Result<()> {
    paths.prepare()?;
    let _lock = common::Lock::acquire(&paths.work.join("ota.lock"))?;
    let metadata: serde_json::Value = serde_json::from_slice(&fs::read(paths.out.join("rootfs.json")).context("run xtask rootfs before ota")?)?;
    let info: BuildVersion = serde_json::from_value(metadata["version"].clone())?;
    ensure!(info.profile == args.profile, "rootfs profile differs from OTA profile");
    ensure!(metadata["rootfs_sha256"].as_str() == Some(common::sha256_file(&paths.out.join("rootfs.img"))?.as_str()), "rootfs artifact differs from its assembly manifest");
    ensure!(fs::metadata(paths.out.join("rootfs.img"))?.len() <= partition_bytes("rootfs_a"), "rootfs exceeds board GPT slot");
    let keys = paths.repo.join("system/keys");
    let cert = args.cert.clone().unwrap_or_else(|| keys.join("rauc-release.cert.pem"));
    let key = args.key.clone().unwrap_or_else(|| keys.join("rauc-release.key.pem"));
    let ca = keys.join("rauc-ca.cert.pem");
    for input in [&cert, &key, &ca] { common::require_file(input)?; }
    let elf_path = args.uboot_elf.clone().unwrap_or_else(|| paths.out.join("u-boot.elf"));
    let uboot: serde_json::Value = serde_json::from_slice(&fs::read(paths.out.join("uboot.json")).context("run xtask uboot before ota")?)?;
    ensure!(uboot["mode"] == "spl-ab", "A/B OTA requires xtask uboot --mode spl-ab");
    ensure!(uboot["commit"].as_str() == Some(crate::fetch::locked(paths, "u-boot")?.rev.as_str()), "OTA U-Boot differs from flake.lock");
    for (field, file) in [("fit_sha256", "u-boot.itb"), ("script_sha256", "boot.scr")] {
        ensure!(uboot[field].as_str() == Some(common::sha256_file(&paths.out.join(file))?.as_str()),
            "mainline U-Boot artifact {file} differs from its build manifest");
    }
    ensure!(fs::metadata(paths.out.join("u-boot.itb"))?.len() <= partition_bytes("uboot_a"), "U-Boot FIT exceeds board GPT slot");
    let environment = initial_environment(paths, &elf_path)?;
    common::write(&paths.out.join("uboot_env.img"), redundant_environment(&environment)?)?;
    let main: serde_json::Value = serde_json::from_slice(&fs::read(paths.out.join("kernel.json"))?)?;
    for (field, file) in [("image_sha256", "Image"), ("dtb_sha256", "rk3308-e1.dtb")] {
        ensure!(main[field].as_str() == Some(common::sha256_file(&paths.out.join(file))?.as_str()),
            "main kernel artifact {file} differs from its build manifest");
    }
    let stage = common::stage(&paths.work, "ota")?;
    let boot = stage.join("boot");
    fs::create_dir_all(&boot)?;
    for name in ["Image", "rk3308-e1.dtb", "boot.scr"] {
        common::install(&paths.out.join(name), &boot.join(name), 0o644)?;
    }
    for asset in common::walk(&paths.repo.join("bsp/assets/boot_logo"))?.into_iter()
        .filter(|path| path.extension().is_some_and(|extension| extension == "bmp")) {
        common::install(&asset, &boot.join(asset.file_name().context("BMP basename missing")?), 0o644)?;
    }
    rootfs::make_image(&boot, &paths.out.join("boot_slot.img"), "boot", boot_slot_bytes(), Profile::Debug, true)?;
    let alpine = metadata["alpine_release"].as_str().context("rootfs Alpine version missing")?;
    let config = stage.join("host-rauc.conf");
    common::write(&config, format!("[system]\ncompatible={}\nbootloader=uboot\nbundle-formats=verity\n[keyring]\npath={}\ncheck-purpose=any\n", e1_core::Board::load()?.rauc_compatible, ca.display()))?;
    let output = paths.out.join(format!("e1-{}.raucb", info.build_id));
    let full = paths.out.join(format!("e1-{}-full.raucb", info.build_id));
    for destination in [&output, &full] {
        ensure!(fs::symlink_metadata(destination).is_err(), "RAUC bundle output already exists; remove the specific previous bundle explicitly");
    }
    for (adaptive, destination, name) in [(true, &output, "bundle-adaptive"), (false, &full, "bundle-full")] {
        let bundle = stage.join(name);
        fs::create_dir_all(&bundle)?;
        for (source, name) in [("rootfs.img", "rootfs.img"), ("boot_slot.img", "boot.ext4"), ("u-boot.itb", "u-boot.itb")] {
            common::install(&paths.out.join(source), &bundle.join(name), 0o644)?;
        }
        let text = if adaptive { bundle_manifest(&info.build_id, alpine) } else { manifest(&info.build_id, alpine, false) };
        common::write(&bundle.join("manifest.raucm"), text)?;
        common::run(Command::new("rauc").arg("--conf").arg(&config).arg("--cert").arg(&cert).arg("--key").arg(&key)
            .arg("--signing-keyring").arg(&ca).arg("bundle").arg(&bundle).arg(destination))?;
        common::run(Command::new("rauc").arg("--conf").arg(&config).arg("--keyring").arg(&ca)
            .arg("info").arg("--confopt=keyring:check-purpose=any").arg(destination))?;
    }
    common::write(&paths.out.join("ota.json"), serde_json::to_vec_pretty(&serde_json::json!({
        "version": info, "bundle": output, "bundle_sha256": common::sha256_file(&output)?,
        "full_bundle": full, "full_bundle_sha256": common::sha256_file(&full)?,
        "boot_slot_sha256": common::sha256_file(&paths.out.join("boot_slot.img"))?,
        "uboot_fit_sha256": common::sha256_file(&paths.out.join("u-boot.itb"))?,
        "uboot_env_sha256": common::sha256_file(&paths.out.join("uboot_env.img"))?,
        "environment_copy_crcs": [u32le(&fs::read(paths.out.join("uboot_env.img"))?, 0)?, u32le(&fs::read(paths.out.join("uboot_env.img"))?, env_size())?]
    }))?)?;
    println!("Signed and verified adaptive {} and full {}", output.display(), full.display());
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::common::bytes;
    fn variables() -> BTreeMap<String, String> {
        BTreeMap::from([("BOOT_ORDER".into(), "A B".into()), ("BOOT_A_LEFT".into(), "3".into()), ("BOOT_B_LEFT".into(), "0".into())])
    }
    #[test]
    fn redundant_environment_crc32_round_trip() {
        let environment = variables();
        assert_eq!(verify_redundant_environment(&redundant_environment(&environment).unwrap()).unwrap(), environment);
    }
    #[test]
    fn redundant_environment_has_active_and_obsolete_flags() {
        let image = redundant_environment(&variables()).unwrap();
        assert_eq!((image[4], image[env_size() + 4]), (1, 0));
        assert_eq!(bytes::<4>(&image, 0).unwrap(), bytes::<4>(&image, env_size()).unwrap());
    }
    #[test]
    fn redundant_environment_detects_damage_to_either_copy() {
        for offset in [5, env_size() + 5] {
            let mut image = redundant_environment(&variables()).unwrap();
            image[offset] ^= 1;
            assert!(verify_redundant_environment(&image).is_err());
        }
    }
    #[test]
    fn redundant_environment_rejects_noninitial_retry_budget() {
        let mut environment = variables();
        environment.insert("BOOT_B_LEFT".into(), "3".into());
        assert!(redundant_environment(&environment).is_err());
    }
    #[test]
    fn environment_parser_requires_double_nul() {
        assert!(parse_environment(b"BOOT_ORDER=A B\0").is_err());
    }
    #[test]
    fn mainline_boot_command_preserves_external_script_flow() {
        verify_mainline_boot_command("for script_slot in a b; do if part number mmc 0 boot_${script_slot} scriptpart; then ext4load mmc 0:${scriptpart} ${scriptaddr} /boot.scr; source ${scriptaddr}; fi; done").unwrap();
        assert!(verify_mainline_boot_command("run rauc_boot").is_err());
    }
    #[test]
    fn rauc_has_all_six_partlabel_slots_and_any_purpose_keyring() {
        let config = system_config();
        assert_eq!(config.matches("[slot.").count(), 6);
        assert!(config.contains("check-purpose=any"));
        for (index, slot) in [(0, "a"), (1, "b")] {
            for class in ["uboot", "boot", "rootfs"] {
                assert!(config.contains(&format!("[slot.{class}.{index}]\ndevice=/dev/disk/by-partlabel/{class}_{slot}\n")));
            }
            assert_eq!(config.matches(&format!("parent=rootfs.{index}")).count(), 2);
        }
        assert!(!config.contains("by-partuuid") && !config.contains("idb"));
    }
    #[test]
    fn bundle_updates_uboot_boot_rootfs_but_never_stock_idb() {
        let manifest = bundle_manifest("SE1A.261207.001", "3.25.0");
        assert_eq!(manifest.matches("[image.").count(), 3);
        for class in ["uboot", "boot", "rootfs"] {
            assert!(manifest.contains(&format!("[image.{class}]")));
        }
        assert!(!manifest.contains("idb") && !manifest.contains("spl"));
        assert_eq!(boot_slot_bytes(), 32 * MIB);
    }
    #[test]
    fn verity_adaptive_indexes_cover_boot_and_rootfs_only() {
        let adaptive = bundle_manifest("SE1A.261207.001", "3.25.0");
        assert_eq!(adaptive.matches("adaptive=block-hash-index").count(), 2);
        assert!(adaptive.contains("[image.boot]\nfilename=boot.ext4\nadaptive=block-hash-index"));
        assert!(adaptive.contains("[image.rootfs]\nfilename=rootfs.img\nadaptive=block-hash-index"));
        assert!(adaptive.contains("format=verity"));
    }
    #[test]
    fn full_bundle_remains_verity_without_adaptive_indexes() {
        let full = manifest("SE1A.261207.001", "3.25.0", false);
        assert!(full.contains("format=verity") && !full.contains("adaptive="));
    }
}
