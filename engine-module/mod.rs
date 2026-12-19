//! VIEngine's multiplayer module: one part of the one program. Solo, none of
//! it runs. It joins a server ([`network`]), reads and drives the game on its
//! own script thread ([`native`]), turns the game's functions on and off for
//! the session ([`features`]), and runs the server's Lua for the player
//! ([`lua`]), which can draw its own pages.
//!
//! This file holds the local player's state: engine reads stay on the
//! gameplay thread, the network worker gets stable copies.

pub mod features;
mod calls;
mod lua;
pub(crate) mod native;
mod netdebug;
mod minimap;
pub mod network;
mod native_entities;
mod appearance;
mod arrival;
mod replica;
mod rules;
mod game_parts;
mod scripts;
mod game_locks;
mod study;
mod population;
mod characters;
mod cache;
#[allow(dead_code)] // the next step's: the remote players' entities
mod registry;
pub mod resources;
mod scan;
mod voice;
mod secure;
pub mod sync;

use std::sync::atomic::{AtomicBool, AtomicU8, AtomicU32, AtomicU64, Ordering};

use viengine_hle::vehicle::{PlayerPosition, Seat};

static VERSION: AtomicU64 = AtomicU64::new(0);
static VALID: AtomicBool = AtomicBool::new(false);
static X: AtomicU32 = AtomicU32::new(0);
static Y: AtomicU32 = AtomicU32::new(0);
static Z: AtomicU32 = AtomicU32::new(0);
static WEAPON_VALID: AtomicBool = AtomicBool::new(false);
static WEAPON_HASH: AtomicU32 = AtomicU32::new(0);
static SEAT: AtomicU8 = AtomicU8::new(Seat::None as u8);

/// A consistent local-player sample from the supported engine build.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LocalPlayerSample {
    pub position: PlayerPosition,
    pub weapon_hash: Option<u32>,
    pub seat: Seat,
}

/// Publishes data read from the engine after its gameplay update.
/// The selected script-native thread is the only writer.
pub(crate) fn publish_local_state(
    position: Option<PlayerPosition>,
    weapon_hash: Option<u32>,
    seat: Seat,
) {
    // Odd versions mark a write in progress; even versions describe one sample.
    let version = VERSION.fetch_add(1, Ordering::AcqRel);
    if let Some(position) = position {
        X.store(position.x.to_bits(), Ordering::Relaxed);
        Y.store(position.y.to_bits(), Ordering::Relaxed);
        Z.store(position.z.to_bits(), Ordering::Relaxed);
        VALID.store(true, Ordering::Relaxed);
    } else {
        VALID.store(false, Ordering::Relaxed);
    }

    if let Some(hash) = weapon_hash {
        WEAPON_HASH.store(hash, Ordering::Relaxed);
        WEAPON_VALID.store(true, Ordering::Relaxed);
    } else {
        WEAPON_VALID.store(false, Ordering::Relaxed);
    }
    SEAT.store(seat as u8, Ordering::Relaxed);
    VERSION.store(version.wrapping_add(2), Ordering::Release);
}

/// Returns a consistent copy without accessing game memory.
pub fn local_player_sample() -> Option<LocalPlayerSample> {
    for _ in 0..3 {
        let before = VERSION.load(Ordering::Acquire);
        if before == 0 || before & 1 != 0 {
            continue;
        }

        let valid = VALID.load(Ordering::Relaxed);
        let sample = LocalPlayerSample {
            position: PlayerPosition {
                x: f32::from_bits(X.load(Ordering::Relaxed)),
                y: f32::from_bits(Y.load(Ordering::Relaxed)),
                z: f32::from_bits(Z.load(Ordering::Relaxed)),
            },
            weapon_hash: WEAPON_VALID
                .load(Ordering::Relaxed)
                .then(|| WEAPON_HASH.load(Ordering::Relaxed)),
            seat: match SEAT.load(Ordering::Relaxed) {
                0 => Seat::None,
                1 => Seat::Driver,
                2 => Seat::AircraftPilot,
                3 => Seat::Passenger,
                _ => continue,
            },
        };

        if before == VERSION.load(Ordering::Acquire) {
            return valid.then_some(sample);
        }
    }
    None
}

/// Returns the position from the latest consistent local-player sample.
pub fn local_player_position() -> Option<PlayerPosition> {
    local_player_sample().map(|sample| sample.position)
}

/// Builds a partial sync record from the latest verified local sample.
/// Fields unavailable in the current engine capture remain None.
pub fn local_player_sync_snapshot(
    player_id: u32,
    sequence: u32,
) -> Option<crate::multiplayer::sync::PlayerSnapshot> {
    let sample = local_player_sample()?;
    let seat_role = match sample.seat {
        Seat::None => None,
        Seat::Driver => Some(crate::multiplayer::sync::VehicleSeatRole::Driver),
        Seat::AircraftPilot => Some(crate::multiplayer::sync::VehicleSeatRole::AircraftPilot),
        Seat::Passenger => Some(crate::multiplayer::sync::VehicleSeatRole::Passenger),
    };
    Some(crate::multiplayer::sync::PlayerSnapshot {
        player_id,
        sequence,
        heading: None,
        model_hash: None,
        transform: crate::multiplayer::sync::TransformState {
            position: Some(crate::multiplayer::sync::Vec3 {
                x: sample.position.x,
                y: sample.position.y,
                z: sample.position.z,
            }),
            rotation: None,
            velocity: None,
        },
        health: None,
        armour: None,
        weapon_hash: sample.weapon_hash,
        aim: None,
        animation: None,
        in_vehicle: None,
        seat_index: None,
        seat_role,
        state_flags: 0,
        full: replica::full_state(),
    })
}
