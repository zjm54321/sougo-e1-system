//! Dual-target SystemUI: interactive desktop, or direct Linux fbdev/evdev.

use std::env;
use std::path::PathBuf;
use std::process::ExitCode;

use slint::ComponentHandle;
use e1_ui::hw_hal;
use e1_ui::runtime::Runtime;
use e1_ui::{ALL_SCREENS, E1ShellWindow, apply_preview_fixtures, apply_wear_theme_and_rings, render_all_screens_to_dir};

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("SystemUI: {error}");
            ExitCode::FAILURE
        }
    }
}

fn run() -> hw_hal::Result<()> {
    let mut args = env::args().skip(1);
    let mut render_dir = None;
    let mut screen = 0;
    let mut fbdev = false;
    let mut desktop = false;
    let mut preview = false;
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--render-dir" => {
                render_dir = Some(PathBuf::from(args.next().ok_or("--render-dir requires a path")?));
            }
            "--screen" => {
                screen = args.next().ok_or("--screen requires 0..7 or 9..15")?.parse::<i32>()?;
                if !ALL_SCREENS.iter().any(|spec| spec.index == screen) { return Err("--screen requires 0..7 or 9..15".into()); }
            }
            "--fbdev" => fbdev = true,
            "--desktop" => desktop = true,
            "--preview" => { preview = true; desktop = true; }
            "-h" | "--help" => {
                println!("E1 Wear OS 6/7 SystemUI\n\
                    --fbdev                 Linux /dev/fb0 + evdev (no display server)\n\
                    --desktop               Force interactive winit desktop\n\
                    --preview               Desktop with isolated preview fixtures (no IPC)\n\
                    --screen <0..7|9..15>   Initial screen (15 screens; ID 8 reserved)\n\
                    --render-dir <PATH>     Offscreen 320x320 PNG gallery\n\
                    Without DISPLAY/WAYLAND_DISPLAY Linux automatically uses fbdev.");
                return Ok(());
            }
            _ => return Err(format!("unknown argument {arg}").into()),
        }
    }
    if fbdev && desktop { return Err("--fbdev and --desktop are mutually exclusive".into()); }
    if let Some(dir) = render_dir {
        let files = render_all_screens_to_dir(&dir).map_err(|error| error.to_string())?;
        println!("Rendered {} screens into {}", files.len(), dir.display());
        return Ok(());
    }
    if !desktop && cfg!(target_os = "linux") && env::var_os("DISPLAY").is_none_or(|value| value.is_empty()) && env::var_os("WAYLAND_DISPLAY").is_none_or(|value| value.is_empty()) {
        fbdev = true;
    }
    if fbdev {
        #[cfg(all(target_os = "linux", feature = "fbdev"))]
        return run_fbdev(screen);
        #[cfg(not(all(target_os = "linux", feature = "fbdev")))]
        return Err("fbdev requires Linux and the fbdev Cargo feature".into());
    }
    #[cfg(feature = "desktop")]
    return run_desktop(screen, preview);
    #[cfg(not(feature = "desktop"))]
    Err("desktop backend is disabled; use --fbdev or --render-dir".into())
}

fn create_ui(screen: i32, preview: bool) -> hw_hal::Result<E1ShellWindow> {
    let ui = E1ShellWindow::new()?;
    if preview { apply_preview_fixtures(&ui); }
    ui.set_active_screen(screen);
    apply_wear_theme_and_rings(&ui, 0);
    Ok(ui)
}

#[cfg(feature = "desktop")]
fn run_desktop(screen: i32, preview: bool) -> hw_hal::Result<()> {
    let ui = create_ui(screen, preview)?;
    let runtime = Runtime::new(&ui, !preview)?;
    let timer = slint::Timer::default();
    let weak = ui.as_weak();
    let mut previous = std::time::Instant::now();
    timer.start(slint::TimerMode::Repeated, std::time::Duration::from_nanos(1_000_000_000 / 60), move || {
        if let Some(ui) = weak.upgrade() {
            let now = std::time::Instant::now();
            if let Err(error) = runtime.borrow_mut().tick(&ui, now.duration_since(previous).as_secs_f32()) { eprintln!("Desktop frame: {error}"); }
            previous = now;
        }
    });
    ui.run()?;
    Ok(())
}

#[cfg(all(target_os = "linux", feature = "fbdev"))]
fn run_fbdev(screen: i32) -> hw_hal::Result<()> {
    use slint::platform::{PointerEventButton, WindowEvent};
    use e1_ui::fbdev_backend::{self, Input};
    let window = fbdev_backend::install()?;
    let ui = create_ui(screen, false)?;
    let runtime = Runtime::new(&ui, true)?;
    runtime.borrow_mut().battery_changed();
    ui.show()?;
    // This timer supplies a bounded telemetry deadline while the backend otherwise
    // sleeps on evdev/netlink. It does not poll battery or LEDs.
    let timer = slint::Timer::default();
    timer.start(slint::TimerMode::Repeated, std::time::Duration::from_millis(50), || {});
    let frame_runtime = runtime.clone();
    let input_ui = ui.clone_strong();
    let input_window = window.clone();
    let mut pointer_down = false;
    fbdev_backend::run_loop(window, move |seconds, inputs| {
        let mut runtime = frame_runtime.borrow_mut();
        runtime.sync_inputs(inputs)?;
        runtime.tick(&ui, seconds)
    }, move |input| {
        let mut runtime = runtime.borrow_mut();
        match input {
            Input::PowerSupplyChanged => runtime.battery_changed(),
            Input::Key { code, down, repeat } => runtime.key(&input_ui, code, down, repeat),
            Input::Touch { phase, position, contacts } => {
                runtime.touch(&input_ui, phase, position, contacts);
                let point = slint::LogicalPosition::new(position.x, position.y);
                if runtime.owns_touch() {
                    if pointer_down {
                        // Move outside before releasing so a navigation drag cannot
                        // activate the child button which received the initial press.
                        input_window.dispatch_event(WindowEvent::PointerMoved { position: slint::LogicalPosition::new(-100.0, -100.0) });
                        input_window.dispatch_event(WindowEvent::PointerReleased { position: slint::LogicalPosition::new(-100.0, -100.0), button: PointerEventButton::Left });
                        pointer_down = false;
                    }
                } else {
                    match phase {
                        0 => {
                            input_window.dispatch_event(WindowEvent::PointerPressed { position: point, button: PointerEventButton::Left });
                            pointer_down = true;
                        }
                        1 if pointer_down => input_window.dispatch_event(WindowEvent::PointerMoved { position: point }),
                        2 if pointer_down => {
                            input_window.dispatch_event(WindowEvent::PointerReleased { position: point, button: PointerEventButton::Left });
                            pointer_down = false;
                        }
                        _ => {}
                    }
                }
            }
        }
    })?;
    Ok(())
}
