//! The game's own population, turned off at its source. With the server's ambient rule off (or a
//! script turning the pedestrians or the traffic off), the two functions the game creates every
//! ped and every vehicle through refuse the ones the world puts around by itself: walkers,
//! scenario characters, police, moving and parked cars. They return null, as they do when the
//! game has no room, and the game simply tries again later. What scripts create (VIMP's own
//! players, copies and spawns, the server's resources) is made with the script source and goes
//! through as always. The sweep in [`super::replica`] removes what was there before.
//!
//! Build 1.0.2.1 only: each function is checked against its first bytes before it is detoured.
//! Every creation source the game uses is logged once, refused or not, to check what it stands for.

use std::collections::HashSet;
use std::sync::Mutex;
use std::sync::atomic::{AtomicUsize, Ordering};

use viengine_loader::LoadedImage;

/// `CPed* CreatePedFromParams(params*, bool async)`: every ped the game makes; null if it can't. Both ways end
/// here: the immediate one (0x03B6A750, of one script native only: hooked alone, it saw none of the game's own)
/// and the queue (0x00C638F0) the crowd, the scenarios and most natives go through.
const CREATE_PED: (u32, &[u8]) = (0x00DC_3F60, &[0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x40, 0x8b, 0x79, 0x0c, 0x48, 0x89, 0xce, 0x89, 0xd3]);
/// `CVehicle* CreateVehicleFromParams(params*)`: every vehicle the game makes; null if it can't.
const CREATE_VEHICLE: (u32, &[u8]) = (0x0236_3CB0, &[0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xce, 0xe8, 0xd3, 0xff, 0xff, 0xff, 0x84, 0xc0, 0x74, 0x4c]);
/// `void CarGenerator::DisableIfInOffArea(generator*)`: called as each of the map's vehicle generators loads.
const GENERATOR_LOADS: (u32, &[u8]) = (0x04F1_F5F0, &[0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x30, 0xf6, 0x41, 0x12, 0x02]);
/// `void CarGenerator::SetDisabled(generator*, bool disabled, bool now)`: the game's own switch, its far shell included.
const GENERATOR_OFF: (u32, &[u8]) = (0x0009_19E0, &[0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x41, 0x10, 0x48, 0x89, 0xce]);
/// The byte of a generator with its "gone already" bit (0x2).
const GENERATOR_STATE: usize = 0x12;
/// Where each params block keeps its creation source (`u32`), and the source of a script's creation.
const PED_SOURCE: usize = 0x04;
const VEHICLE_SOURCE: usize = 0x638;
const SCRIPT: u32 = 7;
/// Ped sources of the world itself (1 to 5; 4 the scenarios, 5 the crowd). 0 and 6 stay: the story's own
/// characters, maybe the player's, are made without one.
const WORLDS_PEDS: std::ops::RangeInclusive<u32> = 1..=5;
const SCENARIO: u32 = 4;
/// Vehicle sources of the map's parked-car generators. Refused, the game keeps their far-away shell on
/// screen (a white car with no texture): they are made whole and the replica sweep deletes them at once.
const GENERATED: [u32; 2] = [4, 5];

static PED_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static VEHICLE_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static GENERATOR_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static GENERATOR_SWITCH: AtomicUsize = AtomicUsize::new(0);
static SEEN: Mutex<Option<HashSet<(bool, u32, bool)>>> = Mutex::new(None);

/// The vehicles' takes one argument, the peds' two; the second is passed on as it came.
type Create = unsafe extern "system" fn(usize, usize) -> usize;

/// Detours both creators in the mapped title, before its threads start.
pub(super) fn install(image: &LoadedImage) {
    // The switch first: the generators' filter needs it.
    if let Some(entry) = checked(image, GENERATOR_OFF) {
        GENERATOR_SWITCH.store(entry, Ordering::Release);
    }
    for (what, (rva, bytes), filter, original) in [
        ("peds", CREATE_PED, create_ped as Create, &PED_ORIGINAL),
        ("vehicles", CREATE_VEHICLE, create_vehicle as Create, &VEHICLE_ORIGINAL),
        ("vehicle generators", GENERATOR_LOADS, generator_loads as Create, &GENERATOR_ORIGINAL),
    ] {
        let Ok(entry) = image.code_address(rva) else {
            tracing::warn!(what, "VIEngine population: creator not in the code; the game's own stay");
            continue;
        };
        // SAFETY: code_address checked that the entry is in the mapped code section.
        let have = unsafe { std::slice::from_raw_parts(entry as *const u8, bytes.len()) };
        if have != bytes {
            tracing::warn!(what, "VIEngine population: creator differs from the 1.0.2.1 profile; the game's own stay");
            continue;
        }
        let Some(prologue) = super::native::safe_prologue(entry) else {
            tracing::warn!(what, "VIEngine population: unsupported creator entry");
            continue;
        };
        // SAFETY: build and bytes checked before title startup; same ABI, whole
        // position-independent instructions only.
        match unsafe { viengine_loader::detour(entry, &prologue, &[], filter as usize, original) } {
            Ok(_) => tracing::info!(what, "VIEngine population: creator found"),
            Err(error) => tracing::warn!(what, ?error, "VIEngine population: creator unavailable"),
        }
    }
}

/// The address of a function whose first bytes are the expected ones.
fn checked(image: &LoadedImage, (rva, bytes): (u32, &[u8])) -> Option<usize> {
    let entry = image.code_address(rva).ok()?;
    // SAFETY: code_address checked that the entry is in the mapped code section.
    (unsafe { std::slice::from_raw_parts(entry as *const u8, bytes.len()) } == bytes).then_some(entry)
}

/// Whether the game may make this one: always for a script's, never for the world's own when off.
fn allowed(source: u32, off: bool, scenes_off: bool, ped: bool) -> bool {
    if ped {
        !(off && WORLDS_PEDS.contains(&source) || scenes_off && source == SCENARIO)
    } else {
        source == SCRIPT || !off || GENERATED.contains(&source)
    }
}

fn note(ped: bool, source: u32, made: bool) {
    let mut seen = SEEN.lock().unwrap_or_else(|e| e.into_inner());
    if seen.get_or_insert_with(HashSet::new).insert((ped, source, made)) {
        let what = if ped { "ped" } else { "vehicle" };
        if made {
            tracing::info!(what, source, "VIEngine population: the game makes one");
        } else {
            tracing::info!(what, source, "VIEngine population: the server's ambient rule refuses the game's own");
        }
    }
}

unsafe fn create(params: usize, second: usize, at: usize, ped: bool, original: &AtomicUsize) -> usize {
    if params != 0 {
        let (peds, cars) = super::features::server_cleared();
        let (scenes, _) = super::features::scenes_cleared();
        // Peds are refused only once the player is in the world: the game may wait for one of them while it loads
        // (the join stayed on "Connecting", user test 2026-12-19 03:12; cause supposed).
        let world = !ped || viengine_hle::modules::vi_loading::in_world();
        // SAFETY: the game passes its params block; the source is inside it on this build.
        let source = unsafe { ((params + at) as *const u32).read_unaligned() };
        let made = !world || allowed(source, if ped { peds } else { cars }, scenes, ped);
        note(ped, source, made);
        if !made {
            return 0;
        }
    }
    // SAFETY: detour publishes the original trampoline before the filter runs.
    let next: Create = unsafe { std::mem::transmute(original.load(Ordering::Acquire)) };
    unsafe { next(params, second) }
}

/// One of the map's vehicle generators has loaded: with the parked vehicles off it is turned off at once, before
/// it makes or shows anything. The native that turns off a whole area looks at 750 of them at most, and leaves
/// some kinds: cars were made far away, seen, then swept (user test 2026-12-19 02:51).
unsafe extern "system" fn generator_loads(generator: usize, second: usize) -> usize {
    let switch = GENERATOR_SWITCH.load(Ordering::Acquire);
    // Not while the world loads, as the peds above.
    if generator != 0 && switch != 0 && super::features::scenes_cleared().1 && viengine_hle::modules::vi_loading::in_world() {
        // SAFETY: the game passes a generator it is setting up; same check as the game's own function.
        if unsafe { ((generator + GENERATOR_STATE) as *const u8).read() } & 2 == 0 {
            static SAID: std::sync::Once = std::sync::Once::new();
            SAID.call_once(|| tracing::info!("VIEngine population: the map's vehicle generators are turned off as they load"));
            // SAFETY: the bytes of the switch were checked; what the game's own function calls here.
            let off: unsafe extern "system" fn(usize, u8, u8) = unsafe { std::mem::transmute(switch) };
            unsafe { off(generator, 1, 0) };
        }
        return 0;
    }
    // SAFETY: detour publishes the original trampoline before the filter runs.
    let next: Create = unsafe { std::mem::transmute(GENERATOR_ORIGINAL.load(Ordering::Acquire)) };
    unsafe { next(generator, second) }
}

unsafe extern "system" fn create_ped(params: usize, queued: usize) -> usize {
    // SAFETY: installed only on the ped creator.
    unsafe { create(params, queued, PED_SOURCE, true, &PED_ORIGINAL) }
}

unsafe extern "system" fn create_vehicle(params: usize, second: usize) -> usize {
    // SAFETY: installed only on the vehicle creator.
    unsafe { create(params, second, VEHICLE_SOURCE, false, &VEHICLE_ORIGINAL) }
}

#[test]
fn only_the_worlds_own_are_refused_and_only_when_off() {
    assert!(allowed(SCRIPT, true, true, true));
    assert!(allowed(SCRIPT, false, false, false));
    assert!(allowed(3, false, false, true));
    assert!(!allowed(3, true, true, true));
    assert!(!allowed(0, true, true, false));
    // The player's own and the story's, made without a source.
    assert!(allowed(0, true, true, true) && allowed(6, true, true, true));
    // Only the scenarios are off.
    assert!(!allowed(4, false, true, true) && allowed(5, false, true, true));
    // Parked-car generators: made whole, then swept; never left as a shell.
    assert!(allowed(4, true, true, false));
    assert!(allowed(5, true, true, false));
    assert!(!allowed(5, true, true, true));
}
