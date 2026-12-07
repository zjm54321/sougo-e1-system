use anyhow::{Context, Result, bail, ensure};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use crate::{
    RUN, STATE, atomic, cmd, config, json_file, linux, lock, optional_text, remove, timed,
};
use std::fs;
use std::os::unix::fs::symlink;
use std::path::{Path, PathBuf};
use std::thread;
use std::time::{Duration, Instant};

const GADGET: &str = "/sys/kernel/config/usb_gadget/e1";
const CONFIGFS: &str = "/sys/kernel/config";
const UDC: &str = "/sys/class/udc";
const S6: &str = "/run/service";
const FUNCTIONS: &[&str] = &[
    "uac2.usb0",
    "ffs.mtp",
    "ffs.adb",
    "ncm.usb0",
    "ecm.usb0",
    "hid.usb0",
];
fn mtp_conf_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "umtprd.conf") }

#[derive(Clone, Copy, Debug, Default, Deserialize, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
enum Mode {
    #[default]
    Charge,
    Mtp,
    Audio,
}

impl Mode {
    fn parse(s: &str) -> Result<Self> {
        match s {
            "charge" => Ok(Self::Charge),
            "mtp" => Ok(Self::Mtp),
            "audio" => Ok(Self::Audio),
            _ => bail!("expected charge, mtp or audio"),
        }
    }
    fn name(self) -> &'static str {
        match self {
            Self::Charge => "charge",
            Self::Mtp => "mtp",
            Self::Audio => "audio",
        }
    }
}

#[derive(Clone, Copy, Debug, Default, Deserialize, PartialEq, Eq, Serialize)]
struct Settings {
    mode: Mode,
    adb: bool,
}

impl Settings {
    fn load(state: &Path) -> Result<Self> {
        if let Some(data) = optional_text(state.join("usb/settings.json"))? {
            return Ok(serde_json::from_str(&data)?);
        }
        let mode = optional_text(state.join("usb_function"))?
            .map_or(Ok(Mode::Charge), |v| Mode::parse(v.trim()))?;
        let adb =
            optional_text(state.join("usb_adb"))?.map_or(Ok(false), |v| parse_adb(v.trim()))?;
        Ok(Self { mode, adb })
    }

    fn save(self, state: &Path) -> Result<()> {
        json_file(&state.join("usb/settings.json"), &self)?;
        atomic(
            &state.join("usb_function"),
            0o644,
            format!("{}\n", self.mode.name()).as_bytes(),
        )?;
        atomic(
            &state.join("usb_adb"),
            0o644,
            if self.adb { b"1\n" } else { b"0\n" },
        )
    }

    fn planned(self) -> Vec<&'static str> {
        let mut functions = match self.mode {
            Mode::Charge => vec![],
            Mode::Mtp => vec!["ffs.mtp"],
            Mode::Audio => vec!["uac2.usb0"],
        };
        if self.adb {
            functions.push("ffs.adb");
        }
        functions
    }
}

fn parse_adb(value: &str) -> Result<bool> {
    match value {
        "1" | "on" => Ok(true),
        "0" | "off" => Ok(false),
        _ => bail!("expected adb on or off"),
    }
}

#[derive(Clone, Copy)]
enum ServiceAction {
    Up,
    Down,
    Restart,
}

fn supervise(
    run: impl FnOnce(&str, &[&str]) -> Result<String>,
    name: &str,
    action: ServiceAction,
) -> Result<()> {
    let service = format!("{S6}/{name}");
    let args = match action {
        ServiceAction::Up => vec!["-T", "4000", "-wu", "-u", &service],
        ServiceAction::Down => vec!["-T", "4000", "-wD", "-d", &service],
        ServiceAction::Restart => vec!["-r", &service],
    };
    run("s6-svc", &args)?;
    Ok(())
}

fn service(name: &str, action: ServiceAction) -> Result<()> {
    wait(Duration::from_secs(4), || {
        Path::new(S6).join(name).join("supervise/control").exists()
    })
    .with_context(|| format!("missing s6 service: {name}"))?;
    supervise(cmd, name, action)
}

fn state_path() -> PathBuf {
    std::env::var_os("E1_USB_STATE_DIR").map_or_else(|| PathBuf::from(STATE()), PathBuf::from)
}
fn runpath(name: &str) -> PathBuf {
    Path::new(RUN()).join(name)
}
fn gadget(name: &str) -> PathBuf {
    Path::new(GADGET).join(name)
}

fn wait(duration: Duration, mut ready: impl FnMut() -> bool) -> Result<()> {
    let until = Instant::now() + duration;
    while !ready() {
        ensure!(Instant::now() < until, "timed out waiting for USB gadget");
        thread::sleep(Duration::from_millis(50));
    }
    Ok(())
}

fn set(name: &str, value: &str) -> Result<()> {
    fs::write(gadget(name), format!("{value}\n"))
        .with_context(|| format!("configfs {name} = {value}"))
}

fn bound() -> Result<Option<String>> {
    Ok(optional_text(gadget("UDC"))?
        .map(|s| s.trim().to_owned())
        .filter(|s| !s.is_empty()))
}

fn udc_state(name: Option<&str>) -> String {
    match name {
        None => "unbound".into(),
        Some(name) => match optional_text(Path::new(UDC).join(name).join("state"))
            .ok()
            .flatten()
            .as_deref()
            .map(str::trim)
        {
            Some(
                s @ ("configured" | "suspended" | "not attached" | "attached" | "powered"
                | "default" | "addressed"),
            ) => s.to_owned(),
            _ => "not attached".into(),
        },
    }
}

fn status(settings: Settings, state: &str, active: &[&str]) -> Value {
    let legacy_state = match state {
        "configured" | "suspended" | "unbound" => state,
        _ => "not attached",
    };
    json!({"function": settings.mode, "mode": settings.mode, "adb": settings.adb, "functions": active, "udc_state": legacy_state})
}

fn publish(settings: Settings) -> Result<Value> {
    let udc = bound()?;
    let active: Vec<_> = if udc.is_some() {
        FUNCTIONS
            .iter()
            .copied()
            .filter(|n| gadget(&format!("configs/c.1/{n}")).is_symlink())
            .collect()
    } else {
        vec![]
    };
    let value = status(settings, &udc_state(udc.as_deref()), &active);
    atomic(
        &runpath("usb_mode"),
        0o644,
        format!("{}\n", settings.mode.name()).as_bytes(),
    )?;
    atomic(
        &runpath("usb_functions"),
        0o644,
        format!("{}\n", active.join(",")).as_bytes(),
    )?;
    json_file(&runpath("usb_mode.json"), &value)?;
    Ok(value)
}

fn stop() -> Result<()> {
    crate::audio_recorder::usb_enabled(false);
    if bound()?.is_some() {
        set("UDC", "")?;
    }
    let mut cleanup_errors = Vec::new();
    for function in FUNCTIONS {
        let link = gadget(&format!("configs/c.1/{function}"));
        if link.is_symlink()
            && let Err(error) = remove(link)
        {
            cleanup_errors.push(error);
        }
    }
    let desc = gadget("os_desc/c.1");
    if desc.is_symlink()
        && let Err(error) = remove(desc)
    {
        cleanup_errors.push(error);
    }
    for (name, service_name) in [
        ("mtp", "umtprd"),
        ("adb", "adbd"),
    ] {
        let target = format!("/dev/usb-ffs/{name}");
        let mounted = name != "audio" && linux::mountpoint(&target)?;
        let control = Path::new(S6).join(service_name).join("supervise/control");
        if control.exists() {
            if let Err(error) = service(service_name, ServiceAction::Down) {
                cleanup_errors.push(error);
            }
        } else if mounted {
            cleanup_errors.push(anyhow::anyhow!(
                "FunctionFS {name} mounted without s6 service {service_name}"
            ));
        }
        if mounted && let Err(error) = linux::unmount(&target) {
            cleanup_errors.push(error);
        }
    }
    remove(runpath("usb_stream_bits"))?;
    remove(runpath("inhibit-suspend"))?;
    if let Some(error) = cleanup_errors.into_iter().next() {
        return Err(error);
    }
    Ok(())
}

fn enable_function(name: &str) -> Result<()> {
    symlink(
        gadget(&format!("functions/{name}")),
        gadget(&format!("configs/c.1/{name}")),
    )?;
    Ok(())
}

fn attach_ffs(name: &str, service_name: &str) -> Result<()> {
    let mount = format!("/dev/usb-ffs/{name}");
    fs::create_dir_all(&mount)?;
    fs::create_dir_all(gadget(&format!("functions/ffs.{name}")))?;
    linux::mount(name, &mount, "functionfs", libc::MS_NOSUID | libc::MS_NODEV)?;
    service(service_name, ServiceAction::Up)?;
    wait(Duration::from_secs(4), || {
        Path::new(&mount).join("ep1").exists()
    })
    .with_context(|| format!("{service_name} did not publish FunctionFS endpoints"))?;
    enable_function(&format!("ffs.{name}"))
}

fn apply(settings: Settings) -> Result<()> {
    stop()?;
    if settings.planned().is_empty() {
        return Ok(());
    }
    if !Path::new(CONFIGFS).join("usb_gadget").exists() {
        let _ = timed(5, "modprobe", &["libcomposite"]); // Device kernel may build these in.
        let _ = timed(5, "modprobe", &["dwc2"]);
        if !linux::mountpoint(CONFIGFS)? {
            linux::mount("configfs", CONFIGFS, "configfs", libc::MS_NOSUID)?;
        }
    }
    fs::create_dir_all(gadget("strings/0x409"))?;
    fs::create_dir_all(gadget("configs/c.1/strings/0x409"))?;
    let serial = e1_core::device_serial()?;
    let board = e1_core::Board::load()?;
    let (vid, pid) = e1_core::Board::usb_id(if settings.mode == Mode::Audio { &board.usb.gadget_audio } else { &board.usb.gadget_composite })?;
    let vid = format!("0x{vid:04x}");
    let pid = format!("0x{pid:04x}");
    for (key, val) in [
        ("idVendor", vid.as_str()),
        (
            "idProduct",
            pid.as_str(),
        ),
        ("bcdUSB", "0x0200"),
        ("bcdDevice", "0x0300"),
        ("bDeviceClass", "0xEF"),
        ("bDeviceSubClass", "0x02"),
        ("bDeviceProtocol", "0x01"),
        (
            "strings/0x409/serialnumber",
            serial.as_str(),
        ),
        ("strings/0x409/manufacturer", board.model.as_str()),
        (
            "strings/0x409/product",
            board.model.as_str(),
        ),
        ("configs/c.1/strings/0x409/configuration", board.model.as_str()),
        ("configs/c.1/MaxPower", "250"),
    ] {
        set(key, val)?;
    }
    if settings.mode == Mode::Mtp {
        config::dir(Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::State, "recordings")), 0o755, 1000)?;
        config::sync()?;
        let template = include_str!("../../../system/alpine/overlay/etc/umtprd/e1.conf");
        let rendered = template.replace("@RECORDINGS@", e1_core::RECORDINGS())
            .replace("@CONFIG@", e1_core::CONFIG())
            .replace("@MODEL@", &board.model)
            .replace("@SERIAL@", &serial);
        atomic(
            Path::new(mtp_conf_path()),
            0o644,
            rendered.as_bytes(),
        )?;
        attach_ffs("mtp", "umtprd")?;
    }
    if settings.mode == Mode::Audio {
        fs::create_dir_all(gadget("functions/uac2.usb0"))?;
        for (key, val) in [
            ("function_name", "E1 Recorder AI Mic"),
            ("p_it_name", "E1 Recorder AI Mic"),
            ("c_chmask", "0"),
            ("p_chmask", "1"),
            ("p_srate", "48000,96000"),
            ("p_ssize", "3"),
            ("c_ssize", "3"),
        ] {
            set(&format!("functions/uac2.usb0/{key}"), val)?;
        }
        enable_function("uac2.usb0")?;
    }
    set("os_desc/use", "0")?;
    if settings.adb {
        attach_ffs("adb", "adbd")?;
        // adbd's FunctionFS v2 descriptors carry WINUSB and DeviceInterfaceGUID.
        set("os_desc/qw_sign", "MSFT100")?;
        set("os_desc/b_vendor_code", "0xcd")?;
        symlink(gadget("configs/c.1"), gadget("os_desc/c.1"))?;
        set("os_desc/use", "1")?;
        atomic(&runpath("inhibit-suspend"), 0o644, b"usb-adb\n")?;
    }
    let mut controller = None;
    wait(Duration::from_secs(30), || {
        controller = fs::read_dir(UDC).ok().and_then(|mut entries| {
            entries.find_map(|e| e.ok().and_then(|e| e.file_name().into_string().ok()))
        });
        controller.is_some()
    })?;
    set("UDC", controller.as_deref().context("no UDC found")?)?;
    if settings.mode == Mode::Audio {
        atomic(&runpath("usb_stream_bits"), 0o644, b"24\n")?;
        crate::audio_recorder::usb_enabled(true);
    }
    Ok(())
}

fn apply_checked(settings: Settings) -> Result<Value> {
    if let Err(error) = apply(settings) {
        if let Err(cleanup) = stop() {
            eprintln!("cleanup USB after apply failure: {cleanup:#}");
        }
        if let Err(publish_error) = publish(settings) {
            eprintln!("publish USB apply failure: {publish_error:#}");
        }
        return Err(error);
    }
    publish(settings)
}

#[derive(Default)]
struct Watch {
    configured: bool,
    suspended: bool,
    detached: Option<Instant>,
}
impl Watch {
    fn update(&mut self, state: &str, now: Instant) -> bool {
        if state == "configured" {
            let resume = self.suspended || self.detached.is_some();
            *self = Self {
                configured: true,
                ..Self::default()
            };
            return resume;
        }
        if self.configured {
            if state == "suspended" {
                self.suspended = true;
            } else {
                let first = self.detached.get_or_insert(now);
                if now.duration_since(*first) >= Duration::from_secs(2) {
                    return true;
                }
            }
        }
        false
    }
}

fn rotate_adb(controller: &str) -> Result<()> {
    let service_path = "/run/service/adbd";
    let before = cmd("s6-svstat", &["-o", "pid", service_path])?;
    set("UDC", "")?;
    service("adbd", ServiceAction::Restart)?;
    wait(Duration::from_secs(4), || {
        let pid = cmd("s6-svstat", &["-o", "pid", service_path]).unwrap_or_default();
        pid != before
            && pid.trim().parse::<u32>().is_ok_and(|pid| pid > 1)
            && Path::new("/dev/usb-ffs/adb/ep1").exists()
    })
    .context("restarted adbd did not publish FunctionFS endpoints")?;
    set("UDC", controller)
}

fn serve() -> Result<()> {
    let mut watch = Watch::default();
    let mut binding = None;
    let mut last_state = String::new();
    let mut last_sync = Instant::now();
    let mut fresh = true;
    loop {
        {
            let _lock = lock(&runpath("usb_gadget.lock"), false)?;
            let settings = Settings::load(&state_path())?;
            if fresh {
                settings.save(&state_path())?;
                apply_checked(settings)?;
                fresh = false;
            }
            let udc = bound()?;
            let state = udc_state(udc.as_deref());
            if binding != Some((settings, udc.clone())) {
                binding = Some((settings, udc.clone()));
                watch = Watch::default();
                last_state.clear();
            }
            if settings.adb
                && let Some(controller) = udc.as_deref()
                && watch.update(&state, Instant::now())
            {
                if let Err(error) = rotate_adb(controller) {
                    eprintln!("recover adbd: {error:#}");
                    apply_checked(settings)?;
                }
                watch = Watch::default();
            }
            let change = last_state != state;
            if change {
                publish(settings)?;
                last_state = state;
            }
            if settings.mode == Mode::Mtp
                && udc.is_some()
                && (change || last_sync.elapsed() >= Duration::from_secs(1))
            {
                if let Err(error) = config::sync() {
                    eprintln!("sync MTP config: {error:#}");
                }
                last_sync = Instant::now();
            }
        }
        thread::sleep(Duration::from_millis(250));
    }
}


 

 

 

fn audio_feed() -> Result<()> { crate::audio_recorder::usb_enabled(true); Ok(()) }

pub fn run(args: &[&str]) -> Result<Option<Value>> { if args == ["serve"] {
    serve()?;
    return Ok(None);
}
if args == ["audio-feed"] {
    audio_feed()?;
    return Ok(None);
}
let _lock = lock(&runpath("usb_gadget.lock"), false)?;
let path = state_path();
let mut settings = Settings::load(&path)?;
match args {
    ["set-mode" | "set-function", mode] => settings.mode = Mode::parse(mode)?,
    ["set-adb", adb] => settings.adb = parse_adb(adb)?,
    ["status"] | ["status", "--json"] => return publish(settings).map(Some),
    ["stop"] => {
        let sync = settings.mode == Mode::Mtp;
        stop()?;
        if sync {
            config::sync()?;
        }
        return publish(settings).map(Some);
    }
    [] | ["apply" | "start"] => (),
    _ => bail!(
        "usage: system-server apply | status --json | set-mode charge|mtp|audio | set-adb on|off"
    ),
}
// Persist desired state before touching UDC, even with no USB host.
settings.save(&path)?;
if bound()?.is_some() && gadget("configs/c.1/ffs.mtp").is_symlink() {
    config::sync()?;
}
apply_checked(settings).map(Some) }

 

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mode_and_adb_are_persisted_independently_and_status_keeps_contract() {
        let state = tempfile::tempdir().unwrap();
        assert_eq!(Settings::load(state.path()).unwrap(), Settings::default());
        fs::write(state.path().join("usb_adb"), "1\n").unwrap();
        let mut settings = Settings::load(state.path()).unwrap();
        settings.mode = Mode::Audio;
        settings.save(state.path()).unwrap();
        let restored = Settings::load(state.path()).unwrap();
        assert_eq!(restored, settings);
        assert_eq!(
            status(restored, "configured", &restored.planned()),
            json!({
                "function":"audio", "mode":"audio", "adb":true, "functions":["uac2.usb0","ffs.adb"], "udc_state":"configured"
            })
        );
    }

    #[test]
    fn adb_lifecycle_only_invokes_s6() {
        for (action, expected) in [
            (ServiceAction::Up, "-u"),
            (ServiceAction::Down, "-d"),
            (ServiceAction::Restart, "-r"),
        ] {
            supervise(
                |prog, args| {
                    assert_eq!(prog, "s6-svc");
                    assert_eq!(&args[args.len() - 2..], &[expected, "/run/service/adbd"]);
                    if expected != "-r" {
                        assert_eq!(&args[..2], &["-T", "4000"]);
                    }
                    Ok(String::new())
                },
                "adbd",
                action,
            )
            .unwrap();
        }
    }

    #[test]
    fn watcher_recovers_after_resume_or_detach_but_not_during_enumeration() {
        let t = Instant::now();
        let mut watch = Watch::default();
        assert!(!watch.update("not attached", t));
        assert!(!watch.update("configured", t));
        assert!(!watch.update("suspended", t));
        assert!(watch.update("configured", t));
        assert!(!watch.update("not attached", t));
        assert!(!watch.update("default", t + Duration::from_secs(1)));
        assert!(watch.update("not attached", t + Duration::from_secs(2)));
    }
}
