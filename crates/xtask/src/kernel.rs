//! Clang/LLD Kbuild with native configuration merging and boot/resource packing.
use std::{collections::{BTreeMap, BTreeSet}, fs, path::Path, process::Command};

use anyhow::{ensure, Context, Result};

use crate::{cli::KernelArgs, common::{self, Paths}, image, version};

pub const IWD_CRYPTO: [&str; 16] = [
    "CRYPTO_USER_API", "CRYPTO_USER_API_HASH", "CRYPTO_USER_API_SKCIPHER", "CRYPTO_CBC",
    "CRYPTO_ECB", "CRYPTO_CMAC", "CRYPTO_HMAC", "CRYPTO_SHA256", "CRYPTO_SHA512",
    "CRYPTO_AES", "CRYPTO_DES", "CRYPTO_MD4", "CRYPTO_MD5", "KEY_DH_OPERATIONS",
    "PKCS8_PRIVATE_KEY_PARSER", "ASYMMETRIC_KEY_TYPE",
];

pub const PATCH_SERIES: [&str; 7] = [
    "01-input-adc-keys-debounce.patch",
    "02-led-aw2015-id.patch",
    "03-audio-rk3308b-speaker.patch",
    "04-power-rk816-pmic-and-battery.patch",
    "05-power-suspend-touch-sdio.patch",
    "06-display-mcu-panel-and-logo.patch",
    "07-wireless-rtl8723ds-efuse-and-uart4.patch",
];

pub fn config(text: &str) -> BTreeMap<String, String> {
    text.lines().filter_map(|line| {
        if let Some(body) = line.strip_prefix("CONFIG_") {
            let (key, value) = body.split_once('=')?;
            Some((key.to_owned(), value.to_owned()))
        } else {
            line.strip_prefix("# CONFIG_")?.strip_suffix(" is not set").map(|key| (key.to_owned(), "n".into()))
        }
    }).collect()
}

pub fn merge_config(target: &Path, fragments: &[&Path]) -> Result<()> {
    let mut values = config(&fs::read_to_string(target)?);
    for fragment in fragments { values.extend(config(&fs::read_to_string(fragment)?)); }
    let mut result = String::new();
    for (key, value) in values {
        if value == "n" { result.push_str(&format!("# CONFIG_{key} is not set\n")); }
        else { result.push_str(&format!("CONFIG_{key}={value}\n")); }
    }
    common::write(target, result)
}

pub fn verify_config(text: &str, fragment: &str) -> Result<()> {
    let actual = config(text);
    let mut expected = config(fragment);
    for name in IWD_CRYPTO { expected.insert(name.into(), "y".into()); }
    for (name, value) in [("RTW88_8723DS", "m"), ("DRM_ROCKCHIP", "y"), ("MODULES", "y"),
        ("DEVTMPFS", "y"), ("DEVTMPFS_MOUNT", "y"), ("MMC", "y"), ("EXT4_FS", "y")] {
        expected.insert(name.into(), value.into());
    }
    for (key, wanted) in expected {
        let value = actual.get(&key).map(String::as_str).unwrap_or("n");
        ensure!(value == wanted, "kernel invariant CONFIG_{key}: expected {wanted}, got {value}");
    }
    Ok(())
}

/// Reset patched files from the supplied git revision, then apply the maintained
/// series only to a private source copy. A nongit input must already be pristine.
pub fn apply_series(original: &Path, private: &Path, directory: &Path) -> Result<()> {
    let mut patches = common::walk(directory)?.into_iter().filter(|p| p.extension().is_some_and(|e| e == "patch")).collect::<Vec<_>>();
    patches.sort();
    if original.join(".git").exists() {
        let mut affected = BTreeSet::new();
        let mut created = BTreeSet::new();
        for patch in &patches {
            let mut new_file = false;
            for line in fs::read_to_string(patch)?.lines() {
                if line == "--- /dev/null" { new_file = true; }
                if let Some(name) = line.strip_prefix("--- a/") {
                    affected.insert(common::relative_path(name.split_whitespace().next().context("empty patch path")?)?);
                    new_file = false;
                }
                if let Some(name) = line.strip_prefix("+++ b/") {
                    if new_file {
                        created.insert(common::relative_path(name.split_whitespace().next().context("empty patch path")?)?);
                    }
                }
            }
        }
        for relative in &created {
            let destination = private.join(relative);
            if destination.is_file() { fs::remove_file(destination)?; }
        }
        // Later patches can modify files introduced earlier in the series.
        // Those files have no upstream HEAD version to restore.
        for relative in affected.difference(&created) {
            let content = common::output(Command::new("git").arg("-C").arg(original).args(["show"])
                .arg(format!("HEAD:{}", relative.display())))?;
            common::write(&private.join(relative), content)?;
        }
    }
    for patch in patches { common::patch(private, &patch)?; }
    Ok(())
}

pub fn run(paths: &Paths, args: &KernelArgs) -> Result<()> {
    paths.prepare()?;
    let _lock = common::Lock::acquire(&paths.work.join("kernel.lock"))?;
    let source = args.source.clone().unwrap_or_else(|| crate::fetch::source(paths, "linux-rockchip", "E1_KERNEL_SRC"));
    common::require_file(&source.join("Makefile"))?;
    let fragment = paths.repo.join("bsp/kernel/config/e1.fragment");
    common::require_file(&fragment)?;
    ensure!(common::text(Command::new(common::tool(&["CLANG", "CC"], "clang")).arg("--version"))?.contains("clang"), "kernel requires Clang");
    ensure!(common::text(Command::new(common::tool(&["LLD", "LD"], "ld.lld")).arg("--version"))?.contains("LLD"), "kernel requires LLD");
    let compiler = common::raw_clang()?;
    let private = common::stage(&paths.work, "kernel")?;
    let tree = private.join("source");
    let build = private.join("build");
    let modules = private.join("modules");
    common::copy_tree(&source, &tree)?;
    let drivers = paths.repo.join("bsp/kernel/drivers");
    let patches = paths.repo.join("bsp/kernel/patches");
    let mut actual = common::walk(&patches)?.into_iter()
        .filter(|p| p.extension().is_some_and(|e| e == "patch")).collect::<Vec<_>>();
    actual.sort();
    ensure!(actual == PATCH_SERIES.map(|name| patches.join(name)), "kernel requires exactly the maintained seven-patch series");
    apply_series(&source, &tree, &patches)?;
    // A historical source checkout may still carry the ablated H5 QoS patch.
    if source.join(".git").exists() {
        let baseline = common::output(Command::new("git").arg("-C").arg(&source)
            .args(["show", "HEAD:drivers/bluetooth/hci_h5.c"]))?;
        common::write(&tree.join("drivers/bluetooth/hci_h5.c"), baseline)?;
    }
    common::copy_tree(&drivers.join("ac107"), &tree.join("sound/soc/codecs/ac107"))?;
    for (name, line) in [("Kconfig", "source \"sound/soc/codecs/ac107/Kconfig\""), ("Makefile", "obj-$(CONFIG_SND_SOC_AC107) += ac107/")] {
        let target = tree.join("sound/soc/codecs").join(name);
        let mut content = fs::read_to_string(&target)?;
        if !content.contains(line) { content.push_str(&format!("\n{line}\n")); common::write(&target, content)?; }
    }
    fs::create_dir_all(&build)?;
    let stamp = version::timestamp()?;
    let make = || {
        let mut command = Command::new("make");
        command.arg("-C").arg(&tree).arg(format!("O={}", build.display()))
            .args(["ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "KCFLAGS=-mtune=cortex-a35"])
            .arg(format!("CC={}", compiler.display()))
            .env("KBUILD_BUILD_TIMESTAMP", &stamp).env("KBUILD_BUILD_USER", "e1")
            .env("KBUILD_BUILD_HOST", "builder").env("LC_ALL", "C").env("LOCALVERSION", "")
            .env("KCONFIG_NOTIMESTAMP", "1").env_remove("SOURCE_DATE_EPOCH");
        common::llvm_make_tools(&mut command);
        command
    };
    if args.clean { common::run(make().args(["-n", "clean"]))?; common::run(make().arg("clean"))?; }
    common::run(make().arg("rk3308_linux_defconfig"))?;
    merge_config(&build.join(".config"), &[&fragment])?;
    common::run(make().arg("olddefconfig"))?;
    verify_config(&fs::read_to_string(build.join(".config"))?, &fs::read_to_string(&fragment)?)?;
    common::run(make().arg("syncconfig"))?;
    let release = common::text(make().args(["-s", "kernelrelease"]))?;
    let dts = paths.repo.join("bsp/kernel/dts/rk3308-e1.dts");
    common::run(Command::new(&compiler).args(["--target=aarch64-linux-gnu", "-E", "-nostdinc", "-undef", "-D__DTS__", "-x", "assembler-with-cpp", "-I"])
        .arg(tree.join("scripts/dtc/include-prefixes")).arg("-I").arg(tree.join("arch/arm64/boot/dts/rockchip"))
        .arg(dts).arg("-o").arg(build.join("board.pp.dts")))?;
    common::run(make().arg(format!("-j{}", args.jobs)).arg("scripts_dtc"))?;
    let prefix = "";
    let dtb = paths.out.join(format!("{prefix}rk3308-e1.dtb"));
    common::run(Command::new(build.join("scripts/dtc/dtc")).args(["-I", "dts", "-O", "dtb", "-o"]).arg(&dtb).arg(build.join("board.pp.dts")))?;
    common::run(make().arg(format!("-j{}", args.jobs)).args(["Image", "modules"]))?;
    common::run(make().arg(format!("-j{}", args.jobs)).arg(format!("INSTALL_MOD_PATH={}", modules.display()))
        .args(["INSTALL_MOD_STRIP=1", "modules_install"]))?;
    for (name, origin) in [("Image", build.join("arch/arm64/boot/Image")), ("kernel.config", build.join(".config")), ("System.map", build.join("System.map"))] {
        common::install(&origin, &paths.out.join(format!("{prefix}{name}")), 0o644)?;
    }
    common::write(&paths.out.join(format!("{prefix}kernel.release")), format!("{release}\n"))?;
    common::copy_tree(&modules.join("lib/modules"), &common::stage(&paths.out, &format!("{prefix}modules"))?)?;
    // The manifest points at the exact module tree; consumers never guess a stale .work path.
    common::write(&paths.out.join(format!("{prefix}kernel.json")), serde_json::to_vec_pretty(&serde_json::json!({
        "release": release, "timestamp": stamp, "modules": modules.join("lib/modules"),
        "image_sha256": common::sha256_file(&paths.out.join(format!("{prefix}Image")))?,
        "dtb_sha256": common::sha256_file(&dtb)?
    }))?)?;
    let mut resources = BTreeMap::from([("rk-kernel.dtb".into(), fs::read(&dtb)?)]);
        for name in ["logo.bmp", "logo_kernel.bmp", "logo_loader.bmp"] {
            let file = paths.repo.join("bsp/assets/boot_logo").join(name);
            common::require_file(&file)?;
            resources.insert(name.into(), fs::read(file)?);
        }
    let resource = image::pack_resource(&resources)?;
    common::write(&paths.out.join(format!("{prefix}resource.img")), &resource)?;
    let compressed = paths.out.join(format!("{prefix}Image.lz4"));
    common::run(Command::new("lz4").args(["-f", "-9", "-l"]).arg(paths.out.join(format!("{prefix}Image"))).arg(&compressed))?;
    let kernel = fs::read(compressed)?;
    ensure!(kernel.starts_with(&[0x02, 0x21, 0x4c, 0x18]), "expected legacy LZ4 kernel frame");
    let boot = image::pack_boot(&kernel, &[], &resource)?;
    ensure!(boot.len() <= 20 * 1024 * 1024, "Android boot image exceeds E1 slot limit");
    common::write(&paths.out.join(format!("{prefix}boot.img")), boot)?;
    println!("Built {release} ({stamp}), verified {prefix}boot.img and {prefix}resource.img");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn native_config_merge_understands_unset_symbols() {
        assert_eq!(config("CONFIG_A=y\n# CONFIG_B is not set\n")["B"], "n");
    }
    #[test]
    fn iwd_has_sixteen_required_builtin_crypto_options() {
        assert_eq!(IWD_CRYPTO.len(), 16);
        assert!(verify_config("", "").is_err());
    }
    #[test]
    fn maintained_series_has_seven_subsystems_and_no_h5_workaround() {
        let directory = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../bsp/kernel/patches");
        let mut files = common::walk(&directory).unwrap().into_iter()
            .filter(|p| p.extension().is_some_and(|e| e == "patch")).collect::<Vec<_>>();
        files.sort();
        assert_eq!(files, PATCH_SERIES.map(|name| directory.join(name)));
        assert!(!PATCH_SERIES.iter().any(|name| name.contains("hci")));
        assert!(directory.join("../drivers/ac107/ac107.c").is_file());
    }
    #[test]
    fn mainline_series_rebuilds_new_files_before_later_subsystem_edits() {
        let root = tempfile::tempdir().unwrap();
        let original = root.path().join("original");
        let private = root.path().join("private");
        let series = root.path().join("patches");
        fs::create_dir_all(&original).unwrap();
        common::run(Command::new("git").arg("-C").arg(&original).arg("init").arg("-q")).unwrap();
        common::write(&original.join("existing"), "base\n").unwrap();
        common::run(Command::new("git").arg("-C").arg(&original).args(["add", "existing"])).unwrap();
        common::run(Command::new("git").arg("-C").arg(&original)
            .args(["-c", "user.name=xtask-test", "-c", "user.email=xtask@example.invalid",
                "-c", "commit.gpgsign=false", "commit", "-qm", "fixture"])).unwrap();
        common::write(&private.join("existing"), "historical\n").unwrap();
        common::write(&private.join("new"), "historical\n").unwrap();
        common::write(&series.join("01.patch"), "--- /dev/null\n+++ b/new\n@@ -0,0 +1 @@\n+first\n--- a/existing\n+++ b/existing\n@@ -1 +1 @@\n-base\n+updated\n").unwrap();
        common::write(&series.join("02.patch"), "--- a/new\n+++ b/new\n@@ -1 +1 @@\n-first\n+final\n").unwrap();
        apply_series(&original, &private, &series).unwrap();
        assert_eq!(fs::read_to_string(private.join("new")).unwrap(), "final\n");
        assert_eq!(fs::read_to_string(private.join("existing")).unwrap(), "updated\n");
        assert_eq!(fs::read_to_string(original.join("existing")).unwrap(), "base\n");
    }
}
