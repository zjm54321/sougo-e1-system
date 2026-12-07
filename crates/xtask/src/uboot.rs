//! Locked mainline LLVM-only builds, stock BL31 extraction and FIT verification.
use std::{collections::BTreeMap, fs, path::Path, process::Command};

use anyhow::{ensure, Context, Result};
use sha2::{Digest, Sha256};

use crate::{cli::{UbootArgs, UbootMode}, common::{self, bytes, slice, u32be, u32le, u64le, Paths}, elf::{self, Segment}, kernel, loader};

/// Rockchip TRUST_HEADER=800 bytes, COMPONENT_DATA=48, TRUST_COMPONENT=16.
/// BL3X records store payload sizes/offsets in 512-byte sectors.
pub fn stock_segments(data: &[u8]) -> Result<(u64, Vec<Segment>)> {
    if data.starts_with(b"\x7fELF") {
        return Ok((u64le(data, 24)?, elf::load_segments(data)?));
    }
    ensure!(bytes::<4>(data, 0)? == *b"BL3X", "BL31 must be AArch64 ELF64 or stock BL3X trust image");
    ensure!(u32le(data, 8)? & 15 == 3, "BL3X must contain standard SHA-256 hashes (mode 3)");
    let field = u32le(data, 12)?;
    let count = (field >> 16) as usize;
    let signature = ((field & 0xffff) * 4) as usize;
    ensure!(count > 0 && signature == 800 + count * 48 && signature + 256 + count * 16 <= 2048, "invalid BL3X component table");
    let mut result = Vec::new();
    for index in 0..count {
        let metadata = 800 + index * 48;
        let record = signature + 256 + index * 16;
        let offset = u64::from(u32le(data, record + 4)?) * 512;
        let length = u64::from(u32le(data, record + 8)?) * 512;
        ensure!(offset >= 2048 && length > 0 && u32le(data, metadata + 36)? == u32le(data, record + 8)?, "invalid BL3X component size");
        let content = slice(data, offset, length)?;
        ensure!(bytes::<32>(data, metadata)? == Sha256::digest(content).as_slice(), "stock BL3X component SHA-256 mismatch");
        if bytes::<4>(data, record)? == *b"BL31" {
            result.push(Segment { address: u64::from(u32le(data, metadata + 32)?), data: content.to_vec() });
        }
    }
    ensure!(!result.is_empty(), "stock BL3X has no BL31 components");
    Ok((result[0].address, result))
}

fn fdt_string(data: &[u8], offset: usize) -> Result<&str> {
    let tail = data.get(offset..).context("FIT string offset out of range")?;
    let end = tail.iter().position(|&c| c == 0).context("unterminated FIT string")?;
    Ok(std::str::from_utf8(&tail[..end])?)
}

/// Parse FDT tokens, then verify every image has an inline data SHA-256 node.
pub fn verify_fit(data: &[u8]) -> Result<usize> {
    ensure!(u32be(data, 0)? == 0xd00dfeed, "invalid FIT/FDT magic");
    let total = u32be(data, 4)? as usize;
    ensure!(total <= data.len(), "truncated FIT");
    let structure = slice(data, u64::from(u32be(data, 8)?), u64::from(u32be(data, 36)?))?;
    let strings = slice(data, u64::from(u32be(data, 12)?), u64::from(u32be(data, 32)?))?;
    let mut nodes: BTreeMap<String, BTreeMap<String, Vec<u8>>> = BTreeMap::new();
    let mut stack = Vec::new();
    let mut offset = 0;
    let mut ended = false;
    while offset < structure.len() {
        let token = u32be(structure, offset)?;
        offset += 4;
        match token {
            1 => {
                let name = fdt_string(structure, offset)?;
                offset = (offset + name.len() + 1).div_ceil(4) * 4;
                stack.push(name.to_owned());
            }
            2 => { stack.pop().context("unbalanced FIT nodes")?; }
            3 => {
                let length = u32be(structure, offset)? as usize;
                let name = fdt_string(strings, u32be(structure, offset + 4)? as usize)?.to_owned();
                offset += 8;
                let value = slice(structure, offset as u64, length as u64)?.to_vec();
                nodes.entry(stack.join("/")).or_default().insert(name, value);
                offset = (offset + length).div_ceil(4) * 4;
            }
            4 => {}
            9 => { ensure!(stack.is_empty(), "unclosed FIT nodes"); ended = true; break; }
            _ => anyhow::bail!("invalid FIT structure token {token}"),
        }
    }
    ensure!(ended, "FIT structure has no END token");
    let mut verified = 0;
    for (path, props) in &nodes {
        if !path.starts_with("/images/") || path.matches('/').count() != 2 { continue; }
        let content = props.get("data").context("FIT must contain inline image data")?;
        let digest = Sha256::digest(content);
        let hashes: Vec<_> = nodes.iter().filter(|(p, _)| p.starts_with(&format!("{path}/hash"))).collect();
        ensure!(!hashes.is_empty(), "FIT image {path} has no hash");
        for (_, hash) in hashes {
            ensure!(hash.get("algo").map(Vec::as_slice) == Some(&b"sha256\0"[..]), "FIT hash must use sha256");
            ensure!(hash.get("value").map(Vec::as_slice) == Some(digest.as_slice()), "FIT SHA-256 mismatch for {path}");
        }
        verified += 1;
    }
    ensure!(verified >= 3, "FIT needs U-Boot, BL31 and DTB images");
    Ok(verified)
}

const DEFCONFIG: &str = "e1-rk3308_defconfig";

fn llvm_make(tree: &Path, compiler: &Path, host_libc: &str, host_ssl: &str) -> Command {
    let mut command = Command::new("make");
    command.current_dir(tree).args(["ARCH=arm", "LLVM=1", "LLVM_IAS=1", "CROSS_COMPILE=",
        "CLANG_FLAGS=-fintegrated-as"])
        .arg(format!("CC={} --target=aarch64-linux-gnu", compiler.display()))
        .arg(format!("HOSTCFLAGS=-isystem {host_libc}"))
        .arg(format!("HOSTLDFLAGS=-fuse-ld=lld -Wl,-rpath,{host_ssl}"))
        .env("CROSS_COMPILE", "").env("LC_ALL", "C").env_remove("SOURCE_DATE_EPOCH");
    common::llvm_make_tools(&mut command);
    command
}

fn verify_mainline_config(text: &str) -> Result<()> {
    let config = kernel::config(text);
    for (key, value) in [("ARM64", "y"), ("TARGET_E1_RK3308", "y"), ("SPL", "y"),
        ("SPL_LOAD_FIT", "y"), ("SPL_ATF", "y"), ("CMD_BOOTI", "y"), ("CMD_EXT4", "y"),
        ("CMD_PART", "y"), ("ENV_IS_IN_MMC", "y"), ("ENV_REDUNDANT", "y"),
        ("TEXT_BASE", "0x00600000"), ("WDT", "y"), ("WDT_DW", "y"), ("CMD_WDT", "y")] {
        ensure!(config.get(key).map(String::as_str) == Some(value), "missing mainline U-Boot invariant CONFIG_{key}={value}");
    }
    let board = e1_core::Board::load()?;
    ensure!(config.get("DEBUG_UART").map(String::as_str) != Some("y"),
        "DEBUG_UART must stay disabled: UART2 is clock-gated during Maskrom entry");
    for (key, value) in [("ENV_OFFSET", board.storage.uboot_env_offsets[0]),
        ("ENV_OFFSET_REDUND", board.storage.uboot_env_offsets[1]), ("ENV_SIZE", board.storage.uboot_env_size)] {
        ensure!(config.get(key) == Some(&format!("0x{value:x}")), "U-Boot CONFIG_{key} differs from board manifest");
    }
    Ok(())
}

pub fn run(paths: &Paths, args: &UbootArgs) -> Result<()> {
    paths.prepare()?;
    let _lock = common::Lock::acquire(&paths.work.join("uboot.lock"))?;
    let original = args.source.clone().unwrap_or_else(|| crate::fetch::source(paths, "u-boot", "E1_UBOOT_SRC"));
    let bsp = paths.repo.join("bsp/uboot-mainline");
    common::require_file(&original.join("Makefile"))?;
    if args.mode == UbootMode::SplAb {
        common::require_file(args.bl31.as_ref().context("spl-ab requires --bl31 (stock ELF or BL3X trust image)")?)?;
        common::require_file(args.ddr.as_ref().context("spl-ab requires --ddr / E1_DDR (RK3308 DDR init binary)")?)?;
    }
    if original.join(".git").exists() {
        ensure!(common::text(Command::new("git").arg("-C").arg(&original).args(["rev-parse", "HEAD"]))? == crate::fetch::locked(paths, "u-boot")?.rev,
            "U-Boot source differs from flake.lock");
    }
    let compiler_version = common::text(Command::new(common::tool(&["CLANG", "CC"], "clang")).arg("--version"))?;
    ensure!(compiler_version.contains("clang"), "U-Boot requires Clang");
    ensure!(common::text(Command::new(common::tool(&["LLD", "LD"], "ld.lld")).arg("--version"))?.contains("LLD"), "U-Boot requires LLD");
    let compiler = common::raw_clang()?;
    // Match the BSP LLVM wrapper: host libc must precede U-Boot target headers.
    let includes = Command::new(common::tool(&["CLANG", "CC"], "clang")).args(["-E", "-v", "-x", "c", "/dev/null"]).output()?;
    ensure!(includes.status.success(), "cannot discover Clang host libc headers");
    let diagnostics = String::from_utf8(includes.stderr)?;
    let host_libc = diagnostics.lines().map(str::trim)
        .find(|line| Path::new(line).join("stdlib.h").is_file() && Path::new(line).join("features.h").is_file())
        .context("Clang host libc include directory unavailable")?;
    let host_ssl = common::text(Command::new("pkg-config").args(["--variable=libdir", "openssl"]))?;
    ensure!(Path::new(&host_ssl).is_dir(), "host OpenSSL library directory unavailable");
    let tree = common::stage(&paths.work, "uboot-mainline")?;
    common::copy_tree(&original, &tree)?;
    kernel::apply_series(&original, &tree, &bsp.join("patches"))?;
    common::install(&bsp.join(DEFCONFIG), &tree.join("configs").join(DEFCONFIG), 0o644)?;
    let board = e1_core::Board::load()?;
    let config_path = tree.join("configs").join(DEFCONFIG);
    let mut config: Vec<String> = fs::read_to_string(&config_path)?.lines()
        .filter(|line| !["CONFIG_ENV_OFFSET=", "CONFIG_ENV_OFFSET_REDUND=", "CONFIG_ENV_SIZE="].iter().any(|prefix| line.starts_with(prefix)))
        .map(str::to_owned).collect();
    for (key, value) in [("ENV_OFFSET", board.storage.uboot_env_offsets[0]),
        ("ENV_OFFSET_REDUND", board.storage.uboot_env_offsets[1]), ("ENV_SIZE", board.storage.uboot_env_size)] {
        config.push(format!("CONFIG_{key}=0x{value:x}"));
    }
    common::write(&config_path, format!("{}\n", config.join("\n")))?;
    let make = || llvm_make(&tree, &compiler, host_libc, &host_ssl);
    common::run(make().arg(DEFCONFIG))?;
    common::run(make().arg("olddefconfig"))?;
    verify_mainline_config(&fs::read_to_string(tree.join(".config"))?)?;
    let version = common::text(make().args(["-s", "ubootversion"]))?;
    // Explicit targets avoid upstream Python FIT/binman packaging.
    let targets: &[&str] = match args.mode {
        UbootMode::StockIdb => &["u-boot.bin", "tools/mkimage"],
        UbootMode::SplAb => &["spl/u-boot-spl.bin", "u-boot-nodtb.bin", "u-boot.dtb", "tools/mkimage"],
    };
    common::run(make().arg(format!("-j{}", args.jobs)).args(targets))?;
    ensure!(u64le(&fs::read(tree.join("u-boot"))?, 24)? == 0x00600000, "unexpected U-Boot ELF entry address");
    if args.mode == UbootMode::StockIdb {
        let payload = fs::read(tree.join("u-boot.bin"))?;
        common::write(&paths.out.join("uboot.img"), loader::pack_legacy(&payload)?)?;
        common::install(&tree.join("u-boot.bin"), &paths.out.join("u-boot.bin"), 0o644)?;
        common::install(&tree.join("u-boot"), &paths.out.join("u-boot.elf"), 0o644)?;
        common::write(&paths.out.join("uboot.json"), serde_json::to_vec_pretty(&serde_json::json!({
            "mode": "stock-idb", "version": version,
            "commit": crate::fetch::locked(paths, "u-boot")?.rev, "compiler": compiler_version,
            "load_addr": 0x00600000, "copies": 2, "copy_bytes": 1048576,
            "uboot_img_sha256": common::sha256_file(&paths.out.join("uboot.img"))?
        }))?)?;
        println!("Built stock-IDB LOADER uboot.img: two 1 MiB copies, no IDB writes");
        return Ok(());
    }
    let bl31 = args.bl31.as_ref().context("spl-ab requires --bl31")?;
    let ddr = args.ddr.as_ref().context("spl-ab requires --ddr")?;
    let spl = fs::read(tree.join("spl/u-boot-spl.bin"))?;
    ensure!(!spl.is_empty() && spl.len() <= 0x3f000, "u-boot-spl.bin exceeds RK3308 0x3f000 SRAM limit");
    let (entry, segments) = stock_segments(&fs::read(bl31)?)?;
    ensure!(entry == 0x40000 && segments.len() == 2, "stock RK3308 BL31 must have DRAM/SRAM segments with entry 0x40000");
    let package = tree.join("package");
    fs::create_dir_all(&package)?;
    common::install(ddr, &package.join("ddr.bin"), 0o644)?;
    common::install(&tree.join("spl/u-boot-spl.bin"), &package.join("u-boot-spl.bin"), 0o644)?;
    common::run(Command::new(tree.join("tools/mkimage")).current_dir(&package)
        .args(["-n", "rk3308", "-T", "rksd", "-d", "ddr.bin:u-boot-spl.bin", "idbloader.img"]))?;
    let idb = fs::read(package.join("idbloader.img"))?;
    let idb_manifest = loader::idb_manifest(&idb, &spl)?;
    common::write(&paths.out.join("idbloader.img"), &idb)?;
    common::write(&paths.out.join("idbloader.json"), serde_json::to_vec_pretty(&idb_manifest)?)?;
    for (address, length, name) in [(0x40000, 51200, "atf_1.bin"), (0xfff82000, 8192, "atf_2.bin")] {
        let segment = segments.iter().find(|s| s.address == address).context("missing stock BL31 load segment")?;
        ensure!(segment.data.len() == length, "wrong stock BL31 segment size for {name}");
        common::write(&package.join(name), &segment.data)?;
    }
    for (source, name) in [(tree.join("u-boot-nodtb.bin"), "u-boot-nodtb.bin"),
        (tree.join("u-boot.dtb"), "rk3308-e1.dtb"), (bsp.join("u-boot.its"), "u-boot.its")] {
        common::install(&source, &package.join(name), 0o644)?;
    }
    common::run(Command::new(tree.join("tools/mkimage")).current_dir(&package)
        .args(["-f", "u-boot.its", "u-boot.itb"]))?;
    let fit = fs::read(package.join("u-boot.itb"))?;
    ensure!(fit.len() as u64 <= board.partition("uboot_a")?.sectors * board.storage.sector_bytes, "mainline FIT exceeds board U-Boot slot");
    let images = verify_fit(&fit)?;
    common::run(Command::new(tree.join("tools/mkimage"))
        .args(["-A", "arm64", "-T", "script", "-C", "none", "-n", "E1 Recorder RAUC", "-d"])
        .arg(bsp.join("boot.cmd")).arg(package.join("boot.scr")))?;
    for (source, name) in [(tree.join("u-boot"), "u-boot.elf"), (tree.join("spl/u-boot-spl.bin"), "u-boot-spl.bin"),
        (package.join("u-boot.itb"), "u-boot.itb"), (package.join("boot.scr"), "boot.scr"),
        (package.join("u-boot-nodtb.bin"), "u-boot-nodtb.bin")] {
        common::install(&source, &paths.out.join(name), 0o644)?;
    }
    common::write(&paths.out.join("uboot.json"), serde_json::to_vec_pretty(&serde_json::json!({
        "mode": "spl-ab", "version": version, "commit": crate::fetch::locked(paths, "u-boot")?.rev, "compiler": compiler_version,
        "idb": idb_manifest, "ddr_sha256": common::sha256_file(ddr)?,
        "spl_size": spl.len(), "fit_verified_images": images, "bl31_sha256": common::sha256_file(bl31)?,
        "spl_sha256": common::sha256_file(&paths.out.join("u-boot-spl.bin"))?,
        "fit_sha256": common::sha256_file(&paths.out.join("u-boot.itb"))?,
        "script_sha256": common::sha256_file(&paths.out.join("boot.scr"))?
    }))?)?;
    println!("Built locked mainline with LLVM: u-boot-spl.bin, idbloader.img + SPL SHA-256 manifest, u-boot.itb, boot.scr (no device writes)");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mainline_make_respects_selected_tools_and_integrated_assembler() {
        let command = llvm_make(Path::new("/build"), Path::new("/llvm/bin/clang"), "/host/include", "/host/lib");
        let args = command.get_args().map(|arg| arg.to_str().unwrap()).collect::<Vec<_>>();
        for flag in ["LLVM=1", "CROSS_COMPILE=", "CLANG_FLAGS=-fintegrated-as",
            "CC=/llvm/bin/clang --target=aarch64-linux-gnu"] {
            assert!(args.contains(&flag));
        }
        // Host-only validation may export tool overrides; do not assume its
        // PATH defaults are the same as the LLVM device development shell.
        for (name, variables, default) in [
            ("HOSTCC", &["HOSTCC", "CLANG", "CC"][..], "clang"),
            ("HOSTCXX", &["HOSTCXX", "CLANGXX", "CXX"][..], "clang++"),
            ("LD", &["LLD", "LD"][..], "ld.lld"),
            ("AR", &["LLVM_AR", "AR"][..], "llvm-ar"),
            ("OBJCOPY", &["LLVM_OBJCOPY", "OBJCOPY"][..], "llvm-objcopy"),
        ] {
            let expected = format!("{name}={}", common::tool(variables, default).display());
            assert!(args.contains(&expected.as_str()), "{expected}");
        }
    }
    #[test]
    fn mainline_bsp_uses_partlabels_and_watchdog_boot_flow() {
        let bsp = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../bsp/uboot-mainline");
        let mut config = fs::read_to_string(bsp.join(DEFCONFIG)).unwrap();
        config.push_str("\nCONFIG_ARM64=y\nCONFIG_SPL=y\n");
        verify_mainline_config(&config).unwrap();
        let script = fs::read_to_string(bsp.join("boot.cmd")).unwrap();
        assert!(script.contains("wdt start 60000"));
        assert!(script.contains("root=PARTLABEL=rootfs_${slot}"));
        assert!(fs::read_to_string(bsp.join("u-boot.its")).unwrap().contains("U-Boot"));
    }
    #[test]
    fn mainline_spl_keeps_four_live_silicon_fixes() {
        let bsp = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../bsp/uboot-mainline");
        let config = fs::read_to_string(bsp.join(DEFCONFIG)).unwrap();
        assert!(config.contains("# CONFIG_DEBUG_UART is not set"));
        let spl = fs::read_to_string(bsp.join("patches/0002-e1-spl-ab-fit-and-maskrom-fallback.patch")).unwrap();
        for fix in ["#include <dm/device-internal.h>", "desc->hwpart != 0",
            "(void)device_probe(desc->bdev);", "part_init(desc);",
            "((struct mmc_config *)mmc->cfg)->b_max = 1;"] {
            assert!(spl.contains(fix), "{fix}");
        }
        let brom = fs::read_to_string(bsp.join("patches/0001-e1-board-dts-and-motor-silence.patch")).unwrap();
        assert!(brom.contains("readl(BROM_BOOTSOURCE_ID_ADDR) != BROM_BOOTSOURCE_USB &&"));
    }
    #[test]
    fn stock_bl3x_segment_hash_is_verified_before_extraction() {
        let mut image = vec![0u8; 2560];
        image[..4].copy_from_slice(b"BL3X");
        image[8..12].copy_from_slice(&3u32.to_le_bytes());
        image[12..16].copy_from_slice(&((1u32 << 16) | (848 / 4)).to_le_bytes());
        image[832..836].copy_from_slice(&0x40000u32.to_le_bytes());
        image[836..840].copy_from_slice(&1u32.to_le_bytes());
        image[1104..1108].copy_from_slice(b"BL31");
        image[1108..1112].copy_from_slice(&4u32.to_le_bytes());
        image[1112..1116].copy_from_slice(&1u32.to_le_bytes());
        let hash = Sha256::digest(&image[2048..]);
        image[800..832].copy_from_slice(&hash);
        assert_eq!(stock_segments(&image).unwrap().0, 0x40000);
        image[2048] = 1;
        assert!(stock_segments(&image).is_err());
    }
}
