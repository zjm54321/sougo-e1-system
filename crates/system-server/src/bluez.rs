//! Shared BlueZ system-bus object routing and pairing paths.
use anyhow::{Context, Result};
use std::collections::HashMap;
use std::path::PathBuf;
use std::time::Duration;
use zbus::zvariant::{OwnedObjectPath, OwnedValue};
use zbus::{Connection, Proxy, connection, fdo};

pub const BLUEZ: &str = "org.bluez";
pub const ADAPTER: &str = "org.bluez.Adapter1";
pub const DEVICE: &str = "org.bluez.Device1";
pub fn pair_request_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "bt-pair-request.json") }
pub fn remote_active_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "bt-remote.active") }

pub async fn bus() -> Result<Connection> {
    Ok(connection::Builder::system()?
        .method_timeout(Duration::from_secs(40))
        .build()
        .await?)
}

pub async fn objects(bus: &Connection) -> Result<fdo::ManagedObjects> {
    Ok(fdo::ObjectManagerProxy::builder(bus)
        .destination(BLUEZ)?
        .path("/")?
        .build()
        .await?
        .get_managed_objects()
        .await?)
}

pub fn adapter(objects: &fdo::ManagedObjects) -> Result<&OwnedObjectPath> {
    objects
        .iter()
        .filter(|(_, ifaces)| ifaces.contains_key(ADAPTER))
        .map(|(p, _)| p)
        .min_by_key(|p| p.as_str())
        .context("no BlueZ adapter")
}

pub async fn proxy<'a>(bus: &Connection, path: &'a str, interface: &'a str) -> Result<Proxy<'a>> {
    Ok(Proxy::new(bus, BLUEZ, path, interface).await?)
}

pub type Properties = HashMap<String, OwnedValue>;

pub fn text<'a>(props: &'a Properties, name: &str) -> &'a str {
    props
        .get(name)
        .and_then(|p| <&str>::try_from(p).ok())
        .unwrap_or_default()
}
pub fn flag(props: &Properties, name: &str) -> bool {
    props
        .get(name)
        .and_then(|p| bool::try_from(p).ok())
        .unwrap_or(false)
}

pub struct Marker(PathBuf);
impl Marker {
    pub fn new(path: &str) -> Result<Self> {
        crate::atomic(std::path::Path::new(path), 0o644, b"")?;
        Ok(Self(path.into()))
    }
}
impl Drop for Marker {
    fn drop(&mut self) {
        let _ = crate::remove(&self.0);
    }
}
