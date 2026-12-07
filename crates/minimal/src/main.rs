mod controls;
mod device;
mod hud;
mod session;

use anyhow::{Context, Result, ensure};
use chrono::Utc;
use controls::{Action, Controls, State};
use device::{Backlight, Decimator, Led, Motor};
use hud::{Hud, Values};
use session::{Format, Session, Settings};
use e1_core::{linux, pcm};
use std::fs::{self, File};
use std::io;
use std::os::fd::AsRawFd;
use std::path::Path;
use std::process::ExitCode;
use std::time::{Duration, Instant};

fn recordings() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::State, "recordings") }
fn config_path() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::State, "recorder_config.json") }
fn legacy_config() -> &'static str { e1_core::runtime::fhs(e1_core::runtime::PathRoot::State, "minimal_rec.json") }

struct App {
    start: Instant,
    config: Settings,
    prefs_valid: bool,
    mounted: bool,
    keys: Vec<File>,
    motor: Option<Motor>,
    screen: Option<linux::Framebuffer>,
    backlight: Option<Backlight>,
    hud: Hud,
    control: Controls,
    state: State,
    codec_ready: bool,
    pcm: Option<pcm::Capture>,
    decimator: Decimator,
    session: Option<Session>,
    led: Option<Led>,
    led_retry: u64,
    dirty: bool,
    last_lit: bool,
    draw_at: u64,
    info_at: u64,
    battery: Option<u8>,
    remaining: Option<u64>,
    peak: u16,
    saved: bool,
    error: bool,
}

impl App {
    fn new() -> Result<Self> {
        let screen = match linux::Framebuffer::open() {
            Ok(screen) => Some(screen),
            Err(error) => {
                eprintln!("Minimal Mode /dev/fb0: {error:#}");
                None
            }
        };
        if screen.is_some() {
            linux::graphics_console();
        }
        let mut app = Self {
            start: Instant::now(),
            config: Settings::default(),
            prefs_valid: true,
            mounted: false,
            keys: vec![],
            motor: None,
            screen,
            backlight: Backlight::discover(),
            hud: Hud::new()?,
            control: Controls::new(0, Some(3000)),
            state: State::Idle,
            codec_ready: false,
            pcm: None,
            decimator: Decimator::new(),
            session: None,
            led: None,
            led_retry: 0,
            dirty: true,
            last_lit: false,
            draw_at: 0,
            info_at: 0,
            battery: device::battery(),
            remaining: None,
            peak: 0,
            saved: false,
            error: false,
        };
        app.redraw(0);
        app.update_backlight(0);
        Ok(app)
    }

    fn now(&self) -> u64 {
        self.start.elapsed().as_millis() as u64
    }
    fn capture_rate(&self) -> u32 {
        self.config.sample_rate_hz.max(48_000)
    }

    fn configure(&mut self) {
        device::peripherals_off();
        self.update_led(self.now());
        match device::data_mount() {
            Ok(()) => {
                self.mounted = true;
                if let Err(error) = fs::create_dir_all(recordings()) {
                    self.report(error.into());
                }
                let cfg = if Path::new(config_path()).exists() {
                    Path::new(config_path())
                } else {
                    Path::new(legacy_config())
                };
                match Settings::load(cfg) {
                    Ok(settings) => self.config = settings,
                    Err(error) => {
                        self.prefs_valid = false;
                        self.report(error);
                    }
                }
            }
            Err(error) => self.report(error),
        }
        self.control = Controls::new(
            self.now(),
            self.config.auto_blank.then_some(self.config.auto_blank_ms),
        );
        self.codec_ready = match pcm::codec(self.capture_rate()) {
            Ok(()) => true,
            Err(error) => {
                eprintln!("AC107 startup: {error:#}");
                false
            }
        };
        match device::keys() {
            Ok((keys, motor)) => {
                if keys.is_empty() {
                    eprintln!("Minimal Mode: no physical key devices found");
                }
                self.keys = keys;
                self.motor = motor;
            }
            Err(error) => eprintln!("Minimal Mode input: {error:#}"),
        }
        self.dirty = true;
        self.info_at = 0;
    }

    fn redraw(&mut self, now: u64) {
        if !self.control.lit || self.screen.is_none() {
            self.peak = 0;
            return;
        }
        if !self.dirty && self.last_lit && (self.state != State::Recording || now < self.draw_at) {
            return;
        }
        if now >= self.info_at {
            self.battery = device::battery();
            self.remaining = if self.mounted {
                device::remaining(self.config.sample_rate_hz)
            } else {
                None
            };
            self.info_at = now + 1000;
        }
        let (duration, marks) = self
            .session
            .as_ref()
            .map_or((0, 0), |s| (s.duration_ms(), s.marks()));
        self.hud.draw(&Values {
            battery: self.battery,
            recording: self.state == State::Recording,
            paused: self.state == State::Paused,
            saved: self.saved,
            error: self.error,
            duration_ms: duration,
            remaining_tenths: self.remaining,
            marks,
            sample_rate: self.config.sample_rate_hz,
            format: match self.config.audio_format {
                Format::Flac => "FLAC",
                Format::Wav => "WAV",
            },
            peak: self.peak,
        });
        if let Some(screen) = self.screen.as_mut() {
            screen.draw_canvas(&self.hud.pixels, hud::WIDTH, hud::HEIGHT);
        }
        self.draw_at = now + 125;
        self.dirty = false;
        self.peak = 0;
    }

    fn update_backlight(&mut self, now: u64) -> u64 {
        // Never issue FBIOBLANK: powering down the MCU-8080 VOP can hang capture.
        self.last_lit = self.control.lit;
        self.backlight.as_mut().map_or(u64::MAX, |backlight| {
            backlight.follow(self.control.lit, now)
        })
    }

    fn update_led(&mut self, now: u64) -> u64 {
        let wanted = match self.state {
            State::Idle => Led::Off,
            State::Recording => Led::Recording,
            State::Paused => Led::Paused,
        };
        if self.led == Some(wanted) {
            return u64::MAX;
        }
        if now >= self.led_retry {
            if device::led(wanted) {
                self.led = Some(wanted);
                return u64::MAX;
            }
            self.led_retry = now + 100;
        }
        self.led_retry
    }

    fn report(&mut self, error: anyhow::Error) {
        eprintln!("Minimal Mode: {error:#}");
        self.error = true;
        self.dirty = true;
    }

    fn play(&mut self) -> Result<()> {
        if self.state == State::Recording {
            self.pcm = None;
            self.state = State::Paused;
            self.session
                .as_mut()
                .context("missing active session")?
                .event("pause", Utc::now())?;
            return Ok(());
        }
        ensure!(self.mounted, "recording storage not mounted");
        ensure!(self.prefs_valid, "invalid recorder configuration");
        if !self.codec_ready {
            pcm::codec(self.capture_rate())?;
            self.codec_ready = true;
        }
        let capture = pcm::Capture::open(self.capture_rate()).context("AC107 PCM capture")?;
        if let Some(session) = self.session.as_mut() {
            session.event("resume", Utc::now())?;
        } else {
            self.session = Some(Session::start(
                Path::new(recordings()),
                self.config,
                Utc::now(),
                self.battery,
            )?);
        }
        self.decimator = Decimator::new();
        self.pcm = Some(capture);
        self.state = State::Recording;
        Ok(())
    }

    fn stop(&mut self) -> Result<()> {
        // Close capture before committing the final segment; screen fade and
        // suspension never call this while recording.
        self.pcm = None;
        self.state = State::Idle;
        if let Some(session) = self.session.take() {
            session.finish(Utc::now(), device::battery())?;
            self.saved = true;
        }
        Ok(())
    }

    fn record_samples(&mut self) -> Result<()> {
        let Some(device) = self.pcm.as_mut() else {
            return Ok(());
        };
        let bytes = match device.read() {
            Ok(bytes) => bytes,
            Err(error) => {
                self.stop()?;
                return Err(error).context("read AC107 capture");
            }
        };
        let bytes = if self.config.sample_rate_hz == 16_000 {
            self.decimator.apply(bytes)
        } else {
            bytes
        };
        if self.control.lit {
            for sample in bytes.chunks_exact(3) {
                self.peak = self
                    .peak
                    .max(i16::from_le_bytes([sample[1], sample[2]]).unsigned_abs());
            }
        }
        if let Err(error) = self
            .session
            .as_mut()
            .context("missing active session")?
            .append(bytes)
        {
            // A failed write may have partially reached disk. Leave .partial
            // for inspection; do not advertise it as a complete session segment.
            self.pcm = None;
            self.session = None;
            self.state = State::Idle;
            return Err(error).context("write recording segment");
        }
        Ok(())
    }

    fn suspend(&mut self) -> Result<()> {
        if let Some(backlight) = self.backlight.as_mut() {
            backlight.dark();
        }
        device::led(Led::Off);
        self.led = None;
        // Capture is always closed before suspend, including in paused state.
        unsafe {
            libc::sync();
        }
        let result = fs::write("/sys/power/state", "mem\n").context("suspend mem");
        self.codec_ready = false;
        self.control.resume(self.now());
        self.dirty = true;
        result
    }

    fn shutdown(&mut self, normal: bool) -> Result<()> {
        self.stop()?;
        if normal {
            device::env_normal()?;
        }
        unsafe {
            libc::sync();
        }
        if self.mounted {
            linux::unmount("/data")?;
            self.mounted = false;
        }
        if let Some(backlight) = self.backlight.as_mut() {
            backlight.dark();
        }
        device::led(Led::Off);
        self.led = None;
        linux::reboot(
            if normal {
                libc::LINUX_REBOOT_CMD_RESTART
            } else {
                libc::LINUX_REBOOT_CMD_POWER_OFF
            },
            None,
        )
    }

    fn mark(&mut self) -> Result<()> {
        self.session
            .as_mut()
            .context("missing active session")?
            .mark(Utc::now())?;
        if let Some(motor) = self.motor.as_mut() {
            motor.pulse();
        }
        Ok(())
    }

    fn action(&mut self, action: Action) {
        if action == Action::None {
            return;
        }
        self.error = false;
        if action == Action::Record {
            self.saved = false;
        }
        let result = match action {
            Action::None => return,
            Action::Record => self.play(),
            Action::Mark => self.mark(),
            Action::Stop => self.stop(),
            Action::Suspend => self.suspend(),
            Action::Normal => self.shutdown(true),
            Action::Poweroff => self.shutdown(false),
        };
        if let Err(error) = result {
            self.report(error);
        }
        self.control.light(self.now());
        self.dirty = true;
    }

    fn event_loop(&mut self) -> ! {
        let mut fds = Vec::with_capacity(9);
        loop {
            let now = self.now();
            let action = self.control.tick(self.state, now);
            self.action(action);
            self.redraw(now);
            let fade = self.update_backlight(now);
            let led = self.update_led(now);
            let redraw =
                if self.control.lit && self.state == State::Recording && self.screen.is_some() {
                    self.draw_at
                } else {
                    u64::MAX
                };
            let deadline = self
                .control
                .deadline(self.state)
                .min(fade)
                .min(led)
                .min(redraw);
            let ms = if deadline == u64::MAX {
                -1
            } else {
                deadline.saturating_sub(self.now()).min(i32::MAX as u64) as i32
            };
            fds.clear();
            fds.extend(self.keys.iter().map(|f| libc::pollfd {
                fd: f.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            }));
            if let Some(capture) = &self.pcm {
                fds.push(libc::pollfd {
                    fd: capture.as_raw_fd(),
                    events: libc::POLLIN,
                    revents: 0,
                });
            }
            if let Err(error) =
                linux::cvt(unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, ms) })
            {
                if error.kind() != io::ErrorKind::Interrupted {
                    self.report(error.into());
                    std::thread::sleep(Duration::from_millis(100));
                }
                continue;
            }
            if fds
                .get(self.keys.len())
                .is_some_and(|poll| poll.revents != 0)
                && let Err(error) = self.record_samples()
            {
                self.report(error);
                self.control.light(self.now());
            }
            for (index, poll) in fds.iter().take(self.keys.len()).enumerate() {
                if poll.revents & libc::POLLIN == 0 {
                    continue;
                }
                while let Ok(event) = device::read_key(&mut self.keys[index]) {
                    if event.kind != 1 {
                        continue;
                    }
                    let action = self
                        .control
                        .key(event.code, event.value, self.state, self.now());
                    self.action(action);
                }
            }
        }
    }
}

fn main() -> ExitCode {
    if unsafe { libc::getpid() } != 1 {
        eprintln!("minimal must run as PID 1");
        return ExitCode::from(2);
    }
    device::fs_init();
    match App::new() {
        Ok(mut app) => {
            app.configure();
            app.event_loop();
        }
        Err(error) => {
            eprintln!("Minimal Mode initialization: {error:#}");
            // Returning from PID 1 would panic Linux. Keep the error visible.
            loop {
                std::thread::sleep(Duration::from_secs(60));
            }
        }
    }
}
