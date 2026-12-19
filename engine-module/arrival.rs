//! When the player is really in the world: the loading screen goes and the
//! game's sounds come back then, not before.
//!
//! The character exists, and has a place, long before the game's own loading
//! screen is over. That screen draws fewer than fifteen things a frame, the
//! world more than a thousand.
//!
//! The game starts where the save is: on a server with a spawn of its own,
//! the player is taken there behind the cover, which waits for that place.

use std::cell::RefCell;
use std::time::{Duration, Instant};

/// Draws of a frame that shows the world, and of one that may (indoors).
const WORLD: u64 = 1500;
const SOMETHING: u64 = 300;
/// The longest the cover waits for the server's place once the player was taken there.
const MOVED: Duration = Duration::from_secs(45);

#[derive(Clone, Copy, Debug, PartialEq)]
enum Turn {
    Wait,
    /// Take the player to the server's place (again).
    Move,
    Arrived,
}

#[derive(Default)]
struct Arrival {
    placed: Option<Instant>,
    world: Option<Instant>,
    something: Option<Instant>,
    /// When the player was first taken to the server's place, and last.
    moved: Option<(Instant, Instant)>,
    done: bool,
}

/// Since when it holds; nothing as soon as it does not.
fn since(held: &mut Option<Instant>, on: bool, now: Instant) -> Duration {
    if !on {
        *held = None;
        return Duration::ZERO;
    }
    now.saturating_duration_since(*held.get_or_insert(now))
}

impl Arrival {
    /// `Arrived` once, when the player is in the world, at the server's `spawn` when it has one.
    fn step(&mut self, at: Option<[f32; 3]>, spawn: Option<[f32; 3]>, ground: bool, changing: bool, draws: u64, now: Instant) -> Turn {
        let placed = since(&mut self.placed, at.is_some_and(|p| p != [0.; 3]), now);
        let world = since(&mut self.world, draws >= WORLD, now);
        let something = since(&mut self.something, draws >= SOMETHING, now);
        if self.done || placed < Duration::from_secs(2) {
            return Turn::Wait;
        }
        if let (Some((first, last)), Some(spawn), Some(at)) = (self.moved, spawn, at) {
            let since_first = now.saturating_duration_since(first);
            let there = (at[0] - spawn[0]).hypot(at[1] - spawn[1]) < 30.0 && (at[2] - spawn[2]).abs() < 8.0;
            if since_first < MOVED {
                if !(there && ground) {
                    // The ground is not there yet, or the player fell through it.
                    (self.world, self.something) = (None, None);
                    if now.saturating_duration_since(last) >= Duration::from_millis(500) {
                        self.moved = Some((first, now));
                        return Turn::Move;
                    }
                    return Turn::Wait;
                }
                if since_first < Duration::from_secs(2) {
                    return Turn::Wait;
                }
            }
        }
        let shown = world >= Duration::from_secs(1) || something >= Duration::from_secs(10);
        // Never kept out for good by what cannot be read.
        let long = if self.moved.is_some() { Duration::from_secs(120) } else { Duration::from_secs(90) };
        let ready = shown && (ground && !changing || placed > Duration::from_secs(30)) || placed > long;
        if ready && self.moved.is_none() && spawn.is_some() && placed <= long {
            self.moved = Some((now, now));
            (self.world, self.something) = (None, None);
            return Turn::Move;
        }
        self.done = ready;
        if ready { Turn::Arrived } else { Turn::Wait }
    }
}

thread_local! { static ARRIVAL: RefCell<Arrival> = RefCell::default(); }

/// On the game's script thread, a few times a second.
pub(super) fn tick(at: Option<[f32; 3]>, ped: [u64; 2], ground: bool, changing: bool, now: Instant) {
    let draws = viengine_gpu::visp_draws_per_frame();
    let spawn = super::network::server_spawn();
    match ARRIVAL.with_borrow_mut(|a| a.step(at, spawn.map(|s| s.0), ground, changing, draws, now)) {
        Turn::Wait => {}
        Turn::Move => {
            if let Some((place, heading)) = spawn {
                tracing::info!(?at, ?place, ground, "VIMP: to the server's spawn");
                super::replica::bring(ped, place, heading);
            }
        }
        Turn::Arrived => {
            tracing::info!(draws, ground, "VIMP: in the world, the loading screen goes");
            viengine_hle::modules::vi_loading::mark_world_ready();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The seconds at which the cover goes, with the draws of each second.
    fn gone(draws: impl Fn(u64) -> u64, ground: bool, changing: impl Fn(u64) -> bool) -> Option<u64> {
        let (mut a, start) = (Arrival::default(), Instant::now());
        (0..1200).find(|t| a.step(Some([1., 2., 3.]), None, ground, changing(t / 10), draws(t / 10), start + Duration::from_millis(t * 100)) == Turn::Arrived).map(|t| t / 10)
    }

    #[test]
    fn the_games_own_loading_stays_covered() {
        // As a real session: 7 draws for 9 s, about a thousand for 7 s, then the world.
        let real = |s: u64| if s < 9 { 7 } else if s < 16 { 1000 } else { 6400 };
        assert_eq!(gone(real, true, |_| false), Some(17));
        assert_eq!(gone(|_| 6400, true, |_| false), Some(2));
        assert_eq!(gone(|_| 6400, true, |s| s < 8), Some(8), "the character first");
        assert_eq!(gone(|_| 400, true, |_| false), Some(10), "indoors");
        assert_eq!(gone(|_| 7, true, |_| false), Some(90), "never for good");
        assert_eq!(gone(|_| 6400, false, |_| false), Some(30));
        let mut a = Arrival::default();
        assert!(a.step(Some([0.; 3]), None, true, false, 6400, Instant::now()) == Turn::Wait && a.placed.is_none());
    }

    #[test]
    fn the_servers_place_comes_before_the_cover_goes() {
        let (mut a, start, spawn) = (Arrival::default(), Instant::now(), [500., 600., 10.]);
        let (mut at, mut moves, mut gone) = ([1., 2., 3.], 0, None);
        for t in 0..600u64 {
            let s = t / 10;
            // The world at the save from 5 s; at the new place the ground comes after 3 s.
            let ground = at[0] < 100. || s >= 8;
            let draws = if s < 5 { 7 } else if at[0] > 100. && s < 10 { 400 } else { 5000 };
            match a.step(Some(at), Some(spawn), ground, false, draws, start + Duration::from_millis(t * 100)) {
                Turn::Move => (at, moves) = (spawn, moves + 1),
                Turn::Arrived => { gone = Some(s); break }
                Turn::Wait => if !ground { at[2] -= 0.5 },
            }
        }
        assert!(moves > 1 && at[2] > 0., "held there until the ground is");
        assert_eq!(gone, Some(11));
        // A place whose ground never comes does not keep the player out.
        let (mut a, mut gone) = (Arrival::default(), None);
        for t in 0..2000u64 {
            if a.step(Some(spawn), Some(spawn), false, false, 5000, start + Duration::from_millis(t * 100)) == Turn::Arrived {
                gone = Some(t / 10);
                break;
            }
        }
        assert!(gone.is_some_and(|s| s <= 121), "{gone:?}");
    }
}
