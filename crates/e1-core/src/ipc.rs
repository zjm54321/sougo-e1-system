//! One JSON value per line. Events and replies share the response envelope.
use serde::{Deserialize, Serialize};
use serde_json::Value;

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum IpcRequest {
    Status,
    Subscribe,
    Recorder { action: RecorderAction },
    Usb { mode: Option<UsbMode>, adb: Option<bool> },
    Wifi { action: String, args: Vec<String> },
    Bluetooth { action: String, args: Vec<String> },
    PairingReply { mac: String, accept: bool },
    Remote { event: RemoteEvent },
    Power { action: PowerAction },
    Backlight { percent: u8 },
    Volume { percent: u8 },
    Playback { action: String, session: Option<String> },
    Led { name: String, pattern: String },
    Haptic { milliseconds: u16 },
    Ota { action: String },
}
#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum RecorderAction { Start, Pause, Mark, Stop }
#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum UsbMode { Charge, Mtp, Audio }
#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum PowerAction { Sleep, Wake, Normal, Minimal, Loader, Reboot, Poweroff }
#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum RemoteEvent {
    Key { code: u16, pressed: bool },
    Mouse { dx: i16, dy: i16, buttons: u8, #[serde(default)] wheel: i8 },
    Active { enabled: bool },
}
#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum IpcResponse {
    Ok { data: Value },
    Error { message: String },
    Event { event: SystemEvent },
}
#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum SystemEvent {
    Recorder { status: Value },
    Battery { capacity: Option<u8>, charging: bool },
    Usb { status: Value },
    Passkey { mac: String, name: String, passkey: String, display: bool, entered: u16 },
    OtaProgress { percent: i32, message: String },
    Remote { active: bool },
    Fault { module: String, message: String },
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn newline_json_round_trip_preserves_typed_event() {
        let response = IpcResponse::Event { event: SystemEvent::Passkey {
            mac: "02:00:00:00:00:01".into(), name: "host".into(), passkey: "000123".into(),
            display: false, entered: 0,
        }};
        let text = serde_json::to_string(&response).unwrap() + "\n";
        let parsed: IpcResponse = serde_json::from_str(text.trim_end()).unwrap();
        assert!(matches!(parsed, IpcResponse::Event { event: SystemEvent::Passkey { passkey, .. }} if passkey == "000123"));
    }
}
