//! E1 system-server IPC. Device requests run on workers, never on a frame.

use std::fs;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::path::{Path, PathBuf};
use std::os::unix::net::UnixStream;
use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};
use serde_json::Value;
pub use e1_core::ipc::{IpcRequest, IpcResponse, PowerAction, RecorderAction, RemoteEvent, SystemEvent, UsbMode};
use e1_core::runtime::Paths;

use crate::motion::backlight_ease;

pub type Result<T> = std::result::Result<T, Box<dyn std::error::Error + Send + Sync>>;

const MAX_RESPONSE: usize = 1_048_576;

/// One connection per action keeps unsolicited events on their own subscription.
pub fn control(request: &IpcRequest) -> Result<Value> {
    let timeout = if matches!(request, IpcRequest::Ota { action } if action == "install") {
        Duration::from_secs(3600)
    } else { Duration::from_secs(30) };
    request_on(UnixStream::connect(Paths::load().socket())?, request, timeout)
}

fn write_request(socket: &mut UnixStream, request: &IpcRequest) -> Result<()> {
    let mut bytes = serde_json::to_vec(request)?;
    bytes.push(b'\n');
    if bytes.len() > 65_536 {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "IPC request exceeds 64 KiB").into());
    }
    socket.write_all(&bytes)?;
    Ok(())
}

fn request_on(mut socket: UnixStream, request: &IpcRequest, timeout: Duration) -> Result<Value> {
    socket.set_read_timeout(Some(timeout))?;
    socket.set_write_timeout(Some(timeout))?;
    write_request(&mut socket, request)?;
    let mut reader = BufReader::new(socket);
    let mut line = Vec::new();
    read_response(&mut reader, &mut line)?;
    match serde_json::from_slice(&line)? {
        IpcResponse::Ok { data } => Ok(data),
        IpcResponse::Error { message } => Err(io::Error::other(message).into()),
        IpcResponse::Event { .. } => Err(io::Error::new(io::ErrorKind::InvalidData, "unexpected event on action socket").into()),
    }
}

fn read_response(reader: &mut impl BufRead, line: &mut Vec<u8>) -> io::Result<()> {
    let limit = MAX_RESPONSE.saturating_add(1).saturating_sub(line.len());
    let count = reader.take(limit as u64).read_until(b'\n', line)?;
    if count == 0 { return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "system-server disconnected")); }
    if line.len() > MAX_RESPONSE || line.last() != Some(&b'\n') {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "oversized or unterminated IPC response"));
    }
    Ok(())
}

/// Retains partially received lines across idle timeouts, including UTF-8 boundaries.
pub struct Subscription {
    reader: BufReader<UnixStream>,
    line: Vec<u8>,
}

impl Subscription {
    pub fn connect() -> Result<Self> {
        let mut socket = UnixStream::connect(Paths::load().socket())?;
        socket.set_write_timeout(Some(Duration::from_secs(5)))?;
        socket.set_read_timeout(Some(Duration::from_millis(250)))?;
        write_request(&mut socket, &IpcRequest::Subscribe)?;
        Ok(Self { reader: BufReader::new(socket), line: Vec::new() })
    }

    pub fn receive(&mut self) -> Result<Option<IpcResponse>> {
        match read_response(&mut self.reader, &mut self.line) {
            Ok(()) => {
                let response = serde_json::from_slice(&self.line)?;
                self.line.clear();
                Ok(Some(response))
            }
            Err(error) if matches!(error.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut) => Ok(None),
            Err(error) => Err(error.into()),
        }
    }
}

pub fn remote_key_code(code: &str) -> Result<u16> {
    // Linux input key codes, consumed directly by the server's HID mapper.
    match code {
        "Left" => Ok(105), "Right" => Ok(106), "Up" => Ok(103), "Down" => Ok(108),
        "Enter" => Ok(28), "Escape" => Ok(1), "F5" => Ok(63), "B" => Ok(48), "Space" => Ok(57),
        _ => Err(io::Error::new(io::ErrorKind::InvalidInput, "unsupported remote key").into()),
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RecorderConfig {
    pub sample_rate: u32,
    pub save_tracks: String,
    pub denoiser: String,
    pub minimal_auto_blank: bool,
}

impl Default for RecorderConfig {
    fn default() -> Self {
        Self { sample_rate: 96_000, save_tracks: "both".into(), denoiser: "off".into(), minimal_auto_blank: true }
    }
}

impl RecorderConfig {
    pub fn load() -> Result<Self> {
        match fs::read(Paths::load().recorder_config()) {
            Ok(bytes) => Ok(serde_json::from_slice(&bytes)?),
            Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(Self::default()),
            Err(e) => Err(e.into()),
        }
    }

    /// Accept minimal-mode preferences for display without broadening the write path.
    pub fn load_for_display() -> Result<Self> {
        match fs::read(Paths::load().recorder_config()) {
            Ok(bytes) => Self::decode_preferences(&bytes),
            Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(Self::default()),
            Err(e) => Err(e.into()),
        }
    }

    fn decode_preferences(bytes: &[u8]) -> Result<Self> {
        #[derive(Deserialize)]
        struct Preferences {
            sample_rate: Option<u32>,
            save_tracks: Option<String>,
            denoiser: Option<String>,
            minimal_auto_blank: Option<bool>,
            #[serde(alias = "default_sample_rate")]
            sample_rate_hz: Option<u32>,
            auto_blank: Option<bool>,
        }
        let preferences: Preferences = serde_json::from_slice(bytes)?;
        let mut config = Self::default();
        if preferences.sample_rate_hz.is_some() || preferences.auto_blank.is_some() {
            config.sample_rate = 48_000;
            config.save_tracks = "raw".into();
        }
        config.sample_rate = preferences.sample_rate.or(preferences.sample_rate_hz).unwrap_or(config.sample_rate);
        config.save_tracks = preferences.save_tracks.unwrap_or(config.save_tracks);
        config.denoiser = preferences.denoiser.unwrap_or(config.denoiser);
        config.minimal_auto_blank = preferences.minimal_auto_blank.or(preferences.auto_blank).unwrap_or(config.minimal_auto_blank);
        Ok(config)
    }

    pub fn save(&self) -> Result<()> {
        if !matches!(self.sample_rate, 16_000 | 48_000 | 96_000)
            || !matches!(self.save_tracks.as_str(), "both" | "processed" | "raw")
            || !matches!(self.denoiser.as_str(), "off" | "gtcrn" | "ulunas" | "fastenhancer_t" | "fastenhancer_b16" | "fastenhancer_b48" | "dfn3_ll")
        {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid recorder configuration").into());
        }
        e1_core::json_file(&Paths::load().recorder_config(), self)?;
        Ok(())
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct RecorderStatus {
    pub recording: bool,
    pub paused: bool,
    pub elapsed_ms: u64,
    pub doa_deg: f32,
    pub doa_conf: f32,
    pub db_fs: f32,
    pub marks: u32,
}

impl Default for RecorderStatus {
    fn default() -> Self {
        Self { recording: false, paused: false, elapsed_ms: 0, doa_deg: 0.0,
            doa_conf: 0.0, db_fs: -60.0, marks: 0 }
    }
}

/// System-server owns the ALSA mixer.
pub fn set_headphone_volume(percent: u8) -> Result<()> {
    control(&IpcRequest::Volume { percent: percent.min(100) })?;
    Ok(())
}

#[derive(Debug, Clone, Default, Serialize)]
pub struct BatteryState {
    pub capacity: Option<u8>,
    pub charging: bool,
    pub usb_online: bool,
    pub health: String,
    pub voltage_uv: Option<u32>,
    pub charge_full_uah: Option<u32>,
    pub charge_design_uah: Option<u32>,
}

impl BatteryState {
    pub fn read_sysfs() -> io::Result<Self> {
        let mut state = Self::default();
        for entry in fs::read_dir("/sys/class/power_supply")? {
            let path = entry?.path();
            let kind = fs::read_to_string(path.join("type"))?;
            if kind.trim() == "Battery" {
                state.capacity = read_number(&path.join("capacity"));
                state.charging = fs::read_to_string(path.join("status")).is_ok_and(|s| s.trim() == "Charging");
                state.health = fs::read_to_string(path.join("health")).unwrap_or_default().trim().into();
                state.voltage_uv = read_number(&path.join("voltage_now"));
                state.charge_full_uah = read_number(&path.join("charge_full"));
                state.charge_design_uah = read_number(&path.join("charge_full_design"));
            } else if kind.trim().starts_with("USB") || kind.trim() == "Mains" {
                state.usb_online |= read_number::<u8>(&path.join("online")) == Some(1);
            }
        }
        Ok(state)
    }
}

fn read_number<T: std::str::FromStr>(path: &Path) -> Option<T> {
    fs::read_to_string(path).ok()?.trim().parse().ok()
}

/// Nonblocking kobject multicast subscription; refresh only on power-supply uevents.
#[cfg(target_os = "linux")]
pub struct UeventListener(std::os::fd::OwnedFd);

#[cfg(target_os = "linux")]
impl UeventListener {
    pub fn new() -> io::Result<Self> {
        use std::os::fd::{AsRawFd, FromRawFd};
        // SAFETY: syscall arguments are Linux constants and the resulting fd is owned once.
        let fd = unsafe { libc::socket(libc::AF_NETLINK, libc::SOCK_DGRAM | libc::SOCK_NONBLOCK | libc::SOCK_CLOEXEC, libc::NETLINK_KOBJECT_UEVENT) };
        if fd < 0 { return Err(io::Error::last_os_error()); }
        let owned = unsafe { std::os::fd::OwnedFd::from_raw_fd(fd) };
        // SAFETY: sockaddr_nl is a plain C struct and zero initializes its padding.
        let mut address: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
        address.nl_family = libc::AF_NETLINK as u16;
        address.nl_groups = 1;
        let result = unsafe { libc::bind(owned.as_raw_fd(), (&address as *const libc::sockaddr_nl).cast(), std::mem::size_of_val(&address) as _) };
        if result < 0 { return Err(io::Error::last_os_error()); }
        Ok(Self(owned))
    }

    pub fn fd(&self) -> std::os::fd::RawFd {
        use std::os::fd::AsRawFd;
        self.0.as_raw_fd()
    }

    pub fn drain_power_changes(&self) -> io::Result<bool> {
        let mut changed = false;
        let mut buffer = [0u8; 8192];
        loop {
            // SAFETY: buffer is writable for its full length and fd remains owned.
            let n = unsafe { libc::recv(self.fd(), buffer.as_mut_ptr().cast(), buffer.len(), 0) };
            if n < 0 {
                let e = io::Error::last_os_error();
                if e.kind() == io::ErrorKind::WouldBlock { return Ok(changed); }
                if e.kind() == io::ErrorKind::Interrupted { continue; }
                return Err(e);
            }
            if n == 0 { return Ok(changed); }
            changed |= buffer[..n as usize].split(|b| *b == 0).any(|field| field == b"SUBSYSTEM=power_supply");
        }
    }
}

pub struct Backlight {
    current: f32,
    from: f32,
    target: f32,
    started: Instant,
    last_written: u8,
}

impl Backlight {
    pub fn new(percent: u8) -> Self {
        let percent = percent.min(100);
        Self { current: percent as f32, from: percent as f32, target: percent as f32,
            started: Instant::now(), last_written: percent }
    }

    pub fn fade_to(&mut self, percent: u8) {
        self.from = self.current;
        self.target = percent.min(100) as f32;
        self.started = Instant::now();
    }

    pub fn active(&self) -> bool { (self.current - self.target).abs() >= 0.5 }

    pub fn tick(&mut self) -> Option<u8> {
        let progress = self.started.elapsed().as_secs_f32() / 0.240;
        self.current = self.from + (self.target - self.from) * backlight_ease(progress);
        let level = self.current.round() as u8;
        if level != self.last_written {
            self.last_written = level;
            return Some(level);
        }
        None
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LedState { Off, Recording, Paused, Charging, Idle }

/// AW2015 and key_led use the kernel pattern trigger, not userspace blink timers.
pub fn set_leds(state: LedState) -> Result<()> {
    for (name, brightness, pattern) in match state {
        LedState::Off => [("red", 0, None), ("green", 0, None), ("blue", 0, None), ("key_led", 0, None)],
        LedState::Recording => [("red", 48, None), ("green", 0, None), ("blue", 0, None), ("key_led", 80, None)],
        LedState::Paused => [("red", 0, Some("255 120 255 0 0 120 0 0 255 120 255 0 0 650 0 0\n")),
            ("green", 0, None), ("blue", 0, None),
            ("key_led", 0, Some("255 120 255 0 0 120 0 0 255 120 255 0 0 650 0 0\n"))],
        LedState::Charging => [("red", 0, None), ("green", 0, Some("5 900 16 900 5 400\n")), ("blue", 0, None), ("key_led", 0, None)],
        LedState::Idle => [("red", 0, None), ("green", 0, None), ("blue", 0, None), ("key_led", 24, None)],
    } {
        let pattern = pattern.map(str::to_owned).unwrap_or_else(|| format!("{brightness} 1000 {brightness} 1000"));
        control(&IpcRequest::Led { name: name.into(), pattern })?;
    }
    Ok(())
}

/// Signal an already-rendered offscreen frame, then yield exclusive fb ownership.
pub fn boot_handoff() -> io::Result<()> {
    let paths = Paths::load();
    fs::create_dir_all(&paths.runtime_dir)?;
    fs::write(paths.ui_ready(), b"")?;
    if paths.bootanim_active().exists() {
        let deadline = Instant::now() + Duration::from_millis(8000);
        while !paths.bootanim_done().exists() {
            if Instant::now() >= deadline {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "bootanim did not relinquish framebuffer within 8000ms"));
            }
            std::thread::sleep(Duration::from_millis(16));
        }
    }
    Ok(())
}

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
pub struct PairRequest {
    pub mac: String,
    pub name: String,
    pub passkey: Value,
    #[serde(default, rename = "ts")]
    pub timestamp: Option<f64>,
}

pub fn pairing_reply(request: &PairRequest, accept: bool) -> Result<()> {
    control(&IpcRequest::PairingReply { mac: request.mac.clone(), accept })?;
    Ok(())
}

pub fn recorder_action(action: RecorderAction) -> Result<Value> {
    control(&IpcRequest::Recorder { action })
}

#[derive(Debug, Clone, Deserialize, Serialize)]
pub struct SessionTimestamps {
    pub started_utc: String,
    pub ended_utc: Option<String>,
    pub duration_ms: u64,
}

#[derive(Debug, Clone, Deserialize, Serialize)]
pub struct SessionMark {
    pub index: u32,
    pub offset_ms: u64,
    pub doa_deg: Option<f32>,
}

#[derive(Debug, Clone, Deserialize, Serialize)]
pub struct SessionSegment { pub file: String, pub index: u32 }

#[derive(Debug, Clone, Deserialize, Serialize)]
pub struct SessionSegments { pub processed: Vec<SessionSegment>, pub raw_8ch: Vec<SessionSegment> }

#[derive(Debug, Clone, Deserialize, Serialize)]
pub struct LibrarySession {
    pub session_id: String,
    pub sample_rate_hz: u32,
    pub bits_per_sample: u8,
    pub timestamps: SessionTimestamps,
    pub marks: Vec<SessionMark>,
    pub segments: SessionSegments,
    #[serde(skip)]
    pub directory: PathBuf,
}

impl LibrarySession {
    // The minimal recorder uses "MIN" for every metadata ID.
    pub fn library_id(&self) -> Option<&str> { self.directory.file_name()?.to_str() }
}

/// Reads actual rec-core session.json inventories, not filenames or demo metadata.
pub fn library_sessions() -> Result<Vec<LibrarySession>> {
    let root = Paths::load().recordings();
    let entries = match fs::read_dir(&root) {
        Ok(entries) => entries,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(error) => return Err(error.into()),
    };
    let canonical_root = root.canonicalize()?;
    let mut sessions = Vec::<LibrarySession>::new();
    for entry in entries {
        let entry = entry?;
        if !entry.file_type()?.is_dir() { continue; }
        let path = entry.path().canonicalize()?;
        if path.parent() != Some(canonical_root.as_path()) { continue; }
        let bytes = match fs::read(path.join("session.json")) {
            Ok(bytes) => bytes,
            Err(error) if error.kind() == io::ErrorKind::NotFound => continue,
            Err(error) => return Err(error.into()),
        };
        let mut session: LibrarySession = serde_json::from_slice(&bytes)?;
        session.directory = path;
        sessions.push(session);
    }
    sessions.sort_by(|a, b| b.timestamps.started_utc.cmp(&a.timestamps.started_utc));
    Ok(sessions)
}

fn library_session(id: &str) -> Result<LibrarySession> {
    library_sessions()?.into_iter().find(|session| session.library_id() == Some(id))
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "recording session not found").into())
}

pub fn delete_session(id: &str) -> Result<()> {
    let session = library_session(id)?;
    if session.timestamps.ended_utc.is_none() {
        return Err(io::Error::new(io::ErrorKind::PermissionDenied, "finalize the recording before deleting it").into());
    }
    // Target is one validated direct child of the configured root; caller confirms deletion.
    fs::remove_dir_all(&session.directory)?;
    fs::File::open(Paths::load().recordings())?.sync_all()?;
    Ok(())
}

pub fn playback(action: &str, session: Option<&str>) -> Result<Value> {
    control(&IpcRequest::Playback { action: action.into(), session: session.map(str::to_owned) })
}

pub fn device_versions() -> Result<(String, String, String)> {
    let paths = Paths::load();
    let os = e1_core::optional_text(paths.os_release())?.unwrap_or_default();
    let props = e1_core::optional_text(paths.build_prop())?.unwrap_or_default();
    Ok((
        property(&os, "PRETTY_NAME").unwrap_or_default(),
        property(&props, "ro.e1.build.id").or_else(|| property(&props, "ro.build.id")).unwrap_or_default(),
        e1_core::Board::load()?.ota_repo(),
    ))
}

fn property(text: &str, key: &str) -> Option<String> {
    text.lines().filter_map(|line| line.split_once('='))
        .find(|(name, _)| name.trim() == key)
        .map(|(_, value)| value.trim().trim_matches('"').trim_matches('\'').to_owned())
}

pub fn wifi_connect(ssid: &str, psk: Option<&str>) -> Result<Value> {
    let mut args = vec![ssid.into()];
    if let Some(psk) = psk { args.push(psk.into()); }
    control(&IpcRequest::Wifi { action: "connect".into(), args })
}

/// USB gadget mode is authoritative. Bluetooth reports controller/device state;
/// the connected host negotiates its HFP profile through BlueZ.
pub fn pc_audio_transport(transport: &str, active: bool) -> Result<Value> {
    match transport {
        "uac2" => control(&IpcRequest::Usb { mode: Some(if active { UsbMode::Audio } else { UsbMode::Charge }), adb: None }),
        "bt_hfp" => {
            control(&IpcRequest::Usb { mode: Some(UsbMode::Charge), adb: None })?;
            if active { control(&IpcRequest::Bluetooth { action: "set-power".into(), args: vec!["on".into()] })?; }
            control(&IpcRequest::Bluetooth { action: "status".into(), args: vec![] })
        }
        _ => Err(io::Error::new(io::ErrorKind::InvalidInput, "unknown PC Audio transport").into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recorder_display_accepts_minimal_mode_preferences() {
        let config = RecorderConfig::decode_preferences(br#"{
            "sample_rate_hz": 16000, "audio_format": "wav", "auto_blank": false
        }"#).unwrap();
        assert_eq!((config.sample_rate, config.save_tracks.as_str(), config.minimal_auto_blank),
                   (16_000, "raw", false));
    }

    #[test]
    fn empty_recorder_status_keeps_the_idle_meter_silent() {
        let status: RecorderStatus = serde_json::from_str("{}").unwrap();
        assert!(!status.recording);
        assert_eq!(status.db_fs, -60.0);
        assert_eq!(status.elapsed_ms, 0);
    }

    #[test]
    fn action_socket_uses_typed_newline_json_and_decodes_reply() {
        let (client, mut server) = UnixStream::pair().unwrap();
        let worker = std::thread::spawn(move || {
            let mut line = String::new();
            BufReader::new(server.try_clone().unwrap()).read_line(&mut line).unwrap();
            assert!(line.ends_with('\n'));
            assert!(matches!(serde_json::from_str::<IpcRequest>(&line).unwrap(),
                IpcRequest::Usb { mode: Some(UsbMode::Audio), adb: Some(true) }));
            server.write_all(b"{\"type\":\"ok\",\"data\":{\"mode\":\"audio\",\"adb\":true}}\n").unwrap();
        });
        let value = request_on(client, &IpcRequest::Usb { mode: Some(UsbMode::Audio), adb: Some(true) }, Duration::from_secs(1)).unwrap();
        assert_eq!(value["mode"], "audio");
        assert_eq!(value["adb"], true);
        worker.join().unwrap();
    }

    #[test]
    fn action_socket_preserves_server_error() {
        let (client, mut server) = UnixStream::pair().unwrap();
        server.write_all(b"{\"type\":\"error\",\"message\":\"ADB inhibits sleep\"}\n").unwrap();
        let error = request_on(client, &IpcRequest::Power { action: PowerAction::Sleep }, Duration::from_secs(1)).unwrap_err();
        assert_eq!(error.to_string(), "ADB inhibits sleep");
    }

    #[test]
    fn subscription_retains_partial_pushed_event_across_timeout() {
        let (client, mut server) = UnixStream::pair().unwrap();
        client.set_read_timeout(Some(Duration::from_millis(5))).unwrap();
        let mut subscription = Subscription { reader: BufReader::new(client), line: Vec::new() };
        server.write_all(b"{\"type\":\"event\",\"event\":{\"type\":\"battery\",\"capacity\":73").unwrap();
        assert!(subscription.receive().unwrap().is_none());
        server.write_all(b",\"charging\":true}}\n").unwrap();
        assert!(matches!(subscription.receive().unwrap(),
            Some(IpcResponse::Event { event: SystemEvent::Battery { capacity: Some(73), charging: true } })));
    }
}
