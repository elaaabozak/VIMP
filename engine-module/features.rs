//! The game's own functions the multiplayer module turns on and off: the
//! server says which at each join (`WORLD`, `server.cfg` `ambient_peds` and
//! `story`), and its Lua can change them after (`SetGameFeature`).
//!
//! Applied with the game's own natives, on its script thread
//! ([`super::native`]). Handlers are found by their hash in the mapped
//! image ([`super::scan`]); one that is not found, or found twice, leaves its
//! feature as the game has it. Off: no native is called at all until a
//! server or a script asks for something.

use std::sync::OnceLock;
use std::sync::atomic::{AtomicU8, AtomicU64, Ordering};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Feature {
    Traffic,
    Pedestrians,
    Police,
    Trains,
    Boats,
    /// Street scenes: the rule `scenarios`, and off with the pedestrians.
    Scenarios,
    /// Parked vehicles: the rule `parked_vehicles`, and off with the traffic.
    Parked,
}

impl Feature {
    /// Those `WORLD` and `SetGameFeature` name; the last two follow their rule (`SetServerRule`).
    pub const ALL: [Feature; 5] =
        [Feature::Traffic, Feature::Pedestrians, Feature::Police, Feature::Trains, Feature::Boats];

    pub fn named(name: &str) -> Option<Feature> {
        match name {
            "traffic" => Some(Feature::Traffic),
            "pedestrians" => Some(Feature::Pedestrians),
            "police" => Some(Feature::Police),
            "trains" => Some(Feature::Trains),
            "boats" => Some(Feature::Boats),
            _ => None,
        }
    }

    fn bit(self) -> u8 {
        1 << self as u8
    }
}

const EVERY: u8 = 0b1_1111;

/// Features the server turned off, those a script set, and what it set them to.
static SERVER_OFF: AtomicU8 = AtomicU8::new(0);
static SCRIPT_SET: AtomicU8 = AtomicU8::new(0);
static SCRIPT_OFF: AtomicU8 = AtomicU8::new(0);
/// Pedestrians another player's game shows here in place of this game's own.
static CROWD_OFF: AtomicU8 = AtomicU8::new(0);

fn combined(server_off: u8, script_set: u8, script_off: u8) -> u8 {
    ((server_off & !script_set) | (script_off & script_set)) & EVERY
}

fn off() -> u8 {
    let off = combined(SERVER_OFF.load(Ordering::Relaxed), SCRIPT_SET.load(Ordering::Relaxed), SCRIPT_OFF.load(Ordering::Relaxed))
        | CROWD_OFF.load(Ordering::Relaxed);
    with_rules(off, rule_off("scenarios"), rule_off("parked_vehicles"))
}

fn rule_off(name: &str) -> bool {
    super::rules::allowed(name) == Some(false)
}

/// `off` with the street scenes and the parked vehicles: off by their rule, or with the part they belong to.
fn with_rules(mut off: u8, scenarios_off: bool, parked_off: bool) -> u8 {
    if scenarios_off || off & Feature::Pedestrians.bit() != 0 {
        off |= Feature::Scenarios.bit();
    }
    if parked_off || off & Feature::Traffic.bit() != 0 {
        off |= Feature::Parked.bit();
    }
    off
}

/// Whether the street scenes and the parked vehicles already there are removed: by their rule, or
/// with everything else ([`server_cleared`]).
pub(super) fn scenes_cleared() -> (bool, bool) {
    let (peds, cars) = server_cleared();
    (peds || rule_off("scenarios"), cars || rule_off("parked_vehicles"))
}

/// Whether the server itself (or a script) turned the game's pedestrians and its traffic off: what is
/// already there is then removed too ([`super::replica`]'s sweep). Not when they only stopped coming
/// because another player's game shows its own here.
pub(super) fn server_cleared() -> (bool, bool) {
    let off = combined(SERVER_OFF.load(Ordering::Relaxed), SCRIPT_SET.load(Ordering::Relaxed), SCRIPT_OFF.load(Ordering::Relaxed));
    (off & Feature::Pedestrians.bit() != 0, off & Feature::Traffic.bit() != 0)
}

/// Whether the server (or a script) turned the police off.
pub(super) fn police_off() -> bool {
    off() & Feature::Police.bit() != 0
}

/// Whether the copies of another game's pedestrians are shown here: this game's own stop coming.
pub(super) fn crowd_elsewhere(shown: bool) {
    shared_elsewhere(Feature::Pedestrians, shown, "pedestrians");
}

/// Whether the copies of another game's vehicles are shown here: this game's own traffic stops coming.
pub(super) fn traffic_elsewhere(shown: bool) {
    shared_elsewhere(Feature::Traffic, shown, "traffic");
}

fn shared_elsewhere(feature: Feature, shown: bool, what: &str) {
    let bit = feature.bit();
    let before = if shown { CROWD_OFF.fetch_or(bit, Ordering::Relaxed) } else { CROWD_OFF.fetch_and(!bit, Ordering::Relaxed) };
    if (before & bit != 0) != shown {
        tracing::info!(shown, what, "VIEngine features: shared by another player's game");
    }
}

/// The server's world rules: whether the game's own crowd and its story stay.
pub fn server_rules(ambient: bool, story: bool) {
    let mut bits = 0;
    if !ambient {
        // Random cops are part of the game's own crowd too: off with it.
        bits |= Feature::Traffic.bit() | Feature::Pedestrians.bit() | Feature::Police.bit() | Feature::Trains.bit() | Feature::Boats.bit();
    }
    if !story {
        bits |= Feature::Police.bit();
    }
    SERVER_OFF.store(bits, Ordering::Relaxed);
    tracing::info!(ambient, story, "VIEngine features: the server's world rules");
}

/// The server's parts of the game's own world one by one (`WORLD` after the scripts, in hex:
/// each bit a [`Feature`] that is off). Police stays off while the story is.
pub fn server_parts(off: u8, story: bool) {
    let mut bits = off & EVERY;
    if !story {
        bits |= Feature::Police.bit();
    }
    SERVER_OFF.store(bits, Ordering::Relaxed);
    tracing::info!(off = bits, "VIEngine features: the server's world parts");
}

/// What the server turned off, to keep while its connection is lost ([`keep_server`]).
pub fn server_off() -> u8 {
    SERVER_OFF.load(Ordering::Relaxed) | off()
}

/// The server's choices again after a session ended: the connection was lost, the game waits for
/// it to come back, and the game's own crowd must not come back meanwhile.
pub fn keep_server(off: u8) {
    SERVER_OFF.store(off & EVERY, Ordering::Relaxed);
    SCRIPT_SET.store(0, Ordering::Relaxed);
    SCRIPT_OFF.store(0, Ordering::Relaxed);
    CROWD_OFF.store(0, Ordering::Relaxed);
}

/// A script's choice for `feature`; `None` goes back to the server's.
pub fn script_sets(feature: Feature, on: Option<bool>) {
    let bit = feature.bit();
    match on {
        Some(true) => SCRIPT_OFF.fetch_and(!bit, Ordering::Relaxed),
        Some(false) => SCRIPT_OFF.fetch_or(bit, Ordering::Relaxed),
        None => SCRIPT_SET.fetch_and(!bit, Ordering::Relaxed),
    };
    if on.is_some() {
        SCRIPT_SET.fetch_or(bit, Ordering::Relaxed);
    }
}

pub fn enabled(feature: Feature) -> bool {
    off() & feature.bit() == 0
}

/// The session ended: every function is the game's again.
pub fn reset() {
    for flags in [&SERVER_OFF, &SCRIPT_SET, &SCRIPT_OFF, &CROWD_OFF] {
        flags.store(0, Ordering::Relaxed);
    }
}

#[derive(Clone, Copy)]
enum When {
    /// `_THIS_FRAME`: holds for one frame.
    Frame,
    /// A value the game keeps: said again each second, as missions change it.
    Second,
}

/// A native with one argument, its value with the feature off and on. Each
/// was read in the 1.0.2.1 title: the argument is one cell, of which the
/// handler reads the low 32 bits.
struct Call {
    feature: Feature,
    hash: u64,
    when: When,
    off: u32,
    on: u32,
}

const ZERO: u32 = 0;
const ONE: u32 = 0x3f80_0000; // 1.0f

#[rustfmt::skip]
const CALLS: [Call; 17] = [
    // SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, RANDOM, PARKED, ON_ROADS, and the two caps they are read under.
    Call { feature: Feature::Traffic, hash: 0x03D8_4ECC_9F9C_8B14, when: When::Frame, off: ZERO, on: ONE },
    Call { feature: Feature::Traffic, hash: 0x6F1E_15F3_E06E_2BBB, when: When::Frame, off: ZERO, on: ONE },
    Call { feature: Feature::Parked, hash: 0xC729_E2B5_0120_5689, when: When::Frame, off: ZERO, on: ONE },
    Call { feature: Feature::Traffic, hash: 0x48E2_4B32_73B0_167D, when: When::Frame, off: ZERO, on: ONE },
    Call { feature: Feature::Traffic, hash: 0x5500_241F_DEFF_E663, when: When::Second, off: ZERO, on: ONE },
    Call { feature: Feature::Parked, hash: 0xE065_0B81_A99A_C517, when: When::Second, off: ZERO, on: ONE },
    // SET_PED_DENSITY_MULTIPLIER_THIS_FRAME, SCENARIO, WANDERING, and the ambient cap.
    Call { feature: Feature::Pedestrians, hash: 0x20E1_0293_D13A_DD21, when: When::Frame, off: ZERO, on: ONE },
    Call { feature: Feature::Scenarios, hash: 0x5E3F_C767_85AA_9EBC, when: When::Frame, off: ZERO, on: ONE },
    Call { feature: Feature::Pedestrians, hash: 0x1DF5_91DA_54F2_AAC0, when: When::Frame, off: ZERO, on: ONE },
    Call { feature: Feature::Pedestrians, hash: 0x370C_EFE9_9581_8886, when: When::Second, off: ZERO, on: ONE },
    // _SET_WANTED_SUPPRESSED and SET_CREATE_RANDOM_COPS (booleans).
    Call { feature: Feature::Police, hash: 0xBD98_CF67_6638_B3A1, when: When::Second, off: 1, on: 0 },
    Call { feature: Feature::Police, hash: 0xFDB2_AC92_EFD1_974D, when: When::Second, off: 0, on: 1 },
    // SET_MAX_WANTED_LEVEL: no wanted level at all, so no police comes to shoot (user test 2026-12-18:
    // police shot at him after a till interaction). 5 stars back with police on.
    Call { feature: Feature::Police, hash: 0x11DC_91E6_D75B_42D3, when: When::Second, off: 0, on: 5 },
    // DISTANT_COP_CAR_SIRENS, _SET_IS_POLICE_REPORTING_ENABLED (booleans): the police was still heard (user
    // test 2026-12-18 21:06). The sirens are only ever turned off: the game's scripts ask for them.
    Call { feature: Feature::Police, hash: 0x5228_E1BF_B8B1_B049, when: When::Second, off: 0, on: 0 },
    Call { feature: Feature::Police, hash: 0x363C_A2A4_A1B8_B6E3, when: When::Second, off: 0, on: 1 },
    // SET_RANDOM_TRAINS, SET_RANDOM_BOATS (booleans).
    Call { feature: Feature::Trains, hash: 0x817D_5675_EEA9_3911, when: When::Second, off: 0, on: 1 },
    Call { feature: Feature::Boats, hash: 0xB1C9_2478_0BB2_BB92, when: When::Second, off: 0, on: 1 },
];

/// The handlers of [`CALLS`], 0 where there is none to call.
static HANDLERS: OnceLock<[usize; CALLS.len()]> = OnceLock::new();

pub(super) fn wanted_hashes() -> Vec<u64> {
    CALLS.iter().map(|c| c.hash)
        .chain(SWITCHES.iter().map(|s| s.0))
        .chain(super::native_entities::CANDIDATES.iter().map(|c| c.1))
        .chain([0x7A22D9359FD97A42])
        .chain(super::replica::wanted())
        .chain(super::calls::wanted())
        .collect()
}

/// Finds the handlers in the title's code, `code` mapped at `base`. Before
/// the title's threads start.
pub(crate) fn find(code: &[u8], base: usize) -> Vec<super::scan::Hit> {
    let wanted = crate::multiplayer::features::wanted_hashes();
    let hits = super::scan::scan(code, &wanted);
    super::native_entities::report(&hits);
    let handler = |hash: u64| {
        let mut of = hits.iter().filter(|h| h.hash == hash);
        match (of.next(), of.next()) {
            (Some(hit), None) => base + hit.start,
            _ => 0,
        }
    };
    let handlers = std::array::from_fn(|i| handler(CALLS[i].hash));
    let switches = SWITCHES.map(|s| handler(s.0));
    if switches.contains(&0) {
        tracing::warn!(?switches, "VIEngine features: a switch of the game's population was not found");
    }
    let _ = SWITCH_HANDLERS.set(switches);
    let found = handlers.iter().filter(|&&h| h != 0).count();
    if found < CALLS.len() {
        tracing::warn!(found, of = CALLS.len(), "VIEngine features: some of the game's functions were not found");
    } else {
        tracing::info!(found, "VIEngine features: the game's functions are found");
    }
    let _ = HANDLERS.set(handlers);
    hits
}

/// _ENABLE_AMBIENT_POPULATION_TYPE(on, type 0 to 3) and _SET_AMBIENT_POPULATION_SUBTYPES_ENABLED(on, bits): the
/// game's own switches of its whole population, read at the start of its work: nothing is asked for at all. The
/// densities above only make it rare (far cars and people came for a moment, user test 2026-12-19 02:51).
/// They only write flags of the game's, all on at its start.
const SWITCHES: [(u64, &[u64]); 2] = [(0xBEF1_70AE_2373_F20A, &[0, 1, 2, 3]), (0xC141_4CDE_1204_9AED, &[7])];
static SWITCH_HANDLERS: OnceLock<[usize; SWITCHES.len()]> = OnceLock::new();

/// The switches' calls due: `(index, on, type)`. Off: again each second, as the game's scripts use them too; on: once.
fn switches_due(off: bool, told: bool, second: bool) -> Vec<(usize, u64, u64)> {
    if !(off && (second || !told) || !off && told) {
        return Vec::new();
    }
    SWITCHES.iter().enumerate().flat_map(|(i, (_, types))| types.iter().map(move |&t| (i, u64::from(!off), t))).collect()
}

/// Applies the switches, on the title's script thread, once the player is in the world: never while it loads (the
/// join stayed on "Connecting", user test 2026-12-19 03:12; cause supposed). Only with everything off: which type stands for what is not known one by one.
pub(crate) fn apply_switches(now_ms: u64, call: impl Fn(usize, &[u64])) {
    static TOLD: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
    static SECOND: AtomicU64 = AtomicU64::new(0);
    let (all, told) = (Feature::Traffic.bit() | Feature::Pedestrians.bit(), TOLD.load(Ordering::Relaxed));
    let off = off() & all == all && viengine_hle::modules::vi_loading::in_world();
    if !off && !told {
        return;
    }
    let Some(handlers) = SWITCH_HANDLERS.get() else { return };
    let second = now_ms.saturating_sub(SECOND.load(Ordering::Relaxed)) >= 1000;
    if second {
        SECOND.store(now_ms, Ordering::Relaxed);
    }
    for (i, on, kind) in switches_due(off, told, second) {
        if handlers[i] != 0 {
            call(handlers[i], &[on, kind]);
        }
    }
    if off != told {
        tracing::info!(off, "VIEngine features: the game's whole population switched at its source");
    }
    TOLD.store(off, Ordering::Relaxed);
}

/// The calls due: `(index, argument)`. `told` holds the features whose
/// natives hold an "off" of ours; one back on is said once more, with its
/// own values, and then left to the game.
fn due(off: u8, told: u8, second: bool) -> Vec<(usize, u32)> {
    CALLS
        .iter()
        .enumerate()
        .filter_map(|(i, c)| {
            let bit = c.feature.bit();
            if off & bit != 0 {
                (matches!(c.when, When::Frame) || second || told & bit == 0).then_some((i, c.off))
            } else {
                (told & bit != 0).then_some((i, c.on))
            }
        })
        .collect()
}

/// Applies what is asked, on the title's script thread; `call` runs a
/// handler with one argument. Cheap when nothing is off.
pub(crate) fn apply(now_ms: u64, call: impl Fn(usize, u64)) {
    static TOLD: AtomicU8 = AtomicU8::new(0);
    static SECOND: AtomicU64 = AtomicU64::new(0);
    let (off, told) = (off(), TOLD.load(Ordering::Relaxed));
    if off | told == 0 {
        return;
    }
    let Some(handlers) = HANDLERS.get() else { return };
    let second = now_ms.saturating_sub(SECOND.load(Ordering::Relaxed)) >= 1000;
    if second {
        SECOND.store(now_ms, Ordering::Relaxed);
    }
    for (i, argument) in due(off, told, second) {
        if handlers[i] != 0 {
            call(handlers[i], u64::from(argument));
        }
    }
    TOLD.store(off, Ordering::Relaxed);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nothing_is_called_until_something_is_off() {
        assert!(due(0, 0, true).is_empty());
    }

    #[test]
    fn off_is_said_each_frame_and_each_second_and_on_once() {
        let t = Feature::Traffic.bit();
        // First: all four. Then the three of each frame; all again each second.
        assert_eq!(due(t, 0, false).len(), 4);
        assert_eq!(due(t, t, false).len(), 3);
        assert_eq!(due(t, t, true).len(), 4);
        assert!(due(t, t, true).iter().all(|&(_, v)| v == ZERO));
        // Back on: the game's own values once, then nothing.
        assert!(due(0, t, false).iter().all(|&(_, v)| v == ONE));
        assert_eq!(due(0, t, false).len(), 4);
        assert!(due(0, 0, true).is_empty());
    }

    #[test]
    fn scenes_and_parked_cars_follow_their_rule_or_their_part() {
        let (t, p) = (Feature::Traffic.bit(), Feature::Pedestrians.bit());
        let (s, k) = (Feature::Scenarios.bit(), Feature::Parked.bit());
        assert_eq!(with_rules(0, false, false), 0);
        assert_eq!(with_rules(0, true, true), s | k);
        assert_eq!(with_rules(t | p, false, false), t | p | s | k);
        assert_eq!((due(s, 0, true).len(), due(k, 0, true).len()), (1, 2));
    }

    #[test]
    fn the_whole_population_is_switched_off_each_second_and_on_once() {
        assert!(switches_due(false, false, true).is_empty());
        let off = switches_due(true, false, false);
        assert_eq!((off.len(), off[0], off[4]), (5, (0, 0, 0), (1, 0, 7)));
        assert!(switches_due(true, true, false).is_empty());
        assert_eq!(switches_due(true, true, true).len(), 5);
        assert!(switches_due(false, true, false).iter().all(|s| s.1 == 1));
    }

    #[test]
    fn the_police_are_suppressed_by_a_true() {
        let p = Feature::Police.bit();
        assert_eq!(due(p, p, true).iter().map(|&(_, v)| v).collect::<Vec<_>>(), [1, 0, 0, 0, 0]);
        assert_eq!(due(0, p, false).iter().map(|&(_, v)| v).collect::<Vec<_>>(), [0, 1, 5, 0, 1]);
    }

    #[test]
    fn a_script_wins_over_the_server_until_it_lets_go() {
        let t = Feature::Traffic.bit();
        assert_eq!(combined(t, 0, 0), t);
        assert_eq!(combined(t, t, 0), 0);
        assert_eq!(combined(0, t, t), t);
        assert_eq!(combined(t, 0, t), t);
    }

    #[test]
    fn every_feature_has_a_name_and_a_call() {
        server_rules(false, true);
        assert!(!enabled(Feature::Police));
        reset();
        server_parts(0b0_0001, true);
        assert!(!enabled(Feature::Traffic) && enabled(Feature::Pedestrians) && enabled(Feature::Police));
        server_parts(0, false);
        assert!(enabled(Feature::Traffic) && !enabled(Feature::Police));
        reset();
        for (name, f) in ["traffic", "pedestrians", "police", "trains", "boats"].iter().zip(Feature::ALL) {
            assert_eq!(Feature::named(name), Some(f));
            assert!(CALLS.iter().any(|c| c.feature == f));
        }
        assert_eq!(Feature::named("money"), None);
    }

    /// Each native is in the real title, once. `VI_TEST_TITLE` is its executable.
    #[test]
    #[ignore = "requires the title's executable (VI_TEST_TITLE)"]
    fn every_native_is_in_the_title_once() {
        let file = std::fs::read(std::env::var_os("VI_TEST_TITLE").unwrap()).unwrap();
        let wanted = crate::multiplayer::features::wanted_hashes();
        let hits = super::super::scan::scan(&file, &wanted);
        for hash in wanted {
            assert_eq!(hits.iter().filter(|h| h.hash == hash).count(), 1, "{hash:016x}");
        }
    }
}
