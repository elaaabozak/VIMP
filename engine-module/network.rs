//! Engine-independent TCP worker for the in-game multiplayer session.
//!
//! It owns its socket and encryption state. The worker reads only the stable
//! atomic sample published by `multiplayer`; it never touches game memory or
//! invokes game code. Remote data is handed back through a bounded queue.

#[path = "local_bot.rs"]
pub(super) mod local_bot;
static REHEARSAL_ID: std::sync::atomic::AtomicU64=std::sync::atomic::AtomicU64::new(0);
pub(super) fn rehearsal_id()->Option<u32>{
    REHEARSAL_ID.load(Ordering::Acquire).checked_sub(1).map(|id| id as u32)
}
use std::collections::{HashMap, VecDeque};
use std::io::{self, Read};
use std::net::{SocketAddr, TcpStream, ToSocketAddrs};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

use anyhow::{Context, Result, bail};

use crate::multiplayer::secure::SecureChannel;

const MAX_PLAIN_BUFFER: usize = 8 * 1024 * 1024;
const MAX_SERVER_LINE_BYTES: usize = 1024 * 1024 + 512;
const MAX_REMOTE_UPDATES: usize = 1024;
const MAX_REMOTE_PLAYERS: usize = 64;
const MAX_REMOTE_HISTORY: usize = 16;
const INTERPOLATION_DELAY: Duration = Duration::from_millis(100);
const MAX_EXTRAPOLATION: Duration = Duration::from_millis(250);
/// Lines to the server from the script thread that are no player state.
const MAX_WAITING_LINES: usize = 256;
const CONNECT_TIMEOUT: Duration = Duration::from_secs(3);
const HANDSHAKE_TIMEOUT: Duration = Duration::from_secs(10);
const READ_TIMEOUT: Duration = Duration::from_millis(8);

static REMOTE_UPDATES: OnceLock<Mutex<VecDeque<RemoteUpdate>>> = OnceLock::new();
static REMOTE_HISTORY: OnceLock<Mutex<HashMap<u32, VecDeque<(Instant, RemotePlayerSnapshot)>>>> =
    OnceLock::new();
static OUTBOUND_BATCHES: OnceLock<crate::multiplayer::sync::SyncQueue> = OnceLock::new();
static WAITING_LINES: Mutex<Vec<String>> = Mutex::new(Vec::new());
/// Each player's clock: their first instant on ours, as the fastest packet told it.
static CLOCKS: Mutex<Option<HashMap<u32, f64>>> = Mutex::new(None);
static EPOCH: OnceLock<Instant> = OnceLock::new();
/// The character the server gives to everyone (`WORLD`), 0 for none.
static SERVER_CHARACTER: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
/// This player's first character when the server names none and the story is off: never a story protagonist.
static START_CHARACTER: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
static LOCAL_PLAYER_ID: AtomicU32 = AtomicU32::new(0);
static SHOW_RADAR: AtomicBool = AtomicBool::new(true);
static SHOW_VEHICLES: AtomicBool = AtomicBool::new(true);
static ANIMATE: AtomicBool = AtomicBool::new(true);
static SHOW_PLAYERS: AtomicBool = AtomicBool::new(true);
static LOCAL_PLAYER_ID_VALID: AtomicBool = AtomicBool::new(false);
static BOT_SESSION: AtomicBool = AtomicBool::new(false);
static ADMIN: AtomicBool = AtomicBool::new(false);
pub(super) fn rehearsal_admin() -> bool {
    BOT_SESSION.load(Ordering::Acquire) && LOCAL_PLAYER_ID_VALID.load(Ordering::Acquire)
        && ADMIN.load(Ordering::Acquire)
}
/// Whether the server of this session says this player is one of its admins.
pub(super) fn session_admin() -> bool {
    LOCAL_PLAYER_ID_VALID.load(Ordering::Acquire) && ADMIN.load(Ordering::Acquire)
}
/// Where the server makes its players appear (`spawn` of server.cfg) and their heading. Nothing in
/// a story session (the save's place is the story's), nor when the server gives no place.
static SERVER_SPAWN: Mutex<Option<([f32; 3], f32)>> = Mutex::new(None);
pub(super) fn server_spawn() -> Option<([f32; 3], f32)> {
    *SERVER_SPAWN.lock().unwrap_or_else(|e| e.into_inner())
}
fn spawn_of(fields: &[&str]) -> Option<([f32; 3], f32)> {
    let mut n = [0f32; 4];
    for (n, field) in n.iter_mut().zip(fields.get(1..5)?) {
        *n = field.parse().ok().filter(|v: &f32| v.is_finite() && v.abs() < 99_999.)?;
    }
    (n[..3] != [0.; 3] && fields.get(7) != Some(&"1")).then_some(([n[0], n[1], n[2]], n[3]))
}
static LOCAL_SNAPSHOT_SEQUENCE: AtomicU32 = AtomicU32::new(0);

#[derive(Clone, Debug, PartialEq)]
pub struct RemotePlayerSnapshot {
    pub(crate) incarnation: u64,
    pub stride: f32,
    pub player_id: u32,
    pub name: String,
    pub sequence: u32,
    pub position: [f32; 3],
    pub heading: f32,
    pub speed: f32,
    pub vehicle_id: Option<u64>,
    pub in_vehicle: Option<u32>,
    pub model_hash: Option<u32>,
    pub health: Option<f32>,
    pub armour: Option<f32>,
    pub owner_id: Option<i32>,
    pub server_time_ms: Option<u64>,
    pub velocity: Option<[f32; 3]>,
    pub rotation: Option<[f32; 3]>,
    pub state_flags: Option<u32>,
    pub weapon_hash: Option<u32>,
    pub aim: Option<[f32; 2]>,
    pub shots: Option<u32>,
    pub flight: Option<[f32; 6]>,
    pub spin: Option<[f32;3]>,
    pub seat_index: Option<i8>,
    pub seat_role: Option<crate::multiplayer::sync::VehicleSeatRole>,
    /// The model of the vehicle they drive, from a game that says it.
    pub vehicle_model: Option<u64>,
    /// The character they are shown with, when one was chosen.
    pub character: Option<u64>,
}

#[derive(Clone, Debug, PartialEq)]
pub enum RemoteUpdate {
    Reset,
    Player(RemotePlayerSnapshot),
    PlayerLeft { player_id: u32 },
    Vehicle(crate::multiplayer::sync::VehicleSnapshot),
    VehicleRemoved { vehicle_id: u32 },
    World(crate::multiplayer::sync::WorldSnapshot),
    SessionConfig(crate::multiplayer::sync::SessionConfig),
    Event(crate::multiplayer::sync::SyncEvent),
}

/// The connection is lost and waited for: everything stays as it is until the server has told it all again (`SYNCED`).
static LOST: AtomicBool = AtomicBool::new(false);

/// Our id in this session, also while a lost connection is waited for: the same player comes back.
pub(super) fn player_id() -> Option<u32> {
    (LOCAL_PLAYER_ID_VALID.load(Ordering::Acquire) || LOST.load(Ordering::Acquire)).then(|| LOCAL_PLAYER_ID.load(Ordering::Relaxed))
}

/// The server told everything again after a lost connection: what it did not tell is gone.
fn synced(told: &std::collections::HashMap<u32, u32>) {
    if !LOST.swap(false, Ordering::AcqRel) {
        return;
    }
    let left: Vec<u32> = REMOTE_HISTORY
        .get()
        .and_then(|h| h.lock().ok())
        .map(|h| h.keys().copied().filter(|id| !told.contains_key(id)).collect())
        .unwrap_or_default();
    tracing::info!(players_left = left.len(), "VIEngine network: back in the session, nothing was reset");
    for player_id in left {
        publish_remote(RemoteUpdate::PlayerLeft { player_id });
    }
    super::resources::synced();
    super::replica::synced();
}

/// Our id on the server, once it took us in.
pub(crate) fn local_player_id() -> Option<u32> {
    LOCAL_PLAYER_ID_VALID
        .load(Ordering::Acquire)
        .then(|| LOCAL_PLAYER_ID.load(Ordering::Relaxed))
}

static CHOOSING: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
pub(super) fn defer_random_character() { CHOOSING.store(true, Ordering::Release); }
pub(super) fn reset_character_menu() { CHOOSING.store(false, Ordering::Release); }

/// The character this player starts with: the server's, else one picked at the join.
pub(super) fn own_start_character() -> u64 {
    match SERVER_CHARACTER.load(Ordering::Relaxed) {
        0 if CHOOSING.load(Ordering::Acquire) => 0,
        0 => START_CHARACTER.load(Ordering::Relaxed),
        given => given,
    }
}

/// Ordinary people of the game a player can start as (the same two as the freeroam menu).
pub(super) const START_MODELS: [u64; 2] = [0x359C_45C3_DC9C_9E9C, 0x6F4A_92E7_7592_F563];

fn pick_start(story: bool, seed: u128) -> u64 {
    if story { 0 } else { START_MODELS[(seed % START_MODELS.len() as u128) as usize] }
}

/// Leaves a line for the network worker; dropped when the server is not there to take it.
pub(super) fn send_line(line: String) {
    if !LOCAL_PLAYER_ID_VALID.load(Ordering::Acquire) {
        return;
    }
    let mut waiting = WAITING_LINES.lock().unwrap_or_else(|e| e.into_inner());
    if waiting.len() < MAX_WAITING_LINES {
        waiting.push(line);
    }
}
pub(super) fn take_lines() -> Vec<String> {
    std::mem::take(&mut *WAITING_LINES.lock().unwrap_or_else(|e| e.into_inner()))
}

/// Pops one update without making the game thread wait for the network worker.
pub fn try_pop_remote_update() -> Option<RemoteUpdate> {
    REMOTE_UPDATES
        .get_or_init(|| Mutex::new(VecDeque::new()))
        .try_lock()
        .ok()?
        .pop_front()
}

/// Drains up to `limit` updates in one non-blocking game-thread handoff.
pub fn try_drain_remote_updates(limit: usize) -> Option<Vec<RemoteUpdate>> {
    let updates = REMOTE_UPDATES.get_or_init(|| Mutex::new(VecDeque::new()));
    let mut updates = updates.try_lock().ok()?;
    let count = limit.min(updates.len());
    Some(updates.drain(..count).collect())
}

/// Queues a validated gameplay batch for the network worker without touching
/// the socket from the title's script thread.
pub fn try_queue_sync_batch(
    batch: crate::multiplayer::sync::SyncBatch,
) -> Result<
    (),
    (
        crate::multiplayer::sync::QueueError,
        crate::multiplayer::sync::SyncBatch,
    ),
> {
    OUTBOUND_BATCHES
        .get_or_init(|| {
            crate::multiplayer::sync::SyncQueue::new(16)
                .expect("the fixed outbound queue capacity is valid")
        })
        .try_push(batch)
}

#[derive(Default)]
struct Motion {
    previous: Option<(u32, Instant, crate::multiplayer::sync::Vec3)>,
    heading: Option<f32>,
}
impl Motion {
    fn sample(&mut self, player: &mut crate::multiplayer::sync::PlayerSnapshot, now: Instant) {
        use crate::multiplayer::sync::Vec3;
        let Some(p) = player.transform.position else {
            return;
        };
        let Some((id, time, q)) = self.previous.replace((player.player_id, now, p)) else {
            return;
        };
        let dt = now.saturating_duration_since(time).as_secs_f32();
        if id != player.player_id || !(0.01..=0.5).contains(&dt) {
            self.heading = None;
            return;
        }
        let v = Vec3 {
            x: (p.x - q.x) / dt,
            y: (p.y - q.y) / dt,
            z: (p.z - q.z) / dt,
        };
        // Teleports start a new trajectory.
        if !(0.0..250.0).contains(&v.x.hypot(v.y).hypot(v.z)) {
            self.heading = None;
            return;
        }
        if v.x.hypot(v.y) > 0.1 {
            self.heading = Some((-v.x).atan2(v.y).rem_euclid(std::f32::consts::TAU));
        }
        player.heading = self.heading;
        player.transform.velocity = Some(v);
    }
}

/// Called from the selected title script thread after a verified local capture.
/// The queue uses try-lock only, so it cannot stall gameplay on socket I/O.
pub(crate) fn queue_captured_local_player() {
    if !LOCAL_PLAYER_ID_VALID.load(Ordering::Acquire) {
        return;
    }
    let player_id = LOCAL_PLAYER_ID.load(Ordering::Relaxed);
    let sequence = LOCAL_SNAPSHOT_SEQUENCE
        .fetch_add(1, Ordering::Relaxed)
        .wrapping_add(1);
    let Some(mut player) = crate::multiplayer::local_player_sync_snapshot(player_id, sequence)
    else {
        return;
    };
    if !SHOW_VEHICLES.load(Ordering::Relaxed) {
        player.seat_role = None;
    }
    // The whole state gives the character's own place, the vehicle's only without it.
    let vehicle = player
        .seat_role
        .filter(|_| player.full.is_none())
        .and_then(|_| viengine_hle::vehicle::occupied_transform());
    if let Some((p, _)) = vehicle {
        player.transform.position = Some(crate::multiplayer::sync::Vec3 {
            x: p.x,
            y: p.y,
            z: p.z,
        });
    }
    // The on-foot capture supplies coordinates. Derive motion on the
    // producer thread, before queue delays can distort the time interval.
    thread_local! { static MOTION: std::cell::RefCell<Motion> = Default::default(); }
    MOTION.with(|state| state.borrow_mut().sample(&mut player, Instant::now()));
    if let Some((_, heading)) = vehicle {
        player.heading = Some(heading);
    } else if let Some(heading) = player.full.and_then(|f| f.heading) {
        player.heading = Some(heading);
    } else if player.seat_role.is_none()
        && let Some(facing) = viengine_hle::vehicle::on_foot_heading()
    {
        player.heading = Some(facing);
    }
    let batch = crate::multiplayer::sync::SyncBatch {
        players: vec![player],
        ..crate::multiplayer::sync::SyncBatch::default()
    };
    if let Err((error, _batch)) = try_queue_sync_batch(batch)
        && !matches!(
            error,
            crate::multiplayer::sync::QueueError::Full
                | crate::multiplayer::sync::QueueError::Contended
        )
    {
        tracing::debug!(
            ?error,
            "VIEngine network: local player snapshot could not enter outbound queue"
        );
    }
}

/// Returns a presentation-time player state, interpolated about 100 ms behind
/// packet arrival. This only reads replicated state; game entity application
/// remains on the title's script thread.
pub fn sample_remote_player(player_id: u32) -> Option<RemotePlayerSnapshot> {
    let history = REMOTE_HISTORY
        .get_or_init(|| Mutex::new(HashMap::new()))
        .try_lock()
        .ok()?;
    sample_at(history.get(&player_id)?, Instant::now())
}

fn sample_at(
    samples: &VecDeque<(Instant, RemotePlayerSnapshot)>,
    now: Instant,
) -> Option<RemotePlayerSnapshot> {
    // While a lost connection is waited for, the others stay where they were (one may be at the wheel of the
    // vehicle this player sits in).
    let lost = LOST.load(Ordering::Acquire);
    let age = now.saturating_duration_since(samples.back()?.0);
    if age > if lost { LOST_WAIT + Duration::from_secs(5) } else { Duration::from_secs(5) } {
        return None;
    }
    let first = samples.front()?;
    let target = now.checked_sub(INTERPOLATION_DELAY).unwrap_or(first.0);

    if target <= first.0 {
        return Some(first.1.clone());
    }

    let mut before = first;
    for after in samples.iter().skip(1) {
        if target <= after.0 {
            let span = after.0.duration_since(before.0).as_secs_f32();
            let elapsed = target.duration_since(before.0).as_secs_f32();
            let amount = if span > 0.0 {
                (elapsed / span).clamp(0.0, 1.0)
            } else {
                1.0
            };
            return Some(interpolate_player(&before.1, &after.1, amount, span));
        }
        before = after;
    }

    let (arrived, latest) = samples.back()?;
    let mut state = latest.clone();
    let ahead = target.saturating_duration_since(*arrived);
    if let Some(velocity) = state.velocity {
        // Held where it got to after that: going back to the last state would show as a jump.
        let seconds = ahead.min(MAX_EXTRAPOLATION).as_secs_f32();
        for axis in 0..3 {
            state.position[axis] += velocity[axis] * seconds;
        }
    }
    if lost && age > Duration::from_secs(1) {
        state.velocity = state.velocity.map(|_| [0.; 3]);
        state.speed = 0.;
    }
    Some(state)
}

/// Sample the entire scene at one presentation time without waiting on I/O.
pub(crate) fn scene_players(now: Instant) -> Vec<RemotePlayerSnapshot> {
    try_players(now).unwrap_or_default()
}

// A busy history must not be interpreted as everyone disconnecting.
pub(super) fn try_players(now: Instant) -> Option<Vec<RemotePlayerSnapshot>> {
    if !SHOW_PLAYERS.load(Ordering::Relaxed) {
        return Some(vec![]);
    }
    // Nobody was ever seen: alone here, which is an answer too (the clock, the weather and the
    // standing vehicles are kept in the same turn).
    let Some(history) = REMOTE_HISTORY.get() else { return Some(vec![]) };
    let history = history.try_lock().ok()?;
    Some(
        history
            .values()
            .filter_map(|s| {
                let mut p = sample_at(s, now)?;
                if !SHOW_VEHICLES.load(Ordering::Relaxed) {
                    p.seat_role = None;
                    p.vehicle_id = None;
                    p.in_vehicle = None;
                    p.seat_index = None;
                    p.vehicle_model = None;
                }
                let given = SERVER_CHARACTER.load(Ordering::Relaxed);
                p.character = super::replica::character(p.player_id).or((given != 0).then_some(given));
                if !ANIMATE.load(Ordering::Relaxed) {
                    p.speed = 0.;
                    p.stride = 0.;
                }
                Some(p)
            })
            .collect(),
    )
}

fn markers(origin: [f32; 2], now: Instant) -> Vec<[f32; 2]> {
    let Some(history) = REMOTE_HISTORY.get().and_then(|h| h.lock().ok()) else {
        return vec![];
    };
    history
        .values()
        .filter_map(|samples| {
            let p = sample_at(samples, now)?.position;
            let x = p[0] - origin[0];
            let y = origin[1] - p[1];
            let range = x.hypot(y).max(100.);
            range.is_finite().then_some([x / range, y / range])
        })
        .collect()
}

fn draw_radar(w: u32, h: u32, points: &[[f32; 2]]) -> Option<(u32, u32, Vec<[u8; 4]>)> {
    let size = (h / 7).min(w / 6).min(256);
    if size < 48 || points.is_empty() {
        return None;
    }
    let c = size as f32 * 0.5;
    let r = c * 0.91;
    let mut pixels = vec![[0; 4]; (size * size) as usize];
    for (i, pixel) in pixels.iter_mut().enumerate() {
        let x = (i as u32 % size) as f32 + 0.5 - c;
        let y = (i as u32 / size) as f32 + 0.5 - c;
        let d = x.hypot(y);
        if d > r + 1. {
            continue;
        }
        *pixel = if d > r - 0.8 {
            let t = (x / r + 1.) * 0.5;
            [
                (54. + 199. * t) as u8,
                (234. - 154. * t) as u8,
                (255. - 75. * t) as u8,
                210,
            ]
        } else if x.abs().min(y.abs()) < 0.6 || (d - r * 0.5).abs() < 0.6 {
            [76, 90, 120, 160]
        } else {
            [12, 15, 34, 170]
        };
    }
    for (i, [x, y]) in std::iter::once([0., 0.])
        .chain(points.iter().copied())
        .enumerate()
    {
        let (cx, cy) = (c + x * r, c + y * r);
        let radius = (c * 0.056).max(2.);
        let margin = radius * 2.;
        for row in (cy - margin) as u32..size.min((cy + margin).ceil() as u32) {
            for col in (cx - margin) as u32..size.min((cx + margin).ceil() as u32) {
                let d = (row as f32 + 0.5 - cy).hypot(col as f32 + 0.5 - cx);
                let pixel = &mut pixels[(row * size + col) as usize];
                let color = if i == 0 {
                    [64, 235, 255, 255]
                } else {
                    [255, 79, 165, 255]
                };
                if d < radius {
                    *pixel = color;
                } else if d < margin && pixel[3] < 240 {
                    let k = (1. - d / margin) * 1.5;
                    for j in 0..3 {
                        pixel[j] = (pixel[j] as f32 * (1. - k) + color[j] as f32 * k) as u8;
                    }
                }
            }
        }
    }
    Some((size, size, pixels))
}

fn interpolate_player(
    before: &RemotePlayerSnapshot,
    after: &RemotePlayerSnapshot,
    amount: f32,
    span: f32,
) -> RemotePlayerSnapshot {
    let mut state = if amount < 0.5 {
        before.clone()
    } else {
        after.clone()
    };
    // Do not average the outgoing velocity with the incoming one at a bounce.
    if state.state_flags.unwrap_or_default() & super::replica::IMPACT != 0 {
        return state;
    }
    let blend = |a: f32, b: f32| a + (b - a) * amount;
    for axis in 0..3 {
        state.position[axis] = blend(before.position[axis], after.position[axis]);
    }
    state.heading = interpolate_heading(before.heading, after.heading, amount);
    state.stride = blend(before.stride, after.stride);
    state.speed = blend(before.speed, after.speed);
    if let (Some(a), Some(b)) = (before.velocity, after.velocity) {
        state.velocity = Some(std::array::from_fn(|axis| blend(a[axis], b[axis])));
        if a == [0.; 3] && b == [0.; 3] && span > 0. {
            // The server keeps velocities to itself: the two places tell it.
            let between = std::array::from_fn(|axis| (after.position[axis] - before.position[axis]) / span);
            state.velocity = Some(between);
        } else if span > 0. && span <= 0.3 {
            // Through both places at both speeds: no corner at each state.
            let (t, t2) = (amount, amount * amount);
            let t3 = t2 * t;
            for axis in 0..3 {
                state.position[axis] = (2. * t3 - 3. * t2 + 1.) * before.position[axis]
                    + (t3 - 2. * t2 + t) * span * a[axis]
                    + (3. * t2 - 2. * t3) * after.position[axis]
                    + (t3 - t2) * span * b[axis];
            }
        }
    }
    if let (Some(a), Some(b)) = (before.rotation, after.rotation) {
        // Its unit is told by its size: degrees once past a turn in radians.
        let turn = if a.iter().chain(&b).any(|v| v.abs() > 6.5) { 360. } else { std::f32::consts::TAU };
        state.rotation = Some(std::array::from_fn(|axis| {
            let way = (b[axis] - a[axis] + turn * 0.5).rem_euclid(turn) - turn * 0.5;
            a[axis] + way * amount
        }));
    }
    state
}

/// When a state was taken, on this game's clock: their time plus the smallest
/// delay seen, so that the network's jitter does not bend their way.
fn taken_at(player_id: u32, sent_ms: u64, arrived: Instant) -> Instant {
    let epoch = *EPOCH.get_or_init(|| arrived.checked_sub(Duration::from_secs(60)).unwrap_or(arrived));
    let arrived_ms = arrived.saturating_duration_since(epoch).as_secs_f64() * 1000.;
    let delay = arrived_ms - sent_ms as f64;
    let mut clocks = CLOCKS.lock().unwrap_or_else(|e| e.into_inner());
    let offset = clocks.get_or_insert_default().entry(player_id).or_insert(delay);
    if delay < *offset || (delay - *offset).abs() > 3000. {
        *offset = delay; // a faster packet, or their game started again
    } else {
        *offset += (delay - *offset) * 0.002; // follows a slow drift
    }
    let at = (sent_ms as f64 + *offset).clamp(0., arrived_ms);
    epoch + Duration::from_secs_f64(at / 1000.)
}

fn interpolate_heading(before: f32, after: f32, amount: f32) -> f32 {
    let tau = std::f32::consts::TAU;
    let delta = (after - before + std::f32::consts::PI).rem_euclid(tau) - std::f32::consts::PI;
    (before + delta * amount).rem_euclid(tau)
}

fn remember_remote(update: &RemoteUpdate) {
    let history = REMOTE_HISTORY.get_or_init(|| Mutex::new(HashMap::new()));
    let Ok(mut history) = history.lock() else {
        return;
    };
    match update {
        RemoteUpdate::Reset => {
            history.clear();
            *CLOCKS.lock().unwrap_or_else(|e| e.into_inner()) = None;
            super::replica::session_ended();
            super::calls::session_ended();
            super::rules::transport_lost();
            super::voice::session_ended();
            super::characters::body::session_ended();
        }
        RemoteUpdate::Player(snapshot) => {
            let mut snapshot = snapshot.clone();
            let samples = history.entry(snapshot.player_id).or_default();
            let mut now = Instant::now();
            if let Some(sent) = snapshot.server_time_ms {
                now = taken_at(snapshot.player_id, sent, now);
                if let Some((last, _)) = samples.back() {
                    now = now.max(*last + Duration::from_millis(1));
                }
            }
            static NEXT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
            if samples
                .back()
                .is_some_and(|(_, old)| old.name != snapshot.name)
            {
                samples.clear();
            }
            snapshot.incarnation = samples
                .back()
                .map(|(_, old)| old.incarnation)
                .unwrap_or_else(|| NEXT.fetch_add(1, Ordering::Relaxed));
            if let Some((at, previous)) = samples.back() {
                let [x, y, z] =
                    std::array::from_fn(|i| snapshot.position[i] - previous.position[i]);
                let dt = now.duration_since(*at).as_secs_f32();
                if dt > 1.0
                    || previous.seat_role != snapshot.seat_role
                    || previous.vehicle_id != snapshot.vehicle_id
                    || x.hypot(y).hypot(z) > 10.0 + 250.0 * dt
                {
                    samples.clear();
                } else {
                    let distance = x.hypot(y);
                    let reverse = snapshot.seat_role.is_some()
                        && -snapshot.heading.sin() * x + snapshot.heading.cos() * y < 0.;
                    snapshot.stride = previous.stride + if reverse { -distance } else { distance };
                }
            }
            samples.push_back((now, snapshot));
            while samples.len() > MAX_REMOTE_HISTORY {
                samples.pop_front();
            }
        }
        RemoteUpdate::PlayerLeft { player_id } => {
            history.remove(player_id);
            if let Some(clocks) = CLOCKS.lock().unwrap_or_else(|e| e.into_inner()).as_mut() {
                clocks.remove(player_id);
            }
            super::replica::player_left(*player_id);
            super::lua::player_left(*player_id);
        }
        _ => {}
    }
}

fn publish_remote(update: RemoteUpdate) {
    match &update {
        RemoteUpdate::SessionConfig(c) => {
            SHOW_RADAR.store(c.show_minimap && c.show_game_hud, Ordering::Relaxed);
            SHOW_VEHICLES.store(c.sync_vehicles, Ordering::Relaxed);
            ANIMATE.store(c.sync_animations, Ordering::Relaxed);
            SHOW_PLAYERS.store(c.sync_players, Ordering::Relaxed);
        }
        RemoteUpdate::Reset => {
            for flag in [&SHOW_RADAR, &SHOW_VEHICLES, &ANIMATE, &SHOW_PLAYERS] {
                flag.store(true, Ordering::Relaxed);
            }
        }
        _ => {}
    }
    remember_remote(&update);
    let queue = REMOTE_UPDATES.get_or_init(|| Mutex::new(VecDeque::new()));
    let Ok(mut queue) = queue.lock() else {
        return;
    };

    // Position snapshots are state, not events: replace a queued older sample
    // for the same player so a slow game thread never spends seconds replaying
    // stale transforms. Keep leave notifications ordered and distinct.
    match &update {
        RemoteUpdate::Reset => queue.clear(),
        RemoteUpdate::Player(snapshot) => {
            queue.retain(|queued| {
                !matches!(queued, RemoteUpdate::Player(old) if old.player_id == snapshot.player_id)
            });
        }
        RemoteUpdate::PlayerLeft { player_id } => {
            queue.retain(|queued| match queued {
                RemoteUpdate::Player(old) => old.player_id != *player_id,
                RemoteUpdate::PlayerLeft { player_id: old } => *old != *player_id,
                RemoteUpdate::Event(crate::multiplayer::sync::SyncEvent::Voice(frame)) => {
                    frame.player_id != *player_id
                }
                _ => true,
            });
        }
        RemoteUpdate::Vehicle(snapshot) => {
            queue.retain(|queued| {
                !matches!(queued, RemoteUpdate::Vehicle(old) if old.vehicle_id == snapshot.vehicle_id)
            });
        }
        RemoteUpdate::VehicleRemoved { vehicle_id } => {
            queue.retain(|queued| match queued {
                RemoteUpdate::Vehicle(old) => old.vehicle_id != *vehicle_id,
                RemoteUpdate::VehicleRemoved { vehicle_id: old } => *old != *vehicle_id,
                _ => true,
            });
        }
        RemoteUpdate::World(_) => {
            queue.retain(|queued| !matches!(queued, RemoteUpdate::World(_)));
        }
        RemoteUpdate::SessionConfig(_) => {
            queue.retain(|queued| !matches!(queued, RemoteUpdate::SessionConfig(_)));
        }
        RemoteUpdate::Event(crate::multiplayer::sync::SyncEvent::Voice(frame)) => {
            let queued_voice_from_player = queue.iter().any(|queued| {
                matches!(queued,
                    RemoteUpdate::Event(crate::multiplayer::sync::SyncEvent::Voice(old))
                    if old.player_id == frame.player_id
                )
            });
            let voice_players = queue
                .iter()
                .filter(|queued| {
                    matches!(
                        queued,
                        RemoteUpdate::Event(crate::multiplayer::sync::SyncEvent::Voice(_))
                    )
                })
                .count();
            if !queued_voice_from_player && voice_players >= MAX_REMOTE_PLAYERS {
                return;
            }
            queue.retain(|queued| {
                !matches!(queued,
                    RemoteUpdate::Event(crate::multiplayer::sync::SyncEvent::Voice(old))
                    if old.player_id == frame.player_id
                )
            });
        }
        RemoteUpdate::Event(_) => {}
    }

    if queue.len() >= MAX_REMOTE_UPDATES {
        queue.pop_front();
    }
    queue.push_back(update);
}

struct Config {
    address: String,
    session: String,
    server_identity: String,
}

impl Config {
    fn from_environment() -> Option<Self> {
        let address = std::env::var("VI_MP_SERVER").ok()?;
        let session = std::env::var("VI_MP_SESSION").ok()?;
        let server_identity = std::env::var("VI_MP_SERVERKEY").ok()?;
        if address.is_empty()
            || address.len() > 512
            || session.is_empty()
            || session.len() > 512
            || !session.bytes().all(|b| b.is_ascii_graphic() && b != b'\t')
            || server_identity.len() != 128
            || !server_identity.bytes().all(|b| b.is_ascii_hexdigit())
        {
            tracing::warn!(
                "VIEngine network: invalid or incomplete join parameters; connection not started"
            );
            return None;
        }
        Some(Self {
            address,
            session,
            server_identity,
        })
    }
}

/// Owns the connection worker for the lifetime of the game process.
pub(crate) struct NetworkGuard {
    rehearsal: Option<JoinHandle<()>>,
    stop: Arc<AtomicBool>,
    worker: Option<JoinHandle<()>>,
}

pub(crate) fn start_from_environment() -> Option<NetworkGuard> {
    if !crate::mods::is_multiplayer() {
        return None;
    }
    let config = Config::from_environment()?;
    let stop = Arc::new(AtomicBool::new(false));
    let thread_stop = Arc::clone(&stop);
    let endpoint = config.address.clone();
    let identity = config.server_identity.clone();
    let worker = match thread::Builder::new()
        .name("vimp-network".to_owned())
        .spawn(move || network_loop(config, thread_stop))
    {
        Ok(worker) => worker,
        Err(error) => {
            tracing::error!(%error, "VIEngine network: could not start the network worker");
            return None;
        }
    };
    Some(NetworkGuard {
        rehearsal: local_bot::start(&endpoint, &identity, Arc::clone(&stop)),
        stop,
        worker: Some(worker),
    })
}

impl Drop for NetworkGuard {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Release);
        if let Some(bot) = self.rehearsal.take() {
            bot.thread().unpark();
            let _ = bot.join();
        }
        if let Some(worker) = self.worker.take() {
            worker.thread().unpark();
            let _ = worker.join();
        }
    }
}

/// How long a lost connection is waited for, a message on screen, before the game closes and the
/// launcher opens the server list again (its exit code for that, as the pause menu's Disconnect).
const LOST_WAIT: Duration = Duration::from_secs(15);
const TO_BROWSER: u32 = 0x5642;
/// The server sent the player away (kick, refused session): no point in waiting for it.
static SENT_AWAY: AtomicBool = AtomicBool::new(false);
static SENT_AWAY_WHY: Mutex<String> = Mutex::new(String::new());

/// The message while the connection is lost: why, and the seconds left.
const LOST_PAGE: &str = ":vimp-disconnect";

fn hide_lost() {
    viengine_hle::modules::pages::clear(LOST_PAGE);
    viengine_hle::modules::pages::show();
}

fn show_lost(why: &str, left: u64, retrying: bool) {
    use viengine_hle::modules::pages::{self, Align, Element, Kind, Look};
    let cyan = [65, 231, 255, 255];
    let pink = [255, 78, 162, 255];
    let panel = [0.26, 0.354, 0.48, 0.292];
    let put = |id, layer, kind, place, colour, mut look: Look| {
        look.layer = layer;
        pages::set(LOST_PAGE, id, Element { kind, place, colour, look });
    };
    put("shade", 10000, Kind::Rect { radius: 0.0 }, [0.,0.,1.,1.], [6,7,18,159], Look::default());
    put("card", 10001, Kind::Rect { radius: 0.022 }, panel, [19,26,41,252],
        Look { to: Some([36,26,46,252]), ..Look::default() });
    // No `soft` with `line`: a glow fills the whole box (a mauve block half the screen wide, user 2026-12-19).
    put("rim", 10002, Kind::Rect { radius: 0.022 }, panel, cyan,
        Look { to: Some(pink), line: 0.003, ..Look::default() });
    let text = |id, y, text: String, size, title, colour| {
        put(id, 10003, Kind::Text { text, size, bold: title, align: Align::Center },
            [0.278,y,0.444,0.056], colour, Look { title, middle: true, ..Look::default() });
    };
    text("title", 0.383, if retrying { "CONNECTION LOST" } else { "DISCONNECTED" }.into(), 0.036, true, [250,250,255,255]);
    let mut reason: String = why.chars().filter(|c| !c.is_control()).take(60).collect();
    if reason.trim().is_empty() || retrying {
        reason = if retrying { "Trying to reconnect to the server…" } else { "The server closed the connection." }.into();
    }
    while reason.len() > 3 && pages::measure(&reason, 0.021, false, false) > 0.41 {
        reason.pop();
    }
    text("reason", 0.46, reason, 0.021, false, [223,226,240,255]);
    text("timer", 0.536, format!("Back to the server list in {left} s"), 0.021, false, cyan);
    let remaining = (left as f32 / LOST_WAIT.as_secs_f32()).min(1.0);
    put("time", 10003, Kind::Rect { radius: 0.003 }, [0.31,0.606,0.38 * remaining,0.006], pink,
        Look { to: Some(cyan), ..Look::default() });
    pages::show();
}

fn network_loop(config: Config, stop: Arc<AtomicBool>) {
    super::rules::session_ended();
    super::features::reset();
    let mut backoff = Duration::from_secs(1);
    // Since when the connection is lost (or never came), and why.
    let mut lost: Option<(Instant, String)> = None;
    while !stop.load(Ordering::Acquire) {
        if let Some((since, why)) = &lost {
            let gone = since.elapsed();
            let away = SENT_AWAY.load(Ordering::Acquire);
            if gone >= LOST_WAIT {
                hide_lost();
                tracing::warn!(server = %config.address, %why, "VIEngine network: the server did not come back; back to the server list");
                viengine_hle::modules::lifecycle::end_with(TO_BROWSER);
                return;
            }
            show_lost(why, (LOST_WAIT - gone).as_secs() + 1, !away);
            if away {
                thread::park_timeout(Duration::from_millis(500));
                continue;
            }
        }
        match connect(&config) {
            Ok((mut stream, mut secure, pending)) => {
                tracing::info!(server = %config.address, "VIEngine network: authenticated game connection established");
                super::netdebug::begin();
                backoff = Duration::from_secs(1);
                if lost.take().is_some() {
                    hide_lost();
                }
                ADMIN.store(false,Ordering::Release);
                BOT_SESSION.store(config.address == local_bot::ADDRESS &&
                    std::env::var("VIENGINE_LOCAL_BOT").as_deref()==Ok("1"),Ordering::Release);
                let result = connected_loop(&config, &mut stream, &mut secure, pending, &stop);
                BOT_SESSION.store(false,Ordering::Release);
                ADMIN.store(false,Ordering::Release);
                // Lost for a moment, nothing is reset: the return point, the menu's choices, the vehicles and the
                // others stay, and the server tells everything again (user, 2026-12-19). Sent away: all goes.
                let away = SENT_AWAY.load(Ordering::Acquire);
                LOST.store(!away && LOCAL_PLAYER_ID_VALID.load(Ordering::Acquire) || !away && LOST.load(Ordering::Acquire), Ordering::Release);
                LOCAL_PLAYER_ID_VALID.store(false, Ordering::Release);
                viengine_gpu::overlay::multiplayer_scene(None);
                viengine_hle::fov::stream_camera(false);
                // The server's world rules stay while it is waited for (its crowd off stays off).
                let kept_world = crate::multiplayer::features::server_off();
                crate::multiplayer::features::keep_server(kept_world);
                clear_outbound_batches();
                viengine_gpu::overlay::radar(None);
                if LOST.load(Ordering::Acquire) {
                    crate::multiplayer::resources::connection_lost();
                    super::replica::connection_lost();
                    super::rules::transport_lost();
                    super::voice::session_ended();
                    super::characters::body::session_ended();
                } else {
                    crate::multiplayer::resources::reset();
                    publish_remote(RemoteUpdate::Reset);
                }
                let why = match &result {
                    _ if SENT_AWAY.load(Ordering::Acquire) => SENT_AWAY_WHY.lock().unwrap_or_else(|e| e.into_inner()).clone(),
                    Err(error) => error.to_string(),
                    Ok(()) => String::new(),
                };
                if let Err(error) = result {
                    if !stop.load(Ordering::Acquire) {
                        // With its cause: the system's own error (closed by the other side, network gone...).
                        tracing::warn!(error = format_args!("{error:#}"), server = %config.address, "VIEngine network: game connection ended");
                    }
                }
                super::netdebug::say(&format!("connection ended: {why}"));
                lost = Some((Instant::now(), why));
            }
            Err(error) => {
                if !stop.load(Ordering::Acquire) {
                    tracing::warn!(%error, server = %config.address, ?backoff, "VIEngine network: connect failed; retrying");
                }
                super::netdebug::say(&format!("connect failed, again in {} s", backoff.as_secs()));
                if lost.is_none() {
                    lost = Some((Instant::now(), "The server does not answer.".to_owned()));
                }
            }
        }
        if stop.load(Ordering::Acquire) {
            break;
        }
        // While a lost connection is waited for, the message counts down each second.
        thread::park_timeout(if lost.is_some() { backoff.min(Duration::from_secs(1)) } else { backoff });
        backoff = (backoff * 2).min(Duration::from_secs(4));
    }
}

fn clear_outbound_batches() {
    take_lines();
    let Some(queue) = OUTBOUND_BATCHES.get() else {
        return;
    };
    for _ in 0..16 {
        match queue.try_pop() {
            Ok(Some(_)) => {}
            Ok(None) | Err(crate::multiplayer::sync::QueueError::Contended) => break,
            Err(error) => {
                tracing::debug!(
                    ?error,
                    "VIEngine network: could not clear stale outbound state"
                );
                break;
            }
        }
    }
}

fn connect(config: &Config) -> Result<(TcpStream, SecureChannel, Vec<u8>)> {
    let addresses: Vec<SocketAddr> = config
        .address
        .to_socket_addrs()
        .with_context(|| format!("resolving {}", config.address))?
        .collect();
    if addresses.is_empty() {
        bail!("server address resolved to no endpoints");
    }
    let mut last_error = None;
    for address in addresses {
        match TcpStream::connect_timeout(&address, CONNECT_TIMEOUT) {
            Ok(mut stream) => {
                stream.set_nodelay(true)?;
                stream.set_read_timeout(Some(HANDSHAKE_TIMEOUT))?;
                stream.set_write_timeout(Some(CONNECT_TIMEOUT))?;
                let (mut secure, pending) =
                    SecureChannel::client_handshake(&mut stream, &config.server_identity)?;
                secure.send(
                    &mut stream,
                    format!("GAME\t{}\n", config.session).as_bytes(),
                )?;
                stream.set_read_timeout(Some(READ_TIMEOUT))?;
                stream.set_write_timeout(Some(CONNECT_TIMEOUT))?;
                return Ok((stream, secure, pending));
            }
            Err(error) => last_error = Some(error),
        }
    }
    Err(last_error
        .map(anyhow::Error::from)
        .unwrap_or_else(|| anyhow::anyhow!("no server endpoint could be connected")))
}

fn connected_loop(
    config: &Config,
    stream: &mut TcpStream,
    secure: &mut SecureChannel,
    pending: Vec<u8>,
    stop: &AtomicBool,
) -> Result<()> {
    let mut wire = pending;
    let mut plain = Vec::new();
    let mut own_player_id = None;
    let mut remote_sequences = std::collections::HashMap::<u32, u32>::new();
    let mut chunk = [0; 8192];

    if !wire.is_empty() {
        secure.open(&mut wire, &mut plain)?;
        drain_lines(&mut plain, &mut own_player_id, &mut remote_sequences)?;
    }

    // Pas de rendu de substitution : les joueurs distants doivent être de
    // vrais personnages du jeu (voir native_entities). Seul le radar de
    // diagnostic reste actif ; la réception des positions est inchangée.
    let mut next_frame = Instant::now();
    let mut visible = false;
    while !stop.load(Ordering::Acquire) {
        super::netdebug::tick();
        let now = Instant::now();
        if now >= next_frame {
            next_frame = now + Duration::from_millis(33);
            let points = crate::multiplayer::local_player_position()
                .filter(|_| {
                    SHOW_RADAR.load(Ordering::Relaxed)
                        && SHOW_PLAYERS.load(Ordering::Relaxed)
                        && super::rules::allowed("minimap") != Some(false)
                })
                .map(|p| markers([p.x, p.y], now))
                .unwrap_or_default();
            if !points.is_empty() {
                viengine_gpu::overlay::radar(Some(Arc::new(move |w, h| draw_radar(w, h, &points))));
                visible = true;
            } else if visible {
                viengine_gpu::overlay::radar(None);
                visible = false;
            }
        }
        match stream.read(&mut chunk) {
            Ok(0) => bail!("server closed the game connection"),
            Ok(count) => {
                wire.extend_from_slice(&chunk[..count]);
                if wire.len() > MAX_PLAIN_BUFFER {
                    bail!("encrypted receive buffer exceeded its limit");
                }
                secure.open(&mut wire, &mut plain)?;
                if plain.len() > MAX_PLAIN_BUFFER {
                    bail!("server message buffer exceeded its limit");
                }
                drain_lines(&mut plain, &mut own_player_id, &mut remote_sequences)?;
            }
            Err(error)
                if matches!(
                    error.kind(),
                    io::ErrorKind::WouldBlock
                        | io::ErrorKind::TimedOut
                        | io::ErrorKind::Interrupted
                ) => {}
            Err(error) => return Err(error).context("reading VIEngine server data"),
        }

        if own_player_id.is_some() {
            for line in take_lines().into_iter().chain(crate::multiplayer::lua::outbound()) {
                super::netdebug::message(true, &line);
                secure.send(stream, line.as_bytes())?;
            }
        }
        if own_player_id.is_some()
            && let Some(batches) = OUTBOUND_BATCHES.get()
        {
            loop {
                let batch = match batches.try_pop() {
                    Ok(Some(batch)) => batch,
                    Ok(None) | Err(crate::multiplayer::sync::QueueError::Contended) => break,
                    Err(error) => {
                        tracing::warn!(
                            ?error,
                            "VIEngine network: outbound batch queue unavailable"
                        );
                        break;
                    }
                };
                for line in encode_sync_batch(&batch) {
                    super::netdebug::message(true, &line);
                    secure.send(stream, line.as_bytes())?;
                }
            }
        }
    }
    tracing::debug!(server = %config.address, "VIEngine network: stopping game connection");
    Ok(())
}

fn drain_lines(
    plain: &mut Vec<u8>,
    own_player_id: &mut Option<u32>,
    remote_sequences: &mut std::collections::HashMap<u32, u32>,
) -> Result<()> {
    while let Some(newline) = plain.iter().position(|byte| *byte == b'\n') {
        if newline > MAX_SERVER_LINE_BYTES {
            bail!("server line exceeded its size limit");
        }
        let mut bytes: Vec<u8> = plain.drain(..=newline).collect();
        bytes.pop();
        if bytes.last() == Some(&b'\r') {
            bytes.pop();
        }
        // A name, chat line or state value with invalid UTF-8 (sent by another player) must not end the
        // session: bad bytes become U+FFFD instead of an error that closes the connection.
        let line = String::from_utf8_lossy(&bytes);
        super::netdebug::message(false, &line);
        handle_line(&line, own_player_id, remote_sequences)?;
    }
    if plain.len() > MAX_SERVER_LINE_BYTES {
        bail!("unterminated server line exceeded its size limit");
    }
    Ok(())
}

fn handle_line(
    line: &str,
    own_player_id: &mut Option<u32>,
    remote_sequences: &mut std::collections::HashMap<u32, u32>,
) -> Result<()> {
    if line.starts_with("CSCRIPT\t") || line.starts_with("CSTART\t") || line.starts_with("CSTOP\t")
    {
        if own_player_id.is_none() {
            bail!("Resource before GAMEOK");
        }
        return crate::multiplayer::resources::receive(&line.splitn(4, '\t').collect::<Vec<_>>());
    }
    let fields: Vec<&str> = line.splitn(64, '\t').collect();
    match fields.first().copied().unwrap_or_default() {
        "GAMEOK" if fields.len() >= 2 => {
            ADMIN.store(false,Ordering::Release);
            let id = parse_u32(fields[1]).context("invalid GAMEOK player id")?;
            *own_player_id = Some(id);
            LOCAL_PLAYER_ID.store(id, Ordering::Relaxed);
            LOCAL_PLAYER_ID_VALID.store(true, Ordering::Release);
            tracing::info!(
                player_id = id,
                "VIEngine network: server accepted the game session"
            );
        }
        "ROLE" if own_player_id.is_some() => {
            ADMIN.store(fields.len()==2 && fields[1]=="admin",Ordering::Release);
            if rehearsal_admin() {
                tracing::info!("VIMPBot: F1 admin menu ready");
            }
        }
        "GAMEFAIL" | "KICK" => {
            let reason = fields
                .get(1)
                .copied()
                .unwrap_or("server refused the session");
            *SENT_AWAY_WHY.lock().unwrap_or_else(|e| e.into_inner()) = reason.to_owned();
            SENT_AWAY.store(true, Ordering::Release);
            bail!("{reason}");
        }
        "SYNCFLAGS" if own_player_id.is_some() && fields.len() == 3 && fields[1] == "1" => {
            if let Some(mask) = parse_u32(fields[2]).ok().filter(|m| *m <= 0xFFFF) {
                super::replica::channels(mask);
                SHOW_VEHICLES.store(mask & 2 != 0, Ordering::Release);
                ANIMATE.store(mask & 16 != 0, Ordering::Release);
                SHOW_PLAYERS.store(mask & 1 != 0, Ordering::Release);
                if mask & 1 == 0 {
                    for (player_id, _) in remote_sequences.drain() {
                        publish_remote(RemoteUpdate::PlayerLeft { player_id });
                    }
                }
            }
        }
        "SESSIONCFG" => {
            if let Some(config) = parse_session_config(&fields) {
                publish_remote(RemoteUpdate::SessionConfig(config));
            }
        }
        "POS" if SHOW_PLAYERS.load(Ordering::Acquire) => {
            if let Some(snapshot) = parse_remote_player(&fields, remote_sequences)? {
                if Some(snapshot.player_id) != *own_player_id {
                    publish_remote(RemoteUpdate::Player(snapshot));
                }
            }
        }
        "GONE" if fields.len() == 2 => {
            if let Ok(player_id) = parse_u32(fields[1]) {
                remote_sequences.remove(&player_id);
                publish_remote(RemoteUpdate::PlayerLeft { player_id });
            }
        }
        "VEHICLE" if SHOW_VEHICLES.load(Ordering::Acquire) => {
            if let Some(vehicle) = parse_vehicle(&fields) {
                publish_remote(RemoteUpdate::Vehicle(vehicle));
            }
        }
        "VEHGONE" if fields.len() == 2 => {
            if let Ok(vehicle_id) = parse_u32(fields[1]) {
                publish_remote(RemoteUpdate::VehicleRemoved { vehicle_id });
            }
        }
        // The server's rules, sent at the join: spawn point (4), model, ambient, story, scripts.
        "WORLD" if fields.len() >= 8 => {
            let on = |i: usize| fields.get(i).is_some_and(|v| *v == "1");
            super::rules::world_mode(on(7));
            crate::multiplayer::features::server_rules(on(6), on(7));
            if let Some(off) = fields.get(9).and_then(|v| u8::from_str_radix(v, 16).ok()) {
                crate::multiplayer::features::server_parts(off, on(7));
            }
            crate::multiplayer::scripts::set_blocked(fields.get(8).copied().unwrap_or(""));
            *SERVER_SPAWN.lock().unwrap_or_else(|e| e.into_inner()) = spawn_of(&fields);
            SERVER_CHARACTER.store(u64::from_str_radix(fields[5], 16).unwrap_or(0), Ordering::Relaxed);
            // The player keeps the character they have after a lost connection: no new draw.
            if LOST.load(Ordering::Acquire) {
                return Ok(());
            }
            let seed = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_nanos() / 1000);
            START_CHARACTER.store(pick_start(on(7), seed), Ordering::Relaxed);
        }
        "VEHKEY" | "TIME" | "WEATHER" | "BLAST" | "CROWD" | "TRAFFIC" | "CHAR" | "SIGNAL" | "DMG" | "HURT" | "VEH" | "VEHCLEAR" | "OUTFIT" | "LOOK" | "PROP" | "VEHMOVE" | "VHURT" if own_player_id.is_some() => {
            crate::multiplayer::replica::receive(&fields);
        }
        "RULES" | "EJECT" if own_player_id.is_some() => crate::multiplayer::rules::receive(&fields),
        "CEVENT" if fields.len() >= 3 => {
            let mut parts = line.splitn(3, '\t').skip(1);
            if let (Some(name), Some(arguments)) = (parts.next(), parts.next()) {
                crate::multiplayer::lua::event(name, arguments);
            }
        }
        "SYNCED" if own_player_id.is_some() => synced(remote_sequences),
        "WORLD" => {
            if let Some(world) = parse_world(&fields) {
                publish_remote(RemoteUpdate::World(world));
            }
        }
        "VOICE" if own_player_id.is_some() => crate::multiplayer::voice::receive(&fields),
        "VOICECFG" if own_player_id.is_some() => crate::multiplayer::voice::configure(&fields),
        "ANIM" | "SHOT" | "DAMAGE" | "VEHACTION" | "AUDIO" => {
            if let Some(event) = parse_event(&fields) {
                publish_remote(RemoteUpdate::Event(event));
            }
        }
        _ => {}
    }
    Ok(())
}

fn parse_session_config(fields: &[&str]) -> Option<crate::multiplayer::sync::SessionConfig> {
    if fields.len() != 17 || fields[1] != "1" {
        return None;
    }
    let mut flags = [false; 15];
    for (flag, value) in flags.iter_mut().zip(&fields[2..]) {
        *flag = match *value {
            "0" => false,
            "1" => true,
            _ => return None,
        };
    }
    Some(crate::multiplayer::sync::SessionConfig {
        story_coop: flags[0],
        show_game_hud: flags[1],
        show_pause_menu: flags[2],
        show_money: flags[3],
        show_minimap: flags[4],
        show_vehicle_names: flags[5],
        sync_players: flags[6],
        sync_npcs: flags[7],
        sync_vehicles: flags[8],
        sync_world: flags[9],
        sync_weapons: flags[10],
        sync_damage: flags[11],
        sync_animations: flags[12],
        sync_audio: flags[13],
        sync_voice: flags[14],
    })
}

pub(super) fn parse_remote_player(
    fields: &[&str],
    sequences: &mut std::collections::HashMap<u32, u32>,
) -> Result<Option<RemotePlayerSnapshot>> {
    // POS <id> <name> <x> <y> <z> <heading> <speed> [...optional state...]
    let mut flight = None;
    let fields = if fields.get(23) == Some(&"FLIGHT") {
        if fields.len() != 30 { return Ok(None); }
        let mut sample = [0.; 6];
        for (dst, src) in sample.iter_mut().zip(&fields[24..]) {
            let Some(v) = finite_bounded(src, 201.) else { return Ok(None) };
            *dst = v;
        }
        flight = Some(sample).filter(super::replica::valid_flight);
        &fields[..23]
    } else { fields };
    if fields.len() < 8 || (fields.len() > 27 && !(fields.len() == 30 && fields[23] == "RID" && fields[26] == "SPIN")) {
        return Ok(None);
    }
    let Ok(player_id) = parse_u32(fields[1]) else {
        return Ok(None);
    };
    let name = fields[2];
    if name.is_empty() || name.len() > 64 || name.bytes().any(|b| b.is_ascii_control()) {
        return Ok(None);
    }
    let Some(x) = finite_bounded(fields[3], 100_000.0) else {
        return Ok(None);
    };
    let Some(y) = finite_bounded(fields[4], 100_000.0) else {
        return Ok(None);
    };
    let Some(z) = finite_bounded(fields[5], 100_000.0) else {
        return Ok(None);
    };
    let Some(heading) = finite_bounded(fields[6], 100_000.0) else {
        return Ok(None);
    };
    // A whole state's heading is an angle like another, any number of turns in.
    let heading = if fields.len() >= 19 { heading.rem_euclid(std::f32::consts::TAU).min(6.283_185) } else { heading };
    if !(0.0..std::f32::consts::TAU).contains(&heading) {
        return Ok(None);
    }
    let Some(speed) = finite_bounded(fields[7], 1_000.0) else {
        return Ok(None);
    };
    if !sequences.contains_key(&player_id) && sequences.len() >= MAX_REMOTE_PLAYERS {
        return Ok(None);
    }

    // Compact driver packets carry a server-issued trip ID in place of
    // legacy health. No model or passenger association can be inferred.
    let ride = fields.len() == 10 && matches!(fields[8], "-1" | "-3");
    // A whole state: the vehicle's model in place of an ID, and who drives it.
    let whole = fields.len() >= 19 && optional_time(fields);
    let seated = whole && fields[18].parse::<u32>().is_ok_and(|f| f & super::replica::SEATED != 0);
    let vehicle_model = fields.get(8).filter(|_| seated).and_then(|v| v.parse::<u64>().ok()).filter(|m| *m != 0);
    let keyed = seated && matches!(fields.len(),26 | 30) && fields[23] == "RID";
    let vehicle_field = if keyed { 24 } else if ride { 9 } else { 8 };
    let optional_u64 = |index: usize| fields.get(index).and_then(|v| v.parse::<u64>().ok());
    let optional_u32 = |index: usize| fields.get(index).and_then(|v| v.parse::<u32>().ok());
    let optional_float = |index: usize, limit: f32| {
        fields
            .get(index)
            .and_then(|value| finite_bounded(value, limit))
    };
    let velocity = match (
        optional_float(12, 1_000.0),
        optional_float(13, 1_000.0),
        optional_float(14, 1_000.0),
    ) {
        (Some(x), Some(y), Some(z)) => Some([x, y, z]),
        _ => None,
    };
    let rotation = match (
        optional_float(15, 100_000.0),
        optional_float(16, 100_000.0),
        optional_float(17, 100_000.0),
    ) {
        (Some(x), Some(y), Some(z)) => Some([x, y, z]),
        _ => None,
    };
    let aim = match (optional_float(20, 100_000.0), optional_float(21, 100_000.0)) {
        (Some(yaw), Some(pitch)) => Some([yaw, pitch]),
        _ => None,
    };
    let sequence = sequences.entry(player_id).or_default();
    *sequence = sequence.wrapping_add(1);
    Ok(Some(RemotePlayerSnapshot {
        incarnation: 0,
        stride: 0.,
        player_id,
        name: name.to_owned(),
        sequence: *sequence,
        position: [x, y, z],
        heading,
        speed,
        vehicle_id: optional_u64(vehicle_field).filter(|id| *id != 0),
        in_vehicle: optional_u32(vehicle_field).filter(|id| *id != 0),
        model_hash: if keyed { None } else { optional_u32(23) },
        health: if ride { None } else { optional_float(9, 1_000_000.0) },
        armour: if keyed { None } else { optional_float(24, 1_000_000.0) },
        owner_id: fields.get(10).and_then(|v| v.parse().ok()),
        server_time_ms: optional_u64(11),
        velocity,
        rotation,
        state_flags: optional_u32(18),
        weapon_hash: optional_u32(19),
        aim,
        shots: optional_u32(22),
        flight,
        spin: if keyed && fields.len() == 30 && fields[25] == "-1" {
            optional_float(27,32.).zip(optional_float(28,32.)).zip(optional_float(29,32.))
                .map(|((x,y),z)| [x,y,z])
        } else { None },
        seat_index: fields.get(25).and_then(|value| value.parse::<i8>().ok()),
        seat_role: if fields.len() == 9 || ride {
            use crate::multiplayer::sync::VehicleSeatRole::*;
            match fields[8] {
                "-1" => Some(Driver),
                "-2" => Some(Passenger),
                "-3" => Some(AircraftPilot),
                _ => None,
            }
        } else if seated {
            use crate::multiplayer::sync::VehicleSeatRole::*;
            Some(if vehicle_model.is_some() { Driver } else { Passenger })
        } else {
            fields.get(26).and_then(|value| parse_seat_role(value))
        },
        vehicle_model,
        character: None,
    }))
}

/// Whether a `POS` line says when it was taken: only a whole state does.
fn optional_time(fields: &[&str]) -> bool {
    fields.get(11).is_some_and(|v| v.parse::<u64>().is_ok_and(|ms| ms != 0))
}

fn parse_vehicle(fields: &[&str]) -> Option<crate::multiplayer::sync::VehicleSnapshot> {
    use crate::multiplayer::sync::{SyncBatch, TransformState, Vec3, VehicleSnapshot};

    if fields.len() != 25 {
        return None;
    }
    let vehicle_id = fields[1].parse().ok()?;
    let owner_id = parse_optional_field(fields[2], parse_u32_value)?;
    let model_hash = parse_optional_field(fields[3], parse_u32_value)?;
    let position = parse_vec3_fields(fields, 4, 100_000.0)?;
    let rotation = parse_optional_vec3_fields(fields, 7, 100_000.0)?;
    let velocity = parse_optional_vec3_fields(fields, 10, 1_000.0)?;
    let body_health = parse_optional_field(fields[13], |v| finite_bounded(v, 1_000_000.0))?;
    let engine_health = parse_optional_field(fields[14], |v| finite_bounded(v, 1_000_000.0))?;
    let damage_mask = parse_optional_field(fields[15], parse_u64_value)?;
    let state_flags = parse_u32_value(fields[16])?;
    let mut occupants = [None; crate::multiplayer::sync::MAX_VEHICLE_SEATS];
    for (seat, field) in occupants.iter_mut().zip(&fields[17..25]) {
        *seat = parse_optional_field(field, parse_u32_value)?;
    }

    let vehicle = VehicleSnapshot {
        vehicle_id,
        owner_id,
        model_hash,
        transform: TransformState {
            position: Some(Vec3 {
                x: position[0],
                y: position[1],
                z: position[2],
            }),
            rotation: rotation.map(|v| Vec3 {
                x: v[0],
                y: v[1],
                z: v[2],
            }),
            velocity: velocity.map(|v| Vec3 {
                x: v[0],
                y: v[1],
                z: v[2],
            }),
        },
        body_health,
        engine_health,
        damage_mask,
        occupants,
        state_flags,
    };
    SyncBatch {
        vehicles: vec![vehicle],
        ..SyncBatch::default()
    }
    .validate()
    .ok()?;
    Some(vehicle)
}

fn parse_world(fields: &[&str]) -> Option<crate::multiplayer::sync::WorldSnapshot> {
    use crate::multiplayer::sync::{SyncBatch, WorldSnapshot};

    if fields.len() != 7 {
        return None;
    }
    let world = WorldSnapshot {
        game_time_minutes: fields[1].parse().ok()?,
        weather_hash: parse_u32_value(fields[2])?,
        rain: finite_bounded(fields[3], 1.0)?,
        wind: finite_bounded(fields[4], 1_000.0)?,
        wind_direction: finite_bounded(fields[5], 100_000.0)?,
        blackout: parse_bool(fields[6])?,
    };
    if world.game_time_minutes >= 24 * 60 {
        return None;
    }
    SyncBatch {
        world: Some(world),
        ..SyncBatch::default()
    }
    .validate()
    .ok()?;
    Some(world)
}

fn parse_event(fields: &[&str]) -> Option<crate::multiplayer::sync::SyncEvent> {
    use crate::multiplayer::sync::{
        AnimationEvent, AudioEvent, DamageEvent, ShotEvent, SyncBatch, SyncEvent, VehicleAction,
        VoiceFrame,
    };

    let event = match fields.first().copied()? {
        "ANIM" if fields.len() == 7 => SyncEvent::Animation(AnimationEvent {
            player_id: parse_u32_value(fields[1])?,
            dictionary_hash: parse_u32_value(fields[2])?,
            clip_hash: parse_u32_value(fields[3])?,
            flags: parse_u32_value(fields[4])?,
            playback_rate: finite_bounded(fields[5], 16.0)?,
            phase: finite_bounded(fields[6], 1.0)?,
        }),
        "SHOT" if fields.len() == 14 => SyncEvent::Shot(ShotEvent {
            shooter_id: parse_u32_value(fields[1])?,
            shot_id: parse_u32_value(fields[2])?,
            weapon_hash: parse_u32_value(fields[3])?,
            origin: to_vec3(parse_vec3_fields(fields, 4, 100_000.0)?),
            direction: to_vec3(parse_vec3_fields(fields, 7, 1_000.0)?),
            target_position: parse_optional_vec3_fields(fields, 10, 100_000.0)?.map(to_vec3),
            target_entity: parse_optional_field(fields[13], parse_u32_value)?,
        }),
        "DAMAGE" if fields.len() == 9 => SyncEvent::Damage(DamageEvent {
            victim_id: parse_u32_value(fields[1])?,
            source_id: parse_optional_field(fields[2], parse_u32_value)?,
            weapon_hash: parse_u32_value(fields[3])?,
            amount: finite_bounded(fields[4], 1_000_000.0)?,
            hit_position: parse_optional_vec3_fields(fields, 5, 100_000.0)?.map(to_vec3),
            hit_bone: parse_u32_value(fields[8])?,
        }),
        "VEHACTION" if fields.len() == 6 => SyncEvent::Vehicle(VehicleAction {
            actor_id: parse_u32_value(fields[1])?,
            vehicle_id: parse_u32_value(fields[2])?,
            kind: parse_vehicle_action(fields[3])?,
            index: fields[4].parse().ok()?,
            value: fields[5].parse().ok()?,
        }),
        "AUDIO" if fields.len() == 10 => SyncEvent::Audio(AudioEvent {
            source_entity: parse_optional_field(fields[1], parse_u32_value)?,
            sound_set_hash: parse_u32_value(fields[2])?,
            sound_hash: parse_u32_value(fields[3])?,
            position: to_vec3(parse_vec3_fields(fields, 4, 100_000.0)?),
            gain: finite_bounded(fields[7], 100.0)?,
            range: finite_bounded(fields[8], 100_000.0)?,
            flags: parse_u32_value(fields[9])?,
        }),
        "VOICE" if fields.len() == 6 => {
            let payload = decode_hex_payload(fields[5])?;
            if payload.len() > crate::multiplayer::sync::MAX_VOICE_FRAME_BYTES {
                return None;
            }
            let sample_rate = fields[4].parse::<u32>().ok()?;
            if !(8_000..=192_000).contains(&sample_rate) {
                return None;
            }
            SyncEvent::Voice(VoiceFrame {
                player_id: parse_u32_value(fields[1])?,
                sequence: parse_u32_value(fields[2])?,
                codec: fields[3].parse().ok()?,
                sample_rate,
                payload,
            })
        }
        _ => return None,
    };

    SyncBatch {
        events: vec![event.clone()],
        ..SyncBatch::default()
    }
    .validate()
    .ok()?;
    Some(event)
}

fn parse_vehicle_action(value: &str) -> Option<crate::multiplayer::sync::VehicleActionKind> {
    use crate::multiplayer::sync::VehicleActionKind;
    match value {
        "ENTER" => Some(VehicleActionKind::Enter),
        "EXIT" => Some(VehicleActionKind::Exit),
        "SEAT" => Some(VehicleActionKind::SeatChange),
        "DOOR" => Some(VehicleActionKind::Door),
        "TIRE" => Some(VehicleActionKind::Tire),
        "ENGINE" => Some(VehicleActionKind::Engine),
        "HORN" => Some(VehicleActionKind::Horn),
        _ => None,
    }
}

fn parse_bool(value: &str) -> Option<bool> {
    match value {
        "0" | "false" => Some(false),
        "1" | "true" => Some(true),
        _ => None,
    }
}

fn parse_optional_field<T>(
    value: &str,
    parse: impl FnOnce(&str) -> Option<T>,
) -> Option<Option<T>> {
    if value == "-" {
        Some(None)
    } else {
        parse(value).map(Some)
    }
}

fn parse_vec3_fields(fields: &[&str], start: usize, limit: f32) -> Option<[f32; 3]> {
    Some([
        finite_bounded(*fields.get(start)?, limit)?,
        finite_bounded(*fields.get(start + 1)?, limit)?,
        finite_bounded(*fields.get(start + 2)?, limit)?,
    ])
}

fn parse_optional_vec3_fields(
    fields: &[&str],
    start: usize,
    limit: f32,
) -> Option<Option<[f32; 3]>> {
    let parts = [
        *fields.get(start)?,
        *fields.get(start + 1)?,
        *fields.get(start + 2)?,
    ];
    if parts.iter().all(|part| *part == "-") {
        return Some(None);
    }
    parse_vec3_fields(fields, start, limit).map(Some)
}

fn to_vec3(value: [f32; 3]) -> crate::multiplayer::sync::Vec3 {
    crate::multiplayer::sync::Vec3 {
        x: value[0],
        y: value[1],
        z: value[2],
    }
}

fn parse_u32_value(value: &str) -> Option<u32> {
    value.parse().ok()
}

fn parse_u64_value(value: &str) -> Option<u64> {
    value
        .strip_prefix("0x")
        .or_else(|| value.strip_prefix("0X"))
        .map_or_else(
            || value.parse().ok(),
            |hex| u64::from_str_radix(hex, 16).ok(),
        )
}

fn decode_hex_payload(value: &str) -> Option<Vec<u8>> {
    if value.len() % 2 != 0 || value.len() / 2 > crate::multiplayer::sync::MAX_VOICE_FRAME_BYTES {
        return None;
    }
    value
        .as_bytes()
        .chunks_exact(2)
        .map(|pair| {
            let high = hex_nibble(pair[0])?;
            let low = hex_nibble(pair[1])?;
            Some((high << 4) | low)
        })
        .collect()
}

fn hex_nibble(byte: u8) -> Option<u8> {
    match byte {
        b'0'..=b'9' => Some(byte - b'0'),
        b'a'..=b'f' => Some(byte - b'a' + 10),
        b'A'..=b'F' => Some(byte - b'A' + 10),
        _ => None,
    }
}

fn encode_sync_batch(batch: &crate::multiplayer::sync::SyncBatch) -> Vec<String> {
    use crate::multiplayer::sync::SyncEvent;

    if let Err(error) = batch.validate() {
        tracing::warn!(
            ?error,
            "VIEngine network: rejected invalid outbound sync batch"
        );
        return Vec::new();
    }

    let mut lines = Vec::new();
    for player in &batch.players {
        if let Some(line) = encode_player_snapshot(player) {
            push_wire_line(&mut lines, line);
        }
    }
    for vehicle in &batch.vehicles {
        if let Some(line) = encode_vehicle_snapshot(vehicle) {
            push_wire_line(&mut lines, line);
        }
    }
    for event in &batch.events {
        let line = match event {
            SyncEvent::PlayerJoined(player) => encode_player_snapshot(player),
            SyncEvent::PlayerLeft { .. } => {
                // A client cannot authoritatively announce another player's departure.
                None
            }
            SyncEvent::VehicleCreated(vehicle) => encode_vehicle_snapshot(vehicle),
            SyncEvent::VehicleRemoved { vehicle_id } => Some(format!("VEHGONE\t{vehicle_id}\n")),
            SyncEvent::Animation(event) => Some(format!(
                "ANIM\t{}\t{}\t{}\t{}\t{:.6}\t{:.6}\n",
                event.player_id,
                event.dictionary_hash,
                event.clip_hash,
                event.flags,
                event.playback_rate,
                event.phase,
            )),
            SyncEvent::Shot(event) => {
                let origin = format_vec3(Some(event.origin));
                let direction = format_vec3(Some(event.direction));
                let target = format_vec3(event.target_position);
                Some(format!(
                    "SHOT\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n",
                    event.shooter_id,
                    event.shot_id,
                    event.weapon_hash,
                    origin[0],
                    origin[1],
                    origin[2],
                    direction[0],
                    direction[1],
                    direction[2],
                    target[0],
                    target[1],
                    target[2],
                    optional_integer(event.target_entity),
                ))
            }
            SyncEvent::Damage(event) => {
                let hit = format_vec3(event.hit_position);
                Some(format!(
                    "DAMAGE\t{}\t{}\t{}\t{:.6}\t{}\t{}\t{}\t{}\n",
                    event.victim_id,
                    optional_integer(event.source_id),
                    event.weapon_hash,
                    event.amount,
                    hit[0],
                    hit[1],
                    hit[2],
                    event.hit_bone,
                ))
            }
            SyncEvent::Vehicle(event) => Some(format!(
                "VEHACTION\t{}\t{}\t{}\t{}\t{}\n",
                event.actor_id,
                event.vehicle_id,
                vehicle_action_name(event.kind),
                event.index,
                event.value,
            )),
            SyncEvent::Audio(event) => Some(format!(
                "AUDIO\t{}\t{}\t{}\t{:.6}\t{:.6}\t{:.6}\t{:.6}\t{:.6}\t{}\n",
                optional_integer(event.source_entity),
                event.sound_set_hash,
                event.sound_hash,
                event.position.x,
                event.position.y,
                event.position.z,
                event.gain,
                event.range,
                event.flags,
            )),
            SyncEvent::Voice(frame) => Some(format!(
                "VOICE\t{}\t{}\t{}\t{}\t{}\n",
                frame.player_id,
                frame.sequence,
                frame.codec,
                frame.sample_rate,
                encode_hex_payload(&frame.payload),
            )),
        };
        if let Some(line) = line {
            push_wire_line(&mut lines, line);
        }
    }
    // World state is server-owned; clients only consume its snapshots.
    lines
}

pub(super) fn encode_player_snapshot(player: &crate::multiplayer::sync::PlayerSnapshot) -> Option<String> {
    let position = player.transform.position?;
    if !valid_vec3(position, 100_000.0)
        || player
            .transform
            .rotation
            .is_some_and(|v| !valid_vec3(v, 100_000.0))
        || player
            .transform
            .velocity
            .is_some_and(|v| !valid_vec3(v, 1_000.0))
        || player.heading.is_some_and(|heading| {
            !heading.is_finite() || !(0.0..std::f32::consts::TAU).contains(&heading)
        })
        || player.health.is_some_and(|v| v.abs() > 1_000_000.0)
        || player.armour.is_some_and(|v| v.abs() > 1_000_000.0)
    {
        return None;
    }

    // RelayPos accepts numeric fields only. An absent value must never
    // be sent as a dash or an invented health/model value.
    let speed = player
        .transform
        .velocity
        .map_or(0.0, |v| v.x.hypot(v.y).hypot(v.z));
    if speed >= 1000.0 {
        return None;
    }
    if let Some(line) = player.full.and_then(|full| encode_full(player, position, &full)) {
        return Some(line);
    }
    // Compact six-field POS: negative tags cannot collide with unsigned
    // vehicle IDs. Longer legacy packets keep their original interpretation.
    use crate::multiplayer::sync::VehicleSeatRole::*;
    let role = match player.seat_role {
        Some(Driver) => "\t-1",
        Some(Passenger) => "\t-2",
        Some(AircraftPilot) => "\t-3",
        None => "",
    };
    Some(format!(
        "POS\t{:.6}\t{:.6}\t{:.6}\t{:.6}\t{:.6}{role}\n",
        position.x,
        position.y,
        position.z,
        player.heading.unwrap_or(0.0),
        speed
    ))
}

/// The whole state as the server has always relayed it, 20 numbers: place,
/// heading, speed, vehicle model, health, whose vehicle, time, velocity,
/// rotation, flags, weapon, aim, shots.
fn encode_full(
    player: &crate::multiplayer::sync::PlayerSnapshot,
    at: crate::multiplayer::sync::Vec3,
    full: &crate::multiplayer::sync::FullState,
) -> Option<String> {
    use super::replica::SEATED;
    // A vehicle whose model the game does not tell: the compact line says more.
    if full.flags & SEATED != 0 && full.vehicle == 0 && full.owner == 0 {
        return None;
    }
    let mut full = *full;
    if !SHOW_VEHICLES.load(Ordering::Relaxed) {
        (full.vehicle, full.owner) = (0, 0);
        full.flags &= !(SEATED | super::replica::ROTATION | super::replica::IMPACT);
    }
    let velocity = full.velocity.or(player.transform.velocity).unwrap_or_default();
    let heading = player.heading.unwrap_or(0.0).rem_euclid(std::f32::consts::TAU);
    let heading = if heading < 6.283 { heading } else { 0.0 };
    let angles = [full.rotation.x, full.rotation.y, full.rotation.z, full.aim[0], full.aim[1]];
    if !valid_vec3(velocity, 999.0) || !angles.iter().all(|v| v.is_finite() && v.abs() < 100_000.0) {
        return None;
    }
    let speed = velocity.x.hypot(velocity.y).hypot(velocity.z).min(999.0);
    let mut key = full.world_key.filter(|k| *k > 0 && full.flags & SEATED != 0)
        .map(|k| match full.preferred_seat {
            Some(s @ 0..=2) if full.owner != 0 => format!("\t{k}\t{s}"),
            _ => format!("\t{k}"),
        }).unwrap_or_default();
    if full.flags & SEATED == 0 && full.weapon != 0 && let Some(sample) = full.flight.filter(super::replica::valid_flight) {
        key.push_str("\tFLIGHT");
        for v in sample { key += &format!("\t{v:.4}"); }
    }
    if full.flags & super::replica::IMPACT != 0 && full.vehicle != 0
        && let Some([x,y,z]) = full.spin.filter(|s| s.iter().all(|n| n.is_finite() && n.abs() <= 32.))
    {
        key += &format!("\tSPIN\t{x:.3}\t{y:.3}\t{z:.3}");
    }
    Some(format!(
        "POS\t{:.3}\t{:.3}\t{:.3}\t{heading:.3}\t{speed:.3}\t{}\t{}\t{}\t{}\t{:.3}\t{:.3}\t{:.3}\t{:.2}\t{:.2}\t{:.2}\t{}\t{}\t{:.3}\t{:.3}\t{}{key}\n",
        at.x, at.y, at.z, full.vehicle, full.health.max(0), full.owner, full.at_ms, velocity.x, velocity.y, velocity.z,
        angles[0], angles[1], angles[2], full.flags, full.weapon, angles[3], angles[4], full.shots
    ))
}

fn encode_vehicle_snapshot(vehicle: &crate::multiplayer::sync::VehicleSnapshot) -> Option<String> {
    let position = vehicle.transform.position?;
    if !valid_vec3(position, 100_000.0)
        || vehicle
            .transform
            .rotation
            .is_some_and(|v| !valid_vec3(v, 100_000.0))
        || vehicle
            .transform
            .velocity
            .is_some_and(|v| !valid_vec3(v, 1_000.0))
        || vehicle.body_health.is_some_and(|v| v.abs() > 1_000_000.0)
        || vehicle.engine_health.is_some_and(|v| v.abs() > 1_000_000.0)
    {
        return None;
    }
    let rotation = format_vec3(vehicle.transform.rotation);
    let velocity = format_vec3(vehicle.transform.velocity);
    let occupants = vehicle.occupants.map(optional_integer);
    Some(format!(
        "VEHICLE\t{}\t-\t{}\t{:.6}\t{:.6}\t{:.6}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n",
        vehicle.vehicle_id,
        optional_integer(vehicle.model_hash),
        position.x,
        position.y,
        position.z,
        rotation[0],
        rotation[1],
        rotation[2],
        velocity[0],
        velocity[1],
        velocity[2],
        optional_float(vehicle.body_health),
        optional_float(vehicle.engine_health),
        vehicle
            .damage_mask
            .map_or_else(|| "-".to_owned(), |mask| format!("0x{mask:X}")),
        vehicle.state_flags,
        occupants[0],
        occupants[1],
        occupants[2],
        occupants[3],
        occupants[4],
        occupants[5],
        occupants[6],
        occupants[7],
    ))
}

fn push_wire_line(lines: &mut Vec<String>, line: String) {
    if line.len() <= MAX_SERVER_LINE_BYTES && line.ends_with('\n') {
        lines.push(line);
    } else {
        tracing::warn!(
            bytes = line.len(),
            "VIEngine network: dropped oversized outbound gameplay record"
        );
    }
}

fn valid_vec3(value: crate::multiplayer::sync::Vec3, limit: f32) -> bool {
    value.x.is_finite()
        && value.y.is_finite()
        && value.z.is_finite()
        && value.x.abs() <= limit
        && value.y.abs() <= limit
        && value.z.abs() <= limit
}

fn format_vec3(value: Option<crate::multiplayer::sync::Vec3>) -> [String; 3] {
    value.map_or_else(
        || ["-".to_owned(), "-".to_owned(), "-".to_owned()],
        |v| {
            [
                format!("{:.6}", v.x),
                format!("{:.6}", v.y),
                format!("{:.6}", v.z),
            ]
        },
    )
}

fn optional_float(value: Option<f32>) -> String {
    value.map_or_else(|| "-".to_owned(), |v| format!("{v:.6}"))
}

fn optional_integer<T: std::fmt::Display>(value: Option<T>) -> String {
    value.map_or_else(|| "-".to_owned(), |v| v.to_string())
}

fn parse_seat_role(value: &str) -> Option<crate::multiplayer::sync::VehicleSeatRole> {
    use crate::multiplayer::sync::VehicleSeatRole::*;
    match value {
        "DRIVER" => Some(Driver),
        "PILOT" => Some(AircraftPilot),
        "PASSENGER" => Some(Passenger),
        _ => None,
    }
}
fn vehicle_action_name(kind: crate::multiplayer::sync::VehicleActionKind) -> &'static str {
    use crate::multiplayer::sync::VehicleActionKind;
    match kind {
        VehicleActionKind::Enter => "ENTER",
        VehicleActionKind::Exit => "EXIT",
        VehicleActionKind::SeatChange => "SEAT",
        VehicleActionKind::Door => "DOOR",
        VehicleActionKind::Tire => "TIRE",
        VehicleActionKind::Engine => "ENGINE",
        VehicleActionKind::Horn => "HORN",
    }
}

fn encode_hex_payload(payload: &[u8]) -> String {
    const HEX: &[u8; 16] = b"0123456789ABCDEF";
    let mut encoded = String::with_capacity(payload.len().saturating_mul(2));
    for byte in payload {
        encoded.push(HEX[(byte >> 4) as usize] as char);
        encoded.push(HEX[(byte & 0x0F) as usize] as char);
    }
    encoded
}

fn finite_bounded(value: &str, limit: f32) -> Option<f32> {
    let parsed = value.parse::<f32>().ok()?;
    (parsed.is_finite() && parsed.abs() <= limit).then_some(parsed)
}

fn parse_u32(value: &str) -> Result<u32> {
    value
        .parse::<u32>()
        .context("not an unsigned 32-bit integer")
}

#[cfg(test)]
mod transport_tests {
    use super::local_bot::join;
    use super::*;
    #[test]
    #[ignore = "requires isolated server on port 49879"]
    fn local_rehearsal() -> Result<()> {
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_l, mut human) = join("a", &key)?;
        for _ in 0..2 {
            let (l, mut bot) = join("VIMPBot", &key)?;
            human.send("POS\t10\t20\t30\t0\t0\n")?;
            let frame = bot.expect("POS\t")?;
            let anchor =
                parse_remote_player(&frame.split('\t').collect::<Vec<_>>(), &mut HashMap::new())?
                    .unwrap();
            let mut last = None;
            for t in [0., 5., 10., 15., 20., 29., 34., 36., 42.] {
                let (_, sample) = local_bot::pose(&anchor, t, 77);
                bot.send(&encode_player_snapshot(&sample).unwrap())?;
                let line = human.expect("POS\t")?;
                let p = parse_remote_player(
                    &line.split('\t').collect::<Vec<_>>(),
                    &mut HashMap::new(),
                )?
                .unwrap();
                assert_eq!(p.name, "VIMPBot");
                if t == 0. {
                    assert_eq!(p.position, [10., 26., 30.]);
                }
                assert_eq!(p.seat_role.is_some(), (17.0..35.0).contains(&t));
                assert_ne!(last, Some((p.position, p.seat_role, p.speed)));
                last = Some((p.position, p.seat_role, p.speed));
            }
            drop(bot);
            drop(l);
            human.expect("GONE\t")?;
        }
        Ok(())
    }
    /// Two games through the real server: what one says is what the other is given.
    #[test]
    #[ignore = "requires isolated server on port 49879"]
    fn whole_states_through_the_server() -> Result<()> {
        use crate::multiplayer::sync::{FullState, PlayerSnapshot, Vec3, VehicleSeatRole::Driver};
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_a, mut one, one_id) = local_bot::join_with_id("a", &key)?;
        let (_b, mut two, two_id) = local_bot::join_with_id("b", &key)?;
        let read = |line: &str| {
            parse_remote_player(&line.split('\t').collect::<Vec<_>>(), &mut HashMap::new()).unwrap().unwrap()
        };
        let place = Vec3 { x: 10., y: 20., z: 30. };
        let say = |full: FullState| {
            let me = PlayerSnapshot {
                transform: crate::multiplayer::sync::TransformState { position: Some(place), ..Default::default() },
                heading: Some(1.5),
                full: Some(full),
                ..Default::default()
            };
            encode_player_snapshot(&me).unwrap()
        };
        two.send("POS\t12\t20\t30\t0\t0\n")?;
        one.send(&say(FullState {
            at_ms: 123_456,
            health: 180,
            velocity: Some(Vec3 { x: 1., y: 2., z: 0. }),
            flags: 32,
            weapon: 0xDEAD_BEEF,
            aim: [1.25, -0.5],
            shots: 7,
            flight: Some([1.,0.,1.,0.,23.,4.]),
            ..Default::default()
        }))?;
        let p = read(&two.expect("POS\t")?);
        assert_eq!((p.player_id, p.name.as_str(), p.position), (one_id, "a", [10., 20., 30.]));
        assert_eq!((p.health, p.weapon_hash, p.aim, p.shots), (Some(180.), Some(0xDEAD_BEEF), Some([1.25, -0.5]), Some(7)));
        assert_eq!((p.velocity, p.state_flags, p.server_time_ms), (Some([1., 2., 0.]), Some(32), Some(123_456)));
        assert_eq!(p.flight, Some([1.,0.,1.,0.,23.,4.]));
        // Both readers must have processed a position before the proximity relay.
        one.expect("POS\t").expect("second player position");
        one.send("TRAFFIC\t1,ab,10,20,30,1,2,3,4,1234,0,bc,99,1,-2,90,1,-2,3\n")?;
        assert_eq!(two.expect("TRAFFIC\t").expect("traffic driver relay"), format!("TRAFFIC\t{one_id}\t1,ab,10,20,30,1,2,3,4,1234,0,bc,99,1,-2,90,1,-2,3"));
        one.send("WEATHER\t54a69840\t0.625\t12.5\n")?;
        assert_eq!(two.expect("WEATHER\t")?, "WEATHER\t54a69840\t0\tW=0\t0.625\t12.5");
        // At the wheel, with its damage.
        let model = 0x0123_4567_89AB_CDEF;
        let rotation = Vec3 { x: 1., y: 2., z: 90. };
        one.send(&say(FullState { at_ms: 123_500, health: 180, vehicle: model, flags: 261, spin: Some([1.,-2.,3.]), rotation, ..Default::default() }))?;
        let p = loop {
            let p = read(&two.expect("POS\t")?);
            if p.vehicle_model.is_some() {
                break p;
            }
        };
        assert_eq!((p.vehicle_model, p.rotation, p.seat_role), (Some(model), Some([1., 2., 90.]), Some(Driver)));
        let car_key = p.in_vehicle.expect("network key");
        assert_eq!(p.state_flags, Some(261));
        assert_eq!(p.spin, Some([1.,-2.,3.]));
        let mut before = p.clone();
        before.velocity = Some([40., 0., 0.]);
        before.state_flags = Some(5);
        let hit = super::interpolate_player(&before, &p, 0.6, 0.05);
        assert_eq!(hit.velocity, p.velocity);
        one.send(&format!("SIGNAL\t{}\t1\t1\t-\t2\n", car_key + 1))?;
        one.send(&format!("SIGNAL\t{car_key}\t1\t1\t-\t3\n"))?;
        one.send(&format!("SIGNAL\t{car_key}\t1\t0\t-\t30\n"))?;
        assert_eq!(two.expect("SIGNAL\t")?, format!("SIGNAL\t{one_id}\t{car_key}\t1\t0\t-\t30"));
        one.send(&format!("DMG\t{}\t00000000fafa\n", car_key + 1))?;
        one.send(&format!("DMG\t{car_key}\t0102040878fa\n"))?;
        assert_eq!(two.expect("DMG\t")?, format!("DMG\t{one_id}\t{car_key}\t0102040878fa"));
        one.send(&format!("LOOK\t{car_key}\t20\t2,3,4\n"))?;
        assert_eq!(two.expect("LOOK\t")?, format!("LOOK\t{one_id}\t{car_key}\t20\t2,3,4"));
        assert_eq!(p.seat_index, Some(-1));
        // Its passenger.
        two.send(&say(FullState { at_ms: 5, health: 200, owner: one_id, flags: 1, ..Default::default() }))?;
        let p = loop {
            let p = read(&one.expect("POS\t")?);
            if p.server_time_ms.is_some() {
                break p;
            }
        };
        assert_eq!((p.owner_id, p.vehicle_model), (Some(one_id as i32), None));
        assert_eq!((p.in_vehicle, p.seat_index), (Some(car_key), Some(0)));
        two.send(&format!("LOOK\t{car_key}\tbb\t5\n"))?;
        // Out of it: the vehicle stands there for who comes later.
        one.send(&say(FullState { at_ms: 200_000, health: 180, weapon: 0x1B06_D571, ..Default::default() }))?;
        two.send(&say(FullState { at_ms: 80, health: 200, ..Default::default() }))?;
        thread::sleep(Duration::from_millis(500));
        one.send(&format!("HIT\t{two_id}\t30\t{}\n", 0x1B06_D571u32))?;
        let hurt = two.expect("HURT\t")?;
        assert!(hurt.starts_with(&format!("HURT\t{one_id}\t")), "{hurt}");
        let (_c, mut three, _) = local_bot::join_with_id("d", &key)?;
        assert_eq!(three.expect("DMG\t")?, format!("DMG\t0\t{car_key}\t0102040878fa"));
        assert_eq!(three.expect("LOOK\t")?, format!("LOOK\t0\t{car_key}\t20\t2,3,4"));
        let standing = three.expect("VEH\t")?;
        let f: Vec<_> = standing.trim().split('\t').collect();
        assert_eq!((f.len(), f[2]), (8, model.to_string().as_str()), "{standing}");
        assert_eq!(f[7].parse::<u32>()?, car_key);
        // A new driver claims that exact parked car, then a second claimant must be ignored.
        let drive = |at_ms| say(FullState { at_ms, health: 180, vehicle: model, flags: 1, world_key: Some(car_key), ..Default::default() });
        two.send(&drive(201_000))?;
        assert_eq!(two.expect("VEHKEY\t")?, format!("VEHKEY\t{car_key}\t201000"));
        one.send(&drive(202_000))?;
        one.send(&say(FullState { at_ms: 203_000, preferred_seat: Some(2), health: 180, owner: two_id, flags: 1, world_key: Some(car_key), ..Default::default() }))?;
        let passenger = read(&two.expect("POS\t")?);
        assert_eq!((passenger.player_id, passenger.seat_index, passenger.in_vehicle), (one_id, Some(2), Some(car_key)));
        three.send(&say(FullState { at_ms: 204_000, preferred_seat: Some(2), health: 180, owner: two_id, flags: 1, world_key: Some(car_key), ..Default::default() }))?;
        let second = read(&two.expect("POS\t")?);
        assert_eq!((second.seat_index, second.in_vehicle), (Some(0), Some(car_key)));
        assert!(crate::multiplayer::replica::receive(&f));
        Ok(())
    }
    /// A driver whose connection is cut drives on, and has the same vehicle again far from where it was lost.
    #[test]
    #[ignore = "requires isolated server on port 49879"]
    fn the_same_vehicle_after_a_lost_connection() -> Result<()> {
        use crate::multiplayer::sync::{FullState, PlayerSnapshot, Vec3};
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_lobby, session) = local_bot::join_lobby("e", &key)?;
        let model = 0x0123_4567_89AB_CDEF_u64;
        let drive = |x: f32, at_ms, world_key| {
            encode_player_snapshot(&PlayerSnapshot {
                transform: crate::multiplayer::sync::TransformState { position: Some(Vec3 { x, y: 900., z: 30. }), ..Default::default() },
                heading: Some(1.5),
                full: Some(FullState { at_ms, health: 180, vehicle: model, flags: 1, world_key, ..Default::default() }),
                ..Default::default()
            })
            .unwrap()
        };
        let car = |line: &str| line.split('\t').nth(1).unwrap().parse::<u32>().unwrap();
        let (mut game, id) = local_bot::join_game(&session, &key)?;
        game.expect("SYNCED")?;
        game.send(&drive(0., 1000, None))?;
        let mine = car(&game.expect("VEHKEY\t")?);
        // Cut and seen by the server, then cut with the old connection still there.
        for (x, at_ms, old_stays) in [(400., 5000, false), (900., 9000, true)] {
            let old = if old_stays { Some(game) } else { drop(game); None };
            thread::sleep(Duration::from_millis(400));
            let again;
            (game, again) = local_bot::join_game(&session, &key)?;
            assert_eq!(again, id);
            let standing = game.expect("VEH\t")?;
            assert_eq!(standing.split('\t').nth(7), Some(mine.to_string().as_str()), "told before SYNCED: {standing}");
            game.expect("SYNCED")?;
            game.send(&drive(x, at_ms, Some(mine)))?;
            assert_eq!(game.expect("VEHKEY\t")?, format!("VEHKEY\t{mine}\t{at_ms}"));
            drop(old);
        }
        // Another player does not take a vehicle from that far.
        let (_l, mut other, _) = local_bot::join_with_id("f", &key)?;
        other.expect("SYNCED")?;
        other.send(&drive(0., 1000, Some(mine)))?;
        assert!(other.expect("VEHKEY\t").is_err());
        Ok(())
    }
    /// `server.cfg`: `vehicle_theft = on`, the rest as by default, and a resource whose
    /// `rule` event calls `SetServerRule`.
    #[test]
    #[ignore = "requires isolated server on port 49879 with the RulesTest resource"]
    fn the_rules_of_the_server() -> Result<()> {
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_a, mut one, one_id) = local_bot::join_with_id("a", &key)?;
        let (_b, mut two, two_id) = local_bot::join_with_id("b", &key)?;
        // Only PvP, vehicle theft and loot belong to this test. Other defaults can change.
        let rules = |line: &str| line.strip_prefix("RULES\t").unwrap().parse::<u32>().unwrap() & 7;
        assert_eq!(rules(&one.expect("RULES\t")?), 3);
        assert_eq!(rules(&two.expect("RULES\t")?), 3);
        one.send("POS\t10\t20\t30\t0\t0\t0\t180\t0\t1\t0\t0\t0\t0\t0\t0\t0\t5\t0\t0\t0\n")?;
        two.send("POS\t14\t20\t30\t0\t0\t-1\n")?;
        thread::sleep(Duration::from_millis(300));
        // Only the last hit of each lot may come through.
        one.send(&format!("JACK\t{two_id}\n"))?;
        assert_eq!(two.expect("EJECT\t")?, format!("EJECT\t{one_id}"));
        // These two must be refused. The next HURT must be the valid 11-point hit.
        one.send(&format!("HIT\t{two_id}\t9\t6\n"))?;
        one.send("POS\t10\t20\t400\t0\t0\t0\t180\t0\t2\t0\t0\t0\t0\t0\t0\t0\t5\t0\t0\t0\n")?;
        one.send(&format!("HIT\t{two_id}\t10\t5\n"))?;
        one.send("POS\t10\t20\t30\t0\t0\t0\t180\t0\t3\t0\t0\t0\t0\t0\t0\t0\t5\t0\t0\t0\n")?;
        one.send(&format!("HIT\t{two_id}\t11\t5\n"))?;
        assert_eq!(two.expect("HURT\t")?, format!("HURT\t{one_id}\t11"));
        one.send(&format!("SEVENT\trule\t[\"pvp\",false,{two_id}]\n"))?;
        assert_eq!(rules(&two.expect("RULES\t")?), 2);
        one.send(&format!("HIT\t{two_id}\t12\t5\n"))?;
        thread::sleep(Duration::from_millis(200));
        one.send(&format!("SEVENT\trule\t[\"pvp\",true,{two_id}]\n"))?;
        assert_eq!(rules(&two.expect("RULES\t")?), 3);
        one.send(&format!("HIT\t{two_id}\t13\t5\n"))?;
        assert_eq!(two.expect("HURT\t")?, format!("HURT\t{one_id}\t13"));
        one.send("SEVENT\trule\t[\"vehicle_theft\",false]\n")?;
        assert_eq!(rules(&one.expect("RULES\t")?), 1);
        thread::sleep(Duration::from_millis(600));
        one.send(&format!("JACK\t{two_id}\n"))?;
        one.send(&format!("SEVENT\trule\t[\"loot\",true,{two_id}]\n"))?;
        loop {
            let line = two.expect("")?;
            assert!(!line.starts_with("EJECT"), "theft is off");
            if line.starts_with("RULES\t") && rules(&line) == 5 {
                break;
            }
        }
        Ok(())
    }
    /// Network debug's question: the number back, then how late the server and its scripts run, and what waits.
    #[test]
    #[ignore = "requires isolated server on port 49879"]
    fn the_server_says_how_late_it_runs() -> Result<()> {
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_a, mut one, _) = local_bot::join_with_id("a", &key)?;
        for n in 1..4 {
            one.send(&format!("PING\t{n}\n"))?;
            let line = one.expect("PONG\t")?;
            let said: Vec<u32> = line.split('\t').skip(1).map(|v| v.parse()).collect::<Result<_, _>>()?;
            eprintln!("{line}");
            assert_eq!((said.len(), said[0]), (4, n));
            thread::sleep(Duration::from_millis(300));
        }
        Ok(())
    }
    /// With a resource whose `ask` event asks one player, and whose `lock` event sets a value.
    #[test]
    #[ignore = "requires isolated server on port 49879 with the TrustTest resource"]
    fn only_the_player_asked_answers() -> Result<()> {
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_a, mut one, one_id) = local_bot::join_with_id("a", &key)?;
        let (_b, mut two, _) = local_bot::join_with_id("b", &key)?;
        one.send("POS\t10\t20\t30\t0\t0\n")?;
        two.send("POS\t14\t20\t30\t0\t0\n")?;
        thread::sleep(Duration::from_millis(300));
        one.send(&format!("SEVENT\task\t[{one_id}]\n"))?;
        let ticket = one.expect("CEVENT\t__ask:name\t")?.split(',').nth(1).unwrap().trim_end_matches(']').to_owned();
        two.send(&format!("SEVENT\t__answer:TrustTest\t[{ticket},\"forged\"]\n"))?;
        thread::sleep(Duration::from_millis(200));
        one.send(&format!("SEVENT\t__answer:TrustTest\t[{ticket},\"true\"]\n"))?;
        assert_eq!(one.expect("CEVENT\tgot\t")?, "CEVENT\tgot\t[\"true\"]");
        // 64 values of its own at most; the server's go in all the same, and stay its own.
        for k in 0..100 {
            two.send(&format!("SEVENT\t__state\t[\"k{k}\",1]\n"))?;
            thread::sleep(Duration::from_millis(12));
        }
        thread::sleep(Duration::from_millis(300));
        one.send("SEVENT\tlock\t[]\n")?;
        assert_eq!(one.expect("CEVENT\tlocked\t")?, "CEVENT\tlocked\t[64,true]");
        Ok(())
    }
    /// With a resource that checks the server's functions from the inside (see the test server).
    #[test]
    #[ignore = "requires isolated server on port 49879 with the ApiTest resource"]
    fn the_server_s_functions() -> Result<()> {
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_a, mut one, one_id) = local_bot::join_with_id("a", &key)?;
        let (_b, mut two, two_id) = local_bot::join_with_id("b", &key)?;
        let state = |x: i32, health: i32, vehicle: u64, flags: u32, weapon: u32| {
            format!("POS\t{x}\t20\t30\t1.5\t0\t{vehicle}\t{health}\t0\t{}\t1\t2\t0\t0\t0\t0\t{flags}\t{weapon}\t0.5\t0.25\t3\n", 1000 + x)
        };
        one.send("OUTFIT\t1:2\n")?;
        one.send(&state(10, 180, 0, 32, 777))?;
        two.send(&state(14, 200, 0, 8, 0))?;
        thread::sleep(Duration::from_millis(300));
        // The resource answers each step when its checks of it passed.
        let step = |who: &mut local_bot::Peer, n: i32| -> Result<()> {
            let got = who.expect("CEVENT\tapitest\t")?;
            anyhow::ensure!(got == format!("CEVENT\tapitest\t[{n}]"), "{got}");
            Ok(())
        };
        one.send(&format!("SEVENT\tapitest\t[1,{one_id},{two_id}]\n"))?;
        assert_eq!(one.expect("CEVENT\t__game\t")?, format!("CEVENT\t__game\t[\"place\",\"{}|1 2 3.5\"]", one_id + 1));
        assert_eq!(one.expect("CEVENT\t__game\t")?, format!("CEVENT\t__game\t[\"turn\",\"{}|0.5\"]", one_id + 1));
        assert_eq!(one.expect("CEVENT\t__game\t")?, "CEVENT\t__game\t[\"give\",\"weaponspec_melee_bat_default|1\"]");
        assert!(two.expect("CEVENT\t__state\t[\"player:")?.contains("\"job\",{"));
        step(&mut one, 1)?;
        // Its own state: kept, but not where the server's value is.
        one.send("SEVENT\t__state\t[\"mood\",\"happy\"]\n")?;
        one.send("SEVENT\t__state\t[\"job\",\"thief\"]\n")?;
        assert_eq!(two.expect("CEVENT\t__state\t")?, format!("CEVENT\t__state\t[\"player:{one_id}\",\"mood\",\"happy\"]"));
        // A question from the game, and one from the server.
        one.send("SEVENT\t__ask:sum\t[\"Own\",5,2,3]\n")?;
        assert_eq!(one.expect("CEVENT\t__answer:Own\t")?, "CEVENT\t__answer:Own\t[5,5,null,\"end\"]");
        one.send("SEVENT\tapitest\t[2]\n")?;
        let asked = one.expect("CEVENT\t__ask:name\t")?;
        let ticket = asked.split(',').nth(1).unwrap().to_owned();
        one.send(&format!("SEVENT\t__answer:ApiTest\t[{ticket},\"Spyro\"]\n"))?;
        step(&mut one, 2)?;
        // A vehicle made by the server, then driven.
        let made = two.expect("VEH\t")?;
        let model = made.split('\t').nth(2).unwrap().parse::<u64>()?;
        one.send(&state(51, 180, model, 1, 0))?;
        thread::sleep(Duration::from_millis(400));
        one.send("SEVENT\tapitest\t[3]\n")?;
        step(&mut one, 3)?;
        one.send(&state(51, 0, 0, 0, 0))?;
        thread::sleep(Duration::from_millis(400));
        one.send("SEVENT\tapitest\t[4]\n")?;
        assert_eq!(two.expect("VEHCLEAR\t")?, "VEHCLEAR\t51.00\t20.00\t30.00\t2.0");
        step(&mut one, 4)?;
        // Another world for one of them.
        one.send("SEVENT\tapitest\t[5]\n")?;
        assert_eq!(two.expect("GONE\t")?, format!("GONE\t{one_id}"));
        step(&mut one, 5)?;
        one.send(&state(99, 200, 0, 0, 0))?;
        two.send(&state(98, 200, 0, 0, 0))?;
        one.send("SEVENT\tapitest\t[6]\n")?;
        step(&mut one, 6)?;
        let back = two.expect("POS\t")?;
        assert!(back.starts_with(&format!("POS\t{one_id}\ta\t99\t")), "nothing between: {back}");
        // Who joins later gets the shared values.
        let (_c, mut three, _) = local_bot::join_with_id("c", &key)?;
        let mut kept = Vec::new();
        for _ in 0..3 {
            kept.push(three.expect("CEVENT\t__state\t")?);
        }
        kept.sort();
        assert!(kept[0].contains("\"global\",\"weather\",\"rain\""), "{kept:?}");
        Ok(())
    }

    #[test]
    #[ignore = "requires isolated server on port 49879 and 26 seconds"]
    fn timed_local_bot() -> Result<()> {
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_l, mut human, id) = local_bot::join_with_id("a", &key)?;
        LOCAL_PLAYER_ID.store(id, Ordering::Release);
        LOCAL_PLAYER_ID_VALID.store(true, Ordering::Release);
        let worker = thread::spawn(move || local_bot::cycle(&key, id, &AtomicBool::new(false)));
        thread::sleep(Duration::from_millis(500));
        let mut driving = false;
        let mut ride = None;
        let mut exited = false;
        let mut count = 0;
        let mut seq = HashMap::new();
        let start = Instant::now();
        while start.elapsed() < Duration::from_secs(60) {
            human.send("POS\t10\t20\t30\t0\t0\n")?;
            thread::sleep(Duration::from_millis(50));
            let line = human.expect("")?;
            if line.starts_with("GONE\t") {
                break;
            }
            if !line.starts_with("POS\t") {
                continue;
            }
            let p = parse_remote_player(&line.split('\t').collect::<Vec<_>>(), &mut seq)?.unwrap();
            assert_eq!(p.name, "VIMPBot");
            if p.seat_role.is_some() {
                let id = p.vehicle_id.expect("server trip ID");
                assert_eq!(*ride.get_or_insert(id), id);
                assert_eq!(p.health, Some(200.));
            } else {
                assert_eq!(p.vehicle_model, None);
            }
            driving |= p.seat_role.is_some();
            exited |= driving && p.seat_role.is_none();
            count += 1;
        }
        LOCAL_PLAYER_ID_VALID.store(false, Ordering::Release);

        worker.join().unwrap()?;
        assert!(driving && exited && count > 100 && start.elapsed() < Duration::from_secs(60));
        println!("{count} positions received, driver entered and exited");
        Ok(())
    }
    #[test]
    fn movement_and_teleport() {
        use crate::multiplayer::sync::{PlayerSnapshot, Vec3};
        let mut p = PlayerSnapshot::default();
        let mut motion = Motion::default();
        let t = Instant::now();
        for (i, y) in [0., 1., 500.].into_iter().enumerate() {
            p.transform.position = Some(Vec3 { x: 0., y, z: 1. });
            p.transform.velocity = None;
            motion.sample(&mut p, t + Duration::from_millis(i as u64 * 100));
            assert_eq!(
                p.transform.velocity.map(|v| v.y),
                if i == 1 { Some(10.) } else { None }
            );
        }
    }
    #[test]
    fn where_the_server_makes_its_players_appear() {
        let of = |line: &str| spawn_of(&line.split('\t').collect::<Vec<_>>());
        assert_eq!(of("WORLD\t-2286.18\t-675.50\t10.08\t3.960\t0\t0\t0\t"), Some(([-2286.18, -675.5, 10.08], 3.96)));
        assert_eq!(of("WORLD\t-2286.18\t-675.50\t10.08\t3.960\t0\t0\t1\t"), None, "a story session");
        assert_eq!(of("WORLD\t0.00\t0.00\t0.00\t0.000\t0\t0\t0\t"), None);
        assert_eq!(of("WORLD\tnan\t1\t1\t0\t0\t0\t0\t"), None);
    }

    #[test]
    #[ignore = "requires local test server on 49879"]
    fn native_loopback() -> Result<()> {
        let key = std::env::var("VIMP_TEST_PUBLIC_KEY")?;
        let (_a, mut a) = join("a", &key)?;
        let flags = a.expect("SYNCFLAGS\t")?;
        assert_eq!(flags, "SYNCFLAGS\t1\t16383");
        let mut seq = HashMap::from([(42, 3)]);
        let mut own = Some(1);
        LOCAL_PLAYER_ID_VALID.store(true,Ordering::Release);
        handle_line("ROLE\tadmin",&mut own,&mut seq)?;
        assert!(!rehearsal_admin());
        BOT_SESSION.store(true,Ordering::Release);
        assert!(rehearsal_admin());
        handle_line("ROLE\tmoderator",&mut own,&mut seq)?;
        assert!(!rehearsal_admin());
        BOT_SESSION.store(false,Ordering::Release);
        LOCAL_PLAYER_ID_VALID.store(false,Ordering::Release);
        handle_line("SYNCFLAGS\t1\t0", &mut own, &mut seq)?;
        assert!(seq.is_empty());
        handle_line("SYNCFLAGS\t2\t2047", &mut own, &mut seq)?;
        for flag in [&SHOW_PLAYERS, &SHOW_VEHICLES, &ANIMATE] {
            assert!(!flag.load(Ordering::Acquire));
        }
        handle_line(&flags, &mut own, &mut seq)?;
        for flag in [&SHOW_PLAYERS, &SHOW_VEHICLES, &ANIMATE] {
            assert!(flag.load(Ordering::Acquire));
        }
        let (_b, mut b) = join("b", &key)?;
        // Exercise the real session parser against all bundled client resources.
        let mut own = Some(1);
        let mut seq = HashMap::new();
        let mut waiting = std::collections::HashSet::from(["VIMPServer","VIMPMaps","VIMPFreeroam","VIMPHealth","VIMPChat","VIMPGuard"]);
        while !waiting.is_empty() {
            let frame = a.expect("")?;
            if let Some(name) = frame.strip_prefix("CSTART\t") {
                waiting.remove(name);
            }
            handle_line(&frame, &mut own, &mut seq)?;
        }
        let resources = crate::multiplayer::resources::snapshot().unwrap();
        assert!(resources["VIMPServer"].iter().any(|file|file.source.contains("ToggleFlight")));
        assert_eq!(resources["VIMPMaps"].len(), 4);
        assert_eq!(resources["VIMPFreeroam"].len(), 4);
        assert_eq!(resources["VIMPHealth"].len(), 2);
        let mut sample = crate::multiplayer::sync::PlayerSnapshot::default();
        sample.transform.position = Some(crate::multiplayer::sync::Vec3 {
            x: 17.5,
            y: 23.,
            z: 42.,
        });
        a.send(&encode_player_snapshot(&sample).unwrap())?;
        let line = b.expect("POS\t")?;
        let snapshot =
            parse_remote_player(&line.split('\t').collect::<Vec<_>>(), &mut HashMap::new())?
                .unwrap();
        assert_eq!(snapshot.position, [17.5, 23., 42.]);
        b.send("POS\t18\t24\t43\t0\t0\n")?;
        let mut local = Some(snapshot.player_id);
        handle_line(&a.expect("POS\t")?, &mut local, &mut seq)?;
        let origin = [17.5, 23.];
        let points = markers(origin, Instant::now());
        assert_eq!(points, vec![[0.005, -0.01]]);
        b.send("POS\t68\t24\t43\t0\t0\n")?;
        handle_line(&a.expect("POS\t")?, &mut local, &mut seq)?;
        let points = markers(origin, Instant::now() + INTERPOLATION_DELAY);
        assert_eq!(points, vec![[0.505, -0.01]]);
        let (n, _, pixels) = draw_radar(1920, 1080, &points).unwrap();
        assert_eq!(
            pixels[(n / 2 * n + n * 73 / 100) as usize],
            [255, 79, 165, 255]
        );
        assert!(markers(origin, Instant::now() + Duration::from_secs(6)).is_empty());
        use crate::multiplayer::sync::VehicleSeatRole::*;
        let mut roster = crate::multiplayer::native_entities::Roster::default();
        let mut first_ride = None;
        for role in [Some(Driver), Some(Passenger), Some(AircraftPilot), None] {
            sample.seat_role = role;
            sample.heading = Some(1.25);
            b.send(&encode_player_snapshot(&sample).unwrap())?;
            handle_line(&a.expect("POS\t")?, &mut local, &mut seq)?;
            let players = scene_players(Instant::now() + INTERPOLATION_DELAY);
            assert_eq!(players.len(), 1);
            assert_eq!(players[0].seat_role, role);
            match role {
                Some(Driver) => first_ride = Some(players[0].vehicle_id.unwrap()),
                Some(AircraftPilot) => {
                    assert!(players[0].vehicle_id.is_some());
                    assert_ne!(players[0].vehicle_id, first_ride);
                }
                _ => assert_eq!(players[0].vehicle_id, None),
            }
            assert_eq!(players[0].heading, 1.25);
            roster.update(Some(players.clone()), Instant::now());
            assert_eq!(roster.pending(), 1);
            assert_eq!(roster.target(players[0].player_id), Some(&players[0]));
            roster.update(None, Instant::now());
            assert_eq!(roster.pending(), 1);
        }
        // A busy history must not retire all pending entities.
        {
            let _guard = REMOTE_HISTORY.get().unwrap().lock().unwrap();
            assert!(try_players(Instant::now()).is_none());
        }
        let old = scene_players(Instant::now()).pop().unwrap();
        publish_remote(RemoteUpdate::Reset);
        publish_remote(RemoteUpdate::Player(old.clone()));
        roster.update(try_players(Instant::now()), Instant::now());
        assert_eq!(roster.pending(), 1);
        assert_ne!(
            roster.target(old.player_id).unwrap().incarnation,
            old.incarnation
        );
        drop(b);
        drop(_b);
        handle_line(&a.expect("GONE\t")?, &mut local, &mut seq)?;
        assert!(markers(origin, Instant::now()).is_empty());
        assert!(scene_players(Instant::now()).is_empty());
        roster.update(try_players(Instant::now()), Instant::now());
        assert_eq!(roster.pending(), 0);
        Ok(())
    }
}
