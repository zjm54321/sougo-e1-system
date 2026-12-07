use anyhow::{Context, Result, bail, ensure};
use e1_core::ipc::{RemoteEvent, UsbMode};
use e1_core::{IpcRequest, IpcResponse, SystemEvent, SYSTEM_SOCKET};
use serde_json::{Value, json};
use std::{fs, os::unix::fs::{FileTypeExt, PermissionsExt}, sync::Arc};
use tokio::{io::{AsyncBufReadExt, AsyncReadExt, AsyncWriteExt, BufReader}, net::{UnixListener, UnixStream}, sync::{Mutex, broadcast, mpsc}};

#[derive(Default)]
pub struct State {
    recorder: Mutex<crate::audio_recorder::Recorder>,
    playback: Mutex<crate::audio_playback::Playback>,
    remote: Mutex<Option<mpsc::Sender<RemoteEvent>>>,
}
impl State {
    pub async fn recorder_status(&self) -> Value { self.recorder.lock().await.status() }
    async fn request(&self, request: IpcRequest) -> Result<Value> {
        match request {
            IpcRequest::Status => Ok(json!({
                "recorder": self.recorder.lock().await.status(),
                "usb": tokio::task::spawn_blocking(|| crate::usb::run(&["status"])).await??,
                "battery": crate::power::battery()
            })),
            IpcRequest::Recorder { action } => {
                self.recorder.lock().await.control(action)?;
                Ok(json!({}))
            }
            IpcRequest::Usb { mode, adb } => tokio::task::spawn_blocking(move || {
                if let Some(mode) = mode {
                    crate::usb::run(&["set-mode", match mode { UsbMode::Charge => "charge", UsbMode::Mtp => "mtp", UsbMode::Audio => "audio" }])?;
                }
                if let Some(adb) = adb { crate::usb::run(&["set-adb", if adb { "on" } else { "off" }])?; }
                Ok(crate::usb::run(&["status"])?.unwrap_or_default())
            }).await?,
            IpcRequest::Wifi { action, args } => tokio::task::spawn_blocking(move || {
                let all: Vec<_> = std::iter::once(action.as_str()).chain(args.iter().map(String::as_str)).collect();
                crate::connectivity::wifi::run(&all)
            }).await?,
            IpcRequest::Bluetooth { action, args } => {
                let all: Vec<_> = std::iter::once(action.as_str()).chain(args.iter().map(String::as_str)).collect();
                crate::connectivity::bluetooth::run(&all).await
            }
            IpcRequest::PairingReply { mac, accept } => {
                crate::connectivity::agent::reply(mac, accept)?;
                Ok(json!({}))
            }
            IpcRequest::Remote { event } => {
                let mut sender = self.remote.lock().await;
                if matches!(event, RemoteEvent::Active { enabled: true }) && sender.as_ref().is_none_or(mpsc::Sender::is_closed) {
                    let (tx, rx) = mpsc::channel(64);
                    *sender = Some(tx);
                    tokio::spawn(async {
                        if let Err(error) = crate::connectivity::remote::run(rx).await { crate::fault("remote", error); }
                    });
                }
                if let Some(sender) = sender.as_ref() { sender.send(event).await.context("remote stopped")?; }
                else { bail!("remote is inactive"); }
                Ok(json!({}))
            }
            IpcRequest::Power { action } => {
                tokio::task::spawn_blocking(move || crate::power::action(action)).await??;
                Ok(json!({}))
            }
            IpcRequest::Backlight { percent } => { crate::power::backlight(percent)?; Ok(json!({})) }
            IpcRequest::Volume { percent } => {
                tokio::task::spawn_blocking(move || crate::audio_playback::volume(percent)).await??;
                Ok(json!({}))
            }
            IpcRequest::Playback { action, session } => self.playback.lock().await.control(&action, session),
            IpcRequest::Led { name, pattern } => { crate::power::led(&name, &pattern)?; Ok(json!({})) }
            IpcRequest::Haptic { milliseconds } => {
                tokio::task::spawn_blocking(move || crate::power::haptic(milliseconds)).await??;
                Ok(json!({}))
            }
            IpcRequest::Ota { action } => tokio::task::spawn_blocking(move || {
                let mut value = json!({});
                crate::updater::run(&[&action], &mut value)?;
                Ok(value)
            }).await?,
            IpcRequest::Subscribe => Ok(json!({})),
        }
    }
}
async fn write(writer: &mut tokio::net::unix::OwnedWriteHalf, value: &IpcResponse) -> Result<()> {
    let mut bytes = serde_json::to_vec(value)?;
    bytes.push(b'\n');
    writer.write_all(&bytes).await?;
    Ok(())
}
async fn client(stream: UnixStream, state: Arc<State>, mut events: broadcast::Receiver<SystemEvent>) -> Result<()> {
    let (reader, mut writer) = stream.into_split();
    let mut reader = BufReader::new(reader);
    let mut line = Vec::new();
    let mut subscribed = false;
    loop {
        line.clear();
        let mut limited = (&mut reader).take(65537);
        tokio::select! {
            count = limited.read_until(b'\n', &mut line) => {
                if count? == 0 { return Ok(()); }
                ensure!(line.len() <= 65536 && line.last() == Some(&b'\n'), "oversized or unterminated IPC request");
                let result = match serde_json::from_slice::<IpcRequest>(&line) {
                    Ok(IpcRequest::Subscribe) => { subscribed = true; Ok(json!({})) }
                    Ok(request) => state.request(request).await,
                    Err(error) => Err(error.into()),
                };
                let response = match result {
                    Ok(data) => IpcResponse::Ok { data },
                    Err(error) => IpcResponse::Error { message: format!("{error:#}") },
                };
                write(&mut writer, &response).await?;
            }
            event = events.recv(), if subscribed => match event {
                Ok(event) => write(&mut writer, &IpcResponse::Event { event }).await?,
                Err(broadcast::error::RecvError::Lagged(count)) => write(&mut writer, &IpcResponse::Error { message: format!("event stream lagged by {count}; refresh status") }).await?,
                Err(broadcast::error::RecvError::Closed) => return Ok(()),
            }
        }
    }
}
pub async fn serve(state: Arc<State>, events: broadcast::Sender<SystemEvent>) -> Result<()> {
    let _lock = e1_core::lock(std::path::Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "system-server.lock")), true)?;
    if let Ok(meta) = fs::symlink_metadata(SYSTEM_SOCKET()) {
        ensure!(meta.file_type().is_socket(), "runtime IPC path is not a socket");
        fs::remove_file(SYSTEM_SOCKET())?;
    }
    let listener = UnixListener::bind(SYSTEM_SOCKET())?;
    fs::set_permissions(SYSTEM_SOCKET(), fs::Permissions::from_mode(0o660))?;
    let user = std::ffi::CString::new(e1_core::Board::load()?.user)?;
    // SAFETY: CString lives across getpwnam/chown, on this single runtime thread.
    unsafe {
        let account = libc::getpwnam(user.as_ptr());
        if !account.is_null() {
            let path = std::ffi::CString::new(SYSTEM_SOCKET())?;
            e1_core::linux::cvt(libc::chown(path.as_ptr(), (*account).pw_uid, (*account).pw_gid))?;
        }
    }
    let mut term = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate())?;
    loop {
        tokio::select! {
            connection = listener.accept() => {
                let (stream, _) = connection?;
                let state = state.clone();
                let events = events.subscribe();
                tokio::spawn(async move { if let Err(error) = client(stream, state, events).await { crate::fault("ipc", error); } });
            }
            _ = term.recv() => {
                crate::power::watchdog_stop()?;
                state.recorder.lock().await.shutdown()?;
                state.playback.lock().await.control("stop", None)?;
                crate::audio_recorder::usb_enabled(false);
                fs::remove_file(SYSTEM_SOCKET())?;
                return Ok(());
            }
        }
    }
}
pub async fn ctl(args: &[String]) -> Result<()> {
    let request = match args {
        [status] if status == "status" => IpcRequest::Status,
        [json] => serde_json::from_str(json)?,
        _ => bail!("usage: system-server ctl status|JSON"),
    };
    let mut stream = UnixStream::connect(SYSTEM_SOCKET()).await?;
    stream.write_all((serde_json::to_string(&request)? + "\n").as_bytes()).await?;
    let mut line = String::new();
    BufReader::new(stream).read_line(&mut line).await?;
    print!("{line}");
    ensure!(!matches!(serde_json::from_str::<IpcResponse>(&line)?, IpcResponse::Error { .. }), "system-server request failed");
    Ok(())
}
