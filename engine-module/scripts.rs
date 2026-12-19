//! The game's own scripts in a multiplayer session: each one that runs is logged once (its name hash),
//! and those the server names in `block_scripts` are stopped as soon as they run. This stops a part of
//! the game at its source (the phone's apps, the companion's call, ambient scenes...) without holding
//! any key back (user, 2026-12-17: a server's own key mappings must keep working).
//!
//! Build 1.0.2.1 only (layout read from the title): the thread table is used only if the code that
//! reads it is where it is in that build.

use std::collections::HashSet;
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::time::Instant;

use viengine_loader::LoadedImage;

use super::replica::{Game, N, past};

/// A loop of the game over its script threads (`movzx eax, word [count]; ...; mov rcx, [table]`).
const THREADS_READ: (u32, &[u8]) = (
    0x029D_5EB0,
    &[0x0f, 0xb7, 0x05, 0xa9, 0x19, 0x42, 0x07, 0x48, 0x85, 0xc0, 0x74, 0x27, 0x48, 0x8b, 0x0d, 0x95, 0x19, 0x42, 0x07, 0x31, 0xd2, 0x4c, 0x8b, 0x04],
);
/// `GtaThread**` and its `u16` count.
const THREADS: u32 = 0x09DF_7858;
const THREAD_COUNT: u32 = 0x09DF_7860;
/// In a thread: name hash (`u32`), state (`u8`, 1 to 3 while it runs), id (`u32`).
const NAME_HASH: usize = 0x2B8;
const STATE: usize = 836;
const ID: usize = 840;
const MOST: usize = 1024;
const EVERY_MS: u64 = 500;

/// `void TimeWarp_SetScript(float scale)`: every slow motion of the game (focus, camera options, scripts)
/// goes through it; it does nothing while the byte at [`TIME_WARP_BLOCKED`] is set.
const TIME_WARP_SET: (u32, &[u8]) = (
    0x03E9_57B0,
    &[0x48, 0x83, 0xec, 0x18, 0xc5, 0xf8, 0x29, 0x34, 0x24, 0x80, 0x3d, 0xb8, 0x2a, 0xa6, 0x05, 0x00, 0x75, 0x7b],
);
const TIME_WARP_BLOCKED: u32 = 0x098F_8278;

// Ambient scenes (0x33CD097C) are NOT stopped here: stopping that script crashed the game 1.5 s
// later in its script machinery (user test, 2026-12-18 10:19).

/// The phone's own script: on the stack of every phone and WAiNKit native the server's rule stopped
/// (user test 2026-12-18 15:13), started when the player arrives. Stopped while `phone = off`, which
/// stops the phone and the WAiNKit at their source.
const PHONE_SCRIPT: u32 = 0x71BD_9CF7;

static BASE: AtomicUsize = AtomicUsize::new(0);
static WARP: AtomicUsize = AtomicUsize::new(0);
/// The time warp was blocked here (and is given back when slow motion is allowed again).
static WARP_HELD: AtomicBool = AtomicBool::new(false);
/// The name hashes the server stops (`block_scripts`).
static BLOCKED: Mutex<Vec<u32>> = Mutex::new(Vec::new());
static SEEN: Mutex<Option<HashSet<u32>>> = Mutex::new(None);
static LAST: Mutex<Option<Instant>> = Mutex::new(None);

/// Checks the table's place in the mapped title, before its threads start.
pub(super) fn install(image: &LoadedImage) {
    let (rva, bytes) = THREADS_READ;
    let ok = image.code_address(rva).is_ok_and(|at| {
        // SAFETY: code_address checked that the range is in the mapped code section.
        unsafe { std::slice::from_raw_parts(at as *const u8, bytes.len()) == bytes }
    });
    if !ok {
        tracing::warn!("VIEngine scripts: the script thread table differs from the 1.0.2.1 profile; block_scripts does nothing");
        return;
    }
    BASE.store(image.base(), Ordering::Release);
    tracing::info!("VIEngine scripts: the game's script threads are found");
    let (rva, bytes) = TIME_WARP_SET;
    if image.code_address(rva).is_ok_and(|at| {
        // SAFETY: as above.
        unsafe { std::slice::from_raw_parts(at as *const u8, bytes.len()) == bytes }
    }) {
        WARP.store(image.base(), Ordering::Release);
        tracing::info!("VIEngine scripts: the game's time warp is found (slow_motion)");
    } else {
        tracing::warn!("VIEngine scripts: the game's time warp differs from the 1.0.2.1 profile; slow_motion = off cannot hold it");
    }
}

/// The game's name hash of a script: Jenkins one-at-a-time of the lowercase name.
pub(super) fn name_hash(name: &str) -> u32 {
    let mut h: u32 = 0;
    for b in name.bytes().map(|b| b.to_ascii_lowercase()) {
        h = h.wrapping_add(u32::from(b));
        h = h.wrapping_add(h << 10);
        h ^= h >> 6;
    }
    h = h.wrapping_add(h << 3);
    h ^= h >> 11;
    h.wrapping_add(h << 15)
}

/// `block_scripts` of the server (`WORLD` field 8): names, or hashes written `0x...`, comma or space separated.
pub(super) fn set_blocked(list: &str) {
    let hashes: Vec<u32> = parse(list);
    if !hashes.is_empty() {
        tracing::info!(count = hashes.len(), "VIEngine scripts: the server stops these game scripts");
    }
    *BLOCKED.lock().unwrap_or_else(|e| e.into_inner()) = hashes;
}

fn parse(list: &str) -> Vec<u32> {
    list.split([',', ' ', ';'])
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .filter_map(|s| match s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
            Some(hex) => u32::from_str_radix(hex, 16).ok(),
            None => Some(name_hash(s)),
        })
        .collect()
}

/// The session ended: the game's scripts and its time are its own again.
pub(super) fn reset() {
    BLOCKED.lock().unwrap_or_else(|e| e.into_inner()).clear();
    time_warp(true);
}

/// `slow_motion = off`: the game's time stays at normal speed, whatever asks to slow it. Its own
/// switch is used: time set back to 1, then the warp held, as the game does in its cutscenes.
pub(super) fn time_warp(allowed: bool) {
    let base = WARP.load(Ordering::Acquire);
    if base == 0 {
        return;
    }
    let flag = (base + TIME_WARP_BLOCKED as usize) as *mut u8;
    let held = WARP_HELD.load(Ordering::Relaxed);
    // SAFETY: the byte the checked function reads (see below).
    if (allowed && !held) || (!allowed && held && unsafe { flag.read_volatile() } != 0) {
        return; // as asked already (the game may clear the byte: it is held again then)
    }
    // SAFETY: the function was checked against its first bytes in install (its `cmp byte [rip+X]`
    // names this byte); called on the game's script thread, as the game calls it.
    unsafe {
        if allowed {
            flag.write_volatile(0);
        } else {
            let set: extern "C" fn(f32) = std::mem::transmute(base + TIME_WARP_SET.0 as usize);
            flag.write_volatile(0);
            set(1.0);
            flag.write_volatile(1);
        }
    }
    WARP_HELD.store(!allowed, Ordering::Relaxed);
    if allowed == held {
        tracing::info!(allowed, "VIEngine scripts: the game's slow motion");
    }
}

/// The running threads: `(id, name hash)`.
fn running(base: usize) -> Vec<(u32, u32)> {
    let mut out = Vec::new();
    // SAFETY: the table's place was checked in install; every pointer is checked before it is read,
    // and an empty or dying slot is skipped.
    unsafe {
        let n = ((base + THREAD_COUNT as usize) as *const u16).read_unaligned() as usize;
        let table = ((base + THREADS as usize) as *const usize).read_unaligned();
        if table < 0x10000 {
            return out;
        }
        for i in 0..n.min(MOST) {
            let p = ((table + 8 * i) as *const usize).read_unaligned();
            if p < 0x10000 || p % 8 != 0 {
                continue;
            }
            let id = ((p + ID) as *const u32).read_unaligned();
            let state = ((p + STATE) as *const u8).read_unaligned();
            if id != 0 && (1..=3).contains(&state) {
                out.push((id, ((p + NAME_HASH) as *const u32).read_unaligned()));
            }
        }
    }
    out
}

/// Every script thread: `(name hash, address)`. For the native study, which looks for the thread
/// the calling script runs on in the stack of a native call.
pub(super) fn threads() -> Vec<(u32, usize)> {
    let base = BASE.load(Ordering::Acquire);
    let mut out = Vec::new();
    if base == 0 {
        return out;
    }
    // SAFETY: as in `running`: the table was checked in install and each pointer before it is read.
    unsafe {
        let n = ((base + THREAD_COUNT as usize) as *const u16).read_unaligned() as usize;
        let table = ((base + THREADS as usize) as *const usize).read_unaligned();
        if table < 0x10000 {
            return out;
        }
        for i in 0..n.min(MOST) {
            let p = ((table + 8 * i) as *const usize).read_unaligned();
            if p < 0x10000 || p % 8 != 0 || ((p + ID) as *const u32).read_unaligned() == 0 {
                continue;
            }
            out.push((((p + NAME_HASH) as *const u32).read_unaligned(), p));
        }
    }
    out
}

/// On the game's script thread, in a session: logs new scripts, stops the blocked ones.
pub(super) fn tick(g: &mut impl Game, now: Instant) {
    let base = BASE.load(Ordering::Acquire);
    if base == 0 {
        return;
    }
    {
        let mut last = LAST.lock().unwrap_or_else(|e| e.into_inner());
        if !past(*last, now, EVERY_MS) {
            return;
        }
        *last = Some(now);
    }
    let blocked = BLOCKED.lock().unwrap_or_else(|e| e.into_inner()).clone();
    let phone_off = super::rules::allowed("phone") == Some(false);
    for (id, hash) in running(base) {
        let stop = hash != 0x33CD_097C && (blocked.contains(&hash) || (phone_off && hash == PHONE_SCRIPT));
        let new = SEEN.lock().unwrap_or_else(|e| e.into_inner()).get_or_insert_with(HashSet::new).insert(hash);
        if new {
            tracing::info!(hash = format_args!("{hash:08x}"), id, stopped = stop, "VIEngine scripts: a game script runs");
        }
        if stop && g.has(N::TerminateThread) {
            g.call(N::TerminateThread, &[u64::from(id)]);
        }
    }
}

#[test]
fn names_and_hashes_are_read_as_the_game_hashes_them() {
    assert_eq!(name_hash("a"), 0xCA2E_9442);
    assert_eq!(name_hash("Main"), name_hash("main"));
    assert_eq!(parse("main, 0x1234abcd;  cellphone_flashhand"), vec![name_hash("main"), 0x1234_ABCD, name_hash("cellphone_flashhand")]);
    assert!(parse("  , ").is_empty());
}
