use std::process::Command;

fn main() {
    if std::env::var_os("CARGO_FEATURE_FLAC").is_none()
        || std::env::var_os("CARGO_FEATURE_NATIVE_FLAC").is_some()
    {
        return;
    }
    for key in [
        "PKG_CONFIG",
        "PKG_CONFIG_PATH",
        "PKG_CONFIG_LIBDIR",
        "PKG_CONFIG_SYSROOT_DIR",
    ] {
        println!("cargo:rerun-if-env-changed={key}");
    }
    println!("cargo:rerun-if-changed=build.rs");
    // A cross build must provide pkg-config's target sysroot/libdir, not host libraries.
    let tool = std::env::var_os("PKG_CONFIG").unwrap_or_else(|| "pkg-config".into());
    let output = Command::new(tool)
        .args(["--libs", "flac >= 1.3"])
        .output()
        .expect("pkg-config is required to locate target libFLAC");
    assert!(
        output.status.success(),
        "libFLAC development files are required: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    for flag in String::from_utf8_lossy(&output.stdout).split_whitespace() {
        if let Some(path) = flag.strip_prefix("-L") {
            println!("cargo:rustc-link-search=native={path}");
        } else if let Some(lib) = flag.strip_prefix("-l") {
            println!("cargo:rustc-link-lib={lib}");
        } else {
            println!("cargo:rustc-link-arg={flag}");
        }
    }
}
