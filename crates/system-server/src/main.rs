//! One resident system process; boot-stage USB setup reuses the same binary.
mod audio_recorder;
mod audio_playback;
mod bluez;
mod config;
mod connectivity;
mod ipc_server;
mod power;
mod power_mode;
mod updater;
mod usb;

pub use e1_core::*;
use anyhow::{Result, bail};
use std::sync::{Arc, OnceLock};
use tokio::sync::broadcast;

static EVENTS: OnceLock<broadcast::Sender<SystemEvent>> = OnceLock::new();
pub fn emit(event: SystemEvent) {
    if let Some(events) = EVENTS.get() {
        let _ = events.send(event);
    }
}
pub fn fault(module: &str, error: impl std::fmt::Display) {
    eprintln!("{module}: {error}");
    emit(SystemEvent::Fault { module: module.into(), message: error.to_string() });
}

#[tokio::main(flavor = "current_thread")]
async fn main() -> Result<()> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("--oneshot-usb") => return usb::run(&["apply"]).map(drop),
        Some("--reboot-loader") => return e1_core::linux::reboot(libc::LINUX_REBOOT_CMD_RESTART2, Some(c"loader")),
        Some("sync-config") => return config::sync(),
        Some("migrate-iwd") => return config::migrate_iwd().map(drop),
        Some("--record") => return Ok(rec_core::recorder::run(
            rec_core::recorder::Arguments::parse(args[1..].iter().map(std::ffi::OsString::from))?
        )?),
        Some("ctl") => return ipc_server::ctl(&args[1..]).await,
        Some("update") => return tokio::task::spawn_blocking(move || {
            let arguments: Vec<_> = args[1..].iter().map(String::as_str).collect();
            let mut status = serde_json::json!({});
            updater::run(&arguments, &mut status)?;
            println!("{}", serde_json::to_string(&status)?);
            Ok(())
        }).await?,
        Some("--help" | "-h") => {
            println!("system-server [--oneshot-usb | ctl status | ctl JSON | --record OPTIONS | update install [local.raucb]]");
            return Ok(());
        }
        Some(_) => bail!("unknown system-server argument"),
        None => (),
    }
    Board::load()?;
    config::sync()?;
    std::fs::create_dir_all(RUN())?;
    for path in [RECORDINGS(), CONFIG(), USB_STATE(), OTA_STATE()] { std::fs::create_dir_all(path)?; }
    let (events, _) = broadcast::channel(128);
    EVENTS.set(events.clone()).map_err(|_| anyhow::anyhow!("events initialized twice"))?;
    if let Err(error) = audio_playback::initialize() { fault("audio", error); }
    let state = Arc::new(ipc_server::State::default());
    let live = state.clone();
    tokio::spawn(async move {
        let mut tick = tokio::time::interval(std::time::Duration::from_millis(100));
        loop {
            tick.tick().await;
            let status = live.recorder_status().await;
            if status["recording"].as_bool() == Some(true) { emit(SystemEvent::Recorder { status }); }
        }
    });
    let _audio = std::thread::spawn(audio_recorder::usb_worker);
    let _config = std::thread::spawn(|| loop {
        std::thread::sleep(std::time::Duration::from_secs(5));
        if let Err(error) = config::sync() { fault("config", error); }
    });
    let _usb = std::thread::spawn(|| {
        if let Err(error) = usb::run(&["serve"]) { fault("usb", error); }
    });
    let _power = std::thread::spawn(|| {
        if let Err(error) = power::watch() { fault("power", error); }
    });
    tokio::spawn(async {
        loop {
            if let Err(error) = connectivity::agent::run().await { fault("bluetooth", error); }
            tokio::time::sleep(std::time::Duration::from_secs(2)).await;
        }
    });
    ipc_server::serve(state, events).await
}
