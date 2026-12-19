// Ephemeral driver state. Handles never cross the network.
use super::*;

fn diagnostics() -> bool {
    static ENABLED: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ENABLED.get_or_init(|| std::env::var("VI_LOG_REDIRECTED").as_deref() == Ok("1"))
}

#[derive(Clone, Copy, Default, PartialEq, Debug)]
pub(super) struct Signals {
    horn: Option<bool>,
    siren: Option<bool>,
    station: Option<u32>,
    lights: Option<u8>,
}

impl Signals {
    pub(super) fn parse(fields: &[&str]) -> Option<Self> {
        let [horn, siren, station, lights] = fields else {
            return None;
        };
        let boolean = |s: &str| match s {
            "0" => Some(Some(false)),
            "1" => Some(Some(true)),
            "-" => Some(None),
            _ => None,
        };
        let lights = if *lights == "-" {
            None
        } else {
            Some(lights.parse::<u8>().ok().filter(|v| valid_lights(*v))?)
        };
        Some(Self {
            horn: boolean(horn)?,
            siren: boolean(siren)?,
            lights,
            station: if *station == "-" {
                None
            } else {
                Some(station.parse().ok()?)
            },
        })
    }

    fn line(self, key: u32) -> String {
        let field = |n: Option<u32>| n.map_or_else(|| "-".to_owned(), |v| v.to_string());
        format!(
            "SIGNAL\t{key}\t{}\t{}\t{}\t{}\n",
            field(self.horn.map(u32::from)),
            field(self.siren.map(u32::from)),
            field(self.station),
            field(self.lights.map(u32::from))
        )
    }
}

// Keep unrelated fields set by Lua or by another command. The raw lamp
// getter is diagnostic only: its enum need not match the setter's modes.
fn merge_lights(old: u8, native: N, value: u32, enabled: u32) -> Option<u8> {
    let v = match native {
        N::Lights if value <= 2 => {
            let beam = if value == 2 { old & 4 } else { 0 };
            (old & 24) | beam | value as u8
        }
        N::Beam if value == 0 => old & !4,
        N::Beam if value == 1 => (old & 24) | 6,
        N::Indicator if value <= 1 && enabled <= 1 => {
            let side = if value == 1 { 8 } else { 16 };
            if enabled == 1 {
                old | side
            } else {
                old & !side
            }
        }
        _ => return None,
    };
    Some(v)
}

pub(crate) fn observe_lights(car: Handle, native: N, value: u32, enabled: u32) {
    let _ = ME.try_with(|local| {
        let Ok(mut me) = local.try_borrow_mut() else {
            return;
        };
        if car[0] == 0 || me.car != Some(car) || !me.signals.driver {
            return;
        }
        if let Some(v) = merge_lights(me.signals.lights.unwrap_or(0), native, value, enabled) {
            me.signals.lights = Some(v);
        }
    });
}

fn valid_lights(v: u8) -> bool {
    v < 32 && v & 3 != 3 && (v & 4 == 0 || v & 3 == 2)
}

fn lights(g: &mut impl Game, car: Handle, v: u8) -> bool {
    if !valid_lights(v)
        || ![N::Lights, N::Beam, N::Indicator]
            .into_iter()
            .all(|n| g.has(n))
    {
        return false;
    }
    let [a, b] = car;
    g.call(N::Lights, &[a, b, u64::from(v & 3)]).is_some()
        && g.call(N::Beam, &[a, b, u64::from(v & 4 != 0)]).is_some()
        && g.call(N::Indicator, &[a, b, 1, u64::from(v & 8 != 0)])
            .is_some()
        && g.call(N::Indicator, &[a, b, 0, u64::from(v & 16 != 0)])
            .is_some()
}

pub(crate) fn set_indicators(g: &mut impl Game, car: Handle, ped: Handle, mode: u8) -> bool {
    if mode > 3 || g.entity(N::SeatPed, &[car[0], car[1], u32::MAX as u64]) != Some(ped) {
        return false;
    }
    ME.with_borrow_mut(|me| {
        if me.car != Some(car) || !g.has(N::Indicator) { return false; }
        let mut mask = me.signals.lights.unwrap_or(0);
        for (side, bit) in [(1u64, 1u8), (0, 2)] {
            let on = u64::from(mode & bit != 0);
            if g.call(N::Indicator, &[car[0], car[1], side, on]).is_none() { return false; }
            mask = merge_lights(mask, N::Indicator, side as u32, on as u32).unwrap();
            me.signals.lights = Some(mask);
        }
        true
    })
}

pub(crate) fn set_lights(g: &mut impl Game, car: Handle, ped: Handle, v: u8) -> bool {
    if g.entity(N::SeatPed, &[car[0], car[1], u32::MAX as u64]) != Some(ped) {
        return false;
    }
    ME.with_borrow_mut(|me| {
        if me.car != Some(car) || !lights(g, car, v) {
            return false;
        }
        me.signals.lights = Some(v);
        true
    })
}

#[derive(Default)]
pub(super) struct Sender {
    driver: bool,
    lights: Option<u8>,
    observed: Option<(Option<i32>, Option<i32>)>,
    sampled: Option<Instant>,
    sent: Option<(u32, Signals, Instant)>,
}

impl Sender {
    pub(super) fn sample(
        &mut self,
        g: &mut impl Game,
        car: Handle,
        ped: Handle,
        key: u32,
        now: Instant,
    ) {
        if !past(self.sampled, now, 80) {
            return;
        }
        self.sampled = Some(now);
        if g.entity(N::SeatPed, &[car[0], car[1], u32::MAX as u64]) != Some(ped) {
            *self = Self {
                sampled: Some(now),
                ..Self::default()
            };
            return;
        }
        self.driver = true;
        // The player's own light key calls no setter: the lamps the game shows are sent (off, on, high
        // beam), indicators kept from what a script set.
        let lamps = g.int(N::HeadlightState, &car);
        let shown = match lamps {
            Some(0) => Some(1u8),
            Some(1) => Some(2),
            Some(2) => Some(6),
            _ => None,
        };
        let lights = match shown {
            Some(beam) => Some((self.lights.unwrap_or(0) & 24) | beam),
            None => self.lights,
        };
        let state = Signals {
            horn: g.call(N::HornPressed, &ped).map(|c| c[0] & 255 != 0),
            siren: g.call(N::SirenOn, &car).map(|c| c[0] & 255 != 0),
            station: if super::super::rules::allowed("radio") == Some(true) {
                g.call(N::RadioStation, &car).map(|c| c[0] as u32)
            } else {
                None
            },
            lights,
        };
        if diagnostics() {
            let tuned = if state.station.is_some() {
                g.int(N::RadioTuned, &car)
            } else {
                None
            };
            if self.observed != Some((lamps, tuned))
                || self.sent.is_none_or(|(k, s, _)| k != key || s != state)
            {
                tracing::info!(
                    key,
                    ?state,
                    ?lamps,
                    ?tuned,
                    "VIEngine vehicle signals: driver"
                );
                self.observed = Some((lamps, tuned));
            }
        }
        let beat = if state.horn == Some(true) { 160 } else { 1000 };
        if self
            .sent
            .is_some_and(|(k, s, t)| k == key && s == state && !past(Some(t), now, beat))
        {
            return;
        }
        self.sent = Some((key, state, now));
        network::send_line(state.line(key));
    }
}

#[derive(Default)]
pub(super) struct Receiver {
    applied: Signals,
    horn_at: Option<Instant>,
}
impl Receiver {
    pub(super) fn apply(
        &mut self,
        g: &mut impl Game,
        car: Handle,
        sample: Option<(Signals, Instant)>,
        now: Instant,
    ) {
        let [a, b] = car;
        let mut next = sample
            .filter(|(_, t)| !past(Some(*t), now, 2500))
            .map(|(s, _)| s)
            .unwrap_or_default();
        if super::super::rules::allowed("radio") != Some(true) {
            next.station = None;
        }
        if next.horn == Some(true) && sample.is_some_and(|(_, t)| !past(Some(t), now, 450)) {
            if past(self.horn_at, now, 180) && g.has(N::HornStop) {
                g.call(N::HornPlay, &[a, b, 250]);
                self.horn_at = Some(now);
            }
        } else if self.horn_at.take().is_some() {
            g.call(N::HornStop, &car);
        }
        let old = self.applied;
        if old.siren != next.siren && (next.siren.is_some() || old.siren == Some(true)) {
            g.call(N::SirenSet, &[a, b, u64::from(next.siren.unwrap_or(false))]);
        }
        if old.station != next.station
            && let Some(hash) = next.station
        {
            g.call(N::RadioChange, &[a, b, u64::from(hash), 1, 0]);
        }
        if old.lights != next.lights {
            if !lights(g, car, next.lights.unwrap_or(0)) { next.lights = old.lights; }
        }
        if diagnostics() && next != old {
            tracing::info!(?next, "VIEngine vehicle signals: received");
        }
        self.applied = next;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_the_current_drivers_car_is_observed() {
        let car = [7, 42];
        ME.with_borrow_mut(|me| {
            me.car = Some(car);
            me.signals = Sender::default();
        });
        observe_lights(car, N::Lights, 2, 0);
        ME.with_borrow_mut(|me| {
            assert_eq!(me.signals.lights, None);
            me.signals.driver = true;
            me.signals.lights = Some(10);
            // Reentrant engine work must not panic or echo.
            observe_lights(car, N::Beam, 1, 0);
        });
        observe_lights([7, 43], N::Beam, 1, 0);
        ME.with_borrow(|me| assert_eq!(me.signals.lights, Some(10)));
        observe_lights(car, N::Indicator, 0, 1);
        ME.with_borrow_mut(|me| {
            assert_eq!(me.signals.lights, Some(26));
            *me = Me::default();
        });
    }

    #[test]
    fn native_commands_preserve_other_lights() {
        let mut mask = 10; // Lua turned on headlights and the left indicator
        for (n, v, b, want) in [
            (N::Indicator, 0, 1, 26),
            (N::Beam, 1, 0, 30),
            (N::Indicator, 1, 0, 22),
            (N::Lights, 1, 0, 17),
            (N::Lights, 0, 0, 16),
            (N::Indicator, 0, 0, 0),
        ] {
            mask = merge_lights(mask, n, v, b).unwrap();
            assert_eq!(mask, want);
        }
        assert_eq!(merge_lights(2, N::Lights, 3, 0), None);
        assert_eq!(merge_lights(2, N::Indicator, 2, 1), None);
        assert_eq!(merge_lights(2, N::Indicator, 1, 2), None);
        for old in (0..32).filter(|v| valid_lights(*v)) {
            for n in [N::Lights, N::Beam, N::Indicator] {
                for value in 0..4 {
                    for enabled in 0..3 {
                        assert!(merge_lights(old, n, value, enabled).is_none_or(valid_lights));
                    }
                }
            }
        }
    }
    #[test]
    fn wire_bounds_and_round_trip() {
        for v in 0..=255u8 {
            let line = format!("1\t0\t4294967295\t{v}");
            let state = Signals::parse(&line.split('\t').collect::<Vec<_>>());
            assert_eq!(state.is_some(), valid_lights(v));
            if let Some(s) = state {
                assert_eq!(s.line(7), format!("SIGNAL\t7\t{line}\n"));
            }
        }
        assert!(Signals::parse(&["1", "0", "4294967296", "-"]).is_none());
        assert!(Signals::parse(&["1", "2", "0", "-"]).is_none());
    }
}
