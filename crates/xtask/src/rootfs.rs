//! Signed rootless Alpine assembly, musl runtime closure and filesystem images.
use std::{collections::BTreeSet, fs::{self, OpenOptions}, os::unix::fs::PermissionsExt,
    path::{Path, PathBuf}, process::Command};

use anyhow::{ensure, Context, Result};
use sha2::{Digest, Sha512};

use crate::{cli::{FilesystemArgs, Profile, RootfsArgs}, common::{self, Paths}, elf, externals, ota, version::{self, BuildVersion}};

pub const PACKAGES: [&str; 18] = ["alpine-baselayout", "busybox", "musl", "s6", "eudev", "iwd",
    "bluez", "bluez-alsa", "rauc", "u-boot-tools", "openssh-server", "alsa-utils", "chrony", "flac", "ca-certificates",
    "doas", "doas-sudo-shim", "openresolv",
    ];

pub const RUST_BINARIES: [&str; 4] = ["system-server", "system-ui", "bootanim", "minimal"];

pub fn ui_package(paths: &Paths) -> Result<String> {
    let metadata: serde_json::Value = serde_json::from_slice(&common::output(
        Command::new(common::tool(&["CARGO"], "cargo")).current_dir(&paths.repo).args(["metadata", "--no-deps", "--format-version=1"])
    )?)?;
    metadata["packages"].as_array().context("Cargo packages missing")?.iter()
         .find_map(|package| package["name"].as_str().filter(|name| *name == "system-ui").map(str::to_owned))
        .context("UI workspace package missing")
}

fn app_destinations() -> Vec<(&'static str, PathBuf)> {
    RUST_BINARIES.into_iter().chain(["adbd", "umtprd", "odas"])
        .map(|binary| (binary, e1_core::paths().prefix_dir.join("bin").strip_prefix("/").expect("absolute prefix").join(binary))).collect::<Vec<_>>()
}

fn install_app_links(root: &Path) -> Result<()> {
    for binary in ["adbd", "umtprd"] {
        common::link(e1_core::paths().prefix_dir.join("bin").join(binary),
            &root.join("usr/sbin").join(binary))?;
    }
    Ok(())
}

const KEYS: [(&str, &str); 3] = [
    ("alpine-devel@lists.alpinelinux.org-58199dcc.rsa.pub", "e4f9e314f8e506fba2cb3e599c6412a036ec37ce3a54990fc7d80a821d8728f40ee3b4aa8a15218d50341fa785d9ddf7c7471f45018c6a2065ab13664a1aa9e9"),
    ("alpine-devel@lists.alpinelinux.org-616ae350.rsa.pub", "51a5ec21283fe218809b2325202e1f8c9b2551705db48254b9d48a04f4ed0075de51e9886c4704647ffb309fd32d9850d14013848a53038039e85011251fe1cc"),
    ("alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub", "8b9c2208c904c9f34d9d01d3d68b224208530e684265df214deb8c9e6b4b19633aa48a405e673249c9e93a8ee194a336e951cd82a4e27e5e66e85fdc5e0d495e"),
];

pub fn assemble_apks(paths: &Paths, root: &Path, repository: &str, packages: &[&str]) -> Result<()> {
    ensure!(repository.starts_with("https://") && !repository.contains(['\n', '\r']), "Alpine repository must be an HTTPS URL");
    let keys = root.join("etc/apk/keys");
    fs::create_dir_all(&keys)?;
    for (name, expected) in KEYS {
        let destination = keys.join(name);
        common::run(Command::new("curl").args(["--fail", "--location", "--proto", "=https", "--tlsv1.2", "--connect-timeout", "10", "--max-time", "60", "--retry", "2"])
            .arg(format!("https://raw.githubusercontent.com/alpinelinux/aports/master/main/alpine-keys/{}", name.replace('@', "%40")))
            .args(["-o"]).arg(&destination))?;
        ensure!(format!("{:x}", Sha512::digest(fs::read(&destination)?)) == expected, "Alpine signing key SHA-512 mismatch: {name}");
    }
    common::write(&root.join("etc/apk/repositories"), format!("{}/main\n{}/community\n", repository.trim_end_matches('/'), repository.trim_end_matches('/')))?;
    fs::create_dir_all(root.join("var/cache/apk"))?;
    let apk = std::env::var_os("APK").unwrap_or_else(|| "apk".into());
    common::run(Command::new("fakeroot").args(["--"]).arg(apk).args(["--root"]).arg(root)
        .args(["--arch", "aarch64", "--keys-dir"]).arg(&keys)
        .args(["--initdb", "--no-scripts", "--no-cache", "add"]).args(packages))?;
    common::write(&paths.work.join("alpine-repository.txt"), repository)?;
    Ok(())
}

/// APK's BusyBox manifest has absolute applet paths, one per line.
pub fn busybox_manifest(text: &str) -> Result<Vec<PathBuf>> {
    let mut entries = BTreeSet::new();
    for line in text.lines().map(str::trim).filter(|line| !line.is_empty() && !line.starts_with('#')) {
        ensure!(line.starts_with('/'), "BusyBox applet path must be absolute: {line}");
        let path = common::relative_path(line)?;
        ensure!(["bin", "sbin", "usr/bin", "usr/sbin"].iter().any(|parent| path.parent() == Some(Path::new(parent))), "unexpected BusyBox applet directory: {line}");
        if path != Path::new("bin/busybox") { entries.insert(path); }
    }
    ensure!(!entries.is_empty(), "BusyBox applet manifest is empty");
    Ok(entries.into_iter().collect())
}

pub fn populate_busybox(root: &Path) -> Result<usize> {
    common::require_file(&root.join("bin/busybox"))?;
    let manifest = fs::read_to_string(root.join("etc/busybox-paths.d/busybox"))?;
    let mut count = 0;
    for relative in busybox_manifest(&manifest)? {
        let target = root.join(relative);
        // lstat also preserves dangling package symlinks.
        if fs::symlink_metadata(&target).is_ok() { continue; }
        common::link("/bin/busybox", &target)?;
        count += 1;
    }
    Ok(count)
}

pub fn os_release(alpine: &str) -> Result<String> {
    let alpine = alpine.trim();
    ensure!(!alpine.is_empty() && alpine.chars().all(|c| c.is_ascii_alphanumeric() || ".-_".contains(c)), "invalid /etc/alpine-release");
    Ok(format!("NAME=\"Alpine Linux\"\nID=alpine\nVERSION_ID={alpine}\nPRETTY_NAME=\"Alpine Linux {alpine}\"\nHOME_URL=\"https://alpinelinux.org/\"\nBUG_REPORT_URL=\"https://gitlab.alpinelinux.org/alpine/aports/-/issues\"\n"))
}

pub fn write_identity(root: &Path, info: &BuildVersion) -> Result<()> {
    let board = e1_core::Board::load()?;
    let paths = e1_core::paths();
    let alpine = fs::read_to_string(root.join("etc/alpine-release"))?;
    common::write(&root.join(paths.os_release().strip_prefix("/")?), os_release(&alpine)?)?;
    common::write(&root.join(paths.build_prop().strip_prefix("/")?), format!(
        "ro.product.model={}\nro.product.device={}\nro.e1.os=Alpine Linux {}\nro.e1.base=Alpine Linux {} (edge, musl)\nro.build.id={}\nro.build.version.incremental={}\nro.build.type={}\nro.build.date={}\nro.build.git={}\nro.build.profile={}\nro.e1.build.id={}\nro.e1.build.type={}\n",
        board.model, board.board_id, alpine.trim(), alpine.trim(), info.build_id, info.tag, info.build_type, info.build_date, info.git_hash, info.profile, info.build_id, info.build_type))?;
    common::write(&root.join(paths.config_dir.strip_prefix("/")?).join("build.json"), serde_json::to_vec_pretty(info)?)?;
    Ok(())
}

pub fn assert_no_python(root: &Path) -> Result<()> {
    for path in common::walk(root)? {
        let name = path.file_name().context("missing rootfs filename")?.to_string_lossy();
        ensure!(!name.starts_with("python") && !name.ends_with(".py") && !name.ends_with(".pyc") && !name.ends_with(".pyo"),
            "Python artifact forbidden on device: {}", path.display());
    }
    if root.join("lib/apk/db/installed").is_file() {
        ensure!(!fs::read_to_string(root.join("lib/apk/db/installed"))?.lines().any(|line| line.starts_with("P:python") || line.starts_with("P:py3-")),
            "Python package in Alpine dependency closure");
    }
    Ok(())
}

/// Resolve target symlinks inside the root, never through the host's /lib.
pub fn target_file(root: &Path, relative: &Path) -> Result<PathBuf> {
    let mut relative = relative.to_owned();
    for _ in 0..32 {
        ensure!(relative.components().all(|c| matches!(c, std::path::Component::Normal(_))), "unsafe target symlink");
        let path = root.join(&relative);
        let metadata = fs::symlink_metadata(&path).with_context(|| format!("missing target library {}", path.display()))?;
        if !metadata.file_type().is_symlink() { return Ok(path); }
        let link = fs::read_link(&path)?;
        let joined = if link.is_absolute() { PathBuf::from(link.strip_prefix("/")?) }
            else { relative.parent().context("target symlink has no parent")?.join(link) };
        let mut normalized = PathBuf::new();
        for part in joined.components() {
            match part {
                std::path::Component::Normal(c) => normalized.push(c),
                std::path::Component::CurDir => {},
                std::path::Component::ParentDir => { ensure!(normalized.pop(), "target symlink escapes root"); },
                _ => anyhow::bail!("unsafe target symlink"),
            }
        }
        relative = normalized;
    }
    anyhow::bail!("target symlink loop");
}

pub fn install_closure(source_root: &Path, destination_root: &Path, files: &[PathBuf]) -> Result<()> {
    let mut queue = files.to_vec();
    // Musl's loader is needed for the dynamic programs; install the exact target
    // ELF even when the source library path is an absolute Alpine symlink.
    queue.push(PathBuf::from("lib/ld-musl-aarch64.so.1"));
    let mut seen = BTreeSet::new();
    while let Some(relative) = queue.pop() {
        if !seen.insert(relative.clone()) { continue; }
        let source = target_file(source_root, &relative)?;
        let content = fs::read(&source)?;
        if content.starts_with(b"\x7fELF") {
            for library in elf::dependencies(&content)? {
                let found = ["lib", "usr/lib"].iter().map(|p| Path::new(p).join(&library))
                    .find(|p| fs::symlink_metadata(source_root.join(p)).is_ok())
                    .with_context(|| format!("missing musl dependency {library} for {}", relative.display()))?;
                queue.push(found);
            }
        }
        let destination = destination_root.join(relative);
        if fs::symlink_metadata(&destination).is_ok() { continue; }
        common::write(&destination, &content)?;
        fs::set_permissions(destination, source.metadata()?.permissions())?;
    }
    Ok(())
}

pub fn build_rust(paths: &Paths, sysroot: &Path, profile: Profile, binaries: &[&str]) -> Result<()> {
    common::require_file(&paths.repo.join("Cargo.toml"))?;
    let target = paths.repo.join("target");
    let linker = externals::cross_linker(paths, sysroot)?;
    let ui = ui_package(paths)?;
    for (package, selected, features) in [
        ("system-server", &["system-server"][..], None),
        ("bootanim", &["bootanim"][..], None),
        ("minimal", &["minimal"][..], None),
        (ui.as_str(), &["system-ui"][..], Some("fbdev")),
    ] {
        let selected: Vec<_> = selected.iter().filter(|binary| binaries.contains(binary)).collect();
        if selected.is_empty() { continue; }
        let mut command = rust_command(paths, &target, profile, package, features);
        for binary in selected { command.args(["--bin", if *binary == "system-ui" { ui.as_str() } else { binary }]); }
        command.env("CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_LINKER", &linker)
        .env("CC_aarch64_unknown_linux_musl", &linker)
        .env("CXX_aarch64_unknown_linux_musl", externals::cross_cxx_linker(paths, sysroot)?)
        .env("AR_aarch64_unknown_linux_musl", common::tool(&["LLVM_AR", "AR"], "llvm-ar"))
        .env("CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_RUSTFLAGS", "-C target-cpu=cortex-a35 -C target-feature=+crt-static -C link-self-contained=no -C link-arg=-fuse-ld=lld")
        .env("PKG_CONFIG_ALLOW_CROSS", "1").env("PKG_CONFIG_SYSROOT_DIR", sysroot)
        .env("PKG_CONFIG_LIBDIR", format!("{}/usr/lib/pkgconfig:{}/usr/share/pkgconfig", sysroot.display(), sysroot.display()));
        common::run(&mut command)?;
    }
    for binary in binaries {
        let origin = target.join("aarch64-unknown-linux-musl").join(profile.to_string()).join(if *binary == "system-ui" { ui.as_str() } else { binary });
        common::install(&origin, &paths.out.join("bin").join(binary), 0o755)?;
    }
    Ok(())
}

pub fn packages(paths: &Paths, args: &RootfsArgs) -> Result<()> {
    paths.prepare()?;
    let _lock = common::Lock::acquire(&paths.work.join("packages.lock"))?;
    let sysroot = sysroot(paths, &args.repository)?;
    build_rust(paths, &sysroot, args.profile, &RUST_BINARIES)?;
    externals::build(paths, &sysroot, args.profile, true)
}

fn rust_command(paths: &Paths, target: &Path, profile: Profile, package: &str, features: Option<&str>) -> Command {
    let mut command = Command::new(common::tool(&["CARGO"], "cargo"));
    command.env("RUSTC", common::tool(&["RUSTC"], "rustc"));
    command.current_dir(&paths.repo).args(["build", "--locked", "--package", package, "--target", "aarch64-unknown-linux-musl", "--target-dir"]).arg(target);
    if profile == Profile::Release { command.arg("--release"); }
    if let Some(features) = features { command.args(["--no-default-features", "--features", features]); }
    command
}

pub fn sysroot(paths: &Paths, repository: &str) -> Result<PathBuf> {
    if let Some(path) = std::env::var_os("MUSL_SYSROOT") {
        let path = PathBuf::from(path);
        common::require_file(&path.join("usr/include/stdlib.h"))?;
        return Ok(path);
    }
    // Development packages remain in a separate build-only root, never on-device.
    let root = common::stage(&paths.work, "musl-sysroot")?;
    assemble_apks(paths, &root, repository, &["musl-dev", "linux-headers", "alsa-lib-dev",
        "libconfig-dev", "fftw-dev", "json-c-dev", "openssl-dev", "zlib-dev", "libusb-dev", "libsamplerate-dev", "opus-dev"])?;
    // LLVM's C++/unwind runtime supplies C externals, never a compiler package.
    let runtime = PathBuf::from(std::env::var_os("E1_LLVM_RUNTIME_LIB").context("enter nix develop for the target LLVM runtime")?);
    for library in common::walk(&runtime)?.into_iter().filter(|path| path.is_file()
        && path.file_name().is_some_and(|name| name.to_string_lossy().contains(".so"))) {
        common::install(&library, &root.join("usr/lib").join(library.file_name().context("runtime filename")?), 0o755)?;
    }
    Ok(root)
}

fn install_apps(paths: &Paths, root: &Path, sysroot: &Path) -> Result<()> {
    let mut installed = Vec::new();
    for (binary, destination) in app_destinations() {
        let source = paths.out.join("bin").join(binary);
        let content = fs::read(&source).with_context(|| format!("missing built binary {}; run without --prebuilt", source.display()))?;
        elf::dependencies(&content)?;
        common::install(&source, &root.join(&destination), 0o755)?;
        installed.push(destination);
        // Resolve dependencies from the build sysroot, but never install its dev packages.
        for library in elf::dependencies(&content)? {
            let path = ["lib", "usr/lib"].iter().map(|dir| Path::new(dir).join(&library))
                .find(|p| fs::symlink_metadata(sysroot.join(p)).is_ok()).with_context(|| format!("missing target library {library}"))?;
            install_closure(sysroot, root, &[path])?;
        }
    }
    install_closure(sysroot, root, &[])?;
    ensure!(installed.len() == RUST_BINARIES.len() + 3, "incomplete app closure");
    install_app_links(root)?;
    Ok(())
}

fn configure(paths: &Paths, root: &Path, profile: Profile) -> Result<()> {
    let board = e1_core::Board::load()?;
    let fhs = e1_core::paths();
    let overlay = paths.repo.join("system/alpine/overlay");
    assert_no_python(&overlay)?;
    common::copy_tree(&overlay, root)?;
    common::install(&paths.repo.join("bsp/assets/boot_logo/boot_anim.sba"), &root.join(fhs.prefix_dir.strip_prefix("/")?).join("share/e1/boot_anim.sba"), 0o644)?;
    let models = crate::models::prepare(paths)?;
    common::copy_tree(&models, &root.join(fhs.prefix_dir.strip_prefix("/")?).join("share/e1/models"))?;
    common::write(&root.join("etc/hostname"), format!("{}\n", board.hostname))?;
    common::write(&root.join("etc/machine-id"), "")?;
    let template = fs::read_to_string(root.join("etc/e1/paths.env"))?;
    let mut environment = template;
    for (key, value) in [("STATE_DIR", &fhs.state_dir), ("RUNTIME_DIR", &fhs.runtime_dir),
        ("CONFIG_DIR", &fhs.config_dir), ("PREFIX_DIR", &fhs.prefix_dir)] {
        environment = environment.replace(&format!("@E1_{key}@"), &value.to_string_lossy());
    }
    environment.push_str(&format!("export E1_USER='{}'\n", board.user));
    common::write(&root.join("etc/e1/paths.env"), environment)?;
    common::write(&root.join("etc/rauc/system.conf"), ota::system_config())?;
    common::install(&paths.repo.join("system/keys/rauc-ca.cert.pem"), &root.join("etc/rauc/ca.cert.pem"), 0o644)?;
    common::write(&root.join("etc/fstab"), "proc /proc proc defaults 0 0\nsysfs /sys sysfs defaults 0 0\ndevtmpfs /dev devtmpfs defaults 0 0\ntmpfs /run tmpfs mode=0755,nosuid,nodev 0 0\n/dev/disk/by-partlabel/data /data ext4 defaults,noatime 0 2\n")?;
    for name in ["dev", "proc", "sys", "run", "tmp", "data", "etc/s6/scan"] { fs::create_dir_all(root.join(name))?; }
    fs::set_permissions(root.join("tmp"), fs::Permissions::from_mode(0o1777))?;
    // --no-scripts deliberately skips target account creation; reproduce only
    // the service accounts rather than executing foreign post-install scripts.
    let home = format!("/home/{}", board.user);
    for (name, id, home) in [("messagebus", 100, e1_core::runtime::fhs(e1_core::runtime::PathRoot::VarLib, "dbus")), ("chrony", 101, e1_core::runtime::fhs(e1_core::runtime::PathRoot::VarLib, "chrony")), ("sshd", 102, "/var/empty"), (board.user.as_str(), 1000, home.as_str())] {
        let shell = if id == 1000 { "/bin/sh" } else { "/sbin/nologin" };
        for (file, entry) in [("passwd", format!("{name}:x:{id}:{id}:{name}:{home}:{shell}\n")),
            ("group", format!("{name}:x:{id}:\n")), ("shadow", format!("{name}:!:20000:0:99999:7:::\n"))] {
            let path = root.join("etc").join(file);
            let mut text = if path.is_file() { fs::read_to_string(&path)? } else { String::new() };
            if !text.lines().any(|line| line.starts_with(&format!("{name}:"))) {
                if !text.is_empty() && !text.ends_with('\n') { text.push('\n'); }
                text.push_str(&entry);
                common::write(&path, text)?;
            }
        }
        fs::create_dir_all(root.join(common::relative_path(home)?))?;
    }
    let password = String::from_utf8(common::output(Command::new("openssl").args(["passwd", "-6", board.user.as_str()]))?)?;
    let shadow_path = root.join("etc/shadow");
    let mut shadow: Vec<String> = fs::read_to_string(&shadow_path)?.lines()
        .filter(|line| !line.starts_with("root:") && !line.starts_with(&format!("{}:", board.user)))
        .map(str::to_owned).collect();
    for name in ["root", board.user.as_str()] {
        shadow.push(format!("{name}:{}:20000:0:99999:7:::", password.trim()));
    }
    common::write(&shadow_path, format!("{}\n", shadow.join("\n")))?;
    let group_path = root.join("etc/group");
    let mut groups: Vec<String> = fs::read_to_string(&group_path)?.lines().map(str::to_owned).collect();
    if let Some(wheel) = groups.iter_mut().find(|line| line.starts_with("wheel:")) {
        let mut fields: Vec<_> = wheel.split(':').map(str::to_owned).collect();
        if !fields[3].split(',').any(|name| name == board.user) {
            if !fields[3].is_empty() { fields[3].push(','); }
            fields[3].push_str(&board.user);
        }
        *wheel = fields.join(":");
    } else { groups.push(format!("wheel:x:10:{}", board.user)); }
    common::write(&group_path, format!("{}\n", groups.join("\n")))?;
    common::write(&root.join("etc/doas.d/10-wheel.conf"), "permit nopass :wheel\n")?;
    fs::set_permissions(root.join("etc/shadow"), fs::Permissions::from_mode(0o600))?;
    for directory in ["root/.ssh", "var/lib/iwd", "var/lib/bluetooth", "var/lib/chrony", "var/lib/alsa"] {
        fs::create_dir_all(root.join(directory))?;
    }
    configure_services(&overlay, root, profile)
}

fn configure_services(overlay: &Path, root: &Path, _profile: Profile) -> Result<()> {
    common::copy_tree(&overlay.join("etc/s6"), &root.join("etc/s6"))?;
    common::write(&root.join("etc/e1/service-manager"), "/sbin/init\n")?;
    Ok(())
}

pub fn make_image(stage: &Path, image: &Path, label: &str, bytes: u64, profile: Profile, boot: bool) -> Result<()> {
    let mut command = Command::new("fakeroot");
    command.args(["--"]).arg(std::env::current_exe()?).args(["__filesystem", "--stage"]).arg(stage)
        .args(["--image"]).arg(image).args(["--label", label, "--bytes"]).arg(bytes.to_string())
        .args(["--profile"]).arg(profile.to_string());
    if boot { command.arg("--boot"); }
    common::run(&mut command)
}

pub fn filesystem(args: &FilesystemArgs) -> Result<()> {
    ensure!(std::env::var_os("FAKEROOTKEY").is_some(), "filesystem assembly must run under fakeroot");
    ensure!(args.stage.is_dir() && args.bytes > 0 && !args.label.is_empty(), "invalid filesystem inputs");
    ensure!(!fs::symlink_metadata(&args.image).is_ok_and(|m| m.file_type().is_symlink()), "redirected filesystem output");
    common::run(Command::new("chown").args(["-hR", "0:0"]).arg(&args.stage))?;
    if args.profile == Profile::Debug || args.boot {
        let file = OpenOptions::new().create(true).truncate(true).write(true).open(&args.image)?;
        file.set_len(args.bytes)?;
        let mut command = Command::new("mke2fs");
        command.args(["-q", "-t", "ext4", "-F", "-L", &args.label, "-m", "0", "-E", "root_owner=0:0"]);
        if args.boot { command.args(["-O", "^orphan_file,^metadata_csum_seed,^metadata_csum,^64bit"]); }
        command.arg("-d").arg(&args.stage).arg(&args.image);
        common::run(&mut command)?;
    } else {
        common::run(Command::new("mkfs.erofs").args(["--all-root", "-zlz4hc,9", "-L"]).arg(&args.label).arg(&args.image).arg(&args.stage))?;
    }
    ensure!(fs::metadata(&args.image)?.len() <= args.bytes, "filesystem exceeds its partition");
    Ok(())
}

pub fn run(paths: &Paths, args: &RootfsArgs) -> Result<()> {
    paths.prepare()?;
    let _lock = common::Lock::acquire(&paths.work.join("rootfs.lock"))?;
    let root = common::stage(&paths.work, "alpine-rootfs")?;
    assemble_apks(paths, &root, &args.repository, &PACKAGES)?;
    let sysroot = sysroot(paths, &args.repository)?;
    if !args.prebuilt {
        build_rust(paths, &sysroot, args.profile, &RUST_BINARIES)?;
        externals::build(paths, &sysroot, args.profile, true)?;
    }
    install_apps(paths, &root, &sysroot)?;
    configure(paths, &root, args.profile)?;
    populate_busybox(&root)?;
    let kernel: serde_json::Value = serde_json::from_slice(&fs::read(paths.out.join("kernel.json")).context("run xtask kernel before rootfs")?)?;
    let modules = Path::new(kernel["modules"].as_str().context("kernel module manifest path")?);
    common::copy_tree(modules, &root.join("lib/modules"))?;
    common::run(Command::new("depmod").arg("-b").arg(&root).arg(kernel["release"].as_str().context("kernel release missing")?))?;
    let firmware_dir = std::env::var_os("E1_FIRMWARE_DIR").map(PathBuf::from).unwrap_or_else(|| paths.out.join("firmware"));
    ensure!(firmware_dir.is_dir(), "E1_FIRMWARE_DIR or out/firmware must contain the prepared RTW88/Realtek Bluetooth firmware");
    common::copy_tree(&firmware_dir, &root.join("lib/firmware"))?;
    common::require_file(&root.join("lib/firmware/rtw88/rtw8723d_fw.bin"))?;
    common::require_file(&root.join("lib/firmware/rtl_bt/rtl8723ds_fw.bin"))?;
    let info = version::resolve(paths, args.profile, None)?;
    write_identity(&root, &info)?;
    assert_no_python(&root)?;
    let board = e1_core::Board::load()?;
    make_image(&root, &paths.out.join("rootfs.img"), "rootfs", board.partition("rootfs_a")?.sectors * board.storage.sector_bytes, args.profile, false)?;
    common::write(&paths.out.join("rootfs.json"), serde_json::to_vec_pretty(&serde_json::json!({
        "version": info, "alpine_release": fs::read_to_string(root.join("etc/alpine-release"))?.trim(),
        "filesystem": if args.profile == Profile::Debug { "ext4" } else { "erofs-lz4hc" },
        "rootfs_sha256": common::sha256_file(&paths.out.join("rootfs.img"))?,
        "stage": root, "packages": PACKAGES
    }))?)?;
    println!("Built rootless {} rootfs.img: Alpine musl+s6, zero Python", args.profile);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn busybox_manifest_is_deduplicated_and_absolute() {
        assert_eq!(busybox_manifest("/bin/sh\n/usr/bin/vi\n/bin/sh\n/bin/busybox\n").unwrap(), [PathBuf::from("bin/sh"), PathBuf::from("usr/bin/vi")]);
    }
    #[test]
    fn busybox_manifest_rejects_parent_traversal() {
        assert!(busybox_manifest("/bin/../../escape\n").is_err());
    }
    #[test]
    fn busybox_symlinks_do_not_clobber_package_files() {
        let root = tempfile::tempdir().unwrap();
        common::write(&root.path().join("bin/busybox"), [1]).unwrap();
        common::write(&root.path().join("bin/sh"), b"real package").unwrap();
        common::write(&root.path().join("etc/busybox-paths.d/busybox"), "/bin/sh\n/bin/cat\n").unwrap();
        assert_eq!(populate_busybox(root.path()).unwrap(), 1);
        assert_eq!(fs::read(root.path().join("bin/sh")).unwrap(), b"real package");
        assert_eq!(fs::read_link(root.path().join("bin/cat")).unwrap(), Path::new("/bin/busybox"));
    }
    #[test]
    fn os_release_uses_alpine_version_without_device_branding() {
        let text = os_release("3.25.0\n").unwrap();
        assert!(text.contains("PRETTY_NAME=\"Alpine Linux 3.25.0\""));
        assert!(!text.contains("E1"));
    }
    #[test]
    fn requested_rust_apps_are_staged_under_manifest_prefix_bin() {
        let root = tempfile::tempdir().unwrap();
        install_app_links(root.path()).unwrap();
        assert_eq!(app_destinations().len(), 7);
        for binary in RUST_BINARIES {
            assert!(app_destinations().contains(&(binary, e1_core::paths().prefix_dir.join("bin").strip_prefix("/").unwrap().join(binary))));
        }
        for binary in ["adbd", "umtprd", "odas"] {
            assert!(app_destinations().iter().any(|(name, _)| *name == binary));
        }
    }
    #[test]
    fn alpine_device_package_list_has_no_python() {
        assert!(PACKAGES.iter().all(|package| !package.starts_with("python") && !package.starts_with("py3-")));
        assert!(PACKAGES.contains(&"s6"));
    }
    #[test]
    fn s6_owns_foreground_adbd_in_writable_runtime_scan_for_both_profiles() {
        for profile in [Profile::Debug, Profile::Release] {
            let root = tempfile::tempdir().unwrap();
            let overlay = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../system/alpine/overlay");
            configure_services(&overlay, root.path(), profile).unwrap();
            assert!(fs::read_to_string(root.path().join("etc/s6/services/adbd/run")).unwrap()
                .contains("exec \"$E1_PREFIX_DIR/bin/adbd\""));
            assert!(root.path().join("etc/s6/services/adbd/down").is_file());
            assert!(root.path().join("etc/s6/services/system-server/run").is_file());
            for service in ["bluetoothd", "bluealsa"] {
                assert!(root.path().join("etc/s6/services").join(service).join("run").is_file());
                assert!(!root.path().join("etc/s6/services").join(service).join("down").exists());
            }
            assert!(!root.path().join("etc/s6/services/getty/run").exists());
        }
    }
    #[test]
    fn canonical_overlay_has_no_python_artifacts_or_python_commands() {
        let overlay = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../system/alpine/overlay");
        assert_no_python(&overlay).unwrap();
        for path in common::walk(&overlay).unwrap().into_iter().filter(|path| path.is_file()) {
            let content = fs::read(&path).unwrap();
            assert!(!content.windows(6).any(|bytes| bytes == b"python"), "{}", path.display());
        }
    }
    #[test]
    fn device_cargo_commands_select_native_recorder_and_fbdev_features() {
        let paths = Paths { repo: PathBuf::from("/repo"), work: PathBuf::from("/work"), out: PathBuf::from("/out") };
        for (package, features) in [("rec-core", "all-native-denoisers"), ("system-ui", "fbdev")] {
            let command = rust_command(&paths, Path::new("/repo/target"), Profile::Release, package, Some(features));
            let args: Vec<_> = command.get_args().map(|arg| arg.to_str().unwrap()).collect();
            assert!(args.windows(2).any(|pair| pair == ["--package", package]));
            assert!(args.windows(2).any(|pair| pair == ["--features", features]));
            assert!(args.contains(&"--no-default-features"));
            assert!(!args.contains(&"--workspace"));
        }
    }
}
