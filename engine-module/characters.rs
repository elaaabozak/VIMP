//! Native actors for streamed players and the local rehearsal.
//! All title calls happen on the selected script thread, never the socket thread.
use super::{native_entities::CANDIDATES, network::RemotePlayerSnapshot as Player, scan::Hit};
use std::{
    sync::OnceLock,
    time::{Duration, Instant},
};
use viengine_loader::LoadedImage;
pub(super) mod body;
mod flight;
pub(super) mod local;
pub(super) use flight::{flight_tick, flying, menu_command, set_flight_speed};

const BUILD: &str = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93";
// Generic pedestrian from the existing project's VISE model catalogue.
const MODEL: u64 = 0x6F4A92E77592F563;
#[repr(C)]
struct Api {
    image: usize,
    end: usize,
    code: usize,
    limit: usize,
    pin: usize,
    unpin: usize,
    handlers: [usize; 28],
    submit_car: usize,
}
#[repr(C, align(16))]
#[derive(Default)]
struct Ticket {
    holder: [u64; 4],
    heap: u64,
    program: u64,
    token: u32,
}
static API: OnceLock<Api> = OnceLock::new();
unsafe extern "C" {
    fn characters_car(
        api: &Api,
        op: u32,
        car: *mut u64,
        ped: *const u64,
        local: *const u64,
        point: *const u64,
    ) -> i32;
    fn characters_begin(api: &Api, ticket: &mut Ticket, slot: u32, args: *mut u64, request: i32) -> i32;
    fn characters_poll(api: &Api, ticket: &mut Ticket, slot: u32, ped: *mut u64) -> i32;
    fn characters_action(api: &Api, index: u32, args: *mut u64, n: i32) -> i32;
    fn characters_native(handler: usize, args: *const u64, n: i32, out: *mut u64) -> i32;
    fn characters_give(api: &Api, ped: *const u64, weapon: u32, ammo: i32) -> i32;
    fn characters_vehicle(api: &Api, model: u64, point: *const u64) -> i32;
    fn characters_look(api: &Api, car: *const u64, preset: *mut u32, items: *mut u32, most: i32, n: *mut i32) -> i32;
    fn characters_clothes(api: &Api, outfit: u32, pairs: *mut u32, most: i32) -> i32;
    fn characters_stream_clothes(api: &Api, outfit: u32) -> i32;
}

/// Calls one of the title's natives, found in this build's code by its hash.
/// `None` when it faulted.
pub(super) fn native(handler: usize, args: &[u64]) -> Option<[u64; 8]> {
    let mut out = [0; 8];
    // SAFETY: the caller is on the script thread and the handler is one the
    // scan found; the bridge bounds the arguments and contains a bad access.
    (unsafe { characters_native(handler, args.as_ptr(), args.len() as i32, out.as_mut_ptr()) } == 1).then_some(out)
}
/// A vehicle's preset and the hashes of its fitted items.
pub(super) fn vehicle_look(car: [u64; 2]) -> Option<(u32, Vec<u32>)> {
    let (mut preset, mut items, mut n) = (0, [0u32; 200], 0);
    // SAFETY: as above; the bridge writes at most the 200 items it is told of.
    let result = unsafe { characters_look(API.get()?, car.as_ptr(), &mut preset, items.as_mut_ptr(), 200, &mut n) };
    (result == 1).then(|| (preset, items[..n.clamp(0, 200) as usize].to_vec()))
}
/// The items of one of the game's outfits: hash and variant.
pub(super) fn outfit_items(outfit: u32) -> Option<Vec<(u32, u32)>> {
    let mut pairs = [0u32; 192];
    // SAFETY: as above, 96 pairs at most.
    let n = unsafe { characters_clothes(API.get()?, outfit, pairs.as_mut_ptr(), 96) };
    (n >= 0).then(|| pairs[..2 * n.clamp(0, 96) as usize].chunks_exact(2).map(|p| (p[0], p[1])).collect())
}
pub(super) fn stream_outfit(outfit: u32) -> bool {
    // SAFETY: as above.
    API.get().is_some_and(|api| unsafe { characters_stream_clothes(api, outfit) } == 1)
}
pub(super) fn give_weapon(ped: [u64; 2], weapon: u32) -> bool {
    // SAFETY: as above; the bridge checks this build's code before its two calls.
    let result = API.get().map(|api| unsafe { characters_give(api, ped.as_ptr(), weapon, 250) });
    tracing::info!(weapon, ?result, "VIEngine replication: weapon given");
    result.is_some_and(|r| r > 0)
}
pub(super) fn submit_vehicle(model: u64, point: [u64; 3]) -> bool {
    // SAFETY: as above, with the build's own vehicle request.
    API.get().is_some_and(|api| unsafe { characters_vehicle(api, model, point.as_ptr()) } == 1)
}

pub(super) fn install(image: &LoadedImage, hash: &str, first: u32, last: u32, hits: &[Hit]) {
    if !hash.eq_ignore_ascii_case(BUILD) {
        tracing::warn!("VIMPBot: unsupported title digest");
        return;
    }
    let (Ok(pin), Ok(unpin)) = (
        image.code_address(0x0381a110),
        image.code_address(0x0205d410),
    ) else {
        return;
    };
    let Ok(submit_car) = image.code_address(0x04abe250) else {
        return;
    };
    let mut handlers = [0; 28];
    if handlers.len() != CANDIDATES.len() {
        return;
    }
    for (i, &(name, hash)) in CANDIDATES.iter().enumerate() {
        let mut found = hits.iter().filter(|h| h.hash == hash);
        let (Some(hit), None) = (found.next(), found.next()) else {
            tracing::warn!(name, "VIMPBot: missing or ambiguous native");
            return;
        };
        let rva = first as usize + hit.start;
        if rva >= last as usize || (i == 2 && rva != 0x04461060) || (i == 4 && rva != 0x04bc8cf0) {
            tracing::warn!(name, rva, "VIMPBot: native profile mismatch");
            return;
        }
        let Ok(addr) = image.code_address(rva as u32) else {
            return;
        };
        handlers[i] = addr;
    }
    let base = image.base();
    flight::install(image, first, hits);
    let _ = API.set(Api {
        image: base,
        end: base + image.info().size_of_image as usize,
        code: base + first as usize,
        limit: base + last as usize,
        pin,
        unpin,
        handlers,
        submit_car,
    });
    tracing::info!("VIMPBot: native profile ready");
}

fn bits(x: f32) -> u64 {
    u64::from(x.to_bits())
}
fn xy(x: f32, y: f32) -> u64 {
    bits(x) | (bits(y) << 32)
}
fn spawn_args(p: &Player) -> [u64; 14] {
    let [x, y, z] = p.position;
    [
        p.character.unwrap_or(MODEL),
        xy(x, y),
        bits(z + 0.2),
        bits(p.heading),
        0,
        0,
        1,
        0,
        0,
        0,
        1,
        0,
        0,
        0,
    ]
}
#[derive(Clone, Copy)]
struct Move {
    at: Instant,
    heading: f32,
    gait: u32,
}
fn movement(p: &Player, prev: Option<Move>, now: Instant) -> Option<(Move, [u64; 10])> {
    // Native locomotion chooses the clip. Vehicle ownership is a separate task.
    let gait = if p.speed < 0.18 || p.seat_role.is_some() {
        0
    } else if p.speed < 2.6 {
        1
    } else if p.speed < 5.6 {
        2
    } else {
        3
    };
    if let Some(old) = prev {
        let dt = now.saturating_duration_since(old.at).as_millis();
        if dt < 150
            || (gait == old.gait
                && (old.heading - p.heading).cos() > 0.94
                && (gait == 0 || dt < 900))
        {
            return None;
        }
    } else if gait == 0 {
        return None;
    }
    let [x, y, z] = p.position;
    let (s, c) = p.heading.sin_cos();
    let lead = if gait == 0 {
        0.
    } else {
        p.speed.min(7.) * 1.15
    };
    let mut block = [0; 10];
    block[0] = xy(x - s * lead, y + c * lead);
    block[1] = bits(z);
    block[2] = bits(gait.max(1) as f32) | (0xffffffffu64 << 32);
    block[3] = bits(0.25) << 32;
    block[4] = bits(40000.);
    Some((
        Move {
            at: now,
            heading: p.heading,
            gait,
        },
        block,
    ))
}

#[derive(Default, Debug, PartialEq, Clone, Copy)]
enum Stage {
    #[default]
    Cold,
    Loading,
    Submitted,
    Boarding,
    Driving,
    Leaving,
    Parked,
    Failed,
}
#[derive(Default)]
struct Ride {
    car: [u64; 3],
    spot: [u64; 3],
    stage: Stage,
    since: Option<Instant>,
    trip: Option<u64>,
}
impl Ride {
    fn transition(&mut self, stage: Stage, now: Instant) {
        tracing::info!(?stage,trip=?self.trip,"VIMPBot: vehicle");
        self.stage = stage;
        self.since = Some(now);
    }
    fn tick(
        &mut self,
        p: &Player,
        now: Instant,
        mut call: impl FnMut(u32, &mut [u64; 3], [u64; 3]) -> i32,
    ) -> bool {
        use Stage::*;
        let driver = p.seat_role == Some(crate::multiplayer::sync::VehicleSeatRole::Driver);
        let elapsed = self
            .since
            .map_or(0., |t| now.saturating_duration_since(t).as_secs_f32());
        let next = match self.stage {
            Cold => {
                if call(0, &mut self.car, [0; 3]) == 1 {
                    Loading
                } else {
                    Failed
                }
            }
            Loading if driver && p.vehicle_id.is_some() => {
                self.trip = p.vehicle_id;
                let [x, y, z] = p.position;
                let (s, c) = p.heading.sin_cos();
                // Leave room between the approach point and the vehicle body.
                self.spot = [xy(x - 3. * s, y + 3. * c), bits(z), bits(p.heading)];
                match call(1, &mut self.car, self.spot) {
                    1 => Submitted,
                    0 if elapsed < 20. => Loading,
                    _ => Failed,
                }
            }
            Submitted if driver && self.trip == p.vehicle_id && elapsed < 4. => {
                match call(2, &mut self.car, self.spot) {
                    1 => Boarding,
                    0 => Submitted,
                    _ => Failed,
                }
            }
            Submitted => Failed,
            Boarding | Driving if driver && p.vehicle_id == self.trip => {
                let (s, c) = p.heading.sin_cos();
                let speed = p.speed.clamp(0., 4.);
                match call(3, &mut self.car, [xy(-s * speed, c * speed), 0, 0]) {
                    1 => Driving,
                    0 if self.stage == Boarding && elapsed < 6.5 => Boarding,
                    _ => Failed,
                }
            }
            Driving | Boarding => {
                call(3, &mut self.car, [0; 3]);
                Leaving
            }
            Leaving => match call(4, &mut self.car, [0; 3]) {
                1 => Parked,
                0 if elapsed < 5. => Leaving,
                _ => Failed,
            },
            other => other,
        };
        if next != self.stage {
            self.transition(next, now);
        }
        driver || matches!(self.stage, Submitted | Boarding | Driving)
    }
}

#[derive(Default)]
pub(super) struct Actor {
    ride: Ride,
    copy: super::replica::Copy,
    // Stable storage across roster updates and movement of Rust values.
    ticket: Box<Ticket>,
    /// Player, stay in the session, character: another one is another actor.
    owner: Option<(u32, u64, u64)>,
    pending: Option<Instant>,
    ped: Option<[u64; 2]>,
    retry: Option<Instant>,
    requested: Option<Instant>,
    motion: Option<Move>,
    disabled: bool,
    warned: bool,
}

fn action(api: &Api, id: u32, ped: [u64; 2], extra: &[u64]) -> i32 {
    let mut words = [0; 12];
    let len = extra.len() + 2;
    if len > 12 {
        return -1;
    }
    words[..2].copy_from_slice(&ped);
    words[2..len].copy_from_slice(extra);
    // SAFETY: local words are live across the synchronous call. The private
    // bridge validates the handle and only dispatches the fixed profile.
    unsafe { characters_action(api, id, words.as_mut_ptr(), len as i32) }
}
impl Actor {
    /// The character this actor shows, once made.
    pub(super) fn ped(&self) -> Option<[u64; 2]> {
        self.ped
    }
    pub(super) fn retired(&self) -> bool {
        self.ped.is_none() && self.pending.is_none() && !self.disabled
    }

    fn fault(&mut self, phase: &str) -> bool {
        tracing::error!(phase, "VIMPBot: native actor suspended");
        self.disabled = true;
        false
    }
    pub(super) fn step(&mut self, target: Option<&Player>, local: [u64; 2], now: Instant, traffic_car: Option<([u64; 2], u64)>) -> bool {
        if self.disabled {
            return false;
        }
        let Some(api) = API.get() else { return false };
        let Some(slot) = viengine_loader::title_tls_index() else {
            return false;
        };
        let key = target.map(|p| (p.player_id, p.incarnation, p.character.unwrap_or(0)));
        let mut adopted = false;
        if let Some(start) = self.pending {
            let mut handle = [0; 2];
            // SAFETY: ticket remains pinned until terminal status. Polling on
            // another script heap just defers the operation.
            match unsafe { characters_poll(api, &mut self.ticket, slot, handle.as_mut_ptr()) } {
                0 => {
                    if !self.warned && now.duration_since(start) > Duration::from_secs(12) {
                        tracing::warn!("VIMPBot: waiting for native task completion");
                        self.warned = true;
                    }
                    return false;
                }
                1 if handle[0] != 0 && handle != local => {
                    self.pending = None;
                    self.ped = Some(handle);
                    adopted = true;
                }
                -1 => {
                    self.pending = None;
                    self.retry = Some(now + Duration::from_secs(3));
                    tracing::warn!("VIMPBot: character task refused");
                    return false;
                }
                _ => return self.fault("poll"),
            }
        }
        if let Some(ped) = self.ped {
            if ped == local {
                return self.fault("local handle");
            }
            if key.is_none() || self.owner != key {
                if let Some((id, ..)) = self.owner {
                    super::replica::with_world(|game, world, _| self.copy.leave(game, world, id));
                }
                super::replica::with_world(|game, world, _| world.remove(game, ped));
                tracing::info!("VIMPBot: native character retired");
                if self.ride.car[0] != 0 {
                    // SAFETY: the bridge checks model, existence and all four seats again.
                    let result = unsafe {
                        characters_car(
                            api,
                            5,
                            self.ride.car.as_mut_ptr(),
                            ped.as_ptr(),
                            local.as_ptr(),
                            [0; 3].as_ptr(),
                        )
                    };
                    tracing::info!(result, "VIMPBot: vehicle retirement");
                }
                self.ride = Ride::default();
                self.ped = None;
                self.motion = None;
                self.owner = None;
                return false;
            }
            match action(api, 5, ped, &[]) {
                1 => {}
                0 => {
                    if let Some((id, ..)) = self.owner {
                        super::replica::with_world(|game, world, _| self.copy.leave(game, world, id));
                    }
                    self.ped = None;
                    self.motion = None;
                    self.retry = Some(now + Duration::from_secs(2));
                    return false;
                }
                _ => return self.fault("exists"),
            }
            if adopted {
                for (id, args) in [
                    (12, &[][..]),
                    (10, &[1]),
                    (11, &[1, 1]),
                    (13, &[1, 1]),
                    (14, &[1]),
                    (15, &[1]),
                ] {
                    if action(api, id, ped, args) != 1 {
                        return self.fault("adopt");
                    }
                }
                self.copy = super::replica::with_world(|game, _, _| super::replica::Copy::adopt(game, ped));
                tracing::info!("VIMPBot: native character active");
            }
            if let Some((car, seat)) = traffic_car {
                if self.retry.is_none_or(|t| now >= t) {
                    self.retry = Some(now + Duration::from_millis(500));
                    if !super::replica::seat_traffic_occupant(&mut super::replica::Title, ped, car, seat) {
                        // Do not leave an unseated driver walking through a moving vehicle.
                        self.owner = None;
                        self.retry = Some(now + Duration::from_secs(3));
                    }
                }
                return true;
            }
            // A game that says everything of its player; the local rehearsal does not.
            if let Some(p) = target.filter(|p| p.server_time_ms.is_some()) {
                let outcome = super::replica::with_world(|game, world, me| self.copy.step(game, world, me, p, ped, now));
                if outcome == super::replica::Outcome::Remake {
                    self.owner = None;
                }
                return true;
            }
            if let Some(p) = target {
                if (p.seat_role.is_some() || !matches!(self.ride.stage,Stage::Cold)) && self.ride.tick(p, now, |op, car, point| {
                    // SAFETY: all arrays remain live until the synchronous command returns.
                    unsafe {
                        characters_car(
                            api,
                            op,
                            car.as_mut_ptr(),
                            ped.as_ptr(),
                            local.as_ptr(),
                            point.as_ptr(),
                        )
                    }
                }) {
                    self.motion = None;
                    return true;
                }
                if let Some((m, args)) = movement(p, self.motion, now) {
                    if action(api, 9, ped, &args) != 1 {
                        return self.fault("locomotion");
                    }
                    if self.motion.is_none_or(|old| old.gait != m.gait) {
                        tracing::info!(gait = m.gait, "VIMPBot: native locomotion");
                    }
                    self.motion = Some(m);
                }
            }
            return true;
        }
        // Nobody is made for a player who is dead: the next one stands where they come back.
        let Some(p) = target.filter(|p| p.server_time_ms.is_none() || p.health.is_none_or(|h| h > 0.)) else {
            return false;
        };
        if self.retry.is_some_and(|t| t > now) {
            return false;
        }
        let request = self
            .requested
            .is_none_or(|t| now.saturating_duration_since(t) >= Duration::from_secs(3));
        if request {
            self.requested = Some(now);
        }
        let mut args = spawn_args(p);
        // SAFETY: exact build, title TLS index, 14 initialized cells; the
        // bridge obtains the current program token before issuing the task.
        let result = unsafe {
            characters_begin(
                api,
                &mut self.ticket,
                slot,
                args.as_mut_ptr(),
                i32::from(request),
            )
        };
        match result {
            2 => {
                self.owner = key;
                self.pending = Some(now);
                self.warned = false;
                tracing::info!("VIMPBot: native character requested");
            }
            1 => {
                if request {
                    tracing::info!("VIMPBot: requesting ambient model");
                }
            }
            0 => {
                self.retry = Some(now + Duration::from_millis(250));
                if request {
                    tracing::warn!("VIMPBot: waiting for script token");
                }
            }
            -1 => {
                self.retry = Some(now + Duration::from_secs(3));
                tracing::warn!("VIMPBot: spawn refused");
            }
            _ => return self.fault("create"),
        }
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;
    fn target() -> Player {
        crate::multiplayer::network::parse_remote_player(
            &["POS", "2", "VIMPBot", "10", "20", "30", "0", "0"],
            &mut HashMap::new(),
        )
        .unwrap()
        .unwrap()
    }
    #[test]
    fn ride_stages() {
        use Stage::*;
        let mut r = Ride::default();
        let mut p = target();
        let now = Instant::now();
        for (i, (op, status, expected)) in [
            (0, 1, Loading),
            (1, 1, Submitted),
            (2, 0, Submitted),
            (2, 1, Boarding),
            (3, 0, Boarding),
            (3, 1, Driving),
            (3, 1, Driving),
            (3, 1, Leaving),
            (4, 0, Leaving),
            (4, 1, Parked),
        ]
        .into_iter()
        .enumerate()
        {
            let driving = (1..7).contains(&i);
            p.vehicle_id = driving.then_some(7);
            p.seat_role = driving.then_some(crate::multiplayer::sync::VehicleSeatRole::Driver);
            p.speed = if i == 6 { 4. } else { 0. };
            assert_eq!(
                r.tick(
                    &p,
                    now + Duration::from_millis(i as u64 * 100),
                    |actual, _, data| {
                        assert_eq!(actual, op);
                        if i == 6 {
                            assert_eq!(data[0], xy(-0., 4.));
                        }
                        if i == 7 {
                            assert_eq!(data, [0; 3]);
                        }
                        status
                    }
                ),
                driving
            );
            assert_eq!(r.stage, expected);
        }
    }
    #[test]
    fn native_cells_and_gait() {
        assert_eq!(std::mem::size_of::<Ticket>(), 64);
        assert_eq!(std::mem::size_of::<Api>(), 280);
        let mut p = target();
        let args = spawn_args(&p);
        assert_eq!(args[1], xy(10., 20.));
        assert_eq!(args[13], 0);
        let now = Instant::now();
        assert!(movement(&p, None, now).is_none());
        p.speed = 1.5;
        let (walk, block) = movement(&p, None, now).unwrap();
        assert_eq!(walk.gait, 1);
        assert_eq!(block[0], xy(10., 21.725));
        assert!(movement(&p, Some(walk), now + Duration::from_millis(500)).is_none());
        p.speed = 4.;
        let (run, _) = movement(&p, Some(walk), now + Duration::from_millis(500)).unwrap();
        assert_eq!(run.gait, 2);
        p.heading = std::f32::consts::FRAC_PI_2;
        let (_, turn) = movement(&p, Some(run), now + Duration::from_millis(800)).unwrap();
        assert!(f32::from_bits(turn[0] as u32) < 10.);
    }
    #[test]
    #[ignore = "requires local title file"]
    fn native_profile() {
        let bytes = std::fs::read(std::env::var_os("VI_TEST_TITLE").unwrap()).unwrap();
        let u32at = |i: usize| u32::from_le_bytes(bytes[i..i + 4].try_into().unwrap()) as usize;
        let u16at = |i: usize| u16::from_le_bytes(bytes[i..i + 2].try_into().unwrap()) as usize;
        let pe = u32at(60);
        let sections = pe + 24 + u16at(pe + 20);
        let hits =
            crate::multiplayer::scan::scan(&bytes, &crate::multiplayer::features::wanted_hashes());
        for (i, expected) in [(2, 0x04461060), (4, 0x04bc8cf0)] {
            let offset = hits
                .iter()
                .find(|h| h.hash == CANDIDATES[i].1)
                .unwrap()
                .start;
            let section = (0..u16at(pe + 6))
                .map(|n| sections + n * 40)
                .find(|&s| {
                    let raw = u32at(s + 20);
                    (raw..raw + u32at(s + 16)).contains(&offset)
                })
                .unwrap();
            assert_eq!(offset - u32at(section + 20) + u32at(section + 12), expected);
        }
    }
}
