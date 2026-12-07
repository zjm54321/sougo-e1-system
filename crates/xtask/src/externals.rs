//! Native compiler wrappers and CMake/C external builds; no shell wrappers.
use std::{ffi::OsString, fs, os::unix::ffi::OsStringExt, path::{Path, PathBuf}, process::Command};

use anyhow::{ensure, Context, Result};
use sha2::{Digest, Sha256};

use crate::{cli::Profile, common::{self, Paths}, elf};

fn wrapper(paths: &Paths, sysroot: &Path, cxx: bool) -> Result<PathBuf> {
    let sysroot = sysroot.canonicalize()?;
    let digest = format!("{:x}", Sha256::digest(sysroot.as_os_str().as_encoded_bytes()));
    let directory = paths.work.join("toolchains").join(&digest[..16]);
    fs::create_dir_all(&directory)?;
    common::write(&directory.join("sysroot.path"), sysroot.as_os_str().as_encoded_bytes())?;
    let binary = directory.join(if cxx { "e1-musl-cxx" } else { "e1-musl-cc" });
    if fs::symlink_metadata(&binary).is_err() { common::link(std::env::current_exe()?, &binary)?; }
    Ok(binary)
}

pub fn cross_linker(paths: &Paths, sysroot: &Path) -> Result<PathBuf> { wrapper(paths, sysroot, false) }
pub fn cross_cxx_linker(paths: &Paths, sysroot: &Path) -> Result<PathBuf> { wrapper(paths, sysroot, true) }

pub fn is_compiler_wrapper() -> bool {
    std::env::args_os().next().is_some_and(|arg| Path::new(&arg).file_name().is_some_and(|name| name == "e1-musl-cc" || name == "e1-musl-cxx"))
}

pub fn compiler_wrapper() -> Result<()> {
    let mut args = std::env::args_os();
    let executable = PathBuf::from(args.next().context("compiler argv[0] missing")?);
    let cxx = executable.file_name().is_some_and(|name| name == "e1-musl-cxx");
    let directory = executable.parent().context("compiler wrapper must have an absolute path")?;
    let sysroot = PathBuf::from(OsString::from_vec(fs::read(directory.join("sysroot.path"))?));
    let libc = PathBuf::from(std::env::var_os("E1_MUSL_SYSROOT").context("enter nix develop for Nix's musl libc/CRT sysroot")?);
    for file in ["lib/libc.a", "lib/crt1.o", "lib/crti.o", "lib/crtn.o"] { common::require_file(&libc.join(file))?; }
    let resource = PathBuf::from(std::env::var_os("E1_LLVM_RESOURCE_DIR").context("target LLVM compiler-rt resource directory missing")?);
    let runtime = PathBuf::from(std::env::var_os("E1_LLVM_RUNTIME_LIB").context("target LLVM runtime library directory missing")?);
    let mut compiler = compiler_command(&common::raw_clang()?, &sysroot, &libc, &resource, &runtime);
    if cxx {
        let include = std::env::var_os("E1_LIBCXX_INCLUDE").context("target LLVM libc++ headers missing")?;
        compiler.args(["--driver-mode=g++", "-stdlib=libc++", "-isystem"]).arg(include);
    }
    compiler.args(args);
    common::run(&mut compiler)
}

fn compiler_command(clang: &Path, sysroot: &Path, libc: &Path, resource: &Path, runtime: &Path) -> Command {
    let mut compiler = Command::new(clang);
    compiler.args(["--target=aarch64-unknown-linux-musl", "-mcpu=cortex-a35", "-fuse-ld=lld", "--rtlib=compiler-rt", "--unwindlib=libunwind"])
        .arg(format!("--ld-path={}", common::tool(&["LLD", "LD"], "ld.lld").display()))
        .arg(format!("--sysroot={}", sysroot.display()))
        .arg(format!("-resource-dir={}", resource.display()))
        .arg(format!("-B{}/lib", libc.display()))
        .arg("-isystem").arg(libc.join("include"))
        .arg(format!("-L{}/lib", libc.display()))
        .arg(format!("-L{}", runtime.display()));
    compiler
}

fn adbd(paths: &Paths, sysroot: &Path, profile: Profile) -> Result<()> {
    let source = crate::fetch::source(paths, "adbd", "E1_ADBD_SRC");
    common::require_file(&source.join("CMakeLists.txt"))?;
    if source.join(".git").exists() {
        ensure!(common::text(Command::new("git").arg("-C").arg(&source).args(["rev-parse", "HEAD"]))? == crate::fetch::locked(paths, "adbd")?.rev, "adbd source differs from flake.lock");
    }
    let private = common::stage(&paths.work, "adbd")?;
    let tree = private.join("source");
    common::copy_tree(&source, &tree)?;
    for vendor in crate::fetch::vendors(paths)? {
        let relative = common::relative_path(&vendor.path)?;
        let vendor_source = paths.work.join("sources/adbd").join(&relative);
        ensure!(common::text(Command::new("git").arg("-C").arg(&vendor_source).args(["rev-parse", "HEAD"]))? == vendor.rev, "adbd vendor revision mismatch: {}; run cargo xtask fetch", vendor.path);
        common::copy_tree(&vendor_source, &tree.join(relative))?;
    }
    for vendor in ["adb", "core", "libbase", "logging"] {
        let patches = tree.join("patches").join(vendor);
        for patch in common::walk(&patches)?.into_iter().filter(|p| p.extension().is_some_and(|e| e == "patch")) {
            common::patch(&tree.join("vendor").join(vendor), &patch)?;
        }
    }
    let main = tree.join("vendor/adb/daemon/main.cpp");
    let mut text = fs::read_to_string(&main)?;
    let start = text.find("    bool is_usb = false;").context("adbd USB-only patch start missing")?;
    let end = start + text[start..].find("    LOG(INFO) << \"adbd started\";").context("adbd USB-only patch end missing")?;
    text.replace_range(start..end, "    if (access(USB_FFS_ADB_EP0, F_OK) != 0) {\n        PLOG(FATAL) << \"FunctionFS endpoint missing: \" << USB_FFS_ADB_EP0;\n    }\n    usb_init();\n\n");
    common::write(&main, text)?;
    let build = private.join("build");
    let mut flags = "-mcpu=cortex-a35 -DANDROID_HOST_MUSL=1 -ffunction-sections -fdata-sections".to_owned();
    let mut linker = "-fuse-ld=lld -Wl,--dynamic-linker=/lib/ld-musl-aarch64.so.1 -Wl,-z,stack-size=2097152 -Wl,--gc-sections".to_owned();
    if profile == Profile::Release { flags.push_str(" -flto=thin"); linker.push_str(" -flto=thin"); }
    common::run(Command::new("cmake").arg("-S").arg(&tree).arg("-B").arg(&build).args(["-G", "Ninja",
        "-DCMAKE_SYSTEM_NAME=Linux", "-DCMAKE_SYSTEM_PROCESSOR=aarch64", "-DCMAKE_SKIP_RPATH=ON",
        "-DANDROID_TOOLS_BUILD_ADBD_ONLY=ON", "-DANDROID_TOOLS_ADBD_USB=ON", "-DANDROID_TOOLS_ADBD_FULLY_STATIC=OFF",
        "-DANDROID_TOOLS_USE_BUNDLED_FMT=ON", "-DANDROID_TOOLS_PATCH_VENDOR=OFF"])
        .arg(format!("-DCMAKE_C_COMPILER={}", cross_linker(paths, sysroot)?.display()))
        .arg(format!("-DCMAKE_CXX_COMPILER={}", cross_cxx_linker(paths, sysroot)?.display()))
        .arg(format!("-DCMAKE_AR={}", common::tool(&["LLVM_AR", "AR"], "llvm-ar").display()))
        .arg(format!("-DCMAKE_RANLIB={}", common::tool(&["LLVM_RANLIB", "RANLIB"], "llvm-ranlib").display()))
        .arg(format!("-DCMAKE_BUILD_TYPE={}", if profile == Profile::Release { "Release" } else { "Debug" }))
        .arg(format!("-DCMAKE_SYSROOT={}", sysroot.display()))
        .arg(format!("-DCMAKE_C_FLAGS={flags}")).arg(format!("-DCMAKE_CXX_FLAGS={flags}"))
        .arg(format!("-DCMAKE_EXE_LINKER_FLAGS={linker}")))?;
    common::run(Command::new("cmake").arg("--build").arg(&build).args(["--target", "adbd", "--parallel", "4"]))?;
    common::install(&build.join("vendor/adbd"), &paths.out.join("bin/adbd"), 0o755)?;
    Ok(())
}

fn umtprd(paths: &Paths, sysroot: &Path, profile: Profile) -> Result<()> {
    let source = crate::fetch::source(paths, "umtprd", "E1_UMTPRD_SRC");
    common::require_file(&source.join("Makefile"))?;
    let stage = common::stage(&paths.work, "umtprd")?;
    let tree = stage.join("source");
    common::copy_tree(&source, &tree)?;
    let compiler = cross_linker(paths, sysroot)?;
    let mut objects = Vec::new();
    for file in common::walk(&tree.join("src"))?.into_iter().filter(|p| p.extension().is_some_and(|e| e == "c")) {
        let object = stage.join("objects").join(file.strip_prefix(&tree)?).with_extension("o");
        fs::create_dir_all(object.parent().context("object parent")?)?;
        let mut command = Command::new(&compiler);
        command.arg("-I").arg(tree.join("inc")).args(["-Wall", "-ffunction-sections", "-fdata-sections"])
            .args(if profile == Profile::Debug { &["-O0", "-g", "-DDEBUG"][..] } else { &["-O3", "-flto=thin"][..] })
            .arg("-c").arg(file).arg("-o").arg(&object);
        common::run(&mut command)?;
        objects.push(object);
    }
    ensure!(!objects.is_empty(), "umtprd source has no C files");
    fs::create_dir_all(paths.out.join("bin"))?;
    let mut command = Command::new(compiler);
    command.args(objects).args(["-pthread", "-lrt", "-Wl,--gc-sections"]);
    if profile == Profile::Release { command.arg("-flto=thin"); }
    common::run(command.arg("-o").arg(paths.out.join("bin/umtprd")))?;
    Ok(())
}

fn odas(paths: &Paths, sysroot: &Path, profile: Profile) -> Result<()> {
    let source = crate::fetch::source(paths, "odas", "E1_ODAS_SRC");
    common::require_file(&source.join("CMakeLists.txt"))?;
    let stage = common::stage(&paths.work, "odas")?;
    let tree = stage.join("source");
    let build = stage.join("build");
    common::copy_tree(&source, &tree)?;
    common::run(Command::new("cmake").arg("-S").arg(&tree).arg("-B").arg(&build).args(["-G", "Ninja",
        "-DCMAKE_SYSTEM_NAME=Linux", "-DCMAKE_SYSTEM_PROCESSOR=aarch64", "-DCMAKE_SKIP_RPATH=ON"])
        .arg(format!("-DCMAKE_BUILD_TYPE={}", if profile == Profile::Release { "Release" } else { "Debug" }))
        .arg(format!("-DCMAKE_SYSROOT={}", sysroot.display()))
        .arg(format!("-DCMAKE_FIND_ROOT_PATH={}", sysroot.display()))
        .arg("-DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER").arg("-DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY").arg("-DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY")
        .arg(format!("-DCMAKE_C_COMPILER={}", cross_linker(paths, sysroot)?.display()))
        .arg(format!("-DCMAKE_CXX_COMPILER={}", cross_cxx_linker(paths, sysroot)?.display()))
        .arg(format!("-DCMAKE_AR={}", common::tool(&["LLVM_AR", "AR"], "llvm-ar").display()))
        .arg(format!("-DCMAKE_RANLIB={}", common::tool(&["LLVM_RANLIB", "RANLIB"], "llvm-ranlib").display()))
        .env("PKG_CONFIG_ALLOW_CROSS", "1").env("PKG_CONFIG_SYSROOT_DIR", sysroot)
        .env("PKG_CONFIG_LIBDIR", sysroot.join("usr/lib/pkgconfig")))?;
    common::run(Command::new("cmake").arg("--build").arg(&build).args(["--target", "odaslive", "--parallel", "4"]))?;
    let binary = common::walk(&build)?.into_iter().find(|p| p.file_name().is_some_and(|n| n == "odaslive") && p.is_file())
        .context("ODAS build did not produce odaslive")?;
    common::install(&binary, &paths.out.join("bin/odas"), 0o755)
}

pub fn build(paths: &Paths, sysroot: &Path, profile: Profile, full: bool) -> Result<()> {
    ensure!(common::text(Command::new(common::tool(&["CLANG", "CC"], "clang")).arg("--version"))?.contains("clang"), "C externals require Clang");
    ensure!(common::text(Command::new(common::tool(&["LLD", "LD"], "ld.lld")).arg("--version"))?.contains("LLD"), "C externals require LLD");
    fs::create_dir_all(paths.out.join("bin"))?;
    umtprd(paths, sysroot, profile)?;
    if full { adbd(paths, sysroot, profile)?; odas(paths, sysroot, profile)?; }
    for binary in if full { &["adbd", "umtprd", "odas"][..] } else { &["umtprd"][..] } {
        elf::dependencies(&fs::read(paths.out.join("bin").join(binary))?)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn musl_linker_uses_llvm_runtime_and_nix_libc_crt() {
        let command = compiler_command(Path::new("/llvm/clang"), Path::new("/alpine"), Path::new("/nix-musl"), Path::new("/llvm-resource"), Path::new("/llvm-runtime"));
        let args: Vec<_> = command.get_args().map(|arg| arg.to_str().unwrap()).collect();
        for flag in ["--target=aarch64-unknown-linux-musl", "-fuse-ld=lld", "--rtlib=compiler-rt", "--unwindlib=libunwind", "-B/nix-musl/lib", "-L/nix-musl/lib"] {
            assert!(args.contains(&flag));
        }
        assert!(!args.iter().any(|arg| arg.contains("gcc")));
    }
}
