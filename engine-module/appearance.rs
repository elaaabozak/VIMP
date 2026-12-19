//! What players look like to each other: their clothes, the paint and parts of
//! the vehicle they drive, and the map's objects they move or break.
//!
//! An outfit travels as the game's own items (`hash:variant,...` in hex), a
//! vehicle's look as its preset and its fitted items, an object as its model,
//! where it stood and where it is now. Each side only uses the game's own
//! functions for them; what the running build does not have stays off.

use std::collections::{HashMap, VecDeque};
use std::time::{Duration, Instant};

use super::network;
use super::replica::{Game, Handle, N, bits, gap, past, xy};

const MOST_TEXT: usize = 2048;

/// `hash:variant,...` of at most 96 items, in hex.
pub(super) fn outfit_from(text: &str) -> Option<Vec<(u32, u32)>> {
    if text.is_empty() || text.len() > MOST_TEXT {
        return None;
    }
    let items: Option<Vec<_>> = text
        .split(',')
        .map(|one| {
            let (hash, variant) = one.split_once(':')?;
            Some((u32::from_str_radix(hash, 16).ok()?, u32::from_str_radix(variant, 16).ok()?))
        })
        .collect();
    items.filter(|i| i.len() <= 96)
}
pub(super) fn outfit_text(mut items: Vec<(u32, u32)>) -> String {
    items.sort_unstable();
    items.iter().map(|(hash, variant)| format!("{hash:x}:{variant:x}")).collect::<Vec<_>>().join(",")
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(super) struct Look {
    pub preset: u32,
    /// Sorted.
    pub items: Vec<u32>,
}
impl Look {
    pub(super) fn of(g: &mut impl Game, car: Handle) -> Option<Look> {
        let (preset, mut items) = g.look(car)?;
        items.sort_unstable();
        Some(Look { preset, items })
    }
    pub(super) fn from(preset: &str, items: &str) -> Option<Look> {
        if items.len() > MOST_TEXT {
            return None;
        }
        let items: Option<Vec<u32>> =
            items.split(',').filter(|v| !v.is_empty()).map(|v| u32::from_str_radix(v, 16).ok()).collect();
        let mut items = items?;
        items.sort_unstable();
        items.truncate(200);
        Some(Look { preset: u32::from_str_radix(preset, 16).ok()?, items })
    }
    pub(super) fn text(&self) -> String {
        let items: Vec<_> = self.items.iter().map(|i| format!("{i:x}")).collect();
        format!("{:x}\t{}", self.preset, items.join(","))
    }
}

/// What this player's game last told of its own.
#[derive(Default)]
pub(super) struct Own {
    clothes_at: Option<Instant>,
    look_at: Option<Instant>,
    clothes: Option<(String, Instant)>,
    look: Option<(String, Instant)>,
}

/// What a character wears now, by the game's own capture into an outfit of its pool.
pub(super) fn capture(g: &mut impl Game, ped: Handle) -> Option<Vec<(u32, u32)>> {
    let outfit = g.call(N::OutfitMake, &[])?[0] as u32;
    if outfit & 0xFFFF == 0xFFFF {
        return None; // none is free
    }
    let items = if g.truth(N::OutfitCapture, &[ped[0], ped[1], u64::from(outfit)]) { g.outfit(outfit) } else { None };
    g.call(N::OutfitDrop, &[u64::from(outfit)]);
    items.filter(|i| !i.is_empty())
}

impl Own {
    /// Said when it changes, and now and then for those who missed it.
    fn tell(tag: &str, text: String, last: &mut Option<(String, Instant)>, now: Instant) {
        if text.len() > MOST_TEXT || last.as_ref().is_some_and(|(old, at)| *old == text && !past(Some(*at), now, 15_000)) {
            return;
        }
        network::send_line(format!("{tag}\t{text}\n"));
        *last = Some((text, now));
    }
    pub(super) fn tell_clothes(&mut self, g: &mut impl Game, ped: Handle, now: Instant) {
        if past(self.clothes_at, now, 3000) {
            self.clothes_at = Some(now);
            if let Some(items) = capture(g, ped) {
                Self::tell("OUTFIT", outfit_text(items), &mut self.clothes, now);
            }
        }
    }
    pub(super) fn tell_look(&mut self, g: &mut impl Game, car: Handle, key: u32, now: Instant) {
        if past(self.look_at, now, 2000) {
            self.look_at = Some(now);
            if let Some(look) = Look::of(g, car) {
                Self::tell("LOOK", format!("{key}\t{}", look.text()), &mut self.look, now);
            }
        }
    }
}

struct Fitting {
    outfit: u32,
    request: [u64; 2],
    since: Instant,
}

/// Puts an outfit on a character: built, streamed in, then worn.
#[derive(Default)]
pub(super) struct Dress {
    ped: Handle,
    want: Vec<(u32, u32)>,
    done: bool,
    tries: u8,
    next: Option<Instant>,
    fitting: Option<Fitting>,
}
impl Dress {
    pub(super) fn release(&mut self, g: &mut impl Game) {
        if let Some(f) = self.fitting.take() {
            g.call(N::OutfitDrop, &[u64::from(f.outfit)]);
        }
    }
    /// True once it is worn, or given up.
    pub(super) fn step(&mut self, g: &mut impl Game, ped: Handle, want: &[(u32, u32)], now: Instant) -> bool {
        if self.ped != ped || self.want != want {
            self.release(g);
            *self = Dress { ped, want: want.to_vec(), ..Dress::default() };
        }
        if self.done || want.is_empty() {
            return true;
        }
        if let Some(f) = &self.fitting {
            let [a, b] = f.request;
            if g.truth(N::OutfitLoaded, &[a, b]) {
                let worn = g.truth(N::OutfitWear, &[ped[0], ped[1], a, b, 0]);
                self.release(g);
                self.done = true;
                tracing::info!(worn, items = want.len(), "VIEngine replication: outfit");
            } else if past(Some(f.since), now, 10_000) {
                self.release(g);
                self.next = Some(now + Duration::from_secs(5));
            }
            return self.done;
        }
        if self.next.is_some_and(|t| now < t) {
            return false;
        }
        if self.tries >= 3 {
            self.done = true;
            tracing::warn!("VIEngine replication: an outfit could not be worn");
            return true;
        }
        self.tries += 1;
        self.next = Some(now + Duration::from_secs(5));
        let Some(outfit) = g.call(N::OutfitMake, &[]).map(|c| c[0] as u32).filter(|o| o & 0xFFFF != 0xFFFF) else {
            return false;
        };
        let mut taken = 0;
        for &(hash, variant) in want {
            // The game refuses what only its owner's character has.
            if g.truth(N::OutfitAdd, &[u64::from(outfit), u64::from(hash) | (u64::from(variant) << 32)]) {
                taken += 1;
            }
        }
        let request = if taken > 0 && g.stream_outfit(outfit) { g.call(N::OutfitRequest, &[u64::from(outfit)]) } else { None };
        let Some(r) = request else {
            g.call(N::OutfitDrop, &[u64::from(outfit)]);
            return false;
        };
        self.next = None;
        self.fitting = Some(Fitting { outfit, request: [r[0], r[1] & 0xFFFF_FFFF], since: now });
        false
    }
}

/// Gives a vehicle its driver's paint and parts: the preset, then what differs.
#[derive(Default)]
pub(super) struct Paint {
    car: Handle,
    want: Look,
    done: bool,
    tries: u8,
    next: Option<Instant>,
}
impl Paint {
    pub(super) fn finished(&self) -> bool { self.done }
    pub(super) fn step(&mut self, g: &mut impl Game, car: Handle, want: &Look, now: Instant) {
        if self.car != car || self.want != *want {
            // It stands a moment first; parts can depend on one another: a few tries.
            *self = Paint { car, want: want.clone(), next: Some(now + Duration::from_millis(1500)), ..Paint::default() };
        }
        if self.done || self.next.is_some_and(|t| now < t) {
            return;
        }
        self.next = Some(now + Duration::from_secs(2));
        let Some(have) = Look::of(g, car) else {
            self.tries += 1;
            self.done = self.tries >= 4;
            return;
        };
        if have == *want || self.tries >= 4 {
            self.done = true;
            return;
        }
        self.tries += 1;
        let part = |item: u32| [car[0], car[1], u64::from(item)];
        if want.preset != 0 && have.preset != want.preset {
            g.call(N::VehiclePreset, &part(want.preset)); // it brings its own parts: read again next time
            return;
        }
        for &item in have.items.iter().filter(|i| !want.items.contains(i)).take(40) {
            g.call(N::VehicleItemOff, &part(item));
        }
        for &item in want.items.iter().filter(|i| !have.items.contains(i)).take(40) {
            g.call(N::VehicleItemOn, &part(item));
        }
    }
}

// --- the map's objects ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) struct Moved {
    pub model: u64,
    /// Where the map has it, where it is now.
    pub from: [f32; 3],
    pub to: [f32; 3],
    pub rotation: [f32; 3],
    pub broken: bool,
}
impl Moved {
    /// `PROP <model> <from: 3> <to: 3> <rotation: 3> <broken>`.
    pub(super) fn from_fields(f: &[&str]) -> Option<Moved> {
        let number = |i: usize| f.get(i)?.parse::<f32>().ok().filter(|v| v.is_finite() && v.abs() < 100_000.);
        let three = |i: usize| Some([number(i)?, number(i + 1)?, number(i + 2)?]);
        Some(Moved {
            model: u64::from_str_radix(f.get(1)?, 16).ok().filter(|m| *m != 0)?,
            from: three(2)?,
            to: three(5)?,
            rotation: three(8)?,
            broken: *f.get(11)? == "1",
        })
    }
    fn line(&self) -> String {
        let ([a, b, c], [x, y, z], [p, q, r]) = (self.from, self.to, self.rotation);
        format!(
            "PROP\t{:x}\t{a:.2}\t{b:.2}\t{c:.2}\t{x:.2}\t{y:.2}\t{z:.2}\t{p:.1}\t{q:.1}\t{r:.1}\t{}\n",
            self.model,
            u8::from(self.broken)
        )
    }
}

struct Seen {
    model: u64,
    at: [f32; 3],
    since: Instant,
    /// Broken when last told (or seen first).
    broken: bool,
}

pub(super) struct Objects {
    seen: HashMap<u64, Seen>,
    waiting: VecDeque<Moved>,
    looked: Option<Instant>,
    pruned: Option<Instant>,
    radius: f32,
    most: usize,
    slow: u8,
}
impl Default for Objects {
    fn default() -> Self {
        Objects {
            seen: HashMap::new(),
            waiting: VecDeque::new(),
            looked: None,
            pruned: None,
            radius: 12.,
            most: 96,
            slow: 0,
        }
    }
}
impl Objects {
    pub(super) fn forget(&mut self) {
        self.seen.clear();
        self.waiting.clear();
    }

    pub(super) fn tick(&mut self, g: &mut impl Game, me: [f32; 3], news: impl Iterator<Item = Moved>, now: Instant) {
        self.waiting.extend(news);
        while self.waiting.len() > 512 {
            self.waiting.pop_front();
        }
        if self.slow >= 3 || !past(self.looked, now, 1000) {
            return;
        }
        self.looked = Some(now);
        let began = Instant::now();
        self.apply(g, me, now);
        self.watch(g, me, now);
        if past(self.pruned, now, 10_000) {
            self.pruned = Some(now); // far away, the game unloads them: their handles mean nothing then
            self.seen.retain(|_, s| gap(s.at, me) < 150.);
        }
        // A crowded place must not cost a frame: fewer and closer, then nothing.
        let took = began.elapsed().as_millis();
        if took > 6 {
            self.radius = (self.radius - 2.).max(6.);
            self.most = (self.most - 16).max(32);
        }
        if took > 15 {
            self.slow += 1;
            if self.slow == 3 {
                tracing::warn!("VIEngine replication: looking at the objects around is too slow here, they are no longer shared");
            }
        }
    }

    /// What the others moved, once the same object is loaded here.
    fn apply(&mut self, g: &mut impl Game, me: [f32; 3], now: Instant) {
        let mut looks = 0;
        let mut i = 0;
        while i < self.waiting.len() && looks < 4 {
            let m = self.waiting[i];
            let away = gap([m.from[0], m.from[1], 0.], [me[0], me[1], 0.]);
            if away > 120. {
                i += 1;
                continue;
            }
            looks += 1;
            let mut best: Option<(f32, Handle)> = None;
            for o in g.around(m.from, 3., 3, 64).unwrap_or_default() {
                if g.call(N::Model, &o).is_some_and(|c| c[0] == m.model)
                    && let Some(at) = g.vector(N::Coords, &[o[0], o[1], 0])
                    && best.is_none_or(|(d, _)| gap(at, m.from) < d)
                {
                    best = Some((gap(at, m.from), o));
                }
            }
            let Some((_, o)) = best else {
                // Close by and not there: moved already, or not on this map.
                if away < 40. { self.waiting.remove(i); } else { i += 1 }
                continue;
            };
            // Where the other left it: moved again from there (by anyone), it is told again.
            self.seen.insert(o[1], Seen { model: m.model, at: m.to, since: now, broken: m.broken });
            if m.broken {
                for part in 0..4 {
                    g.call(N::BreakObject, &[o[0], o[1], part]);
                }
            }
            g.call(N::SetCoords, &[o[0], o[1], xy(m.to[0], m.to[1]), bits(m.to[2]), 0, 0, 0, bits(-1.)]);
            let r = m.rotation;
            g.call(N::SetRotation, &[o[0], o[1], xy(r[0], r[1]), bits(r[2]), 2, 1]);
            self.waiting.remove(i);
        }
    }

    /// What this player moved: told at most every two seconds, each time a metre further or newly broken.
    fn watch(&mut self, g: &mut impl Game, me: [f32; 3], now: Instant) {
        for o in g.around(me, self.radius, 3, self.most).unwrap_or_default() {
            if g.truth(N::Attached, &o) || g.truth(N::IsMission, &o) {
                continue;
            }
            let Some(at) = g.vector(N::Coords, &[o[0], o[1], 0]) else { continue };
            let Some(seen) = self.seen.get_mut(&o[1]) else {
                if self.seen.len() < 8192
                    && let Some(model) = g.call(N::Model, &o).map(|c| c[0]).filter(|m| *m != 0)
                {
                    let broken = g.truth(N::ObjectBroken, &[o[0], o[1], 0]);
                    self.seen.insert(o[1], Seen { model, at, since: now, broken });
                }
                continue;
            };
            if !past(Some(seen.since), now, 2000) {
                continue;
            }
            let broken = g.truth(N::ObjectBroken, &[o[0], o[1], 0]);
            if gap(at, seen.at) < 1. && broken == seen.broken {
                continue;
            }
            // Told each time it moved again (user test 2026-12-18 18:02: objects were told once, ever).
            let rotation = g.vector(N::Rotation, &[o[0], o[1], 2]).unwrap_or_default();
            network::send_line(Moved { model: seen.model, from: seen.at, to: at, rotation, broken: broken && !seen.broken }.line());
            (seen.at, seen.since, seen.broken) = (at, now, broken);
        }
    }
}
