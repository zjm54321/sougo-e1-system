use anyhow::{Context, Result, bail, ensure};
use serde_json::{Value, json};
use crate::{bluez as bt, on_off, timed};
 
use std::time::Duration;
use zbus::zvariant::{ObjectPath, OwnedObjectPath};

fn peers<'a>(
    objects: &'a zbus::fdo::ManagedObjects,
    adapter: &OwnedObjectPath,
) -> Vec<(&'a OwnedObjectPath, &'a bt::Properties)> {
    let mut peers: Vec<_> = objects
        .iter()
        .filter_map(|(p, interfaces)| {
            let props = interfaces.get(bt::DEVICE)?;
            let parent = <&ObjectPath<'_>>::try_from(props.get("Adapter")?).ok()?;
            (parent.as_str() == adapter.as_str()).then_some((p, props))
        })
        .collect();
    peers.sort_by_key(|(_, p)| {
        (
            !bt::flag(p, "Connected"),
            bt::text(p, "Alias").to_lowercase(),
            bt::text(p, "Address"),
        )
    });
    peers
}

fn status(objects: &zbus::fdo::ManagedObjects, adapter: &OwnedObjectPath) -> Result<Value> {
    let props = &objects.get(adapter).context("adapter disappeared")?[bt::ADAPTER];
    let class = props
        .get("Class")
        .and_then(|v| u32::try_from(v).ok())
        .unwrap_or_default();
    let requests = std::fs::read_to_string(bt::pair_request_path())
        .ok()
        .and_then(|s| serde_json::from_str::<Value>(&s).ok());
    let paired: Vec<_> = peers(objects, adapter)
        .into_iter()
        .filter(|(_, p)| bt::flag(p, "Paired"))
        .map(|(_, p)| {
            json!({"mac": bt::text(p, "Address"), "address": bt::text(p, "Address"),
            "name": bt::text(p, "Alias"), "connected": bt::flag(p, "Connected")})
        })
        .collect();
    Ok(
        json!({"name": bt::text(props, "Alias"), "address": bt::text(props, "Address"),
        "adapter_mac": bt::text(props, "Address"), "class": format!("0x{class:06x}"),
        "powered": bt::flag(props, "Powered"), "discoverable": bt::flag(props, "Discoverable"),
        "pairable": bt::flag(props, "Pairable"), "paired": paired, "pair_request": requests}),
    )
}

fn valid_mac(mac: &str) -> bool {
    mac.len() == 17
        && mac.split(':').count() == 6
        && mac
            .split(':')
            .all(|part| part.len() == 2 && part.bytes().all(|b| b.is_ascii_hexdigit()))
}

pub async fn run(args: &[&str]) -> Result<Value> { let bus = bt::bus().await?;
let mut objects = bt::objects(&bus).await?;
let path = bt::adapter(&objects)?.clone();
let adapter = bt::proxy(&bus, path.as_str(), bt::ADAPTER).await?;
match args {
    ["status"] | ["status", "--json"] => status(&objects, &path),
    ["devices"] | ["scan"] | ["scan", "--json"] => {
        if args[0] == "scan" {
            adapter.call::<_, _, ()>("StartDiscovery", &()).await?;
            tokio::time::sleep(Duration::from_secs(5)).await;
            let result = bt::objects(&bus).await;
            adapter.call::<_, _, ()>("StopDiscovery", &()).await?;
            objects = result?;
        }
        let devices: Vec<_> = peers(&objects, &path)
            .into_iter()
            .map(|(_, p)| {
                json!({
                    "address": bt::text(p, "Address"), "name": bt::text(p, "Alias"),
                    "connected": bt::flag(p, "Connected"), "paired": bt::flag(p, "Paired")
                })
            })
            .collect();
        Ok(json!(devices))
    }
    [
        "set-power" | "power" | "set-discoverable" | "discoverable" | "pair-mode",
        arg,
    ] => {
        let on = on_off(arg)?;
        match args[0] {
            "set-power" | "power" => {
                if on {
                    timed(5, "rfkill", &["unblock", "bluetooth"])?;
                }
                adapter.set_property("Powered", on).await?;
            }
            "pair-mode" => {
                if on {
                    timed(5, "rfkill", &["unblock", "bluetooth"])?;
                    adapter.set_property("Powered", true).await?;
                    adapter.set_property("Pairable", true).await?;
                }
                adapter.set_property("Discoverable", on).await?;
                if !on {
                    adapter.set_property("Pairable", false).await?;
                }
            }
            _ => adapter.set_property("Discoverable", on).await?,
        }
        status(&bt::objects(&bus).await?, &path)
    }
    [action @ ("pair" | "connect" | "disconnect" | "remove"), _] | [action @ "disconnect"] => {
        let mac = args.get(1).copied();
        if let Some(mac) = mac {
            ensure!(valid_mac(mac), "invalid Bluetooth MAC address");
        }
        let devices: Vec<_> = peers(&objects, &path)
            .into_iter()
            .filter(|(_, p)| mac.is_none_or(|m| m.eq_ignore_ascii_case(bt::text(p, "Address"))))
            .collect();
        ensure!(
            !devices.is_empty() || mac.is_none(),
            "unknown Bluetooth device"
        );
        let mut changed = Vec::new();
        for (device, props) in devices {
            if *action == "remove" {
                adapter.call::<_, _, ()>("RemoveDevice", &(device,)).await?;
            } else {
                let method = match *action {
                    "pair" if !bt::flag(props, "Paired") => "Pair",
                    "connect" if !bt::flag(props, "Connected") => "Connect",
                    "disconnect" if bt::flag(props, "Connected") => "Disconnect",
                    _ => continue,
                };
                bt::proxy(&bus, device.as_str(), bt::DEVICE)
                    .await?
                    .call::<_, _, ()>(method, &())
                    .await?;
            }
            changed.push(bt::text(props, "Address"));
        }
        Ok(json!({"ok": true, *action: changed}))
    }
    _ => bail!(
        "usage: system-server status|scan [--json] | pair|connect|disconnect|remove MAC | set-power|set-discoverable on|off"
    ),
} }

 
