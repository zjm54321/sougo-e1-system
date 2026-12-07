//! Model artifacts and checksums have one authority: rec-core/models.json.
use anyhow::{Result, ensure};
use serde::Deserialize;
use std::{fs, path::PathBuf, process::Command};
use crate::common::{self, Paths};

#[derive(Deserialize)]
struct Manifest { models: Vec<Model> }
#[derive(Deserialize)]
struct Model { filename: String, url: String, sha256: String }

pub fn prepare(paths: &Paths) -> Result<PathBuf> {
    let directory = std::env::var_os("E1_MODEL_DIR").map(PathBuf::from)
        .unwrap_or_else(|| paths.work.join("models"));
    let manifest: Manifest = serde_json::from_slice(&fs::read(paths.repo.join("crates/rec-core/models.json"))?)?;
    fs::create_dir_all(&directory)?;
    for model in manifest.models {
        let relative = common::relative_path(&model.filename)?;
        ensure!(relative.components().count() == 1, "model filename must be a basename");
        let destination = directory.join(relative);
        if !destination.exists() {
            let temporary = tempfile::NamedTempFile::new_in(&directory)?;
            common::run(Command::new("curl").args(["--fail", "--location", "--proto", "=https", "--tlsv1.2", "--retry", "2"])
                .arg(&model.url).arg("--output").arg(temporary.path()))?;
            ensure!(common::sha256_file(temporary.path())? == model.sha256, "model SHA-256 mismatch: {}", model.filename);
            temporary.persist(&destination)?;
        }
        ensure!(common::sha256_file(&destination)? == model.sha256, "model SHA-256 mismatch: {}", model.filename);
    }
    Ok(directory)
}
