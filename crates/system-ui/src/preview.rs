//! Fixtures for explicit `--preview` and `--render-dir` modes only.

use slint::{ModelRc, VecModel};
use crate::{E1ShellWindow, NotificationItem, SessionRow};

/// Populate the approved gallery without introducing runtime placeholder data.
pub fn apply_preview_fixtures(ui: &E1ShellWindow) {
    ui.set_battery_pct(86);
    ui.set_doa_angle_deg(42.0);
    ui.set_volume_pct(68);
    ui.set_minimal_rec_state(1);
    ui.set_wifi_ssid("Studio-5G".into());
    ui.set_saved_wifi_ssid("Office-Guest".into());
    ui.set_wifi_enabled(true);
    ui.set_bt_enabled(true);
    ui.set_bt_pair_name("ThinkPad X1".into());
    ui.set_bt_pair_passkey("482 916".into());
    ui.set_usb_mode("mtp".into());
    ui.set_selected_denoiser("gtcrn_16k".into());
    ui.set_rec_save_tracks("raw".into());
    ui.set_ota_status_text("已是最新版本".into());
    ui.set_ota_version_text("SE1A.261207.001".into());
    ui.set_os_version("Alpine Linux 3.25.0".into());
    ui.set_ota_repository("e1/e1-system".into());
    ui.set_storage_summary("22.4 GB / 28.9 GB".into());
    ui.set_battery_health_text("2100 mAh · 平滑充电".into());
    ui.set_hour_text("14".into());
    ui.set_minute_text("08".into());
    ui.set_weekday_text("周日".into());
    ui.set_date_text("12月6日".into());
    ui.set_clock_text("14:08".into());
    ui.set_storage_hours("18.4h".into());
    ui.set_quick_wifi_on(true);
    ui.set_quick_bt_on(false);
    ui.set_quick_led_on(true);
    ui.set_brightness_step(5);
    ui.set_recorder_timer("00:14:28".into());
    ui.set_recorder_mode_label("智能降噪 · GTCRN".into());
    ui.set_recorder_recording(true);
    ui.set_recorder_level_db(-14);
    ui.set_recorder_marks(3);
    ui.set_recorder_vu_blocks(14);
    ui.set_waveform_bars(ModelRc::new(VecModel::from(vec![
        0.18, 0.34, 0.52, 0.38, 0.22, 0.16, 0.44, 0.80, 0.64, 0.56,
        0.48, 0.24, 0.20, 0.54, 0.88, 0.76, 0.66, 0.52, 0.30, 0.26,
        0.46, 0.64, 0.78, 0.90, 0.72, 0.82, 0.60, 0.68, 0.54, 0.42,
    ])));
    ui.set_minimal_timer_hh("00".into());
    ui.set_minimal_timer_mm("14".into());
    ui.set_minimal_timer_ss("28".into());
    ui.set_minimal_battery_pct(94);
    ui.set_minimal_audio_spec("96k · 8轨 · FLAC".into());
    ui.set_active_denoiser_label("GTCRN · 16k".into());
    ui.set_remote_peer_name("ThinkPad X1".into());
    ui.set_remote_touching(true);
    ui.set_pc_streaming(true);
    ui.set_pc_denoiser_index(3);
    ui.set_pc_level_db(-16);
    ui.set_pc_meter_bars(ModelRc::new(VecModel::from(vec![
        0.22, 0.38, 0.56, 0.72, 0.64, 0.80, 0.58, 0.44, 0.30, 0.20, 0.48, 0.68,
    ])));
    ui.set_library_sessions(ModelRc::new(VecModel::from(vec![
        SessionRow { id: "20261207_0915".into(), title: "12月7日 晨会纪要".into(), duration: "14:28".into(), badge: "Hi-Res 96k".into(), marks: 3 },
        SessionRow { id: "20261206_1840".into(), title: "12月6日 架构评审".into(), duration: "42:10".into(), badge: "FLAC 8轨".into(), marks: 5 },
        SessionRow { id: "20261206_1102".into(), title: "12月6日 语音备忘".into(), duration: "03:18".into(), badge: "GTCRN".into(), marks: 1 },
        SessionRow { id: "20261205_1530".into(), title: "12月5日 采访实录".into(), duration: "28:55".into(), badge: "Hi-Res 96k".into(), marks: 4 },
    ])));
    ui.set_notifications(ModelRc::new(VecModel::from(vec![
        NotificationItem { id: "n1".into(), title: "录音已自动保存".into(), body: "96kHz 8轨 FLAC · 14:28".into(), time: "2分钟前".into() },
        NotificationItem { id: "n2".into(), title: "蓝牙已连接".into(), body: ["ThinkPad X1", " · BLE HID"].concat().into(), time: "12分钟前".into() },
    ])));
}
