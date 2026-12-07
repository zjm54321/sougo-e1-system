//! Single-owner touch/key arbitration. All distances are native 320×320 pixels.

use crate::motion::{Spring, SpringSpec};

pub const WATCH_FACE: i32 = 0;
pub const QUICK_SETTINGS: i32 = 1;
pub const REMOTE_TRACKPAD: i32 = 7;
pub const NOTIFICATIONS: i32 = 13;
pub const STATUS_TILE: i32 = 14;
pub const SHORTCUT_TILE: i32 = 15;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Drag {
    None,
    Back,
    QuickSettings,
    Notifications,
    Tiles,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action {
    None,
    Pop,
    OpenQuickSettings,
    OpenNotifications,
    CloseDrawer,
    Tile(i32),
    Sleep,
    Wake,
    PowerMenu,
    ExitRemote,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Point {
    pub x: f32,
    pub y: f32,
}

#[derive(Debug)]
pub struct GestureArbiter {
    pub sleeping: bool,
    pub screen: i32,
    pub drag: Drag,
    pub offset: Spring,
    start: Point,
    last: Point,
    last_ms: u64,
    velocity: Point,
    touching: bool,
    pending: Action,
    power_down_ms: Option<u64>,
    last_power_up_ms: Option<u64>,
    long_power_sent: bool,
}

impl Default for GestureArbiter {
    fn default() -> Self {
        Self {
            sleeping: false, screen: WATCH_FACE, drag: Drag::None,
            offset: Spring::new(0.0, SpringSpec::fast_spatial()),
            start: Point::default(), last: Point::default(), last_ms: 0,
            velocity: Point::default(), touching: false, pending: Action::None,
            power_down_ms: None, last_power_up_ms: None, long_power_sent: false,
        }
    }
}

impl GestureArbiter {
    pub fn can_swipe_back(screen: i32) -> bool {
        // Explicit app allowlist: new system surfaces cannot accidentally opt in.
        matches!(screen, 2..=6 | 8 | 10..=12)
    }

    pub fn touch_down(&mut self, point: Point, now_ms: u64) -> bool {
        if self.sleeping || self.screen == REMOTE_TRACKPAD {
            return false;
        }
        self.touching = true;
        self.start = point;
        self.last = point;
        self.last_ms = now_ms;
        self.velocity = Point::default();
        self.drag = Drag::None;
        self.pending = Action::None;
        self.offset.track(0.0);
        true
    }

    pub fn active(&self) -> bool {
        self.touching || !self.offset.is_settled() || self.power_down_ms.is_some()
            || self.last_power_up_ms.is_some()
    }

    pub fn cancel_touch(&mut self) {
        self.touching = false;
        self.drag = Drag::None;
        self.pending = Action::None;
        self.offset.track(0.0);
    }

    pub fn touch_move(&mut self, point: Point, now_ms: u64) -> Drag {
        if !self.touching || self.sleeping {
            return Drag::None;
        }
        let dx = point.x - self.start.x;
        let dy = point.y - self.start.y;
        let seconds = now_ms.saturating_sub(self.last_ms) as f32 / 1000.0;
        if seconds > 0.0 {
            self.velocity = Point {
                x: (point.x - self.last.x) / seconds,
                y: (point.y - self.last.y) / seconds,
            };
        }
        self.last = point;
        self.last_ms = now_ms;
        if self.drag == Drag::None && dx.abs().max(dy.abs()) >= 8.0 {
            self.drag = if dx.abs() > dy.abs() {
                if matches!(self.screen, WATCH_FACE | STATUS_TILE | SHORTCUT_TILE) {
                    Drag::Tiles
                } else if Self::can_swipe_back(self.screen) && dx > 0.0 {
                    Drag::Back
                } else { Drag::None }
            } else if (self.screen == WATCH_FACE && dy > 0.0) || self.screen == QUICK_SETTINGS {
                Drag::QuickSettings
            } else if (self.screen == WATCH_FACE && dy < 0.0) || self.screen == NOTIFICATIONS {
                Drag::Notifications
            } else { Drag::None };
            self.offset.spec = if self.drag == Drag::Back {
                SpringSpec::fast_spatial()
            } else { SpringSpec::default_spatial() };
        }
        // Never ease direct manipulation or subtract the recognition slop.
        let position = match self.drag {
            Drag::Back => dx.clamp(0.0, 320.0),
            Drag::QuickSettings => (dy + if self.screen == QUICK_SETTINGS { 320.0 } else { 0.0 }).clamp(0.0, 320.0),
            Drag::Notifications => (dy - if self.screen == NOTIFICATIONS { 320.0 } else { 0.0 }).clamp(-320.0, 0.0),
            Drag::Tiles => dx.clamp(-320.0, 320.0),
            Drag::None => 0.0,
        };
        self.offset.track(position);
        self.drag
    }

    pub fn touch_up(&mut self, now_ms: u64) {
        if !self.touching { return; }
        self.touching = false;
        // A stationary finger released after a pause must not fling on stale velocity.
        if now_ms.saturating_sub(self.last_ms) > 100 { self.velocity = Point::default(); }
        let p = self.offset.position;
        let (target, action, velocity) = match self.drag {
            Drag::Back if p > 96.0 || self.velocity.x > 500.0 => (320.0, Action::Pop, self.velocity.x.max(0.0)),
            Drag::Back => (0.0, Action::None, self.velocity.x.min(0.0)),
            Drag::QuickSettings => {
                let open = if self.velocity.y.abs() > 500.0 { self.velocity.y > 0.0 } else { p > 160.0 };
                (if open { 320.0 } else { 0.0 }, if open { Action::OpenQuickSettings } else { Action::CloseDrawer }, self.velocity.y)
            }
            Drag::Notifications => {
                let open = if self.velocity.y.abs() > 500.0 { self.velocity.y < 0.0 } else { p < -160.0 };
                (if open { -320.0 } else { 0.0 }, if open { Action::OpenNotifications } else { Action::CloseDrawer }, self.velocity.y)
            }
            Drag::Tiles => {
                let direction = if p.abs() > 96.0 || self.velocity.x.abs() > 500.0 {
                    if p < 0.0 { 1 } else { -1 }
                } else { 0 };
                let page = match self.screen { STATUS_TILE => 1, SHORTCUT_TILE => 2, _ => 0 };
                let next = (page + direction).clamp(0, 2);
                let changed = next != page;
                (if changed { -(direction as f32) * 320.0 } else { 0.0 },
                 if changed { Action::Tile(match next { 1 => STATUS_TILE, 2 => SHORTCUT_TILE, _ => WATCH_FACE }) } else { Action::None },
                 if changed { self.velocity.x } else { 0.0 })
            }
            Drag::None => (0.0, Action::None, 0.0),
        };
        self.pending = action;
        self.offset.settle_to(target, velocity);
    }

    pub fn advance(&mut self, seconds: f32) -> Action {
        if self.touching { return Action::None; }
        match self.drag {
            Drag::Back | Drag::QuickSettings => { self.offset.advance_clamped(seconds, 0.0, 320.0); }
            Drag::Notifications => { self.offset.advance_clamped(seconds, -320.0, 0.0); }
            _ => { self.offset.advance_clamped(seconds, -320.0, 320.0); }
        }
        if !self.offset.is_settled() { return Action::None; }
        let action = self.pending;
        self.pending = Action::None;
        self.drag = Drag::None;
        self.offset.track(0.0);
        action
    }

    pub fn power_down(&mut self, now_ms: u64) {
        if self.power_down_ms.is_none() {
            self.power_down_ms = Some(now_ms);
            self.long_power_sent = false;
        }
    }

    pub fn power_tick(&mut self, now_ms: u64) -> Action {
        if self.power_down_ms.is_some_and(|down| now_ms.saturating_sub(down) >= 700)
            && !self.long_power_sent
        {
            self.long_power_sent = true;
            self.sleeping = false;
            self.last_power_up_ms = None;
            return Action::PowerMenu;
        }
        Action::None
    }

    pub fn power_up(&mut self, now_ms: u64) -> Action {
        if self.power_down_ms.is_none() { return Action::None; }
        let long = self.power_tick(now_ms);
        self.power_down_ms = None;
        if self.long_power_sent { return long; }
        if self.screen == REMOTE_TRACKPAD {
            let double = self.last_power_up_ms.is_some_and(|last| now_ms.saturating_sub(last) <= 450);
            self.last_power_up_ms = Some(now_ms);
            if double {
                self.last_power_up_ms = None;
                self.sleeping = false;
                return Action::ExitRemote;
            }
            // Defer sleep to preserve the exclusive remote double-press chord.
            return Action::None;
        }
        self.sleeping = !self.sleeping;
        self.touching = false;
        if self.sleeping { Action::Sleep } else { Action::Wake }
    }

    pub fn deferred_power(&mut self, now_ms: u64) -> Action {
        if self.screen == REMOTE_TRACKPAD && self.power_down_ms.is_none()
            && self.last_power_up_ms.is_some_and(|last| now_ms.saturating_sub(last) > 450)
        {
            self.last_power_up_ms = None;
            self.sleeping = !self.sleeping;
            return if self.sleeping { Action::Sleep } else { Action::Wake };
        }
        Action::None
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn apps_follow_finger_one_to_one_including_recognition_slop() {
        let mut g = GestureArbiter { screen: 3, ..Default::default() };
        g.touch_down(Point { x: 12.0, y: 100.0 }, 0);
        g.touch_move(Point { x: 85.0, y: 102.0 }, 200);
        assert_eq!(g.offset.position, 73.0);
        g.touch_up(200);
        for _ in 0..120 {
            g.advance(1.0 / 60.0);
            assert!(g.offset.position >= 0.0);
        }
        assert_eq!(g.offset.position, 0.0);
    }

    #[test]
    fn qs_notifications_remote_and_watch_face_never_swipe_back() {
        for screen in [WATCH_FACE, QUICK_SETTINGS, NOTIFICATIONS, REMOTE_TRACKPAD] {
            let mut g = GestureArbiter { screen, ..Default::default() };
            g.touch_down(Point { x: 0.0, y: 100.0 }, 0);
            g.touch_move(Point { x: 200.0, y: 100.0 }, 100);
            assert_ne!(g.drag, Drag::Back, "screen {screen}");
        }
    }

    #[test]
    fn distance_or_velocity_commits_pop() {
        for (distance, ms) in [(97.0, 400), (40.0, 40)] {
            let mut g = GestureArbiter { screen: 10, ..Default::default() };
            g.touch_down(Point::default(), 0);
            g.touch_move(Point { x: distance, y: 0.0 }, ms);
            g.touch_up(ms);
            assert_eq!(g.pending, Action::Pop);
        }
    }

    #[test]
    fn vertical_drawers_track_without_easing() {
        for (y, drag) in [(100.0, Drag::QuickSettings), (-100.0, Drag::Notifications)] {
            let mut g = GestureArbiter::default();
            g.touch_down(Point { x: 160.0, y: 160.0 }, 0);
            g.touch_move(Point { x: 160.0, y: 160.0 + y }, 200);
            assert_eq!((g.drag, g.offset.position), (drag, y));
        }
    }

    #[test]
    fn watch_face_tiles_follow_horizontal_finger() {
        let mut g = GestureArbiter::default();
        g.touch_down(Point { x: 200.0, y: 160.0 }, 0);
        g.touch_move(Point { x: 75.0, y: 160.0 }, 300);
        assert_eq!((g.drag, g.offset.position), (Drag::Tiles, -125.0));
        g.touch_up(300);
        assert_eq!(g.pending, Action::Tile(STATUS_TILE));
    }

    #[test]
    fn only_power_wakes_and_long_press_opens_menu_at_700ms() {
        let mut g = GestureArbiter::default();
        g.power_down(0);
        assert_eq!(g.power_up(100), Action::Sleep);
        assert!(!g.touch_down(Point::default(), 200));
        assert!(g.sleeping);
        g.power_down(300);
        assert_eq!(g.power_up(400), Action::Wake);
        g.power_down(500);
        assert_eq!(g.power_tick(1199), Action::None);
        assert_eq!(g.power_tick(1200), Action::PowerMenu);
        assert_eq!(g.power_up(1300), Action::None);
    }

    #[test]
    fn double_power_exits_remote_at_450ms_without_sleep() {
        let mut g = GestureArbiter { screen: REMOTE_TRACKPAD, ..Default::default() };
        g.power_down(0);
        assert_eq!(g.power_up(80), Action::None);
        g.power_down(450);
        assert_eq!(g.power_up(530), Action::ExitRemote);
        assert!(!g.sleeping);
    }
}
