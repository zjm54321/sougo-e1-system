use anyhow::{Result, ensure};
use crate::{RUN, bluez as bt, lock};
use std::collections::{BTreeSet, HashMap};
use std::path::Path;
 
use std::sync::Mutex;
static REPLIES: std::sync::LazyLock<Mutex<HashMap<String, bool>>> = std::sync::LazyLock::new(Mutex::default);
pub fn reply(mac: String, accept: bool) -> Result<()> {
    REPLIES.lock().map_err(|_| anyhow::anyhow!("pairing replies unavailable"))?.insert(mac.to_ascii_lowercase(), accept);
    Ok(())
}
use std::time::{Duration, Instant};
use zbus::message::Header;
use zbus::names::OwnedUniqueName;
use zbus::zvariant::ObjectPath;

const AGENT: &str = "/org/e1/PairingAgent";

#[derive(zbus::DBusError, Debug)]
#[zbus(prefix = "org.bluez.Error")]
enum AgentError {
    Rejected(String),
    Canceled(String),
    #[zbus(error)]
    ZBus(zbus::Error),
}

#[derive(Clone)]
struct Pending {
    id: u64,
    mac: String,
    code: u32,
    display: bool,
    until: Instant,
}

#[derive(Default)]
struct Pairing {
    next: u64,
    pending: Option<Pending>,
}

fn clear() {
    if let Ok(mut replies) = REPLIES.lock() { replies.clear(); }
}

struct Agent {
    bus: zbus::Connection,
    owner: OwnedUniqueName,
    state: Mutex<Pairing>,
}

impl Agent {
    fn authorize(&self, header: &Header<'_>) -> Result<(), AgentError> {
        if header
            .sender()
            .is_some_and(|sender| sender.as_str() == self.owner.as_str())
        {
            Ok(())
        } else {
            Err(AgentError::Rejected(
                "only BlueZ may call this agent".into(),
            ))
        }
    }

    fn change(&self) -> Result<std::sync::MutexGuard<'_, Pairing>, AgentError> {
        self.state
            .lock()
            .map_err(|_| AgentError::Rejected("pairing state unavailable".into()))
    }

    fn cancel_pending(&self) -> Result<(), AgentError> {
        self.change()?.pending = None;
        clear();
        Ok(())
    }

    async fn publish(
        &self,
        device: &ObjectPath<'_>,
        code: u32,
        display: bool,
        entered: u16,
    ) -> Result<Pending> {
        ensure!(code <= 999_999, "invalid pairing passkey");
        let peer = bt::proxy(&self.bus, device.as_str(), bt::DEVICE).await?;
        let mac: String = peer.get_property("Address").await?;
        let name: String = peer.get_property("Alias").await?;
        let mut state = self.change()?;
        let previous = state
            .pending
            .as_ref()
            .filter(|p| p.display && display && p.mac == mac && p.code == code)
            .cloned();
        let pending = if let Some(p) = previous {
            p
        } else {
            clear();
            state.next += 1;
            Pending {
                id: state.next,
                mac,
                code,
                display,
                until: Instant::now() + Duration::from_secs(30),
            }
        };
        crate::emit(e1_core::SystemEvent::Passkey { mac: pending.mac.clone(), name, passkey: format!("{code:06}"), display, entered });
        state.pending = Some(pending.clone());
        Ok(pending)
    }

    fn poll(&self, pending: &Pending) -> Result<Option<bool>, AgentError> {
        let mut state = self.change()?;
        if !state
            .pending
            .as_ref()
            .is_some_and(|now| now.id == pending.id)
        {
            return Err(AgentError::Canceled("pairing cancelled".into()));
        }
        let reply = REPLIES.lock().map_err(|_| AgentError::Rejected("pairing replies unavailable".into()))?.remove(&pending.mac.to_ascii_lowercase());
        if reply.is_some() || Instant::now() >= pending.until {
            state.pending = None;
            clear();
            if reply.is_none() {
                return Err(AgentError::Rejected("pairing timed out".into()));
            }
        }
        Ok(reply)
    }

    fn expire_display(&self) -> Result<()> {
        let mut state = self.change()?;
        if state.pending.as_ref().is_some_and(|p| {
            p.display
                && (Instant::now() >= p.until
                    || REPLIES.lock().is_ok_and(|replies| replies.contains_key(&p.mac.to_ascii_lowercase())))
        }) {
            state.pending = None;
            clear();
        }
        Ok(())
    }
}

#[zbus::interface(name = "org.bluez.Agent1")]
impl Agent {
    fn release(&self, #[zbus(header)] header: Header<'_>) -> Result<(), AgentError> {
        self.authorize(&header)?;
        self.cancel_pending()
    }
    fn cancel(&self, #[zbus(header)] header: Header<'_>) -> Result<(), AgentError> {
        self.authorize(&header)?;
        self.cancel_pending()
    }
    fn request_authorization(
        &self,
        _device: ObjectPath<'_>,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<(), AgentError> {
        self.authorize(&header)
    }
    fn authorize_service(
        &self,
        _device: ObjectPath<'_>,
        uuid: &str,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<(), AgentError> {
        self.authorize(&header)?;
        if matches!(
            uuid.to_ascii_lowercase().as_str(),
            "00001124-0000-1000-8000-00805f9b34fb" | "00001812-0000-1000-8000-00805f9b34fb"
        ) && !Path::new(bt::remote_active_path()).exists()
            && !Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "presenter_active")).exists()
        {
            return Err(AgentError::Rejected(
                "HID requires Presenter or Remote mode".into(),
            ));
        }
        Ok(())
    }
    async fn display_passkey(
        &self,
        device: ObjectPath<'_>,
        passkey: u32,
        entered: u16,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<(), AgentError> {
        self.authorize(&header)?;
        self.publish(&device, passkey, true, entered)
            .await
            .map_err(|e| AgentError::Rejected(format!("{e:#}")))?;
        Ok(())
    }
    async fn request_confirmation(
        &self,
        device: ObjectPath<'_>,
        passkey: u32,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<(), AgentError> {
        self.authorize(&header)?;
        let pending = self
            .publish(&device, passkey, false, 0)
            .await
            .map_err(|e| AgentError::Rejected(format!("{e:#}")))?;
        loop {
            match self.poll(&pending)? {
                Some(true) => break,
                Some(false) => return Err(AgentError::Rejected("pairing rejected".into())),
                None => tokio::time::sleep(Duration::from_millis(100)).await,
            }
        }
        let peer = bt::proxy(&self.bus, device.as_str(), bt::DEVICE)
            .await
            .map_err(|e| AgentError::Rejected(format!("{e:#}")))?;
        peer.set_property("Trusted", true)
            .await
            .map_err(|e| AgentError::Rejected(e.to_string()))
    }
}

pub async fn run() -> Result<()> { let _lock = lock(&Path::new(RUN()).join("bt-agent.lock"), true)?;
clear();
let bus = bt::bus().await?;
let dbus = zbus::fdo::DBusProxy::new(&bus).await?;
let name = bt::BLUEZ.try_into()?;
let owner = dbus.get_name_owner(name).await?;
let agent = Agent {
    bus: bus.clone(),
    owner: owner.clone(),
    state: Mutex::default(),
};
bus.object_server().at(AGENT, agent).await?;
let manager = bt::proxy(&bus, "/org/bluez", "org.bluez.AgentManager1").await?;
let path = ObjectPath::try_from(AGENT)?;
manager
    .call::<_, _, ()>("RegisterAgent", &(&path, "DisplayYesNo"))
    .await?;
manager
    .call::<_, _, ()>("RequestDefaultAgent", &(&path,))
    .await?;
let agent = bus.object_server().interface::<_, Agent>(AGENT).await?;
let mut configured = BTreeSet::new();
let mut tick = tokio::time::interval(Duration::from_secs(1));
let mut term = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate())?;
let result = loop {
    tokio::select! {
        _ = term.recv() => break Ok(()),
        _ = tick.tick() => {
            if !dbus.get_name_owner(bt::BLUEZ.try_into()?).await.is_ok_and(|o| o == owner) {
                break Err(anyhow::anyhow!("BlueZ owner changed"));
            }
            agent.get().await.expire_display()?;
            let objects = bt::objects(&bus).await?;
            let present: BTreeSet<_> = objects.iter().filter(|(_, i)| i.contains_key(bt::ADAPTER))
                .map(|(path, _)| path.as_str().to_owned()).collect();
            configured.retain(|p| present.contains(p));
            for path in present {
                if configured.contains(&path) { continue; }
                let adapter = bt::proxy(&bus, path.as_str(), bt::ADAPTER).await?;
                let alias = e1_core::Board::load()?.bt_alias;
                let setup = async {
                    adapter.set_property("Alias", alias).await?;
                    adapter.set_property("Powered", true).await?;
                    adapter.set_property("Pairable", true).await?;
                    adapter.set_property("Discoverable", true).await
                }.await;
                match setup {
                    Ok(()) => { configured.insert(path); }
                    Err(error) => eprintln!("BlueZ adapter not ready: {error}"),
                }
            }
        }
    }
};
clear();
if result.is_ok() {
    manager
        .call::<_, _, ()>("UnregisterAgent", &(&path,))
        .await?;
}
result }

 
