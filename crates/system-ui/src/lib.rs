//! E1 Wear OS 6 Material 3 Expressive UI library.
//!
//! Built on Slint 1.19.1 + official Slint Material Components 1.1 (`@material`, MIT).
//! Supports both headless offscreen software rendering (320×320 PNG export via
//! `MinimalSoftwareWindow`) and live interactive desktop preview.

pub mod squircle;
pub mod motion;
pub mod gesture;
pub mod hw_hal;
pub mod runtime;
mod preview;
pub use preview::apply_preview_fixtures;
#[cfg(all(target_os = "linux", feature = "fbdev"))]
pub mod fbdev_backend;

use std::fs::{self, File};
use std::io::BufWriter;
use std::path::Path;
use std::rc::Rc;

use slint::platform::software_renderer::{MinimalSoftwareWindow, RepaintBufferType};
use slint::{ComponentHandle, Image, PhysicalSize, Rgb8Pixel, Rgba8Pixel, SharedPixelBuffer};

use crate::squircle::SquircleTrack;

slint::include_modules!();

/// Approved logical design dimensions; fbdev queries physical dimensions at runtime.
pub const DISPLAY_WIDTH: u32 = 320;
pub const DISPLAY_HEIGHT: u32 = 320;

/// Metadata describing the production screens exported for visual verification.
#[derive(Debug, Clone, Copy)]
pub struct ScreenSpec {
    pub index: i32,
    pub filename: &'static str,
    pub title: &'static str,
    pub subtitle: &'static str,
}

pub const ALL_SCREENS: [ScreenSpec; 15] = [
    ScreenSpec {
        index: 0,
        filename: "01_watchface.png",
        title: "01 · 表盘 (方圆形电量外圈)",
        subtitle: "Wear OS 6/7 Squircle 电量外圈 + Big Time 表达型数字 + 圆形电量组件",
    },
    ScreenSpec {
        index: 1,
        filename: "02_quick_settings.png",
        title: "02 · 快捷控制中心 (Wear OS 7)",
        subtitle: "6 枚宽胶囊→方圆形形变图标磁贴 + Wear OS 7 加粗分段亮度条 + 底部三态硬件图标栏",
    },
    ScreenSpec {
        index: 2,
        filename: "03_app_launcher.png",
        title: "03 · 应用列表 (TransformingLazyColumn)",
        subtitle: "无边框 5 应用药丸启动器 + 彩色圆形图标徽章 + 边缘滚动条（零 iOS 箭头）",
    },
    ScreenSpec {
        index: 3,
        filename: "04_recorder_main.png",
        title: "04 · 普通模式录音机 (DOA 声源环)",
        subtitle: "方圆形外圈 DOA 声源光晕 + 纯黑无边框波形与 M1~M3 + 贴边 EdgeButton 状态栏",
    },
    ScreenSpec {
        index: 4,
        filename: "05_recorder_minimal_cfg.png",
        title: "05 · 录音设置与极简默认参数",
        subtitle: "无边框 WearSegmentedPills (96k/48k/16k & 8轨/降噪/双份) + WearSwitchButton",
    },
    ScreenSpec {
        index: 5,
        filename: "06_minimal_pixel.png",
        title: "06 · 像素风纯按键极简模式",
        subtitle: "Ark Pixel 12px 像素字体 · 零触控按钮 · 物理键图例 · 20段像素 VU 表",
    },
    ScreenSpec {
        index: 6,
        filename: "07_remote_config.png",
        title: "07 · 无线遥控入口配置页",
        subtitle: "无边框 5 键映射药丸组 + WearSwitchButton 触控板开关 + 方圆贴边 EdgeButton 进入遥控",
    },
    ScreenSpec {
        index: 7,
        filename: "08_remote_trackpad.png",
        title: "08 · 无线遥控独占触控板运行态",
        subtitle: "方圆锁边环 + 全内域无缝点阵触控画布与波纹光标 + 贴边 EdgeButton 双击退出",
    },
    ScreenSpec {
        index: 9,
        filename: "10_power_menu.png",
        title: "10 · 2×2 电源菜单",
        subtitle: "Material 3 Expressive 无标题四宫格 (休眠 / 关机 / 重启 / 高级)",
    },
    ScreenSpec { index: 10, filename: "11_settings.png", title: "11 · 设置", subtitle: "8-section Wear OS Settings" },
    ScreenSpec { index: 11, filename: "12_library.png", title: "12 · 录音库", subtitle: "Hi-Res FLAC sessions · playback · marks" },
    ScreenSpec { index: 12, filename: "13_pc_audio.png", title: "13 · 电脑音频", subtitle: "24-bit UAC2 / Bluetooth HFP" },
    ScreenSpec { index: 13, filename: "14_notifications.png", title: "14 · 通知", subtitle: "Pull-up notification drawer" },
    ScreenSpec { index: 14, filename: "15_status_tile.png", title: "15 · 状态磁贴", subtitle: "Battery · recording · storage" },
    ScreenSpec { index: 15, filename: "16_shortcuts_tile.png", title: "16 · 快捷磁贴", subtitle: "Expressive quick-launch tiles" },
];

/// Primary HCT accent RGB for each of the 3 Wear OS 6 single-seed palettes.
pub fn palette_accent_rgb(palette_index: i32) -> [u8; 3] {
    match palette_index {
        1 => [0xA6, 0xDA, 0xB5], // Sage Green
        2 => [0xD0, 0xBC, 0xFF], // Lavender
        _ => [0xA8, 0xC7, 0xFA], // Pixel Blue (default)
    }
}

/// Helper to build a `slint::Image` from RGBA8 bytes.
fn rgba_to_slint_image(rgba: Vec<u8>, width: u32, height: u32) -> Image {
    let buf = SharedPixelBuffer::<Rgba8Pixel>::clone_from_slice(&rgba, width, height);
    Image::from_rgba8(buf)
}

/// Apply Wear OS 6/7 Pure OLED HCT palette to `@wear-m3` `WearPalette`
/// and regenerate all 3 supersampled squircle perimeter ring layers.
pub fn apply_wear_theme_and_rings(ui: &E1ShellWindow, palette_index: i32) {
    ui.global::<WearPalette>().set_palette_index(palette_index);

    let accent = palette_accent_rgb(palette_index);
    let track = SquircleTrack::default();

    let bat_pct = ui.get_battery_pct().clamp(0, 100) as f32 / 100.0;
    let doa_deg = ui.get_doa_angle_deg();

    let watch_rgba = track.render_battery_ring_rgba(bat_pct, accent);
    let doa_rgba = track.render_doa_ring_rgba(doa_deg, accent);
    let remote_rgba = track.render_remote_lock_ring_rgba(accent);

    ui.set_watch_ring_img(rgba_to_slint_image(watch_rgba, DISPLAY_WIDTH, DISPLAY_HEIGHT));
    ui.set_doa_ring_img(rgba_to_slint_image(doa_rgba, DISPLAY_WIDTH, DISPLAY_HEIGHT));
    ui.set_remote_ring_img(rgba_to_slint_image(
        remote_rgba,
        DISPLAY_WIDTH,
        DISPLAY_HEIGHT,
    ));
}

/// Wire interactive callbacks (palette switching, ring regeneration) on the shell window.
pub fn wire_shell_callbacks(ui: &E1ShellWindow) {
    let weak = ui.as_weak();
    ui.on_palette_changed(move |idx| {
        if let Some(app) = weak.upgrade() {
            apply_wear_theme_and_rings(&app, idx);
        }
    });
}

/// Minimal headless Slint platform using `MinimalSoftwareWindow` so screenshots
/// render cleanly with ZERO GPU / Wayland / X11 display requirements.
struct HeadlessSoftwarePlatform {
    window: Rc<MinimalSoftwareWindow>,
}

impl slint::platform::Platform for HeadlessSoftwarePlatform {
    fn create_window_adapter(
        &self,
    ) -> Result<Rc<dyn slint::platform::WindowAdapter>, slint::PlatformError> {
        Ok(self.window.clone())
    }
}

/// Render all screens to exact `320×320` PNG files in `out_dir` plus an
/// interactive HTML visual gallery (`index.html`) for side-by-side PC inspection.
pub fn render_all_screens_to_dir(out_dir: &Path) -> Result<Vec<String>, Box<dyn std::error::Error>> {
    fs::create_dir_all(out_dir)?;

    let sw_window = MinimalSoftwareWindow::new(RepaintBufferType::NewBuffer);
    sw_window.set_size(PhysicalSize::new(DISPLAY_WIDTH, DISPLAY_HEIGHT));

    slint::platform::set_platform(Box::new(HeadlessSoftwarePlatform {
        window: sw_window.clone(),
    }))
    .map_err(|e| format!("failed to install headless software platform: {e:?}"))?;

    let ui = E1ShellWindow::new()?;
    apply_preview_fixtures(&ui);
    apply_wear_theme_and_rings(&ui, 0);
    wire_shell_callbacks(&ui);
    ui.show()?;

    let mut rendered_files = Vec::with_capacity(ALL_SCREENS.len());
    let mut pixel_buf = vec![Rgb8Pixel::new(0, 0, 0); (DISPLAY_WIDTH * DISPLAY_HEIGHT) as usize];

    for spec in ALL_SCREENS {
        ui.set_active_screen(spec.index);
        ui.set_show_volume_hud(false);

        // Pump Slint timers/animations & request full repaint into our 320x320 buffer
        slint::platform::update_timers_and_animations();
        sw_window.request_redraw();
        sw_window.draw_if_needed(|renderer| {
            renderer.render(&mut pixel_buf, DISPLAY_WIDTH as usize);
        });

        let png_path = out_dir.join(spec.filename);
        write_rgb_png(&png_path, DISPLAY_WIDTH, DISPLAY_HEIGHT, &pixel_buf)?;
        rendered_files.push(png_path.to_string_lossy().into_owned());
    }

    write_preview_gallery_html(out_dir)?;
    Ok(rendered_files)
}

fn write_rgb_png(
    path: &Path,
    width: u32,
    height: u32,
    pixels: &[Rgb8Pixel],
) -> Result<(), Box<dyn std::error::Error>> {
    let file = File::create(path)?;
    let w = BufWriter::new(file);
    let mut encoder = png::Encoder::new(w, width, height);
    encoder.set_color(png::ColorType::Rgba);
    encoder.set_depth(png::BitDepth::Eight);
    let mut writer = encoder.write_header()?;

    let mut raw = Vec::with_capacity(pixels.len() * 4);
    for px in pixels {
        raw.push(px.r);
        raw.push(px.g);
        raw.push(px.b);
        raw.push(255);
    }
    writer.write_image_data(&raw)?;
    Ok(())
}

fn write_preview_gallery_html(out_dir: &Path) -> Result<(), Box<dyn std::error::Error>> {
    let mut cards = String::new();
    for spec in ALL_SCREENS {
        cards.push_str(&format!(
            r#"
      <article class="card">
        <div class="bezel">
          <img src="{file}" width="320" height="320" alt="{title}" />
        </div>
        <h2>{title}</h2>
        <p>{subtitle}</p>
      </article>"#,
            file = spec.filename,
            title = spec.title,
            subtitle = spec.subtitle
        ));
    }

    let html = format!(
        r#"<!DOCTYPE html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>E1 — Slint 1.19 + Official Material 3 Expressive (320×320)</title>
  <style>
    :root {{ color-scheme: dark; }}
    * {{ box-sizing: border-box; }}
    body {{
      margin: 0;
      padding: 36px 28px 64px;
      background: #090b10;
      color: #e3e6ee;
      font-family: "Microsoft YaHei", "Source Han Sans SC", system-ui, sans-serif;
    }}
    header {{
      max-width: 1480px;
      margin: 0 auto 32px;
      display: flex;
      flex-wrap: wrap;
      justify-content: space-between;
      align-items: baseline;
      gap: 12px;
      border-bottom: 1px solid #1e222d;
      padding-bottom: 18px;
    }}
    h1 {{ margin: 0; font-size: 24px; font-weight: 700; color: #f4f6fb; }}
    .meta {{ color: #9aa3b5; font-size: 13px; }}
    .badge {{
      display: inline-block;
      background: #004a77;
      color: #d3e3fd;
      padding: 4px 11px;
      border-radius: 999px;
      font-size: 12px;
      font-weight: 600;
      margin-left: 8px;
    }}
    .grid {{
      max-width: 1480px;
      margin: 0 auto;
      display: grid;
      grid-template-columns: repeat(auto-fill, minmax(344px, 1fr));
      gap: 28px;
    }}
    .card {{
      background: #11141c;
      border: 1px solid #1f2431;
      border-radius: 26px;
      padding: 18px 16px 16px;
      display: flex;
      flex-direction: column;
      align-items: center;
      text-align: center;
    }}
    .bezel {{
      width: 320px;
      height: 320px;
      border-radius: 38px;
      overflow: hidden;
      background: #000;
      box-shadow: 0 0 0 4px #1d212c, 0 18px 40px rgba(0,0,0,0.65);
    }}
    .bezel img {{
      display: block;
      width: 320px;
      height: 320px;
      image-rendering: pixelated;
    }}
    .card h2 {{
      margin: 14px 0 6px;
      font-size: 15px;
      font-weight: 700;
      color: #eef2fa;
    }}
    .card p {{
      margin: 0;
      font-size: 12px;
      line-height: 1.5;
      color: #939cad;
    }}
  </style>
</head>
<body>
  <header>
    <div>
      <h1>E1 · Wear OS 6/7 Material 3 Expressive 预览 <span class="badge">Slint 1.19.1 + @wear-m3</span></h1>
    </div>
    <div class="meta">320×320 OLED 原生像素导出 · 方圆形外圈进度条 &amp; DOA 声源光晕</div>
  </header>
  <main class="grid">{cards}
  </main>
</body>
</html>
"#
    );

    fs::write(out_dir.join("index.html"), html)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn renders_all_screens_at_exact_320x320_png() {
        let tmp = tempfile::tempdir().expect("test output directory");
        let paths = render_all_screens_to_dir(tmp.path()).expect("headless render must succeed");
        assert_eq!(paths.len(), ALL_SCREENS.len());

        for spec in ALL_SCREENS {
            let p = tmp.path().join(spec.filename);
            assert!(p.exists(), "missing rendered PNG: {}", p.display());
            let decoder = png::Decoder::new(File::open(&p).unwrap());
            let reader = decoder.read_info().unwrap();
            let info = reader.info();
            assert_eq!(info.width, DISPLAY_WIDTH, "{} width mismatch", spec.filename);
            assert_eq!(
                info.height, DISPLAY_HEIGHT,
                "{} height mismatch",
                spec.filename
            );
        }
        assert!(tmp.path().join("index.html").exists());
    }
}
