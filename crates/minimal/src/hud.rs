//! Framebuffer port of the 320×320 `06_minimal_pixel` layout.
// Logical artwork canvas, scaled to the discovered framebuffer by draw_canvas.
pub const WIDTH: usize = 320;
pub const HEIGHT: usize = 320;
use std::collections::BTreeMap;
use ttf_parser::{Face, OutlineBuilder};

const FONT: &[u8] = include_bytes!("../assets/ark-pixel-12px.ttf");
const WHITE: u32 = 0xf5f7fa;
const SILVER: u32 = 0xa4aebe;
const DIM: u32 = 0x5d6675;
const RED: u32 = 0xff3b30;
const AMBER: u32 = 0xffca28;
const GREEN: u32 = 0x38e08e;

#[derive(Clone, Copy)]
enum Anchor {
    Left,
    Center,
    Right,
}

#[derive(Default)]
struct Outline {
    first: (f32, f32),
    last: (f32, f32),
    edges: Vec<((f32, f32), (f32, f32))>,
}

impl OutlineBuilder for Outline {
    fn move_to(&mut self, x: f32, y: f32) {
        self.first = (x, y);
        self.last = (x, y);
    }
    fn line_to(&mut self, x: f32, y: f32) {
        self.edges.push((self.last, (x, y)));
        self.last = (x, y);
    }
    fn quad_to(&mut self, a: f32, b: f32, x: f32, y: f32) {
        let p = self.last;
        for i in 1..=8 {
            let t = i as f32 / 8.0;
            let s = 1.0 - t;
            self.line_to(
                s * s * p.0 + 2.0 * s * t * a + t * t * x,
                s * s * p.1 + 2.0 * s * t * b + t * t * y,
            );
        }
    }
    fn curve_to(&mut self, a: f32, b: f32, c: f32, d: f32, x: f32, y: f32) {
        let p = self.last;
        for i in 1..=8 {
            let t = i as f32 / 8.0;
            let s = 1.0 - t;
            self.line_to(
                s * s * s * p.0 + 3.0 * s * s * t * a + 3.0 * s * t * t * c + t * t * t * x,
                s * s * s * p.1 + 3.0 * s * s * t * b + 3.0 * s * t * t * d + t * t * t * y,
            );
        }
    }
    fn close(&mut self) {
        self.line_to(self.first.0, self.first.1);
    }
}

struct Glyph {
    advance: i32,
    pixels: Vec<(i32, i32)>,
}

fn glyph(font: &Face<'_>, c: char, size: u8) -> Glyph {
    let scale = f32::from(size) / f32::from(font.units_per_em());
    let Some(id) = font.glyph_index(c).or_else(|| font.glyph_index('?')) else {
        return Glyph {
            advance: i32::from(size) / 2,
            pixels: vec![],
        };
    };
    let advance = (f32::from(font.glyph_hor_advance(id).unwrap_or(0)) * scale).round() as i32;
    let mut pixels = Vec::new();
    let mut outline = Outline::default();
    if let Some(bounds) = font.outline_glyph(id, &mut outline) {
        let origin = f32::from(font.ascender()) * scale;
        let x0 = (f32::from(bounds.x_min) * scale).floor() as i32;
        let x1 = (f32::from(bounds.x_max) * scale).ceil() as i32;
        let y0 = (origin - f32::from(bounds.y_max) * scale).floor() as i32;
        let y1 = (origin - f32::from(bounds.y_min) * scale).ceil() as i32;
        for y in y0..y1 {
            let at_y = (origin - y as f32 - 0.5) / scale;
            let mut crossings = Vec::new();
            for &((ax, ay), (bx, by)) in &outline.edges {
                if (ay <= at_y && by > at_y) || (by <= at_y && ay > at_y) {
                    let x = (ax + (bx - ax) * (at_y - ay) / (by - ay)) * scale;
                    crossings.push((x, if ay < by { 1 } else { -1 }));
                }
            }
            crossings.sort_by(|a, b| a.0.total_cmp(&b.0));
            let mut winding = 0i32;
            let mut edges = crossings.into_iter().peekable();
            for x in x0..x1 {
                while edges.peek().is_some_and(|cross| cross.0 <= x as f32 + 0.5) {
                    if let Some((_, step)) = edges.next() {
                        winding += step;
                    }
                }
                if winding != 0 {
                    pixels.push((x, y));
                }
            }
        }
    }
    Glyph { advance, pixels }
}

pub struct Hud {
    pub pixels: Vec<u32>,
    font: Face<'static>,
    glyphs: BTreeMap<(char, u8), Glyph>,
}

pub struct Values {
    pub battery: Option<u8>,
    pub recording: bool,
    pub paused: bool,
    pub saved: bool,
    pub error: bool,
    pub duration_ms: u64,
    pub remaining_tenths: Option<u64>,
    pub marks: usize,
    pub sample_rate: u32,
    pub format: &'static str,
    pub peak: u16,
}

impl Hud {
    pub fn new() -> anyhow::Result<Self> {
        let font = Face::parse(FONT, 0).map_err(|e| anyhow::anyhow!("Ark Pixel font: {e:?}"))?;
        Ok(Self {
            pixels: vec![0; HEIGHT * WIDTH],
            font,
            glyphs: BTreeMap::new(),
        })
    }
    fn rect(&mut self, x: i32, y: i32, w: i32, h: i32, color: u32) {
        let left = x.clamp(0, WIDTH as i32) as usize;
        let right = (x + w).clamp(0, WIDTH as i32) as usize;
        if left >= right {
            return;
        }
        for row in y.max(0)..(y + h).min(HEIGHT as i32) {
            let i = row as usize * WIDTH;
            self.pixels[i + left..i + right].fill(color);
        }
    }
    fn panel(&mut self, (x, y, w, h): (i32, i32, i32, i32), fill: u32, border: u32) {
        self.rect(x, y, w, h, border);
        self.rect(x + 2, y + 2, w - 4, h - 4, fill);
    }
    fn cache(&mut self, c: char, size: u8) -> &Glyph {
        self.glyphs
            .entry((c, size))
            .or_insert_with(|| glyph(&self.font, c, size))
    }
    fn width(&mut self, text: &str, size: u8) -> i32 {
        text.chars().map(|c| self.cache(c, size).advance).sum()
    }
    fn text(&mut self, x: i32, y: i32, text: &str, size: u8, color: u32, anchor: Anchor) {
        let width = self.width(text, size);
        let mut pen = match anchor {
            Anchor::Left => x,
            Anchor::Center => x - width / 2,
            Anchor::Right => x - width,
        };
        for c in text.chars() {
            // Glyphs were preloaded by width; split the cache and pixel borrows.
            if let Some(glyph) = self.glyphs.get(&(c, size)) {
                for &(gx, gy) in &glyph.pixels {
                    let (px, py) = (pen + gx, y + gy);
                    if (0..WIDTH as i32).contains(&px) && (0..HEIGHT as i32).contains(&py) {
                        self.pixels[py as usize * WIDTH + px as usize] = color;
                    }
                }
                pen += glyph.advance;
            }
        }
    }

    pub fn draw(&mut self, data: &Values) {
        self.pixels.fill(0);
        self.panel((6, 6, 308, 308), 0x000000, 0x2a303c);
        self.rect(20, 24, 3, 8, WHITE);
        self.rect(25, 18, 3, 14, RED);
        self.rect(30, 21, 3, 11, WHITE);
        self.text(40, 18, "极简模式", 14, WHITE, Anchor::Left);
        let bat = data
            .battery
            .map_or_else(|| "--%".into(), |n| format!("{n}%"));
        self.text(266, 18, &bat, 14, WHITE, Anchor::Right);
        self.panel((272, 19, 24, 12), 0, WHITE);
        self.rect(296, 22, 3, 6, WHITE);
        if let Some(pct) = data.battery {
            self.rect(
                275,
                22,
                (18 * i32::from(pct) / 100).max(2),
                6,
                if pct > 20 { GREEN } else { RED },
            );
        }
        self.rect(16, 42, 288, 2, 0x262c38);

        let (label, accent) = if data.error {
            ("录音异常", RED)
        } else if data.recording {
            ("录音中", RED)
        } else if data.paused {
            ("已暂停", AMBER)
        } else if data.saved {
            ("已保存", GREEN)
        } else {
            ("待机", DIM)
        };
        self.panel((84, 58, 152, 30), 0x101218, accent);
        let label_width = self.width(label, 16);
        let badge_x = (WIDTH as i32 - label_width - 18) / 2;
        self.rect(badge_x, 68, 10, 10, accent);
        self.text(badge_x + 18, 63, label, 16, WHITE, Anchor::Left);

        let sec = data.duration_ms / 1000;
        let timer = format!("{:02}:{:02}:{:02}", sec / 3600, sec / 60 % 60, sec % 60);
        let mut at = (WIDTH as i32 - self.width(&timer, 48)) / 2;
        for ch in timer.chars() {
            let mut buf = [0; 4];
            let c = ch.encode_utf8(&mut buf);
            self.text(
                at,
                101,
                c,
                48,
                if ch == ':' {
                    if data.recording { RED } else { AMBER }
                } else {
                    WHITE
                },
                Anchor::Left,
            );
            at += self.width(c, 48);
        }
        self.panel((22, 170, 276, 22), 0x0a0c10, 0x2a303c);
        const STEPS: [u16; 20] = [
            52, 82, 130, 207, 328, 519, 823, 1305, 1642, 2068, 2603, 3277, 4125, 5193, 6538, 8231,
            10362, 13045, 16423, 20675,
        ];
        for (i, threshold) in STEPS.into_iter().enumerate() {
            let color = if !data.recording || data.peak < threshold {
                0x1c2029
            } else if i >= 16 {
                RED
            } else if i >= 12 {
                AMBER
            } else {
                GREEN
            };
            self.rect(27 + (i as i32 * 134 + 5) / 10, 174, 10, 14, color);
        }
        let remaining = data
            .remaining_tenths
            .map_or_else(|| "--h".into(), |t| format!("{}.{:01}h", t / 10, t % 10));
        let db = if data.peak == 0 {
            -60
        } else {
            (20.0 * (f32::from(data.peak) / 32768.0).log10()).round() as i32
        };
        self.text(
            22,
            202,
            &format!("余 {remaining} · {db}dB"),
            13,
            WHITE,
            Anchor::Left,
        );
        self.text(
            298,
            202,
            &format!("MARK ×{}", data.marks),
            13,
            AMBER,
            Anchor::Right,
        );
        self.text(
            160,
            224,
            &format!("{}k · 8轨 · {}", data.sample_rate / 1000, data.format),
            12,
            SILVER,
            Anchor::Center,
        );
        self.panel((16, 250, 288, 54), 0x0b0d12, 0x262c38);
        self.text(
            160,
            259,
            "[录音]启停  [标记]打点  [停止]落盘",
            12,
            WHITE,
            Anchor::Center,
        );
        self.text(
            160,
            280,
            "长按电源关机 · 双击休眠 · 音量+返回",
            11,
            0x8c96a8,
            Anchor::Center,
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn approved_font_renders_chinese_and_large_timer_glyphs() {
        let mut hud = Hud::new().unwrap();
        for ch in "极简模式录音标记停止".chars() {
            assert!(hud.font.glyph_index(ch).is_some(), "missing {ch}");
            assert!(!hud.cache(ch, 12).pixels.is_empty(), "empty {ch}");
        }
        assert!(!hud.cache('0', 48).pixels.is_empty());
    }
}
