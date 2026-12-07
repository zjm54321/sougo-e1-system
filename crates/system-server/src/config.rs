use anyhow::{Context, Result, bail, ensure};
use base64::Engine;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, OpenOptions};
use std::io::{self, Read};
use std::os::unix::fs::{OpenOptionsExt, PermissionsExt, chown};
use std::path::{Path, PathBuf};

use crate::{STATE, atomic, lock, optional_text, remove};

pub fn profile_name(ssid: &str) -> Result<String> {
    ensure!(
        (1..=32).contains(&ssid.len()) && !ssid.as_bytes().contains(&0),
        "SSID must contain 1..32 non-NUL UTF-8 bytes"
    );
    Ok(
        if ssid
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || b" _-".contains(&c))
        {
            format!("{ssid}.psk")
        } else {
            format!("={}.psk", hex::encode(ssid))
        },
    )
}

pub fn profile_ssid(filename: &str) -> Result<String> {
    let (stem, suffix) = filename
        .rsplit_once('.')
        .context("missing iwd profile extension")?;
    ensure!(
        matches!(suffix, "psk" | "open" | "8021x"),
        "unsupported profile type"
    );
    let ssid = if let Some(hex) = stem.strip_prefix('=') {
        String::from_utf8(hex::decode(hex)?)?
    } else {
        ensure!(
            stem.bytes()
                .all(|c| c.is_ascii_alphanumeric() || b" _-".contains(&c)),
            "iwd requires this SSID to be hex-encoded"
        );
        stem.to_owned()
    };
    profile_name(&ssid)?;
    Ok(ssid)
}

fn is_hex_key(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|c| c.is_ascii_hexdigit())
}
fn valid_pass(s: &str) -> bool {
    (8..=63).contains(&s.len()) && s.bytes().all(|c| (32..=126).contains(&c))
}

pub fn credentials(password: &str) -> Result<String> {
    let entry = if is_hex_key(password) {
        format!("PreSharedKey={password}")
    } else {
        ensure!(
            valid_pass(password),
            "WPA passphrase must contain 8..63 printable ASCII bytes"
        );
        let escaped = password.replace('\\', "\\\\");
        let escaped = match escaped.strip_prefix(' ') {
            Some(rest) => format!("\\s{rest}"),
            None => escaped,
        };
        format!("Passphrase={escaped}")
    };
    Ok(format!(
        "[Security]\n{entry}\n[Settings]\nAutoConnect=true\n"
    ))
}

pub type Ini = BTreeMap<String, BTreeMap<String, String>>;

pub fn parse_ini(text: &str) -> Result<Ini> {
    ensure!(!text.contains('\0'), "NUL in profile");
    let mut sections = Ini::new();
    let mut section = None;
    for line in text.lines() {
        let l = line.trim_start();
        if l.trim().is_empty() || l.starts_with(['#', ';']) {
            continue;
        }
        if let Some(name) = l
            .trim_end()
            .strip_prefix('[')
            .and_then(|n| n.strip_suffix(']'))
        {
            ensure!(
                !name.is_empty() && !sections.contains_key(name),
                "invalid/duplicate INI section"
            );
            sections.insert(name.to_owned(), BTreeMap::new());
            section = Some(name);
        } else {
            let (key, value) = l.split_once('=').context("expected key=value")?;
            let key = key.trim();
            ensure!(!key.is_empty(), "empty INI key");
            let target = sections
                .get_mut(section.context("missing INI section")?)
                .context("unknown INI section")?;
            ensure!(
                target.insert(key.to_owned(), value.to_owned()).is_none(),
                "duplicate INI key"
            );
        }
    }
    ensure!(!sections.is_empty(), "missing INI section");
    Ok(sections)
}

pub fn ini_text(ini: &Ini) -> String {
    let mut text = String::new();
    for (section, options) in ini {
        text.push_str(&format!("[{section}]\n"));
        for (key, value) in options {
            text.push_str(&format!("{key}={value}\n"));
        }
    }
    text
}

fn valid_profile(name: &str, text: &str) -> Result<()> {
    profile_ssid(name)?;
    let ini = parse_ini(text)?;
    if !name.ends_with(".psk") {
        return Ok(());
    }
    let sec = ini.get("Security").context("missing [Security]")?;
    ensure!(
        sec.contains_key("Passphrase") || sec.contains_key("PreSharedKey"),
        "missing WPA credentials"
    );
    if let Some(encoded) = sec.get("Passphrase") {
        let mut decoded = String::new();
        let mut chars = encoded.chars();
        while let Some(c) = chars.next() {
            decoded.push(if c == '\\' {
                match chars.next() {
                    Some('\\') => '\\',
                    Some('s') => ' ',
                    _ => bail!("invalid WPA passphrase escape"),
                }
            } else {
                c
            });
        }
        ensure!(valid_pass(&decoded), "invalid WPA passphrase");
    }
    if let Some(key) = sec.get("PreSharedKey") {
        ensure!(is_hex_key(key), "invalid WPA PSK");
    }
    Ok(())
}

fn valid_keys(text: &str) -> Result<()> {
    ensure!(!text.contains('\0'), "NUL in authorized_keys");
    for line in text
        .lines()
        .map(str::trim)
        .filter(|l| !l.is_empty() && !l.starts_with('#'))
    {
        let mut fields = line.split_ascii_whitespace();
        let kind = fields
            .find(|p| p.starts_with("ssh-") || p.starts_with("ecdsa-") || p.starts_with("sk-"))
            .context("expected an OpenSSH public key")?;
        let data = fields.next().context("missing OpenSSH key payload")?;
        ensure!(kind == "ssh-ed25519", "SSH requires an ed25519 public key");
        let blob = base64::engine::general_purpose::STANDARD.decode(data)?;
        let bytes = kind.as_bytes();
        ensure!(
            blob.len() > 4 + bytes.len()
                && blob[..4] == (bytes.len() as u32).to_be_bytes()
                && blob[4..4 + bytes.len()] == *bytes,
            "OpenSSH key type does not match payload"
        );
    }
    Ok(())
}

pub fn profiles(root: &Path, only_exportable: bool) -> Result<BTreeMap<String, PathBuf>> {
    let mut out = BTreeMap::new();
    let entries = match fs::read_dir(root) {
        Ok(entries) => entries,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(out),
        Err(error) => return Err(error.into()),
    };
    for entry in entries {
        let entry = entry?;
        let name = entry.file_name();
        let Some(name) = name.to_str() else {
            continue;
        };
        if name.starts_with('.')
            || !(name.ends_with(".psk")
                || name.ends_with(".open")
                || (!only_exportable && name.ends_with(".8021x")))
        {
            continue;
        }
        out.insert(name.to_owned(), entry.path());
    }
    Ok(out)
}

fn read_regular(path: &Path) -> Result<Option<Vec<u8>>> {
    let f = match OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(path)
    {
        Ok(file) => file,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(e).with_context(|| path.display().to_string()),
    };
    let limit = 128 * 1024;
    let metadata = f.metadata()?;
    ensure!(
        metadata.is_file() && metadata.len() <= limit,
        "invalid configuration file: {}",
        path.display()
    );
    let mut bytes = Vec::new();
    f.take(limit + 1).read_to_end(&mut bytes)?;
    ensure!(
        bytes.len() as u64 <= limit,
        "configuration too large: {}",
        path.display()
    );
    Ok(Some(bytes))
}

fn own(path: &Path, uid: u32) -> Result<()> {
    // Device provisioning uses fixed root and e1 IDs; unprivileged tests keep their own ID.
    if unsafe { libc::geteuid() } == 0 {
        chown(path, Some(uid), Some(uid))?;
    }
    Ok(())
}

pub fn dir(path: &Path, mode: u32, uid: u32) -> Result<()> {
    fs::create_dir_all(path)?;
    ensure!(
        fs::symlink_metadata(path)?.is_dir(),
        "not a real directory: {}",
        path.display()
    );
    fs::set_permissions(path, fs::Permissions::from_mode(mode))?;
    own(path, uid)
}

fn install(path: &Path, bytes: &[u8], uid: u32) -> Result<()> {
    if read_regular(path)?.as_deref() != Some(bytes) {
        atomic(path, 0o600, bytes)?;
    }
    let f = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(path)?;
    f.set_permissions(fs::Permissions::from_mode(0o600))?;
    if unsafe { libc::geteuid() } == 0 {
        std::os::unix::fs::fchown(&f, Some(uid), Some(uid))?;
    }
    Ok(())
}

type Hashes = BTreeMap<String, String>;
type Manifest = BTreeMap<String, Hashes>;
fn digest(value: Option<&Vec<u8>>) -> Option<String> {
    value.map(|data| hex::encode(Sha256::digest(data)))
}

fn reconcile(private: &Path, public: &Path, previous: &Hashes, wifi: bool) -> Result<Hashes> {
    let files = if wifi {
        profiles(private, true)?
            .into_keys()
            .chain(profiles(public, true)?.into_keys())
            .chain(previous.keys().cloned())
            .collect::<BTreeSet<_>>()
    } else {
        BTreeSet::from(["authorized_keys".into()])
    };
    let mut result = Hashes::new();
    for name in files {
        if wifi {
            profile_ssid(&name)?;
        }
        let local = private.join(&name);
        let exported = public.join(&name);
        let (left, right) = (read_regular(&local)?, read_regular(&exported)?);
        let selected = if digest(right.as_ref()).as_ref() != previous.get(&name) {
            right
        } else {
            left
        };
        if let Some(bytes) = selected {
            let valid = std::str::from_utf8(&bytes)
                .context("invalid UTF-8")
                .and_then(|text| {
                    if wifi {
                        valid_profile(&name, text)
                    } else {
                        valid_keys(text)
                    }
                });
            if let Err(error) = valid {
                eprintln!("config rejected {name}: {error}");
                if let Some(old) = previous.get(&name) {
                    result.insert(name, old.clone());
                }
                continue;
            }
            install(&local, &bytes, 0)?;
            install(&exported, &bytes, 1000)?;
            result.insert(name, hex::encode(Sha256::digest(&bytes)));
        } else {
            remove(local)?;
            remove(exported)?;
        }
    }
    Ok(result)
}

pub fn sync() -> Result<()> {
    let state = Path::new(STATE());
    let public = state.join("config");
    let private_wifi = Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::VarLib, "iwd"));
    let private_ssh = state.join("system/ssh");
    let _lock = lock(&state.join(".mtp-sync.lock"), false)?;
    if !public.exists() && state.join("mtp-config").is_dir() {
        fs::rename(state.join("mtp-config"), &public)?;
    }
    dir(&public, 0o755, 0)?;
    dir(&public.join("wifi"), 0o700, 1000)?;
    dir(&public.join("ssh"), 0o700, 1000)?;
    let keys = public.join("ssh");
    if read_regular(&keys.join("authorized_keys"))?.is_none_or(|bytes| bytes.iter().all(u8::is_ascii_whitespace)) {
        for file in ["id_ed25519", "id_ed25519.pub"] {
            let path = keys.join(file);
            read_regular(&path)?;
            remove(path)?;
        }
        crate::cmd("ssh-keygen", &["-q", "-t", "ed25519", "-N", "", "-f",
            keys.join("id_ed25519").to_str().context("invalid SSH key path")?])?;
        let generated = read_regular(&keys.join("id_ed25519.pub"))?.context("generated public key missing")?;
        install(&keys.join("id_ed25519"), &read_regular(&keys.join("id_ed25519"))?.context("generated private key missing")?, 1000)?;
        install(&keys.join("id_ed25519.pub"), &generated, 1000)?;
        install(&keys.join("authorized_keys"), &generated, 1000)?;
    }
    dir(private_wifi, 0o700, 0)?;
    fs::create_dir_all(&private_ssh)?;
    let manifest = state.join(".mtp-sync.json");
    let previous: Manifest = optional_text(&manifest)?
        .map(|s| serde_json::from_str(&s))
        .transpose()?
        .unwrap_or_default();
    let empty = Hashes::new();
    let mut current = Manifest::new();
    current.insert(
        "wifi".into(),
        reconcile(
            private_wifi,
            &public.join("wifi"),
            previous.get("wifi").unwrap_or(&empty),
            true,
        )?,
    );
    let ssh = reconcile(
        &private_ssh,
        &public.join("ssh"),
        previous.get("ssh").unwrap_or(&empty),
        false,
    )?;
    let content = read_regular(&private_ssh.join("authorized_keys"))?.unwrap_or_default();
    let home = PathBuf::from(format!("/home/{}/.ssh", e1_core::Board::load()?.user));
    dir(&home, 0o700, 1000)?;
    install(&home.join("authorized_keys"), &content, 1000)?;
    current.insert("ssh".into(), ssh);
    let updated = serde_json::to_vec(&current)?;
    if read_regular(&manifest)?.as_deref() != Some(updated.as_slice()) {
        atomic(&manifest, 0o600, &updated)?;
    }
    let instructions = public.join("README.txt");
    if !instructions.exists() {
        atomic(&instructions, 0o644, b"Recordings and Config are read/write.\n\
            Wi-Fi: wifi/MyWiFi.psk with [Security] and Passphrase= (8..63 printable ASCII bytes), or PreSharedKey= (64 hex digits).\n\
            For non-ASCII or punctuation in SSIDs use = followed by hex UTF-8 in the filename.\n\
            SSH: ssh/authorized_keys accepts ed25519 public keys. An initial client id_ed25519 is generated here; copy it securely to your client, then replace authorized_keys with your own public key.\n")?;
    }
    Ok(())
}

pub fn write_iwd(path: &Path, content: &str) -> Result<()> {
    let name = path
        .file_name()
        .and_then(|n| n.to_str())
        .context("invalid iwd filename")?;
    valid_profile(name, content)?;
    install(path, content.as_bytes(), 0)
}

fn unescape_nm(input: &str) -> Result<String> {
    let mut chars = input.chars();
    let mut output = String::new();
    while let Some(c) = chars.next() {
        output.push(if c != '\\' {
            c
        } else {
            match chars.next() {
                Some('s') => ' ',
                Some('n') => '\n',
                Some('r') => '\r',
                Some('t') => '\t',
                Some('\\') => '\\',
                Some(';') => ';',
                _ => bail!("invalid NetworkManager keyfile escape"),
            }
        });
    }
    Ok(output)
}

fn migrate_profile(bytes: &[u8]) -> Result<Option<(String, String)>> {
    let ini = parse_ini(std::str::from_utf8(bytes)?)?;
    let Some(ssid) = ini
        .get("wifi")
        .or_else(|| ini.get("802-11-wireless"))
        .and_then(|s| s.get("ssid"))
    else {
        return Ok(None);
    };
    let Some(psk) = ini
        .get("wifi-security")
        .or_else(|| ini.get("802-11-wireless-security"))
        .and_then(|s| s.get("psk"))
    else {
        return Ok(None);
    };
    let ssid = if let Some(values) = ssid.strip_suffix(';')
        && values
            .split(';')
            .all(|word| (1..=3).contains(&word.len()) && word.bytes().all(|b| b.is_ascii_digit()))
    {
        String::from_utf8(
            values
                .split(';')
                .map(str::parse::<u8>)
                .collect::<std::result::Result<Vec<_>, _>>()?,
        )?
    } else {
        unescape_nm(ssid)?
    };
    Ok(Some((
        profile_name(&ssid)?,
        credentials(&unescape_nm(psk)?)?,
    )))
}

pub fn migrate_iwd() -> Result<usize> {
    let root = Path::new(STATE());
    let _guard = lock(&root.join(".mtp-sync.lock"), false)?;
    let done = root.join(".iwd-nm-migration");
    if done.exists() {
        return Ok(0);
    }
    let dest = Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::VarLib, "iwd"));
    dir(dest, 0o700, 0)?;
    let mut count = 0;
    for source in [
        "/data/nm-connections",
        "/data/etc/NetworkManager/system-connections",
    ] {
        let entries = match fs::read_dir(source) {
            Ok(entries) => entries,
            Err(error) if error.kind() == io::ErrorKind::NotFound => continue,
            Err(error) => return Err(error.into()),
        };
        let mut paths = entries
            .map(|entry| entry.map(|p| p.path()))
            .collect::<io::Result<Vec<_>>>()?;
        paths.sort();
        for path in paths {
            if path.extension().is_none_or(|ext| ext != "nmconnection") {
                continue;
            }
            let Some(bytes) = read_regular(&path)? else {
                continue;
            };
            let (name, content) = match migrate_profile(&bytes) {
                Ok(Some(profile)) => profile,
                Ok(None) => continue,
                Err(error) => {
                    eprintln!(
                        "skipping invalid NetworkManager profile {}: {error}",
                        path.display()
                    );
                    continue;
                }
            };
            use std::io::Write;
            let mut temp = tempfile::NamedTempFile::new_in(dest)?;
            temp.write_all(content.as_bytes())?;
            temp.as_file().sync_all()?;
            match temp.persist_noclobber(dest.join(name)) {
                Ok(_) => {
                    count += 1;
                }
                Err(error) if error.error.kind() == io::ErrorKind::AlreadyExists => (),
                Err(error) => return Err(error.into()),
            }
        }
    }
    fs::File::open(dest)?.sync_all()?;
    atomic(&done, 0o600, b"1\n")?;
    Ok(count)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn iwd_filename_round_trips_unicode_and_slashes() {
        assert_eq!(
            profile_ssid(&profile_name("录/a").unwrap()).unwrap(),
            "录/a"
        );
        assert!(profile_ssid("../a.psk").is_err());
    }

    #[test]
    fn rejects_injected_and_duplicate_credentials() {
        assert!(credentials("abcdefgh\n[Settings]").is_err());
        assert!(
            valid_profile(
                "network.psk",
                "[Security]\nPassphrase=12345678\nPassphrase=12345678"
            )
            .is_err()
        );
        let content = credentials(" 12\\5678 ").unwrap();
        assert!(valid_profile("network.psk", &content).is_ok());
    }

    #[test]
    fn ssh_requires_a_public_key_with_matching_binary_type() {
        let mut key = b"\0\0\0\x0bssh-ed25519\0\0\0 ".to_vec();
        key.extend([42; 32]);
        let key = base64::engine::general_purpose::STANDARD.encode(key);
        assert!(valid_keys(&format!("# office\nrestrict ssh-ed25519 {key} test\n")).is_ok());
        assert!(valid_keys(&format!("ssh-rsa {key}")).is_err());
        assert!(valid_keys("-----BEGIN OPENSSH PRIVATE KEY-----").is_err());
    }

    #[test]
    fn bidirectional_edit_and_delete_with_export_conflict_precedence() {
        let tmp = tempfile::tempdir().unwrap();
        let (private, public) = (tmp.path().join("private"), tmp.path().join("public"));
        for d in [&private, &public] {
            fs::create_dir(d).unwrap();
        }
        let (l, r) = (private.join("test.psk"), public.join("test.psk"));
        fs::write(&l, credentials("original1").unwrap()).unwrap();
        let first = reconcile(&private, &public, &Hashes::new(), true).unwrap();
        fs::write(&l, credentials("changed1").unwrap()).unwrap();
        fs::write(&r, credentials("changed2").unwrap()).unwrap();
        let second = reconcile(&private, &public, &first, true).unwrap();
        assert_eq!(
            fs::read_to_string(&l).unwrap(),
            credentials("changed2").unwrap()
        );
        fs::remove_file(&r).unwrap();
        assert!(
            reconcile(&private, &public, &second, true)
                .unwrap()
                .is_empty()
        );
        assert!(!l.exists());
    }

    #[test]
    fn network_manager_migration_decodes_decimal_ssid_and_password_escapes() {
        let (filename, ini) =
            migrate_profile(b"[wifi]\nssid=97;47;98;\n[wifi-security]\npsk=abc\\s12345\n")
                .unwrap()
                .unwrap();
        assert_eq!(profile_ssid(&filename).unwrap(), "a/b");
        assert!(ini.contains("Passphrase=abc 12345"));
    }
}
