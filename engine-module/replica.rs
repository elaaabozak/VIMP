//! What a remote player's copy does beyond walking, and what this player's
//! game says of itself: health, weapon, aim, shots, jumps, climbs, crouch,
//! falls, the vehicle driven and its damage, the shared clock and weather.
//!
//! The natives and their arguments are those the project's previous sync
//! module used in this same build of the game (1.0.2.1), and so are the wire
//! fields, which the server already relays. One that is not found, or that
//! faults, only takes its own effect away. Everything here runs on the game's
//! script thread; the network thread only leaves messages ([`Inbox`]).

use std::cell::{Cell, RefCell};
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::atomic::{AtomicI32, AtomicU32, AtomicUsize, Ordering};
use std::sync::{LazyLock, Mutex};
use std::time::{Duration, Instant};

use super::appearance::{self, Dress, Look, Moved, Objects, Own, Paint};
use super::network::{self, RemotePlayerSnapshot as Player};
use super::sync::{FullState, Vec3};

/// A game entity: two script cells.
pub(super) type Handle = [u64; 2];
pub(super) type Cells = [u64; 8];

pub(super) const SEATED: u32 = 1;
pub(super) const JUMPING: u32 = 2;
pub(super) const ROTATION: u32 = 4;
/// Its height is not known (the server console's test players): the ground's is taken.
pub(super) const GROUNDED: u32 = 8;
pub(super) const CLIMBING: u32 = 16;
pub(super) const AIMING: u32 = 32;
pub(super) const CROUCHED: u32 = 64;
pub(super) const FALLEN: u32 = 128;
pub(super) const IMPACT: u32 = 256;

#[path = "signals.rs"]
mod signals;
pub(super) use signals::{observe_lights, set_indicators, set_lights};

const UNARMED: u32 = 0xA271_9263;
const PISTOL: u32 = 0x1B06_D571;

macro_rules! natives {
    ($($name:ident = $hash:literal,)*) => {
        #[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
        pub(super) enum N { $($name,)* }
        const TABLE: &[(N, u64)] = &[$((N::$name, $hash),)*];
    };
}
natives! {
    Coords = 0x6C66_0BB2_5792_A0F9,
    Heading = 0x91D0_AAF8_3DCF_226A,
    Model = 0x6DEF_2C9A_2589_560C,
    Exists = 0xD1F0_E988_2BD4_2914,
    Health = 0x158C_3F08_7DC9_7878,
    MaxHealth = 0x92E8_F3C3_EA28_A89F,
    SetHealth = 0x7420_54EA_53D8_9812,
    Dead = 0x18AF_B445_82A4_E077,
    DamagedBy = 0xEEBC_5379_8491_8413,
    ForgetDamage = 0xB231_02F0_44E6_5382,
    Velocity = 0x2730_6B56_B7FA_2D4E,
    SetVelocity = 0x9169_2E90_E366_4484,
    Rotation = 0x3CD3_4B70_1F63_5079,
    SetRotation = 0x0121_BBE1_6337_CEB2,
    SetTurning = 0x6C02_4422_F1CA_C1EA,
    SetCoords = 0x53E2_5C7A_DC65_CCAE,
    SetHeading = 0xBA3B_9AE4_30D4_63F9,
    Mission = 0xF7D1_A791_23E6_3D77,
    Invincible = 0x3BD9_0347_5A3C_78C9,
    ConfigFlag = 0x40BE_3B9C_E6EC_01B3,
    Jumping = 0xFF5F_4068_3125_43A6,
    Climbing = 0xB740_19DC_AC17_34B0,
    Ducking = 0x4A3A_1814_99F7_9EF6,
    CoverAim = 0x95CC_FF1A_C667_4ED8,
    CoverEnter = 0xC81A_652A_609A_243A,
    Ragdoll = 0xA7E3_A4AA_B81B_1688,
    CanRagdoll = 0xA95A_B1D5_4ED7_C88F,
    CanRagdollImpact = 0x16F5_45DA_2066_C11A,
    KnockOut = 0xF5B6_A5D7_06FB_D80F,
    Jump = 0xFB1F_984E_F51B_F79E,
    Climb = 0xBCAE_ED0E_7626_033D,
    Duck = 0x6794_53DC_5EB4_A040,
    GoTo = 0xB0E1_9074_2894_A84B,
    AimGoTo = 0xC7A4_753F_EECE_A54C,
    DesiredPace = 0x8E96_ED3A_E167_D537,
    MinPace = 0x966C_42A6_58E1_B4E8,
    ClearMinPace = 0xE15F_C0E5_0D63_2A34,
    AimCam = 0x46F6_1F88_9670_BA90,
    CamRotation = 0xA7D6_A859_FDAD_2D4A,
    Shooting = 0x32F8_0E5E_CB9E_97D7,
    Shoot = 0xF485_D074_1C58_8BD1,
    HeldSpec = 0x5EBD_4F93_250C_D485,
    Armed = 0xF5C1_568E_3496_F097,
    CurrentWeapon = 0x465F_E2AB_C578_1BB4,
    SetWeapon = 0xAB68_83F3_5209_6D4D,
    // GET_DEFAULT_UNARMED_WEAPON_HASH (ped): this game's "no weapon" (0xA2719263 is another game's).
    Unarmed = 0x12D1_91DE_F700_EF66,
    VehicleIn = 0xE5D1_5782_9F6B_52FE,
    InVehicle = 0xD864_4624_5C11_B5F8,
    HornPressed = 0x379E_C409_C764_E2E7,
    HornPlay = 0x7301_8455_AC00_2583,
    HornStop = 0xF11E_7CCD_193A_47CC,
    SirenOn = 0x2BD8_340A_7E06_12F6,
    SirenSet = 0xBF8D_B170_0AE9_3DC1,
    // SET_VEHICLE_HAS_MUTED_SIRENS (vehicle, bool), read in its handler.
    MuteSirens = 0xA8F2_1F3C_1960_BF50,
    // _SET_VEHICLE_SPECIAL_LIGHTS (vehicle, bool): the game's scripts turn a siren on with it (supposed, native.rs).
    SpecialLights = 0x1B91_07B9_A2DD_FF65,
    HeadlightState = 0x869C_1F48_18C6_90F1,
    RadioTuned = 0x54A9_D57A_BE78_4094,
    RadioStation = 0x3834_62BD_52AD_0E50,
    RadioChange = 0xBB47_85FF_35F1_69D8,
    Lights = 0x6AD3_5182_9D60_F5F1,
    Beam = 0x9408_EC23_8C9C_66B2,
    Indicator = 0x1561_A233_A564_614A,
    SeatPed = 0x8F49_AC99_44BF_22DD,
    Collided = 0x38B0_6F00_20E7_8AE1,
    SeatFree = 0x355B_131B_1FAD_3E4E,
    EnterVehicle = 0xB92F_6357_3DF1_AF55,
    IntoVehicle = 0x61E3_F9C2_08A4_F29D,
    // These seven: ids and arguments from the GTA VI NativeDB (ScriptHook VI, CC BY 4.0).
    LeaveVehicle = 0x5B6F_41FD_2C24_319E,
    EngineOn = 0x3465_D187_49B3_05EB,
    Handbrake = 0x3B16_68EF_6E41_AE51,
    SteerBias = 0x1611_B03C_7B25_51EE,
    DeletePed = 0x066C_9A3A_33F1_0EBF,
    StandStill = 0x126C_E6A6_6E64_1EC1,
    FaceHeading = 0x6780_E0C2_6C46_C5C8,
    RequestModel = 0x9DB9_03CF_05D7_01C5,
    ModelLoaded = 0x622A_2E49_ED7C_4747,
    MakeSet = 0xCCDF_F9A5_5E50_E9F7,
    DropSet = 0xEFAB_646D_8ED4_3960,
    SetSize = 0x539F_E756_AA0D_1C8A,
    SetItem = 0xF054_89ED_D8A5_D1D3,
    Near = 0xF9AC_E1E1_A64A_83B4,
    ItemVehicle = 0xE8C8_E64C_1A87_3751,
    DeleteVehicle = 0x73B5_8F07_1DF5_6F62,
    DeleteEntity = 0x42E6_5B68_B32C_7387,
    OnGround = 0x6188_D2D6_6A78_6EC4,
    AskCollision = 0x9D5F_CC36_F5C8_DF0E,
    CollisionHere = 0xAD46_30A3_414E_9FF6,
    SetCollision = 0xF6BA_C473_0990_7DF6,
    ClockHours = 0x3D4E_6E66_37D3_0DF7,
    ClockMinutes = 0x47DC_2440_B1E9_DDCE,
    SetClock = 0x04D2_1127_C5AD_3A60,
    RainLevel = 0x3ECF_DDB4_6CE4_A0B3,
    WindDirection = 0xA0A8_2DD5_D52B_BF6E,
    ClearWind = 0xA117_AF47_CF2C_2E11,
    Projectile = 0x45C3_1B9F_8782_A497,
    WindSpeed = 0xFBEE_AF5B_0048_18B1,
    SetRain = 0xD97C_F029_E6C2_03FA,
    SetWindSpeed = 0x23FB_5660_2FF3_D27D,
    Spin = 0x9749_C5EA_51F1_FB46,
    WeatherNext = 0x09D5_557C_AEFD_E2C9,
    SetWeatherNow = 0x01F6_A4A5_A6E8_B0E5,
    SetWeatherState = 0x5E21_92A2_05C1_C357,
    ExplosionIn = 0x27D3_446F_29D2_27B9,
    ExplosionInBox = 0xEC5D_A52C_7C6E_45BC,
    AddExplosion = 0x9B2B_2FE9_27B5_6E85,
    DoorOpen = 0xC385_6EF8_851E_6EEB,
    DoorBroken = 0xFD52_CBFD_1686_44A9,
    OpenDoor = 0x5B98_DBED_AAF3_1C6D,
    ShutDoor = 0xE02F_15F6_95C3_DB46,
    BreakDoor = 0x5E39_287F_6999_30DF,
    TyreBurst = 0x0522_993D_5719_2214,
    BurstTyre = 0x7EBE_F0D1_E7E8_8C8D,
    WindowIntact = 0xC1FA_4ED3_F186_EF59,
    RemoveWindow = 0xEA0D_220E_8BA0_EA5D,
    BodyHealth = 0x81CC_3E91_BDEE_C47A,
    EngineHealth = 0xBC4D_DF7E_6F24_0053,
    PetrolLevel = 0x9D38_25FF_88C2_ACF0,
    SetBodyHealth = 0x0D73_985F_AA33_551B,
    SetEngineHealth = 0x74B9_AB10_7423_A466,
    Repair = 0x562E_51A9_867E_ED7D,
    OutfitMake = 0xF3C8_7E2F_9F2F_F6B1,
    OutfitCapture = 0xB50C_7619_AE6B_8700,
    OutfitDrop = 0x8D7F_C247_5110_7432,
    OutfitAdd = 0x7022_29C7_0178_11F7,
    OutfitRequest = 0xAFA0_9F8B_EEEE_7FB7,
    OutfitLoaded = 0xFCB8_DFE9_6657_55DB,
    OutfitWear = 0x33E8_0177_B03D_A5B6,
    VehiclePreset = 0x6641_A3E9_5C5A_9BCF,
    VehicleItemOn = 0xF8D9_720A_B963_3C40,
    VehicleItemOff = 0xBAF4_5734_DD93_7C4E,
    ItemPed = 0xBF98_232B_C004_EAAC,
    ItemObject = 0xAFE3_1A23_E7FE_CC6D,
    Attached = 0x40A6_3F48_1195_29C5,
    IsMission = 0xB24B_442E_EC7E_6F09,
    // IS_PED_USING_ANY_SCENARIO (ped) -> bool: name from the native reference, not seen in game yet.
    InScenario = 0x7F07_AEBC_A854_B5CF,
    ObjectBroken = 0xB633_BC1D_7540_48F3,
    BreakObject = 0x4064_66F5_5553_0CC3,
    SpecModel = 0x7452_32A5_EAF4_CDBF,
    Resurrect = 0x7463_9FCA_8E43_717C,
    BlockControl = 0xF863_0943_0166_4992,
    BlockControls = 0xEF83_5089_D654_67A5,
    PlayerIndex = 0x26A8_372B_B81C_7A4F,
    FreeAimAt = 0xF47C_F152_597E_83EE,
    TargetOf = 0x6637_598F_5199_C222,
    BlipAdd = 0x0969_2FFD_AAB2_62AC,
    BlipSprite = 0xF812_ADA3_8B08_B2CD,
    BlipScale = 0x84D0_5DA8_2C78_BBE9,
    BlipRemove = 0xB855_5AB5_0D3C_3625,
    JackTarget = 0x6042_CBD2_AB79_5862,
    ClearTasksNow = 0x834C_DF67_555C_B075,
    LootTarget = 0x1BAF_6545_A8D3_4CFD,
    NotLootable = 0x0DE5_F3C5_6D17_809F,
    FullyLooted = 0x7001_6772_9430_A0C2,
    // _PREVENT_ENTITY_INTERACTION (entity, bool), read in its handler.
    PreventInteraction = 0xFB52_909D_66F4_178B,
    // _GET_ENTITY_INTERACTION_ENABLED (entity, place 0 to 3), _SET_ENTITY_INTERACTION_ENABLED (entity, place, on, sent).
    InteractionOn = 0x84E5_854E_21FE_B0E7,
    SetInteraction = 0x7B6D_151A_C33A_A2EA,
    // _BLOCK_ENTITY_INTERACTION (entity, bool), _SET_BLOCK_ENTITY_FOR_PLAYER_INTERACTION (player, entity, bool), and
    // whether it is in that list. All read in their handlers.
    BlockObject = 0x6B50_ABCA_E5A2_3505,
    BlockForPlayer = 0xB755_62FC_1AFD_D722,
    IsBlocked = 0xD77E_69A9_8E34_41C5,
    NoCrashSlowMotion = 0xDF8B_1477_D845_EC92,
    AbilityActive = 0x8256_9A0F_4E9D_DC34,
    AbilityDisabled = 0x10FE_878A_519C_8447,
    AbilityReset = 0x5C6F_8422_C801_AE63,
    TimeScale = 0xAC6F_A543_38A2_1472,
    SetTimeScale = 0xAF7A_B7A9_697D_509F,
    CinematicCam = 0xCE55_2407_4083_87F8,
    ResetSlowMotion = 0xE682_DACD_6162_0579,
    StuntJumps = 0x58B0_86DF_D377_A745,
    ResetCam = 0x9594_1094_E5DD_8264,
    BecomePed = 0x0AB7_68C9_0340_657C,
    Visible = 0x7CD0_27BC_1586_0A21,
    // SET_ENTITY_VISIBLE (entity, bool): the game's scripts show their characters with it.
    ScriptVisible = 0x37B2_7ED0_E86B_4B03,
    // SET_ENTITY_ALPHA (entity, 0 to 255, bool), RESET_ENTITY_ALPHA (entity), IS_ENTITY_VISIBLE (entity).
    Alpha = 0xE261_8458_F208_96D4,
    ResetAlpha = 0xB886_2654_8BB4_610B,
    IsVisible = 0x805B_FB35_0036_9134,
    // Not here: _PAUSE_ALL_PERSCHAR_SPAWNING (0xF1F46645103A3998). Called from the join on, the game most
    // likely waited for one of those characters: its loading never ended (user test 2026-12-18 21:33).
    TerminateThread = 0xBF15_E5AD_7812_AD51,
    // The game's own voices (the former client kept its characters quiet with these five).
    SpeechOff = 0x1CEE_AF1D_4D21_C514,
    SpeechVolume = 0xDBD3_9D94_2FA5_29E0,
    SpeechPlaying = 0xA05C_6136_8D6F_8DCA,
    StopSpeech = 0x907E_26F2_862D_0F19,
    StopAmbientSpeech = 0x90F1_24F0_4741_3F35,
    // _BLOCK_PED_GETUP_FOR_TIME (ped, time) and _UNBLOCK_PED_GETUP (ped): see [`stay_down`].
    BlockGetUp = 0xC308_5EDD_7CED_87A3,
    // PLAY_FACIAL_ANIM (ped, name hash, dictionary hash; 0: the character's own), read in its handler.
    FacialAnim = 0x5363_FF12_1E19_A357,
    UnblockGetUp = 0x6D73_4739_7E58_9D74,
    GeneratorsInArea = 0x62AF_3F33_444E_CB04,
    VehicleOnGround = 0xFE1F_80AD_8D9C_CCDA,
    FreezePosition = 0x294E_68AB_8261_0485,
    ActivatePhysics = 0x0F1D_F8CF_8EFC_EE52,
}
const COUNT: usize = TABLE.len();

/// The handlers of [`TABLE`], 0 where there is none (or it faulted).
static HANDLERS: [AtomicUsize; COUNT] = [const { AtomicUsize::new(0) }; COUNT];

pub(super) fn wanted() -> impl Iterator<Item = u64> {
    TABLE.iter().map(|&(_, hash)| hash)
}

/// Keeps the handlers found once each in the title's code, mapped at `base`.
pub(super) fn install(hits: &[super::scan::Hit], base: usize) {
    let mut missing = Vec::new();
    for (i, &(native, hash)) in TABLE.iter().enumerate() {
        let mut of = hits.iter().filter(|h| h.hash == hash);
        match (of.next(), of.next()) {
            (Some(hit), None) => HANDLERS[i].store(base + hit.start, Ordering::Release),
            _ => missing.push(format!("{native:?}")),
        }
    }
    if missing.is_empty() {
        tracing::info!(count = COUNT, "VIEngine replication: every native is found");
    } else {
        tracing::warn!(missing = missing.join(" "), of = COUNT, "VIEngine replication: natives not found, their effects stay off");
    }
}

/// The game, as the replication uses it. Tests put a pretend one in its place.
pub(super) trait Game {
    /// Calls a native; `None` when there is none to call or it faulted.
    fn call(&mut self, native: N, args: &[u64]) -> Option<Cells>;
    fn has(&self, native: N) -> bool;
    /// Puts a weapon in a character's inventory.
    fn give(&mut self, ped: Handle, weapon: u32) -> bool;
    /// Asks the game for a vehicle; it appears a few frames later.
    fn submit(&mut self, model: u64, at: [f32; 3], heading: f32) -> bool;
    /// A vehicle's preset and fitted items.
    fn look(&mut self, car: Handle) -> Option<(u32, Vec<u32>)>;
    /// The items of one of the game's outfits, hash and variant.
    fn outfit(&mut self, outfit: u32) -> Option<Vec<(u32, u32)>>;
    fn stream_outfit(&mut self, outfit: u32) -> bool;

    fn truth(&mut self, native: N, args: &[u64]) -> bool {
        self.call(native, args).is_some_and(|c| c[0] & 0xFF != 0)
    }
    fn int(&mut self, native: N, args: &[u64]) -> Option<i32> {
        self.call(native, args).map(|c| c[0] as u32 as i32)
    }
    fn float(&mut self, native: N, args: &[u64]) -> Option<f32> {
        self.call(native, args).map(|c| f32::from_bits(c[0] as u32)).filter(|v| v.is_finite())
    }
    fn vector(&mut self, native: N, args: &[u64]) -> Option<[f32; 3]> {
        let c = self.call(native, args)?;
        let v = [c[0] as u32, (c[0] >> 32) as u32, c[1] as u32].map(f32::from_bits);
        v.iter().all(|x| x.is_finite()).then_some(v)
    }
    fn entity(&mut self, native: N, args: &[u64]) -> Option<Handle> {
        self.call(native, args).map(|c| [c[0], c[1]]).filter(|h| h[0] != 0)
    }
    fn alive(&mut self, e: Handle) -> bool {
        !self.has(N::Exists) || self.truth(N::Exists, &e)
    }
    fn place(&mut self, e: Handle, at: [f32; 3], heading: f32) {
        self.call(N::SetCoords, &[e[0], e[1], xy(at[0], at[1]), bits(at[2]), 0, 0, 0, bits(-1.)]);
        self.call(N::SetHeading, &[e[0], e[1], bits(heading)]);
    }
    fn push(&mut self, e: Handle, v: [f32; 3]) {
        self.call(N::SetVelocity, &[e[0], e[1], xy(v[0], v[1]), bits(v[2])]);
    }
    /// What is around a place: 1 the characters, 2 the vehicles, 3 the objects.
    /// `None` when they cannot be listed.
    fn around(&mut self, at: [f32; 3], radius: f32, kind: u64, most: usize) -> Option<Vec<Handle>> {
        let as_entity = match kind {
            1 => N::ItemPed,
            2 => N::ItemVehicle,
            _ => N::ItemObject,
        };
        let set = self.call(N::MakeSet, &[1])?[0];
        if set == 0 {
            return None;
        }
        let listed = self.call(N::Near, &[xy(at[0], at[1]), bits(at[2]), bits(radius), set, kind]);
        let size = self.int(N::SetSize, &[set]).unwrap_or(0).clamp(0, most as i32);
        let mut found = Vec::new();
        for i in 0..size {
            let Some(item) = self.call(N::SetItem, &[i as u64, set]).map(|c| c[0]).filter(|&v| v != 0) else { continue };
            found.extend(self.entity(as_entity, &[item]));
        }
        self.call(N::DropSet, &[set]);
        listed.map(|_| found)
    }
    /// The vehicles of that model around a place; `None` when they cannot be listed.
    fn vehicles(&mut self, at: [f32; 3], radius: f32, model: u64) -> Option<Vec<Handle>> {
        let mut found = self.around(at, radius, 2, 256)?;
        found.retain(|car| self.call(N::Model, car).is_some_and(|c| c[0] == model));
        Some(found)
    }
    fn delete_vehicle(&mut self, car: Handle) {
        if !self.alive(car) {
            return;
        }
        // The game only removes what is the mission's: a parked car of the map's generators, or its
        // traffic, is not, and stayed (user test 2026-12-18 11:31). The handle goes by address.
        for native in [N::DeleteVehicle, N::DeleteEntity] {
            if !self.alive(car) {
                break;
            }
            self.call(N::Mission, &[car[0], car[1], 1, 1]);
            let mut by_address = Aligned([car[0], car[1], 0, 0]);
            self.call(native, &[by_address.0.as_mut_ptr() as u64]);
        }
    }
    /// False while it is still there.
    fn delete_ped(&mut self, ped: Handle) -> bool {
        for native in [N::DeletePed, N::DeleteEntity] {
            if !self.alive(ped) {
                break;
            }
            // The game only removes what is the mission's; the handle goes by address.
            self.call(N::Mission, &[ped[0], ped[1], 1, 1]);
            let mut by_address = Aligned([ped[0], ped[1], 0, 0]);
            self.call(native, &[by_address.0.as_mut_ptr() as u64]);
        }
        !self.alive(ped)
    }
    /// The weapon in a character's hand, 0 for none.
    fn weapon(&mut self, ped: Handle) -> u32 {
        let armed = !self.has(N::Armed) || self.truth(N::Armed, &[ped[0], ped[1], 7]);
        let spec = if armed { self.call(N::HeldSpec, &ped).map_or(0, |c| c[0] as u32) } else { 0 };
        if spec != 0 {
            return spec;
        }
        let mut out = Aligned([0u64; 4]);
        let held = self.truth(N::CurrentWeapon, &[ped[0], ped[1], out.0.as_mut_ptr() as u64, 0, 1]);
        match out.0[0] as u32 {
            UNARMED => 0,
            hash if held => hash,
            _ => 0,
        }
    }
}

#[repr(align(32))]
pub(super) struct Aligned<T>(pub T);

/// The handler found for a native, if any.
pub(super) fn handler_of(native: N) -> Option<usize> {
    Some(HANDLERS[native as usize].load(Ordering::Acquire)).filter(|&address| address != 0)
}

/// The real game.
pub(super) struct Title;

impl Game for Title {
    fn call(&mut self, native: N, args: &[u64]) -> Option<Cells> {
        let slot = &HANDLERS[native as usize];
        let handler = slot.load(Ordering::Acquire);
        if handler == 0 {
            return None;
        }
        let out = super::characters::native(handler, args);
        if out.is_none() {
            slot.store(0, Ordering::Release);
            tracing::error!(?native, "VIEngine replication: the native faulted, its effect is off until the game restarts");
        }
        out
    }
    fn has(&self, native: N) -> bool {
        HANDLERS[native as usize].load(Ordering::Acquire) != 0
    }
    fn give(&mut self, ped: Handle, weapon: u32) -> bool {
        super::characters::give_weapon(ped, weapon)
    }
    fn submit(&mut self, model: u64, at: [f32; 3], heading: f32) -> bool {
        super::characters::submit_vehicle(model, [xy(at[0], at[1]), bits(at[2]), bits(heading)])
    }
    fn look(&mut self, car: Handle) -> Option<(u32, Vec<u32>)> {
        super::characters::vehicle_look(car)
    }
    fn outfit(&mut self, outfit: u32) -> Option<Vec<(u32, u32)>> {
        super::characters::outfit_items(outfit)
    }
    fn stream_outfit(&mut self, outfit: u32) -> bool {
        super::characters::stream_outfit(outfit)
    }
}

pub(super) fn bits(x: f32) -> u64 {
    u64::from(x.to_bits())
}
pub(super) fn xy(x: f32, y: f32) -> u64 {
    bits(x) | (bits(y) << 32)
}
fn turn(from: f32, to: f32) -> f32 {
    use std::f32::consts::{PI, TAU};
    (to - from + PI).rem_euclid(TAU) - PI
}
fn flat(v: [f32; 3]) -> f32 {
    v[0].hypot(v[1])
}
pub(super) fn gap(a: [f32; 3], b: [f32; 3]) -> f32 {
    (a[0] - b[0]).hypot(a[1] - b[1]).hypot(a[2] - b[2])
}
pub(super) fn past(t: Option<Instant>, now: Instant, ms: u64) -> bool {
    t.is_none_or(|t| now.saturating_duration_since(t) >= Duration::from_millis(ms))
}

// --- messages from the network thread ------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) struct WorldCar {
    pub key: Option<u32>,
    pub model: u64,
    pub at: [f32; 3],
    pub heading: f32,
}

#[derive(Default)]
struct Inbox {
    assigned: Option<(u32, u64)>,
    /// Each player's chosen character, vehicle damage.
    characters: HashMap<u32, u64>,
    signals: BTreeMap<u32, (u32, signals::Signals, Instant)>,
    damage: BTreeMap<u32, [u8; 6]>,
    outfits: HashMap<u32, Vec<(u32, u32)>>,
    looks: BTreeMap<u32, Look>,
    clear_paint: bool,
    clear_crowd: bool,
    clear_traffic: bool,
    clear_props: bool,
    moved: VecDeque<Moved>,
    hurt: VecDeque<(u32, i32)>,
    cars: VecDeque<WorldCar>,
    clears: VecDeque<([f32; 3], f32)>,
    /// Seconds after midnight, real milliseconds per game minute, when it came.
    clock: Option<(u32, u32, Instant)>,
    /// The session's weather (0: each game keeps its own), whether this game is the one that
    /// tells it, and how many times the server said so.
    weather: Option<(u32, bool, u32)>,
    wind_direction: Option<u16>,
    climate: Option<([f32;2], Instant)>,
    /// Explosions another player's game saw: who, where, which kind.
    blasts: VecDeque<(u32, [f32; 3], i32)>,
    /// Pedestrians another player's game told.
    crowd: Vec<Walker>,
    /// Vehicles another player's game told.
    traffic: Vec<Rider>,
    /// The session ended: what was made for it goes.
    ended: bool,
    /// The connection is lost: the standing vehicles asked for are told again, what is here stays.
    lost: bool,
    /// The standing vehicles told since then, by key: where, heading.
    retold: Option<HashMap<u32, ([f32; 3], f32)>>,
    /// All of them, once the server said it told everything, and when.
    resync: Option<(Instant, HashMap<u32, ([f32; 3], f32)>)>,
    /// Standing vehicles another player's game saw moved: key, place, rotation (as Rotation reads it).
    car_moves: VecDeque<(u32, [f32; 3], [f32; 3])>,
    /// Damage another player did to this player's vehicle: who, its key, body and engine points (of 250).
    car_hurt: VecDeque<(u32, u32, u8, u8)>,
}
static INBOX: LazyLock<Mutex<Inbox>> = LazyLock::new(Default::default);

fn inbox() -> std::sync::MutexGuard<'static, Inbox> {
    INBOX.lock().unwrap_or_else(|e| e.into_inner())
}

/// A line of the server's; false when it is not one of these.
pub(super) fn receive(fields: &[&str]) -> bool {
    let id = || fields.get(1)?.parse::<u32>().ok();
    let number = |i: usize| fields.get(i)?.parse::<f32>().ok().filter(|v| v.is_finite() && v.abs() < 100_000.);
    let place = |i: usize| Some([number(i)?, number(i + 1)?, number(i + 2)?]);
    let mut to = inbox();
    match fields[0] {
        "TIME" => {
            let (Some(secs), minute) = (id(), fields.get(2).map_or(Some(2000), |v| v.parse().ok())) else { return true };
            if let Some(minute) = minute.filter(|_| secs < 86_400) {
                to.clock = Some((secs, minute, Instant::now()));
            }
        }
        "BLAST" => {
            let kind = fields.get(5).and_then(|v| v.parse::<i32>().ok()).filter(|k| (-1..256).contains(k));
            if let (Some(id), Some(at), Some(kind)) = (id(), place(2), kind)
                && to.blasts.len() < 32
            {
                to.blasts.push_back((id, at, kind));
            }
        }
        "TRAFFIC" => {
            if let (Some(owner), Some(list)) = (id(), fields.get(2)) {
                let riders = riders_of(owner, list);
                if to.traffic.len() + riders.len() > 256 {
                    to.traffic.clear();
                }
                to.traffic.extend(riders);
            }
        }
        "CROWD" => {
            if let (Some(owner), Some(list)) = (id(), fields.get(2)) {
                let walkers = walkers_of(owner, list);
                if to.crowd.len() + walkers.len() > 256 {
                    to.crowd.clear();
                }
                to.crowd.extend(walkers);
            }
        }
        "WEATHER" => {
            if let Some(Ok(hash)) = fields.get(1).map(|v| u32::from_str_radix(v, 16)) {
                let turn = to.weather.map_or(0, |w| w.2.wrapping_add(1));
                let lead = fields.get(2) == Some(&"1");
                if to.weather.map(|w| (w.0, w.1)) != Some((hash, lead)) { WEATHER_CHANGED.store(true, Ordering::Release); }
                to.weather = Some((hash, lead, turn));
                let angle = fields.get(3).and_then(|v| v.strip_prefix("W="));
                to.wind_direction = angle.and_then(|v| v.parse().ok()).filter(|&v| v < 360);
                let start = if angle.is_some() { 4 } else { 3 };
                to.climate = if !lead && hash != 0 && fields.len() == start + 2 {
                    number(start).zip(number(start+1)).filter(|&(r,w)| valid_climate(r,w))
                        .map(|(r,w)| ([r,w], Instant::now()))
                } else { None };
            }
        }
        "CHAR" => {
            if let (Some(id), Some(Ok(model))) = (id(), fields.get(2).map(|v| u64::from_str_radix(v, 16))) {
                if model == 0 {
                    to.characters.remove(&id);
                } else if to.characters.len() < 256 {
                    to.characters.insert(id, model);
                }
            }
        }
        "SIGNAL" => {
            if let [_, _, key, data @ ..] = fields
                && let Some(driver) = id().filter(|id| *id != 0)
                && let Ok(key) = key.parse::<u32>()
                && key != 0 && let Some(state) = signals::Signals::parse(data)
            {
                to.signals.insert(key, (driver, state, Instant::now()));
                if to.signals.len() > 1152 { to.signals.pop_first(); }
            }
        }
        "DMG" => {
            if let [_, _, key, value] = fields
                && let Ok(key) = key.parse::<u32>()
                && key != 0
                && let Some(damage) = damage_from(value)
            {
                to.damage.insert(key, damage);
                if to.damage.len() > 1152 { to.damage.pop_first(); }
            }
        }
        "OUTFIT" => {
            if let (Some(id), Some(outfit)) = (id(), fields.get(2).and_then(|v| appearance::outfit_from(v)))
                && to.outfits.len() < 256
            {
                to.outfits.insert(id, outfit);
            }
        }
        "LOOK" => {
            if let [_, _, key, preset, items] = fields
                && let Ok(key) = key.parse::<u32>()
                && key != 0
                && let Some(look) = Look::from(preset, items)
            {
                to.looks.insert(key, look);
                if to.looks.len() > 1152 { to.looks.pop_first(); }
            }
        }
        "PROP" => {
            if let Some(moved) = Moved::from_fields(fields).filter(|_| to.moved.len() < 512) {
                to.moved.push_back(moved);
            }
        }
        "HURT" => {
            if let (Some(id), Some(Ok(points))) = (id(), fields.get(2).map(|v| v.parse::<i32>()))
                && (1..=1000).contains(&points)
                && to.hurt.len() < 64
            {
                to.hurt.push_back((id, points));
            }
        }
        // VEH <owner> <model> <x> <y> <z> <heading>: a vehicle standing in the world.
        "VEHKEY" => {
            if let (Some(key), Some(at)) = (id().filter(|v| *v > 0), fields.get(2).and_then(|v| v.parse().ok())) {
                to.assigned = Some((key, at));
            }
        }
        "VEH" => {
            if let (Some(Ok(model)), Some(at), Some(heading)) = (fields.get(2).map(|v| v.parse()), place(3), number(6))
                && model != 0
                && to.cars.len() < 128
            {
                let key = fields.get(7).and_then(|v| v.parse().ok());
                if let (Some(key), Some(all)) = (key, &mut to.retold) {
                    all.insert(key, (at, heading));
                }
                to.cars.push_back(WorldCar { key, model, at, heading });
            }
        }
        // VEHMOVE <key> <x> <y> <z> <pitch> <roll> <yaw>: a standing vehicle pushed or turned over.
        "VEHMOVE" => {
            let rotation = || Some([number(5)?, number(6)?, number(7)?]).filter(|r| r.iter().all(|x| x.abs() <= 360.));
            if let (Some(key), Some(at), Some(r)) = (id().filter(|k| *k > 0), place(2), rotation())
                && to.car_moves.len() < 64
            {
                to.car_moves.push_back((key, at, r));
            }
        }
        // VHURT <attacker> <key> <body> <engine>: another player's shots on this player's vehicle.
        "VHURT" => {
            let points = |i: usize| fields.get(i)?.parse::<u8>().ok().filter(|v| *v <= 250);
            if let (Some(by), Some(key), Some(body), Some(engine)) =
                (id(), fields.get(2).and_then(|v| v.parse::<u32>().ok()), points(3), points(4))
                && to.car_hurt.len() < 32
            {
                to.car_hurt.push_back((by, key, body, engine));
            }
        }
        "VEHCLEAR" => {
            if let (Some(at), Some(radius)) = (place(1), number(4))
                && to.clears.len() < 32
            {
                to.clears.push_back((at, radius.clamp(0., 500.)));
            }
        }
        _ => return false,
    }
    true
}

pub(super) fn player_left(id: u32) {
    let mut to = inbox();
    to.characters.remove(&id);
    to.outfits.remove(&id);
}

/// Clear received state only. The server may still want updates sent to other viewers.
pub(super) fn channels(mask: u32) {
    let mut to = inbox();
    let enabled = |bits: u32| mask & bits == bits;
    if !enabled(1 | 4) {
        to.characters.clear();
        to.outfits.clear();
    }
    if !enabled(64) {
        to.moved.clear();
        to.clear_props = true;
    }
    if !enabled(128) { to.clock = None; }
    if !enabled(2048) { to.blasts.clear(); }
    if !enabled(4096) {
        to.crowd.clear();
        to.clear_crowd = true;
    }
    if !enabled(8192) {
        to.traffic.clear();
        to.clear_traffic = true;
    }
    if !enabled(1 | 2) { to.signals.clear(); }
    if !enabled(1 | 2 | 256) { to.damage.clear(); }
    if !enabled(1 | 2 | 512) {
        to.looks.clear();
        to.clear_paint = true;
    }
}

/// The connection is lost and waited for: nothing made here goes (a vehicle deleted around the player, or under
/// them, for a cut of a second; user 2026-12-19).
pub(super) fn connection_lost() {
    let mut to = inbox();
    (to.lost, to.retold, to.resync) = (true, Some(HashMap::new()), None);
    to.cars.clear();
    to.blasts.clear();
    to.hurt.clear();
    to.car_hurt.clear();
}
/// The server told everything again.
pub(super) fn synced() {
    let mut to = inbox();
    to.resync = to.retold.take().map(|all| (Instant::now(), all));
}

pub(super) fn session_ended() {
    *inbox() = Inbox { ended: true, clear_crowd: true, clear_traffic: true, ..Inbox::default() };
    LAST_HIT.store(0, Ordering::Relaxed);
}

pub(super) fn character(id: u32) -> Option<u64> {
    inbox().characters.get(&id).copied()
}

fn damage_from(text: &str) -> Option<[u8; 6]> {
    if text.len() != 12 || !text.bytes().all(|b| b.is_ascii_hexdigit()) {
        return None;
    }
    let mut out = [0; 6];
    for (i, byte) in out.iter_mut().enumerate() {
        *byte = u8::from_str_radix(&text[2 * i..2 * i + 2], 16).ok()?;
    }
    Some(out)
}

// --- what the client scripts may ask -------------------------------------------------------------

static HEALTH: AtomicI32 = AtomicI32::new(0);
static MAX_HEALTH: AtomicI32 = AtomicI32::new(0);
/// A health a script set, -1 for none.
static HEALTH_ASKED: AtomicI32 = AtomicI32::new(-1);
/// The last player who hurt this one, plus one (0: nobody).
static LAST_HIT: AtomicU32 = AtomicU32::new(0);
static LAST_HIT_AT: Mutex<Option<Instant>> = Mutex::new(None);

/// This player's health and its full value, once the game gave them.
pub(super) fn own_health() -> Option<(i32, i32)> {
    let full = MAX_HEALTH.load(Ordering::Relaxed);
    let held = super::calls::HELD.load(Ordering::Relaxed);
    (full > 0).then(|| (if held { 0 } else { HEALTH.load(Ordering::Relaxed) }, full))
}
pub(super) fn ask_health(value: i32) -> bool {
    let Some((_, full)) = own_health() else { return false };
    HEALTH_ASKED.store(value.clamp(0, full), Ordering::Relaxed);
    true
}
/// Who hurt this player last, and how many milliseconds ago.
pub(super) fn last_attacker() -> Option<(u32, u128)> {
    let id = LAST_HIT.load(Ordering::Relaxed).checked_sub(1)?;
    let at = (*LAST_HIT_AT.lock().unwrap_or_else(|e| e.into_inner()))?;
    Some((id, at.elapsed().as_millis()))
}

// --- this player ---------------------------------------------------------------------------------

#[derive(Default)]
struct Me {
    /// Since when this player lies on the ground.
    fell: Option<Instant>,
    /// The character kept on the ground after a fall, since when.
    kept_down: Option<(Handle, Instant)>,
    car_since: u64,
    contact: bool,
    impact_start: Option<Instant>,
    rotation_check: Option<Instant>,
    preferred_seat: Option<u8>,
    car: Option<Handle>,
    last_car: Option<Handle>,
    weapon: u32,
    shots: u32,
    was_shooting: bool,
    /// When the last shot was counted, for a trigger held down.
    shot_at: Option<Instant>,
    /// The weapon and kind of shot last written to the log.
    shot_told: Option<(u32, bool)>,
    /// A shot whose projectile was not made yet: looked for until [`FLIGHT_WAIT_MS`] after it.
    flight_wait: Option<Instant>,
    pending_shot: Option<Handle>,
    last_projectile: Option<Handle>,
    pending_flight: Option<[f32; 6]>,
    pending_aim: Option<(Handle, [f32; 2])>,
    degrees: bool,
    signals: signals::Sender,
    damage_sent: Option<([u8; 6], Instant)>,
    damage_at: Option<Instant>,
    /// The character whose health was read, to leave a new one alone at first.
    ped: Handle,
    health_at: Option<Instant>,
    own: Own,
}

thread_local! {
    static ME: RefCell<Me> = RefCell::default();
    static WORLD: RefCell<World> = RefCell::default();
    static FULL: Cell<Option<FullState>> = const { Cell::new(None) };
    static CLOCK_AT: Cell<Option<Instant>> = const { Cell::new(None) };
    static FORCED_DIRECTION: Cell<Option<u16>> = const { Cell::new(None) };
    static FORCED_CLIMATE: Cell<Option<[f32;2]>> = const { Cell::new(None) };
    static WEATHER_AT: Cell<Option<Instant>> = const { Cell::new(None) };
    static BLASTS: RefCell<Blasts> = RefCell::default();
    static CROWD: RefCell<Crowd> = RefCell::default();
    static TRAFFIC: RefCell<Traffic> = RefCell::default();
    /// What this game last told the server of its weather, and on which of the server's words.
    static WEATHER_TOLD: Cell<Option<(u32, u32)>> = const { Cell::new(None) };
}
static EPOCH: LazyLock<Instant> = LazyLock::new(Instant::now);

/// The state [`observe`] last read, for the line to the server.
pub(super) fn full_state() -> Option<FullState> {
    FULL.get()
}

/// A shot lasts less than the time between two states: looked for more often.
pub(super) fn watch_shots(ped: Handle) {
    ME.with_borrow_mut(|me| shots(&mut Title, me, ped, Instant::now()));
}
// A relative origin prevents the sender from placing a shot anywhere in the world.
pub(super) fn valid_flight(v: &[f32; 6]) -> bool {
    let square = |a: &[f32]| a.iter().map(|x| x*x).sum::<f32>();
    square(&v[..3]) <= 16. && (4. ..=40000.).contains(&square(&v[3..]))
}

fn launch_sample(g: &mut impl Game, me: &mut Me, ped: Handle) -> Option<[f32; 6]> {
    let object = g.entity(N::Projectile, &ped)?;
    if object == ped || Some(object) == me.last_projectile || !g.alive(object) { return None; }
    let p = g.vector(N::Coords, &[ped[0], ped[1], 0])?;
    let q = g.vector(N::Coords, &[object[0], object[1], 0])?;
    let [x,y,z] = g.vector(N::Velocity, &object)?;
    let v = [q[0]-p[0], q[1]-p[1], q[2]-p[2], x,y,z];
    if !valid_flight(&v) { return None; }
    me.last_projectile = Some(object);
    Some(v)
}

fn camera_aim(g: &mut impl Game, me: &mut Me) -> Option<[f32; 2]> {
    let [pitch, _, yaw] = g.vector(N::CamRotation, &[2])?;
    if !pitch.is_finite() || !yaw.is_finite() { return None; }
    me.degrees |= yaw.abs() > 6.4 || pitch.abs() > 1.65;
    let unit = if me.degrees { std::f32::consts::PI / 180. } else { 1. };
    Some([yaw * unit, pitch * unit])
}

/// How long a projectile (a rocket, a grenade) is looked for after its shot, and how long a copy holds
/// a shot of a weapon that throws one, waiting for its flight (it came with one shot in two, user test
/// 2026-12-18 17:55: without it the rocket was shot as a bullet, unseen).
const FLIGHT_WAIT_MS: u64 = 400;

/// An automatic weapon held down: the game says "shooting" for the whole burst, which
/// counted as a single shot (one in about forty heard by the others). One more is
/// counted each time this long has passed with the trigger still held.
const BURST_MS: u64 = 110;

fn shots(g: &mut impl Game, me: &mut Me, ped: Handle, now: Instant) {
    let shooting = me.car.is_none() && g.truth(N::Shooting, &ped);
    if shooting && (!me.was_shooting || past(me.shot_at, now, BURST_MS)) {
        me.shot_at = Some(now);
        me.shots = me.shots.wrapping_add(1);
        me.pending_shot = Some(ped);
        me.pending_flight = launch_sample(g, me, ped);
        me.pending_aim = camera_aim(g, me).map(|aim| (ped, aim));
    }
    me.was_shooting = shooting;
}

/// Reads this player's game; nothing is known without a character.
pub(super) fn observe(ped: Option<Handle>, now: Instant) {
    let state = ped.and_then(|ped| {
        WORLD.with_borrow(|world| ME.with_borrow_mut(|me| read_self(&mut Title, me, world, ped, now)))
    });
    FULL.set(state);
}

// SeatFree cannot tell which ped occupies a seat. Only suggest an unambiguous slot.
fn single_occupied_seat(g: &mut impl Game, car: Handle) -> Option<u8> {
    let mut occupied = None;
    for seat in 0..3 {
        if g.call(N::SeatFree, &[car[0], car[1], seat])?[0] & 0xff == 0 {
            if occupied.is_some() { return None; }
            occupied = Some(seat as u8);
        }
    }
    occupied
}

/// How long a fall keeps this player on the ground, at least.
const STAY_DOWN_MS: u64 = 2500;

/// The game stands the player up one second after a fall (its log, 2026-12-18 20:46: 1009 ms, no script
/// asked for it): it is told to wait a little more. The time is in milliseconds (read in the
/// handler); the wait is always ended from here too, also by a death, a car or another character.
fn stay_down(g: &mut impl Game, me: &mut Me, ped: Handle, fell_now: bool, free: bool, now: Instant) {
    if let Some((who, since)) = me.kept_down
        && (who != ped || free || past(Some(since), now, STAY_DOWN_MS))
    {
        me.kept_down = None;
        if g.alive(who) {
            g.call(N::UnblockGetUp, &who);
        }
    }
    // Without the way to end it, it is not begun.
    if fell_now && !free && me.kept_down.is_none() && g.has(N::UnblockGetUp) {
        me.kept_down = Some((ped, now));
        g.call(N::BlockGetUp, &[ped[0], ped[1], STAY_DOWN_MS]);
    }
}

fn read_self(g: &mut impl Game, me: &mut Me, world: &World, ped: Handle, now: Instant) -> Option<FullState> {
    let mut state = FullState { at_ms: now.saturating_duration_since(*EPOCH).as_millis() as u64 + 1, health: 1, ..FullState::default() };
    let health = g.int(N::Health, &ped);
    own_damage(g, me, ped, health, now);
    me.own.tell_clothes(g, ped, now);
    if let Some(hp) = health {
        // Dead for the others too until they chose where to come back.
        let held = super::calls::HELD.load(Ordering::Relaxed);
        state.health = if held || g.truth(N::Dead, &ped) { 0 } else { hp.max(0) };
    }
    let car = g.entity(N::VehicleIn, &[ped[0], ped[1], 0]);
    if let Some(car) = car {
        me.last_car = Some(car);
    }
    // How long this player stays down: it got up at once (user test 2026-12-18 20:15).
    let down = car.is_none() && g.truth(N::Ragdoll, &ped);
    stay_down(g, me, ped, down && me.fell.is_none(), car.is_some() || state.health <= 0, now);
    if down && me.fell.is_none() {
        me.fell = Some(now);
    } else if !down && let Some(since) = me.fell.take() {
        let ms = now.saturating_duration_since(since).as_millis() as u64;
        tracing::info!(ms, health = state.health, "VIEngine replication: this player was down, and is up again");
    }
    if car != me.car {
        me.car_since = state.at_ms;
        me.signals = signals::Sender::default();
        me.damage_sent = None;
        me.damage_at = None;
        me.preferred_seat = None;
        me.contact = false;
        me.impact_start = None;
        me.rotation_check = None;
    }
    me.car = car;
    let body = car.unwrap_or(ped);
    if let Some(v) = g.vector(N::Velocity, &[body[0], body[1], 0]).filter(|v| v.iter().all(|x| x.abs() < 150.)) {
        state.velocity = Some(Vec3 { x: v[0], y: v[1], z: v[2] });
    }
    state.heading = g.float(N::Heading, &body);
    if let Some(car) = car {
        state.flags |= SEATED;
        state.world_key = world.keys.get(&car).copied();
        state.owner = world.cars.iter().find(|(_, c)| **c == car).map_or(0, |(id, _)| *id);
        if state.owner != 0 && state.world_key.is_some() {
            if me.preferred_seat.is_none() {
                me.preferred_seat = (0..3u8).find(|&seat| {
                    g.entity(N::SeatPed, &[car[0], car[1], u64::from(seat)]) == Some(ped)
                }).or_else(|| single_occupied_seat(g, car));
            }
            state.preferred_seat = me.preferred_seat;
        }
        if state.owner != 0 { me.signals = signals::Sender::default(); }
        if state.owner == 0 {
            state.vehicle = g.call(N::Model, &car).map_or(0, |c| c[0]);
            // The first position must reach the server before damage can belong to this car.
            if let Some(key) = state.world_key && state.at_ms > me.car_since {
                me.signals.sample(g, car, ped, key, now);
                send_damage(g, me, car, key, now);
                me.own.tell_look(g, car, key, now);
            }
        }
        if let Some(r) = g.vector(N::Rotation, &[car[0], car[1], 2]) {
            state.rotation = Vec3 { x: r[0], y: r[1], z: r[2] };
            state.flags |= ROTATION;
            let contact = state.vehicle != 0 && g.truth(N::Collided, &car);
            // A rollover can continue after the initial contact ends. Resample only
            // while rotation is significant and never keep polling a parked car.
            let first = contact && !me.contact;
            if first { me.impact_start = Some(now); }
            let follow_up = !past(me.impact_start, now, 1500) && past(me.rotation_check, now, 150);
            if state.vehicle != 0 && (first || follow_up) && state.velocity.is_some()
                && r.iter().all(|x| x.abs() <= 360.)
            {
                me.rotation_check = Some(now);
                let spin = read_spin(g, car);
                if first || spin.is_some_and(|s| gap(s, [0.; 3]) >= 0.75) {
                    state.flags |= IMPACT;
                    state.spin = spin;
                } else {
                    me.impact_start = None;
                }
            }
            me.contact = contact;
        }
        me.weapon = 0;
    } else {
        for (native, flag) in [
            (N::Jumping, JUMPING),
            (N::Climbing, CLIMBING),
            (N::Ducking, CROUCHED),
            (N::CoverAim, CROUCHED),
            (N::CoverEnter, CROUCHED),
            (N::Ragdoll, FALLEN),
        ] {
            if state.flags & flag == 0 && g.truth(native, &ped) {
                state.flags |= flag;
            }
        }
        if g.truth(N::AimCam, &[]) {
            state.flags |= AIMING;
        }
        me.weapon = g.weapon(ped);
        shots(g, me, ped, now);
    }
    if me.pending_shot.take() == Some(ped) && car.is_none() && me.weapon != 0 {
        state.flight = me.pending_flight.take().or_else(|| launch_sample(g, me, ped));
        // A rocket or a grenade is made a frame or more after the shot: looked for a moment more.
        me.flight_wait = state.flight.is_none().then_some(now);
        let told = (me.weapon, state.flight.is_some());
        if me.shot_told != Some(told) {
            me.shot_told = Some(told);
            tracing::info!(weapon = format_args!("{:08X}", me.weapon), flight = told.1, "VIEngine replication: this player fires");
        }
    }
    else if me.flight_wait.is_some_and(|t| !past(Some(t), now, FLIGHT_WAIT_MS)) && car.is_none() && me.weapon != 0
        && let Some(sample) = launch_sample(g, me, ped)
    {
        (state.flight, me.flight_wait) = (Some(sample), None);
        tracing::info!(weapon = format_args!("{:08X}", me.weapon), "VIEngine replication: this player's projectile, found after its shot");
    }
    let fired = me.pending_aim.take().filter(|(who, _)| *who == ped && car.is_none());
    if let Some(aim) = fired.map(|(_, aim)| aim).or_else(|| camera_aim(g, me)) {
        state.aim = aim;
    }
    state.weapon = me.weapon;
    state.shots = me.shots;
    Some(state)
}

/// The hits the server let through, and a health a script asked for.
fn own_damage(g: &mut impl Game, me: &mut Me, ped: Handle, health: Option<i32>, now: Instant) {
    let hurt = std::mem::take(&mut inbox().hurt);
    let asked = HEALTH_ASKED.swap(-1, Ordering::Relaxed);
    let Some(mut hp) = health else { return };
    if me.ped != ped {
        me.ped = ped;
        me.health_at = None;
    }
    if past(me.health_at, now, 2000) {
        me.health_at = Some(now);
        if let Some(full) = g.int(N::MaxHealth, &ped) {
            MAX_HEALTH.store(full, Ordering::Relaxed);
        }
    }
    let before = hp;
    if asked >= 0 {
        hp = asked;
    }
    let safe = super::calls::INVINCIBLE.load(Ordering::Relaxed) || super::calls::HELD.load(Ordering::Relaxed);
    for (attacker, points) in hurt {
        if hp > 0 && !safe {
            hp = (hp - points).max(0);
            LAST_HIT.store(attacker.wrapping_add(1), Ordering::Relaxed);
            *LAST_HIT_AT.lock().unwrap_or_else(|e| e.into_inner()) = Some(now);
            tracing::info!(attacker, points, health = hp, "VIEngine replication: hit by a player");
        }
    }
    if hp != before {
        g.call(N::SetHealth, &[ped[0], ped[1], hp as u64, 0]);
    }
    HEALTH.store(hp.max(0), Ordering::Relaxed);
}

// --- vehicle damage --------------------------------------------------------------------------------

const PRISTINE: [u8; 6] = [0, 0, 0, 0, 250, 250];

/// Doors open, doors off, tyres burst, windows gone (a bit each), body and
/// engine health out of 250. `None` when the game cannot tell all of it.
fn read_damage(g: &mut impl Game, car: Handle) -> Option<[u8; 6]> {
    let mut out = [0; 6];
    for (i, native) in [(4, N::BodyHealth), (5, N::EngineHealth)] {
        out[i] = (g.float(native, &car)?.clamp(0., 1.) * 250. + 0.5) as u8;
    }
    for part in 0..6u64 {
        let bit = 1 << part;
        let args = [car[0], car[1], part, 0];
        for (i, native, wanted) in
            [(0, N::DoorOpen, true), (1, N::DoorBroken, true), (2, N::TyreBurst, true), (3, N::WindowIntact, false)]
        {
            let count = if native == N::TyreBurst { 4 } else { 3 };
            let on = g.call(native, &args[..count])?[0] & 0xFF != 0;
            if on == wanted {
                out[i] |= bit;
            }
        }
    }
    Some(out)
}

fn send_damage(g: &mut impl Game, me: &mut Me, car: Handle, key: u32, now: Instant) {
    if !past(me.damage_at, now, 500) {
        return;
    }
    me.damage_at = Some(now);
    let Some(damage) = read_damage(g, car) else { return };
    if me.damage_sent.is_some_and(|(old, at)| old == damage && !past(Some(at), now, 10_000)) {
        return;
    }
    me.damage_sent = Some((damage, now));
    network::send_line(format!("DMG\t{key}\t{}\n", damage.map(|b| format!("{b:02x}")).concat()));
}

/// The least engine a standing vehicle is given, out of 250: 20 %, where a damaged one was seen to stay.
const STANDING_ENGINE: u8 = 50;

/// A vehicle left with its engine nearly dead (6 %) caught fire when it was made again as the player came by
/// (user test 2026-12-19 03:00, cause supposed). One already worse here keeps its engine: nothing is put out.
fn standing_damage(g: &mut impl Game, car: Handle, mut want: [u8; 6]) -> [u8; 6] {
    if want[5] >= STANDING_ENGINE {
        return want;
    }
    let told = want[5];
    let here = g.float(N::EngineHealth, &car).map_or(STANDING_ENGINE, |v| (v.clamp(0., 1.) * 250. + 0.5) as u8);
    want[5] = here.min(STANDING_ENGINE);
    tracing::info!(told, here, given = want[5], "VIEngine replication: a standing vehicle's engine was nearly dead (out of 250)");
    want
}

/// Gives a copy's vehicle its driver's damage: only what differs.
fn show_damage(g: &mut impl Game, car: Handle, want: [u8; 6]) {
    let Some(mut have) = read_damage(g, car) else { return };
    if have == want {
        return;
    }
    if want == PRISTINE {
        g.call(N::Repair, &car);
        return;
    }
    // Broken parts only have setters for breaking. Rebuild remaining damage after repair.
    if (1..=3).any(|i| have[i] & !want[i] != 0) {
        g.call(N::Repair, &car);
        let Some(after) = read_damage(g, car) else { return };
        have = after;
    }
    for (i, native) in [(4, N::SetBodyHealth), (5, N::SetEngineHealth)] {
        if want[i].abs_diff(have[i]) >= 8 {
            g.call(native, &[car[0], car[1], bits(f32::from(want[i]) / 250.)]);
        }
    }
    for part in 0..6u64 {
        let bit = 1u8 << part;
        let on = |i: usize| want[i] & bit != 0 && have[i] & bit == 0;
        if on(1) {
            g.call(N::BreakDoor, &[car[0], car[1], part, 1]);
        } else if (want[0] ^ have[0]) & bit != 0 && want[1] & bit == 0 {
            if want[0] & bit != 0 {
                g.call(N::OpenDoor, &[car[0], car[1], part, 0, 0]);
            } else {
                g.call(N::ShutDoor, &[car[0], car[1], part, 0]);
            }
        }
        if on(2) {
            g.call(N::BurstTyre, &[car[0], car[1], part, 0, bits(1000.)]);
        }
        if on(3) {
            g.call(N::RemoveWindow, &[car[0], car[1], part]);
        }
    }
}

// --- the vehicles of the session -------------------------------------------------------------------

#[derive(Clone, Copy, Debug)]
struct Parked {
    car: Handle,
    model: u64,
    settled: bool,
    asked: Option<Instant>,
    /// Where it was last told to stand (by this game or another's), and turned how.
    told: Option<([f32; 3], [f32; 3])>,
}

/// A vehicle asked of the game and not seen yet.
#[derive(Clone, Debug)]
struct Making {
    order: WorldCar,
    before: Vec<Handle>,
    since: Instant,
    submitted: bool,
}

/// At most this many vehicles left standing; the oldest goes first.
const MOST_PARKED: usize = 32;

#[derive(Default)]
pub(super) struct World {
    keys: BTreeMap<Handle, u32>,
    /// The vehicle each remote driver's copy drives.
    cars: BTreeMap<u32, Handle>,
    parked: Vec<Parked>,
    /// The vehicle this player is in, to look after it once they leave it.
    driven: Option<Handle>,
    painting: BTreeMap<Handle, (u32, Look, Paint)>,
    waiting: Vec<WorldCar>,
    making: Option<Making>,
    looked: Option<Instant>,
    settled: Option<Instant>,
    objects: Objects,
    /// The character of each remote player, and when it was last stepped.
    peds: BTreeMap<u32, (Handle, Instant)>,
    /// Characters whose player is gone and that the game did not remove yet, and the tries.
    leftovers: Vec<(Handle, u8)>,
}

impl World {
    /// The character a remote player has here now.
    pub(super) fn character(&self, id: u32) -> Option<Handle> {
        self.peds.get(&id).filter(|(_, at)| at.elapsed() < Duration::from_secs(1)).map(|(ped, _)| *ped)
    }
    pub(super) fn player_of(&self, e: Handle) -> Option<u32> {
        self.peds.iter().find(|(_, (ped, _))| *ped == e).map(|(id, _)| *id)
    }
    pub(super) fn driven_by(&self, id: u32) -> Option<Handle> {
        self.cars.get(&id).copied()
    }
    /// Whether an entity is a remote player's, or the vehicle they drive.
    /// Whether a vehicle is one of the server's standing ones.
    pub(super) fn standing(&self, e: Handle) -> bool {
        self.parked.iter().any(|p| p.car == e)
    }
    pub(super) fn theirs(&self, e: Handle) -> bool {
        self.cars.values().any(|c| *c == e) || self.player_of(e).is_some()
    }
    /// The other players' characters made here.
    pub(super) fn player_peds(&self) -> impl Iterator<Item = Handle> + '_ {
        self.peds.values().map(|&(ped, _)| ped)
    }
    /// The same, each with its player.
    pub(super) fn players_and_peds(&self) -> impl Iterator<Item = (u32, Handle)> + '_ {
        self.peds.iter().map(|(&id, &(ped, _))| (id, ped))
    }
    /// Makes a vehicle here as the server's standing ones are made.
    pub(super) fn order(&mut self, car: WorldCar) {
        if self.waiting.len() < 128 {
            self.waiting.push(car);
        }
    }
    /// A standing vehicle goes; false when it is not one of these.
    pub(super) fn unmake(&mut self, g: &mut impl Game, car: Handle) -> bool {
        let Some(i) = self.parked.iter().position(|p| p.car == car) else { return false };
        self.parked.swap_remove(i);
        g.delete_vehicle(car);
        true
    }
    fn known(&self, car: Handle) -> bool {
        self.cars.values().any(|c| *c == car) || self.parked.iter().any(|p| p.car == car)
    }

    /// A character made here goes for good. One the game keeps is hidden, and asked for again.
    pub(super) fn remove(&mut self, g: &mut impl Game, ped: Handle) {
        if !g.delete_ped(ped) {
            tracing::warn!("VIEngine replication: a character stays after its player left; tried again");
            g.call(N::Visible, &[ped[0], ped[1], 0, 0]);
            self.leftovers.push((ped, 0));
        }
    }

    fn park(&mut self, g: &mut impl Game, car: Handle, model: u64) {
        if !g.alive(car) {
            return;
        }
        g.push(car, [0.; 3]);
        self.parked.push(Parked { car, model, settled: false, asked: None, told: None });
    }

    /// The vehicle this player gets out of stands like the others. It was looked after by nobody: the sweep of
    /// the game's own vehicles took it as soon as they sat in another one (user test 2026-12-19 00:12).
    fn leave(&mut self, g: &mut impl Game, own: Option<Handle>) {
        if self.driven == own {
            return;
        }
        let Some(car) = std::mem::replace(&mut self.driven, own) else { return };
        if !g.alive(car) || self.known(car) {
            return;
        }
        let Some(model) = g.call(N::Model, &car).map(|c| c[0]).filter(|&m| m != 0) else { return };
        g.call(N::Mission, &[car[0], car[1], 1, 1]);
        // On its wheels already, and left to roll to its stop.
        self.parked.push(Parked { car, model, settled: true, asked: None, told: None });
    }

    /// The vehicle of that model left near a place, for the driver who comes back to it.
    fn unpark(&mut self, g: &mut impl Game, model: u64, at: [f32; 3], key: Option<u32>) -> Option<Handle> {
        if let Some(k) = key
            && let Some(i) = self.parked.iter().position(|p| p.model == model && self.keys.get(&p.car) == Some(&k))
        {
            return Some(self.parked.swap_remove(i).car);
        }
        let i = (0..self.parked.len()).find(|&i| {
            let p = self.parked[i];
            p.model == model && (key.is_none() || !self.keys.contains_key(&p.car)) && g.vector(N::Coords, &[p.car[0], p.car[1], 0]).is_some_and(|c| gap(c, at) < 8.)
        })?;
        Some(self.parked.swap_remove(i).car)
    }

    fn tick(&mut self, g: &mut impl Game, own: [Option<Handle>; 2], me: [f32; 3], now: Instant) {
        let (clears, ended, moved, forget_props) = {
            let mut from = inbox();
            if std::mem::take(&mut from.lost) {
                self.waiting.retain(|w| w.key.is_none());
            }
            self.waiting.extend(from.cars.drain(..));
            (std::mem::take(&mut from.clears), std::mem::take(&mut from.ended), std::mem::take(&mut from.moved), std::mem::take(&mut from.clear_props))
        };
        self.waiting.truncate(128);
        self.peds.retain(|_, (_, at)| at.elapsed() < Duration::from_secs(5));
        self.keys.retain(|car, _| g.alive(*car));
        if let Some((key, at)) = inbox().assigned.take()
            && let Some(car) = own[0]
            && ME.with_borrow(|me| me.car == Some(car) && at >= me.car_since)
        {
            self.keys.insert(car, key);
        }
        if ended {
            self.painting.clear();
            self.keys.clear();
            self.waiting.clear();
            self.making = None;
            self.driven = None;
            self.peds.clear();
        }
        if ended || forget_props { self.objects.forget(); }
        // Consume once after the native vehicle exists. Never call the game under the inbox lock.
        self.paint_parked(g, own[0], now);
        for (car, damage) in self.take_parked_damage() {
            if Some(car) != own[0] {
                let damage = standing_damage(g, car, damage);
                show_damage(g, car, damage);
            }
        }
        self.objects.tick(g, me, moved.into_iter(), now);
        // The one this player took is theirs now, and no longer looked after.
        self.parked.retain(|p| own[0] != Some(p.car));
        self.leave(g, own[0]);
        self.reconcile(g, own, now);
        let mut gone = Vec::new();
        for (at, radius) in clears {
            self.waiting.retain(|w| gap(w.at, at) >= radius);
            self.parked.retain(|p| {
                let near = g.vector(N::Coords, &[p.car[0], p.car[1], 0]).is_none_or(|c| gap(c, at) < radius);
                if near {
                    gone.push(p.car);
                }
                !near
            });
        }
        while ended && !self.parked.is_empty() || self.parked.len() > MOST_PARKED {
            gone.push(self.parked.remove(0).car);
        }
        for car in gone {
            g.delete_vehicle(car);
        }
        if past(self.settled, now, 500) {
            self.settled = Some(now);
            self.leftovers.retain_mut(|(ped, tries)| {
                *tries += 1;
                !g.delete_ped(*ped) && *tries < 60
            });
            self.settle(g, me, now);
            self.tell_moves(g, own[0], me);
        }
        self.take_moves(g, own[0]);
        self.take_car_hurt(g, own[0]);
        self.make(g, own, me, now);
    }

    /// After a lost connection: the vehicles here against those the server told again. This player's own state is
    /// told again too, the server forgot it with the old connection.
    fn reconcile(&mut self, g: &mut impl Game, own: [Option<Handle>; 2], now: Instant) {
        let told = {
            let mut from = inbox();
            // A little later: this player's place reaches the server first, or it refuses the rest.
            if !from.resync.as_ref().is_some_and(|r| past(Some(r.0), now, 700)) {
                return;
            }
            from.resync.take().map(|r| r.1).unwrap_or_default()
        };
        ME.with_borrow_mut(|me| {
            me.own = Own::default();
            me.signals = signals::Sender::default();
            (me.damage_sent, me.damage_at) = (None, None);
        });
        // Taken by another player or cleared meanwhile: the server gives this player's vehicle a new key.
        if let Some(car) = own[0]
            && self.keys.get(&car).is_some_and(|k| !told.contains_key(k))
        {
            self.keys.remove(&car);
        }
        let mut gone = Vec::new();
        let mut moved = 0;
        for p in &mut self.parked {
            let Some(key) = self.keys.get(&p.car) else { continue };
            let Some(&(at, heading)) = told.get(key) else {
                gone.push(p.car);
                continue;
            };
            if Some(p.car) == own[1] && p.told.is_none() {
                // Left by this player during the cut: the server has it where it lost them, and is told.
                p.told = Some((at, [0., 0., heading]));
            } else if p.settled
                && let Some(here) = p.told.map(|t| t.0).or_else(|| g.vector(N::Coords, &[p.car[0], p.car[1], 0]))
                && gap(here, at) > 1.5
            {
                g.place(p.car, at, heading);
                (p.settled, p.asked, p.told) = (false, None, None);
                moved += 1;
            }
        }
        self.parked.retain(|p| !gone.contains(&p.car));
        for &car in &gone {
            self.keys.remove(&car);
            g.delete_vehicle(car);
        }
        tracing::info!(told = told.len(), here = self.parked.len(), gone = gone.len(), moved, "VIEngine replication: the vehicles are as the server has them again");
    }

    /// A standing vehicle near this player that was pushed, hit or turned over and is still again: its new
    /// place is told, so every game shows it there (user test 2026-12-18 18:04: pushed cars stayed put).
    fn tell_moves(&mut self, g: &mut impl Game, own: Option<Handle>, me: [f32; 3]) {
        // Nothing is sent during a lost connection: told after it, once compared with the server's (`reconcile`).
        {
            let from = inbox();
            if from.retold.is_some() || from.resync.is_some() {
                return;
            }
        }
        for p in self.parked.iter_mut().filter(|p| p.settled && Some(p.car) != own) {
            let Some(&key) = self.keys.get(&p.car) else { continue };
            let Some(at) = g.vector(N::Coords, &[p.car[0], p.car[1], 0]) else { continue };
            let Some(r) = g.vector(N::Rotation, &[p.car[0], p.car[1], 2]).filter(|r| r.iter().all(|x| x.abs() <= 360.)) else { continue };
            let Some((was, turned)) = p.told else {
                p.told = Some((at, r));
                continue;
            };
            if gap(at, me) > MOVE_NEAR_M || !moved_enough(was, turned, at, r) {
                continue;
            }
            let still = g.vector(N::Velocity, &[p.car[0], p.car[1], 0]).is_some_and(|v| v.iter().map(|x| x * x).sum::<f32>() < 0.25);
            if !still {
                continue;
            }
            p.told = Some((at, r));
            network::send_line(format!(
                "VEHMOVE\t{key}\t{:.2}\t{:.2}\t{:.2}\t{:.1}\t{:.1}\t{:.1}\n",
                at[0], at[1], at[2], r[0], r[1], r[2]
            ));
        }
    }

    /// Another player's shots on this player's vehicle: taken off its body and engine here, where it
    /// is driven; its DMG then tells every game.
    fn take_car_hurt(&mut self, g: &mut impl Game, own: Option<Handle>) {
        let hurt = std::mem::take(&mut inbox().car_hurt);
        let Some(car) = own else { return };
        let Some(&key) = self.keys.get(&car) else { return };
        for (by, _, body, engine) in hurt.into_iter().filter(|h| h.1 == key) {
            for (have, set, lost) in [(N::BodyHealth, N::SetBodyHealth, body), (N::EngineHealth, N::SetEngineHealth, engine)] {
                if lost == 0 { continue; }
                let Some(now) = g.float(have, &car) else { continue };
                g.call(set, &[car[0], car[1], bits((now - f32::from(lost) / 250.).max(0.))]);
            }
            tracing::info!(by, body, engine, "VIEngine replication: another player's shots hurt this player's vehicle");
        }
    }

    /// Standing vehicles another game saw moved: put where and how it left them.
    fn take_moves(&mut self, g: &mut impl Game, own: Option<Handle>) {
        let moves = std::mem::take(&mut inbox().car_moves);
        for (key, at, r) in moves {
            let Some(p) = self.parked.iter_mut().find(|p| Some(p.car) != own && self.keys.get(&p.car) == Some(&key)) else { continue };
            if p.told.is_some_and(|(was, turned)| !moved_enough(was, turned, at, r)) {
                continue;
            }
            let car = p.car;
            g.place(car, at, r[2]);
            if g.has(N::SetRotation) {
                g.call(N::SetRotation, &[car[0], car[1], xy(r[0], r[1]), bits(r[2]), 2, 1]);
            }
            g.call(N::ActivatePhysics, &car);
            p.told = Some((at, r));
        }
    }

    /// Puts a parked vehicle down once the ground around it is there.
    fn settle(&mut self, g: &mut impl Game, me: [f32; 3], now: Instant) {
        self.parked.retain(|p| g.alive(p.car));
        let mut left = 4;
        for p in self.parked.iter_mut().filter(|p| !p.settled) {
            let Some(at) = g.vector(N::Coords, &[p.car[0], p.car[1], 0]) else { continue };
            if left == 0 || gap(at, me) > 200. {
                continue;
            }
            if !g.truth(N::CollisionHere, &p.car) {
                if past(p.asked, now, 2000) {
                    p.asked = Some(now);
                    g.call(N::AskCollision, &[xy(at[0], at[1]), bits(at[2])]);
                }
                continue;
            }
            if !past(p.asked, now, 250) { continue; }
            p.asked = Some(now);
            left -= 1;
            // A vehicle made by us hung in the air at the height it was asked at (user test 2026-12-18 14:37):
            // the entity's own "on the ground" said yes and left it there. The vehicle's own one, its
            // position let go and its physics woken, so it falls on its wheels.
            let car = [p.car[0], p.car[1]];
            let wheels = g.has(N::VehicleOnGround) && g.truth(N::VehicleOnGround, &[car[0], car[1], bits(5.)]);
            p.settled = wheels || g.truth(N::OnGround, &[car[0], car[1], 0]);
            if p.settled {
                g.call(N::FreezePosition, &[car[0], car[1], 0]);
                g.call(N::ActivatePhysics, &car);
            }
            if !p.settled {
                g.call(N::AskCollision, &[xy(at[0], at[1]), bits(at[2])]);
            }
        }
    }

    fn paint_parked(&mut self, g: &mut impl Game, own: Option<Handle>, now: Instant) {
        {
            let mut from = inbox();
            if std::mem::take(&mut from.clear_paint) { self.painting.clear(); }
            if !from.looks.is_empty() {
                for p in &self.parked {
                    if Some(p.car) != own && let Some(&key) = self.keys.get(&p.car)
                        && let Some(look) = from.looks.remove(&key)
                    {
                        self.painting.insert(p.car, (key, look, Paint::default()));
                    }
                }
            }
        }
        self.painting.retain(|&car, (key, look, paint)| {
            if own == Some(car) || self.keys.get(&car) != Some(key)
                || !self.parked.iter().any(|p| p.car == car) { return false; }
            paint.step(g, car, look, now);
            !paint.finished()
        });
    }

    fn take_parked_damage(&self) -> Vec<(Handle, [u8; 6])> {
        let mut from = inbox();
        if from.damage.is_empty() { return Vec::new(); }
        self.parked.iter().filter_map(|p| {
            if !p.settled || self.painting.contains_key(&p.car) { return None; }
            let key = self.keys.get(&p.car)?;
            Some((p.car, from.damage.remove(key)?))
        }).collect()
    }

    /// Makes the server's standing vehicles, the closest first, one at a time.
    fn make(&mut self, g: &mut impl Game, own: [Option<Handle>; 2], me: [f32; 3], now: Instant) {
        let Some(mut m) = self.making.take() else {
            if self.waiting.is_empty() || !past(self.looked, now, 250) {
                return;
            }
            self.looked = Some(now);
            let closest = (0..self.waiting.len())
                .map(|i| (gap(self.waiting[i].at, me), i))
                .filter(|(d, _)| *d < 250.)
                .min_by(|a, b| a.0.total_cmp(&b.0));
            let Some((_, i)) = closest else { return };
            let order = self.waiting.swap_remove(i);
            // Already here: another player's, this one's, or left from before a reconnection.
            let here = g.vehicles(order.at, 5., order.model).unwrap_or_default();
            if order.key.is_some_and(|id| self.keys.values().any(|k| *k == id))
                || here.iter().any(|c| (self.known(*c) || own.contains(&Some(*c)))
                    && (order.key.is_none() || !self.keys.contains_key(c))) {
                return;
            }
            g.call(N::RequestModel, &[order.model, 0]);
            g.call(N::AskCollision, &[xy(order.at[0], order.at[1]), bits(order.at[2])]);
            self.making = Some(Making { order, before: Vec::new(), since: now, submitted: false });
            return;
        };
        match step_making(g, &mut m, now, |car| self.known(car) || own.contains(&Some(car)), 1000) {
            Made::Yes(car) => {
                g.call(N::Mission, &[car[0], car[1], 1, 1]);
                if let Some(key) = m.order.key { self.keys.insert(car, key); }
                self.parked.push(Parked { car, model: m.order.model, settled: false, asked: None, told: None });
            }
            Made::Waiting => self.making = Some(m),
            Made::No => tracing::warn!(model = m.order.model, "VIEngine replication: a standing vehicle was not made"),
        }
    }
}

enum Made {
    Waiting,
    Yes(Handle),
    No,
}
/// Model loaded, vehicle asked once, then the new one of that model found there.
fn step_making(g: &mut impl Game, m: &mut Making, now: Instant, taken: impl Fn(Handle) -> bool, wait: u64) -> Made {
    let age = now.saturating_duration_since(m.since).as_millis() as u64;
    if !m.submitted {
        if !g.truth(N::ModelLoaded, &[m.order.model]) {
            return if age > 15_000 { Made::No } else { Made::Waiting };
        }
        if age < wait {
            return Made::Waiting;
        }
        let Some(before) = g.vehicles(m.order.at, 10., m.order.model) else { return Made::No };
        m.before = before;
        if !g.submit(m.order.model, m.order.at, m.order.heading) {
            return Made::No;
        }
        m.submitted = true;
        m.since = now;
        return Made::Waiting;
    }
    let found = g
        .vehicles(m.order.at, 10., m.order.model)
        .unwrap_or_default()
        .into_iter()
        .find(|c| !m.before.contains(c) && !taken(*c));
    match found {
        Some(car) => Made::Yes(car),
        // Each demand makes a real vehicle: never asked a second time.
        None if age > 5000 => Made::No,
        None => Made::Waiting,
    }
}

/// The session's clock, set when it is two minutes off.
fn keep_time(g: &mut impl Game, now: Instant) {
    if !past(CLOCK_AT.get(), now, 2000) {
        return;
    }
    CLOCK_AT.set(Some(now));
    let Some((secs, minute, at)) = inbox().clock else { return };
    let passed = if minute == 0 { 0 } else { now.saturating_duration_since(at).as_millis() as u64 * 60 / u64::from(minute) };
    let want = (u64::from(secs) + passed) % 86_400;
    let (Some(h @ 0..24), Some(m @ 0..60)) = (g.int(N::ClockHours, &[]), g.int(N::ClockMinutes, &[])) else { return };
    let off = (h as u64 * 3600 + m as u64 * 60).abs_diff(want);
    if off.min(86_400 - off) > 120 {
        g.call(N::SetClock, &[want / 3600, want / 60 % 60, want % 60, 0]);
    }
}

/// The session's weather, every 5 s: the game the server picked tells its own (the game's
/// own cycle goes on there), the others are given it. The server may also fix one for all.
fn valid_climate(r: f32, w: f32) -> bool {
    (0.0..=1.0).contains(&r) && (0.0..=40.0).contains(&w)
}

static WEATHER_CHANGED: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
fn keep_weather(g: &mut impl Game, now: Instant) {
    let changed = WEATHER_CHANGED.load(Ordering::Acquire) && WEATHER_CHANGED.swap(false, Ordering::AcqRel);
    if !changed && !past(WEATHER_AT.get(), now, 5000) { return; }
    WEATHER_AT.set(Some(now));
    let (weather, climate, direction) = {
        let data = inbox();
        (data.weather, data.climate, data.wind_direction)
    };
    if direction != FORCED_DIRECTION.get() && g.has(N::WindDirection) && g.has(N::ClearWind) {
        let set = match direction {
            Some(degrees) => g.call(N::WindDirection, &[bits(f32::from(degrees).to_radians())]),
            None => g.call(N::ClearWind, &[]),
        };
        if set.is_some() { FORCED_DIRECTION.set(direction); }
    }
    let (want, lead, turn) = weather.unwrap_or_default();
    let target = climate.filter(|(_,t)| !lead && want != 0 && !past(Some(*t), now, 12500)).map(|(v,_)| v);
    if target.is_none() && FORCED_CLIMATE.take().is_some() {
        g.call(N::SetRain, &[bits(-1.)]);
        g.call(N::SetWindSpeed, &[bits(-1.)]);
        // Give the local weather cycle time to resume before publishing it.
        if lead { return; }
    }
    if !lead && want == 0 { return; }
    let next = g.int(N::WeatherNext, &[]).unwrap_or(0) as u32;
    if lead && next == 0 { return; }
    if lead {
        let sample = g.float(N::RainLevel, &[]).zip(g.float(N::WindSpeed, &[]))
            .filter(|&(r,w)| valid_climate(r,w));
        if let Some((r,w)) = sample {
            network::send_line(format!("WEATHER\t{next:08x}\t{r:.3}\t{w:.3}\n"));
        } else if WEATHER_TOLD.get() != Some((next, turn)) {
            network::send_line(format!("WEATHER\t{next:08x}\n"));
        }
        WEATHER_TOLD.set(Some((next,turn)));
    } else {
        if changed || next != want {
            g.call(N::SetWeatherNow, &[u64::from(want), 0]);
            // SET_WEATHER_TYPE alone changed nothing to see (user test 2026-12-18, rain and thunder). SET_CURR_WEATHER_STATE
            // (previous type, next type, share of the next) too; its arguments are supposed, not read in the exe.
            let state = g.call(N::SetWeatherState, &[u64::from(want), u64::from(want), bits(0.)]).is_some();
            let after = g.int(N::WeatherNext, &[]).unwrap_or(0) as u32;
            tracing::info!(want = format_args!("{want:08x}"), before = format_args!("{next:08x}"), after = format_args!("{after:08x}"), state, "VIEngine replication: the server's weather set");
        }
        if let Some([r,w]) = target && g.has(N::SetRain) && g.has(N::SetWindSpeed)
            && (next != want || FORCED_CLIMATE.get() != target)
        {
            FORCED_CLIMATE.set(target);
            g.call(N::SetRain, &[bits(r)]);
            g.call(N::SetWindSpeed, &[bits(w)]);
        }
    }
}

/// Explosions seen here in the last seconds: where, when and which kind (-1: not known),
/// the ones made for others too.
#[derive(Default)]
pub(super) struct Blasts {
    seen: VecDeque<([f32; 3], Instant, i32)>,
    looked: Option<Instant>,
}
/// How far around this player explosions are looked for, and told.
const BLAST_LOOK: f32 = 80.;
/// One explosion: no other within this many metres and milliseconds.
const BLAST_SAME_M: f32 = 6.;
const BLAST_SAME_MS: u64 = 2000;
impl Blasts {
    fn known(&self, at: [f32; 3], now: Instant) -> bool {
        self.seen.iter().any(|&(p, t, _)| gap(p, at) < BLAST_SAME_M && !past(Some(t), now, BLAST_SAME_MS))
    }
    /// The kind of an explosion that went off near a place within the last `ms`.
    fn near(&self, at: [f32; 3], now: Instant, ms: u64) -> Option<i32> {
        self.seen.iter().rev().find(|&&(p, t, _)| gap(p, at) < BLAST_SAME_M && !past(Some(t), now, ms)).map(|&(_, _, k)| k)
    }
    /// Those of the others, made here (unless one already went off there); then, every 150 ms,
    /// a new one around this player, found, told to the server once.
    pub(super) fn tick(&mut self, g: &mut impl Game, world: &World, me: [f32; 3], now: Instant) {
        let theirs = std::mem::take(&mut inbox().blasts);
        let harm = if super::rules::allowed("pvp") == Some(false) { 0. } else { 1. };
        for (id, at, kind) in theirs {
            if self.known(at, now) {
                continue;
            }
            self.seen.push_back((at, now, kind));
            let owner = world.character(id).unwrap_or([0, 0]);
            g.call(N::AddExplosion, &[owner[0], owner[1], xy(at[0], at[1]), bits(at[2]), kind.max(0) as u64, bits(harm), 1, 0, bits(1.)]);
        }
        self.seen.retain(|&(_, t, _)| !past(Some(t), now, 3 * BLAST_SAME_MS));
        if !past(self.looked, now, 150) || !g.has(N::ExplosionIn) || !g.has(N::ExplosionInBox) {
            return;
        }
        self.looked = Some(now);
        let any = (-1i64) as u64;
        if !blast_in(g, any, me, BLAST_LOOK) {
            return;
        }
        // Halve the box around it, one axis after another, down to 2 m (21 questions).
        let (mut lo, mut hi) = (me.map(|v| v - BLAST_LOOK), me.map(|v| v + BLAST_LOOK));
        for axis in 0..3 {
            while hi[axis] - lo[axis] > 2. {
                let mid = (lo[axis] + hi[axis]) / 2.;
                let mut upper = lo;
                upper[axis] = mid;
                if blast_in_box(g, any, upper, hi) {
                    lo[axis] = mid;
                } else {
                    hi[axis] = mid;
                }
            }
        }
        let at = [0, 1, 2].map(|i| (lo[i] + hi[i]) / 2.);
        if self.known(at, now) {
            return;
        }
        let kind = (0..64u64).find(|&k| blast_in(g, k, at, 6.)).map_or(-1, |k| k as i32);
        self.seen.push_back((at, now, kind));
        network::send_line(format!("BLAST\t{:.2}\t{:.2}\t{:.2}\t{kind}\n", at[0], at[1], at[2]));
    }
}

/// An explosion of that kind (-1: any) within `r` of a place.
fn blast_in(g: &mut impl Game, kind: u64, at: [f32; 3], r: f32) -> bool {
    g.truth(N::ExplosionIn, &[kind, xy(at[0], at[1]), bits(at[2]), bits(r)])
}

/// An explosion of that kind (-1: any) in a box.
fn blast_in_box(g: &mut impl Game, kind: u64, min: [f32; 3], max: [f32; 3]) -> bool {
    g.truth(N::ExplosionInBox, &[kind, xy(min[0], min[1]), bits(min[2]), xy(max[0], max[1]), bits(max[2])])
}

/// One pedestrian of another player's game, as that game tells it.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) struct Walker {
    pub owner: u32,
    pub serial: u16,
    pub model: u64,
    pub at: [f32; 3],
    pub heading: f32,
    pub speed: f32,
}
/// How far around its player a game tells its pedestrians, how many, how often.
const CROWD_LOOK: f32 = 100.;
const CROWD_MOST: usize = 24;
const CROWD_EVERY_MS: u64 = 500;
/// A copy no longer told for this long goes.
const CROWD_STALE_MS: u64 = 3000;
/// How far and how many copies are shown here.
pub(super) const CROWD_SHOW: f32 = 90.;
pub(super) const CROWD_SHOWN: usize = 12;

/// The pedestrians shared in the session. The game whose player has the lowest id in a zone keeps
/// its own and tells them; the others near it turn theirs off and show copies of these.
#[derive(Default)]
pub(super) struct Crowd {
    /// The serial each told pedestrian has, so its copy stays the same one.
    serials: Vec<(Handle, u16)>,
    next: u16,
    told: Option<Instant>,
    copies: BTreeMap<(u32, u16), (Walker, Instant)>,
}
impl Crowd {
    /// `leads`: no player of a lower id near this one. `near`: another player is near to see them.
    pub(super) fn tick(&mut self, g: &mut impl Game, world: &World, me: Handle, at: [f32; 3], (leads, near): (bool, bool), now: Instant) {
        let heard = {
            let mut from = inbox();
            if std::mem::take(&mut from.clear_crowd) { self.copies.clear(); }
            std::mem::take(&mut from.crowd)
        };
        // The server turned pedestrians off: nothing is shared, nothing is shown (what a game still
        // has then is its own scripts' people, not a crowd).
        if super::features::server_cleared().0 {
            self.copies.clear();
            self.serials.clear();
            super::features::crowd_elsewhere(false);
            return;
        }
        if leads {
            self.copies.clear();
        } else {
            for w in heard {
                self.copies.insert((w.owner, w.serial), (w, now));
            }
            self.copies.retain(|_, (_, t)| !past(Some(*t), now, CROWD_STALE_MS));
        }
        // Their own pedestrians stop coming only while another game's are shown in their place.
        super::features::crowd_elsewhere(self.copies.values().any(|(w, _)| gap(w.at, at) <= CROWD_SHOW));
        if !leads || !near || !past(self.told, now, CROWD_EVERY_MS) || !g.has(N::Near) || !g.has(N::Model) {
            if !leads || !near {
                self.serials.clear();
            }
            return;
        }
        self.told = Some(now);
        let Some(found) = g.around(at, CROWD_LOOK, 1, 96) else { return };
        let mut walkers = Vec::new();
        for ped in found {
            if ped == me || world.theirs(ped) || g.truth(N::IsMission, &ped) || g.truth(N::Dead, &ped)
            {
                continue;
            }
            let (Some(model), Some(place), Some(heading)) =
                (g.call(N::Model, &ped).map(|c| c[0]).filter(|&m| m != 0), g.vector(N::Coords, &[ped[0], ped[1], 0]), g.float(N::Heading, &ped))
            else {
                continue;
            };
            if g.entity(N::VehicleIn, &[ped[0], ped[1], 0]).is_some() { continue; }
            let speed = g.vector(N::Velocity, &[ped[0], ped[1], 0]).map_or(0., flat).min(40.);
            walkers.push((gap(place, at), ped, model, place, heading, speed));
        }
        walkers.sort_unstable_by(|a, b| a.0.total_cmp(&b.0));
        walkers.truncate(CROWD_MOST);
        let mut serials = Vec::with_capacity(walkers.len());
        let mut line = String::from("CROWD\t");
        for (i, &(_, ped, model, place, heading, speed)) in walkers.iter().enumerate() {
            let serial = self.serials.iter().find(|(h, _)| *h == ped).map(|&(_, s)| s).unwrap_or_else(|| {
                self.next = self.next.wrapping_add(1);
                self.next
            });
            serials.push((ped, serial));
            if i > 0 {
                line.push(';');
            }
            line += &format!("{serial},{model:x},{:.2},{:.2},{:.2},{heading:.3},{speed:.2}", place[0], place[1], place[2]);
        }
        self.serials = serials;
        if !walkers.is_empty() {
            line.push('\n');
            network::send_line(line);
        }
    }

    /// The copies to show here, nearest first, as targets for the actors.
    pub(super) fn shown(&self, at: [f32; 3]) -> Vec<(f32, network::RemotePlayerSnapshot)> {
        let mut near: Vec<_> = self
            .copies
            .values()
            .map(|(w, _)| (gap(w.at, at), w))
            .filter(|(d, _)| *d <= CROWD_SHOW)
            .collect();
        near.sort_unstable_by(|a, b| a.0.total_cmp(&b.0).then((a.1.owner, a.1.serial).cmp(&(b.1.owner, b.1.serial))));
        near.truncate(CROWD_SHOWN);
        near.into_iter().map(|(d, w)| (d, walker_target(w))).collect()
    }
}

/// The id a copy's actor has: above every player's.
pub(super) fn walker_id(owner: u32, serial: u16) -> u32 {
    0x8000_0000 | ((owner & 0x7FFF) << 16) | u32::from(serial)
}

fn walker_target(w: &Walker) -> network::RemotePlayerSnapshot {
    network::RemotePlayerSnapshot {
        incarnation: 0,
        stride: 0.,
        player_id: walker_id(w.owner, w.serial),
        name: String::new(),
        sequence: 0,
        position: w.at,
        heading: w.heading,
        speed: w.speed,
        vehicle_id: None,
        in_vehicle: None,
        model_hash: None,
        health: None,
        armour: None,
        owner_id: None,
        server_time_ms: None,
        velocity: None,
        rotation: None,
        state_flags: None,
        weapon_hash: None,
        aim: None,
        shots: None,
        flight: None,
        spin: None,
        seat_index: None,
        seat_role: None,
        vehicle_model: None,
        character: Some(w.model),
    }
}

/// `CROWD <owner> <serial,model,x,y,z,heading,speed;...>`: the walkers of one line, bad ones left out.
fn walkers_of(owner: u32, list: &str) -> Vec<Walker> {
    list.split(';')
        .take(CROWD_MOST)
        .filter_map(|one| {
            let f: Vec<&str> = one.split(',').collect();
            let [serial, model, x, y, z, heading, speed] = f[..] else { return None };
            let num = |v: &str| v.parse::<f32>().ok().filter(|v| v.is_finite() && v.abs() < 100_000.);
            Some(Walker {
                owner,
                serial: serial.parse().ok()?,
                model: u64::from_str_radix(model, 16).ok().filter(|&m| m != 0)?,
                at: [num(x)?, num(y)?, num(z)?],
                heading: num(heading)?,
                speed: num(speed)?.clamp(0., 40.),
            })
        })
        .collect()
}

/// One vehicle of another player's game, as that game tells it.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) struct Rider {
    occupants: [u64; 4],
    impact: Option<[f32; 3]>,
    spin: Option<[f32; 3]>,
    pub owner: u32,
    pub serial: u16,
    pub model: u64,
    pub at: [f32; 3],
    pub heading: f32,
    pub velocity: [f32; 3],
}
/// How far around its player a game tells its traffic, how many, how often; how many copies are made here.
const TRAFFIC_LOOK: f32 = 150.;
const TRAFFIC_MOST: usize = 16;
const TRAFFIC_EVERY_MS: u64 = 200;
const TRAFFIC_SHOW: f32 = 140.;
pub(super) const TRAFFIC_SHOWN: usize = 12;
/// A copy further than this from where it is told is put there; nearer, it is pushed towards it.
const TRAFFIC_SNAP: f32 = 6.;

#[derive(Default)]
struct Copied {
    rider: Option<Rider>,
    impact_at: Option<Instant>,
    before: Vec<Handle>,
    origin: [f32; 3],
    told: Option<Instant>,
    car: Option<Handle>,
    asked: Option<Instant>,
}

/// The traffic shared in the session, as [`Crowd`]: the game of the lowest player id in a zone keeps its own
/// vehicles and tells them five times a second; the others near it stop theirs and drive copies of these.
#[derive(Default)]
pub(super) struct Traffic {
    serials: Vec<(Handle, u16)>,
    next: u16,
    told: Option<Instant>,
    copies: BTreeMap<(u32, u16), Copied>,
}
impl Traffic {
    pub(super) fn tick(&mut self, g: &mut impl Game, world: &World, own: [Option<Handle>; 2], at: [f32; 3], (leads, near): (bool, bool), now: Instant) {
        // Once a player takes a traffic car it must never be driven or deleted as ambient traffic.
        for c in self.copies.values_mut() {
            if let Some(car) = c.car && (own.contains(&Some(car)) || world.known(car) || world.keys.contains_key(&car)) {
                c.car = None;
                c.asked = None;
            }
        }
        let (heard, clear) = {
            let mut from = inbox();
            (std::mem::take(&mut from.traffic), std::mem::take(&mut from.clear_traffic))
        };
        // The server turned traffic off: no car is shared or copied.
        let off = super::features::server_cleared().1;
        if leads || clear || off {
            for (_, c) in std::mem::take(&mut self.copies) {
                if let Some(car) = c.car {
                    g.delete_vehicle(car);
                }
            }
        }
        if off {
            self.serials.clear();
            super::features::traffic_elsewhere(false);
            return;
        }
        if !leads {
            for r in heard {
                let c = self.copies.entry((r.owner, r.serial)).or_default();
                c.rider = Some(r);
                c.told = Some(now);
            }
            let mut gone = Vec::new();
            self.copies.retain(|_, c| {
                let keep = !past(c.told, now, CROWD_STALE_MS);
                if !keep && let Some(car) = c.car {
                    gone.push(car);
                }
                keep
            });
            for car in gone {
                g.delete_vehicle(car);
            }
            self.drive(g, world, own, at, now);
        }
        super::features::traffic_elsewhere(self.copies.values().any(|c| c.car.is_some()));
        if !leads || !near {
            self.serials.clear();
            return;
        }
        if !past(self.told, now, TRAFFIC_EVERY_MS) || !g.has(N::Near) || !g.has(N::Model) {
            return;
        }
        self.told = Some(now);
        let Some(found) = g.around(at, TRAFFIC_LOOK, 2, 128) else { return };
        let mut cars = Vec::new();
        for car in found {
            if own.contains(&Some(car)) || world.theirs(car) || world.standing(car) || g.truth(N::IsMission, &car) {
                continue;
            }
            let (Some(model), Some(place), Some(heading)) =
                (g.call(N::Model, &car).map(|c| c[0]).filter(|&m| m != 0), g.vector(N::Coords, &[car[0], car[1], 0]), g.float(N::Heading, &car))
            else {
                continue;
            };
            let v = g.vector(N::Velocity, &[car[0], car[1], 0]).filter(|v| v.iter().all(|x| x.abs() < 150.)).unwrap_or([0.; 3]);
            cars.push((gap(place, at), car, model, place, heading, v));
        }
        cars.sort_unstable_by(|a, b| a.0.total_cmp(&b.0));
        cars.truncate(TRAFFIC_MOST);
        let mut serials = Vec::with_capacity(cars.len());
        let mut line = String::from("TRAFFIC\t");
        for (i, &(_, car, model, p, heading, v)) in cars.iter().enumerate() {
            let serial = self.serials.iter().find(|(h, _)| *h == car).map(|&(_, s)| s).unwrap_or_else(|| {
                self.next = self.next.wrapping_add(1);
                self.next
            });
            serials.push((car, serial));
            if i > 0 {
                line.push(';');
            }
            line += &format!("{serial},{model:x},{:.2},{:.2},{:.2},{heading:.3},{:.2},{:.2},{:.2}", p[0], p[1], p[2], v[0], v[1], v[2]);
            for model in traffic_seats(g, world, car) {
                line += &format!(",{model:x}");
            }
            if g.truth(N::Collided, &car)
                && let Some(rot) = g.vector(N::Rotation, &[car[0], car[1], 2])
                && rot.iter().all(|n| n.abs() <= 360.)
            {
                line += &format!(",{:.3},{:.3},{:.3}", rot[0], rot[1], rot[2]);
                if let Some([x,y,z]) = read_spin(g,car) { line += &format!(",{x:.3},{y:.3},{z:.3}"); }
            }
        }
        self.serials = serials;
        if !cars.is_empty() {
            line.push('\n');
            network::send_line(line);
        }
    }

    /// Makes the nearest copies, and drives each one where its game says it is.
    fn drive(&mut self, g: &mut impl Game, world: &World, own: [Option<Handle>; 2], at: [f32; 3], now: Instant) {
        let mut order: Vec<_> = self.copies.iter().filter_map(|(k, c)| Some((gap(c.rider?.at, at), *k))).collect();
        order.sort_unstable_by(|a, b| a.0.total_cmp(&b.0));
        let wanted: Vec<_> = order.iter().filter(|(d, _)| *d <= TRAFFIC_SHOW).take(TRAFFIC_SHOWN).map(|(_, k)| *k).collect();
        let mut held: Vec<Handle> = self.copies.values().filter_map(|c| c.car).collect();
        let mut asked = false;
        for (key, c) in self.copies.iter_mut() {
            let Some(r) = c.rider else { continue };
            if !wanted.contains(key) {
                if let Some(car) = c.car.take() {
                    g.delete_vehicle(car);
                }
                continue;
            }
            if c.car.is_some_and(|car| !g.alive(car)) {
                c.car = None;
            }
            let Some(car) = c.car else {
                // A vehicle asked for appears a few frames later: it is taken when one of that model is there.
                if c.asked.is_some() {
                    let found = g.vehicles(c.origin, 10., r.model).unwrap_or_default().into_iter().find(|v| {
                        !c.before.contains(v) && !held.contains(v) && !world.keys.contains_key(v) && !own.contains(&Some(*v)) && !world.theirs(*v) && !world.standing(*v)
                    });
                    if let Some(v) = found {
                        held.push(v);
                        c.asked = None;
                        c.before.clear();
                        c.car = Some(v);
                        g.call(N::Mission, &[v[0], v[1], 1, 1]);
                        continue;
                    }
                }
                if !asked && past(c.asked, now, 2000)
                    && let Some(before) = g.vehicles(r.at, 10., r.model)
                    && g.submit(r.model, r.at, r.heading) {
                    c.before = before;
                    c.origin = r.at;
                    c.asked = Some(now);
                    asked = true;
                }
                continue;
            };
            let Some(here) = g.vector(N::Coords, &[car[0], car[1], 0]) else { continue };
            if let Some(rotation) = r.impact {
                if c.impact_at.is_none() {
                    c.impact_at = Some(now);
                    apply_impact(g, car, rotation, r.velocity, r.spin);
                }
            }
            if !past(c.impact_at, now, 180) { continue; }
            if r.impact.is_none() { c.impact_at = None; }
            // Where it is now, from where it was told and its speed since.
            let ahead = c.told.map_or(0., |t| now.saturating_duration_since(t).as_secs_f32().min(0.6));
            let want = [0, 1, 2].map(|i| r.at[i] + r.velocity[i] * ahead);
            if gap(here, want) > TRAFFIC_SNAP {
                g.place(car, want, r.heading);
                g.push(car, r.velocity);
            } else {
                let pull = [0, 1, 2].map(|i| r.velocity[i] + (want[i] - here[i]) * 2.);
                g.push(car, pull);
                g.call(N::SetHeading, &[car[0], car[1], bits(r.heading)]);
            }
        }
    }
}

/// `TRAFFIC <owner> <serial,model,x,y,z,heading,vx,vy,vz[,driver,p0,p1,p2[,rx,ry,rz[,wx,wy,wz]]];...>`: the vehicles of one line, bad ones left out.
fn riders_of(owner: u32, list: &str) -> Vec<Rider> {
    list.split(';')
        .take(TRAFFIC_MOST)
        .filter_map(|one| {
            let f: Vec<&str> = one.split(',').collect();
            let [serial, model, x, y, z, heading, vx, vy, vz, ..] = f[..] else { return None };
            if !matches!(f.len(), 9 | 13 | 16 | 19) { return None; }
            let mut occupants = [0; 4];
            if f.len() >= 13 {
                for (out, field) in occupants.iter_mut().zip(&f[9..13]) {
                    *out = u64::from_str_radix(field, 16).ok()?;
                }
            }
            let angle = |s: &str| s.parse::<f32>().ok().filter(|v| v.is_finite() && v.abs() <= 360.);
            let impact = if f.len() >= 16 {
                Some([angle(f[13])?, angle(f[14])?, angle(f[15])?])
            } else { None };
            let num = |v: &str| v.parse::<f32>().ok().filter(|v| v.is_finite() && v.abs() < 100_000.);
            let speed = |v: &str| num(v).map(|v| v.clamp(-150., 150.));
            Some(Rider {
                occupants, impact,
                spin: if f.len() == 19 {
                    let rate = |v| num(v).filter(|x| x.abs() <= 32.);
                    Some([rate(f[16])?,rate(f[17])?,rate(f[18])?])
                } else { None },
                owner,
                serial: serial.parse().ok()?,
                model: u64::from_str_radix(model, 16).ok().filter(|&m| m != 0)?,
                at: [num(x)?, num(y)?, num(z)?],
                heading: num(heading)?,
                velocity: [speed(vx)?, speed(vy)?, speed(vz)?],
            })
        })
        .collect()
}

/// Only local traffic handles are eligible. No network handle is accepted.
pub(super) const OCCUPANTS_SHOWN: usize = 24;
const SEATS: [u64; 4] = [u32::MAX as u64, 0, 1, 2];

fn traffic_seats(g: &mut impl Game, world: &World, car: Handle) -> [u64; 4] {
    SEATS.map(|seat| {
        let Some(ped) = g.entity(N::SeatPed, &[car[0], car[1], seat]) else { return 0 };
        if world.theirs(ped) || !g.alive(ped) || g.truth(N::Dead, &ped) || g.truth(N::IsMission, &ped) {
            return 0;
        }
        g.call(N::Model, &ped).map_or(0, |c| c[0])
    })
}

pub(super) fn occupant_targets() -> Vec<(network::RemotePlayerSnapshot, (Handle, u64))> {
    TRAFFIC.with_borrow(|traffic| {
        let mut targets = Vec::new();
        // Drivers first, then passengers by seat.
        for (i, seat) in SEATS.into_iter().enumerate() {
            for copy in traffic.copies.values() {
                let (Some(r), Some(car)) = (copy.rider, copy.car) else { continue };
                let model = r.occupants[i];
                if model == 0 { continue; }
                let mut target = walker_target(&Walker {
                    owner: r.owner, serial: r.serial, model, at: r.at, heading: r.heading, speed: 0.,
                });
                target.player_id = 0x4000_0000 | ((i as u32) << 28) | ((r.owner & 0xfff) << 16) | u32::from(r.serial);
                targets.push((target, (car, seat)));
                if targets.len() == OCCUPANTS_SHOWN { return targets; }
            }
        }
        targets
    })
}

pub(super) fn seat_traffic_occupant(g: &mut impl Game, ped: Handle, car: Handle, seat: u64) -> bool {
    if !SEATS.contains(&seat) || !g.alive(car) || !g.alive(ped) { return false; }
    let slot = [car[0], car[1], seat];
    if let Some(current) = g.entity(N::SeatPed, &slot) { return current == ped; }
    if !g.truth(N::SeatFree, &slot) || g.entity(N::VehicleIn, &[ped[0], ped[1], 0]).is_some() { return false; }
    g.call(N::IntoVehicle, &[ped[0], ped[1], car[0], car[1], seat]);
    g.entity(N::SeatPed, &slot) == Some(ped)
}

/// Moved 0.7 m or turned 20 degrees on any axis.
fn moved_enough(was: [f32; 3], turned: [f32; 3], at: [f32; 3], r: [f32; 3]) -> bool {
    let angle = |a: f32, b: f32| ((a - b + 540.).rem_euclid(360.) - 180.).abs();
    gap(was, at) >= 0.7 || (0..3).any(|i| angle(turned[i], r[i]) >= 20.)
}

// Reproduce the resulting motion once, never add a second impulse or apply damage twice.
fn read_spin(g: &mut impl Game, car: Handle) -> Option<[f32;3]> {
    g.vector(N::Spin, &car).filter(|s| s.iter().all(|n| n.abs() <= 32.))
}

fn apply_impact(g: &mut impl Game, car: Handle, r: [f32; 3], v: [f32; 3], spin: Option<[f32;3]>) {
    if !r.iter().all(|x| x.is_finite() && x.abs() <= 360.) || !v.iter().all(|x| x.is_finite() && x.abs() <= 150.) {
        return;
    }
    g.call(N::SetRotation, &[car[0], car[1], xy(r[0], r[1]), bits(r[2]), 2, 1]);
    g.push(car, v);
    if let Some([x,y,z]) = spin.filter(|s| s.iter().all(|n| n.is_finite() && n.abs() <= 32.)) {
        g.call(N::SetTurning, &[car[0], car[1], xy(x,y), bits(z)]);
    }
}

/// Shares this game's traffic, or drives another's copies.
pub(super) fn tick_traffic(at: [f32; 3], leads: bool, near: bool, now: Instant) {
    let own = ME.with_borrow(|me| [me.car, me.last_car]);
    WORLD.with_borrow(|world| TRAFFIC.with_borrow_mut(|t| t.tick(&mut Title, world, own, at, (leads, near), now)));
}

/// Shares this game's pedestrians, or shows another's; with the remote players' actors.
pub(super) fn tick_crowd(at: [f32; 3], leads: bool, near: bool, now: Instant) -> Vec<(f32, network::RemotePlayerSnapshot)> {
    let me = ME.with_borrow(|me| me.ped);
    WORLD.with_borrow(|world| {
        CROWD.with_borrow_mut(|c| {
            c.tick(&mut Title, world, me, at, (leads, near), now);
            c.shown(at)
        })
    })
}

/// With the server's `ambient_peds = off`, what the game already made around this player goes, once a
/// second: its pedestrians (scenario ones and police included) and its vehicles (parked ones
/// included). New ones are refused at the source ([`super::population`]); this removes what was
/// already there, as far as the game keeps them. Players, their copies, mission entities and this
/// player's own vehicles stay.
/// The rules `scenarios = off` and `parked_vehicles = off` do the same for those alone, with the
/// pedestrians and the traffic left on; in co-op the story's own entities are then left.
const SWEEP_RADIUS: f32 = 500.;
/// Once a second the vehicles are looked for this far: the game's planes, high and far, were seen until one
/// came near them (user test 2026-12-18 20:56).
const SWEEP_FAR: f32 = 6000.;
const SWEEP_EVERY_MS: u64 = 250;
const SWEEP_MOST: usize = 48;
/// The most looked at: hidden ones stay listed, and would keep the others out of a short list.
const SWEEP_LOOK: usize = 256;
/// How often what the sweep could only hide is written to the log.
const SWEEP_LEFT_MS: u64 = 30_000;

#[derive(Default)]
struct Sweep {
    /// Aircraft written to the log.
    air_told: u32,
    last_cars: Option<Instant>,
    last: Option<Instant>,
    said: bool,
    left_told: Option<Instant>,
    /// What the game's scripts hold, kept hidden: which, and whether it is a vehicle.
    hidden: Vec<(Handle, bool)>,
    /// How many were written to the log.
    hidden_told: u32,
}

/// Both of the game's switches: a script turning one back on does not show it.
fn show(g: &mut impl Game, e: Handle, on: bool) {
    // See-through as well: one hidden by the two switches alone was still seen (a dancer on a bridge, user
    // test 2026-12-18 21:08).
    if on {
        g.call(N::ResetAlpha, &e);
    } else {
        g.call(N::Alpha, &[e[0], e[1], 0, 0]);
    }
    g.call(N::ScriptVisible, &[e[0], e[1], u64::from(on)]);
    g.call(N::Visible, &[e[0], e[1], u64::from(on), 0]);
}

/// What is hidden is silent too: engines, sirens and voices of hidden ones were still heard (supposed, user
/// test 2026-12-18 21:06). Given back, an engine is left off and starts by itself with its driver.
fn silence(g: &mut impl Game, e: Handle, car: bool, on: bool) {
    let off = u64::from(on);
    // Hidden is also untouchable: a hidden shopkeeper was still heard and hit (user test 2026-12-18 22:07).
    g.call(N::SetCollision, &[e[0], e[1], u64::from(!on), 0]);
    if car {
        g.call(N::EngineOn, &[e[0], e[1], 0, 1, off]);
        g.call(N::MuteSirens, &[e[0], e[1], off]);
        if on {
            g.call(N::SirenSet, &[e[0], e[1], 0]);
            g.call(N::SpecialLights, &[e[0], e[1], 0]);
        }
    } else {
        g.call(N::SpeechOff, &[e[0], e[1], off]);
        g.call(N::SpeechVolume, &[e[0], e[1], bits(if on { 0. } else { 1. })]);
    }
}

/// A vehicle with nobody in it, standing still. Not known: no.
fn parked(g: &mut impl Game, car: Handle) -> bool {
    g.has(N::SeatPed)
        && SEATS.iter().all(|&seat| g.entity(N::SeatPed, &[car[0], car[1], seat]).is_none())
        && g.vector(N::Velocity, &[car[0], car[1], 0]).is_some_and(|v| v.iter().all(|x| x.abs() < 0.5))
}

impl Sweep {
    fn hide(&mut self, g: &mut impl Game, e: Handle, car: bool) {
        if !self.hidden.contains(&(e, car)) {
            if self.hidden.len() < 512 {
                self.hidden.push((e, car));
            }
            if self.hidden_told < 60 {
                self.hidden_told += 1;
                let model = g.call(N::Model, &e).map_or(0, |c| c[0]);
                let at = g.vector(N::Coords, &[e[0], e[1], 0]);
                tracing::info!(car, model = format_args!("{model:016X}"), ?at, "VIEngine replication: held by a game script, kept hidden");
            }
        }
        silence(g, e, car, true);
        show(g, e, false);
    }

    /// Each tick: the hidden ones stay hidden, whatever their script says (a dancer still seen on a
    /// bridge, user test 2026-12-18 20:10). One that is a player's now, or whose rule is on again, is shown.
    fn hold(&mut self, g: &mut impl Game, off: (bool, bool), ours: impl Fn(Handle) -> bool) {
        self.hidden.retain(|&(e, car)| {
            if !g.alive(e) {
                return false;
            }
            let keep = !ours(e) && if car { off.1 } else { off.0 };
            if !keep {
                silence(g, e, car, false);
            }
            show(g, e, !keep);
            keep
        });
    }

    /// `shown`: the characters of players and shared copies here. The game's own mission entities
    /// go too (user test 2026-12-18: police, parked cars and street scenes stayed with everything
    /// off; the game's scripts make them as mission entities, which the sweep used to leave).
    fn tick(&mut self, g: &mut impl Game, world: &World, own: [Option<Handle>; 2], me: Handle, shown: &[Handle], copies: &[Handle], at: [f32; 3], now: Instant) {
        let (peds, cars) = super::features::server_cleared();
        let (scenes, standing) = super::features::scenes_cleared();
        if me[0] == 0 {
            return;
        }
        self.hold(g, (scenes, standing), |e| {
            e == me || own.contains(&Some(e)) || world.theirs(e) || world.known(e) || shown.contains(&e) || copies.contains(&e)
        });
        if !(scenes || standing) || !past(self.last, now, SWEEP_EVERY_MS) || !g.has(N::Near) {
            return;
        }
        self.last = Some(now);
        let coop = super::rules::coop();
        // The map's parked-car generators stop making cars at all (SET_ALL_VEHICLE_GENERATORS_ACTIVE_IN_AREA,
        // whole map, off): user test 2026-12-18, parked cars still there with every part off.
        // The vehicles themselves are looked at on every pass: one made by the map is seen white, its
        // textures not there yet, until it goes (user test 2026-12-18 20:15, supposed, not proven).
        let wide = standing && past(self.last_cars, now, 1000);
        if wide {
            self.last_cars = Some(now);
        }
        if wide && g.has(N::GeneratorsInArea) {
            g.call(N::GeneratorsInArea, &[xy(-16000., -16000.), bits(-1000.), xy(16000., 16000.), bits(3000.), 0, 0]);
        }
        let mut gone = (0, 0);
        let mut left = (0, 0);
        if scenes && let Some(found) = g.around(at, SWEEP_RADIUS, 1, SWEEP_LOOK) {
            for ped in found.into_iter().filter(|&p| p != me) {
                if gone.0 >= SWEEP_MOST || world.theirs(ped) || world.player_of(ped).is_some() || shown.contains(&ped) {
                    continue;
                }
                // Only the street scenes are off: the others stay.
                if !peds && !g.truth(N::InScenario, &ped) {
                    continue;
                }
                // A game script's own character is only hidden: deleting it left the script with a dead
                // handle and crashed the game (native 0x50F5DDF10038C824 read 0x40c, user tests
                // 2026-12-18, nobody else on the server, only pedestrians around).
                if g.truth(N::IsMission, &ped) {
                    if !peds && coop {
                        continue;
                    }
                    left.0 += 1;
                    self.hide(g, ped, false);
                    continue;
                }
                if g.delete_ped(ped) {
                    gone.0 += 1;
                }
            }
        }
        if standing && let Some(found) = g.around(at, if wide { SWEEP_FAR } else { SWEEP_RADIUS }, 2, SWEEP_LOOK) {
            for car in found {
                if gone.1 >= SWEEP_MOST || own.contains(&Some(car)) || world.theirs(car) || world.standing(car) || world.known(car) || copies.contains(&car) {
                    continue;
                }
                // Only the parked vehicles are off: the traffic stays.
                if !cars && !parked(g, car) {
                    continue;
                }
                if wide && self.air_told < 10
                    && let Some(high) = g.vector(N::Coords, &[car[0], car[1], 0]).filter(|p| p[2] > at[2] + 60.)
                {
                    self.air_told += 1;
                    let held = g.truth(N::IsMission, &car);
                    tracing::info!(held, at = ?high, "VIEngine replication: one of the game's aircraft is taken off");
                }
                if g.truth(N::IsMission, &car) {
                    if !cars && coop {
                        continue;
                    }
                    left.1 += 1;
                    self.hide(g, car, true);
                    continue;
                }
                g.delete_vehicle(car);
                if !g.alive(car) {
                    gone.1 += 1;
                }
            }
        }
        if !self.said && gone != (0, 0) {
            self.said = true;
            tracing::info!(pedestrians = gone.0, vehicles = gone.1, "VIEngine replication: the game's own crowd removed around the player");
        }
        if left != (0, 0) && past(self.left_told, now, SWEEP_LEFT_MS) {
            self.left_told = Some(now);
            // The close ones, one by one, to know which is still seen.
            for (e, car) in self.hidden.clone() {
                let Some(p) = g.vector(N::Coords, &[e[0], e[1], 0]).filter(|p| (p[0] - at[0]).hypot(p[1] - at[1]) < 120.) else { continue };
                let model = g.call(N::Model, &e).map_or(0, |c| c[0]);
                let visible = g.truth(N::IsVisible, &e);
                tracing::info!(car, visible, model = format_args!("{model:016X}"), at = ?p, "VIEngine replication: hidden, close to the player");
            }
            tracing::info!(pedestrians = left.0, vehicles = left.1, "VIEngine replication: the game's scripts hold these around the player; hidden, not removed");
        }
    }
}

thread_local! { static SWEEP: RefCell<Sweep> = RefCell::default(); }

/// What belongs to no player in particular; after the copies' own steps.
pub(super) fn tick_world(position: [f32; 3], shown: &[Handle], now: Instant) {
    let own = ME.with_borrow(|me| [me.car, me.last_car]);
    let me = ME.with_borrow(|me| me.ped);
    let copies: Vec<Handle> = TRAFFIC.with_borrow(|t| t.copies.values().filter_map(|c| c.car).collect());
    // Before the sweep: the vehicle just left is known by then.
    WORLD.with_borrow_mut(|world| world.tick(&mut Title, own, position, now));
    WORLD.with_borrow(|world| SWEEP.with_borrow_mut(|s| s.tick(&mut Title, world, own, me, shown, &copies, position, now)));
    keep_time(&mut Title, now);
    keep_weather(&mut Title, now);
    WORLD.with_borrow(|world| BLASTS.with_borrow_mut(|b| b.tick(&mut Title, world, position, now)));
}

/// Whether the ground around a character is there; yes when the game cannot say.
pub(super) fn ground_there(ped: Handle) -> bool {
    !Title.has(N::CollisionHere) || Title.truth(N::CollisionHere, &ped)
}

/// Puts a character somewhere, the ground there asked for first.
pub(super) fn bring(ped: Handle, at: [f32; 3], heading: f32) {
    Title.call(N::AskCollision, &[xy(at[0], at[1]), bits(at[2])]);
    Title.place(ped, at, heading);
}

/// Runs `f` with the game and the session's vehicles.
pub(super) fn with_world<R>(f: impl FnOnce(&mut Title, &mut World, Surroundings) -> R) -> R {
    let around = ME.with_borrow(|me| Surroundings { ped: me.ped, car: me.car, last_car: me.last_car, weapon: me.weapon });
    WORLD.with_borrow_mut(|world| f(&mut Title, world, around))
}

/// This player, as the copies need to know them.
#[derive(Clone, Copy, Default)]
pub(super) struct Surroundings {
    pub ped: Handle,
    pub car: Option<Handle>,
    pub last_car: Option<Handle>,
    pub weapon: u32,
}

// --- a remote player's copy ------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum Outcome {
    Keep,
    /// Its player came back to life: a new character is made where they stand.
    Remake,
}

#[derive(Default)]
struct Walk {
    pace: f32,
    gait: f32,
    task: Option<(Instant, [f32; 2])>,
    turned: Option<Instant>,
    turns: u8,
    /// How far the order's goal was.
    reach: f32,
    from: [f32; 3],
    high: Option<Instant>,
    off: Option<Instant>,
    far: Option<Instant>,
}

#[derive(Default)]
struct Drive {
    key: Option<u32>,
    model: u64,
    car: Option<Handle>,
    making: Option<Making>,
    lost: bool,
    remakes: u8,
    /// How far the driver sits above the vehicle's origin.
    seat: f32,
    entering: Option<Instant>,
    seated: Option<Instant>,
    signals: signals::Receiver,
    damage: Option<Instant>,
    impact: Option<(u64, Instant)>,
    last: Option<([f32; 3], f32)>,
    moving: bool,
    /// Its engine runs and its brake is off.
    started: bool,
    /// The shown heading and when, for the turning rate.
    turned: Option<(f32, Instant)>,
    /// Its player's turning rate (radians a second), smoothed over the frames.
    yaw_rate: f32,
    /// The front wheels shown: 1 full left, -1 full right.
    wheel: f32,
    /// The last frame it was moved, for the time between two frames.
    frame: Option<Instant>,
    /// When it last touched something its player's vehicle did not.
    contact: Option<Instant>,
    /// Its driver's game says its engine is dead (on fire, or blown up): it can be hurt here.
    burning: bool,
    /// Blown up here too: a wreck, no longer moved.
    wrecked: bool,
    /// Times the game was asked to seat it at once and did not.
    board_fails: u8,
    /// Its body and engine health as its driver's game has them (0 to 1), given back after a hit here.
    kept: Option<(f32, f32)>,
    /// Body and engine points this player took off it, not told yet, and when last told.
    owed: (u32, u32),
    owed_at: Option<Instant>,
}
/// Seated at once this many times without the game taking it: given up, carried along in its place.
/// Asked again each second, the game ended up crashing in one of its own scripts (user test
/// 2026-12-18 17:49: 17 tries into a car blown up here, then native 0x50F5DDF10038C824 read 0x40c).
/// A standing vehicle's move is told by the games within this.
const MOVE_NEAR_M: f32 = 60.;
const BOARD_TRIES: u8 = 3;
/// How recent an explosion near a copy's vehicle must be to be the one that blew it up,
/// when its driver's damage says so (told every 500 ms, often after the explosion).
const WRECK_MS: u64 = 4000;
/// How far ahead of the shown state a driven vehicle is put. [`network`] shows each
/// player 100 ms behind their last state: at 30 m/s that is 3 m, the gap where the
/// two games disagree on where it is and on what it hits.
const LEAD_S: f32 = 0.1;
/// Wheelbase (m) used to turn a turning rate into a front wheel angle, and that angle at full lock (rad).
const WHEELBASE: f32 = 2.8;
const FULL_LOCK: f32 = 0.6;
/// How long the copy is left to the game's physics after touching something.
const CONTACT_MS: u64 = 300;
/// A hit from closer than this is a blow (fist, bat, takedown), not a shot.
const MELEE_M: f32 = 3.;
/// The longest a fall is shown while its player's game keeps telling it.
const FALL_MOST_MS: u64 = 5000;
/// How long a copy may lie in this game alone before it is stood up (a stagger, not a fall).
const DOWN_MS: u64 = 250;
/// How long a copy is left to the game's stagger after a blow before it walks again.
const STAGGER_MS: u64 = 900;
/// How long the game has to get a character in or out of a vehicle by the door.
const IN_MS: u64 = 8000;
const OUT_MS: u64 = 5000;

#[derive(Default)]
pub(super) struct Copy {
    health: i32,
    dead: bool,
    fallen: Option<Instant>,
    up: Option<Instant>,
    jumped: bool,
    climbed: bool,
    busy: Option<Instant>,
    weapon: u32,
    weapon_want: u32,
    weapon_tries: u8,
    weapon_at: Option<Instant>,
    shots: Option<u32>,
    /// The weapon and kind of shot last written to the log.
    shot_told: Option<(u32, bool)>,
    /// The last flight a shot was made with (one state's is seen over several frames).
    flight_used: Option<[f32; 6]>,
    /// A weapon whose shots came with a flight: a shot of it without one waits for it.
    launcher: Option<u32>,
    /// Shots held for their flight: since when, how many.
    held: Option<(Instant, u32)>,
    /// Since when it lies on the ground in this game while its player stands.
    down: Option<Instant>,
    /// Since when its player's game tells it is down, and whether that is past any real fall.
    fall_told: Option<Instant>,
    fall_stuck: bool,
    /// When to write down how it stands after this player hit it.
    hit_check: Option<Instant>,
    facing: Option<(f32, Instant)>,
    aim: Option<(Instant, [f32; 3])>,
    duck: Option<Instant>,
    passenger: Option<Handle>,
    /// The vehicle it is getting out of, since when.
    out: Option<(Handle, Instant)>,
    walk: Walk,
    drive: Drive,
    dress: Dress,
    paint: Paint,
}

impl Copy {
    /// A character just made: only its player makes it fall.
    pub(super) fn adopt(g: &mut impl Game, ped: Handle) -> Copy {
        g.call(N::CanRagdoll, &[ped[0], ped[1], 0]);
        g.call(N::CanRagdollImpact, &[ped[0], ped[1], 0]);
        Copy { health: g.int(N::Health, &ped).unwrap_or(0), ..Copy::default() }
    }

    /// Its character goes: the vehicle it drove stays where it is.
    pub(super) fn leave(&mut self, g: &mut impl Game, world: &mut World, id: u32) {
        world.cars.remove(&id);
        self.dress.release(g);
        if let Some(car) = self.drive.car.take() {
            if g.alive(car) { self.drive.signals.apply(g, car, None, Instant::now()); }
            if self.drive.started && g.alive(car) {
                g.call(N::SteerBias, &[car[0], car[1], bits(0.)]);
                g.call(N::Handbrake, &[car[0], car[1], 1]);
            }
            world.park(g, car, self.drive.model);
            // On the road already: not put down again under whoever gets out of it.
            if let Some(p) = world.parked.last_mut().filter(|p| p.car == car) {
                p.settled = true;
            }
        }
        self.drive = Drive::default();
    }

    pub(super) fn step(&mut self, g: &mut impl Game, world: &mut World, me: Surroundings, p: &Player, ped: Handle, now: Instant) -> Outcome {
        let flags = p.state_flags.unwrap_or(0);
        world.peds.insert(p.player_id, (ped, Instant::now()));
        if p.health.is_some_and(|h| h <= 0.) {
            if !self.dead {
                self.dead = true;
                self.leave(g, world, p.player_id);
                g.call(N::SetHealth, &[ped[0], ped[1], 0, 0]);
            }
            return Outcome::Keep;
        }
        if self.dead {
            self.leave(g, world, p.player_id);
            return Outcome::Remake;
        }
        if self.take_hits(g, me, p.player_id, ped, now) && !self.revive(g, p, ped, now) {
            self.leave(g, world, p.player_id);
            return Outcome::Remake;
        }
        if let Some(at) = self.hit_check.filter(|at| now >= *at) {
            // Whether the game's "unconscious" state shows as a ragdoll: what [`Self::stays_up`] relies on.
            self.hit_check = None;
            let (ragdoll, health) = (g.truth(N::Ragdoll, &ped), g.int(N::Health, &ped));
            tracing::info!(player = p.player_id, ragdoll, ?health, fallen = flags & FALLEN != 0, late_ms = now.saturating_duration_since(at).as_millis() as u64, "VIEngine replication: a copy after a hit");
        }
        if self.stays_up(g, p, flags, ped, now) {
            return Outcome::Keep;
        }
        let outfit = inbox().outfits.get(&p.player_id).cloned();
        if let Some(outfit) = outfit {
            self.dress.step(g, ped, &outfit, now);
        }
        if let Some(owner) = p.owner_id.filter(|id| *id > 0).filter(|_| flags & SEATED != 0) {
            if self.drive.model != 0 {
                self.leave(g, world, p.player_id);
            }
            self.out = None;
            self.ride(g, world, me, p, ped, owner as u32, now);
            return Outcome::Keep;
        }
        if let Some(car) = self.passenger.take() {
            self.out = Some((car, now));
        }
        if let Some(model) = p.vehicle_model.filter(|_| flags & SEATED != 0) {
            self.out = None;
            self.walk = Walk::default();
            if !self.drive(g, world, me, p, ped, model, now) {
                g.place(ped, p.position, p.heading); // carried along until its vehicle is there
            }
            return Outcome::Keep;
        }
        if self.drive.model != 0 {
            if let (Some(car), Some((at, heading))) = (self.drive.car, self.drive.last)
                && g.vector(N::Coords, &[car[0], car[1], 0]).is_some_and(|c| (1.5..10.).contains(&flat(std::array::from_fn(|i| c[i] - at[i]))))
            {
                g.place(car, at, heading);
            }
            self.out = self.drive.car.map(|car| (car, now));
            self.leave(g, world, p.player_id);
        }
        if self.gets_out(g, p, ped, now) {
            return Outcome::Keep;
        }
        let mut grounded;
        let p = if flags & GROUNDED == 0 {
            p
        } else {
            grounded = p.clone();
            if let Some(at) = g.vector(N::Coords, &[ped[0], ped[1], 0]) {
                grounded.position[2] = at[2];
            }
            &grounded
        };
        let speed = flat(p.velocity.unwrap_or_default());
        if speed > 8.5 || flags & SEATED != 0 {
            // Faster than any run (a fall, a vehicle that cannot be shown): carried along.
            g.place(ped, p.position, p.heading);
            return Outcome::Keep;
        }
        if self.falls(g, flags, ped, now) {
            return Outcome::Keep;
        }
        let (jump, climb) = (flags & JUMPING != 0, flags & CLIMBING != 0);
        if jump && !self.jumped && g.call(N::Jump, &[ped[0], ped[1], 0]).is_some() {
            self.busy = Some(now + Duration::from_millis(800));
        }
        if climb && !self.climbed && g.call(N::Climb, &[ped[0], ped[1], 0]).is_some() {
            self.busy = Some(now + Duration::from_millis(1500));
        }
        (self.jumped, self.climbed) = (jump, climb);
        if jump || climb || self.busy.is_some_and(|t| now < t) {
            self.walk = Walk::default(); // a fresh order right after
        } else if !self.aims(g, p, ped, flags, speed, now) {
            self.walks(g, p, ped, now);
            self.crouches(g, ped, flags, speed, now);
        }
        self.arms(g, ped, p.weapon_hash.unwrap_or(0), now);
        self.shoots(g, p, ped, flags, now);
        Outcome::Keep
    }

    /// Health this player took off the copy is told to the server, then given
    /// back: the copy's player decides. True when the copy died of it.
    fn take_hits(&mut self, g: &mut impl Game, me: Surroundings, id: u32, ped: Handle, now: Instant) -> bool {
        let Some(hp) = g.int(N::Health, &ped) else { return false };
        if self.health <= 0 {
            self.health = hp;
        }
        if hp >= self.health {
            return false;
        }
        let mine = me.ped[0] != 0 && g.truth(N::DamagedBy, &[ped[0], ped[1], me.ped[0], me.ped[1], 1]);
        g.call(N::ForgetDamage, &ped);
        let points = self.health - hp;
        if mine && points >= 2 {
            network::send_line(format!("HIT\t{id}\t{points}\t{}\n", me.weapon));
            self.hit_check.get_or_insert(now + Duration::from_millis(800));
            // A blow at arm's length: the game plays its stagger first, then it walks back
            // (put back at once, it would jump across).
            let at = |g: &mut _, e: Handle| Game::vector(g, N::Coords, &[e[0], e[1], 0]);
            if let (Some(a), Some(b)) = (at(g, ped), at(g, me.ped))
                && gap(a, b) < MELEE_M
            {
                self.busy = Some(now + Duration::from_millis(STAGGER_MS));
            }
        }
        if hp <= 0 || g.truth(N::Dead, &ped) {
            return true;
        }
        g.call(N::SetHealth, &[ped[0], ped[1], self.health as u64, 0]);
        if let Some(back) = g.int(N::Health, &ped).filter(|b| *b > 0 && *b < self.health) {
            self.health = back; // it could not be given back: the same loss is not told twice
        }
        false
    }

    /// Put down in this player's game only (shot to the ground, "unconscious": the game's yellow
    /// screen), while its player still stands and shoots in theirs (user test 2026-12-18 16:29): up again
    /// at once. Only its player's game says it falls ([`FALLEN`]); a moment of stagger is left.
    fn stays_up(&mut self, g: &mut impl Game, p: &Player, flags: u32, ped: Handle, now: Instant) -> bool {
        if flags & FALLEN != 0 || self.fallen.is_some() || !g.truth(N::Ragdoll, &ped) {
            self.down = None;
            return false;
        }
        if !past(Some(*self.down.get_or_insert(now)), now, DOWN_MS) {
            return true;
        }
        self.down = None;
        g.call(N::CanRagdoll, &[ped[0], ped[1], 0]);
        g.call(N::ClearTasksNow, &[ped[0], ped[1], 0, 0]);
        g.call(N::SetHealth, &[ped[0], ped[1], self.health.max(1) as u64, 0]);
        self.walk = Walk::default();
        tracing::info!(player = p.player_id, "VIEngine replication: a copy put down here only is stood up");
        true
    }

    /// Killed in this player's game while its player lives (a takedown, a beating): brought
    /// back where it lies, the same character, instead of a body left and a new one made.
    /// What the blow did is its player's game's to say ([`Self::take_hits`] told it).
    fn revive(&mut self, g: &mut impl Game, p: &Player, ped: Handle, now: Instant) -> bool {
        if g.call(N::Resurrect, &ped).is_none() {
            return false;
        }
        g.call(N::SetHealth, &[ped[0], ped[1], self.health.max(1) as u64, 0]);
        if g.truth(N::Dead, &ped) || g.int(N::Health, &ped).is_none_or(|h| h <= 0) {
            return false;
        }
        g.call(N::CanRagdoll, &[ped[0], ped[1], 0]);
        g.call(N::ClearTasksNow, &[ped[0], ped[1], 0, 0]);
        (self.walk, self.aim, self.fallen, self.up) = (Walk::default(), None, None, None);
        self.busy = Some(now + Duration::from_millis(STAGGER_MS));
        tracing::info!(player = p.player_id, "VIEngine replication: a copy killed here is brought back");
        true
    }

    /// Down while its player is, then up with the game's own animation.
    fn falls(&mut self, g: &mut impl Game, flags: u32, ped: Handle, now: Instant) -> bool {
        // A fall told for longer than any real one (a flag stuck on its player's side): the copy
        // stopped being knocked down each second, so that it walks, aims and fires again (user test
        // 2026-12-18 17:49: "I always see him fall").
        let told = flags & FALLEN != 0;
        if !told {
            self.fall_told = None;
        }
        let stuck = told && past(Some(*self.fall_told.get_or_insert(now)), now, FALL_MOST_MS);
        if stuck && !self.fall_stuck {
            tracing::warn!("VIEngine replication: a fall told for too long is no longer shown");
        }
        self.fall_stuck = stuck;
        if told && !stuck && g.has(N::KnockOut) {
            if past(self.fallen, now, 1000) {
                if self.fallen.is_none() {
                    g.call(N::CanRagdoll, &[ped[0], ped[1], 1]);
                }
                g.call(N::KnockOut, &[ped[0], ped[1], 1200, 0]);
                self.fallen = Some(now);
            }
            self.up = None;
            self.walk = Walk::default();
            return true;
        }
        let Some(since) = self.fallen else { return false };
        if !past(Some(since), now, 6000) && g.truth(N::Ragdoll, &ped) {
            return true;
        }
        if !past(Some(*self.up.get_or_insert(now)), now, 1500) {
            return true;
        }
        (self.fallen, self.up) = (None, None);
        g.call(N::CanRagdoll, &[ped[0], ped[1], 0]);
        false
    }

    /// The weapon its player holds, five tries at most.
    fn arms(&mut self, g: &mut impl Game, ped: Handle, want: u32, now: Instant) {
        if want != self.weapon_want {
            (self.weapon_want, self.weapon_tries, self.weapon_at) = (want, 0, None);
        }
        if want == self.weapon || self.weapon_tries >= 5 || !past(self.weapon_at, now, 1500) {
            return;
        }
        self.weapon_at = Some(now);
        self.weapon_tries += 1;
        if want != 0 && self.weapon_tries == 1 {
            g.give(ped, want);
        }
        let hash = if want == 0 { UNARMED } else { want };
        g.call(N::SetWeapon, &[ped[0], ped[1], u64::from(hash), 1, 0, 0, 0, 0]);
        if g.weapon(ped) == want {
            self.weapon = want;
        }
    }

    /// Walks with the gun up toward where its player goes.
    fn aims(&mut self, g: &mut impl Game, p: &Player, ped: Handle, flags: u32, speed: f32, now: Instant) -> bool {
        let Some([yaw, pitch]) = p.aim.filter(|_| flags & AIMING != 0 && self.weapon != 0 && g.has(N::AimGoTo)) else {
            if self.aim.take().is_some() {
                self.walk = Walk::default();
            }
            return false;
        };
        let Some(at) = g.vector(N::Coords, &[ped[0], ped[1], 0]) else { return false };
        let v = p.velocity.unwrap_or_default();
        let (fx, fy) = (-yaw.sin(), yaw.cos());
        let still = speed < 0.3;
        let goal = if still {
            [at[0] + fx * 4., at[1] + fy * 4., at[2]]
        } else {
            [p.position[0] + v[0] * 0.8, p.position[1] + v[1] * 0.8, p.position[2]]
        };
        let reach = pitch.cos() * 20.;
        let target = [at[0] + fx * reach, at[1] + fy * reach, at[2] + 0.6 + pitch.sin() * 20.];
        let again = self.aim.is_none_or(|(t, old)| {
            past(Some(t), now, 3000) || (gap(old, target) > 1.5 && past(Some(t), now, 350))
        });
        if again {
            let gait = if still { 0. } else if speed > 4. { 2. } else { 1. };
            g.call(
                N::AimGoTo,
                &[
                    ped[0], ped[1], xy(goal[0], goal[1]), bits(goal[2]), xy(target[0], target[1]), bits(target[2]),
                    bits(gait), bits(0.5), 0, 0, 0, 0, 0,
                ],
            );
            self.aim = Some((now, target));
        }
        true
    }

    /// Faces its player's aim; each new shot is a bullet of the game that does
    /// no damage: what it hits is the shooter's own game's to say.
    fn shoots(&mut self, g: &mut impl Game, p: &Player, ped: Handle, flags: u32, now: Instant) {
        let (Some([yaw, pitch]), Some(shots)) = (p.aim, p.shots) else { return };
        let fired = shots.wrapping_sub(self.shots.unwrap_or(shots));
        self.shots = Some(shots);
        // A counter that went back is a game that started again.
        let fired = if fired > 1000 { 0 } else { fired.min(3) };
        if flags & AIMING != 0 || fired > 0 {
            self.facing = Some((yaw, now + Duration::from_millis(if fired > 0 { 1500 } else { 300 })));
        }
        if let Some((yaw, _)) = self.facing.filter(|(_, until)| now < *until) {
            g.call(N::SetHeading, &[ped[0], ped[1], bits(yaw)]);
        }
        let weapon = p.weapon_hash.filter(|w| *w != 0).unwrap_or(PISTOL);
        // A flight not used yet: one state's flight is seen over a few frames.
        let flight = p.flight.filter(valid_flight).filter(|f| self.flight_used != Some(*f) && p.weapon_hash.is_some_and(|w| w != 0));
        let mut fired = fired;
        if fired > 0 && flight.is_none() && self.launcher == Some(weapon) && self.held.is_none() {
            // A weapon that throws its shots: held until its flight comes, or for a moment at most.
            self.held = Some((now, fired));
            return;
        }
        if let Some((at, n)) = self.held {
            if flight.is_none() && !past(Some(at), now, FLIGHT_WAIT_MS) {
                return;
            }
            self.held = None;
            fired = (fired + n).min(3);
        }
        if fired == 0 {
            return;
        }
        if flight.is_some() {
            (self.flight_used, self.launcher) = (flight, Some(weapon));
        }
        let Some(at) = g.vector(N::Coords, &[ped[0], ped[1], 0]) else { return };
        let (fx, fy) = (-yaw.sin(), yaw.cos());
        let from = [at[0] + fx * 0.5 + fy * 0.2, at[1] + fy * 0.5 - fx * 0.2, at[2] + 0.45];
        let reach = pitch.cos() * 150.;
        let to = [from[0] + fx * reach, from[1] + fy * reach, from[2] + pitch.sin() * 150.];
        // What a copy fires, once per weapon and kind of shot: a thrown or launched one (a grenade) has a
        // flight, a bullet none (user test 2026-12-18: a grenade's explosion came, not the grenade).
        let thrown = flight.is_some();
        if self.shot_told != Some((weapon, thrown)) {
            self.shot_told = Some((weapon, thrown));
            tracing::info!(player = p.player_id, weapon = format_args!("{weapon:08X}"), flight = thrown, fired, "VIEngine replication: a copy fires");
        }
        // Only the last shot in a batch owns the launch sample. Never add another shot.
        for shot in 0..fired {
            let (from, to, speed) = if let Some([a,b,c,x,y,z]) = flight
                && shot + 1 == fired
            {
                let origin = [at[0]+a, at[1]+b, at[2]+c];
                let speed = x.hypot(y).hypot(z);
                let target = [0,1,2].map(|i| origin[i] + [x,y,z][i] * (150. / speed));
                (origin, target, speed)
            } else { (from, to, -1.) };
            g.call(
                N::Shoot,
                &[
                    xy(from[0], from[1]), bits(from[2]), xy(to[0], to[1]), bits(to[2]), 0, 1, u64::from(weapon),
                    0, 0, 1, bits(speed), 0, 0, 0, 0, 0,
                ],
            );
        }
    }

    fn crouches(&mut self, g: &mut impl Game, ped: Handle, flags: u32, speed: f32, now: Instant) {
        if flags & CROUCHED == 0 || speed >= 0.3 {
            self.duck = None;
        } else if past(self.duck, now, 2000) {
            self.duck = Some(now);
            g.call(N::Duck, &[ped[0], ped[1], 2600]);
        }
    }

    /// The game walks it: a far target along its player's way, and the pace in
    /// between; put in place only when it is lost.
    fn walks(&mut self, g: &mut impl Game, p: &Player, ped: Handle, now: Instant) {
        let Some(at) = g.vector(N::Coords, &[ped[0], ped[1], 0]) else { return };
        let w = &mut self.walk;
        let v = p.velocity.unwrap_or_default();
        let speed = flat(v);
        let d = [p.position[0] - at[0], p.position[1] - at[1], p.position[2] - at[2]];
        let away = flat(d);
        let moving = speed >= if w.pace > 0. { 0.35 } else { 0.7 };
        let (mut pace, mut gait) = (0., 0.);
        if moving {
            let walk = if w.gait >= 2. { 2.2 } else { 2.6 };
            let run = if w.gait >= 3. { 5.0 } else { 5.6 };
            gait = if speed > run { 3. } else if speed > walk { 2. } else { 1. };
            let behind = (d[0] * v[0] + d[1] * v[1]) / speed;
            pace = f32::clamp(gait + (behind * 0.35).clamp(-0.4, 0.9), 1., 3.);
        }
        let lasts = |since: &mut Option<Instant>, on: bool, ms: u64| {
            if !on {
                *since = None;
            }
            on && past(Some(*since.get_or_insert(now)), now, ms + 1)
        };
        let high = lasts(&mut w.high, d[2].abs() > 2.5, 400);
        let off = lasts(&mut w.off, pace == 0. && away > 0.6, 3000);
        let far = lasts(&mut w.far, pace > 0. && away > 7., 2500);
        if away > 12. || high || off || far {
            g.place(ped, p.position, p.heading);
            *w = Walk::default();
            return;
        }
        let old = w.task;
        if pace > 0. {
            let ahead = [d[0] + v[0] * 0.8, d[1] + v[1] * 0.8];
            let len = ahead[0].hypot(ahead[1]);
            let way = if len > 0.01 { ahead.map(|x| x / len) } else { [v[0] / speed, v[1] / speed] };
            // Each order starts the stride again: a new one only when the way changes or the goal
            // is near. The pace in between is held below, each frame.
            let turned = old.is_some_and(|(t, o)| past(Some(t), now, 400) && way[0] * o[0] + way[1] * o[1] < 0.94);
            if w.pace == 0. || turned || gap(at, w.from) > w.reach - 5. || past(old.map(|o| o.0), now, 12_000) {
                let reach = (speed * 8.).clamp(15., 40.);
                (w.reach, w.from) = (reach, at);
                go_to(g, ped, [at[0] + way[0] * reach, at[1] + way[1] * reach, p.position[2]], pace);
                w.task = Some((now, way));
            }
            g.call(N::DesiredPace, &[ped[0], ped[1], bits(pace)]);
            // Not while it has its back to its way: it turns round first, then runs.
            let back = g.float(N::Heading, &ped).is_some_and(|h| way[1] * h.cos() - way[0] * h.sin() < -0.2);
            if back {
                g.call(N::ClearMinPace, &ped);
            } else {
                g.call(N::MinPace, &[ped[0], ped[1], bits(pace)]);
            }
        } else if w.pace > 0. && away <= 0.8 && g.has(N::StandStill) {
            g.call(N::ClearMinPace, &ped);
            g.call(N::StandStill, &[ped[0], ped[1], 1000]);
            w.task = Some((now, [0.; 2]));
        } else if w.pace > 0. || (away > 0.6 && past(old.map(|o| o.0), now, 1001)) {
            g.call(N::ClearMinPace, &ped);
            go_to(g, ped, p.position, 1.);
            w.task = Some((now, [0.; 2]));
        } else if away <= 0.6 && past(w.turned, now, 1500) && past(old.map(|o| o.0), now, 500) {
            w.turned = Some(now);
            if g.float(N::Heading, &ped).is_none_or(|h| turn(h, p.heading).abs() <= 0.3) {
                w.turns = 0;
            } else if w.turns < 2 && g.has(N::FaceHeading) {
                w.turns += 1; // turned with the game's steps
                g.call(N::FaceHeading, &[ped[0], ped[1], bits(p.heading), 1500]);
            } else {
                g.call(N::SetHeading, &[ped[0], ped[1], bits(p.heading)]);
            }
        }
        (w.pace, w.gait) = (pace, gait);
    }

    /// In another player's vehicle, or in this player's.
    fn ride(&mut self, g: &mut impl Game, world: &World, me: Surroundings, p: &Player, ped: Handle, owner: u32, now: Instant) {
        self.walk = Walk::default();
        let car = if Some(owner) == network::player_id() { me.last_car } else { world.cars.get(&owner).copied() };
        let Some(car) = car.filter(|c| g.alive(*c)) else {
            self.passenger = None;
            g.place(ped, p.position, p.heading);
            return;
        };
        if p.seat_index.is_some() && world.keys.get(&car).is_some_and(|id| Some(*id) != p.in_vehicle) {
            return;
        }
        if self.passenger == Some(car) && g.truth(N::InVehicle, &[ped[0], ped[1], car[0], car[1], 0]) {
            return;
        }
        let seat = match p.seat_index {
            Some(s @ 0..=2) => Some(s as u64).filter(|s| g.truth(N::SeatFree, &[car[0], car[1], *s])),
            Some(_) => None,
            None => (0..3u64).find(|s| g.truth(N::SeatFree, &[car[0], car[1], *s])),
        };
        if let Some(seat) = seat
            && self.board(g, ped, car, seat, flat(p.velocity.unwrap_or_default()) > 2., now)
        {
            self.passenger = Some(car);
        }
    }

    /// Out of the vehicle it was in, with the game's own animation; put at its player's place when it is still inside after [`OUT_MS`], or when
    /// its player is already away. True while it is getting out.
    fn gets_out(&mut self, g: &mut impl Game, p: &Player, ped: Handle, now: Instant) -> bool {
        let Some((car, since)) = self.out else { return false };
        self.walk = Walk::default();
        let inside = g.alive(car) && g.truth(N::InVehicle, &[ped[0], ped[1], car[0], car[1], 0]);
        let near = g.vector(N::Coords, &[car[0], car[1], 0]).is_some_and(|c| gap(c, p.position) < 10.);
        let late = past(Some(since), now, OUT_MS);
        if inside && near && !late {
            if since == now && g.call(N::LeaveVehicle, &[ped[0], ped[1], car[0], car[1], 0, 0, 0, 0, 0]).is_none() {
                go_to(g, ped, p.position, 1.);
            }
            return true;
        }
        if inside {
            g.place(ped, p.position, p.heading);
        }
        tracing::info!(player = p.player_id, by_the_door = !inside, "VIEngine replication: out of the vehicle");
        self.out = None;
        false
    }

    /// Gets in with the game's animation when close, else at once, and at once too when the
    /// vehicle is already off. True once seated at once.
    fn board(&mut self, g: &mut impl Game, ped: Handle, car: Handle, seat: u64, off: bool, now: Instant) -> bool {
        let d = &mut self.drive;
        if let Some(t) = d.entering {
            if !off && !past(Some(t), now, IN_MS) {
                return false;
            }
        } else if !off && g.has(N::EnterVehicle) && g.entity(N::VehicleIn, &[ped[0], ped[1], 0]).is_none() {
            let at = |g: &mut _, e: Handle| Game::vector(g, N::Coords, &[e[0], e[1], 0]);
            if let (Some(a), Some(b)) = (at(g, ped), at(g, car))
                && gap(a, b) < 7.
            {
                // A pace kept from its walk would push it into the vehicle's side.
                g.call(N::ClearMinPace, &ped);
                g.call(N::EnterVehicle, &[ped[0], ped[1], car[0], car[1], IN_MS, seat & 0xFFFF_FFFF, bits(1.), 1]);
                d.entering = Some(now);
                return false;
            }
        }
        if d.board_fails >= BOARD_TRIES {
            return false;
        }
        if past(d.seated, now, 1000) {
            d.seated = Some(now);
            d.board_fails += 1;
            if d.board_fails == BOARD_TRIES {
                tracing::warn!("VIEngine replication: the game does not seat the copy, it is carried along");
            }
            tracing::info!(tried_the_door = d.entering.is_some(), off, "VIEngine replication: put in the vehicle at once");
            g.call(N::IntoVehicle, &[ped[0], ped[1], car[0], car[1], seat & 0xFFFF_FFFF]);
            return true;
        }
        false
    }

    /// The vehicle its player drives: made once, then moved as theirs. False while there is none.
    fn drive(&mut self, g: &mut impl Game, world: &mut World, me: Surroundings, p: &Player, ped: Handle, model: u64, now: Instant) -> bool {
        let key = p.seat_index.filter(|s| *s == -1).and(p.in_vehicle);
        if self.drive.model != model || self.drive.key != key {
            self.leave(g, world, p.player_id);
            self.drive = Drive { key, model, seat: 0.6, ..Drive::default() };
            g.call(N::RequestModel, &[model, 0]);
        }
        if self.drive.car.is_some_and(|c| !g.alive(c)) {
            world.cars.remove(&p.player_id);
            self.drive.car = None; // the game removed it (a wreck): made again, three times at most
            self.drive.signals = signals::Receiver::default();
            self.drive.remakes += 1;
            self.drive.lost = self.drive.remakes > 3;
        }
        if self.drive.car.is_none() {
            if let Some(k) = key {
                // The old copy must release its native car before the next driver adopts it.
                if world.cars.values().any(|c| world.keys.get(c) == Some(&k)) { return false; }
                world.waiting.retain(|w| w.key != Some(k));
                if world.making.as_ref().is_some_and(|m| m.order.key == Some(k)) { return false; }
            }
            if self.drive.lost {
                return false;
            }
            let found = if self.drive.making.is_some() { None } else { self.take_over(g, world, me, p.position, model) };
            let here = found.is_some();
            let found = found.or_else(|| {
                let m = self.drive.making.get_or_insert(Making {
                    order: WorldCar { key, model, at: p.position, heading: p.heading },
                    before: Vec::new(),
                    since: now,
                    submitted: false,
                });
                if !m.submitted {
                    (m.order.at, m.order.heading) = (p.position, p.heading);
                }
                let own = [me.car, me.last_car];
                match step_making(g, m, now, |c| world.known(c) || own.contains(&Some(c)), 0) {
                    Made::Yes(car) => Some(car),
                    Made::Waiting => None,
                    Made::No => {
                        self.drive.lost = true;
                        tracing::warn!(player = p.player_id, model, "VIEngine replication: the vehicle could not be shown");
                        None
                    }
                }
            });
            let Some(car) = found else { return false };
            self.drive.making = None;
            self.drive.car = Some(car);
            if let Some(k) = key { world.keys.insert(car, k); }
            world.cars.insert(p.player_id, car);
            g.call(N::Mission, &[car[0], car[1], 1, 1]);
            // Not invincible: what this player's shots take off it is told to its driver, then given back
            // (user test 2026-12-18 18:02: shots on a player's car did nothing). Its driver's game decides.
            g.call(N::Invincible, &[car[0], car[1], 0]);
            // One made just now was already theirs; one that stood here is got into as they did.
            if !here && g.alive(car) && !g.truth(N::Dead, &car) {
                g.call(N::IntoVehicle, &[ped[0], ped[1], car[0], car[1], 0xFFFF_FFFF]);
                self.drive.seated = Some(now);
            }
        }
        let Some(car) = self.drive.car else { return false };
        // A destroyed or deleted vehicle is never got into: asking the game crashed it (native
        // 0x50F5DDF10038C824 read 0x40c, user tests 2026-12-18 17:49 and 19:03).
        if !self.drive.wrecked && (!g.alive(car) || g.truth(N::Dead, &car)) {
            self.drive.wrecked = true;
        }
        if g.truth(N::InVehicle, &[ped[0], ped[1], car[0], car[1], 0]) {
            self.drive.board_fails = 0;
            if let Some(t) = self.drive.entering.take() {
                let ms = now.saturating_duration_since(t).as_millis() as u64;
                tracing::info!(player = p.player_id, ms, "VIEngine replication: in the vehicle");
            }
            let height = |g: &mut _, e: Handle| Game::vector(g, N::Coords, &[e[0], e[1], 0]).map(|c| c[2]);
            if let (Some(a), Some(b)) = (height(g, ped), height(g, car))
                && (-0.5..2.).contains(&(a - b))
            {
                self.drive.seat = self.drive.seat * 0.9 + (a - b) * 0.1;
            }
        } else if self.drive.wrecked || self.drive.board_fails >= BOARD_TRIES {
            // A wreck cannot be got into: its driver is shown where they are.
            g.place(ped, p.position, p.heading);
        } else {
            self.board(g, ped, car, 0xFFFF_FFFF, flat(p.velocity.unwrap_or_default()) > 2., now);
        }
        // Left alone while someone gets in: a vehicle moved under them breaks the animation.
        // A wreck stays where it blew up.
        if !self.drive.wrecked && (self.drive.entering.is_none() || flat(p.velocity.unwrap_or_default()) > 2.) {
            self.follow(g, p, car, me.car, now);
        }
        if let Some(key) = key {
            let state = inbox().signals.get(&key).copied()
                .filter(|(driver,_,_)| *driver == p.player_id).map(|(_,s,t)| (s,t));
            self.drive.signals.apply(g, car, state, now);
        }
        if let Some(key) = key {
            self.car_hits(g, me, car, key, now);
        }
        if past(self.drive.damage, now, 500) {
            self.drive.damage = Some(now);
            let want = key.and_then(|k| inbox().damage.get(&k).copied());
            if let Some(want) = want {
                self.wreck(g, p, car, want[5] == 0, now);
                show_damage(g, car, want);
                self.drive.kept = None; // its driver's damage is the one to keep
            }
            let look = key.and_then(|k| inbox().looks.get(&k).cloned());
            if let Some(look) = look {
                self.paint.step(g, car, &look, now);
            }
        }
        true
    }

    /// What this player took off a copy's vehicle (body, engine) is told to its driver and given back
    /// here, as for players (HIT): the driver's game takes it and its DMG comes back. Anything else that
    /// hurt it here (traffic, a wall) is only given back. Once burning in its driver's game, left hurt.
    fn car_hits(&mut self, g: &mut impl Game, me: Surroundings, car: Handle, key: u32, now: Instant) {
        let d = &mut self.drive;
        // Gathered and told three times a second at most (the server takes four damage lines a second).
        if d.owed != (0, 0) && past(d.owed_at, now, 300) {
            d.owed_at = Some(now);
            network::send_line(format!("VHIT\t{key}\t{}\t{}\n", d.owed.0.min(250), d.owed.1.min(250)));
            d.owed = (0, 0);
        }
        let (Some(body), Some(engine)) = (g.float(N::BodyHealth, &car), g.float(N::EngineHealth, &car)) else { return };
        let Some((kept_body, kept_engine)) = d.kept else {
            d.kept = Some((body, engine));
            return;
        };
        let lost = |kept: f32, now: f32| ((kept - now).max(0.) * 250. + 0.5) as u32;
        let (b, e) = (lost(kept_body, body), lost(kept_engine, engine));
        if b + e == 0 || d.burning || d.wrecked {
            d.kept = Some((body, engine));
            return;
        }
        let mine = me.ped[0] != 0 && g.truth(N::DamagedBy, &[car[0], car[1], me.ped[0], me.ped[1], 1]);
        g.call(N::ForgetDamage, &car);
        if mine {
            d.owed = (d.owed.0 + b, d.owed.1 + e);
        }
        g.call(N::SetBodyHealth, &[car[0], car[1], bits(kept_body)]);
        g.call(N::SetEngineHealth, &[car[0], car[1], bits(kept_engine)]);
    }

    /// Its driver's engine dead (burning, or blown up in their game): no longer kept whole
    /// here. Blown up too when an explosion went off by it a moment ago, for the driver's game
    /// reports the explosion and the damage apart (and one this player made is not told back).
    fn wreck(&mut self, g: &mut impl Game, p: &Player, car: Handle, dead: bool, now: Instant) {
        let d = &mut self.drive;
        if dead != d.burning {
            d.burning = dead;
            if !dead {
                d.wrecked = false; // repaired, or a new one
            }
        }
        if !dead || d.wrecked {
            return;
        }
        let Some(at) = g.vector(N::Coords, &[car[0], car[1], 0]) else { return };
        let Some(kind) = BLASTS.with_borrow(|b| b.near(at, now, WRECK_MS)) else { return };
        d.wrecked = true;
        // The kind that went off there, an ordinary one when not known; hurting as the server allows.
        let harm = if super::rules::allowed("pvp") == Some(false) { 0. } else { 1. };
        g.call(N::AddExplosion, &[0, 0, xy(at[0], at[1]), bits(at[2]), kind.max(0) as u64, bits(harm), 1, 0, bits(1.)]);
        tracing::info!(player = p.player_id, kind, "VIEngine replication: a copy's vehicle blew up with its driver's");
    }

    /// A vehicle already here: the one they left, or this player's, which they took.
    fn take_over(&self, g: &mut impl Game, world: &mut World, me: Surroundings, at: [f32; 3], model: u64) -> Option<Handle> {
        world.unpark(g, model, at, self.drive.key).or_else(|| {
            me.last_car.filter(|c| {
                me.car != Some(*c)
                    && self.drive.key.is_none_or(|k| world.keys.get(c).is_none_or(|id| k == *id))
                    && g.alive(*c)
                    && g.call(N::Model, c).is_some_and(|m| m[0] == model)
                    && g.vector(N::Coords, &[c[0], c[1], 0]).is_some_and(|o| gap(o, at) < 8.)
            })
        })
    }

    /// Their velocity plus a pull toward their place, a little ahead of the shown
    /// state; the height is the road's to give. Put in place only when really lost.
    fn follow(&mut self, g: &mut impl Game, p: &Player, car: Handle, mine: Option<Handle>, now: Instant) {
        let Some(c) = g.vector(N::Coords, &[car[0], car[1], 0]) else { return };
        let flags = p.state_flags.unwrap_or(0);
        let d = &mut self.drive;
        let dt = d.frame.map_or(0., |t| now.saturating_duration_since(t).as_secs_f32()).min(0.25);
        d.frame = Some(now);
        // The turning rate of every frame, whichever way it is moved below: one measured
        // only now and then counts a whole turn in one frame, a jerk and a wheel at full lock.
        if let Some((h, at)) = d.turned
            && now > at
        {
            let raw = (turn(h, p.heading) / now.duration_since(at).as_secs_f32().max(0.01)).clamp(-3., 3.);
            d.yaw_rate += (raw - d.yaw_rate) * (dt * 10.).min(1.);
        }
        d.turned = Some((p.heading, now));
        let v = p.velocity.unwrap_or_default();
        let lead = if flags & IMPACT == 0 { LEAD_S } else { 0. };
        let heading = p.heading + d.yaw_rate * lead;
        let to = [
            p.position[0] + v[0] * lead,
            p.position[1] + v[1] * lead,
            p.position[2] + v[2] * lead - d.seat,
        ];
        d.last = Some((to, heading));
        if flags & (IMPACT | ROTATION) == IMPACT | ROTATION
            && let (Some(stamp), Some(r)) = (p.server_time_ms, p.rotation)
            && d.impact.is_none_or(|(old, _)| old != stamp)
        {
            apply_impact(g, car, r, v, p.spin);
            d.impact = Some((stamp, now));
        }
        // A regular position often arrives 50 ms after the impact. Let physics finish the impulse.
        if d.impact.is_some_and(|(_, at)| !past(Some(at), now, 100)) {
            return;
        }
        // Touching something its player's vehicle did not: the game's physics has it for a
        // moment. A velocity set at each frame would push like a wall of infinite weight.
        if flags & IMPACT == 0 && g.truth(N::Collided, &car) {
            self.drive.contact = Some(now);
        }
        let touching = !past(self.drive.contact, now, CONTACT_MS);
        let near_mine = touching
            && mine.filter(|m| *m != car).and_then(|m| g.vector(N::Coords, &[m[0], m[1], 0])).is_some_and(|m| gap(m, c) < 8.);
        let grounded = flags & GROUNDED != 0;
        let mut e = [to[0] - c[0], to[1] - c[1], to[2] - c[2]];
        if grounded && !(-6. ..=3.).contains(&e[2]) {
            // Under the ground or up in the air: put back above its start, then down.
            g.place(car, [to[0], to[1], to[2] + 1.], heading);
            g.call(N::OnGround, &[car[0], car[1], 0]);
            return;
        }
        if grounded || e[2].abs() < 1.5 {
            e[2] = 0.;
        }
        let far = flat(e).hypot(e[2]);
        let still = flat(v).hypot(v[2]) < 0.2;
        if still && far < 0.6 && g.float(N::Heading, &car).is_some_and(|h| turn(h, heading).abs() < 0.15) {
            // Standing where it should: its own wheels hold it, turned as they were.
            if self.drive.moving {
                self.drive.moving = false;
                g.push(car, [0.; 3]);
            }
            return;
        }
        self.drive.moving = true;
        if !self.drive.started {
            // Its brake on and its engine off, it was dragged on locked wheels.
            self.drive.started = true;
            g.call(N::EngineOn, &[car[0], car[1], 1, 1, 0]);
            g.call(N::Handbrake, &[car[0], car[1], 0]);
        }
        self.steer(g, car, v, heading, dt);
        // Stuck on something its player went past (a wall, a car on one game only): put
        // where it is, not ground along it. Against this player's own vehicle: left to the
        // physics unless really lost, or it would be put inside it.
        let lost = far > flat(v).max(12.);
        let stuck = touching && !near_mine && far > 4.;
        if lost || stuck || !g.has(N::SetVelocity) {
            g.place(car, [to[0], to[1], to[2] + 0.5], heading);
            g.call(N::OnGround, &[car[0], car[1], 0]);
            return;
        }
        if near_mine {
            return;
        }
        let pull = if far < 0.5 { 1.5 } else if far < 3. { 2.5 } else { 4. };
        let most = (flat(v) * 0.4).max(8.);
        let k = if far * pull > most { most / far } else { pull };
        let mut go = [v[0] + e[0] * k, v[1] + e[1] * k, v[2] + e[2] * k];
        if e[2] == 0.
            && let Some(own) = g.vector(N::Velocity, &[car[0], car[1], 0])
        {
            // A bump's way up, given back each time, would climb for good; a push down
            // would have it bounce on its suspension.
            go[2] = if grounded { own[2].min(0.) } else { own[2] };
        }
        if still && far < 0.15 {
            go = [0.; 3];
        }
        g.push(car, go);
        // Turned by its own motion when nearly right: set at each frame, its tilt on the road
        // would be lost and it would jump on its wheels.
        let pose = p.rotation.filter(|_| flags & ROTATION != 0);
        let off = g.float(N::Heading, &car).map(|h| turn(h, heading));
        let tilted = pose.is_some_and(|r| {
            g.vector(N::Rotation, &[car[0], car[1], 2])
                .is_none_or(|o| turn(o[0], r[0]).abs() > 0.2 || turn(o[1], r[1]).abs() > 0.2)
        });
        if let Some(off) = off.filter(|o| o.abs() < 0.5 && !tilted && g.has(N::SetTurning)) {
            // As fast as its player turns, plus what it is off by.
            let rate = self.drive.yaw_rate;
            if off.abs() > 0.01 || rate.abs() > 0.01 {
                g.call(N::SetTurning, &[car[0], car[1], xy(0., 0.), bits((rate + off * 4.).clamp(-4., 4.))]);
            }
            return;
        }
        match pose {
            Some(r) if g.has(N::SetRotation) => {
                g.call(N::SetRotation, &[car[0], car[1], xy(r[0], r[1]), bits(r[2]), 2, 1]);
            }
            _ => {
                g.call(N::SetHeading, &[car[0], car[1], bits(heading)]);
            }
        }
    }

    /// The front wheels, from its player's turning rate and its speed along its nose:
    /// signed, so that they point the right way backing up, eased, and kept as they
    /// are when it slows down (a driver holds the wheel at a stop).
    fn steer(&mut self, g: &mut impl Game, car: Handle, v: [f32; 3], heading: f32, dt: f32) {
        let d = &mut self.drive;
        let ahead = -heading.sin() * v[0] + heading.cos() * v[1];
        if ahead.abs() > 1. {
            let want = ((WHEELBASE * d.yaw_rate / ahead).atan() / FULL_LOCK).clamp(-1., 1.);
            d.wheel += (want - d.wheel) * (dt * 8.).min(1.);
        }
        g.call(N::SteerBias, &[car[0], car[1], bits(d.wheel)]);
    }
}

pub(super) fn go_to(g: &mut impl Game, ped: Handle, at: [f32; 3], pace: f32) {
    g.call(
        N::GoTo,
        &[
            ped[0], ped[1], xy(at[0], at[1]), bits(at[2]), bits(pace) | (0xFFFF_FFFF << 32), bits(0.25) << 32,
            bits(40_000.), 0, 0, 0, 0, 0,
        ],
    );
}

#[cfg(test)]
#[path = "replica_tests.rs"]
pub(super) mod tests;
