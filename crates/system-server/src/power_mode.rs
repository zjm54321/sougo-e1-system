use anyhow::{Result, bail, ensure};
use crate::{cmd, linux};
use std::fs;
use std::os::unix::fs::PermissionsExt;
 

pub fn run(args: &[String]) -> Result<()> {
    let [mode] = args else {
        bail!("usage: system-server normal|minimal|loader|reboot|poweroff");
    };
    match mode.as_str() {
        "loader" => cmd("/sbin/reboot", &["loader"]).map(drop),
        "reboot" => cmd("/sbin/reboot", &[]).map(drop),
        "poweroff" => cmd("/sbin/poweroff", &[]).map(drop),
        "normal" | "minimal" => {
            let temp = tempfile::tempdir_in(e1_core::RUN())?;
            let config = temp.path().join("fw_env.config");
            linux::env_config(&config)?;
            let path = config.to_string_lossy();
            if mode == "minimal" {
                ensure!(
                    fs::metadata(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Prefix, "bin/minimal"))?
                        .permissions()
                        .mode()
                        & 0o111
                        != 0,
                    "Minimal Mode binary is not executable"
                );
            }
            let (var, value) = ("e1_mode", mode.as_str());
            cmd("fw_setenv", &["-c", &path, var, value])?;
            ensure!(
                cmd("fw_printenv", &["-c", &path, "-n", var])?.trim() == value,
                "{var} readback mismatch"
            );
            drop(temp);
            // The normal init owns orderly service shutdown and filesystem unmount.
            cmd("/sbin/reboot", &[])?;
            Ok(())
        }
        _ => bail!("unknown mode: {mode}"),
    }
}

 
