//! Shared VI-Engine gameplay synchronization types for multiplayer.
//!
//! Engine capture, application, and transport share this model. Optional
//! fields stay absent until the engine can provide them reliably.

pub const MAX_PLAYERS_PER_BATCH: usize = 64;
pub const MAX_VEHICLES_PER_BATCH: usize = 512;
pub const MAX_EVENTS_PER_BATCH: usize = 4096;
pub const MAX_VOICE_FRAME_BYTES: usize = 64 * 1024;
pub const MAX_VOICE_BYTES_PER_BATCH: usize = 256 * 1024;
pub const MAX_PENDING_BATCHES: usize = 64;
pub const MAX_VEHICLE_SEATS: usize = 8;

/// Server-selected session rules and client presentation preferences.
/// This is configuration data only; the engine still needs to apply these
/// fields on its game thread before they affect the title.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct SessionConfig {
    pub story_coop: bool,
    pub show_game_hud: bool,
    pub show_pause_menu: bool,
    pub show_money: bool,
    pub show_minimap: bool,
    pub show_vehicle_names: bool,
    pub sync_players: bool,
    pub sync_npcs: bool,
    pub sync_vehicles: bool,
    pub sync_world: bool,
    pub sync_weapons: bool,
    pub sync_damage: bool,
    pub sync_animations: bool,
    pub sync_audio: bool,
    pub sync_voice: bool,
}

/// Three-dimensional game-space vector.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vec3 {
    pub x: f32,
    pub y: f32,
    pub z: f32,
}
impl Vec3 {
    fn is_finite(self) -> bool {
        self.x.is_finite() && self.y.is_finite() && self.z.is_finite()
    }
}

/// Partial position, orientation, and velocity for an entity.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct TransformState {
    pub position: Option<Vec3>,
    /// Pitch, roll, yaw in radians.
    pub rotation: Option<Vec3>,
    pub velocity: Option<Vec3>,
}
impl TransformState {
    fn is_finite(self) -> bool {
        self.position.is_none_or(Vec3::is_finite)
            && self.rotation.is_none_or(Vec3::is_finite)
            && self.velocity.is_none_or(Vec3::is_finite)
    }
}

/// Current animation clip and playback state.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct AnimationState {
    pub dictionary_hash: u32,
    pub clip_hash: u32,
    pub flags: u32,
    pub playback_rate: f32,
    /// Normalized clip time in the range 0..=1.
    pub phase: f32,
}

/// Aim state needed to render other players and reproduce their shots.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct AimState {
    pub origin: Vec3,
    pub direction: Vec3,
    pub aiming: bool,
}

/// Broad vehicle-seat role when the exact seat index is unavailable.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VehicleSeatRole {
    Driver,
    AircraftPilot,
    Passenger,
}

/// What the game says of this player beyond a position, sent as one line the
/// server relays whole.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct FullState {
    /// When it was read, in this game's own milliseconds.
    pub at_ms: u64,
    pub health: i32,
    /// The model of the vehicle driven (0: none), or whose vehicle this player rides in.
    pub vehicle: u64,
    pub world_key: Option<u32>,
    pub flight: Option<[f32; 6]>,
    pub spin: Option<[f32; 3]>,
    pub preferred_seat: Option<u8>,
    pub owner: u32,
    pub heading: Option<f32>,
    pub velocity: Option<Vec3>,
    pub rotation: Vec3,
    pub flags: u32,
    pub weapon: u32,
    /// Where the camera looks: yaw and pitch, radians.
    pub aim: [f32; 2],
    /// Shots fired since the game started.
    pub shots: u32,
}

/// Replicated player state. Unknown engine fields remain absent.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PlayerSnapshot {
    pub player_id: u32,
    pub sequence: u32,
    pub model_hash: Option<u32>,
    pub transform: TransformState,
    /// Entity heading in radians, in the range [0, 2π).
    pub heading: Option<f32>,
    pub health: Option<f32>,
    pub armour: Option<f32>,
    pub weapon_hash: Option<u32>,
    pub aim: Option<AimState>,
    pub animation: Option<AnimationState>,
    pub in_vehicle: Option<u32>,
    pub seat_index: Option<i8>,
    pub seat_role: Option<VehicleSeatRole>,
    pub state_flags: u32,
    pub full: Option<FullState>,
}

/// Replicated vehicle state, including occupants and damage state.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct VehicleSnapshot {
    pub vehicle_id: u32,
    pub owner_id: Option<u32>,
    pub model_hash: Option<u32>,
    pub transform: TransformState,
    pub body_health: Option<f32>,
    pub engine_health: Option<f32>,
    pub damage_mask: Option<u64>,
    pub occupants: [Option<u32>; MAX_VEHICLE_SEATS],
    pub state_flags: u32,
}

/// Server-owned environment state.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct WorldSnapshot {
    pub game_time_minutes: u16,
    pub weather_hash: u32,
    pub rain: f32,
    pub wind: f32,
    pub wind_direction: f32,
    pub blackout: bool,
}

/// Animation transition/action with event timing beyond periodic snapshots.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct AnimationEvent {
    pub player_id: u32,
    pub dictionary_hash: u32,
    pub clip_hash: u32,
    pub flags: u32,
    pub playback_rate: f32,
    pub phase: f32,
}

/// A fired shot, separate from continuous aim state.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct ShotEvent {
    pub shooter_id: u32,
    pub shot_id: u32,
    pub weapon_hash: u32,
    pub origin: Vec3,
    pub direction: Vec3,
    pub target_position: Option<Vec3>,
    pub target_entity: Option<u32>,
}

/// Server-verifiable damage event.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct DamageEvent {
    pub victim_id: u32,
    pub source_id: Option<u32>,
    pub weapon_hash: u32,
    pub amount: f32,
    pub hit_position: Option<Vec3>,
    pub hit_bone: u32,
}

/// Vehicle actions not represented by transform snapshots alone.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VehicleActionKind {
    Enter,
    Exit,
    SeatChange,
    Door,
    Tire,
    Engine,
    Horn,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VehicleAction {
    pub actor_id: u32,
    pub vehicle_id: u32,
    pub kind: VehicleActionKind,
    pub index: i8,
    pub value: i32,
}

/// One-shot spatial game sound.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct AudioEvent {
    pub source_entity: Option<u32>,
    pub sound_set_hash: u32,
    pub sound_hash: u32,
    pub position: Vec3,
    pub gain: f32,
    pub range: f32,
    pub flags: u32,
}

/// Encoded voice data is carried separately from low-rate world snapshots.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct VoiceFrame {
    pub player_id: u32,
    pub sequence: u32,
    pub codec: u16,
    pub sample_rate: u32,
    pub payload: Vec<u8>,
}

/// Discrete state changes carried alongside periodic snapshots.
#[derive(Clone, Debug, PartialEq)]
pub enum SyncEvent {
    PlayerJoined(PlayerSnapshot),
    PlayerLeft { player_id: u32 },
    VehicleCreated(VehicleSnapshot),
    VehicleRemoved { vehicle_id: u32 },
    Animation(AnimationEvent),
    Shot(ShotEvent),
    Damage(DamageEvent),
    Vehicle(VehicleAction),
    Audio(AudioEvent),
    Voice(VoiceFrame),
}

/// A bounded unit of replicated game state ready for transport encoding.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct SyncBatch {
    pub sequence: u64,
    pub server_time_ms: u64,
    pub players: Vec<PlayerSnapshot>,
    pub vehicles: Vec<VehicleSnapshot>,
    pub world: Option<WorldSnapshot>,
    pub events: Vec<SyncEvent>,
}

/// Why a batch must be rejected before encoding or applying it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ValidationError {
    TooManyPlayers,
    TooManyVehicles,
    TooManyEvents,
    VoiceFrameTooLarge,
    InvalidNumericState,
}

fn player_numeric_state_valid(player: &PlayerSnapshot) -> bool {
    player.transform.is_finite()
        && player
            .heading
            .is_none_or(|heading| heading.is_finite() && (0.0..std::f32::consts::TAU).contains(&heading))
        && player.health.is_none_or(f32::is_finite)
        && player.armour.is_none_or(f32::is_finite)
        && player
            .aim
            .is_none_or(|aim| aim.origin.is_finite() && aim.direction.is_finite())
        && player.animation.is_none_or(|anim| {
            anim.playback_rate.is_finite()
                && anim.phase.is_finite()
                && (0.0..=1.0).contains(&anim.phase)
        })
}

impl SyncBatch {
    /// Checks batch bounds and rejects NaN or infinite gameplay values.
    pub fn validate(&self) -> Result<(), ValidationError> {
        if self.players.len() > MAX_PLAYERS_PER_BATCH {
            return Err(ValidationError::TooManyPlayers);
        }
        if self.vehicles.len() > MAX_VEHICLES_PER_BATCH {
            return Err(ValidationError::TooManyVehicles);
        }
        if self.events.len() > MAX_EVENTS_PER_BATCH {
            return Err(ValidationError::TooManyEvents);
        }

        if self.players.iter().any(|p| !player_numeric_state_valid(p)) {
            return Err(ValidationError::InvalidNumericState);
        }
        for vehicle in &self.vehicles {
            if !vehicle.transform.is_finite()
                || vehicle.body_health.is_some_and(|x| !x.is_finite())
                || vehicle.engine_health.is_some_and(|x| !x.is_finite())
            {
                return Err(ValidationError::InvalidNumericState);
            }
        }
        if let Some(world) = self.world
            && (!world.rain.is_finite()
                || !world.wind.is_finite()
                || !world.wind_direction.is_finite())
        {
            return Err(ValidationError::InvalidNumericState);
        }

        let mut voice_bytes = 0usize;
        for event in &self.events {
            match event {
                SyncEvent::PlayerJoined(player) if !player_numeric_state_valid(player) => {
                    return Err(ValidationError::InvalidNumericState);
                }
                SyncEvent::VehicleCreated(vehicle)
                    if !vehicle.transform.is_finite()
                        || vehicle.body_health.is_some_and(|x| !x.is_finite())
                        || vehicle.engine_health.is_some_and(|x| !x.is_finite()) =>
                {
                    return Err(ValidationError::InvalidNumericState);
                }
                SyncEvent::Animation(anim)
                    if !anim.playback_rate.is_finite()
                        || !anim.phase.is_finite()
                        || !(0.0..=1.0).contains(&anim.phase) =>
                {
                    return Err(ValidationError::InvalidNumericState);
                }
                SyncEvent::Shot(shot)
                    if !shot.origin.is_finite()
                        || !shot.direction.is_finite()
                        || shot.target_position.is_some_and(|p| !p.is_finite()) =>
                {
                    return Err(ValidationError::InvalidNumericState);
                }
                SyncEvent::Damage(damage)
                    if !damage.amount.is_finite()
                        || damage.amount < 0.0
                        || damage.hit_position.is_some_and(|p| !p.is_finite()) =>
                {
                    return Err(ValidationError::InvalidNumericState);
                }
                SyncEvent::Audio(audio)
                    if !audio.position.is_finite()
                        || !audio.gain.is_finite()
                        || !audio.range.is_finite()
                        || audio.range < 0.0 =>
                {
                    return Err(ValidationError::InvalidNumericState);
                }
                SyncEvent::Voice(frame) => {
                    if frame.payload.len() > MAX_VOICE_FRAME_BYTES {
                        return Err(ValidationError::VoiceFrameTooLarge);
                    }
                    voice_bytes = voice_bytes.saturating_add(frame.payload.len());
                    if voice_bytes > MAX_VOICE_BYTES_PER_BATCH {
                        return Err(ValidationError::VoiceFrameTooLarge);
                    }
                }
                _ => {}
            }
        }
        Ok(())
    }
}

/// Non-blocking queue access result. Producers can retry or account for a
/// rejected batch; this queue never waits for the network worker.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum QueueError {
    ZeroCapacity,
    CapacityTooLarge,
    Full,
    Contended,
    Poisoned,
    InvalidBatch(ValidationError),
}

/// Bounded handoff from engine capture/application to network I/O.
///
/// The mutex is only acquired with try_lock, so the game thread never waits
/// for a network worker that is reading or draining the queue.
pub struct SyncQueue {
    capacity: usize,
    batches: std::sync::Mutex<std::collections::VecDeque<SyncBatch>>,
}

impl SyncQueue {
    /// Creates a preallocated queue with a fixed maximum number of batches.
    pub fn new(capacity: usize) -> Result<Self, QueueError> {
        if capacity == 0 {
            return Err(QueueError::ZeroCapacity);
        }
        if capacity > MAX_PENDING_BATCHES {
            return Err(QueueError::CapacityTooLarge);
        }
        Ok(Self {
            capacity,
            batches: std::sync::Mutex::new(std::collections::VecDeque::with_capacity(capacity)),
        })
    }

    /// Enqueues one valid batch without waiting. On failure, returns the batch
    /// so the caller can retry or record the dropped update.
    pub fn try_push(&self, batch: SyncBatch) -> Result<(), (QueueError, SyncBatch)> {
        if let Err(error) = batch.validate() {
            return Err((QueueError::InvalidBatch(error), batch));
        }
        match self.batches.try_lock() {
            Ok(mut batches) if batches.len() < self.capacity => {
                batches.push_back(batch);
                Ok(())
            }
            Ok(_) => Err((QueueError::Full, batch)),
            Err(std::sync::TryLockError::WouldBlock) => Err((QueueError::Contended, batch)),
            Err(std::sync::TryLockError::Poisoned(_)) => Err((QueueError::Poisoned, batch)),
        }
    }

    /// Removes the oldest batch without waiting.
    pub fn try_pop(&self) -> Result<Option<SyncBatch>, QueueError> {
        match self.batches.try_lock() {
            Ok(mut batches) => Ok(batches.pop_front()),
            Err(std::sync::TryLockError::WouldBlock) => Err(QueueError::Contended),
            Err(std::sync::TryLockError::Poisoned(_)) => Err(QueueError::Poisoned),
        }
    }

    /// Returns the current queue length without waiting.
    pub fn try_len(&self) -> Result<usize, QueueError> {
        match self.batches.try_lock() {
            Ok(batches) => Ok(batches.len()),
            Err(std::sync::TryLockError::WouldBlock) => Err(QueueError::Contended),
            Err(std::sync::TryLockError::Poisoned(_)) => Err(QueueError::Poisoned),
        }
    }

    pub const fn capacity(&self) -> usize {
        self.capacity
    }
}
