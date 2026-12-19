//! What this server lets its players do (`server.cfg`: `pvp`, `vehicle_theft`,
//! `loot`, `slow_motion`, `quick_select`, and the game's own parts `money`,
//! `radio`, `phone`, `companion`, `character_switch`, `weapon_wheel`, `emotes`,
//! `minimap`), held on this player's own game.
//!
//! The server decides about damage; the rest is the game's own doing and is
//! stopped here with its natives. Nothing is called before a server said its
//! rules, and what was changed is given back when the session ends.

use std::cell::RefCell;
use std::sync::atomic::{AtomicU32, Ordering};
use std::time::Instant;

use super::network;
use super::replica::{Game, Handle, N, Surroundings, World, bits, past};

const THEFT: u32 = 2;
const LOOT: u32 = 4;
const SLOW_MOTION: u32 = 8;
const QUICK_SELECT: u32 = 16;
const MONEY: u32 = 32;
const RADIO: u32 = 64;
const PHONE: u32 = 128;
const COMPANION: u32 = 256;
const CHARACTER_SWITCH: u32 = 512;
const WEAPON_WHEEL: u32 = 1024;
const EMOTES: u32 = 2048;
const MINIMAP: u32 = 4096;
const VOICE: u32 = 8192;
const GAME_HUD: u32 = 16384;
const HIGHLIGHT: u32 = 32768;
const GAME_MAP: u32 = 65536;
const INTERACTIONS: u32 = 131072;
const SCENARIOS: u32 = 262144;
const PARKED_VEHICLES: u32 = 524288;
const SPEECH: u32 = 1048576;
const VIMP_MINIMAP: u32 = 2097152;
/// Every rule this game knows (`replication::Rule`).
const KNOWN: u32 = 4194303;
const NAMES: [(&str, u32); 22] = [
    ("pvp", 1),
    ("vehicle_theft", THEFT),
    ("loot", LOOT),
    ("slow_motion", SLOW_MOTION),
    ("quick_select", QUICK_SELECT),
    ("money", MONEY),
    ("radio", RADIO),
    ("phone", PHONE),
    ("companion", COMPANION),
    ("character_switch", CHARACTER_SWITCH),
    ("weapon_wheel", WEAPON_WHEEL),
    ("emotes", EMOTES),
    ("minimap", MINIMAP),
    ("voice", VOICE),
    ("game_hud", GAME_HUD),
    ("highlight", HIGHLIGHT),
    ("game_map", GAME_MAP),
    ("interactions", INTERACTIONS),
    // Held by features.rs (densities), replica.rs (sweep) and native.rs (scenario task).
    ("scenarios", SCENARIOS),
    ("parked_vehicles", PARKED_VEHICLES),
    ("speech", SPEECH),
    // Held by minimap.rs.
    ("vimp_minimap", VIMP_MINIMAP),
];

/// The game's commands each rule disables, by the hash of their name (`input_...`, all found in the title's
/// own table of commands, build 1.0.2.1).
pub(super) const INPUT_PHONE: u32 = 0x4CF8_71D0;
static NO_STORY_TRUNK: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
static TRUNK: std::sync::LazyLock<u32> = std::sync::LazyLock::new(|| super::scripts::name_hash("input_open_vehicle_trunk_menu"));
pub(super) fn world_mode(coop: bool) {
    NO_STORY_TRUNK.store(!coop, Ordering::Relaxed);
}
/// The server runs the story: what its scripts made is theirs.
pub(super) fn coop() -> bool {
    !NO_STORY_TRUNK.load(Ordering::Relaxed)
}
const GAME_CONTROLS: [(u32, &[u32]); 7] = [
    (COMPANION, &[0x094A_0D55, 0x1663_9D00]), // story companion pings
    (EMOTES, &[0xE2B5_57A3]), // input_open_emote_wheel
    // Only the wheel's opening: the select-item/next-wheel commands also carry the 1, 2, 3 weapon keys
    // (user test 2026-12-18 15:14: they did nothing while those were off).
    (WEAPON_WHEEL, &[0xAC4B_D4F1, 0x080B_8809]), // input_open_wheel_menu, input_select_weapon (keyboard Tab)
    (PHONE, &[INPUT_PHONE, 0x085E_9AC1, 0x360F_061B]),                       // input_phone
    (SLOW_MOTION, &[0xCEE1_2B50, 0x52E6_0A8B]),    // input_special_ability, input_special_ability_pc
    (CHARACTER_SWITCH, &[0x972F_8D1E]),            // input_character_wheel
    (GAME_MAP, &[0xE31C_6A41, 0xD82E_0BD2, 0x4A90_3C11]), // input_map, input_frontend_pause, input_frontend_pause_alternate
];

/// No rule was said: the game is left alone.
const UNKNOWN: u32 = u32::MAX;
static RULES: AtomicU32 = AtomicU32::new(UNKNOWN);
/// Who pulls this player out of their vehicle, plus one.
static EJECTED: AtomicU32 = AtomicU32::new(0);
/// The heading of the vehicle this player is in (`f32` bits), read each frame; `u32::MAX` on foot.
/// Scripts read it without waiting for the game's thread (the minimap turned in jerks: two waits of a
/// game frame each time it was drawn).
static CAR_HEADING: AtomicU32 = AtomicU32::new(u32::MAX);

/// For scripts: the heading of the vehicle this player is in, `None` on foot.
pub(super) fn car_heading() -> Option<f32> {
    let bits = CAR_HEADING.load(Ordering::Relaxed);
    (bits != u32::MAX).then(|| f32::from_bits(bits))
}

/// `RULES <bits>` and `EJECT <player>` from the server.
pub(super) fn receive(fields: &[&str]) {
    let Some(Ok(value)) = fields.get(1).map(|v| v.parse::<u32>()) else { return };
    match fields[0] {
        "RULES" => {
            viengine_hle::modules::gameinput::suppress_focus_chord(value & SLOW_MOTION == 0);
            viengine_hle::modules::gameinput::story_buttons_off(
                value & PHONE == 0,
                value & COMPANION == 0,
                value & GAME_MAP == 0,
                value & INTERACTIONS == 0,
            );
            RULES.store(value & KNOWN, Ordering::Relaxed);
        }
        "EJECT" => EJECTED.store(value.saturating_add(1), Ordering::Relaxed),
        _ => {}
    }
}
/// A failed transport does not end multiplayer. Keep the last WORLD and RULES.
pub(super) fn transport_lost() {
    CAR_HEADING.store(u32::MAX, Ordering::Relaxed);
    EJECTED.store(0, Ordering::Relaxed);
}
pub(super) fn session_ended() {
    viengine_hle::modules::gameinput::suppress_focus_chord(false);
    viengine_hle::modules::gameinput::story_buttons_off(false, false, false, false);
    world_mode(true);
    RULES.store(UNKNOWN, Ordering::Relaxed);
    CAR_HEADING.store(u32::MAX, Ordering::Relaxed);
    super::game_parts::reset();
    super::scripts::reset();
    super::game_locks::reset();
    EJECTED.store(0, Ordering::Relaxed);
}
/// For scripts: whether the server allows it; `None` for an unknown name.
/// Whether the game's command `control` (the hash of its name) is one a rule turns off now.
pub(super) fn held_menu_command(control: u32) -> bool {
    control == *TRUNK || GAME_CONTROLS.iter().any(|(rule, ids)| matches!(*rule, PHONE | GAME_MAP | WEAPON_WHEEL | SLOW_MOTION | COMPANION | EMOTES) && ids.contains(&control))
}
pub(super) fn control_off(control: u32) -> bool {
    if control == *TRUNK && NO_STORY_TRUNK.load(Ordering::Relaxed) { return true; }
    let rules = RULES.load(Ordering::Relaxed);
    rules != UNKNOWN && GAME_CONTROLS.iter().any(|(rule, controls)| rules & rule == 0 && controls.contains(&control))
}

pub(super) fn allowed(name: &str) -> Option<bool> {
    let bit = NAMES.iter().find(|n| n.0 == name)?.1;
    Some(RULES.load(Ordering::Relaxed) & bit != 0)
}


// No key of the game is held back here (user, 2026-12-17): a server's own key mappings must keep
// working. The game's parts a rule turns off are stopped in the engine, at their native.

/// Numbers of the game's flags on a character, from the title's table (build 1.0.2.1) by the hash of their name.
/// The names of the last two were found by trying words against those hashes: likely, not proven.
const CAN_ATTACK_FRIENDLY: u64 = 33; // PCF_CanAttackFriendly
const SHOP_SPEED_RESTRICTIONS: u64 = 507; // PCF_EnableShopSpeedRestrictions
const CAN_SPRINT_IN_INTERIOR: u64 = 535; // PCF_CanSprintInInterior

/// How often the talking face is started again. Its length is not known.
const LIPS_MS: u64 = 1500;

#[derive(Default)]
struct Held {
    /// The special ability and the stunt jumps were turned off, on this character.
    slow_off: Option<Handle>,
    /// Highlight mode (the game's second ability) was turned off, on this character.
    highlight_off: Option<Handle>,
    second: Option<Instant>,
    looked: Option<Instant>,
    /// The objects in reach were last told to offer nothing.
    offered: Option<Instant>,
    jacked: Option<Instant>,
    cinematic: Option<Instant>,
    /// The characters kept from talking, and when last told.
    quiet: Vec<Handle>,
    hushed: Option<Instant>,
    /// The characters whose lips move with VIMP's voice, and when last told.
    lips: Vec<(Handle, Instant)>,
    lips_told: bool,
}
thread_local! { static HELD: RefCell<Held> = RefCell::default(); }

/// Each frame, on the game's script thread.
pub(super) fn tick(g: &mut impl Game, world: &World, me: Surroundings, now: Instant) {
    let car = me.car.and_then(|car| g.float(N::Heading, &car));
    CAR_HEADING.store(car.map_or(u32::MAX, f32::to_bits), Ordering::Relaxed);
    if me.ped[0] != 0 {
        HELD.with_borrow_mut(|held| held.tick(g, world, me, RULES.load(Ordering::Relaxed), now));
    } else {
        hold_commands_now(g);
    }
}

/// The game's own commands for a part a rule turns off, disabled in the game each frame: the phone, focus,
/// the story characters' wheel and the game's map opened all the same once their native was stopped
/// (user tests 2026-12-18 11:45-12:18, the game's main script asks for them). Only the game's command
/// goes: the keys themselves, and a server's own key mappings, keep working (user's yes, 12:16).
/// Also while this player has no character yet (the join, a character change): the weapon wheel could be
/// opened for a moment at the start (user test 2026-12-18 23:40).
pub(super) fn hold_commands(g: &mut impl Game, rules: u32) {
    if rules == UNKNOWN {
        return;
    }
    for (rule, controls) in GAME_CONTROLS {
        if rules & rule == 0 {
            for &control in controls {
                g.call(N::BlockControl, &[0, u64::from(control), 1]);
            }
        }
    }
}
/// The same with the rules of now, for the frames where [`tick`] does not run.
pub(super) fn hold_commands_now(g: &mut impl Game) {
    hold_commands(g, RULES.load(Ordering::Relaxed));
}

impl Held {
    fn tick(&mut self, g: &mut impl Game, world: &World, me: Surroundings, rules: u32, now: Instant) {
        if EJECTED.swap(0, Ordering::Relaxed) != 0 && me.car.is_some() {
            g.call(N::ClearTasksNow, &[me.ped[0], me.ped[1], 0, 0]);
            tracing::info!("VIEngine replication: pulled out of the vehicle by another player");
        }
        let mut talkers: Vec<Handle> = world.players_and_peds().filter(|&(id, _)| super::voice::player_talking(id)).map(|(_, ped)| ped).collect();
        if super::voice::talking() {
            talkers.push(me.ped);
        }
        self.lips(g, &talkers, now);
        self.speech(g, world, me, rules & SPEECH != 0, now);
        self.slow_motion(g, me, rules & SLOW_MOTION != 0, now);
        self.highlight(g, me, rules & HIGHLIGHT != 0);
        if rules == UNKNOWN {
            return;
        }
        hold_commands(g, rules);
        // The game's own screens a rule turns off (its HUD, its phone, its minimap), taken off its draw list.
        super::game_parts::tick(rules & GAME_HUD != 0, rules & PHONE != 0, rules & MINIMAP != 0, rules & GAME_MAP != 0, now);
        // The game's scripts the server stops (`block_scripts`), and a log of the others.
        super::scripts::tick(g, now);
        super::study::tick(now);
        super::scripts::time_warp(rules & SLOW_MOTION != 0);
        // The game's 7 time scales (focus, camera options...) and its story character switch.
        super::game_locks::hold_time(rules & SLOW_MOTION != 0);
        // A character change of a script or the server (VIMPFreeroam's woman / man) goes through the same
        // switch as the story's: let go while it happens (user test 2026-12-18 14:41: "the game kept this
        // player's character" while the byte was held).
        super::game_locks::character_switch(rules & CHARACTER_SWITCH != 0 || super::characters::body::changing());
        self.theft(g, world, me, rules & THEFT != 0, now);
        // The game's friendly fire stops punches on anyone (story scripts set it): off every frame,
        // PCF_CanAttackFriendly. The native takes the flag's number, not its name's hash (read in its handler:
        // above 0x45B it does nothing); the numbers are in the title's own table of flags (name hash, number).
        g.call(N::ConfigFlag, &[me.ped[0], me.ped[1], CAN_ATTACK_FRIENDLY, 1]);
        // The shops' slow walk, where nothing can be bought (user test 2026-12-19 04:21: no sprint in a shop).
        if rules & INTERACTIONS == 0 {
            g.call(N::ConfigFlag, &[me.ped[0], me.ped[1], SHOP_SPEED_RESTRICTIONS, 0]);
            g.call(N::ConfigFlag, &[me.ped[0], me.ped[1], CAN_SPRINT_IN_INTERIOR, 1]);
        }
        if rules & INTERACTIONS == 0 && viengine_hle::modules::vi_loading::in_world() && past(self.offered, now, 250) {
            self.offered = Some(now);
            nothing_offered(g, me);
        }
        let trunks = NO_STORY_TRUNK.load(Ordering::Relaxed);
        if trunks { g.call(N::BlockControl, &[0, u64::from(*TRUNK), 1]); }
        if (trunks || rules & LOOT == 0) && past(self.looked, now, 200) {
            self.looked = Some(now);
            if rules & LOOT == 0 { no_loot(g, me); }
            if trunks && g.has(N::Near)
                && let Some(at) = g.vector(N::Coords, &[me.ped[0], me.ped[1], 0])
                && let Some(cars) = g.around(at, 12., 2, 16)
            {
                for car in cars {
                    if g.alive(car) { g.call(N::FullyLooted, &[car[0], car[1], 1]); }
                }
            }
        }
    }

    /// This player pulls at another one's copy: their game is told, or it is stopped.
    fn theft(&mut self, g: &mut impl Game, world: &World, me: Surroundings, allowed: bool, now: Instant) {
        if !past(self.jacked, now, 1500) {
            return;
        }
        let Some(driver) = g.entity(N::JackTarget, &me.ped).and_then(|victim| world.player_of(victim)) else { return };
        self.jacked = Some(now);
        let car = world.driven_by(driver);
        // Taken only from the driver's door: from any other, this player wants a passenger seat,
        // and the game, which sees a driver who is only a copy, would pull them out all the same.
        if allowed && car.is_none_or(|car| at_driver_door(g, me.ped, car)) {
            network::send_line(format!("JACK\t{driver}\n"));
            return;
        }
        g.call(N::ClearTasksNow, &[me.ped[0], me.ped[1], 0, 0]);
        if let Some(car) = car
            && let Some(seat) = (0..3u64).find(|s| g.truth(N::SeatFree, &[car[0], car[1], *s]))
        {
            g.call(N::EnterVehicle, &[me.ped[0], me.ped[1], car[0], car[1], 5000, seat, bits(1.), 1]);
        }
    }

    /// The lips of who talks in VIMP's voice: the game's own `talking` face, the one it picks for a line of
    /// normal loudness (its table, build 1.0.2.1), started again while the voice lasts.
    fn lips(&mut self, g: &mut impl Game, talkers: &[Handle], now: Instant) {
        self.lips.retain(|(ped, _)| talkers.contains(ped));
        for &ped in talkers {
            if self.lips.iter().any(|&(p, at)| p == ped && !past(Some(at), now, LIPS_MS)) || !g.alive(ped) {
                continue;
            }
            self.lips.retain(|(p, _)| *p != ped);
            self.lips.push((ped, now));
            let done = g.call(N::FacialAnim, &[ped[0], ped[1], u64::from(super::scripts::name_hash("talking")), 0]).is_some();
            if !std::mem::replace(&mut self.lips_told, true) {
                tracing::info!(done, "VIMP voice: the lips of who talks are moved");
            }
        }
    }

    /// `speech = off`: this player's character and the others' copies say none of the game's own lines
    /// (VIMP's voice is another sound). Told again every 250 ms: the game makes new characters.
    fn speech(&mut self, g: &mut impl Game, world: &World, me: Surroundings, allowed: bool, now: Instant) {
        if allowed {
            for ped in std::mem::take(&mut self.quiet) {
                if g.alive(ped) {
                    g.call(N::SpeechOff, &[ped[0], ped[1], 0]);
                    g.call(N::SpeechVolume, &[ped[0], ped[1], bits(1.)]);
                }
            }
            return;
        }
        if !past(self.hushed, now, 250) {
            return;
        }
        self.hushed = Some(now);
        self.quiet = std::iter::once(me.ped).chain(world.player_peds()).collect();
        for &ped in &self.quiet {
            if !g.alive(ped) {
                continue;
            }
            g.call(N::SpeechOff, &[ped[0], ped[1], 1]);
            g.call(N::SpeechVolume, &[ped[0], ped[1], bits(0.)]);
            if g.truth(N::SpeechPlaying, &ped) {
                g.call(N::StopSpeech, &[ped[0], ped[1], 0]);
                g.call(N::StopAmbientSpeech, &[ped[0], ped[1], 0]);
            }
        }
    }

    fn slow_motion(&mut self, g: &mut impl Game, me: Surroundings, allowed: bool, now: Instant) {
        if allowed {
            if let Some(ped) = self.slow_off.take() {
                g.call(N::AbilityDisabled, &[ped[0], ped[1], 0, 0]);
                g.call(N::StuntJumps, &[1]);
            }
            return;
        }
        for body in [Some(me.ped), me.car].into_iter().flatten() {
            g.call(N::NoCrashSlowMotion, &body);
        }
        if g.truth(N::AbilityActive, &[me.ped[0], me.ped[1], 0]) {
            g.call(N::AbilityReset, &[me.ped[0], me.ped[1], 0]);
        }
        // The game's own crash and jump shots slow the time down too.
        if g.truth(N::CinematicCam, &[]) {
            for body in [Some(me.ped), me.car].into_iter().flatten() {
                g.call(N::ResetSlowMotion, &body);
            }
            if past(self.cinematic, now, 1000) {
                self.cinematic = Some(now);
                g.call(N::ResetCam, &[]);
            }
        }
        if g.float(N::TimeScale, &[]).is_some_and(|s| s < 0.99) {
            g.call(N::SetTimeScale, &[bits(1.)]);
        }
        // The game forgets a single "off" within the second, and a press between two "off" still
        // starts the focus for a moment: told again every frame.
        g.call(N::AbilityDisabled, &[me.ped[0], me.ped[1], 0, 1]);
        if self.slow_off != Some(me.ped) || past(self.second, now, 1000) {
            self.second = Some(now);
            self.slow_off = Some(me.ped);
            g.call(N::StuntJumps, &[0]);
        }
    }

    /// Highlight mode (both sticks: loot and doors glow): the character's ability in slot 1.
    fn highlight(&mut self, g: &mut impl Game, me: Surroundings, allowed: bool) {
        if allowed {
            if let Some(ped) = self.highlight_off.take() {
                g.call(N::AbilityDisabled, &[ped[0], ped[1], 1, 0]);
            }
            return;
        }
        // Every frame, as the focus above; one that started anyway is ended.
        self.highlight_off = Some(me.ped);
        g.call(N::AbilityDisabled, &[me.ped[0], me.ped[1], 1, 1]);
        if g.truth(N::AbilityActive, &[me.ped[0], me.ped[1], 1]) {
            g.call(N::AbilityReset, &[me.ped[0], me.ped[1], 1]);
        }
    }
}

/// The first object whose interaction was turned off was written in the log.
static TURNED_OFF: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// `interactions = off`: the objects in reach offer nothing to take or use. A shop's till showed "Money" with
/// the prompt of a thing to loot, which no script draws (user test 2026-12-18 21:12).
fn nothing_offered(g: &mut impl Game, me: Surroundings) {
    let Some(at) = g.vector(N::Coords, &[me.ped[0], me.ped[1], 0]) else { return };
    for object in g.around(at, 5., 3, 64).unwrap_or_default() {
        if g.alive(object) {
            g.call(N::FullyLooted, &[object[0], object[1], 1]);
            g.call(N::PreventInteraction, &[object[0], object[1], 1]);
            // Station pumps and drinks machines still worked (user test 2026-12-19 04:07): what the game's scripts
            // set on them, each of their four places turned off, and the player's own list of blocked things.
            for slot in 0..4 {
                if g.truth(N::InteractionOn, &[object[0], object[1], slot]) {
                    g.call(N::SetInteraction, &[object[0], object[1], slot, 0, 0]);
                    if !TURNED_OFF.swap(true, Ordering::Relaxed) {
                        tracing::info!(object = format_args!("{:x} {:x}", object[0], object[1]), slot, "VIMP rules: an object's interaction is turned off");
                    }
                }
            }
            g.call(N::BlockObject, &[object[0], object[1], 1]);
            if g.has(N::IsBlocked) && !g.truth(N::IsBlocked, &[0, object[0], object[1]]) {
                g.call(N::BlockForPlayer, &[0, object[0], object[1], 1]);
            }
        }
    }
}

/// What the character is about to search is not worth it, nor is its vehicle.
fn no_loot(g: &mut impl Game, me: Surroundings) {
    if let Some(target) = g.entity(N::LootTarget, &me.ped) {
        g.call(N::NotLootable, &[target[0], target[1], 1]);
        g.call(N::FullyLooted, &[target[0], target[1], 1]);
    }
    let mut cars = [me.car, me.last_car];
    if cars[0] == cars[1] {
        cars[1] = None;
    }
    for car in cars.into_iter().flatten() {
        if g.alive(car) {
            g.call(N::FullyLooted, &[car[0], car[1], 1]);
        }
    }
}

/// Whether a character stands at a vehicle's driver door: on its left side, from about
/// its middle forward (a rear door is further back). Not known: taken as yes.
fn at_driver_door(g: &mut impl Game, ped: Handle, car: Handle) -> bool {
    let at = |g: &mut _, e: Handle| Game::vector(g, N::Coords, &[e[0], e[1], 0]);
    let (Some(p), Some(c), Some(h)) = (at(g, ped), at(g, car), g.float(N::Heading, &car)) else { return true };
    let (dx, dy) = (p[0] - c[0], p[1] - c[1]);
    let ahead = -h.sin() * dx + h.cos() * dy;
    let right = h.cos() * dx + h.sin() * dy;
    right < 0. && ahead > -0.6
}

#[cfg(test)]
mod tests {
    use super::super::replica::tests::{Fake, PED, alone};
    use super::*;

    fn me() -> Surroundings {
        Surroundings { ped: PED, car: None, last_car: None, weapon: 0 }
    }
    fn count(g: &Fake, n: N) -> usize {
        g.count(n)
    }
    /// The game's own parts all left on, as a server that says nothing of them.
    const GAME_AS_IS: u32 = MONEY | RADIO | PHONE | COMPANION | CHARACTER_SWITCH | WEAPON_WHEEL | EMOTES | MINIMAP | GAME_HUD | HIGHLIGHT | GAME_MAP | INTERACTIONS;

    #[test]
    fn shops_do_not_slow_the_player_where_interactions_are_off() {
        let _alone = alone();
        let sprint = |rules| {
            let mut g = Fake::default();
            g.add(PED[1], [0.; 3]);
            Held::default().tick(&mut g, &World::default(), me(), rules, Instant::now());
            // Above 0x45B the game's native does nothing.
            assert!(g.calls.iter().all(|(n, a)| *n != N::ConfigFlag || a[2] <= 0x45B));
            g.calls.contains(&(N::ConfigFlag, vec![PED[0], PED[1], SHOP_SPEED_RESTRICTIONS, 0]))
                && g.calls.contains(&(N::ConfigFlag, vec![PED[0], PED[1], CAN_SPRINT_IN_INTERIOR, 1]))
        };
        assert!(sprint(KNOWN & !INTERACTIONS));
        assert!(!sprint(KNOWN));
    }

    #[test]
    fn only_phone_commands_are_disabled_and_money_is_not_rewritten() {
        let _alone = alone();
        let mut g = Fake::default();
        g.add(PED[1], [0.; 3]);
        Held::default().tick(&mut g, &World::default(), me(), KNOWN & !(PHONE | MONEY), Instant::now());
        assert_eq!(count(&g, N::BlockControl), 3);
        for name in ["input_phone_notification_accept", "input_phone_camera_tap"] {
            assert!(g.calls.contains(&(N::BlockControl, vec![0, u64::from(super::super::scripts::name_hash(name)), 1])));
        }
        assert!(g.calls.contains(&(N::BlockControl, vec![0, u64::from(INPUT_PHONE), 1])));
        let mut baseline = Fake::default();
        baseline.add(PED[1], [0.; 3]);
        Held::default().tick(&mut baseline, &World::default(), me(), KNOWN & !PHONE, Instant::now());
        assert_eq!(g.calls, baseline.calls, "money must not add per-frame calls");
        receive(&["RULES", &(KNOWN & !RADIO).to_string()]);
        assert_eq!((allowed("radio"), allowed("minimap"), allowed("weapon_wheel")), (Some(false), Some(true), Some(true)));
        session_ended();
    }

    #[test]
    fn a_server_that_said_nothing_changes_nothing() {
        let _alone = alone();
        let mut g = Fake::default();
        g.add(PED[1], [0.; 3]);
        Held::default().tick(&mut g, &World::default(), me(), UNKNOWN, Instant::now());
        assert!(g.calls.is_empty(), "{:?}", g.calls);
    }

    #[test]
    fn slow_motion_is_stopped_then_given_back() {
        let _alone = alone();
        let mut g = Fake::default();
        g.add(PED[1], [0.; 3]);
        let (mut held, now) = (Held::default(), Instant::now());
        held.tick(&mut g, &World::default(), me(), 1 | QUICK_SELECT | LOOT | GAME_AS_IS, now);
        assert_eq!(count(&g, N::BlockControl), 2);
        for id in [0xCEE1_2B50, 0x52E6_0A8B] {
            assert!(g.calls.contains(&(N::BlockControl, vec![0, id, 1])));
        }
        assert_eq!(count(&g, N::AbilityDisabled), 1);
        held.tick(&mut g, &World::default(), me(), 1 | QUICK_SELECT | LOOT | GAME_AS_IS, now);
        assert_eq!(count(&g, N::AbilityDisabled), 2, "every frame");
        assert_eq!(count(&g, N::StuntJumps), 1, "once a second");
        held.tick(&mut g, &World::default(), me(), UNKNOWN, now);
        assert_eq!(g.calls.last(), Some(&(N::StuntJumps, vec![1])));
        assert_eq!(count(&g, N::AbilityDisabled), 3);
    }

    #[test]
    fn the_character_is_kept_quiet_then_given_its_voice_back() {
        let _alone = alone();
        let mut g = Fake::default();
        g.add(PED[1], [0.; 3]);
        let (mut held, now) = (Held::default(), Instant::now());
        held.tick(&mut g, &World::default(), me(), KNOWN & !SPEECH, now);
        held.tick(&mut g, &World::default(), me(), KNOWN & !SPEECH, now);
        assert_eq!((count(&g, N::SpeechOff), count(&g, N::SpeechVolume)), (1, 1), "not each frame");
        held.tick(&mut g, &World::default(), me(), UNKNOWN, now);
        assert!(g.calls.contains(&(N::SpeechOff, vec![PED[0], PED[1], 0])));
        assert!(g.calls.contains(&(N::SpeechVolume, vec![PED[0], PED[1], bits(1.)])));
    }

    #[test]
    fn lips_move_only_while_someone_talks() {
        let _alone = alone();
        let mut g = Fake::default();
        g.add(PED[1], [0.; 3]);
        let (mut held, now) = (Held::default(), Instant::now());
        let later = |ms| now + std::time::Duration::from_millis(ms);
        held.lips(&mut g, &[], now);
        assert_eq!(count(&g, N::FacialAnim), 0);
        held.lips(&mut g, &[PED], now);
        held.lips(&mut g, &[PED], later(100));
        assert_eq!(count(&g, N::FacialAnim), 1);
        held.lips(&mut g, &[PED], later(LIPS_MS + 10));
        assert_eq!(count(&g, N::FacialAnim), 2);
        // Stopped, then talking again: at once.
        held.lips(&mut g, &[], later(LIPS_MS + 20));
        held.lips(&mut g, &[PED], later(LIPS_MS + 30));
        assert_eq!(count(&g, N::FacialAnim), 3);
    }

    #[test]
    fn no_rule_holds_back_a_key() {
        let _alone = alone();
        let mut g = Fake::default();
        g.add(PED[1], [0.; 3]);
        Held::default().tick(&mut g, &World::default(), me(), SLOW_MOTION | LOOT | GAME_AS_IS, Instant::now());
        assert_eq!(count(&g, N::BlockControl), 0, "no key is held back");
    }

    #[test]
    fn the_rules_line_and_its_names() {
        let _alone = alone();
        assert_eq!(allowed("unknown_rule"), None);
        receive(&["RULES", "5"]);
        world_mode(false);
        transport_lost();
        assert!(control_off(*TRUNK));
        world_mode(true);
        assert!(!control_off(*TRUNK));
        assert!(control_off(super::super::scripts::name_hash("input_open_wheel_menu")));
        assert_eq!(allowed("game_map"), Some(false));
        assert_eq!((allowed("scenarios"), allowed("parked_vehicles")), (Some(false), Some(false)));
        assert_eq!((allowed("pvp"), allowed("loot"), allowed("vehicle_theft")), (Some(true), Some(true), Some(false)));
        session_ended();
        assert_eq!(allowed("vehicle_theft"), Some(true));
    }

    #[test]
    fn only_the_driver_s_door_takes_the_car() {
        let _alone = alone();
        let mut g = Fake::default();
        // Heading 0: its nose along +y, its left (the driver's side) toward -x.
        let car = g.add(7, [0., 0., 10.]);
        let ped = g.add(1, [-1.2, 0.4, 10.]);
        assert!(at_driver_door(&mut g, ped, car), "at the driver's door");
        g.entities.get_mut(&1).unwrap().at = [1.2, 0.4, 10.];
        assert!(!at_driver_door(&mut g, ped, car), "the passenger's door");
        g.entities.get_mut(&1).unwrap().at = [-1.2, -1.5, 10.];
        assert!(!at_driver_door(&mut g, ped, car), "the rear door behind the driver");
        // Turned round (heading pi): its left is now +x.
        g.entities.get_mut(&7).unwrap().heading = std::f32::consts::PI;
        g.entities.get_mut(&1).unwrap().at = [1.2, -0.4, 10.];
        assert!(at_driver_door(&mut g, ped, car));
    }
}
