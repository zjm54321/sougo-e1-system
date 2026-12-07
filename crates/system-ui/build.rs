use std::collections::HashMap;
use std::path::PathBuf;

fn main() {
    let manifest_dir = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let wear_m3_entry = manifest_dir.join("ui/wear_m3/wear_m3.slint");

    println!("cargo:rerun-if-changed=ui");

    let mut libraries = HashMap::new();
    libraries.insert("wear-m3".to_string(), wear_m3_entry);

    let config = slint_build::CompilerConfiguration::new()
        .with_library_paths(libraries);

    slint_build::compile_with_config("ui/app.slint", config)
        .expect("Slint compilation failed");
}
