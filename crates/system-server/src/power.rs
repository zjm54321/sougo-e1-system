use anyhow::{Result, ensure};
use e1_core::ipc::PowerAction;
use std::{fs, io::{self, Write}, os::fd::{AsRawFd, FromRawFd, OwnedFd}, path::Path, time::Duration};
static WATCHDOG: std::sync::Mutex<Option<fs::File>> = std::sync::Mutex::new(None);
fn watchdog_start() -> Result<()> {
    let mut file = fs::OpenOptions::new().write(true).open("/dev/watchdog")?;
    let mut timeout = 60i32;
    e1_core::linux::cvt(unsafe { libc::ioctl(file.as_raw_fd(), 0xc0045706 as libc::Ioctl, &mut timeout) })?;
    file.write_all(b"K")?;
    *WATCHDOG.lock().map_err(|_| anyhow::anyhow!("watchdog state poisoned"))? = Some(file);
    Ok(())
}
pub fn watchdog_stop() -> Result<()> {
    if let Some(mut file) = WATCHDOG.lock().map_err(|_| anyhow::anyhow!("watchdog state poisoned"))?.take() { file.write_all(b"V")?; }
    Ok(())
}
fn watchdog_kick() -> Result<()> {
    if let Some(file) = WATCHDOG.lock().map_err(|_| anyhow::anyhow!("watchdog state poisoned"))?.as_mut() { file.write_all(b"K")?; }
    Ok(())
}
pub fn battery() -> serde_json::Value {
    let capacity = fs::read_to_string("/sys/class/power_supply/battery/capacity").ok().and_then(|s| s.trim().parse::<u8>().ok());
    let charging = fs::read_to_string("/sys/class/power_supply/battery/status").is_ok_and(|s| matches!(s.trim(), "Charging" | "Full"));
    serde_json::json!({ "capacity": capacity, "charging": charging })
}
pub fn backlight(percent: u8) -> Result<()> {
    ensure!(percent <= 100, "backlight must be 0..100");
    let class = e1_core::Board::load()?.display.backlight_class;
    let path = fs::read_dir(class)?.next().transpose()?.ok_or_else(|| anyhow::anyhow!("PWM backlight not found"))?.path();
    let max = fs::read_to_string(path.join("max_brightness"))?.trim().parse::<u32>()?;
    fs::write(path.join("brightness"), (max * u32::from(percent) / 100).to_string())?;
    Ok(())
}
pub fn led(name: &str, pattern: &str) -> Result<()> {
    ensure!(matches!(name, "red" | "green" | "blue" | "key_led"), "unknown LED");
    ensure!(!pattern.is_empty() && pattern.split_whitespace().all(|value| value.parse::<u32>().is_ok()), "invalid LED hardware pattern");
    let path = Path::new("/sys/class/leds").join(name);
    fs::write(path.join("trigger"), "pattern")?;
    fs::write(path.join("repeat"), "-1")?;
    fs::write(path.join("pattern"), pattern)?;
    Ok(())
}
pub fn haptic(milliseconds: u16) -> Result<()> {
    ensure!(milliseconds <= 2000, "haptic pulse exceeds 2 seconds");
    let path = fs::read_dir("/sys/class/leds")?.filter_map(Result::ok).find(|entry| entry.file_name().to_string_lossy().contains("vibr")).ok_or_else(|| anyhow::anyhow!("ERM haptic not found"))?.path();
    fs::write(path.join("brightness"), "255")?;
    std::thread::sleep(Duration::from_millis(u64::from(milliseconds)));
    fs::write(path.join("brightness"), "0")?;
    Ok(())
}
pub fn action(action: PowerAction) -> Result<()> {
    match action {
        PowerAction::Sleep => {
            ensure!(!Path::new(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "inhibit-suspend")).exists(), "suspend inhibited by USB ADB");
            watchdog_stop()?;
            backlight(0)?;
            fs::write("/sys/power/state", "mem")?;
            watchdog_start()?;
            backlight(100)
        }
        PowerAction::Wake => backlight(100),
        mode => {
            watchdog_stop()?;
            crate::power_mode::run(&[match mode {
            PowerAction::Normal => "normal", PowerAction::Minimal => "minimal",
            PowerAction::Loader => "loader",
            PowerAction::Reboot => "reboot", PowerAction::Poweroff => "poweroff",
            _ => unreachable!(),
        }.into()])
        }
    }
}
pub fn watch() -> Result<()> {
    watchdog_start()?;
    // SAFETY: socket returns one new descriptor, owned once on success.
    let fd = unsafe { libc::socket(libc::AF_NETLINK, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, libc::NETLINK_KOBJECT_UEVENT) };
    if fd < 0 { return Err(io::Error::last_os_error().into()); }
    let fd = unsafe { OwnedFd::from_raw_fd(fd) };
    let mut address: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
    address.nl_family = libc::AF_NETLINK as u16;
    address.nl_groups = 1;
    e1_core::linux::cvt(unsafe { libc::bind(fd.as_raw_fd(), (&address as *const libc::sockaddr_nl).cast(), size_of::<libc::sockaddr_nl>() as libc::socklen_t) })?;
    let mut bytes = [0u8; 8192];
    loop {
        watchdog_kick()?;
        let mut poll = libc::pollfd { fd: fd.as_raw_fd(), events: libc::POLLIN, revents: 0 };
        let ready = unsafe { libc::poll(&mut poll, 1, 10_000) };
        if ready == 0 { continue; }
        if ready < 0 { return Err(io::Error::last_os_error().into()); }
        let count = unsafe { libc::recv(fd.as_raw_fd(), bytes.as_mut_ptr().cast(), bytes.len(), 0) };
        if count < 0 { return Err(io::Error::last_os_error().into()); }
        if bytes[..count as usize].split(|byte| *byte == 0).any(|value| value == b"SUBSYSTEM=power_supply") {
            let value = battery();
            crate::emit(e1_core::SystemEvent::Battery { capacity: value["capacity"].as_u64().map(|n| n as u8), charging: value["charging"].as_bool().unwrap_or(false) });
        }
    }
}
