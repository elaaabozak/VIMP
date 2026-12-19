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

/// `CPed* CreatePedFromParams(params*)`: every ped the game makes; null if it can't.
const CREATE_PED: (u32, &[u8]) = (0x03B6_A750, &[0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x30, 0x80, 0x79, 0x08, 0x22, 0x48, 0x89, 0xce]);
/// `CVehicle* CreateVehicleFromParams(params*)`: every vehicle the game makes; null if it can't.
const CREATE_VEHICLE: (u32, &[u8]) = (0x0236_3CB0, &[0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xce, 0xe8, 0xd3, 0xff, 0xff, 0xff, 0x84, 0xc0, 0x74, 0x4c]);
/// Where each params block keeps its creation source (`u32`), and the source of a script's creation.
const PED_SOURCE: usize = 0x04;
const VEHICLE_SOURCE: usize = 0x638;
const SCRIPT: u32 = 7;
/// Vehicle sources of the map's parked-car generators. Refused, the game keeps their far-away shell on
/// screen (a white car with no texture): they are made whole and the replica sweep deletes them at once.
const GENERATED: [u32; 2] = [4, 5];

static PED_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static VEHICLE_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static SEEN: Mutex<Option<HashSet<(bool, u32, bool)>>> = Mutex::new(None);

type Create = unsafe extern "system" fn(usize) -> usize;

/// Detours both creators in the mapped title, before its threads start.
pub(super) fn install(image: &LoadedImage) {
    for (what, (rva, bytes), filter, original) in [
        ("peds", CREATE_PED, create_ped as Create, &PED_ORIGINAL),
        ("vehicles", CREATE_VEHICLE, create_vehicle as Create, &VEHICLE_ORIGINAL),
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

/// Whether the game may make this one: always for a script's, never for the world's own when off.
fn allowed(source: u32, off: bool, ped: bool) -> bool {
    source == SCRIPT || !off || (!ped && GENERATED.contains(&source))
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

unsafe fn create(params: usize, at: usize, ped: bool, original: &AtomicUsize) -> usize {
    if params != 0 {
        let (peds, cars) = super::features::server_cleared();
        // SAFETY: the game passes its params block; the source is inside it on this build.
        let source = unsafe { ((params + at) as *const u32).read_unaligned() };
        let made = allowed(source, if ped { peds } else { cars }, ped);
        note(ped, source, made);
        if !made {
            return 0;
        }
    }
    // SAFETY: detour publishes the original trampoline before the filter runs.
    let next: Create = unsafe { std::mem::transmute(original.load(Ordering::Acquire)) };
    unsafe { next(params) }
}

unsafe extern "system" fn create_ped(params: usize) -> usize {
    // SAFETY: installed only on the ped creator.
    unsafe { create(params, PED_SOURCE, true, &PED_ORIGINAL) }
}

unsafe extern "system" fn create_vehicle(params: usize) -> usize {
    // SAFETY: installed only on the vehicle creator.
    unsafe { create(params, VEHICLE_SOURCE, false, &VEHICLE_ORIGINAL) }
}

#[test]
fn only_the_worlds_own_are_refused_and_only_when_off() {
    assert!(allowed(SCRIPT, true, true));
    assert!(allowed(SCRIPT, false, false));
    assert!(allowed(3, false, true));
    assert!(!allowed(3, true, true));
    assert!(!allowed(0, true, false));
    // Parked-car generators: made whole, then swept; never left as a shell.
    assert!(allowed(4, true, false));
    assert!(allowed(5, true, false));
    assert!(!allowed(5, true, true));
}
