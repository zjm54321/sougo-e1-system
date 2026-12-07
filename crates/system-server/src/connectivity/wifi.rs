use anyhow::{Context, Result, bail};
use serde_json::{Value, json};
use crate::{STATE, atomic, config, on_off, timed};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
 

fn iface() -> &'static str { static IFACE: std::sync::LazyLock<String> = std::sync::LazyLock::new(|| e1_core::find_wifi_iface("E1_WIFI_IFACE").expect("wireless interface not found")); &IFACE }
fn iwd_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::VarLib, "iwd") }

fn iwctl(wait: u32, args: &[&str]) -> Result<String> {
    // iwctl may emit ANSI formatting even with a dumb terminal.
    let text = timed(wait, "iwctl", args)?;
    let mut clean = String::new();
    let mut chars = text.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '\x1b' && chars.next_if_eq(&'[').is_some() {
            for a in chars.by_ref() {
                if ('@'..='~').contains(&a) {
                    break;
                }
            }
        } else {
            clean.push(c);
        }
    }
    Ok(clean)
}

fn profile_map() -> Result<BTreeMap<String, PathBuf>> {
    let mut mapped = BTreeMap::new();
    for (name, path) in config::profiles(Path::new(iwd_path()), false)? {
        if let Ok(ssid) = config::profile_ssid(&name) {
            mapped.insert(ssid, path);
        }
    }
    Ok(mapped)
}

fn field<'a>(s: &'a str, prefix: &str) -> Option<&'a str> {
    s.lines().find_map(|l| l.trim_start().strip_prefix(prefix))
}

fn signal(text: &str) -> Option<i32> {
    field(text, "signal:")?
        .split_whitespace()
        .next()?
        .split('.')
        .next()?
        .parse()
        .ok()
}

fn quality(dbm: i32) -> i32 {
    dbm.saturating_add(100).saturating_mul(2).clamp(0, 100)
}

fn link() -> Result<String> {
    timed(10, "iw", &["dev", iface(), "link"])
}

fn ip_records(args: &[&str]) -> Result<Vec<Value>> {
    let mut argv = vec!["-j"];
    argv.extend_from_slice(args);
    Ok(serde_json::from_str(&timed(10, "ip", &argv)?)?)
}

fn addresses() -> Result<Vec<(String, u64)>> {
    let records = ip_records(&["address", "show", "dev", iface()])?;
    let mut ips: Vec<_> = records
        .iter()
        .filter_map(|dev| dev["addr_info"].as_array())
        .flatten()
        .filter(|value| value["scope"] == "global")
        .filter_map(|value| {
            Some((
                value["local"].as_str()?.to_owned(),
                value["prefixlen"].as_u64()?,
            ))
        })
        .collect();
    ips.sort_by_key(|(addr, _)| addr.contains(':'));
    Ok(ips)
}

fn enabled() -> Result<bool> {
    Ok(iwctl(10, &["device", iface(), "show"])?.lines().any(|line| {
        let parts: Vec<_> = line.split_whitespace().filter(|t| *t != "*").collect();
        parts == ["Powered", "on"]
    }))
}

fn status() -> Result<Value> {
    let mut result = json!({"enabled": enabled()?, "connected": false, "ssid": null, "ip": null, "signal": null});
    if result["enabled"] == true {
        let active = link()?;
        if active.contains("Connected to ") {
            result["connected"] = json!(true);
            result["ssid"] = json!(field(&active, "SSID: "));
            result["signal"] = json!(signal(&active).map(quality));
            result["ip"] = json!(addresses()?.first().map(|(addr, _)| addr));
        }
    }
    Ok(result)
}

fn parse_networks(
    dump: &str,
    table: &str,
    active: Option<&str>,
    saved: &BTreeMap<String, PathBuf>,
) -> Value {
    let mut networks = BTreeMap::new();
    for bss in dump.split("\nBSS ").flat_map(|chunk| {
        chunk
            .split_once("BSS ")
            .map_or(Some(chunk), |(_, rest)| Some(rest))
    }) {
        let Some(ssid) = field(bss, "SSID: ").filter(|s| !s.is_empty()) else {
            continue;
        };
        let strength = signal(bss).map_or(0, quality);
        let security = if bss.contains("RSN:") {
            "WPA2"
        } else if bss.contains("WPA:") {
            "WPA1"
        } else if bss.contains("Privacy") {
            "WEP"
        } else {
            "open"
        };
        if networks
            .get(ssid)
            .is_none_or(|current: &Value| current["signal"].as_i64().unwrap_or(0) < strength.into())
        {
            networks.insert(
                ssid.to_owned(),
                json!({"ssid": ssid, "signal": strength, "security": security,
                "active": Some(ssid) == active, "saved": saved.contains_key(ssid)}),
            );
        }
    }
    for row in table.lines() {
        let mut tail = row.trim().rsplitn(2, ' ');
        let Some(stars) = tail
            .next()
            .filter(|s| !s.is_empty() && s.bytes().all(|b| b == b'*'))
        else {
            continue;
        };
        let Some(remainder) = tail.next().map(str::trim_end) else {
            continue;
        };
        let Some((ssid, sec)) = remainder.rsplit_once(' ') else {
            continue;
        };
        let ssid = ssid
            .trim()
            .strip_prefix("> ")
            .unwrap_or(ssid.trim())
            .trim_start();
        let security = match sec {
            "psk" => "WPA2",
            "open" => "open",
            "8021x" => "802.1X",
            "wep" => "WEP",
            _ => continue,
        };
        if !ssid.is_empty() {
            networks.entry(ssid.to_owned()).or_insert_with(|| {
                json!({"ssid": ssid,
                "signal": (stars.len() * 25).min(100), "security": security,
                "active": Some(ssid) == active, "saved": saved.contains_key(ssid)})
            });
        }
    }
    let mut entries: Vec<_> = networks.into_values().collect();
    entries.sort_by_key(|r| {
        (
            r["active"] != true,
            -r["signal"].as_i64().unwrap_or(0),
            r["ssid"].as_str().unwrap_or_default().to_lowercase(),
        )
    });
    json!(entries)
}

fn scan() -> Result<Value> {
    iwctl(20, &["station", iface(), "scan"])?;
    let active = link()?;
    let table = iwctl(10, &["station", iface(), "get-networks"]);
    let dump = timed(10, "iw", &["dev", iface(), "scan", "dump"]);
    if table.is_err() && dump.is_err() {
        bail!("iwd and kernel scan result reads failed");
    }
    Ok(parse_networks(
        &dump.unwrap_or_default(),
        &table.unwrap_or_default(),
        field(&active, "SSID: "),
        &profile_map()?,
    ))
}

fn set_power(on: bool) -> Result<Value> {
    atomic(
        &Path::new(STATE()).join("wifi_enabled"),
        0o644,
        if on { b"1\n" } else { b"0\n" },
    )?;
    if on {
        timed(5, "rfkill", &["unblock", "wifi"])?;
    }
    iwctl(
        10,
        &[
            "device",
            iface(),
            "set-property",
            "Powered",
            if on { "on" } else { "off" },
        ],
    )?;
    if !on {
        timed(5, "rfkill", &["block", "wifi"])?;
    }
    Ok(json!({"ok": true, "enabled": enabled()?}))
}

fn mac_mode(ssid: &str, mode: &str) -> Result<Value> {
    let path = profile_map()?
        .remove(ssid)
        .context("no saved profile for SSID")?;
    let mut ini = config::parse_ini(&std::fs::read_to_string(&path)?)?;
    let settings = ini.entry("Settings".to_owned()).or_default();
    let value = match mode {
        "random" => {
            settings.remove("AddressOverride");
            settings.insert("AlwaysRandomizeAddress".into(), "true".into());
            "random"
        }
        "fixed" | "permanent" => {
            let links = ip_records(&["link", "show", "dev", iface()])?;
            let device = links.first().context("no interface details")?;
            let mac = device["permaddr"]
                .as_str()
                .or(device["address"].as_str())
                .context("missing device MAC")?;
            settings.insert("AddressOverride".into(), mac.into());
            settings.insert("AlwaysRandomizeAddress".into(), "false".into());
            "permanent"
        }
        _ => bail!("expected fixed or random"),
    };
    config::write_iwd(&path, &config::ini_text(&ini))?;
    if field(&link()?, "SSID: ") == Some(ssid) {
        iwctl(15, &["station", iface(), "disconnect"])?;
        iwctl(35, &["station", iface(), "connect", ssid])?;
    }
    Ok(json!({"ok": true, "ssid": ssid, "mac_mode": value, "cloned-mac-address": value}))
}

fn details(requested: Option<&str>) -> Result<Value> {
    let live = link()?;
    let mut result = status()?;
    let ssid = requested.or_else(|| field(&live, "SSID: "));
    let active = ssid.is_some() && ssid == field(&live, "SSID: ");
    result["ssid"] = json!(ssid);
    if !active {
        result["connected"] = json!(false);
        result["ip"] = Value::Null;
        result["signal"] = Value::Null;
    }
    let mut mode = "permanent";
    let mut security = None;
    if let Some(ssid) = ssid
        && let Some(profile) = profile_map()?.remove(ssid)
    {
        let ini = config::parse_ini(&std::fs::read_to_string(&profile)?)?;
        if ini
            .get("Settings")
            .and_then(|s| s.get("AlwaysRandomizeAddress"))
            .is_some_and(|s| s == "true")
        {
            mode = "random";
        }
        security = Some(if profile.extension().is_some_and(|ext| ext == "open") {
            "open"
        } else {
            "WPA2"
        });
        result["profile_uuid"] = json!(profile.file_name().and_then(|s| s.to_str()));
    }
    result["mac_mode"] = json!(mode);
    result["cloned-mac-address"] = json!(mode);
    result["security"] = json!(security);
    result["signal_dbm"] = json!(active.then(|| signal(&live)).flatten());
    result["frequency_mhz"] = json!(
        active
            .then(|| field(&live, "freq: ").and_then(|s| s.trim().parse::<u32>().ok()))
            .flatten()
    );
    result["ipv4"] = json!([]);
    result["gateway"] = Value::Null;
    result["dns"] = json!([]);
    result["mac"] = Value::Null;
    if active {
        result["ipv4"] = json!(
            addresses()?
                .into_iter()
                .filter(|(a, _)| !a.contains(':'))
                .map(|(a, prefix)| format!("{a}/{prefix}"))
                .collect::<Vec<_>>()
        );
        result["gateway"] = ip_records(&["route", "show", "default", "dev", iface()])?
            .into_iter()
            .find_map(|v| v.get("gateway").cloned())
            .unwrap_or_default();
        result["mac"] = ip_records(&["link", "show", "dev", iface()])?
            .first()
            .and_then(|v| v.get("address").cloned())
            .unwrap_or_default();
        let resolv = std::fs::read_to_string(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Etc, "resolv.conf"))?;
        result["dns"] = json!(
            resolv
                .lines()
                .filter_map(|l| l.strip_prefix("nameserver "))
                .filter_map(|l| l.split_whitespace().next())
                .collect::<Vec<_>>()
        );
    }
    Ok(result)
}

pub fn run(args: &[&str]) -> Result<Value> { match args {
    ["status"] | ["status", "--json"] => status(),
    ["scan"] | ["scan", "--json"] => scan(),
    ["details"] => details(None),
    ["details", ssid] => details(Some(ssid)),
    ["connect", ssid] | ["connect", ssid, _] => {
        let name = config::profile_name(ssid)?;
        let credentials = args
            .get(2)
            .map(|psk| config::credentials(psk))
            .transpose()?;
        config::sync()?;
        if let Some(content) = credentials {
            config::write_iwd(&Path::new(iwd_path()).join(name), &content)?;
        }
        iwctl(35, &["station", iface(), "connect", ssid])?;
        Ok(
            json!({"ok": true, "message": "Connected", "ip": addresses()?.first().map(|(ip, _)| ip)}),
        )
    }
    ["disconnect"] => {
        iwctl(15, &["station", iface(), "disconnect"])?;
        Ok(json!({"ok": true}))
    }
    ["forget", ssid] => {
        let profile = profile_map()?
            .remove(*ssid)
            .context("no saved profile for SSID")?;
        iwctl(15, &["known-networks", ssid, "forget"])?;
        crate::remove(profile)?;
        config::sync()?;
        Ok(json!({"ok": true}))
    }
    ["enable"] => set_power(true),
    ["disable"] => set_power(false),
    ["set-power" | "toggle", value] => set_power(on_off(value)?),
    ["set-mac", value] => {
        let live = link()?;
        mac_mode(
            field(&live, "SSID: ").context("set-mac requires a connected network")?,
            value,
        )
    }
    ["mac-mode", ssid, value] => mac_mode(ssid, value),
    ["sync-config"] => {
        config::sync()?;
        Ok(json!({"ok": true}))
    }
    ["migrate-iwd"] => Ok(json!({"ok": true, "migrated": config::migrate_iwd()?})),
    _ => bail!(
        "usage: system-server status|scan [--json] | connect SSID [PSK] | disconnect | forget SSID | set-power on|off | set-mac fixed|random | sync-config"
    ),
} }

 

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scans_keep_the_strongest_bss_and_fill_from_iwd() {
        let scan = parse_networks(
            "BSS aa\n\tSSID: Cafe space\n signal: -91.0\nBSS bb\n SSID: Cafe space\n signal: -50.0\n RSN:",
            " > Home                 psk      ***",
            Some("Cafe space"),
            &BTreeMap::new(),
        );
        assert_eq!(
            scan[0],
            json!({"ssid": "Cafe space", "signal": 100, "security": "WPA2", "active": true, "saved": false})
        );
        assert_eq!(scan[1]["signal"], 75);
    }
}
