use anyhow::{Context, Result, ensure};
use crate::{RUN, bluez as bt, lock};
use std::collections::{BTreeSet, HashMap};
use std::path::Path;
 
use std::sync::atomic::{AtomicBool, AtomicU8, Ordering::Relaxed};
use std::sync::{Arc, Mutex};
use std::time::Duration;
use zbus::message::Header;
use zbus::names::OwnedUniqueName;
use zbus::object_server::{InterfaceRef, SignalEmitter};
use zbus::zvariant::{ObjectPath, OwnedObjectPath, OwnedValue};

const ROOT: &str = "/org/e1/remote";
const ADVERTISEMENT: &str = "/org/e1/remoteAdvertisement";

// HOGP sends the report bytes without the ID; report ID/type live in 0x2908.
const REPORT_MAP: &[u8] = &[
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05,
    0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
    0xc0, 0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19,
    0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75,
    0x05, 0x81, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75,
    0x08, 0x95, 0x03, 0x81, 0x06, 0xc0, 0xc0,
];

#[derive(Clone, Copy)]
enum Key {
    Left,
    Right,
    Up,
    Down,
    Enter,
    Escape,
    F5,
    B,
    Space,
}
impl Key {
    fn usage(self) -> u8 {
        match self {
            Self::Left => 0x50,
            Self::Right => 0x4f,
            Self::Up => 0x52,
            Self::Down => 0x51,
            Self::Enter => 0x28,
            Self::Escape => 0x29,
            Self::F5 => 0x3e,
            Self::B => 0x05,
            Self::Space => 0x2c,
        }
    }
}

fn keyboard(held: &BTreeSet<u8>) -> [u8; 8] {
    let mut data = [0; 8];
    if held.len() > 6 {
        data[2..].fill(1);
    }
    // HID ErrorRollOver
    else {
        for (byte, key) in data[2..].iter_mut().zip(held) {
            *byte = *key;
        }
    }
    data
}

fn mouse(dx: i8, dy: i8, wheel: i8, buttons: u8) -> Result<[u8; 4]> {
    ensure!(
        buttons <= 7 && ![dx, dy, wheel].contains(&i8::MIN),
        "mouse report outside declared HID range"
    );
    Ok([buttons, dx as u8, dy as u8, wheel as u8])
}

#[derive(Debug, zbus::DBusError)]
#[zbus(prefix = "org.bluez.Error")]
enum GattError {
    NotSupported(String),
    NotPermitted(String),
    InvalidOffset(String),
    InvalidValueLength(String),
    #[zbus(error)]
    ZBus(zbus::Error),
}

fn uuid(short: &str) -> String {
    format!("0000{short}-0000-1000-8000-00805f9b34fb")
}

struct Service(&'static str);
#[zbus::interface(name = "org.bluez.GattService1")]
impl Service {
    #[zbus(property, name = "UUID")]
    fn uuid(&self) -> String {
        uuid(self.0)
    }
    #[zbus(property)]
    fn primary(&self) -> bool {
        true
    }
    #[zbus(property)]
    fn includes(&self) -> Vec<OwnedObjectPath> {
        vec![]
    }
}

type Options = HashMap<String, OwnedValue>;
fn offset(data: &[u8], options: &Options) -> Result<Vec<u8>, GattError> {
    let n = options
        .get("offset")
        .and_then(|value| u16::try_from(value).ok())
        .unwrap_or(0);
    data.get(n as usize..)
        .map(<[u8]>::to_vec)
        .ok_or_else(|| GattError::InvalidOffset("offset beyond attribute".into()))
}

#[derive(Default)]
struct HidState {
    protocol: AtomicU8,
    suspended: AtomicBool,
}
#[derive(Clone, Copy)]
enum Kind {
    Fixed,
    Input,
    Output,
    Control,
    Protocol,
    Battery,
}
struct Char {
    owner: OwnedUniqueName,
    service: OwnedObjectPath,
    uuid: &'static str,
    flags: Vec<&'static str>,
    data: Mutex<Vec<u8>>,
    notifying: AtomicBool,
    kind: Kind,
    state: Arc<HidState>,
}

impl Char {
    fn authorize(&self, header: &Header<'_>) -> Result<(), GattError> {
        if header
            .sender()
            .is_some_and(|sender| sender.as_str() == self.owner.as_str())
        {
            Ok(())
        } else {
            Err(GattError::NotPermitted("only BlueZ may access GATT".into()))
        }
    }
    async fn send(&self, data: &[u8], emitter: &SignalEmitter<'_>) -> Result<()> {
        *self
            .data
            .lock()
            .map_err(|_| anyhow::anyhow!("GATT value unavailable"))? = data.to_vec();
        if self.notifying.load(Relaxed) {
            self.value_changed(emitter).await?;
        }
        Ok(())
    }
}

#[zbus::interface(name = "org.bluez.GattCharacteristic1")]
impl Char {
    #[zbus(property, name = "UUID")]
    fn uuid(&self) -> String {
        uuid(self.uuid)
    }
    #[zbus(property)]
    fn service(&self) -> OwnedObjectPath {
        self.service.clone()
    }
    #[zbus(property)]
    fn flags(&self) -> Vec<&str> {
        self.flags.clone()
    }
    #[zbus(property)]
    fn notifying(&self) -> bool {
        self.notifying.load(Relaxed)
    }
    #[zbus(property)]
    fn value(&self) -> Vec<u8> {
        match self.kind {
            Kind::Battery => vec![battery()],
            Kind::Protocol => vec![self.state.protocol.load(Relaxed)],
            _ => self.data.lock().map(|d| d.clone()).unwrap_or_default(),
        }
    }
    fn read_value(
        &self,
        opts: Options,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<Vec<u8>, GattError> {
        self.authorize(&header)?;
        if !self.flags.contains(&"read") {
            return Err(GattError::NotPermitted("not readable".into()));
        }
        offset(&self.value(), &opts)
    }
    fn write_value(
        &self,
        data: Vec<u8>,
        options: Options,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<(), GattError> {
        self.authorize(&header)?;
        if !self.flags.contains(&"write-without-response") && !self.flags.contains(&"write") {
            return Err(GattError::NotPermitted("not writable".into()));
        }
        if options
            .get("offset")
            .and_then(|v| u16::try_from(v).ok())
            .unwrap_or(0)
            != 0
        {
            return Err(GattError::InvalidOffset("offset must be zero".into()));
        }
        let [byte] = data.as_slice() else {
            return Err(GattError::InvalidValueLength("expected one byte".into()));
        };
        match self.kind {
            Kind::Output => {
                *self
                    .data
                    .lock()
                    .map_err(|_| GattError::NotSupported("report unavailable".into()))? = data;
            }
            Kind::Control if *byte <= 1 => self.state.suspended.store(*byte == 0, Relaxed),
            Kind::Protocol if *byte <= 1 => self.state.protocol.store(*byte, Relaxed),
            _ => return Err(GattError::NotSupported("unsupported HID command".into())),
        }
        Ok(())
    }
    async fn start_notify(
        &self,
        #[zbus(header)] header: Header<'_>,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), GattError> {
        self.authorize(&header)?;
        if !self.flags.contains(&"notify") {
            return Err(GattError::NotSupported("not notifiable".into()));
        }
        self.notifying.store(true, Relaxed);
        self.notifying_changed(&emitter).await?;
        Ok(())
    }
    async fn stop_notify(
        &self,
        #[zbus(header)] header: Header<'_>,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), GattError> {
        self.authorize(&header)?;
        self.notifying.store(false, Relaxed);
        self.notifying_changed(&emitter).await?;
        Ok(())
    }
}

struct Descriptor {
    owner: OwnedUniqueName,
    parent: OwnedObjectPath,
    id: u8,
    kind: u8,
}
#[zbus::interface(name = "org.bluez.GattDescriptor1")]
impl Descriptor {
    #[zbus(property, name = "UUID")]
    fn uuid(&self) -> String {
        uuid("2908")
    }
    #[zbus(property)]
    fn characteristic(&self) -> OwnedObjectPath {
        self.parent.clone()
    }
    #[zbus(property)]
    fn flags(&self) -> Vec<&str> {
        vec!["read", "encrypt-read"]
    }
    fn read_value(
        &self,
        opts: Options,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<Vec<u8>, GattError> {
        if header
            .sender()
            .is_none_or(|s| s.as_str() != self.owner.as_str())
        {
            return Err(GattError::NotPermitted("only BlueZ may access GATT".into()));
        }
        offset(&[self.id, self.kind], &opts)
    }
}

struct Advertisement;
#[zbus::interface(name = "org.bluez.LEAdvertisement1")]
impl Advertisement {
    #[zbus(property, name = "Type")]
    fn kind(&self) -> &str {
        "peripheral"
    }
    #[zbus(property, name = "ServiceUUIDs")]
    fn service_uuids(&self) -> Vec<String> {
        vec![uuid("1812")]
    }
    #[zbus(property)]
    fn local_name(&self) -> &str {
        "E1 Recorder"
    }
    #[zbus(property)]
    fn appearance(&self) -> u16 {
        0x03c1
    }
    #[zbus(property)]
    fn discoverable(&self) -> bool {
        true
    }
    fn release(&self) {}
}

fn battery() -> u8 {
    std::fs::read_to_string("/sys/class/power_supply/battery/capacity")
        .ok()
        .and_then(|s| s.trim().parse::<u8>().ok())
        .unwrap_or(100)
        .min(100)
}

struct Reports {
    state: Arc<HidState>,
    keyboard: InterfaceRef<Char>,
    boot: InterfaceRef<Char>,
    mouse: InterfaceRef<Char>,
    battery: InterfaceRef<Char>,
}

async fn send(target: &InterfaceRef<Char>, data: &[u8]) -> Result<()> {
    target.get().await.send(data, target.signal_emitter()).await
}

async fn export(bus: &zbus::Connection, owner: &OwnedUniqueName) -> Result<Reports> {
    let state = Arc::new(HidState::default());
    state.protocol.store(1, Relaxed);
    let server = bus.object_server();
    server.at(ROOT, zbus::fdo::ObjectManager).await?;
    let hid = format!("{ROOT}/hid");
    let batt = format!("{ROOT}/battery");
    let info = format!("{ROOT}/information");
    for (path, service_uuid) in [(&hid, "1812"), (&batt, "180f"), (&info, "180a")] {
        server.at(path.as_str(), Service(service_uuid)).await?;
    }
    let read: &[&str] = &["read", "encrypt-read"];
    let notify: &[&str] = &["read", "encrypt-read", "notify"];
    let write: &[&str] = &[
        "read",
        "write-without-response",
        "write",
        "encrypt-read",
        "encrypt-write",
    ];
    let entries: &[(&str, &str, &str, &[&str], &[u8], Kind, Option<(u8, u8)>)] = &[
        (
            &hid,
            "information",
            "2a4a",
            read,
            &[0x11, 0x01, 0, 2],
            Kind::Fixed,
            None,
        ),
        (&hid, "map", "2a4b", read, REPORT_MAP, Kind::Fixed, None),
        (
            &hid,
            "control",
            "2a4c",
            &["write-without-response", "encrypt-write"],
            &[0],
            Kind::Control,
            None,
        ),
        (&hid, "protocol", "2a4e", write, &[1], Kind::Protocol, None),
        (
            &hid,
            "keyboard",
            "2a4d",
            notify,
            &[0; 8],
            Kind::Input,
            Some((1, 1)),
        ),
        (
            &hid,
            "mouse",
            "2a4d",
            notify,
            &[0; 4],
            Kind::Input,
            Some((2, 1)),
        ),
        (
            &hid,
            "output",
            "2a4d",
            write,
            &[0],
            Kind::Output,
            Some((1, 2)),
        ),
        (&hid, "boot", "2a22", notify, &[0; 8], Kind::Input, None),
        (&hid, "bootOutput", "2a32", write, &[0], Kind::Output, None),
        (
            &batt,
            "level",
            "2a19",
            &["read", "notify"],
            &[100],
            Kind::Battery,
            None,
        ),
        (
            &info,
            "pnp",
            "2a50",
            &["read"],
            &[0x02, 0x07, 0x22, 0x18, 0x00, 0x00, 0x01],
            Kind::Fixed,
            None,
        ),
    ];
    for &(parent, child, id, flags, bytes, ref kind, descriptor) in entries {
        let path = format!("{parent}/{child}");
        server
            .at(
                path.as_str(),
                Char {
                    owner: owner.clone(),
                    service: OwnedObjectPath::try_from(parent)?,
                    uuid: id,
                    flags: flags.to_vec(),
                    data: Mutex::new(bytes.to_vec()),
                    notifying: AtomicBool::new(false),
                    kind: *kind,
                    state: state.clone(),
                },
            )
            .await?;
        if let Some((id, kind)) = descriptor {
            server
                .at(
                    format!("{path}/reference"),
                    Descriptor {
                        owner: owner.clone(),
                        parent: OwnedObjectPath::try_from(path)?,
                        id,
                        kind,
                    },
                )
                .await?;
        }
    }
    server.at(ADVERTISEMENT, Advertisement).await?;
    Ok(Reports {
        state,
        keyboard: server.interface(format!("{hid}/keyboard")).await?,
        boot: server.interface(format!("{hid}/boot")).await?,
        mouse: server.interface(format!("{hid}/mouse")).await?,
        battery: server.interface(format!("{batt}/level")).await?,
    })
}

async fn client(events: &mut tokio::sync::mpsc::Receiver<e1_core::ipc::RemoteEvent>, reports: &Reports) -> Result<()> { let mut held = BTreeSet::new(); while let Some(event) = events.recv().await { match event { e1_core::ipc::RemoteEvent::Active { enabled: false } => break, e1_core::ipc::RemoteEvent::Active { enabled: true } => (), e1_core::ipc::RemoteEvent::Key { code, pressed } => { let key = match code { 105 => Key::Left, 106 => Key::Right, 103 => Key::Up, 108 => Key::Down, 28 => Key::Enter, 1 => Key::Escape, 63 => Key::F5, 48 => Key::B, 57 => Key::Space, _ => anyhow::bail!("unknown remote key") }; if pressed { held.insert(key.usage()); } else { held.remove(&key.usage()); } if !reports.state.suspended.load(Relaxed) { let target = if reports.state.protocol.load(Relaxed) == 1 { &reports.keyboard } else { &reports.boot }; send(target, &keyboard(&held)).await?; } }, e1_core::ipc::RemoteEvent::Mouse { dx, dy, buttons, wheel } => { let mut dx = i32::from(dx); let mut dy = i32::from(dy); let mut wheel = wheel; loop { let x = dx.clamp(-127, 127); let y = dy.clamp(-127, 127); let bytes = mouse(x as i8, y as i8, wheel, buttons)?; if reports.state.protocol.load(Relaxed) == 1 && !reports.state.suspended.load(Relaxed) { send(&reports.mouse, &bytes).await?; } dx -= x; dy -= y; wheel = 0; if dx == 0 && dy == 0 { break; } } } } } Ok(()) }

pub async fn run(mut events: tokio::sync::mpsc::Receiver<e1_core::ipc::RemoteEvent>) -> Result<()> {
    let _lock = lock(&Path::new(RUN()).join("bt-remote.lock"), true)?;
    ensure!(matches!(events.recv().await, Some(e1_core::ipc::RemoteEvent::Active { enabled: true })), "remote activation required");
    let bus = bt::bus().await?;
    let dbus = zbus::fdo::DBusProxy::new(&bus).await?;
    let owner = dbus.get_name_owner(bt::BLUEZ.try_into()?).await?;
    let objects = bt::objects(&bus).await?;
    let adapter = bt::adapter(&objects)?;
    let reports = export(&bus, &owner).await?;
    let gatt = bt::proxy(&bus, adapter.as_str(), "org.bluez.GattManager1").await?;
    let le = bt::proxy(&bus, adapter.as_str(), "org.bluez.LEAdvertisingManager1").await?;
    let app_path = ObjectPath::try_from(ROOT)?;
    let adv_path = ObjectPath::try_from(ADVERTISEMENT)?;
    // zbus handles BlueZ's GetManagedObjects callback while this await is pending.
    gatt.call::<_, _, ()>("RegisterApplication", &(&app_path, Options::new()))
        .await?;
    let _active = bt::Marker::new(bt::remote_active_path())?;
    le.call::<_, _, ()>("RegisterAdvertisement", &(&adv_path, Options::new()))
        .await?;
    let mut term = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate())?;
    let mut tick = tokio::time::interval(Duration::from_secs(3));
    let mut previous_battery = battery();
    let serve = async {
            crate::emit(e1_core::SystemEvent::Remote { active: true });
            client(&mut events, &reports).await?;
            for (target, bytes) in [
                (&reports.keyboard, &[0; 8][..]),
                (&reports.boot, &[0; 8][..]),
                (&reports.mouse, &[0; 4][..]),
            ] {
                send(target, bytes).await?;
            }
        crate::emit(e1_core::SystemEvent::Remote { active: false });
        Ok::<(), anyhow::Error>(())
    };
    let watch = async {
        loop {
            tick.tick().await;
            ensure!(
                dbus.get_name_owner(bt::BLUEZ.try_into()?).await? == owner,
                "BlueZ owner changed"
            );
            let value = battery();
            if value != previous_battery {
                send(&reports.battery, &[value]).await?;
                previous_battery = value;
            }
        }
        #[allow(unreachable_code)]
        Ok::<(), anyhow::Error>(())
    };
    let result = tokio::select! {
        value = serve => value,
        value = watch => value,
        _ = term.recv() => Ok(()),
        signal = tokio::signal::ctrl_c() => signal.context("SIGINT handling"),
    };
    if result.is_ok() {
        le.call::<_, _, ()>("UnregisterAdvertisement", &(&adv_path,))
            .await?;
        gatt.call::<_, _, ()>("UnregisterApplication", &(&app_path,))
            .await?;
    }
    result
}

 

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn keyboard_reports_usage_codes_without_report_id() {
        let held = BTreeSet::from([Key::Left.usage(), Key::F5.usage(), Key::Enter.usage()]);
        assert_eq!(keyboard(&held), [0, 0, 0x28, 0x3e, 0x50, 0, 0, 0]);
        assert!(matches!(
            serde_json::from_str::<e1_core::ipc::RemoteEvent>(r#"{"type":"key","code":105,"pressed":false}"#).unwrap(),
            e1_core::ipc::RemoteEvent::Key {
                code: 105,
                pressed: false
            }
        ));
    }
    #[test]
    fn mouse_buttons_and_signed_axes_match_report_map() {
        assert_eq!(mouse(-127, 3, -1, 5).unwrap(), [5, 129, 3, 255]);
        assert!(mouse(-128, 0, 0, 0).is_err());
        assert!(mouse(0, 0, 0, 8).is_err());
    }
}
