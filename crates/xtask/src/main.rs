//! Native firmware orchestration; external commands are never evaluated by a shell.
mod cli;
mod common;
mod elf;
mod externals;
mod fetch;
mod gpt;
mod image;
mod kernel;
mod loader;
mod models;
mod ota;
mod rootfs;
mod release;
mod uboot;
mod version;

use anyhow::Result;
use clap::Parser;

fn main() -> Result<()> {
    if externals::is_compiler_wrapper() {
        return externals::compiler_wrapper();
    }
    // Also accept Cargo's external-subcommand convention: `cargo xtask ...`.
    let mut args: Vec<_> = std::env::args_os().collect();
    if args.get(1).is_some_and(|arg| arg == "xtask") {
        args.remove(1);
    }
    let cli = cli::Cli::parse_from(args);
    let paths = common::Paths::new(&cli)?;
    match cli.command {
        cli::Command::Test(args) => {
            let models = models::prepare(&paths)?;
            let mut command = std::process::Command::new(common::tool(&["CARGO"], "cargo"));
            command.current_dir(&paths.repo).args(["test", "--locked", "--workspace"])
                .env("RUSTC", common::tool(&["RUSTC"], "rustc")).env("E1_MODEL_DIR", models);
            if !args.args.is_empty() { command.arg("--").args(args.args); }
            common::run(&mut command)
        },
        cli::Command::Preview(args) => common::run(std::process::Command::new(common::tool(&["CARGO"], "cargo"))
            .current_dir(&paths.repo).args(["run", "--locked", "--package", &rootfs::ui_package(&paths)?, "--no-default-features", "--features", "desktop", "--"])
            .env("RUSTC", common::tool(&["RUSTC"], "rustc")).args(args.args)),
        cli::Command::Packages(args) => rootfs::packages(&paths, &args),
        cli::Command::Version(args) => version::run(&paths, &args),
        cli::Command::Kernel(args) => kernel::run(&paths, &args),
        cli::Command::Uboot(args) => uboot::run(&paths, &args),
        cli::Command::Rootfs(args) => rootfs::run(&paths, &args),
        cli::Command::Ota(args) => ota::run(&paths, &args),
        cli::Command::Gpt(args) => gpt::run(&paths, &args),
        cli::Command::Flasher => release::flasher(&paths),
        cli::Command::FlashBundle => release::flash_bundle(&paths),
        cli::Command::Fetch { dry_run } => fetch::run(&paths, dry_run),
        cli::Command::Clean => {
            for directory in [&paths.work, &paths.out] {
                anyhow::ensure!(directory != &paths.repo && !paths.repo.starts_with(directory) && !directory.starts_with(paths.repo.join("crates")), "unsafe clean target");
                if directory.exists() { std::fs::remove_dir_all(directory)?; }
            }
            Ok(())
        }
        cli::Command::Filesystem(args) => rootfs::filesystem(&args),
    }
}
