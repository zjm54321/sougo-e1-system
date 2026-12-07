//! Frame-rate-independent, unit-mass Material expressive damped springs.

/// Stiffness in s⁻² and damping as a fraction of critical damping.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SpringSpec {
    pub stiffness: f32,
    pub damping_ratio: f32,
}

impl SpringSpec {
    pub const fn fast_spatial() -> Self {
        Self { stiffness: 800.0, damping_ratio: 0.72 }
    }

    pub const fn default_spatial() -> Self {
        Self { stiffness: 380.0, damping_ratio: 0.80 }
    }

    pub const fn slow_effects() -> Self {
        Self { stiffness: 200.0, damping_ratio: 1.0 }
    }
}

/// Analytic integration of x″ + 2ζ√k x′ + k(x − target) = 0.
/// Retargeting preserves velocity; direct manipulation deliberately bypasses physics.
#[derive(Clone, Copy, Debug)]
pub struct Spring {
    pub position: f32,
    pub velocity: f32,
    pub target: f32,
    pub spec: SpringSpec,
}

impl Spring {
    pub fn new(position: f32, spec: SpringSpec) -> Self {
        Self { position, velocity: 0.0, target: position, spec }
    }

    pub fn track(&mut self, position: f32) {
        self.position = position;
        self.target = position;
        self.velocity = 0.0;
    }

    pub fn settle_to(&mut self, target: f32, velocity: f32) {
        self.target = target;
        self.velocity = velocity;
    }

    pub fn is_settled(&self) -> bool {
        (self.position - self.target).abs() < 0.01 && self.velocity.abs() < 0.05
    }

    pub fn advance(&mut self, seconds: f32) -> f32 {
        if seconds <= 0.0 || !seconds.is_finite() {
            return self.position;
        }
        let w = self.spec.stiffness.sqrt();
        let z = self.spec.damping_ratio;
        let x = self.position - self.target;
        let v = self.velocity;
        let (next_x, next_v) = if z < 1.0 {
            let decay = z * w;
            let wd = w * (1.0 - z * z).sqrt();
            let (sin, cos) = (wd * seconds).sin_cos();
            let b = (v + decay * x) / wd;
            let e = (-decay * seconds).exp();
            let y = x * cos + b * sin;
            (e * y, e * (-decay * y - x * wd * sin + b * wd * cos))
        } else if (z - 1.0).abs() < f32::EPSILON {
            let b = v + w * x;
            let e = (-w * seconds).exp();
            (e * (x + b * seconds), e * (v - w * b * seconds))
        } else {
            let q = (z * z - 1.0).sqrt();
            let r1 = -w * (z - q);
            let r2 = -w * (z + q);
            let c1 = (v - r2 * x) / (r1 - r2);
            let c2 = x - c1;
            let a = c1 * (r1 * seconds).exp();
            let b = c2 * (r2 * seconds).exp();
            (a + b, r1 * a + r2 * b)
        };
        self.position = self.target + next_x;
        self.velocity = next_v;
        if self.is_settled() {
            self.track(self.target);
        }
        self.position
    }

    /// Clamp a navigation settle at its destination, without a post-drag rebound.
    pub fn advance_clamped(&mut self, seconds: f32, min: f32, max: f32) -> f32 {
        self.advance(seconds);
        if self.position < min || self.position > max {
            self.track(self.position.clamp(min, max));
        }
        self.position
    }

    /// Unwrap circular effects onto their shortest continuous path through 0°.
    pub fn target_angle(&mut self, degrees: f32) {
        self.target = self.position + (degrees - self.position + 180.0).rem_euclid(360.0) - 180.0;
    }
}

/// PWM wake/sleep easing, 240 ms, with zero slope at both ends.
pub fn backlight_ease(progress: f32) -> f32 {
    let t = progress.clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spatial_springs_overshoot_and_converge_at_60_fps() {
        for spec in [SpringSpec::fast_spatial(), SpringSpec::default_spatial()] {
            let mut spring = Spring::new(0.0, spec);
            spring.settle_to(320.0, 0.0);
            let mut overshot = false;
            for _ in 0..120 {
                overshot |= spring.advance(1.0 / 60.0) > 320.0;
            }
            assert!(overshot, "{spec:?} must express spatial overshoot");
            assert_eq!(spring.position, 320.0);
            assert_eq!(spring.velocity, 0.0);
        }
    }

    #[test]
    fn critical_effects_settle_monotonically() {
        let mut spring = Spring::new(0.0, SpringSpec::slow_effects());
        spring.settle_to(1.0, 0.0);
        for _ in 0..120 {
            let previous = spring.position;
            let next = spring.advance(1.0 / 60.0);
            assert!(next >= previous && next <= 1.0);
        }
        assert_eq!(spring.position, 1.0);
    }

    #[test]
    fn integration_is_independent_of_60_fps_frame_partition() {
        let mut frames = Spring::new(0.0, SpringSpec::fast_spatial());
        frames.settle_to(100.0, 50.0);
        let mut one_step = frames;
        for _ in 0..12 {
            frames.advance(1.0 / 60.0);
        }
        one_step.advance(0.2);
        assert!((frames.position - one_step.position).abs() < 0.001);
        assert!((frames.velocity - one_step.velocity).abs() < 0.01);
    }

    #[test]
    fn canceled_drag_does_not_bounce_past_zero() {
        let mut spring = Spring::new(72.0, SpringSpec::fast_spatial());
        spring.settle_to(0.0, 0.0);
        for _ in 0..90 {
            assert!(spring.advance_clamped(1.0 / 60.0, 0.0, 320.0) >= 0.0);
        }
        assert_eq!(spring.position, 0.0);
    }

    #[test]
    fn halo_uses_short_path_across_top_corner() {
        let mut spring = Spring::new(355.0, SpringSpec::slow_effects());
        spring.target_angle(5.0);
        assert_eq!(spring.target, 365.0);
    }
}
