pub const VOL_DOWN: u16 = 114;
pub const VOL_UP: u16 = 115;
pub const POWER: u16 = 116;
pub const REC: u16 = 207;
pub const STOP: u16 = 248;
pub const MARK: u16 = 0x175;
pub const KEYS: &[u16] = &[VOL_DOWN, VOL_UP, POWER, REC, STOP, MARK];

const IDLE_MS: u64 = 5_000;
const DOUBLE_MS: u64 = 400;
const HOLD_MS: u64 = 1_500;
const WAKE_FILTER_MS: u64 = 700;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    Idle,
    Recording,
    Paused,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action {
    None,
    Record,
    Mark,
    Stop,
    Suspend,
    Normal,
    Poweroff,
}

pub struct Controls {
    pub lit: bool,
    blank_after: Option<u64>,
    blank_at: u64,
    idle_at: u64,
    pressed: Option<u64>,
    last_short: Option<u64>,
    inhibit_until: u64,
    was_second: bool,
}

impl Controls {
    pub fn new(now: u64, blank_after: Option<u64>) -> Self {
        Self {
            lit: true,
            blank_after,
            blank_at: now.saturating_add(blank_after.unwrap_or(u64::MAX)),
            idle_at: now + IDLE_MS,
            pressed: None,
            last_short: None,
            inhibit_until: 0,
            was_second: false,
        }
    }

    pub fn light(&mut self, now: u64) {
        self.lit = true;
        self.blank_at = now.saturating_add(self.blank_after.unwrap_or(u64::MAX));
        self.idle_at = now + IDLE_MS;
    }

    pub fn key(&mut self, code: u16, value: i32, state: State, now: u64) -> Action {
        if now < self.inhibit_until || !matches!(value, 0 | 1) || !KEYS.contains(&code) {
            return Action::None;
        }
        if code == POWER {
            self.idle_at = now + IDLE_MS;
            if value == 1 && self.pressed.is_none() {
                self.pressed = Some(now);
                self.was_second = self.last_short.is_some_and(|last| now - last <= DOUBLE_MS);
            } else if value == 0
                && let Some(start) = self.pressed.take()
            {
                if now - start >= HOLD_MS {
                    return Action::Poweroff;
                }
                if self.was_second && state != State::Recording {
                    self.last_short = None;
                    self.lit = false;
                    return Action::Suspend;
                }
                self.last_short = (!self.was_second).then_some(now);
                if self.lit {
                    self.lit = false;
                } else {
                    self.light(now);
                }
            }
            return Action::None;
        }
        if value != 1 {
            return Action::None;
        }
        self.idle_at = now + IDLE_MS;
        self.last_short = None;
        match code {
            REC => Action::Record,
            MARK if state != State::Idle => Action::Mark,
            STOP if state != State::Idle => Action::Stop,
            VOL_UP => Action::Normal,
            _ => Action::None,
        }
    }

    pub fn tick(&mut self, state: State, now: u64) -> Action {
        if self.pressed.is_some_and(|start| now - start >= HOLD_MS) {
            self.pressed = None;
            self.last_short = None;
            return Action::Poweroff;
        }
        if now >= self.blank_at {
            self.lit = false;
        }
        if self.blank_after.is_some()
            && self.pressed.is_none()
            && state != State::Recording
            && now >= self.idle_at
        {
            return Action::Suspend;
        }
        Action::None
    }

    pub fn resume(&mut self, now: u64) {
        self.light(now);
        self.pressed = None;
        self.last_short = None;
        self.inhibit_until = now + WAKE_FILTER_MS;
    }

    pub fn deadline(&self, state: State) -> u64 {
        let blank = if self.lit { self.blank_at } else { u64::MAX };
        let idle =
            if self.blank_after.is_some() && self.pressed.is_none() && state != State::Recording {
                self.idle_at
            } else {
                u64::MAX
            };
        blank
            .min(idle)
            .min(self.pressed.map_or(u64::MAX, |start| start + HOLD_MS))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn recording_auto_blanks_without_suspending_or_stopping() {
        let mut controls = Controls::new(0, Some(3000));
        assert_eq!(controls.key(REC, 1, State::Idle, 0), Action::Record);
        assert_eq!(controls.tick(State::Recording, 3000), Action::None);
        assert!(!controls.lit);
        assert_eq!(controls.tick(State::Recording, 20_000), Action::None);
        assert_eq!(
            controls.key(MARK, 1, State::Recording, 20_001),
            Action::Mark
        );
        assert_eq!(controls.key(STOP, 1, State::Paused, 20_002), Action::Stop);
    }

    #[test]
    fn only_non_recording_double_power_suspends_and_wake_press_is_filtered() {
        let mut c = Controls::new(0, Some(3000));
        for (time, value) in [(10, 1), (20, 0), (50, 1)] {
            assert_eq!(c.key(POWER, value, State::Paused, time), Action::None);
        }
        assert_eq!(c.key(POWER, 0, State::Paused, 100), Action::Suspend);
        c.resume(1000);
        assert!(c.lit);
        assert_eq!(c.key(REC, 1, State::Paused, 1600), Action::None);
        assert_eq!(c.key(REC, 1, State::Paused, 1700), Action::Record);
    }

    #[test]
    fn volume_up_switches_modes_and_long_power_shuts_down_once() {
        let mut c = Controls::new(0, None);
        assert_eq!(c.key(VOL_UP, 1, State::Recording, 1), Action::Normal);
        assert_eq!(c.key(POWER, 1, State::Recording, 10), Action::None);
        assert_eq!(c.tick(State::Recording, 1510), Action::Poweroff);
        assert_eq!(c.key(POWER, 0, State::Recording, 1511), Action::None);
    }
}
