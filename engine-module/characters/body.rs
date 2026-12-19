//! This player's own character: another model than the story's, chosen by the
//! server (`player_model`) or by a script (`SetPlayerCharacter`).
//!
//! The game makes a character of that model, then gives it to the player. The
//! story's own one is kept, out of sight, and taken back at the end: deleting
//! it would break the game's scripts.
use super::super::{network, replica};
use super::{API, Ticket, action, characters_begin, characters_poll, bits, xy};
use replica::{Game, Handle, N, Title};
use std::cell::RefCell;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::time::{Duration, Instant};
use viengine_hle::vehicle::{self, PlayerPosition, Seat};

/// The model a script chose, 0 for the server's.
static CHOSEN: AtomicU64 = AtomicU64::new(0);
static CHANGING: AtomicBool = AtomicBool::new(false);
/// What this player is now, 0 for the story's character.
static CURRENT: AtomicU64 = AtomicU64::new(0);
/// A choice was made: the tries start again.
static ASKED: AtomicBool = AtomicBool::new(false);

pub(in super::super) fn choose(model: u64) {
    CHOSEN.store(model, Ordering::Relaxed);
    ASKED.store(true, Ordering::Release);
}
pub(in super::super) fn changing() -> bool {
    CHANGING.load(Ordering::Relaxed)
}
pub(in super::super) fn current() -> u64 {
    CURRENT.load(Ordering::Relaxed)
}
/// The connection is lost: the same one is waited for, or the game closes. The player keeps the character they have:
/// forgotten, another was put in its place after the reconnection, once out of the car (user test 2026-12-19 02:58).
pub(in super::super) fn session_ended() {
    let _ = CHOSEN.compare_exchange(0, current(), Ordering::Relaxed, Ordering::Relaxed);
}

const TRIES: u8 = 5;
/// How long a script's choice (the Freeroam menu's PLAY) is tried for. Past it the player keeps the
/// character they have: a change that came a minute later, in the middle of the game, swapped the
/// player's character with nobody asking (user test 2026-12-18 16:17: asked at 16:16:32, done at 16:17:39).
const GIVE_UP: Duration = Duration::from_secs(10);
/// How long a made character is offered again to the game before a new one is made.
const READY_WAIT: Duration = Duration::from_secs(6);

#[derive(Default)]
struct Body {
    ticket: Box<Ticket>,
    pending: Option<(Instant, u64)>,
    tries: u8,
    next: Option<Instant>,
    asked: Option<Instant>,
    /// The story's character, once left.
    story: Option<Handle>,
    /// The one made here, and its model.
    made: Option<(Handle, u64)>,
    /// What the server was told, and by whom.
    told: Option<(u32, u64)>,
    /// Since when the player is not the one made here.
    lost: Option<Instant>,
    /// Since when the game loads the model asked for.
    loading: Option<Instant>,
    broken: bool,
    /// Made, but the game did not give it to the player yet: asked again on the same one, the game
    /// takes it once it is ready (user test 2026-12-18 15:23: a new one each refusal worked 2 times in 10).
    ready: Option<(Handle, u64, Instant)>,
    /// When the two free-roam characters were last asked for: loaded from the loading screen on, so
    /// the one chosen is shown at once (user 2026-12-18 15:26).
    preload: Option<Instant>,
    /// When a script made its choice: the tries for it end [`GIVE_UP`] after.
    chosen_at: Option<Instant>,
}
thread_local! { static BODY: RefCell<Body> = RefCell::default(); }

/// On the game's script thread, a few times a second.
pub(in super::super) fn tick(sample: Option<(PlayerPosition, Handle)>, seat: Seat, now: Instant) {
    let Some((at, ped)) = sample else { return };
    BODY.with_borrow_mut(|b| {
        b.step([at.x, at.y, at.z], ped, seat, now);
        b.tell();
    });
}

impl Body {
    /// The server keeps it for the others; a new session has not heard it.
    fn tell(&mut self) {
        let model = self.made.map_or(0, |m| m.1);
        CURRENT.store(model, Ordering::Relaxed);
        let Some(id) = network::local_player_id() else {
            self.told = None;
            return;
        };
        if self.told != Some((id, model)) {
            let first = self.told.is_none();
            self.told = Some((id, model));
            if model != 0 || !first {
                network::send_line(format!("CHAR\t{model:016x}\n"));
            }
        }
    }

    fn step(&mut self, at: [f32; 3], ped: Handle, seat: Seat, now: Instant) {
        let joined = network::local_player_id().is_some();
        if !joined && self.made.is_some() {
            return; // the connection is lost for a moment: the character stays
        }
        let want = match CHOSEN.load(Ordering::Relaxed) {
            _ if !joined => 0,
            0 => network::own_start_character(),
            model => model,
        };
        if ASKED.swap(false, Ordering::AcqRel) {
            (self.tries, self.next, self.loading) = (0, None, None);
            self.chosen_at = joined.then_some(now);
        }
        let late = self.chosen_at.is_some_and(|t| now.saturating_duration_since(t) >= GIVE_UP);
        let mut g = Title;
        if joined && self.preload.is_none_or(|t| now.saturating_duration_since(t) >= Duration::from_secs(1)) {
            self.preload = Some(now);
            for model in network::START_MODELS {
                if !g.truth(N::ModelLoaded, &[model]) {
                    g.call(N::RequestModel, &[model, 0]);
                }
            }
        }
        // The game took its own character back (a mission, a respawn): the one made is no longer the player's.
        if let Some((made, _)) = self.made
            && made != ped
            && self.pending.is_none()
        {
            if now.saturating_duration_since(*self.lost.get_or_insert(now)) < Duration::from_secs(1) {
                return; // the change itself takes a frame or two
            }
            self.drop_made(&mut g);
            self.story = None;
        }
        self.lost = None;
        if self.broken {
            CHANGING.store(false, Ordering::Relaxed);
            return;
        }
        if self.pending.is_some() {
            self.wait(&mut g, at, ped, if late { 0 } else { want }, now);
            return;
        }
        if late && self.tries < TRIES && self.made.map_or(0, |m| m.1) != want {
            self.tries = TRIES;
            tracing::warn!(model = want, "VIEngine replication: this player's character change is given up, the character stays");
            if let (Some((made, _, _)), Some(api)) = (self.ready.take(), API.get()) {
                action(api, 6, made, &[]);
            }
        }
        if let Some((made, model, since)) = self.ready {
            CHANGING.store(true, Ordering::Relaxed);
            if !matches!(seat, Seat::None) {
                // At the wheel or seated: the character would be left there (as for a new one below).
            } else if model != want || now.saturating_duration_since(since) >= READY_WAIT {
                self.ready = None;
                self.tries += 1;
                self.next = Some(now + Duration::from_secs(1));
                tracing::warn!(model, "VIEngine replication: the game kept this player's character");
                if let Some(api) = API.get() {
                    action(api, 6, made, &[]);
                }
            } else if self.next.is_none_or(|t| now >= t) {
                self.next = Some(now + Duration::from_millis(250));
                if self.switch_to(&mut g, at, ped, made, model) {
                    self.ready = None;
                }
            }
            return;
        }
        let have = self.made.map_or(0, |m| m.1);
        let done = want == have || self.tries >= TRIES;
        CHANGING.store(!done, Ordering::Relaxed);
        // Not at the wheel, nor dead: the character would be left there.
        if done || !matches!(seat, Seat::None) || self.next.is_some_and(|t| now < t) || g.truth(N::Dead, &ped) {
            return;
        }
        if want == 0 {
            self.back_to_the_story(&mut g, at, ped, now);
            return;
        }
        if self.made.is_none() && g.call(N::Model, &ped).is_some_and(|c| c[0] == want) {
            self.tries = TRIES; // the story's character is that one already
            return;
        }
        self.request(at, want, now);
    }

    fn request(&mut self, at: [f32; 3], want: u64, now: Instant) {
        let (Some(api), Some(slot)) = (API.get(), viengine_loader::title_tls_index()) else { return };
        let load = self.asked.is_none_or(|t| now.saturating_duration_since(t) >= Duration::from_secs(3));
        if load {
            self.asked = Some(now);
        }
        let heading = vehicle::on_foot_heading().unwrap_or_default();
        let mut args = [want, xy(at[0], at[1]), bits(at[2] + 0.2), bits(heading), 0, 0, 1, 0, 0, 0, 1, 0, 0, 0];
        // SAFETY: as for the other players' characters: the exact build, the
        // title's TLS index, 14 initialized cells.
        match unsafe { characters_begin(api, &mut self.ticket, slot, args.as_mut_ptr(), i32::from(load)) } {
            2 => (self.pending, self.loading) = (Some((now, want)), None),
            1 => self.next = Some(now + Duration::from_millis(100)),
            0 if now.saturating_duration_since(*self.loading.get_or_insert(now)) < Duration::from_secs(20) => {
                self.next = Some(now + Duration::from_millis(250));
            }
            0 => {
                (self.tries, self.loading) = (TRIES, None);
                tracing::warn!(model = want, "VIEngine replication: the game has no such character");
            }
            -1 => {
                self.tries += 1;
                self.next = Some(now + Duration::from_secs(3));
                tracing::warn!(model = want, "VIEngine replication: the game refused this player's character");
            }
            _ => self.fault(),
        }
    }

    fn wait(&mut self, g: &mut Title, at: [f32; 3], ped: Handle, want: u64, now: Instant) {
        let (Some(api), Some(slot), Some((_, model))) = (API.get(), viengine_loader::title_tls_index(), self.pending) else { return };
        let mut made = [0; 2];
        // SAFETY: the ticket stays pinned until the task ends.
        match unsafe { characters_poll(api, &mut self.ticket, slot, made.as_mut_ptr()) } {
            0 => {}
            1 if made[0] != 0 && made != ped => {
                self.pending = None;
                if model == want {
                    self.become_it(g, at, ped, made, model, now);
                } else {
                    action(api, 6, made, &[]); // another choice came meanwhile
                }
            }
            -1 => {
                self.pending = None;
                self.tries += 1;
                self.next = Some(now + Duration::from_secs(3));
            }
            _ => self.fault(),
        }
    }

    fn become_it(&mut self, g: &mut Title, at: [f32; 3], ped: Handle, made: Handle, model: u64, now: Instant) {
        g.call(N::Mission, &[made[0], made[1], 1, 1]);
        self.next = Some(now + Duration::from_millis(250));
        if !self.switch_to(g, at, ped, made, model) {
            self.ready = Some((made, model, now));
        }
    }

    /// Gives `made` to the player; false while the game is not ready to take it.
    fn switch_to(&mut self, g: &mut Title, at: [f32; 3], ped: Handle, made: Handle, model: u64) -> bool {
        if !g.alive(made) {
            return false;
        }
        let heading = g.float(N::Heading, &ped).unwrap_or_default();
        // Not inside the player's own character: put there, the two pushed each other, the new one was
        // seen popping above the player and the game refused it (user test 2026-12-18 15:45). Unseen
        // beside the player until the game gives it, then in the player's place.
        g.call(N::Visible, &[made[0], made[1], 0, 0]);
        g.place(made, [at[0] + 1.5, at[1], at[2]], heading);
        super::super::game_locks::switch_free();
        if !g.truth(N::BecomePed, &[0, made[0], made[1], 0, 1, 1]) {
            return false;
        }
        g.place(made, at, heading);
        g.call(N::Visible, &[made[0], made[1], 1, 0]);
        match self.made.replace((made, model)) {
            Some((old, _)) => {
                if let Some(api) = API.get() {
                    action(api, 6, old, &[]);
                }
            }
            None => {
                self.story = Some(ped);
                g.call(N::Visible, &[ped[0], ped[1], 0, 0]);
                g.call(N::Invincible, &[ped[0], ped[1], 1]);
            }
        }
        g.call(N::Invincible, &[made[0], made[1], 0]);
        g.call(N::ResetCam, &[]);
        (self.tries, self.next) = (0, None);
        tracing::info!(model, "VIEngine replication: this player's character is changed");
        true
    }

    fn back_to_the_story(&mut self, g: &mut Title, at: [f32; 3], ped: Handle, now: Instant) {
        self.tries += 1;
        self.next = Some(now + Duration::from_secs(1));
        let Some(story) = self.story.filter(|s| g.alive(*s)) else {
            tracing::warn!("VIEngine replication: the story's character is gone, this one stays");
            return;
        };
        let heading = g.float(N::Heading, &ped).unwrap_or_default();
        g.call(N::Visible, &[story[0], story[1], 1, 0]);
        g.call(N::Invincible, &[story[0], story[1], 0]);
        g.place(story, at, heading);
        super::super::game_locks::switch_free();
        if g.truth(N::BecomePed, &[0, story[0], story[1], 0, 1, 1]) {
            self.drop_made(g);
            self.story = None;
            g.call(N::ResetCam, &[]);
            (self.tries, self.next) = (0, None);
            tracing::info!("VIEngine replication: the story's character is back");
        } else {
            g.call(N::Visible, &[story[0], story[1], 0, 0]);
            g.call(N::Invincible, &[story[0], story[1], 1]);
        }
    }

    fn drop_made(&mut self, _: &mut Title) {
        if let (Some((made, _)), Some(api)) = (self.made.take(), API.get()) {
            action(api, 6, made, &[]);
        }
    }

    fn fault(&mut self) {
        tracing::error!("VIEngine replication: this player's character can no longer be changed");
        (self.broken, self.pending) = (true, None);
    }
}
