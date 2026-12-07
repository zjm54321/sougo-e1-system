//! Shared desktop/fbdev controller. Device I/O never blocks a Slint animation frame.

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::io;
use std::rc::Rc;
use std::sync::mpsc::{self, Receiver, Sender, SyncSender};
use std::sync::{Arc, atomic::{AtomicBool, Ordering}};
use std::time::Instant;

use serde_json::Value;
use slint::{ComponentHandle, Image, Model, Rgba8Pixel, SharedPixelBuffer, VecModel};

use crate::gesture::{Action, Drag, GestureArbiter, Point};
use crate::hw_hal::{self, Backlight, BatteryState, LedState, LibrarySession, PairRequest, RecorderConfig, RecorderStatus, IpcRequest, IpcResponse, SystemEvent, RecorderAction, PowerAction, RemoteEvent, UsbMode};
use crate::motion::{Spring, SpringSpec, backlight_ease};
use crate::squircle::DoaRenderer;
use crate::{SessionRow, E1ShellWindow, WearPalette, apply_wear_theme_and_rings, palette_accent_rgb};

// Keep hardware codes portable so desktop simulation exercises the same arbitrator.
pub const VOLUME_UP: u16 = 115;
pub const VOLUME_DOWN: u16 = 114;
pub const RECORD: u16 = 207;
pub const MARK: u16 = 373;
pub const STOP: u16 = 248;
pub const POWER: u16 = 116;

enum Request {
    Control(String, IpcRequest),
    Denoiser(String),
    Volume(u8),
    Leds(LedState),
    Battery,
    Status,
    PairReply(PairRequest, bool),
    RecorderAction(RecorderAction),
    Library,
    Playback(String),
    StopPlayback,
    Delete(String),
    PcAudio(String, bool),
}

enum Response {
    Json(String, Value),
    Control(String, hw_hal::Result<Value>),
    Battery(BatteryState),
    Status(Value),
    Event(SystemEvent),
    RecorderConfig(RecorderConfig),
    Versions(String, String, String),
    Library(hw_hal::Result<Vec<LibrarySession>>),
    Playback(hw_hal::Result<Option<String>>),
    PairReply(PairRequest, hw_hal::Result<bool>),
    Error(String),
}

pub struct Runtime {
    pub gesture: GestureArbiter,
    /// Last successful IPC results, ready for the shell's live data models.
    pub service_results: BTreeMap<String, Value>,
    pub last_error: Option<String>,
    hardware: bool,
    started: Instant,
    current_screen: i32,
    history: Vec<i32>,
    requests: SyncSender<Request>,
    responses: Receiver<Response>,
    remote: SyncSender<RemoteEvent>,
    control_thread: Option<std::thread::JoinHandle<()>>,
    remote_thread: Option<std::thread::JoinHandle<()>>,
    settings_requests: Option<SyncSender<()>>,
    settings_thread: Option<std::thread::JoinHandle<()>>,
    subscription_thread: Option<std::thread::JoinHandle<()>>,
    stopping: Arc<AtomicBool>,
    next_telemetry_ms: u64,
    next_settings_ms: u64,
    next_library_ms: u64,
    next_clock_ms: u64,
    telemetry_pending: bool,
    library_pending: bool,
    active_pair: Option<PairRequest>,
    answered_pair: Option<PairRequest>,
    pair_reply_pending: bool,
    doa: Spring,
    doa_renderer: DoaRenderer,
    doa_buffers: [SharedPixelBuffer<Rgba8Pixel>; 2],
    doa_buffer: usize,
    rendered_angle: f32,
    rendered_palette: i32,
    backlight: Option<Backlight>,
    brightness: u8,
    wake_from: f32,
    wake_target: f32,
    wake_value: f32,
    wake_started: Instant,
    input_sleeping: bool,
    last_led: Option<LedState>,
    leds_enabled: bool,
    recording: bool,
    paused: bool,
    volume_hud_until_ms: u64,
    trackpad_start: Point,
    trackpad_last: Point,
    trackpad_started_ms: u64,
    trackpad_contacts: u8,
    trackpad_distance: f32,
    wheel_remainder: f32,
    pointer_remainder: Point,
    remote_held: [bool; 5],
    pub remote_mapping: [String; 5],
    pub pending_haptic: Option<u8>,
    pc_transport: String,
    pc_active: bool,
}

impl Runtime {
    pub fn new(ui: &E1ShellWindow, hardware: bool) -> hw_hal::Result<Rc<RefCell<Self>>> {
        let (requests, work) = mpsc::sync_channel::<Request>(16);
        let (reply, responses) = mpsc::channel();
        let (settings_requests, settings_thread) = if hardware {
            let (requests, work) = mpsc::sync_channel(1);
            let reply = reply.clone();
            let thread = std::thread::Builder::new().name("system-ui-settings".into()).spawn(move || {
                while work.recv().is_ok() {
                    if !refresh_settings(&reply) { break; }
                }
            })?;
            (Some(requests), Some(thread))
        } else {
            (None, None)
        };
        let stopping = Arc::new(AtomicBool::new(false));
        let subscription_thread = if hardware {
            let reply = reply.clone();
            let stopping = stopping.clone();
            Some(std::thread::Builder::new().name("system-ui-events".into()).spawn(move || {
                subscription_worker(reply, stopping);
            })?)
        } else { None };
        let remote_reply = reply.clone();
        let control_thread = std::thread::Builder::new().name("system-ui-control".into()).spawn(move || {
            loop {
                let request = match work.recv_timeout(std::time::Duration::from_millis(100)) {
                    Ok(request) => request,
                    Err(mpsc::RecvTimeoutError::Timeout) => continue,
                    Err(mpsc::RecvTimeoutError::Disconnected) => break,
                };
                let result = match request {
                    Request::Control(name, request) => Ok(Response::Control(name, hw_hal::control(&request))),
                    Request::Denoiser(name) => (|| {
                        let mut config = hw_hal::RecorderConfig::load()?;
                        let (engine, rate) = denoiser_config(&name)?;
                        config.denoiser = engine.into();
                        config.sample_rate = rate;
                        config.save()?;
                        Ok(Response::RecorderConfig(config))
                    })(),
                    Request::Volume(volume) => hw_hal::set_headphone_volume(volume).map(|()| Response::Json("audio.volume".into(), Value::from(volume))),
                    Request::Leds(state) => hw_hal::set_leds(state).map(|()| Response::Json("leds".into(), Value::Null)).map_err(Into::into),
                    Request::Battery => BatteryState::read_sysfs().map(Response::Battery).map_err(Into::into),
                    Request::Status => hw_hal::control(&IpcRequest::Status).map(Response::Status),
                    Request::PairReply(request, accept) => {
                        let result = hw_hal::pairing_reply(&request, accept).map(|()| accept);
                        Ok(Response::PairReply(request, result))
                    }
                    Request::RecorderAction(action) => {
                        hw_hal::recorder_action(action).and_then(|_| {
                            Ok(Response::Json("recorder.action".into(), serde_json::to_value(action)?))
                        })
                    }
                    Request::Library => Ok(Response::Library(hw_hal::library_sessions())),
                    Request::Playback(id) => Ok(Response::Playback(hw_hal::playback("play", Some(&id)).map(|_| Some(id)))),
                    Request::StopPlayback => Ok(Response::Playback(hw_hal::playback("stop", None).map(|_| None))),
                    Request::Delete(id) => match hw_hal::playback("stop", None) {
                        Ok(_) => {
                            if reply.send(Response::Playback(Ok(None))).is_err() { break; }
                            hw_hal::delete_session(&id).map(|()| Response::Json("library.delete".into(), Value::String(id)))
                        }
                        Err(error) => Ok(Response::Playback(Err(error))),
                    },
                    Request::PcAudio(transport, active) => hw_hal::pc_audio_transport(&transport, active).map(|value| Response::Json("pcaudio.status".into(), value)),
                };
                if reply.send(result.unwrap_or_else(|error| Response::Error(error.to_string()))).is_err() { break; }
            }
        })?;
        let (remote, packets) = mpsc::sync_channel::<RemoteEvent>(256);
        let remote_thread = std::thread::Builder::new().name("system-ui-hid".into()).spawn(move || {
            while let Ok(packet) = packets.recv() {
                if let Err(error) = hw_hal::control(&IpcRequest::Remote { event: packet }) {
                    if remote_reply.send(Response::Error(format!("Remote HID: {error}"))).is_err() { break; }
                }
            }
        })?;
        let mut gesture = GestureArbiter::default();
        gesture.screen = ui.get_active_screen();
        if hardware { initialize_live_properties(ui); }
        let runtime = Rc::new(RefCell::new(Self {
            gesture,
            service_results: BTreeMap::new(), last_error: None, hardware,
            started: Instant::now(), current_screen: ui.get_active_screen(), history: vec![0],
            requests, responses, remote, control_thread: Some(control_thread), remote_thread: Some(remote_thread),
            settings_requests, settings_thread,
            subscription_thread, stopping,
            next_telemetry_ms: 0, next_settings_ms: 0, next_library_ms: 0, next_clock_ms: 0,
            telemetry_pending: false, library_pending: false,
            active_pair: None, answered_pair: None, pair_reply_pending: false,
            doa: Spring::new(ui.get_doa_angle_deg(), SpringSpec::slow_effects()),
            doa_renderer: DoaRenderer::default(),
            doa_buffers: std::array::from_fn(|_| SharedPixelBuffer::new(320, 320)),
            doa_buffer: 0, rendered_angle: f32::NAN, rendered_palette: -1,
            backlight: if hardware { Some(Backlight::new((ui.get_brightness_step().clamp(0, 5) * 20) as u8)) } else { None },
            brightness: (ui.get_brightness_step().clamp(0, 5) * 20) as u8, wake_from: 1.0, wake_target: 1.0, wake_value: 1.0,
            wake_started: Instant::now(), input_sleeping: false, last_led: None, leds_enabled: true,
            recording: ui.get_recorder_recording(), paused: false, volume_hud_until_ms: 0,
            trackpad_start: Point::default(), trackpad_last: Point::default(), trackpad_started_ms: 0,
            trackpad_contacts: 0, trackpad_distance: 0.0, wheel_remainder: 0.0,
            pointer_remainder: Point::default(),
            remote_held: [false; 5],
            remote_mapping: ["Left", "Right", "Space", "B", "Escape"].map(str::to_owned),
            pending_haptic: None, pc_transport: "uac2".into(), pc_active: false,
        }));
        let weak_runtime = Rc::downgrade(&runtime);
        let weak_ui = ui.as_weak();
        ui.on_action(move |command, argument| {
            if let (Some(runtime), Some(ui)) = (weak_runtime.upgrade(), weak_ui.upgrade()) {
                runtime.borrow_mut().action(&ui, command.as_str(), argument.as_str());
            }
        });
        let weak_runtime = Rc::downgrade(&runtime);
        ui.on_screen_changed(move |screen| {
            if let Some(runtime) = weak_runtime.upgrade() { runtime.borrow_mut().screen_changed(screen); }
        });
        let weak_ui = ui.as_weak();
        ui.on_palette_changed(move |palette| {
            if let Some(ui) = weak_ui.upgrade() { apply_wear_theme_and_rings(&ui, palette); }
        });
        Ok(runtime)
    }

    pub fn now_ms(&self) -> u64 { self.started.elapsed().as_millis() as u64 }

    fn error(&mut self, error: impl ToString) {
        let error = error.to_string();
        if self.last_error.as_ref() != Some(&error) { eprintln!("SystemUI: {error}"); }
        self.last_error = Some(error);
    }

    fn request(&mut self, request: Request) -> bool {
        match self.requests.try_send(request) {
            Ok(()) => true,
            Err(error) => { self.error(error); false }
        }
    }

    fn screen_changed(&mut self, screen: i32) {
        if screen != self.current_screen {
            self.history.push(self.current_screen);
            self.switch_screen(screen);
        }
    }

    fn switch_screen(&mut self, screen: i32) {
        if self.current_screen == 7 { self.release_remote(); }
        if self.current_screen == 11 && self.hardware { self.request(Request::StopPlayback); }
        self.current_screen = screen;
        if screen == 7 { self.send_remote(RemoteEvent::Active { enabled: true }); }
        self.gesture.screen = screen;
        self.gesture.cancel_touch();
        if screen == 11 { self.next_library_ms = 0; }
        if matches!(screen, 4 | 10) { self.next_settings_ms = 0; }
    }

    fn navigate(&mut self, ui: &E1ShellWindow, screen: i32) {
        self.screen_changed(screen);
        ui.set_active_screen(screen);
        ui.set_show_volume_hud(false);
    }

    fn apply_action(&mut self, ui: &E1ShellWindow, action: Action) {
        match action {
            Action::None => {}
            Action::Pop => {
                if self.current_screen == 10 && ui.get_settings_subpage() != 0 {
                    ui.set_settings_subpage(0);
                } else {
                    let screen = self.history.pop().unwrap_or(0);
                    self.switch_screen(screen);
                    ui.set_active_screen(screen);
                }
            }
            Action::OpenQuickSettings => self.navigate(ui, 1),
            Action::OpenNotifications => self.navigate(ui, 13),
            Action::CloseDrawer => self.navigate(ui, 0),
            Action::Tile(screen) => self.navigate(ui, screen),
            Action::ExitRemote => self.navigate(ui, 6),
            Action::Sleep | Action::Wake | Action::PowerMenu => {
                let sleeping = action == Action::Sleep;
                self.gesture.sleeping = sleeping;
                self.gesture.cancel_touch();
                self.wake_from = self.wake_value;
                self.wake_target = if sleeping { 0.0 } else { 1.0 };
                self.wake_started = Instant::now();
                if !sleeping { ui.set_sleeping(false); }
                if let Some(backlight) = &mut self.backlight { backlight.fade_to(if sleeping { 0 } else { self.brightness }); }
                if sleeping { self.release_remote(); }
                if self.hardware && action != Action::PowerMenu {
                    self.request(Request::Control("power.state".into(), IpcRequest::Power {
                        action: if sleeping { PowerAction::Sleep } else { PowerAction::Wake }
                    }));
                }
                if action == Action::PowerMenu { self.navigate(ui, 9); }
            }
        }
    }

    pub fn touch(&mut self, ui: &E1ShellWindow, phase: u8, position: Point, contacts: u8) {
        if self.gesture.sleeping { return; }
        let now = self.now_ms();
        if self.current_screen == 7 {
            self.trackpad(phase, position, contacts, now);
            return;
        }
        match phase {
            0 => { self.gesture.touch_down(position, now); }
            1 => { self.gesture.touch_move(position, now); }
            2 => {
                if self.gesture.drag == Drag::None { self.pending_haptic = Some(1); }
                self.gesture.touch_up(now);
            }
            _ => {}
        }
        self.motion_properties(ui);
    }

    /// True when a touch belongs to navigation, rather than the child control.
    pub fn owns_touch(&self) -> bool { self.gesture.drag != Drag::None || self.current_screen == 7 || self.gesture.sleeping }

    pub fn key(&mut self, ui: &E1ShellWindow, code: u16, down: bool, repeat: bool) {
        let now = self.now_ms();
        if code == POWER {
            if repeat { return; }
            if down { self.gesture.power_down(now); }
            else {
                let action = self.gesture.power_up(now);
                self.apply_action(ui, action);
            }
            return;
        }
        if self.gesture.sleeping { return; }
        if down && !repeat { self.pending_haptic = Some(1); }
        if self.current_screen == 7 {
            if repeat { return; }
            if let Some(index) = [VOLUME_UP, VOLUME_DOWN, RECORD, MARK, STOP].iter().position(|&key| code == key) {
                self.remote_held[index] = down;
                self.send_remote_key(index, down);
            }
            return;
        }
        if !down { return; }
        match code {
            VOLUME_UP | VOLUME_DOWN => {
                let volume = (ui.get_volume_pct() + if code == VOLUME_UP { 3 } else { -3 }).clamp(0, 100);
                ui.set_volume_pct(volume);
                ui.set_show_volume_hud(true);
                self.volume_hud_until_ms = now + 1500;
                if self.hardware { self.request(Request::Volume(volume as u8)); }
            }
            RECORD | MARK | STOP if !repeat => {
                let action = match code {
                    RECORD if self.recording => "pause",
                    RECORD => "start",
                    MARK => "mark",
                    _ => "stop",
                };
                self.pending_haptic = Some(if code == STOP { 3 } else { 2 });
                if self.hardware {
                    let action = match action { "start" => RecorderAction::Start, "pause" => RecorderAction::Pause, "mark" => RecorderAction::Mark, _ => RecorderAction::Stop };
                    self.request(Request::RecorderAction(action));
                }
                else {
                    match action { "start" => self.recording = true, "pause" => self.paused = !self.paused, "stop" => { self.recording = false; self.paused = false; }, _ => {} }
                    ui.set_minimal_rec_state(if self.paused { 2 } else if self.recording { 1 } else { 0 });
                }
            }
            _ => {}
        }
    }

    pub fn battery_changed(&mut self) { self.request(Request::Battery); }

    fn action(&mut self, ui: &E1ShellWindow, command: &str, argument: &str) {
        match command {
            "power.sleep" => self.apply_action(ui, Action::Sleep),
            "bt.pair_confirm" | "bt.pair_reject" => {
                if self.hardware && !self.pair_reply_pending
                    && let Some(request) = self.active_pair.as_ref().filter(|request| request.mac == argument)
                {
                    self.pair_reply_pending = self.request(Request::PairReply(request.clone(), command == "bt.pair_confirm"));
                }
            }
            "library.play" => {
                if !self.hardware { ui.set_playing_session_id(argument.into()); }
                else if ui.get_library_sessions().iter().any(|row| row.id == argument) {
                    self.request(Request::Playback(argument.into()));
                }
            }
            "library.pause" => {
                if self.hardware { self.request(Request::StopPlayback); }
                else { ui.set_playing_session_id("".into()); }
            }
            "library.delete" => {
                if self.hardware && ui.get_library_sessions().iter().any(|row| row.id == argument) {
                    self.request(Request::Delete(argument.into()));
                }
            }
            "pcaudio.transport" if matches!(argument, "uac2" | "bt_hfp") => {
                self.pc_transport = argument.into();
                if self.hardware { self.request(Request::PcAudio(self.pc_transport.clone(), self.pc_active)); }
            }
            "pcaudio.toggle" if matches!(argument, "on" | "off") => {
                self.pc_active = argument == "on";
                if self.hardware { self.request(Request::PcAudio(self.pc_transport.clone(), self.pc_active)); }
            }
            "recorder.start" | "recorder.pause" | "recorder.mark" | "recorder.stop" => {
                if self.hardware {
                    let action = match command { "recorder.start" => RecorderAction::Start, "recorder.pause" => RecorderAction::Pause, "recorder.mark" => RecorderAction::Mark, _ => RecorderAction::Stop };
                    self.request(Request::RecorderAction(action));
                }
            }
            "display.brightness" => match argument.parse::<u8>() {
                Ok(step) if step <= 5 => {
                    self.brightness = ((u16::from(step) * 100) / 5).max(1) as u8;
                    if !self.gesture.sleeping {
                        if let Some(backlight) = &mut self.backlight { backlight.fade_to(self.brightness); }
                    }
                }
                _ => self.error("brightness step must be 0..5"),
            },
            "led.toggle" if matches!(argument, "on" | "off") => {
                self.leds_enabled = argument == "on";
                self.last_led = None;
            }
            "notif.clear_all" => ui.set_notifications(Default::default()),
            "audio.denoiser" | "pcaudio.denoiser" => {
                if self.hardware { self.request(Request::Denoiser(argument.into())); }
                else {
                    match denoiser_config(argument) {
                        Ok((engine, rate)) => { self.service_results.insert(command.into(), serde_json::json!({"denoiser":engine,"sample_rate":rate})); }
                        Err(error) => self.error(error),
                    }
                }
            }
            _ => match service_command(command, argument) {
                Ok(request) => {
                    if self.hardware {
                        if !self.request(Request::Control(command.into(), request)) && command == "ota.check" {
                            ui.set_ota_checking(false);
                        }
                    } else {
                        match serde_json::to_value(request) {
                            Ok(value) => { self.service_results.insert(command.into(), value); }
                            Err(error) => self.error(error),
                        }
                        if command == "ota.check" { ui.set_ota_checking(false); }
                    }
                }
                Err(error) => self.error(error),
            },
        }
    }

    pub fn tick(&mut self, ui: &E1ShellWindow, seconds: f32) -> hw_hal::Result<bool> {
        if ui.get_active_screen() != self.current_screen { self.screen_changed(ui.get_active_screen()); }
        let now = self.now_ms();
        if self.hardware && now >= self.next_clock_ms {
            self.next_clock_ms = now + 1000;
            if let Err(error) = update_clock(ui) { self.error(error); }
        }
        let action = self.gesture.power_tick(now);
        self.apply_action(ui, action);
        let action = self.gesture.deferred_power(now);
        self.apply_action(ui, action);
        let action = self.gesture.advance(seconds);
        self.apply_action(ui, action);
        self.motion_properties(ui);
        let progress = (self.wake_started.elapsed().as_secs_f32() / 0.240).min(1.0);
        self.wake_value = self.wake_from + (self.wake_target - self.wake_from) * backlight_ease(progress);
        ui.set_wake_bloom(self.wake_value);
        if progress >= 1.0 { ui.set_sleeping(self.gesture.sleeping); }
        if let Some(percent) = self.backlight.as_mut().and_then(Backlight::tick) {
            self.request(Request::Control("display.brightness".into(), IpcRequest::Backlight { percent }));
        }
        if let Some(intensity) = self.pending_haptic.take() {
            if self.hardware {
                self.request(Request::Control("haptic".into(), IpcRequest::Haptic {
                    milliseconds: match intensity { 2 => 42, 3 => 80, _ => 20 }
                }));
            }
        }
        if now >= self.volume_hud_until_ms && self.volume_hud_until_ms != 0 {
            self.volume_hud_until_ms = 0;
            ui.set_show_volume_hud(false);
        }
        while let Ok(response) = self.responses.try_recv() {
            match response {
                Response::Json(name, value) => {
                    if name == "library.delete" || (name == "recorder.action" && value == "stop") {
                        self.next_library_ms = 0;
                    }
                    if name == "pcaudio.status" { self.next_settings_ms = 0; }
                    self.service_results.insert(name, value);
                }
                Response::Control(name, result) => self.control_result(ui, name, result),
                Response::Battery(battery) => {
                    if let Some(capacity) = battery.capacity {
                        ui.set_battery_pct(capacity.into());
                        apply_wear_theme_and_rings(ui, ui.global::<WearPalette>().get_palette_index());
                    }
                    ui.set_charging(battery.charging || battery.usb_online);
                    ui.set_battery_health_text(battery_health_text(&battery).into());
                }
                Response::Status(value) => self.apply_status(ui, value),
                Response::Event(event) => self.apply_event(ui, event),
                Response::RecorderConfig(config) => {
                    let denoiser = match config.denoiser.as_str() {
                        "gtcrn" => "gtcrn_16k",
                        "ulunas" => "ul_unas_16k",
                        "fastenhancer_t" | "fastenhancer-t48k" => "fastenhancer_t_48k",
                        "fastenhancer_b16" | "fastenhancer-b16k" => "fastenhancer_b_16k",
                        "fastenhancer_b48" | "fastenhancer-b48k" => "fastenhancer_b_48k",
                        "dfn3_ll" | "dfn3" => "dfn3_ll_offline",
                        other => other,
                    };
                    ui.set_selected_denoiser(denoiser.into());
                    ui.set_active_denoiser_label(match denoiser {
                        "gtcrn_16k" => "GTCRN · 16k",
                        "ul_unas_16k" => "UL-UNAS · 16k",
                        "fastenhancer_t_48k" => "FastEnhancer-T · 48k",
                        "fastenhancer_b_16k" => "FastEnhancer-B · 16k",
                        "fastenhancer_b_48k" => "FastEnhancer-B · 48k",
                        "dfn3_ll_offline" => "DeepFilterNet3",
                        _ => "关闭",
                    }.into());
                    ui.set_minimal_audio_spec(format!("{}k · {} · FLAC", config.sample_rate / 1000,
                        match config.save_tracks.as_str() { "raw" => "8轨", "processed" => "降噪", _ => "双份" }).into());
                    ui.set_recorder_mode_label(if config.denoiser == "off" {
                        match config.save_tracks.as_str() { "raw" => "原声 8 轨", "processed" => "原声", _ => "双份保存" }.into()
                    } else {
                        format!("智能降噪 · {}", ui.get_active_denoiser_label()).into()
                    });
                    ui.set_rec_sample_rate(i32::try_from(config.sample_rate).unwrap_or(i32::MAX));
                    ui.set_rec_save_tracks(config.save_tracks.as_str().into());
                    ui.set_minimal_auto_blank(config.minimal_auto_blank);
                    match serde_json::to_value(config) {
                        Ok(value) => { self.service_results.insert("audio.denoiser".into(), value); }
                        Err(error) => self.error(error),
                    }
                }
                Response::Versions(os, build, repo) => {
                    ui.set_os_version(os.into());
                    ui.set_ota_version_text(build.into());
                    ui.set_ota_repository(repo.into());
                }
                Response::Library(result) => {
                    self.library_pending = false;
                    match result {
                        Ok(sessions) => {
                            let rows: Vec<_> = sessions.iter().filter_map(session_row).collect();
                            if !ui.get_library_sessions().iter().eq(rows.iter().cloned()) {
                                ui.set_library_sessions(Rc::new(VecModel::from(rows)).into());
                                match serde_json::to_value(sessions) {
                                    Ok(value) => { self.service_results.insert("library.sessions".into(), value); }
                                    Err(error) => self.error(error),
                                }
                            }
                        }
                        Err(error) => self.error(error),
                    }
                }
                Response::Playback(result) => {
                    match result {
                        Ok(Some(id)) => {
                            ui.set_playing_session_id(id.as_str().into());
                            self.service_results.insert("library.play".into(), Value::String(id));
                        }
                        Ok(None) => {
                            ui.set_playing_session_id("".into());
                            self.service_results.insert("library.pause".into(), Value::Null);
                        }
                        Err(error) => {
                            ui.set_playing_session_id("".into());
                            self.error(error);
                        }
                    }
                }
                Response::PairReply(request, result) => {
                    self.pair_reply_pending = false;
                    match result {
                        Ok(accepted) => {
                            self.answered_pair = Some(request);
                            self.active_pair = None;
                            ui.set_bt_pair_visible(false);
                            self.service_results.insert("bt.pair_reply".into(), Value::Bool(accepted));
                        }
                        Err(error) => self.error(error),
                    }
                }
                Response::Error(error) => {
                    self.telemetry_pending = false;
                    self.error(error);
                }
            }
        }
        if self.hardware && now >= self.next_telemetry_ms && !self.telemetry_pending {
            self.next_telemetry_ms = now + if self.recording { 50 } else { 500 };
            self.telemetry_pending = self.request(Request::Status);
        }
        if self.hardware && self.current_screen == 11 && now >= self.next_library_ms && !self.library_pending {
            self.next_library_ms = now + 2000;
            self.library_pending = self.request(Request::Library);
        }
        if (self.next_settings_ms == 0 || matches!(self.current_screen, 4 | 10)) && now >= self.next_settings_ms
            && let Some(requests) = &self.settings_requests
        {
            // A queued refresh already covers this deadline if the worker is busy.
            let _ = requests.try_send(());
            self.next_settings_ms = now + 3000;
        }
        let led = if self.gesture.sleeping || !self.leds_enabled { LedState::Off } else if self.paused { LedState::Paused }
            else if self.recording { LedState::Recording } else if ui.get_charging() { LedState::Charging } else { LedState::Idle };
        if self.hardware && self.last_led != Some(led) {
            self.last_led = Some(led);
            self.request(Request::Leds(led));
        }
        let angle = self.doa.advance(seconds);
        let palette = ui.global::<WearPalette>().get_palette_index();
        if self.current_screen == 3 && ((angle - self.rendered_angle).abs() >= 0.02 || self.rendered_palette != palette || self.rendered_angle.is_nan()) {
            self.doa_buffer ^= 1;
            let buffer = &mut self.doa_buffers[self.doa_buffer];
            self.doa_renderer.render(angle, palette_accent_rgb(palette), buffer.make_mut_slice());
            ui.set_doa_angle_deg(angle.rem_euclid(360.0));
            ui.set_doa_ring_img(Image::from_rgba8(buffer.clone()));
            self.rendered_angle = angle;
            self.rendered_palette = palette;
        }
        Ok(self.gesture.active() || !self.doa.is_settled() || progress < 1.0
            || self.backlight.as_ref().is_some_and(Backlight::active))
    }

    fn apply_recorder_status(&mut self, ui: &E1ShellWindow, value: Value) {
        match serde_json::from_value::<RecorderStatus>(value) {
            Ok(status) => {
                self.recording = status.recording;
                self.paused = status.paused;
                ui.set_minimal_rec_state(if status.paused { 2 } else if status.recording { 1 } else { 0 });
                ui.set_recorder_recording(status.recording && !status.paused);
                let seconds = status.elapsed_ms / 1000;
                ui.set_recorder_timer(format!("{:02}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60).into());
                ui.set_minimal_timer_hh(format!("{:02}", seconds / 3600).into());
                ui.set_minimal_timer_mm(format!("{:02}", seconds / 60 % 60).into());
                ui.set_minimal_timer_ss(format!("{:02}", seconds % 60).into());
                ui.set_recorder_level_db(status.db_fs.round() as i32);
                ui.set_recorder_marks(status.marks.min(i32::MAX as u32) as i32);
                ui.set_recorder_vu_blocks(((status.db_fs + 60.0) / 3.0).clamp(0.0, 20.0) as i32);
                if status.doa_conf > 0.0 && status.doa_deg.is_finite() { self.doa.target_angle(status.doa_deg); }
            }
            Err(error) => self.error(error),
        }
    }

    fn apply_status(&mut self, ui: &E1ShellWindow, value: Value) {
        self.telemetry_pending = false;
        if value["recorder"].is_object() { self.apply_recorder_status(ui, value["recorder"].clone()); }
        apply_usb_status(ui, &value["usb"]);
        if let Some(capacity) = value["battery"]["capacity"].as_u64() {
            ui.set_battery_pct(capacity.min(100) as i32);
            apply_wear_theme_and_rings(ui, ui.global::<WearPalette>().get_palette_index());
        }
        if let Some(charging) = value["battery"]["charging"].as_bool() { ui.set_charging(charging); }
        if let Some(playing) = value["playback"]["playing"].as_bool() {
            ui.set_playing_session_id(if playing { value["playback"]["session"].as_str().unwrap_or_default() } else { "" }.into());
        }
        self.service_results.insert("system.status".into(), value);
    }

    fn apply_event(&mut self, ui: &E1ShellWindow, event: SystemEvent) {
        match event {
            SystemEvent::Recorder { status } => {
                self.apply_recorder_status(ui, status);
                if !self.recording { self.next_library_ms = 0; }
            }
            SystemEvent::Battery { capacity, charging } => {
                if let Some(capacity) = capacity {
                    ui.set_battery_pct(capacity.into());
                    apply_wear_theme_and_rings(ui, ui.global::<WearPalette>().get_palette_index());
                }
                ui.set_charging(charging);
            }
            SystemEvent::Usb { status } => {
                apply_usb_status(ui, &status);
                self.service_results.insert("usb.status".into(), status);
            }
            SystemEvent::Passkey { mac, name, passkey, display, entered } => {
                self.service_results.insert("bt.passkey.display".into(), Value::Bool(display));
                self.service_results.insert("bt.passkey.entered".into(), Value::from(entered));
                self.update_pair(ui, Some(PairRequest { mac, name, passkey: Value::String(passkey), timestamp: None }));
            }
            SystemEvent::OtaProgress { percent, message } => {
                ui.set_ota_progress((percent as f32 / 100.0).clamp(0.0, 1.0));
                ui.set_ota_status_text(message.into());
            }
            SystemEvent::Remote { active } => {
                self.service_results.insert("remote.active".into(), Value::Bool(active));
            }
            SystemEvent::Fault { module, message } => self.error(format!("{module}: {message}")),
        }
    }

    fn update_pair(&mut self, ui: &E1ShellWindow, request: Option<PairRequest>) {
        if request != self.answered_pair { self.answered_pair = None; }
        if let Some(request) = request.as_ref().filter(|request| Some(*request) != self.answered_pair.as_ref())
            && let Some(passkey) = pairing_passkey(&request.passkey)
        {
            ui.set_bt_pair_name(request.name.as_str().into());
            ui.set_bt_pair_mac(request.mac.as_str().into());
            ui.set_bt_pair_passkey(passkey.into());
            ui.set_bt_pair_visible(true);
            self.active_pair = Some(request.clone());
        } else {
            ui.set_bt_pair_visible(false);
            ui.set_bt_pair_name("".into());
            ui.set_bt_pair_mac("".into());
            ui.set_bt_pair_passkey("".into());
            self.active_pair = None;
        }
        match serde_json::to_value(request) {
            Ok(value) => { self.service_results.insert("bt.pair_request".into(), value); }
            Err(error) => self.error(error),
        }
    }

    fn control_result(&mut self, ui: &E1ShellWindow, name: String, result: hw_hal::Result<Value>) {
        match name.as_str() {
            "wifi.toggle" | "wifi.connect" | "bt.toggle" | "bt.discoverable" | "bt.pair" |
            "usb.mode" | "usb.adb" | "ota.check" => self.next_settings_ms = 0,
            _ => {}
        }
        if name == "ota.check" { ui.set_ota_checking(false); }
        match result {
            Ok(value) => {
                match name.as_str() {
                    "wifi.status" => apply_wifi_status(ui, &value),
                    "bt.status" => {
                        apply_bt_status(ui, &value);
                        if let Some(request) = value.get("pair_request") {
                            match serde_json::from_value::<Option<PairRequest>>(request.clone()) {
                                Ok(request) => self.update_pair(ui, request),
                                Err(error) => self.error(error),
                            }
                        }
                    }
                    "usb.status" => apply_usb_status(ui, &value),
                     "ota.status" | "ota.check" | "ota.install" => apply_ota_status(ui, &value),
                    "storage.status" => {
                        if let Some(summary) = value.as_str() { ui.set_storage_summary(summary.into()); }
                    }
                    _ => {}
                }
                self.service_results.insert(name, value);
            }
            Err(error) => {
                if name == "ota.check" { ui.set_ota_status_text("检查更新失败".into()); }
                self.error(error);
            }
        }
    }

    fn motion_properties(&self, ui: &E1ShellWindow) {
        let p = self.gesture.offset.position;
        ui.set_swipe_back_offset_x(if self.gesture.drag == Drag::Back { p } else { 0.0 });
        ui.set_swipe_back_scrim(if self.gesture.drag == Drag::Back { 0.65 * (1.0 - p / 320.0) } else { 0.0 });
        ui.set_qs_drawer_offset_y(if self.gesture.drag == Drag::QuickSettings { p - 320.0 } else { -320.0 });
        ui.set_notif_drawer_offset_y(if self.gesture.drag == Drag::Notifications { p + 320.0 } else { 320.0 });
        ui.set_tile_drag_offset_x(if self.gesture.drag == Drag::Tiles { p } else { 0.0 });
    }

    fn send_remote_key(&mut self, index: usize, pressed: bool) {
        match hw_hal::remote_key_code(&self.remote_mapping[index]) {
            Ok(code) => self.send_remote(RemoteEvent::Key { code, pressed }),
            Err(error) => self.error(error),
        }
    }

    fn send_remote(&mut self, packet: RemoteEvent) {
        if self.hardware {
            if let Err(error) = self.remote.try_send(packet) { self.error(format!("HID queue: {error}")); }
        } else {
            match serde_json::to_value(packet) {
                Ok(value) => { self.service_results.insert("remote.packet".into(), value); }
                Err(error) => self.error(error),
            }
        }
    }

    fn release_remote(&mut self) {
        for i in 0..5 {
            if self.remote_held[i] {
                self.remote_held[i] = false;
                self.send_remote_key(i, false);
            }
        }
        if self.current_screen == 7 {
            self.send_remote(RemoteEvent::Mouse { dx: 0, dy: 0, wheel: 0, buttons: 0 });
            self.send_remote(RemoteEvent::Active { enabled: false });
        }
    }

    fn trackpad(&mut self, phase: u8, position: Point, contacts: u8, now: u64) {
        match phase {
            0 => {
                self.trackpad_start = position;
                self.trackpad_last = position;
                self.trackpad_started_ms = now;
                self.trackpad_contacts = contacts;
                self.trackpad_distance = 0.0;
                self.wheel_remainder = 0.0;
                self.pointer_remainder = Point::default();
            }
            1 => {
                let dx = position.x - self.trackpad_last.x;
                let dy = position.y - self.trackpad_last.y;
                self.trackpad_distance += dx.hypot(dy);
                self.trackpad_contacts = self.trackpad_contacts.max(contacts);
                self.trackpad_last = position;
                if self.trackpad_start.x >= 280.0 {
                    self.wheel_remainder -= dy / 12.0;
                    let wheel = self.wheel_remainder.trunc() as i32;
                    self.wheel_remainder -= wheel as f32;
                    if wheel != 0 { self.send_remote(RemoteEvent::Mouse { dx: 0, dy: 0, wheel: wheel.clamp(-127, 127) as i8, buttons: 0 }); }
                } else if self.trackpad_contacts < 2 {
                    self.pointer_remainder.x += dx;
                    self.pointer_remainder.y += dy;
                    let dx = self.pointer_remainder.x.round() as i32;
                    let dy = self.pointer_remainder.y.round() as i32;
                    self.pointer_remainder.x -= dx as f32;
                    self.pointer_remainder.y -= dy as f32;
                    if dx != 0 || dy != 0 {
                        self.send_remote(RemoteEvent::Mouse { dx: dx.clamp(i16::MIN as i32, i16::MAX as i32) as i16, dy: dy.clamp(i16::MIN as i32, i16::MAX as i32) as i16, wheel: 0, buttons: 0 });
                    }
                }
            }
            2 => {
                if now.saturating_sub(self.trackpad_started_ms) <= 350 && self.trackpad_distance < 8.0 {
                    let buttons = if self.trackpad_contacts >= 2 { 2 } else { 1 };
                    self.send_remote(RemoteEvent::Mouse { dx: 0, dy: 0, wheel: 0, buttons });
                    self.send_remote(RemoteEvent::Mouse { dx: 0, dy: 0, wheel: 0, buttons: 0 });
                }
            }
            _ => {}
        }
    }

    #[cfg(all(target_os = "linux", feature = "fbdev"))]
    pub fn sync_inputs(&mut self, inputs: &mut crate::fbdev_backend::Inputs) -> hw_hal::Result<()> {
        if self.input_sleeping != self.gesture.sleeping {
            inputs.set_sleeping(self.gesture.sleeping)?;
            self.input_sleeping = self.gesture.sleeping;
        }
        Ok(())
    }
}

impl Drop for Runtime {
    fn drop(&mut self) {
        self.release_remote();
        self.stopping.store(true, Ordering::Relaxed);
        // The server owns recording/playback lifetimes; close UI workers only.
        let (empty, _) = mpsc::sync_channel(0);
        drop(std::mem::replace(&mut self.requests, empty));
        let (empty, _) = mpsc::sync_channel(0);
        drop(std::mem::replace(&mut self.remote, empty));
        self.settings_requests = None;
        if let Some(thread) = self.control_thread.take() {
            if thread.join().is_err() { eprintln!("SystemUI control worker failed during shutdown"); }
        }
        if let Some(thread) = self.remote_thread.take() {
            if thread.join().is_err() { eprintln!("SystemUI HID worker failed during shutdown"); }
        }
        if let Some(thread) = self.settings_thread.take() {
            if thread.join().is_err() { eprintln!("SystemUI settings worker failed during shutdown"); }
        }
        if let Some(thread) = self.subscription_thread.take() {
            if thread.join().is_err() { eprintln!("SystemUI event worker failed during shutdown"); }
        }
    }
}

fn initialize_live_properties(ui: &E1ShellWindow) {
    ui.set_live_hardware(true);
    ui.set_wifi_ssid("".into());
    ui.set_wifi_enabled(false);
    ui.set_bt_enabled(false);
    ui.set_bt_pair_name("".into());
    ui.set_bt_pair_passkey("".into());
    ui.set_usb_mode("charge".into());
    ui.set_selected_denoiser("off".into());
    ui.set_rec_save_tracks("both".into());
    ui.set_ota_status_text("尚未检查更新".into());
    ui.set_ota_version_text("".into());
    ui.set_storage_summary("—".into());
    ui.set_battery_health_text("未知".into());
}

fn refresh_settings(reply: &Sender<Response>) -> bool {
    match hw_hal::device_versions() {
        Ok((os, build, repo)) => {
            if reply.send(Response::Versions(os, build, repo)).is_err() { return false; }
        }
        Err(error) => {
            if reply.send(Response::Error(error.to_string())).is_err() { return false; }
        }
    }
    let config = RecorderConfig::load_for_display()
        .map(Response::RecorderConfig)
        .unwrap_or_else(|error| Response::Error(error.to_string()));
    if reply.send(config).is_err() { return false; }

    for (name, request) in [
        ("wifi.status", IpcRequest::Wifi { action: "status".into(), args: vec![] }),
        ("bt.status", IpcRequest::Bluetooth { action: "status".into(), args: vec![] }),
        ("usb.status", IpcRequest::Usb { mode: None, adb: None }),
        ("ota.status", IpcRequest::Ota { action: "status".into() }),
    ] {
        let result = if name == "wifi.status" {
            wifi_status()
        } else {
            hw_hal::control(&request)
        };
        if reply.send(Response::Control(name.into(), result)).is_err() { return false; }
    }
    #[cfg(target_os = "linux")]
    if reply.send(Response::Control("storage.status".into(), storage_summary().map(Value::String))).is_err() {
        return false;
    }
    true
}

fn wifi_status() -> hw_hal::Result<Value> {
    let mut status = hw_hal::control(&IpcRequest::Wifi { action: "status".into(), args: vec![] })?;
    // `status` can omit per-network policy; `details` reads it from the active profile.
    if status.get("mac_mode").is_none() && status.get("cloned-mac-address").is_none()
        && let Some(ssid) = status["ssid"].as_str()
        && let Ok(details) = hw_hal::control(&IpcRequest::Wifi { action: "details".into(), args: vec![ssid.into()] })
        && details["connected"].as_bool() == Some(true)
        && let Some(mode) = details.get("mac_mode").or_else(|| details.get("cloned-mac-address"))
    {
        status["mac_mode"] = mode.clone();
    }
    Ok(status)
}

fn apply_wifi_status(ui: &E1ShellWindow, value: &Value) {
    if let Some(enabled) = value["enabled"].as_bool() {
        ui.set_wifi_enabled(enabled);
        ui.set_quick_wifi_on(enabled);
        ui.set_wifi_ssid(value["ssid"].as_str().unwrap_or_default().into());
        ui.set_wifi_ip(value["ip"].as_str().unwrap_or_default().into());
        let mode = value["mac_mode"].as_str().or_else(|| value["cloned-mac-address"].as_str());
        if let Some(mode) = mode {
            ui.set_wifi_mac_fixed(matches!(mode, "fixed" | "permanent"));
        }
    }
}

fn apply_bt_status(ui: &E1ShellWindow, value: &Value) {
    if let Some(powered) = value["powered"].as_bool() { ui.set_bt_enabled(powered); ui.set_quick_bt_on(powered); }
    if let Some(discoverable) = value["discoverable"].as_bool() { ui.set_bt_discoverable(discoverable); }
    if let Some(peers) = value["paired"].as_array() {
        let name = peers.iter()
            .find(|peer| peer["connected"].as_bool() == Some(true))
            .and_then(|peer| peer["name"].as_str().filter(|name| !name.is_empty()).or_else(|| peer["mac"].as_str()))
            .unwrap_or_default();
        ui.set_bt_connected_name(name.into());
        ui.set_remote_peer_name(name.into());
    }
}

fn apply_usb_status(ui: &E1ShellWindow, value: &Value) {
    let mode = value["mode"].as_str().or_else(|| value["function"].as_str());
    if let Some(mode @ ("charge" | "mtp" | "audio")) = mode { ui.set_usb_mode(mode.into()); }
    if let Some(adb) = value["adb"].as_bool() { ui.set_usb_adb_enabled(adb); }
}

fn apply_ota_status(ui: &E1ShellWindow, value: &Value) {
    if let Some(build) = value["current_build"].as_str() { ui.set_ota_version_text(build.into()); }
    if let Some(repo) = value["repo"].as_str() { ui.set_ota_repository(repo.into()); }
    if let Some(progress) = value["progress_pct"].as_f64() { ui.set_ota_progress((progress / 100.0).clamp(0.0, 1.0) as f32); }
    if let Some(state) = value["state"].as_str() {
        let label = match state {
            "idle" => "尚未检查更新",
            "checking" => "正在检查更新...",
            "up_to_date" => "已是最新版本",
            "available" => "有可用更新",
            "downloading" => "正在下载更新",
            "verifying" => "正在验证更新",
            "installing" => "正在安装更新",
            "reboot_required" => "请重启以完成更新",
            "error" => "更新失败",
            _ => state,
        };
        ui.set_ota_status_text(label.into());
    }
}

#[cfg(target_os = "linux")]
fn storage_summary() -> hw_hal::Result<String> {
    let mut stat = std::mem::MaybeUninit::<libc::statvfs>::uninit();
    use std::os::unix::ffi::OsStrExt;
    let path = std::ffi::CString::new(e1_core::runtime::Paths::load().state_dir.as_os_str().as_bytes())?;
    // SAFETY: statvfs writes the structure on success; CString owns the path.
    let result = unsafe { libc::statvfs(path.as_ptr(), stat.as_mut_ptr()) };
    if result != 0 { return Err(io::Error::last_os_error().into()); }
    // SAFETY: a successful statvfs call initializes the structure.
    let stat = unsafe { stat.assume_init() };
    let block_gb = stat.f_frsize as f64 / 1_000_000_000.0;
    Ok(format!("{:.1} GB / {:.1} GB", stat.f_bavail as f64 * block_gb, stat.f_blocks as f64 * block_gb))
}

fn battery_health_text(battery: &BatteryState) -> String {
    let health = match battery.health.as_str() {
        "Good" => "健康",
        "Overheat" => "过热",
        "Cold" => "温度过低",
        "" | "Unknown" => "未知",
        other => other,
    };
    match battery.charge_design_uah {
        Some(capacity) => format!("{} mAh · {health}", capacity / 1000),
        None => health.into(),
    }
}

fn pairing_passkey(value: &Value) -> Option<String> {
    let code = value.as_u64().or_else(|| value.as_str()?.parse().ok())?;
    (code <= 999_999).then(|| format!("{:03} {:03}", code / 1000, code % 1000))
}

fn session_row(session: &LibrarySession) -> Option<SessionRow> {
    let id = session.library_id()?;
    let title = session.timestamps.started_utc.get(..16)
        .map(|prefix| prefix.replace('T', " "))
        .unwrap_or_else(|| id.to_owned());
    let seconds = session.timestamps.duration_ms / 1000;
    let duration = if seconds >= 3600 {
        format!("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60)
    } else {
        format!("{:02}:{:02}", seconds / 60, seconds % 60)
    };
    let raw_only = session.segments.processed.is_empty() && !session.segments.raw_8ch.is_empty();
    let wav = session.segments.processed.iter().chain(&session.segments.raw_8ch)
        .next().is_some_and(|segment| segment.file.ends_with(".wav"));
    let badge = match (wav, raw_only, session.sample_rate_hz, session.bits_per_sample) {
        (true, true, _, _) => "WAV 8轨".into(),
        (true, false, _, _) => format!("WAV {}k", session.sample_rate_hz / 1000),
        (false, true, _, _) => "FLAC 8轨".into(),
        (false, false, 96_000, 24) => "Hi-Res 96k".into(),
        (false, false, _, _) => format!("FLAC {}k", session.sample_rate_hz / 1000),
    };
    Some(SessionRow {
        id: id.into(),
        title: title.into(),
        duration: duration.into(),
        badge: badge.into(),
        marks: i32::try_from(session.marks.len()).unwrap_or(i32::MAX),
    })
}

pub fn denoiser_config(name: &str) -> hw_hal::Result<(&'static str, u32)> {
    match name {
        "off" => Ok(("off", 96_000)),
        "gtcrn_16k" => Ok(("gtcrn", 16_000)),
        "ul_unas_16k" => Ok(("ulunas", 16_000)),
        "fastenhancer_t_48k" => Ok(("fastenhancer_t", 48_000)),
        "fastenhancer_b_16k" => Ok(("fastenhancer_b16", 16_000)),
        "fastenhancer_b_48k" => Ok(("fastenhancer_b48", 48_000)),
        "dfn3_ll_offline" => Ok(("dfn3_ll", 48_000)),
        _ => Err(io::Error::new(io::ErrorKind::InvalidInput, "unknown denoiser").into()),
    }
}

pub fn service_command(command: &str, argument: &str) -> hw_hal::Result<IpcRequest> {
    let request = match command {
        "system.status" => IpcRequest::Status,
        "wifi.toggle" | "wifi.power" if matches!(argument, "on" | "off") => IpcRequest::Wifi { action: "set-power".into(), args: vec![argument.into()] },
        "wifi.status" | "wifi.scan" => IpcRequest::Wifi { action: command.trim_start_matches("wifi.").into(), args: vec![] },
        "wifi.connect" => {
            let (ssid, psk) = argument.split_once('\n').map_or((argument, None), |(ssid, psk)| (ssid, Some(psk)));
            let mut args = vec![ssid.into()];
            if let Some(psk) = psk { args.push(psk.into()); }
            IpcRequest::Wifi { action: "connect".into(), args }
        }
        "wifi.details" | "wifi.forget" => IpcRequest::Wifi { action: command.trim_start_matches("wifi.").into(), args: vec![argument.into()] },
        "wifi.disconnect" => IpcRequest::Wifi { action: "disconnect".into(), args: vec![] },
        "wifi.mac" | "wifi.mac_mode" => {
            let (ssid, mode) = argument.rsplit_once('\n').ok_or("wifi.mac requires SSID newline fixed|random")?;
            if !matches!(mode, "fixed" | "random") { return Err("invalid Wi-Fi MAC mode".into()); }
            IpcRequest::Wifi { action: "mac-mode".into(), args: vec![ssid.into(), mode.into()] }
        }
        "bt.toggle" | "bt.power" if matches!(argument, "on" | "off") => IpcRequest::Bluetooth { action: "set-power".into(), args: vec![argument.into()] },
        "bt.discoverable" if matches!(argument, "on" | "off") => IpcRequest::Bluetooth { action: "set-discoverable".into(), args: vec![argument.into()] },
        "bt.status" | "bt.scan" => IpcRequest::Bluetooth { action: command.trim_start_matches("bt.").into(), args: vec![] },
        "bt.pair" | "bt.connect" | "bt.disconnect" | "bt.remove" => IpcRequest::Bluetooth { action: command.trim_start_matches("bt.").into(), args: vec![argument.into()] },
        "usb.status" => IpcRequest::Usb { mode: None, adb: None },
        "usb.mode" if matches!(argument, "charge" | "mtp" | "uac2" | "audio") => IpcRequest::Usb { mode: Some(match argument { "charge" => UsbMode::Charge, "mtp" => UsbMode::Mtp, _ => UsbMode::Audio }), adb: None },
        "usb.adb" if matches!(argument, "on" | "off") => IpcRequest::Usb { mode: None, adb: Some(argument == "on") },
        "ota.check" | "ota.status" | "ota.install" => IpcRequest::Ota { action: command.trim_start_matches("ota.").into() },
        "power.sleep" => IpcRequest::Power { action: PowerAction::Sleep },
        "power.wake" => IpcRequest::Power { action: PowerAction::Wake },
        "power.poweroff" => IpcRequest::Power { action: PowerAction::Poweroff },
        "power.reboot" => IpcRequest::Power { action: PowerAction::Reboot },
        "mode.normal" | "power.normal" => IpcRequest::Power { action: PowerAction::Normal },
        "mode.minimal" | "power.minimal" => IpcRequest::Power { action: PowerAction::Minimal },
        "mode.loader" | "power.loader" => IpcRequest::Power { action: PowerAction::Loader },
        _ => return Err(io::Error::new(io::ErrorKind::Unsupported, format!("no HAL contract for {command}")).into()),
    };
    Ok(request)
}

fn update_clock(ui: &E1ShellWindow) -> hw_hal::Result<()> {
    let seconds = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_secs();
    let seconds = libc::time_t::try_from(seconds)?;
    let mut time = std::mem::MaybeUninit::<libc::tm>::uninit();
    // SAFETY: both pointers are valid; localtime_r initializes tm on success.
    if unsafe { libc::localtime_r(&seconds, time.as_mut_ptr()) }.is_null() {
        return Err(io::Error::last_os_error().into());
    }
    let time = unsafe { time.assume_init() };
    ui.set_hour_text(format!("{:02}", time.tm_hour).into());
    ui.set_minute_text(format!("{:02}", time.tm_min).into());
    ui.set_clock_text(format!("{:02}:{:02}", time.tm_hour, time.tm_min).into());
    ui.set_weekday_text(["周日", "周一", "周二", "周三", "周四", "周五", "周六"][time.tm_wday as usize].into());
    ui.set_date_text(format!("{}月{}日", time.tm_mon + 1, time.tm_mday).into());
    Ok(())
}

fn subscription_worker(reply: Sender<Response>, stopping: Arc<AtomicBool>) {
    while !stopping.load(Ordering::Relaxed) {
        let result = (|| -> hw_hal::Result<()> {
            let mut subscription = hw_hal::Subscription::connect()?;
            while !stopping.load(Ordering::Relaxed) {
                match subscription.receive()? {
                    Some(IpcResponse::Event { event }) => { reply.send(Response::Event(event))?; }
                    Some(IpcResponse::Ok { .. }) => {
                        reply.send(Response::Status(hw_hal::control(&IpcRequest::Status)?))?;
                    }
                    Some(IpcResponse::Error { message }) => {
                        reply.send(Response::Error(message))?;
                        reply.send(Response::Status(hw_hal::control(&IpcRequest::Status)?))?;
                    }
                    None => {}
                }
            }
            Ok(())
        })();
        if let Err(error) = result {
            if reply.send(Response::Error(format!("System event stream: {error}"))).is_err() { break; }
        }
        for _ in 0..4 {
            if stopping.load(Ordering::Relaxed) { return; }
            std::thread::sleep(std::time::Duration::from_millis(250));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn pairing_passkey_preserves_all_six_digits() {
        assert_eq!(pairing_passkey(&json!("000042")), Some("000 042".into()));
        assert_eq!(pairing_passkey(&json!(42)), Some("000 042".into()));
        assert_eq!(pairing_passkey(&json!(1_000_000)), None);
    }

    #[test]
    fn library_row_displays_minimal_metadata_and_uses_the_folder_as_its_key() {
        let mut session: LibrarySession = serde_json::from_value(json!({
            "session_id": "MIN",
            "sample_rate_hz": 96000,
            "bits_per_sample": 24,
            "timestamps": {
                "started_utc": "2026-12-07T09:15:00.000Z",
                "ended_utc": "2026-12-07T10:17:03.000Z",
                "duration_ms": 3_723_000
            },
            "marks": [{"index": 1, "offset_ms": 100, "doa_deg": null}],
            "segments": {"processed": [], "raw_8ch": [{"file": "raw_0001.wav", "index": 1}]}
        })).unwrap();
        session.directory = e1_core::runtime::Paths::load().recordings().join("20261207_091500_MIN");
        assert_eq!(session_row(&session), Some(SessionRow {
            id: "20261207_091500_MIN".into(),
            title: "2026-12-07 09:15".into(),
            duration: "1:02:03".into(),
            badge: "WAV 8轨".into(),
            marks: 1,
        }));
    }
}
