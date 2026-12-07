//! Exact geometric rounded-square ("squircle" / 方圆形) perimeter track &
//! sub-pixel anti-aliased SDF OLED glow renderer for E1 320×320 display.
//!
//! Instead of wasting 22% of a square OLED's corners with a circular watch ring,
//! this module parameterizes a continuous rounded-square perimeter hugging the
//! 320×320 bezel (inset = 7.5px, corner radius = 40px) starting from 12 o'clock
//! top-center `(160, 7.5)` clockwise in normalized arc-length `t ∈ [0, 1)`.

use std::f32::consts::FRAC_PI_2;
use std::fmt::Write;

/// Geometric parameters for a square-screen rounded-square perimeter track.
#[derive(Debug, Clone, Copy)]
pub struct SquircleTrack {
    /// Logical design size in pixels (320.0 for E1).
    pub size: f32,
    /// Inset from the screen edge to the stroke centerline.
    pub inset: f32,
    /// Corner arc radius in pixels (40.0px hugs the rounded watch bezel).
    pub corner_radius: f32,
}

impl Default for SquircleTrack {
    fn default() -> Self {
        Self {
            size: 320.0,
            inset: 7.5,
            corner_radius: 40.0,
        }
    }
}

impl SquircleTrack {
    /// Straight segment length along one full edge between two corner arcs.
    pub fn straight_len(&self) -> f32 {
        (self.size - 2.0 * self.inset - 2.0 * self.corner_radius).max(0.0)
    }

    /// Arc length of one 90-degree corner fillet.
    pub fn corner_arc_len(&self) -> f32 {
        FRAC_PI_2 * self.corner_radius
    }

    /// Total closed perimeter length in pixels.
    pub fn perimeter(&self) -> f32 {
        4.0 * self.straight_len() + 4.0 * self.corner_arc_len()
    }

    /// Sample exact `(x, y)` coordinates along the perimeter at normalized
    /// clockwise fraction `t` (`t = 0.0` at 12 o'clock top-center, wraps modulo 1.0).
    pub fn point_at(&self, t: f32) -> (f32, f32) {
        let mut frac = t % 1.0;
        if frac < 0.0 {
            frac += 1.0;
        }
        let mut d = frac * self.perimeter();

        let m = self.inset;
        let max = self.size - self.inset;
        let r = self.corner_radius;
        let s = self.straight_len();
        let half_s = s * 0.5;
        let a = self.corner_arc_len();

        // 1. Top-right straight: (size/2, m) -> (max - r, m)
        if d <= half_s {
            return (self.size * 0.5 + d, m);
        }
        d -= half_s;

        // 2. Top-right corner arc: center (max - r, m + r), angle -pi/2 -> 0
        if d <= a {
            let ang = -FRAC_PI_2 + (d / r);
            return ((max - r) + r * ang.cos(), (m + r) + r * ang.sin());
        }
        d -= a;

        // 3. Right straight: (max, m + r) -> (max, max - r)
        if d <= s {
            return (max, m + r + d);
        }
        d -= s;

        // 4. Bottom-right corner arc: center (max - r, max - r), angle 0 -> pi/2
        if d <= a {
            let ang = d / r;
            return ((max - r) + r * ang.cos(), (max - r) + r * ang.sin());
        }
        d -= a;

        // 5. Bottom straight: (max - r, max) -> (m + r, max)
        if d <= s {
            return (max - r - d, max);
        }
        d -= s;

        // 6. Bottom-left corner arc: center (m + r, max - r), angle pi/2 -> pi
        if d <= a {
            let ang = FRAC_PI_2 + (d / r);
            return ((m + r) + r * ang.cos(), (max - r) + r * ang.sin());
        }
        d -= a;

        // 7. Left straight: (m, max - r) -> (m, m + r)
        if d <= s {
            return (m, max - r - d);
        }
        d -= s;

        // 8. Top-left corner arc: center (m + r, m + r), angle pi -> 3pi/2
        if d <= a {
            let ang = std::f32::consts::PI + (d / r);
            return ((m + r) + r * ang.cos(), (m + r) + r * ang.sin());
        }
        d -= a;

        // 9. Top-left straight: (m + r, m) -> (size/2, m)
        (m + r + d.min(half_s), m)
    }

    /// Exact closed-form `(abs_distance_to_centerline, normalized_arc_s)` for any pixel `(x, y)`.
    pub fn closest_perimeter(&self, x: f32, y: f32) -> (f32, f32) {
        let half = self.size * 0.5;
        let rx = x - half;
        let ry = y - half;
        let r = self.corner_radius;
        let h = half - self.inset;
        let b = (h - r).max(0.0);

        let ax = rx.abs();
        let ay = ry.abs();
        let dx = ax - b;
        let dy = ay - b;

        // Exact rounded-box SDF (zero on the centerline)
        let sdf = (dx.max(0.0).hypot(dy.max(0.0))) + dx.max(dy).min(0.0) - r;
        let dist = sdf.abs();

        let s = self.straight_len();
        let half_s = s * 0.5;
        let a = self.corner_arc_len();
        let perim = self.perimeter();

        let arc_d = if dx > 0.0 && dy > 0.0 {
            // One of the 4 rounded corners
            let phi = dy.atan2(dx); // 0 along +x, pi/2 along +y
            if rx >= 0.0 && ry < 0.0 {
                // Top-right corner: from top (-pi/2) to right (0)
                half_s + (FRAC_PI_2 - phi) * r
            } else if rx >= 0.0 && ry >= 0.0 {
                // Bottom-right corner: from right (0) to bottom (pi/2)
                half_s + a + s + phi * r
            } else if rx < 0.0 && ry >= 0.0 {
                // Bottom-left corner: from bottom (pi/2) to left (pi)
                half_s + 2.0 * a + 2.0 * s + (FRAC_PI_2 - phi) * r
            } else {
                // Top-left corner: from left (pi) to top (3pi/2)
                half_s + 3.0 * a + 3.0 * s + phi * r
            }
        } else if dx >= dy {
            // Left or right straight edge
            let clamped_y = ry.clamp(-b, b);
            if rx >= 0.0 {
                // Right edge (top to bottom)
                half_s + a + (clamped_y + b)
            } else {
                // Left edge (bottom to top)
                half_s + 3.0 * a + 2.0 * s + (b - clamped_y)
            }
        } else {
            // Top or bottom straight edge
            let clamped_x = rx.clamp(-b, b);
            if ry < 0.0 {
                if clamped_x >= 0.0 {
                    // Top-right straight
                    clamped_x
                } else {
                    // Top-left straight
                    perim + clamped_x
                }
            } else {
                // Bottom straight (right to left)
                half_s + 2.0 * a + s + (b - clamped_x)
            }
        };

        let mut frac = arc_d / perim;
        if frac < 0.0 {
            frac += 1.0;
        }
        if frac >= 1.0 {
            frac -= 1.0;
        }
        (dist, frac)
    }

    /// Generate the complete closed SVG path for the background track.
    pub fn full_track_svg(&self) -> String {
        let mut out = String::with_capacity(2048);
        let steps = 160;
        for i in 0..=steps {
            let (x, y) = self.point_at(i as f32 / steps as f32);
            if i == 0 {
                let _ = write!(out, "M {:.2} {:.2}", x, y);
            } else {
                let _ = write!(out, " L {:.2} {:.2}", x, y);
            }
        }
        out.push_str(" Z");
        out
    }

    /// Generate a smooth SVG path for a clockwise progress arc from `start_frac`
    /// with normalized length `span_frac` (`0.0..=1.0`), wrapping cleanly across 12 o'clock.
    pub fn arc_svg(&self, start_frac: f32, span_frac: f32) -> String {
        let span = span_frac.clamp(0.0, 0.999);
        if span <= 0.0005 {
            return String::new();
        }
        let steps = ((span * 180.0).ceil() as usize).max(16);
        let mut out = String::with_capacity(steps * 16);
        for i in 0..=steps {
            let t = start_frac + span * (i as f32 / steps as f32);
            let (x, y) = self.point_at(t);
            if i == 0 {
                let _ = write!(out, "M {:.2} {:.2}", x, y);
            } else {
                let _ = write!(out, " L {:.2} {:.2}", x, y);
            }
        }
        out
    }

    /// Generate a centered directional DOA arc around `angle_deg` (`0°` = 12 o'clock top).
    pub fn doa_arc_svg(&self, angle_deg: f32, span_deg: f32) -> String {
        let center_t = angle_deg / 360.0;
        let span_t = (span_deg / 360.0).clamp(0.01, 0.95);
        self.arc_svg(center_t - span_t * 0.5, span_t)
    }

    /// Sample the exact beacon `(x, y)` on the perimeter for a given DOA angle in degrees.
    pub fn doa_point(&self, angle_deg: f32) -> (f32, f32) {
        self.point_at(angle_deg / 360.0)
    }

    /// Render the Watch Face squircle perimeter battery progress ring into RGBA8 bytes (`320×320×4`).
    pub fn render_battery_ring_rgba(&self, progress: f32, accent: [u8; 3]) -> Vec<u8> {
        let w = self.size as usize;
        let h = self.size as usize;
        let mut buf = vec![0u8; w * h * 4];

        let prog = progress.clamp(0.0, 0.995);
        let (sx, sy) = self.point_at(0.0);
        let (ex, ey) = self.point_at(prog);
        let half_stroke = 2.85f32;
        let track_rgb = [25.0f32, 29.0, 38.0];
        let acc = [accent[0] as f32, accent[1] as f32, accent[2] as f32];
        let bright = [
            (acc[0] * 0.45 + 255.0 * 0.55).min(255.0),
            (acc[1] * 0.45 + 255.0 * 0.55).min(255.0),
            (acc[2] * 0.45 + 255.0 * 0.55).min(255.0),
        ];

        for py in 0..h {
            let y = py as f32 + 0.5;
            for px in 0..w {
                let x = px as f32 + 0.5;
                let (dist, s) = self.closest_perimeter(x, y);
                if dist > 20.0 {
                    continue;
                }

                // 1. Subtle background rounded-square track
                let track_cov = smoothstep(half_stroke + 0.65, half_stroke - 0.65, dist);

                // 2. Active progress stroke with exact circular round caps
                let d_start = (x - sx).hypot(y - sy);
                let d_end = (x - ex).hypot(y - ey);
                let active_dist = if s <= prog {
                    dist
                } else {
                    d_start.min(d_end)
                };
                let active_cov = if prog > 0.002 {
                    smoothstep(half_stroke + 0.65, half_stroke - 0.65, active_dist)
                } else {
                    0.0
                };

                // 3. Soft OLED halo along active progress arc
                let halo = if prog > 0.002 {
                    let g = (-active_dist * 0.28).exp() * 0.24;
                    let tip_glow = (-d_end * 0.16).exp() * 0.38;
                    (g + tip_glow).min(0.65)
                } else {
                    0.0
                };

                // 4. Crisp luminous bead right at the tip of the battery arc
                let tip_dot = smoothstep(4.2, 2.8, d_end);

                // Composite layers over transparent black
                let mut r = 0.0f32;
                let mut g = 0.0f32;
                let mut b = 0.0f32;
                let mut a = 0.0f32;

                // Layer: Halo
                if halo > 0.003 {
                    blend_over(&mut r, &mut g, &mut b, &mut a, acc[0], acc[1], acc[2], halo);
                }
                // Layer: Background track
                if track_cov > 0.003 {
                    blend_over(
                        &mut r,
                        &mut g,
                        &mut b,
                        &mut a,
                        track_rgb[0],
                        track_rgb[1],
                        track_rgb[2],
                        track_cov,
                    );
                }
                // Layer: Active arc
                if active_cov > 0.003 {
                    // Subtle luminous gradient brightening gently toward tip
                    let t_grad = (s / prog.max(0.01)).clamp(0.0, 1.0);
                    let lr = acc[0] * (0.76 + 0.24 * t_grad);
                    let lg = acc[1] * (0.76 + 0.24 * t_grad);
                    let lb = acc[2] * (0.76 + 0.24 * t_grad);
                    blend_over(&mut r, &mut g, &mut b, &mut a, lr, lg, lb, active_cov);
                }
                // Layer: Tip highlight dot
                if tip_dot > 0.003 {
                    blend_over(
                        &mut r, &mut g, &mut b, &mut a, bright[0], bright[1], bright[2], tip_dot,
                    );
                }

                let idx = (py * w + px) * 4;
                buf[idx] = r.round().clamp(0.0, 255.0) as u8;
                buf[idx + 1] = g.round().clamp(0.0, 255.0) as u8;
                buf[idx + 2] = b.round().clamp(0.0, 255.0) as u8;
                buf[idx + 3] = (a * 255.0).round().clamp(0.0, 255.0) as u8;
            }
        }

        buf
    }

    /// Render the Normal Recorder Squircle Perimeter DOA Acoustic Halo into RGBA8 bytes (`320×320×4`).
    pub fn render_doa_ring_rgba(&self, angle_deg: f32, accent: [u8; 3]) -> Vec<u8> {
        let w = self.size as usize;
        let h = self.size as usize;
        let mut buf = vec![0u8; w * h * 4];

        let mut doa_t = (angle_deg / 360.0) % 1.0;
        if doa_t < 0.0 {
            doa_t += 1.0;
        }
        let (bx, by) = self.point_at(doa_t);

        let track_half = 2.2f32;
        let core_half = 3.0f32;
        let track_rgb = [23.0f32, 27.0, 35.0];
        let acc = [accent[0] as f32, accent[1] as f32, accent[2] as f32];
        let hot = [
            (acc[0] * 0.25 + 255.0 * 0.75).min(255.0),
            (acc[1] * 0.25 + 255.0 * 0.75).min(255.0),
            (acc[2] * 0.25 + 255.0 * 0.75).min(255.0),
        ];

        for py in 0..h {
            let y = py as f32 + 0.5;
            for px in 0..w {
                let x = px as f32 + 0.5;
                let (dist, s) = self.closest_perimeter(x, y);
                if dist > 28.0 {
                    continue;
                }

                // Cyclic normalized arc-length distance to DOA direction
                let raw_ds = (s - doa_t).abs();
                let ds = raw_ds.min(1.0 - raw_ds);

                // Wide soft Gaussian angular envelope + tight hot core
                let wide_ang = (-(ds / 0.095).powi(2)).exp();
                let core_ang = (-(ds / 0.042).powi(2)).exp();

                // 1. Soft OLED ambient halo bleeding gently around the DOA corner/edge
                let halo_a = (-dist * 0.145).exp() * wide_ang * 0.55;

                // 2. Closed subtle background track
                let track_cov = smoothstep(track_half + 0.65, track_half - 0.65, dist);

                // 3. Directional glowing DOA arc hugging the squircle perimeter
                let arc_cov = smoothstep(core_half + 0.65, core_half - 0.65, dist) * wide_ang;

                // 4. Luminous beacon bead at exact DOA point
                let d_beacon = (x - bx).hypot(y - by);
                let beacon_glow = (-d_beacon * 0.14).exp() * 0.50;
                let beacon_core = smoothstep(5.0, 3.3, d_beacon);

                let mut r = 0.0f32;
                let mut g = 0.0f32;
                let mut b = 0.0f32;
                let mut a = 0.0f32;

                if halo_a > 0.003 {
                    blend_over(&mut r, &mut g, &mut b, &mut a, acc[0], acc[1], acc[2], halo_a);
                }
                if track_cov > 0.003 {
                    blend_over(
                        &mut r,
                        &mut g,
                        &mut b,
                        &mut a,
                        track_rgb[0],
                        track_rgb[1],
                        track_rgb[2],
                        track_cov,
                    );
                }
                if arc_cov > 0.003 {
                    let ar = acc[0] * (1.0 - core_ang) + hot[0] * core_ang;
                    let ag = acc[1] * (1.0 - core_ang) + hot[1] * core_ang;
                    let ab = acc[2] * (1.0 - core_ang) + hot[2] * core_ang;
                    blend_over(&mut r, &mut g, &mut b, &mut a, ar, ag, ab, arc_cov);
                }
                if beacon_glow > 0.003 {
                    blend_over(
                        &mut r,
                        &mut g,
                        &mut b,
                        &mut a,
                        hot[0],
                        hot[1],
                        hot[2],
                        beacon_glow,
                    );
                }
                if beacon_core > 0.003 {
                    blend_over(
                        &mut r, &mut g, &mut b, &mut a, 255.0, 255.0, 255.0, beacon_core,
                    );
                }

                let idx = (py * w + px) * 4;
                buf[idx] = r.round().clamp(0.0, 255.0) as u8;
                buf[idx + 1] = g.round().clamp(0.0, 255.0) as u8;
                buf[idx + 2] = b.round().clamp(0.0, 255.0) as u8;
                buf[idx + 3] = (a * 255.0).round().clamp(0.0, 255.0) as u8;
            }
        }

        buf
    }

    /// Render the Wireless Remote Trackpad subtle squircle perimeter lock frame (`320×320×4`).
    pub fn render_remote_lock_ring_rgba(&self, accent: [u8; 3]) -> Vec<u8> {
        let w = self.size as usize;
        let h = self.size as usize;
        let mut buf = vec![0u8; w * h * 4];
        let acc = [accent[0] as f32, accent[1] as f32, accent[2] as f32];
        let frame_rgb = [28.0f32, 33.0, 44.0];

        for py in 0..h {
            let y = py as f32 + 0.5;
            for px in 0..w {
                let x = px as f32 + 0.5;
                let (dist, s) = self.closest_perimeter(x, y);
                if dist > 16.0 {
                    continue;
                }

                let ds_top = s.min(1.0 - s);
                let top_glow = (-(ds_top / 0.075).powi(2)).exp();

                let frame_cov = smoothstep(1.8, 0.8, dist);
                let glow_a = (-dist * 0.22).exp() * top_glow * 0.34;
                let active_cov = smoothstep(2.2, 1.1, dist) * top_glow * 0.92;

                let mut r = 0.0f32;
                let mut g = 0.0f32;
                let mut b = 0.0f32;
                let mut a = 0.0f32;

                if glow_a > 0.003 {
                    blend_over(&mut r, &mut g, &mut b, &mut a, acc[0], acc[1], acc[2], glow_a);
                }
                if frame_cov > 0.003 {
                    blend_over(
                        &mut r,
                        &mut g,
                        &mut b,
                        &mut a,
                        frame_rgb[0],
                        frame_rgb[1],
                        frame_rgb[2],
                        frame_cov,
                    );
                }
                if active_cov > 0.003 {
                    blend_over(
                        &mut r, &mut g, &mut b, &mut a, acc[0], acc[1], acc[2], active_cov,
                    );
                }

                let idx = (py * w + px) * 4;
                buf[idx] = r.round().clamp(0.0, 255.0) as u8;
                buf[idx + 1] = g.round().clamp(0.0, 255.0) as u8;
                buf[idx + 2] = b.round().clamp(0.0, 255.0) as u8;
                buf[idx + 3] = (a * 255.0).round().clamp(0.0, 255.0) as u8;
            }
        }
        buf
    }
}

/// Cached geometry for the live halo. Expensive SDF/corner atan2 and invariant
/// coverage are computed once; the approved compositing remains unchanged.
pub struct DoaRenderer {
    track: SquircleTrack,
    samples: Vec<DoaSample>,
}

struct DoaSample {
    index: usize,
    x: f32,
    y: f32,
    arc: f32,
    halo: f32,
    track: f32,
    core: f32,
}

impl Default for DoaRenderer {
    fn default() -> Self {
        let track = SquircleTrack::default();
        let mut samples = Vec::new();
        for y in 0..320 {
            for x in 0..320 {
                let px = x as f32 + 0.5;
                let py = y as f32 + 0.5;
                let (distance, arc) = track.closest_perimeter(px, py);
                if distance <= 28.0 {
                    samples.push(DoaSample {
                        index: y * 320 + x, x: px, y: py, arc,
                        halo: (-distance * 0.145).exp() * 0.55,
                        track: smoothstep(2.85, 1.55, distance),
                        core: smoothstep(3.65, 2.35, distance),
                    });
                }
            }
        }
        Self { track, samples }
    }
}

impl DoaRenderer {
    pub fn render(&self, angle: f32, accent: [u8; 3], pixels: &mut [slint::Rgba8Pixel]) {
        let t = (angle / 360.0).rem_euclid(1.0);
        let (bx, by) = self.track.point_at(t);
        let acc = accent.map(f32::from);
        let hot = acc.map(|c| c * 0.25 + 255.0 * 0.75);
        for sample in &self.samples {
            let raw = (sample.arc - t).abs();
            let ds = raw.min(1.0 - raw);
            let wide = (-(ds / 0.095).powi(2)).exp();
            let tight = (-(ds / 0.042).powi(2)).exp();
            let distance = (sample.x - bx).hypot(sample.y - by);
            let glow = (-distance * 0.14).exp() * 0.50;
            let bead = smoothstep(5.0, 3.3, distance);
            let mut r = 0.0;
            let mut g = 0.0;
            let mut b = 0.0;
            let mut a = 0.0;
            for (rgb, alpha) in [
                (acc, sample.halo * wide),
                ([23.0, 27.0, 35.0], sample.track),
                (std::array::from_fn(|i| acc[i] * (1.0 - tight) + hot[i] * tight), sample.core * wide),
                (hot, glow),
                ([255.0; 3], bead),
            ] {
                if alpha > 0.003 { blend_over(&mut r, &mut g, &mut b, &mut a, rgb[0], rgb[1], rgb[2], alpha); }
            }
            pixels[sample.index] = slint::Rgba8Pixel {
                r: r.round().clamp(0.0, 255.0) as u8,
                g: g.round().clamp(0.0, 255.0) as u8,
                b: b.round().clamp(0.0, 255.0) as u8,
                a: (a * 255.0).round().clamp(0.0, 255.0) as u8,
            };
        }
    }
}

#[inline]
fn smoothstep(edge0: f32, edge1: f32, x: f32) -> f32 {
    let t = ((x - edge0) / (edge1 - edge0)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

/// Porter-Duff source-over alpha compositing in straight-alpha space.
#[inline]
fn blend_over(
    dr: &mut f32,
    dg: &mut f32,
    db: &mut f32,
    da: &mut f32,
    sr: f32,
    sg: f32,
    sb: f32,
    sa: f32,
) {
    let out_a = sa + *da * (1.0 - sa);
    if out_a > 1e-5 {
        *dr = (sr * sa + *dr * *da * (1.0 - sa)) / out_a;
        *dg = (sg * sa + *dg * *da * (1.0 - sa)) / out_a;
        *db = (sb * sa + *db * *da * (1.0 - sa)) / out_a;
        *da = out_a;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn track_starts_at_12_oclock_and_hits_cardinals() {
        let track = SquircleTrack::default();
        let (x0, y0) = track.point_at(0.0);
        assert!((x0 - 160.0).abs() < 0.01, "expected x=160, got {x0}");
        assert!((y0 - track.inset).abs() < 0.01, "expected y=inset, got {y0}");

        let (x3, y3) = track.point_at(0.25);
        assert!((x3 - (320.0 - track.inset)).abs() < 0.05, "3 o'clock x={x3}");
        assert!((y3 - 160.0).abs() < 0.05, "3 o'clock y={y3}");

        let (x6, y6) = track.point_at(0.5);
        assert!((x6 - 160.0).abs() < 0.05, "6 o'clock x={x6}");
        assert!((y6 - (320.0 - track.inset)).abs() < 0.05, "6 o'clock y={y6}");

        let (x9, y9) = track.point_at(0.75);
        assert!((x9 - track.inset).abs() < 0.05, "9 o'clock x={x9}");
        assert!((y9 - 160.0).abs() < 0.05, "9 o'clock y={y9}");
    }

    #[test]
    fn closest_perimeter_matches_point_at_roundtrip() {
        let track = SquircleTrack::default();
        for i in 0..32 {
            let t = i as f32 / 32.0;
            let (x, y) = track.point_at(t);
            let (dist, s) = track.closest_perimeter(x, y);
            assert!(dist < 0.05, "t={t} dist={dist}");
            let ds = (s - t).abs().min(1.0 - (s - t).abs());
            assert!(ds < 0.005, "t={t} s={s} ds={ds}");
        }
    }

    #[test]
    fn renders_non_empty_battery_and_doa_rings() {
        let track = SquircleTrack::default();
        let bat = track.render_battery_ring_rgba(0.86, [0xA8, 0xC7, 0xFA]);
        assert_eq!(bat.len(), 320 * 320 * 4);
        assert!(bat.chunks_exact(4).filter(|p| p[3] > 200).count() > 2500);

        let doa = track.render_doa_ring_rgba(42.0, [0xA8, 0xC7, 0xFA]);
        assert_eq!(doa.len(), 320 * 320 * 4);
        assert!(doa.chunks_exact(4).filter(|p| p[3] > 200).count() > 1500);
    }
}
