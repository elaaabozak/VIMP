//! The game's functions the server's scripts may call.
//!
//! Scripts run on their own thread, the game's functions only on its script
//! thread: a call waits here until that thread takes it ([`serve`]), a fraction
//! of a frame later. Only the functions of [`TABLE`] exist for scripts, each
//! with the kinds of its arguments: a script never passes an address, and never
//! sees one of the game's handles, only numbers that stand for them ([`Names`]).
//! The server may ask for the same things without waiting ([`order`]).

use std::cell::RefCell;
use std::collections::{BTreeSet, HashMap, VecDeque};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc::{SyncSender, sync_channel};
use std::sync::{Condvar, LazyLock, Mutex};
use std::time::{Duration, Instant};

use super::appearance::{Dress, Look, capture, outfit_from, outfit_text};
use super::network;
use super::replica::{Aligned, Cells, Game, Handle, N, Surroundings, World, WorldCar, bits, go_to, past, xy};

/// Name for scripts, hash, arguments, result.
///
/// Arguments: `e` entity, `v` place, `f` number, `i` whole number, `h` a name's
/// hash, `m` a model's key, `b` yes or no; `0` `1` `2` those numbers, `F` -1.0
/// and `K` 1000.0 as they are. Result: `n` none (a change, refused on the
/// other players), `a` an amount (whole or not, as the game gives it), else
/// one of the same letters.
type Call = (&'static str, u64, &'static str, char);
#[rustfmt::skip]
const TABLE: &[Call] = &[
    // entities
    ("GetEntityModel", 0x6DEF2C9A2589560C, "e", 'm'),
    ("GetEntityMaxHealth", 0x92E8F3C3EA28A89F, "e", 'i'),
    ("SetEntityMaxHealth", 0x7A68274AE9918309, "ei", 'n'),
    ("GetEntityVelocity", 0x27306B56B7FA2D4E, "e0", 'v'),
    ("SetEntityVelocity", 0x91692E90E3664484, "ev", 'n'),
    ("SetEntityAngularVelocity", 0x6C024422F1CAC1EA, "ev", 'n'),
    ("GetEntityRotation", 0x3CD34B701F635079, "e2", 'v'),
    ("SetEntityRotation", 0x0121BBE16337CEB2, "ev21", 'n'),
    ("GetEntityType", 0x5B994B1F68096953, "e", 'i'),
    ("GetEntityPopulationType", 0x492847A4521D779D, "e", 'i'),
    ("IsEntityAMissionEntity", 0xB24B442EEC7E6F09, "e", 'b'),
    ("IsEntityAttached", 0x40A63F48119529C5, "e", 'b'),
    ("SetEntityInvincible", 0x3BD903475A3C78C9, "eb", 'n'),
    ("SetEntityVisible", 0x7CD027BC15860A21, "eb0", 'n'),
    ("ResetEntityAlpha", 0xB88626548BB4610B, "e", 'n'),
    ("FreezeEntityPosition", 0x294E68AB82610485, "eb", 'n'),
    ("SetEntityCollision", 0xF6BAC47309907DF6, "ebb", 'n'),
    ("SetEntityAsMissionEntity", 0xF7D1A79123E63D77, "e11", 'n'),
    ("PlaceEntityOnGroundProperly", 0x6188D2D66A786EC4, "e0", 'b'),
    ("HasEntityBeenDamagedByEntity", 0xEEBC537984918413, "ee1", 'b'),
    ("ClearEntityLastDamageEntity", 0xB23102F044E65382, "e", 'n'),
    ("HasCollisionLoadedAroundEntity", 0xAD4630A3414E9FF6, "e", 'b'),
    ("RequestCollisionAtCoord", 0x9D5FCC36F5C8DF0E, "v", 'x'),
    // characters
    ("IsPedJumping", 0xFF5F4068312543A6, "e", 'b'),
    ("IsPedClimbing", 0xB74019DCAC1734B0, "e", 'b'),
    ("IsPedDucking", 0x4A3A181499F79EF6, "e", 'b'),
    ("IsPedRagdoll", 0xA7E3A4AAB81B1688, "e", 'b'),
    ("IsPedShooting", 0x32F80E5ECB9E97D7, "e", 'b'),
    ("IsPedSprinting", 0xD3F03E97A81BA832, "e", 'b'),
    ("GetPedStamina", 0x76C5574A88A5E358, "e", 'a'),
    ("GetPedMaxStamina", 0x49EC11AA34BD501D, "e", 'a'),
    ("ResetPedStamina", 0x38FC39F2C9AEC500, "e", 'n'),
    ("GetPedArmour", 0x6FC6758E4241EB7C, "e", 'a'),
    ("GetPedArmourInSlot", 0x8A0D044446E8FB87, "ei", 'a'),
    ("GetPedMaxArmourInSlot", 0x9B2B5774602469A3, "ei", 'a'),
    ("IsPedAimingFromCover", 0x95CCFF1AC6674ED8, "e", 'b'),
    ("IsPedGoingIntoCover", 0xC81A652A609A243A, "e", 'b'),
    ("IsPedSittingInAnyVehicle", 0x124601077D955A79, "e", 'b'),
    ("IsPedInVehicle", 0xD86446245C11B5F8, "ee0", 'b'),
    ("GetVehiclePedIsIn", 0xE5D157829F6B52FE, "eb", 'e'),
    ("GetJackTarget", 0x6042CBD2AB795862, "e", 'e'),
    ("GetPedMoney", 0x45784518C096EBA4, "e", 'i'),
    ("SetPedMoney", 0x797B3E4A563769F1, "ei", 'n'),
    ("SetPedCanRagdoll", 0xA95AB1D54ED7C88F, "eb", 'n'),
    ("SetPedCanRagdollFromPlayerImpact", 0x16F545DA2066C11A, "eb", 'n'),
    ("TaskJump", 0xFB1F984EF51BF79E, "e0", 'n'),
    ("TaskClimb", 0xBCAEED0E7626033D, "e0", 'n'),
    ("TaskDuck", 0x679453DC5EB4A040, "ei", 'n'),
    ("TaskKnockedOut", 0xF5B6A5D706FBD80F, "ei0", 'n'),
    ("TaskEnterVehicle", 0xB92F63573DF1AF55, "eeiifi", 'n'),
    ("TaskWarpPedIntoVehicle", 0xEE3A097B6582F6EB, "eei", 'n'),
    ("SetPedIntoVehicle", 0x61E3F9C208A4F29D, "eei", 'n'),
    ("ClearPedTasks", 0xE9500D321E10C3ED, "e00", 'n'),
    ("ClearPedTasksImmediately", 0x834CDF67555CB075, "e00", 'n'),
    ("SetBlockingOfNonTemporaryEvents", 0x9268240B607556B2, "eb", 'n'),
    ("SetPedKeepTask", 0xF043FD1068E2C789, "eb", 'n'),
    ("SetPedDesiredMoveBlendRatio", 0x8E96ED3AE167D537, "ef", 'n'),
    ("SetPedMinMoveBlendRatio", 0x966C42A658E1B4E8, "ef", 'n'),
    ("ClearPedMinMoveBlendRatio", 0xE15FC0E50D632A34, "e", 'n'),
    ("SetPedFleeAttributes", 0x837128368F5D2EEC, "eib", 'n'),
    ("GetPedRelationshipGroupHash", 0x9D26A0FB82422FB7, "e", 'h'),
    ("SetPedRelationshipGroupHash", 0x7D62226D37F58B53, "eh", 'n'),
    ("SetRelationshipBetweenGroups", 0xC8A5C85240DA1476, "ihh", 'x'),
    ("IsAnySpeechPlaying", 0xA05C61368D6F8DCA, "e", 'b'),
    ("StopCurrentPlayingSpeech", 0x907E26F2862D0F19, "e0", 'n'),
    ("IsPedRunningMobilePhoneTask", 0x7D0DA88AD501AD08, "e0", 'b'),
    ("IsSpecialAbilityActive", 0x82569A0F4E9DDC34, "e0", 'b'),
    ("SetSpecialAbilityDisabled", 0x10FE878A519C8447, "e0b", 'n'),
    // weapons
    ("IsPedArmed", 0xF5C1568E3496F097, "ei", 'b'),
    ("GetSelectedPedWeapon", 0x5EBD4F93250CD485, "e", 'h'),
    ("SetCurrentPedWeapon", 0xAB6883F352096D4D, "eh10000", 'n'),
    // vehicles
    ("IsVehicleSeatFree", 0x355B131B1FAD3E4E, "ei", 'b'),
    ("GetVehicleBodyHealth", 0x81CC3E91BDEEC47A, "e", 'f'),
    ("SetVehicleBodyHealth", 0x0D73985FAA33551B, "ef", 'n'),
    ("GetVehicleEngineHealth", 0xBC4DDF7E6F240053, "e", 'f'),
    ("SetVehicleEngineHealth", 0x74B9AB107423A466, "ef", 'n'),
    // The tank never goes under this part of itself (0..1), and is filled up to it at once.
    ("SetVehicleMinFuelLevel", 0x6B5AE56CDDA2D72A, "ef", 'n'),
    // What the tank holds, a part of it (0..1).
    ("SetVehicleFuelLevel", 0x27AF2B2CB362AC7B, "ef", 'n'),
    // (on, at once, never by itself again): the game's usual order for this function, not read in its code.
    ("SetVehicleEngineOn", 0x3465D18749B305EB, "ebbb", 'n'),
    ("SetVehicleFixed", 0x562E51A9867EED7D, "e", 'n'),
    ("SetVehicleDirtLevel", 0x116EA2F58A73CB9F, "ef", 'n'),
    ("IsVehicleDoorOpen", 0xC3856EF8851E6EEB, "ei", 'b'),
    ("IsVehicleDoorDamaged", 0xFD52CBFD168644A9, "ei", 'b'),
    ("SetVehicleDoorOpen", 0x5B98DBEDAAF31C6D, "ei00", 'n'),
    ("SetVehicleDoorShut", 0xE02F15F695C3DB46, "ei0", 'n'),
    ("SetVehicleDoorBroken", 0x5E39287F699930DF, "ei1", 'n'),
    ("IsVehicleTyreBurst", 0x0522993D57192214, "ei0", 'b'),
    ("SetVehicleTyreBurst", 0x7EBEF0D1E7E88C8D, "ei0K", 'n'),
    ("IsVehicleWindowIntact", 0xC1FA4ED3F186EF59, "ei", 'b'),
    ("RemoveVehicleWindow", 0xEA0D220E8BA0EA5D, "ei", 'n'),
    // objects
    ("HasObjectBeenBroken", 0xB633BC1D754048F3, "e0", 'b'),
    ("DamageObjectFragment", 0x406466F555530CC3, "ei", 'n'),
    // models
    ("RequestModel", 0x9DB903CF05D701C5, "m0", 'x'),
    ("HasModelLoaded", 0x622A2E49ED7C4747, "m", 'b'),
    ("GetVehicleModelFromSpec", 0x745232A5EAF4CDBF, "h", 'm'),
    // map icons
    ("DoesBlipExist", 0xBF7F4C4E327D05E8, "m", 'b'),
    ("SetBlipScale", 0x84D05DA82C78BBE9, "mf", 'b'),
    ("SetBlipSprite", 0xF812ADA38B08B2CD, "mh1", 'x'),
    ("GetBlipFromEntity", 0x4292902F92D3BE57, "e", 'm'),
    // the world and the player
    ("GetClockHours", 0x3D4E6E6637D30DF7, "", 'i'),
    ("GetClockMinutes", 0x47DC2440B1E9DDCE, "", 'i'),
    ("IsAimCamActive", 0x46F61F889670BA90, "", 'b'),
    ("GetGameplayCamRot", 0xA7D6A859FDAD2D4A, "2", 'v'),
    ("ResetGameplayCamera", 0x95941094E5DD8264, "", 'x'),
    ("IsCinematicCamRendering", 0xCE552407408387F8, "", 'b'),
    ("SetStuntJumpsCanTrigger", 0x58B086DFD377A745, "b", 'x'),
    ("SetMaxWantedLevel", 0x11DC91E6D75B42D3, "i", 'x'),
    ("SetPoliceIgnorePlayer", 0x3CDC5451252F7504, "eb", 'n'),
    ("CancelAllPoliceReports", 0x898F4E904B06F050, "", 'x'),
    ("ClearAreaOfPeds", 0x13EF4B1E67AE2185, "vf0", 'x'),
    ("DisableVehicleDistantLights", 0x2E0E737BE23808C2, "b", 'x'),
    ("DisableControlAction", 0xF863094301664992, "0h1", 'x'),
    ("IsControlJustPressed", 0xE224B6D0A7FBE8EF, "0h", 'b'),
];
static HANDLERS: [AtomicUsize; TABLE.len()] = [const { AtomicUsize::new(0) }; TABLE.len()];

pub(super) fn wanted() -> impl Iterator<Item = u64> {
    TABLE.iter().map(|c| c.1)
}
pub(super) fn install(hits: &[super::scan::Hit], base: usize) {
    let mut missing = Vec::new();
    for (i, (name, hash, ..)) in TABLE.iter().enumerate() {
        let mut of = hits.iter().filter(|h| h.hash == *hash);
        match (of.next(), of.next()) {
            (Some(hit), None) => HANDLERS[i].store(base + hit.start, Ordering::Release),
            _ => missing.push(*name),
        }
    }
    tracing::info!(found = TABLE.len() - missing.len(), missing = missing.join(" "), "VIEngine Lua: the game's functions for scripts");
}
/// `name hash arguments result` a line, for the Lua side to make its functions.
pub(super) fn listing() -> String {
    TABLE.iter().map(|(name, hash, args, result)| format!("{name} {} {args}- {result}\n", *hash as i64)).collect()
}
pub(super) fn found(name: &str) -> bool {
    handler(name).is_some()
}
pub(super) fn handler(name: &str) -> Option<usize> {
    let i = TABLE.iter().position(|c| c.0 == name)?;
    Some(HANDLERS[i].load(Ordering::Acquire)).filter(|&address| address != 0)
}

pub(super) fn joaat(name: &str) -> u32 {
    let mut h = 0u32;
    for b in name.bytes() {
        h = h.wrapping_add(u32::from(b.to_ascii_lowercase()));
        h = h.wrapping_add(h << 10);
        h ^= h >> 6;
    }
    h = h.wrapping_add(h << 3);
    h ^= h >> 11;
    h.wrapping_add(h << 15)
}
/// A model's key from its name, as the game keys them (MurmurHash3 x64 128, its low half).
pub(super) fn model_key(name: &str) -> u64 {
    const C1: u64 = 0x87c3_7b91_1142_53d5;
    const C2: u64 = 0x4cf5_ad43_2745_937f;
    let word = |b: &[u8]| b.iter().rev().fold(0u64, |v, x| (v << 8) | u64::from(*x));
    let fmix = |mut k: u64| {
        k ^= k >> 33;
        k = k.wrapping_mul(0xff51_afd7_ed55_8ccd);
        k ^= k >> 33;
        k = k.wrapping_mul(0xc4ce_b9fe_1a85_ec53);
        k ^ (k >> 33)
    };
    let one = |k: u64| k.wrapping_mul(C1).rotate_left(31).wrapping_mul(C2);
    let two = |k: u64| k.wrapping_mul(C2).rotate_left(33).wrapping_mul(C1);
    let name = name.to_ascii_lowercase();
    let (mut h1, mut h2) = (0u64, 0u64);
    let blocks = name.as_bytes().chunks_exact(16);
    let tail = blocks.remainder();
    for b in blocks {
        h1 = (h1 ^ one(word(&b[..8]))).rotate_left(27).wrapping_add(h2).wrapping_mul(5).wrapping_add(0x52dc_e729);
        h2 = (h2 ^ two(word(&b[8..]))).rotate_left(31).wrapping_add(h1).wrapping_mul(5).wrapping_add(0x3849_5ab5);
    }
    if tail.len() > 8 {
        h2 ^= two(word(&tail[8..]));
    }
    h1 ^= one(word(&tail[..tail.len().min(8)]));
    let n = name.len() as u64;
    (h1, h2) = (h1 ^ n, h2 ^ n);
    h1 = h1.wrapping_add(h2);
    h2 = h2.wrapping_add(h1);
    fmix(h1).wrapping_add(fmix(h2))
}

// --- from the scripts' thread to the game's --------------------------------------------------------

struct Job {
    op: String,
    args: String,
    reply: Option<SyncSender<Option<String>>>,
}
#[derive(Default)]
struct Jobs {
    waiting: VecDeque<Job>,
    /// The session ended: what scripts changed is put back.
    ended: bool,
}
static JOBS: LazyLock<Mutex<Jobs>> = LazyLock::new(Default::default);
static MORE: Condvar = Condvar::new();
static ANY: AtomicBool = AtomicBool::new(false);
/// When the game's thread last looked here (ms of [`EPOCH`], 0 never).
static SERVED: AtomicU64 = AtomicU64::new(0);
static EPOCH: LazyLock<Instant> = LazyLock::new(Instant::now);
/// No damage from the other players either.
pub(super) static INVINCIBLE: AtomicBool = AtomicBool::new(false);
/// This player died and has not chosen where to come back (`HoldRespawn`). The game brings its character
/// back by itself: until then it is hidden, frozen, and told as dead to the scripts and to the others.
pub(super) static HELD: AtomicBool = AtomicBool::new(false);
/// This player's stamina and armour as the game says them, read on its thread every 100 ms
/// ([`Hand::each_frame`]): a script reads them without waiting. Each call of a script to the game
/// held the one Lua thread for a game frame: VIMPHealth's seven reads four times a second held the
/// minimap and the menus back (user test 2026-12-18 11:35: the minimap very slow, not smooth).
static VITALS: Mutex<Option<(Instant, String)>> = Mutex::new(None);

/// `stamina most armour slot0 most0 slot1 most1`, `nil` for what the game did not say; `None` when
/// not read in the last second.
pub(super) fn vitals() -> Option<String> {
    let v = VITALS.lock().unwrap_or_else(|e| e.into_inner());
    v.as_ref().filter(|(at, _)| at.elapsed() < Duration::from_secs(1)).map(|(_, text)| text.clone())
}

/// On the game's thread: the reads of [`vitals`].
fn read_vitals(ped: Handle) {
    let read = |name: &str, extra: &[u64]| -> String {
        let Some(i) = TABLE.iter().position(|c| c.0 == name) else { return "nil".to_owned() };
        let mut cells = ped.to_vec();
        cells.extend_from_slice(extra);
        raw(i, &cells).and_then(|c| amount(c[0] as u32)).map_or_else(|| "nil".to_owned(), |v| v.to_string())
    };
    let text = [
        read("GetPedStamina", &[]),
        read("GetPedMaxStamina", &[]),
        read("GetPedArmour", &[]),
        read("GetPedArmourInSlot", &[0]),
        read("GetPedMaxArmourInSlot", &[0]),
        read("GetPedArmourInSlot", &[1]),
        read("GetPedMaxArmourInSlot", &[1]),
    ]
    .join(" ");
    *VITALS.lock().unwrap_or_else(|e| e.into_inner()) = Some((Instant::now(), text));
}

/// The vehicle this player is in, read as the [`vitals`] are.
static DRIVE: Mutex<Option<(Instant, String)>> = Mutex::new(None);

/// `speed engine fuel driver`: metres a second, 0..1, 0..1 (`nil` without a tank), 1 for the driver.
/// `None` on foot, or when not read in the last second.
pub(super) fn drive() -> Option<String> {
    let v = DRIVE.lock().unwrap_or_else(|e| e.into_inner());
    v.as_ref().filter(|(at, _)| at.elapsed() < Duration::from_secs(1)).map(|(_, text)| text.clone())
}

/// This player's heading and the model of the vehicle they are in (0 on foot), read as the [`vitals`] are. The
/// minimap on foot and VIMPGuard each second waited for the game for these, 120 to 250 ms with every script
/// held (logs of 2026-12-19).
static OWN: Mutex<Option<(Instant, f32, u64)>> = Mutex::new(None);

pub(super) fn own_heading() -> Option<f32> {
    own().map(|o| o.1)
}
pub(super) fn own_vehicle_model() -> Option<u64> {
    own().map(|o| o.2)
}
fn own() -> Option<(Instant, f32, u64)> {
    (*OWN.lock().unwrap_or_else(|e| e.into_inner())).filter(|(at, ..)| at.elapsed() < Duration::from_secs(1))
}

fn read_own(g: &mut impl Game, me: Surroundings, now: Instant) {
    let mut own = OWN.lock().unwrap_or_else(|e| e.into_inner());
    if own.is_some_and(|(at, ..)| now.saturating_duration_since(at) < Duration::from_millis(12)) {
        return;
    }
    let Some(heading) = g.float(N::Heading, &me.ped) else { return };
    let model = me.car.and_then(|car| g.call(N::Model, &car)).map_or(0, |c| c[0]);
    *own = Some((now, heading, model));
}

/// On the game's thread: the reads of [`drive`].
fn read_drive(g: &mut impl Game, me: Surroundings) {
    let text = me.car.and_then(|car| {
        let speed = g.vector(N::Velocity, &[car[0], car[1], 0])?.iter().map(|x| x * x).sum::<f32>().sqrt();
        let part = |v: Option<f32>| v.map_or_else(|| "nil".to_owned(), |v| v.clamp(0., 1.).to_string());
        // The worse of the engine and the body (a wrecked front with a smoking engine left the engine one at full: user
        // test 2026-12-18); a value above 1 is taken as out of 1000. The raw values are logged now and then.
        let (motor, body) = (g.float(N::EngineHealth, &car), g.float(N::BodyHealth, &car));
        let unit = |v: f32| if v > 1. { v / 1000. } else { v };
        let worst = match (motor, body) {
            (Some(m), Some(b)) => Some(unit(m).min(unit(b))),
            (m, b) => m.or(b).map(unit),
        };
        let engine = part(worst);
        // Two results: what all its tanks can hold, then what is in them (read in the title's code).
        let mut tank = Aligned([0f32; 8]);
        let at = tank.0.as_mut_ptr() as u64;
        g.call(N::PetrolLevel, &[car[0], car[1], at, at + 16]);
        let (holds, has) = (tank.0[0], tank.0[4]);
        // Every 5 s, and at once in another vehicle: no fuel icon means its tanks hold 0 (user test 2026-12-19).
        static LOGGED: Mutex<Option<(Instant, Handle)>> = Mutex::new(None);
        {
            let mut last = LOGGED.lock().unwrap_or_else(|e| e.into_inner());
            if last.is_none_or(|(t, c)| c != car || t.elapsed() > Duration::from_secs(5)) {
                *last = Some((Instant::now(), car));
                tracing::info!(?motor, ?body, tank_holds = holds, tank_has = has, "VIEngine drive: engine, body and fuel of this vehicle");
            }
        }
        let fuel = part((holds > 0. && has.is_finite()).then(|| has / holds));
        let driver = g.entity(N::SeatPed, &[car[0], car[1], u64::from(u32::MAX)]) == Some(me.ped);
        Some(format!("{speed} {engine} {fuel} {}", u8::from(driver)))
    });
    *DRIVE.lock().unwrap_or_else(|e| e.into_inner()) = text.map(|text| (Instant::now(), text));
}

fn jobs() -> std::sync::MutexGuard<'static, Jobs> {
    JOBS.lock().unwrap_or_else(|e| e.into_inner())
}
fn push(job: Job) -> bool {
    let mut q = jobs();
    if q.waiting.len() >= 512 {
        return false;
    }
    q.waiting.push_back(job);
    ANY.store(true, Ordering::Release);
    drop(q);
    MORE.notify_one();
    true
}
fn millis() -> u64 {
    EPOCH.elapsed().as_millis() as u64 + 1
}

/// A script's call, and its answer. Nothing at once while the game does not
/// run its scripts (loading, its own menu).
pub(super) fn ask(op: &str, args: &str) -> Option<String> {
    // The model request only publishes atomics. Do not wait on a paused game thread.
    if op == "character" { return request_character(args.split('|').next().unwrap_or("")); }
    if op == "owncharacter" { return Some((super::characters::body::current() as i64).to_string()); }
    if op == "changing" { return yes(super::characters::body::changing()); }
    if op == "queuecar" {
        return yes(!args.is_empty() && args.len() <= 128 && !args.contains('|') &&
            push(Job { op: "spawn".to_owned(), args: args.to_owned(), reply: None }));
    }
    let served = SERVED.load(Ordering::Acquire);
    // The game's thread has not served for a while (its pause, VIMP's own menu, a loading): no answer at
    // once. With 500 ms here, a paused game that still ran a script now and then held every resource's
    // thread 250 ms a call, and VIMP's menu was drawn by halves, its map in jerks (user test 2026-12-18 12:19).
    if served == 0 || millis().saturating_sub(served) > 150 {
        return None;
    }
    let (reply, answer) = sync_channel(1);
    if !push(Job { op: op.to_owned(), args: args.to_owned(), reply: Some(reply) }) {
        return None;
    }
    answer.recv_timeout(Duration::from_millis(250)).ok().flatten()
}

/// The server's own order, `["op","a|b"]`.
pub(super) fn order(json: &str) -> bool {
    let Some((op, args)) = json.strip_prefix("[\"").and_then(|v| v.strip_suffix("\"]")).and_then(|v| v.split_once("\",\"")) else {
        return false;
    };
    let plain = |v: &str| v.len() <= 4096 && !v.contains(['"', '\\', '\n']);
    plain(op) && plain(args) && push(Job { op: op.to_owned(), args: args.to_owned(), reply: None })
}

pub(super) fn session_ended() {
    let mut q = jobs();
    *q = Jobs { waiting: VecDeque::new(), ended: true };
    ANY.store(true, Ordering::Release);
}

// --- on the game's thread ----------------------------------------------------------------------------

/// The numbers scripts know the game's entities by. A player's character is
/// its id plus one, the rest counts from [`FIRST`].
#[derive(Default)]
struct Names {
    next: i64,
    of: HashMap<i64, Handle>,
    by: HashMap<Handle, i64>,
    order: VecDeque<i64>,
}
const FIRST: i64 = 0x1_0000;
impl Names {
    fn give(&mut self, e: Handle) -> i64 {
        if let Some(&n) = self.by.get(&e) {
            return n;
        }
        let n = FIRST + self.next;
        self.next += 1;
        self.of.insert(n, e);
        self.by.insert(e, n);
        self.order.push_back(n);
        if self.order.len() > 8192
            && let Some(old) = self.order.pop_front()
            && let Some(e) = self.of.remove(&old)
        {
            self.by.remove(&e);
        }
        n
    }
}

#[derive(Default)]
struct Respawn {
    verify: Option<(Instant, Instant)>,
    at: Option<([f32; 3], f32)>,
    dead: bool,
    alive: Option<Instant>,
    /// `HoldRespawn(true)`: the player comes back only when the script lets them.
    hold: bool,
    /// The characters hidden and frozen meanwhile.
    kept: Vec<Handle>,
}
#[derive(Default)]
struct Hand {
    names: Names,
    blips: Vec<u64>,
    /// Controls held back each frame; `*` all of them.
    blocked: BTreeSet<String>,
    respawn: Respawn,
    wear: Option<(Vec<(u32, u32)>, Dress)>,
    /// Changes of this player's character to undo when the session ends.
    changed: BTreeSet<&'static str>,
    /// What the scripts asked for this player's character, given back after a held respawn.
    frozen: bool,
    unseen: bool,
    /// The staff's own character is shown see-through while unseen; the others that scripts hid (an invisible
    /// member of the staff), kept hidden each frame, and those to show again.
    ghost: bool,
    hidden: BTreeSet<Handle>,
    shown_again: Vec<Handle>,
    looked: Option<Instant>,
    /// The last character of this player seen alive: a new one reads 0 health for a moment, which is no death.
    seen_alive: Option<Handle>,
}
thread_local! {
    static HAND: RefCell<Hand> = RefCell::default();
    static WINDOW: RefCell<(Option<Instant>, Duration)> = const { RefCell::new((None, Duration::ZERO)) };
}

/// Calls entry `i` of [`TABLE`].
fn raw(i: usize, args: &[u64]) -> Option<Cells> {
    let handler = HANDLERS[i].load(Ordering::Acquire);
    if handler == 0 {
        return None;
    }
    let out = super::characters::native(handler, args);
    if out.is_none() {
        HANDLERS[i].store(0, Ordering::Release);
        tracing::error!(name = TABLE[i].0, "VIEngine Lua: the game's function faulted, it is off until the game restarts");
    }
    out
}

/// Answers the scripts. Called often; when one is calling, stays a moment for
/// its next call, two milliseconds in eight at most.
pub(super) fn serve(now: Instant) {
    SERVED.store(millis(), Ordering::Release);
    HAND.with_borrow_mut(|hand| {
        super::replica::with_world(|g, world, me| {
            if me.ped[0] != 0 {
                hand.each_frame(g, me, now);
            }
            if !ANY.load(Ordering::Acquire) {
                return;
            }
            let left = WINDOW.with_borrow_mut(|(start, used)| {
                if past(*start, now, 8) {
                    (*start, *used) = (Some(now), Duration::ZERO);
                }
                Duration::from_millis(2).saturating_sub(*used)
            });
            let began = Instant::now();
            while began.elapsed() < left {
                let mut q = jobs();
                if std::mem::take(&mut q.ended) {
                    drop(q);
                    hand.put_back(g, me);
                    continue;
                }
                if q.waiting.is_empty() {
                    q = MORE.wait_timeout(q, Duration::from_micros(300)).unwrap_or_else(|e| e.into_inner()).0;
                }
                let Some(job) = q.waiting.pop_front() else {
                    ANY.store(q.ended, Ordering::Release);
                    break;
                };
                drop(q);
                let args: Vec<&str> = if job.args.is_empty() { vec![] } else { job.args.split('|').collect() };
                let answer = hand.run(g, world, me, &mut raw, &job.op, &args);
                if let Some(reply) = job.reply {
                    let _ = reply.try_send(answer);
                }
            }
            WINDOW.with_borrow_mut(|w| w.1 += began.elapsed());
        });
    });
}

type Raw<'a> = &'a mut dyn FnMut(usize, &[u64]) -> Option<Cells>;
fn real(v: &str) -> Option<f32> {
    v.trim().parse::<f32>().ok().filter(|v| v.is_finite() && v.abs() < 1e7)
}
/// A vehicle's model, from its number, its name or its spec's.
fn vehicle_model(g: &mut impl Game, name: &str) -> u64 {
    if let Some(key) = whole(name) {
        return key as u64;
    }
    let spec = if name.ends_with("_spec") { name.to_owned() } else { format!("{name}_base_spec") };
    match g.call(N::SpecModel, &[u64::from(joaat(&spec))]).map_or(0, |c| c[0]) {
        0 => model_key(name.split("_base_spec").next().unwrap_or(name)),
        key => key,
    }
}

fn whole(v: &str) -> Option<i64> {
    v.parse::<i64>().ok().or_else(|| v.parse::<f64>().ok().filter(|f| f.is_finite() && f.abs() < 9e15).map(|f| f as i64))
}
fn place(v: &str) -> Option<[f32; 3]> {
    let mut of = v.split_whitespace().map(real);
    Some([of.next()??, of.next()??, of.next()??]).filter(|p| p.iter().all(|x| x.abs() < 100_000.))
}
fn hash(v: &str) -> u32 {
    match v.strip_prefix("0x").map(|x| u32::from_str_radix(x, 16)) {
        Some(Ok(h)) => h,
        _ => whole(v).map_or_else(|| joaat(v), |n| n as u32),
    }
}
fn request_character(name: &str) -> Option<String> {
        let model = match whole(name) {
            Some(key) => key as u64,
            None if name.is_empty() => 0,
            None if name == "female" => 0x359C_45C3_DC9C_9E9C,
            None if name == "male" => 0x6F4A_92E7_7592_F563,
            None => model_key(name),
        };
        super::characters::body::choose(model);
        yes(true)
}
fn yes(v: bool) -> Option<String> {
    Some(if v { "1" } else { "0" }.to_owned())
}
fn three(v: [f32; 3]) -> String {
    format!("{} {} {}", v[0], v[1], v[2])
}

impl Hand {
    fn entity(&self, world: &World, me: Surroundings, v: &str) -> Option<Handle> {
        match whole(v)? {
            n @ 1..FIRST => {
                let id = (n - 1) as u32;
                if network::player_id() == Some(id) { Some(me.ped).filter(|p| p[0] != 0) } else { world.character(id) }
            }
            n => self.names.of.get(&n).copied(),
        }
    }
    fn name(&mut self, world: &World, me: Surroundings, e: Handle) -> i64 {
        if e[0] == 0 {
            return 0;
        }
        if e == me.ped {
            return network::player_id().map_or(0, |id| i64::from(id) + 1);
        }
        world.player_of(e).map_or_else(|| self.names.give(e), |id| i64::from(id) + 1)
    }

    /// Until the script lets this player come back: not seen, not hurt, not moving.
    fn keep_away(&mut self, g: &mut impl Game, ped: Handle) {
        if !self.respawn.kept.contains(&ped) {
            self.respawn.kept.push(ped);
        }
        g.call(N::Visible, &[ped[0], ped[1], 0, 0]);
        g.call(N::Invincible, &[ped[0], ped[1], 1]);
        // The change of character moves them itself.
        if !super::characters::body::changing() {
            g.call(N::FreezePosition, &[ped[0], ped[1], 1]);
        }
    }

    fn let_back(&mut self, g: &mut impl Game) {
        for ped in std::mem::take(&mut self.respawn.kept) {
            if !g.alive(ped) { continue; }
            g.call(N::FreezePosition, &[ped[0], ped[1], u64::from(self.frozen)]);
            g.call(N::Invincible, &[ped[0], ped[1], u64::from(INVINCIBLE.load(Ordering::Relaxed))]);
            g.call(N::Visible, &[ped[0], ped[1], 1, 0]);
        }
        HELD.store(false, Ordering::Relaxed);
    }

    /// Off: the player comes back at the next frames, once the game has its character alive.
    fn hold_respawn(&mut self, on: bool) {
        if on != self.respawn.hold {
            tracing::info!(on, "VIEngine scripts: this player's respawn is held");
        }
        self.respawn.hold = on;
        if on {
            HELD.store(true, Ordering::Relaxed);
        } else if self.respawn.kept.is_empty() {
            HELD.store(false, Ordering::Relaxed);
        }
    }

    /// What lasts: blocked controls, an outfit being put on, the place to come back at.
    /// An invisible member of the staff: hidden for the others here (a script hid their copy: the game or the
    /// replication would show it again), see-through for the member of the staff themselves.
    fn unseen_tick(&mut self, g: &mut impl Game, me: Surroundings) {
        self.show_again(g);
        self.hidden.retain(|&e| g.alive(e));
        for e in self.hidden.clone() {
            g.call(N::Alpha, &[e[0], e[1], 0, 0]);
            g.call(N::ScriptVisible, &[e[0], e[1], 0]);
            g.call(N::Visible, &[e[0], e[1], 0, 0]);
        }
        if self.respawn.kept.contains(&me.ped) {
            return;
        }
        if self.unseen {
            g.call(N::Visible, &[me.ped[0], me.ped[1], 1, 0]);
            g.call(N::Alpha, &[me.ped[0], me.ped[1], 90, 0]);
            self.ghost = true;
        } else if std::mem::take(&mut self.ghost) {
            g.call(N::ResetAlpha, &me.ped);
        }
    }

    fn show_again(&mut self, g: &mut impl Game) {
        for e in std::mem::take(&mut self.shown_again) {
            if g.alive(e) {
                g.call(N::ResetAlpha, &e);
                g.call(N::ScriptVisible, &[e[0], e[1], 1]);
                g.call(N::Visible, &[e[0], e[1], 1, 0]);
            }
        }
    }

    fn each_frame(&mut self, g: &mut impl Game, me: Surroundings, now: Instant) {
        for control in &self.blocked {
            if control == "*" {
                g.call(N::BlockControls, &[0]);
            } else {
                g.call(N::BlockControl, &[0, u64::from(hash(control)), 1]);
            }
        }
        read_own(g, me, now);
        if !past(self.looked, now, 100) {
            return;
        }
        self.looked = Some(now);
        read_vitals(me.ped);
        read_drive(g, me);
        self.unseen_tick(g, me);
        if let Some((want, dress)) = &mut self.wear
            && dress.step(g, me.ped, want, now)
        {
            self.wear = None;
        }
        // Where the scripts say, else where the server makes its players appear.
        let to = self.respawn.at.or_else(network::server_spawn);
        let dead = g.truth(N::Dead, &me.ped) || g.int(N::Health, &me.ped).is_some_and(|hp| hp <= 0);
        if !dead {
            self.seen_alive = Some(me.ped);
        } else if self.seen_alive.is_some_and(|ped| ped != me.ped) {
            return;
        }
        if self.respawn.hold && !dead {
            self.respawn.dead = true;
            if past(Some(*self.respawn.alive.get_or_insert(now)), now, 700) {
                self.keep_away(g, me.ped);
            }
            return;
        }
        let Some((at, heading)) = to else {
            if !dead && !self.respawn.hold { self.let_back(g); }
            return;
        };
        let r = &mut self.respawn;
        if dead {
            g.call(N::AskCollision, &[xy(at[0], at[1]), bits(at[2])]);
            (r.dead, r.alive, r.verify) = (true, None, None);
            return;
        }
        if super::characters::body::changing() { return; }
        if r.dead {
            if !past(Some(*r.alive.get_or_insert(now)), now, 700) { return; }
            (r.dead, r.alive, r.verify) = (false, None, Some((now, now)));
        } else if let Some((start, last)) = r.verify {
            // The title may finish its own relocation after our first placement.
            if past(Some(start), now, 4000) || me.car.is_some() {
                r.verify = None;
                return;
            }
            if !past(Some(last), now, 600) { return; }
            r.verify = Some((start, now));
            let Some(p) = g.vector(N::Coords, &[me.ped[0], me.ped[1], 0]) else { return };
            if (p[0]-at[0]).hypot(p[1]-at[1]) < 30. && p[2] >= at[2] - 0.75 && p[2] < at[2] + 8. { return; }
        } else {
            return;
        }
        g.call(N::AskCollision, &[xy(at[0], at[1]), bits(at[2])]);
        g.push(me.ped, [0.; 3]);
        g.place(me.ped, [at[0], at[1], at[2] + 1.], heading);
        // Placed first, then seen again.
        self.let_back(g);
    }

    fn put_back(&mut self, g: &mut impl Game, me: Surroundings) {
        INVINCIBLE.store(false, Ordering::Relaxed);
        (self.frozen, self.unseen) = (false, false);
        self.let_back(g);
        for e in std::mem::take(&mut self.hidden) {
            if g.alive(e) { self.shown_again.push(e); }
        }
        self.show_again(g);
        if std::mem::take(&mut self.ghost) && me.ped[0] != 0 {
            g.call(N::ResetAlpha, &me.ped);
        }
        for blip in std::mem::take(&mut self.blips) {
            remove_blip(g, blip);
        }
        for name in std::mem::take(&mut self.changed) {
            let on = u64::from(matches!(name, "SetEntityVisible" | "SetEntityCollision"));
            if let Some(i) = TABLE.iter().position(|c| c.0 == name)
                && me.ped[0] != 0
            {
                raw(i, &[me.ped[0], me.ped[1], on, if name == "SetEntityCollision" { 1 } else { 0 }]);
            }
        }
        if let Some((_, mut dress)) = self.wear.take() {
            dress.release(g);
        }
        *self = Hand::default();
    }

    fn run(&mut self, g: &mut impl Game, world: &mut World, me: Surroundings, raw: Raw, op: &str, a: &[&str]) -> Option<String> {
        if let Some(i) = TABLE.iter().position(|c| c.0 == op) {
            return self.native(world, me, raw, i, a);
        }
        let at = |i: usize| a.get(i).copied();
        let entity = |i: usize| self.entity(world, me, at(i)?);
        // This player's vehicle, unless another player drives it.
        let own_car = || me.car.filter(|c| !world.theirs(*c));
        match op {
            "indicators" => yes(super::replica::set_indicators(g, own_car()?, me.ped, at(0)?.parse().ok()?)),
            "ownlights" => yes(super::replica::set_lights(g, own_car()?, me.ped, at(0)?.parse().ok()?)),
            "coords" => entity(0).and_then(|e| g.vector(N::Coords, &[e[0], e[1], 0])).map(three),
            "heading" => entity(0).and_then(|e| g.float(N::Heading, &e)).map(|h| h.to_string()),
            "health" => entity(0).and_then(|e| g.int(N::Health, &e)).map(|h| h.to_string()),
            "exists" => yes(entity(0).is_some_and(|e| g.alive(e))),
            "dead" => yes(entity(0).is_some_and(|e| g.truth(N::Dead, &e))),
            "place" => {
                let e = entity(0).filter(|e| !world.theirs(*e))?;
                let to = place(at(1)?)?;
                // In a vehicle they drive, the vehicle goes with them.
                let e = own_car().filter(|_| e == me.ped).unwrap_or(e);
                g.call(N::AskCollision, &[xy(to[0], to[1]), bits(to[2])]);
                g.call(N::SetCoords, &[e[0], e[1], xy(to[0], to[1]), bits(to[2]), 0, 0, 0, bits(-1.)]);
                yes(true)
            }
            "turn" => {
                let e = entity(0).filter(|e| !world.theirs(*e))?;
                let e = own_car().filter(|_| e == me.ped).unwrap_or(e);
                yes(g.call(N::SetHeading, &[e[0], e[1], bits(real(at(1)?)?)]).is_some())
            }
            "sethealth" => {
                let e = entity(0).filter(|e| !world.theirs(*e))?;
                yes(g.call(N::SetHealth, &[e[0], e[1], whole(at(1)?)?.clamp(0, 100_000) as u64, 0]).is_some())
            }
            "holdrespawn" => {
                self.hold_respawn(at(0)? == "1");
                yes(true)
            }
            "revive" => {
                self.hold_respawn(false);
                g.call(N::Resurrect, &me.ped)?;
                let full = g.int(N::MaxHealth, &me.ped).unwrap_or(200);
                yes(g.call(N::SetHealth, &[me.ped[0], me.ped[1], full as u64, 0]).is_some())
            }
            "goto" => {
                let e = entity(0).filter(|e| !world.theirs(*e))?;
                go_to(g, e, place(at(1)?)?, at(2).and_then(real).unwrap_or(1.).clamp(1., 3.));
                yes(true)
            }
            "near" => {
                let kind = whole(at(0)?).filter(|k| (1..=3).contains(k))? as u64;
                let found = g.around(place(at(1)?)?, real(at(2)?)?.clamp(0., 500.), kind, 256)?;
                let names: Vec<_> = found.into_iter().map(|e| self.name(world, me, e).to_string()).collect();
                Some(names.join(" "))
            }
            "aimed" => {
                let player = g.call(N::PlayerIndex, &[])?[0];
                for native in [N::FreeAimAt, N::TargetOf] {
                    let mut out = Aligned([0u64; 4]);
                    if g.truth(native, &[player, out.0.as_mut_ptr() as u64]) && out.0[0] != 0 {
                        return Some(self.name(world, me, [out.0[0], out.0[1]]).to_string());
                    }
                }
                Some("0".into())
            }
            "equip" => {
                let mut weapon = hash(at(0)?);
                // Holstering (user test 2026-12-18 15:40: key 1 did nothing): the game's own unarmed hash.
                if weapon == 0xA271_9263 || at(0) == Some("unarmed") {
                    weapon = g.call(N::Unarmed, &[me.ped[0], me.ped[1]]).map_or(0, |r| r[0] as u32);
                    tracing::info!(weapon = format_args!("{weapon:08X}"), "VIMP: holster, the game's unarmed weapon");
                }
                yes(weapon != 0 && g.call(N::SetWeapon, &[me.ped[0], me.ped[1], u64::from(weapon), 1, 0, 0, 0, 0]).is_some())
            }
            "give" => {
                let weapon = hash(at(0)?);
                let given = g.give(me.ped, weapon);
                if given && at(1) != Some("0") {
                    g.call(N::SetWeapon, &[me.ped[0], me.ped[1], u64::from(weapon), 1, 0, 0, 0, 0]);
                }
                yes(given)
            }
            "carmodel" => Some((vehicle_model(g, at(0)?) as i64).to_string()),
            "spawn" => {
                let name = at(0)?;
                let model = vehicle_model(g, name);
                let heading = g.float(N::Heading, &me.ped).unwrap_or(0.);
                let (at, heading) = match at(1).and_then(place) {
                    Some(p) => (p, at(2).and_then(real).unwrap_or(heading)),
                    None => {
                        let p = g.vector(N::Coords, &[me.ped[0], me.ped[1], 0])?;
                        ([p[0] - 5. * heading.sin(), p[1] + 5. * heading.cos(), p[2]], heading)
                    }
                };
                tracing::info!(name, model, ?at, "VIEngine Lua: a vehicle is asked for");
                if model == 0 {
                    return None;
                }
                world.order(WorldCar { key: None, model, at, heading });
                // The server keeps it, and gives it to the others.
                network::send_line(format!("VEH\t{model}\t{}\t{}\t{}\t{heading}\n", at[0], at[1], at[2]));
                Some((model as i64).to_string())
            }
            "unspawn" => {
                let car = entity(0).filter(|c| !world.theirs(*c))?;
                let at = g.vector(N::Coords, &[car[0], car[1], 0])?;
                if !world.unmake(g, car) {
                    g.delete_vehicle(car);
                }
                network::send_line(format!("VEHDEL\t{}\t{}\t{}\n", at[0], at[1], at[2]));
                yes(true)
            }
            "look" => {
                let look = Look::of(g, entity(0)?)?;
                let items: Vec<_> = look.items.iter().map(u32::to_string).collect();
                Some(format!("{} {}", look.preset, items.join(" ")))
            }
            "preset" | "item" | "unitem" => {
                let car = entity(0).filter(|c| !world.theirs(*c))?;
                let native = match op {
                    "preset" => N::VehiclePreset,
                    "item" => N::VehicleItemOn,
                    _ => N::VehicleItemOff,
                };
                yes(g.call(native, &[car[0], car[1], u64::from(hash(at(1)?))]).is_some())
            }
            "character" => request_character(at(0).unwrap_or("")),
            "owncharacter" => Some((super::characters::body::current() as i64).to_string()),
            "changing" => yes(super::characters::body::changing()),
            "outfit" => capture(g, me.ped).map(outfit_text),
            "wear" => {
                let want = outfit_from(at(0)?)?;
                if let Some((_, mut old)) = self.wear.take() {
                    old.release(g);
                }
                self.wear = Some((want, Dress::default()));
                yes(true)
            }
            "blip" => {
                let to = place(at(0)?)?;
                let style = ["blip_style_objective", "blip_style_friendly", "blip_style_pickup_object", "blip_style_waypoint"];
                let blip = style.iter().find_map(|s| {
                    g.call(N::BlipAdd, &[u64::from(joaat(s)), xy(to[0], to[1]), bits(to[2])]).map(|c| c[0]).filter(|b| b & 0xFFFF_FFFF != 0)
                })?;
                if let Some(sprite) = at(1).filter(|s| !s.is_empty()) {
                    g.call(N::BlipSprite, &[blip, u64::from(hash(sprite)), 1]);
                }
                if let Some(scale) = at(2).and_then(real).filter(|s| *s > 0.) {
                    g.call(N::BlipScale, &[blip, bits(scale)]);
                }
                self.blips.push(blip);
                Some((blip as i64).to_string())
            }
            "unblip" => {
                // Only the scripts' own: the game's icons are its own.
                let blip = whole(at(0)?)? as u64;
                let i = self.blips.iter().position(|b| *b == blip)?;
                self.blips.swap_remove(i);
                remove_blip(g, blip);
                yes(true)
            }
            "respawn" => {
                self.respawn.at = at(0).and_then(place).map(|p| (p, at(1).and_then(real).unwrap_or(0.)));
                yes(self.respawn.at.is_some())
            }
            "block" => {
                let name = at(0)?.to_owned();
                if at(1) == Some("1") && self.blocked.len() < 64 { self.blocked.insert(name) } else { self.blocked.remove(&name) };
                yes(true)
            }
            _ => None,
        }
    }

    fn native(&mut self, world: &World, me: Surroundings, raw: Raw, i: usize, a: &[&str]) -> Option<String> {
        let (name, _, kinds, result) = TABLE[i];
        let mut cells = Vec::with_capacity(16);
        let mut given = a.iter();
        let mut first = None;
        for kind in kinds.chars() {
            match kind {
                '0' | '1' | '2' => cells.push(u64::from(kind as u32 - '0' as u32)),
                'F' => cells.push(bits(-1.)),
                'K' => cells.push(bits(1000.)),
                'e' => {
                    let e = self.entity(world, me, given.next()?)?;
                    first.get_or_insert(e);
                    cells.extend(e);
                }
                'v' => {
                    let p = place(given.next()?)?;
                    cells.extend([xy(p[0], p[1]), bits(p[2])]);
                }
                'f' => cells.push(bits(real(given.next()?)?)),
                'i' => cells.push(u64::from(whole(given.next()?)? as u32)),
                'h' => cells.push(u64::from(hash(given.next()?))),
                'm' => {
                    let v = given.next()?;
                    cells.push(whole(v).map_or_else(|| model_key(v), |n| n as u64));
                }
                'b' => cells.push(u64::from(*given.next()? == "1")),
                _ => return None,
            }
        }
        // Whether the others are seen is this game's own: an invisible member of the staff.
        if result == 'n' && name != "SetEntityVisible" && first.is_some_and(|e| world.theirs(e)) {
            return None; // the other players are their own game's to change
        }
        // An invisible member of the staff: the game keeps its own character, and shows or hides the copies, so
        // each frame says it (`unseen_tick`), not one call the game or the replication may undo.
        if name == "SetEntityVisible"
            && let Some(e) = first
        {
            let off = a.get(1) != Some(&"1");
            if e == me.ped {
                self.unseen = off;
                self.changed.insert(name);
                return yes(true);
            }
            if world.theirs(e) {
                if off {
                    self.hidden.insert(e);
                } else if self.hidden.remove(&e) {
                    self.shown_again.push(e);
                }
                return yes(true);
            }
        }
        let c = raw(i, &cells)?;
        if first == Some(me.ped) {
            if name == "SetEntityInvincible" {
                INVINCIBLE.store(a.get(1) == Some(&"1"), Ordering::Relaxed);
            }
            if name == "FreezeEntityPosition" {
                self.frozen = a.get(1) == Some(&"1");
            }
            if name == "SetEntityVisible" {
                self.unseen = a.get(1) != Some(&"1");
            }
            if matches!(name, "SetEntityInvincible" | "SetEntityVisible" | "SetEntityCollision" | "FreezeEntityPosition") {
                self.changed.insert(name);
            }
        }
        let number = f32::from_bits(c[0] as u32);
        match result {
            'b' => yes(c[0] & 0xFF != 0),
            'i' => Some((c[0] as u32 as i32).to_string()),
            'h' => Some((c[0] as u32).to_string()),
            'm' => Some((c[0] as i64).to_string()),
            'f' => number.is_finite().then(|| number.to_string()),
            'a' => amount(c[0] as u32).map(|v| v.to_string()),
            'v' => Some([c[0] as u32, (c[0] >> 32) as u32, c[1] as u32].map(f32::from_bits))
                .filter(|v| v.iter().all(|x| x.is_finite()))
                .map(three),
            'e' => Some(self.name(world, me, [c[0], c[1]]).to_string()),
            _ => yes(true),
        }
    }
}

/// A whole number or a real one: the small whole ones are no real number anyone would give.
fn amount(bits: u32) -> Option<f32> {
    if bits < 0x10_0000 { return Some(bits as f32) }
    Some(f32::from_bits(bits)).filter(|v| v.is_finite() && v.abs() < 1e6)
}

fn remove_blip(g: &mut impl Game, blip: u64) {
    let mut by_address = Aligned([blip, 0, 0, 0]);
    g.call(N::BlipRemove, &[by_address.0.as_mut_ptr() as u64]);
}

#[cfg(test)]
mod tests {
    use super::super::replica::tests::{Fake, PED, alone};
    use super::*;

    #[test]
    fn the_list_is_sound() {
        let mut names = BTreeSet::new();
        for (name, _, kinds, result) in TABLE {
            assert!(names.insert(*name), "{name} twice");
            assert!(kinds.chars().all(|k| "evfihmb012FK".contains(k)) && "nxbihmfvea".contains(*result), "{name}");
            let cells: usize = kinds.chars().map(|k| if "ev".contains(k) { 2 } else { 1 }).sum();
            assert!(cells <= 32, "{name}");
        }
        assert_eq!(listing().lines().count(), TABLE.len());
        // Known keys: the sprint control, the Sultan's spec, and a model's name.
        assert_eq!(joaat("sultan_base_spec"), 0xe9ac_8678);
        assert_eq!([amount(75), amount(0), amount(87.5f32.to_bits()), amount(f32::NAN.to_bits())], [Some(75.), Some(0.), Some(87.5), None]);
        assert_eq!(joaat("SULTAN_base_spec"), 0xe9ac_8678);
        assert_ne!(model_key("sultan"), model_key("sultan2"));
        assert_eq!(model_key("Sultan"), model_key("sultan"));
    }

    #[test]
    fn scripts_reach_only_what_is_theirs() {
        let mut g = Fake::default();
        g.add(1, [1., 2., 3.]);
        let car = g.add(50, [4., 2., 3.]);
        g.entities.get_mut(&50).unwrap().model = 77;
        let me = Surroundings { ped: PED, ..Surroundings::default() };
        let (mut hand, mut world) = (Hand::default(), World::default());
        let mut raws: Vec<(usize, Vec<u64>)> = Vec::new();
        let mut raw = |i: usize, a: &[u64]| {
            raws.push((i, a.to_vec()));
            Some([bits(1.5) | (bits(2.5) << 32), bits(-3.), 0, 0, 0, 0, 0, 0])
        };
        let near = hand.run(&mut g, &mut world, me, &mut raw, "near", &["2", "1 2 3", "10"]).unwrap();
        assert_eq!(near, FIRST.to_string(), "a number, not the game's handle");
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "coords", &[&near]).unwrap(), "4 2 3");
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "exists", &["65537"]).unwrap(), "0");
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "GetEntityVelocity", &[&near]).unwrap(), "1.5 2.5 -3");
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "SetVehicleTyreBurst", &[&near, "2"]).unwrap(), "1");
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "SetEntityVelocity", &[&near, "1 x 3"]), None);
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "SetEntityVelocity", &[&near, "1 inf 3"]), None);
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "nothing", &[]), None);
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "place", &[&near, "9 9 9"]).unwrap(), "1");
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "unspawn", &[&near]).unwrap(), "1");
        assert!(!g.entities.contains_key(&50));
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "unblip", &["5"]), None, "an icon of the game's");
        assert_eq!(hand.run(&mut g, &mut world, me, &mut raw, "block", &["input_sprint", "1"]).unwrap(), "1");
        hand.each_frame(&mut g, me, Instant::now());
        assert_eq!(g.count(N::BlockControl), 1);
        hand.put_back(&mut g, me);
        hand.each_frame(&mut g, me, Instant::now());
        assert_eq!(g.count(N::BlockControl), 1);
        let burst = TABLE.iter().position(|c| c.0 == "SetVehicleTyreBurst").unwrap();
        assert!(raws.contains(&(burst, vec![car[0], car[1], 2, 0, bits(1000.)])));
        assert_eq!(raws.len(), 2);
    }

    #[test]
    fn comes_back_where_the_script_said() {
        let mut g = Fake::default();
        g.add(1, [1., 2., 3.]);
        let me = Surroundings { ped: PED, ..Surroundings::default() };
        let (mut hand, mut world, t) = (Hand::default(), World::default(), Instant::now());
        hand.run(&mut g, &mut world, me, &mut |_, _| None, "respawn", &["50 60 7", "1.5"]).unwrap();
        for (ms, health) in [(0, 200), (200, 0), (400, 0), (600, 200), (900, 200)] {
            g.entities.get_mut(&1).unwrap().health = health;
            hand.each_frame(&mut g, me, t + Duration::from_millis(ms));
            assert_eq!(g.entities[&1].at, [1., 2., 3.]);
        }
        hand.each_frame(&mut g, me, t + Duration::from_millis(1500));
        assert_eq!((g.entities[&1].at, g.entities[&1].heading), ([50., 60., 8.], 1.5));
        g.entities.get_mut(&1).unwrap().at = [50., 60., 4.4];
        hand.each_frame(&mut g, me, t + Duration::from_millis(2200));
        assert_eq!(g.entities[&1].at, [50., 60., 8.]);
        g.entities.get_mut(&1).unwrap().at = [500., 600., 7.];
        hand.each_frame(&mut g, me, t + Duration::from_millis(6000));
        assert_eq!(g.entities[&1].at, [500., 600., 7.]);
    }

    #[test]
    fn a_change_of_character_is_no_death() {
        let mut g = Fake::default();
        g.add(1, [1., 2., 3.]);
        let second = g.add(2, [1., 2., 3.]);
        let (old, new) = (Surroundings { ped: PED, ..Surroundings::default() }, Surroundings { ped: second, ..Surroundings::default() });
        let (mut hand, mut world, t) = (Hand::default(), World::default(), Instant::now());
        hand.run(&mut g, &mut world, old, &mut |_, _| None, "respawn", &["50 60 7", "1.5"]).unwrap();
        g.entities.get_mut(&1).unwrap().health = 200;
        hand.each_frame(&mut g, old, t);
        for (ms, health) in [(200, 0), (400, 0), (600, 200), (1500, 200), (3000, 200)] {
            g.entities.get_mut(&2).unwrap().health = health;
            hand.each_frame(&mut g, new, t + Duration::from_millis(ms));
        }
        assert_eq!(g.entities[&2].at, [1., 2., 3.]);
        // A real death of the new one still brings it back to the point.
        for (ms, health) in [(4000, 0), (4200, 200), (5200, 200)] {
            g.entities.get_mut(&2).unwrap().health = health;
            hand.each_frame(&mut g, new, t + Duration::from_millis(ms));
        }
        assert_eq!(g.entities[&2].at, [50., 60., 8.]);
    }

    #[test]
    fn comes_back_only_when_the_script_lets_them() {
        let _alone = alone();
        let mut g = Fake::default();
        g.add(1, [1., 2., 3.]);
        let me = Surroundings { ped: PED, ..Surroundings::default() };
        let (mut hand, mut world, t) = (Hand::default(), World::default(), Instant::now());
        let mut say = |hand: &mut Hand, g: &mut Fake, op: &str, a: &[&str]| hand.run(g, &mut world, me, &mut |_, _| None, op, a).unwrap();
        say(&mut hand, &mut g, "respawn", &["50 60 7", "1.5"]);
        g.entities.get_mut(&1).unwrap().health = 0;
        hand.each_frame(&mut g, me, t);
        say(&mut hand, &mut g, "holdrespawn", &["1"]);
        assert!(HELD.load(Ordering::Relaxed));
        // The game brings its character back: hidden, and not taken to the spawn point.
        g.entities.get_mut(&1).unwrap().health = 200;
        for s in 1..30 {
            hand.each_frame(&mut g, me, t + Duration::from_secs(s));
        }
        assert_eq!(g.entities[&1].at, [1., 2., 3.]);
        assert!(g.calls.contains(&(N::Visible, vec![PED[0], PED[1], 0, 0])) && HELD.load(Ordering::Relaxed));
        // Another point is chosen: there, seen and free again.
        say(&mut hand, &mut g, "respawn", &["80 90 7", "1"]);
        say(&mut hand, &mut g, "holdrespawn", &["0"]);
        assert!(HELD.load(Ordering::Relaxed), "dead for the others until placed");
        hand.each_frame(&mut g, me, t + Duration::from_secs(31));
        assert_eq!(g.entities[&1].at, [80., 90., 8.]);
        assert!(!HELD.load(Ordering::Relaxed));
        assert_eq!(g.calls.iter().rev().find(|c| c.0 == N::Visible).unwrap().1[2], 1);
        assert_eq!(g.calls.iter().rev().find(|c| c.0 == N::FreezePosition).unwrap().1[2], 0);
        // Chosen before the game brought them back: nothing is held.
        g.entities.get_mut(&1).unwrap().health = 0;
        hand.each_frame(&mut g, me, t + Duration::from_secs(40));
        say(&mut hand, &mut g, "holdrespawn", &["1"]);
        say(&mut hand, &mut g, "holdrespawn", &["0"]);
        assert!(!HELD.load(Ordering::Relaxed));
        // The session ends while held: nothing stays hidden.
        g.entities.get_mut(&1).unwrap().health = 200;
        say(&mut hand, &mut g, "holdrespawn", &["1"]);
        hand.each_frame(&mut g, me, t + Duration::from_secs(50));
        hand.each_frame(&mut g, me, t + Duration::from_secs(52));
        hand.put_back(&mut g, me);
        assert!(!HELD.load(Ordering::Relaxed));
        assert_eq!(g.calls.iter().rev().find(|c| c.0 == N::Visible).unwrap().1[2], 1);
    }

    #[test]
    fn a_call_waits_for_the_game_s_thread() {
        let _alone = alone();
        assert_eq!(ask("block", "a|1"), None, "no game yet: answered at once");
        serve(Instant::now());
        let asking = std::thread::spawn(|| {
            let began = Instant::now();
            let answers = (0..40).filter(|_| ask("block", "a|0").as_deref() == Some("1")).count();
            (answers, began.elapsed())
        });
        let mut ticks = 0;
        while !asking.is_finished() && ticks < 2000 {
            serve(Instant::now());
            std::thread::sleep(Duration::from_millis(4));
            ticks += 1;
        }
        let (answers, took) = asking.join().unwrap();
        assert_eq!(answers, 40);
        assert!(ticks < 40, "many calls a frame: {ticks} for {took:?}");
    }

    #[test]
    fn orders_of_the_server_are_plain() {
        let _alone = alone();
        assert!(order(r#"["place","1|2 3 4"]"#));
        assert!(order(r#"["revive",""]"#));
        for bad in ["", "[]", r#"["a"]"#, r#"["a","b\"c"]"#, "[\"a\",\"b\nc\"]"] {
            assert!(!order(bad), "{bad}");
        }
        let mut q = jobs();
        q.waiting.retain(|j| j.reply.is_none());
        assert_eq!(q.waiting.iter().map(|j| (j.op.as_str(), j.args.as_str())).collect::<Vec<_>>(), [("place", "1|2 3 4"), ("revive", "")]);
        q.waiting.clear();
    }
}
