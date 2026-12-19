//! The game's clock speed and its story character switch, held in the engine for the server's
//! rules (`slow_motion`, `character_switch`). Nothing here holds a key back (user, 2026-12-17: a
//! server's own key mappings must keep working): the game's own values are held instead.
//!
//! - Time: the game keeps 7 time scales and the one in effect. Focus, the camera options and the
//!   game's scripts each slow the game down through one of them, not only through the scripts'
//!   time warp. With `slow_motion = off`, any of them below normal speed is put back to 1.0 each
//!   frame, and right after the game's timer update, the one that uses them (the crash and jump slow
//!   motion of the cameras is set and used within that update, never seen from a script), so nobody is
//!   slowed down while the other players move on.
//! - Character switch: the game starts a switch between its two story characters only while its
//!   "switch disabled" byte is clear. With `character_switch = off` that byte is held set.
//!
//! The places are found by their code (masked bytes) in the mapped title when the engine starts,
//! so a different build of the game only loses the rule (logged), never crashes.

use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};

use viengine_loader::LoadedImage;

/// Code that reads a value of the game, and where its `[rip + disp32]` operand is.
struct Wanted {
    name: &'static str,
    pattern: &'static str,
    /// Offset of the `disp32` in the pattern.
    disp: usize,
    /// Offset of the end of that instruction (the `disp32` counts from there).
    end: usize,
}

/// The first of the game's 7 time scales (`f32` each), as its timer update loads them.
const SCALES: Wanted = Wanted {
    name: "time scales",
    pattern: "48 8B 06 42 80 7C 30 1F 01 0F 85 81 00 00 00 C5 FA 10 25 ?? ?? ?? ?? C5 FA 10 3D ?? ?? ?? ?? C5 FA 10 2D ?? ?? ?? ?? C5 FA 10 1D ?? ?? ?? ?? C5 FA 10 15",
    disp: 19,
    end: 23,
};
/// The time scale in effect (`f32`).
const EFFECTIVE: Wanted = Wanted {
    name: "time scale in effect",
    pattern: "C5 FA 10 0D ?? ?? ?? ?? C5 F2 C2 0D ?? ?? ?? ?? 01 C5 FA 59 C3 C5 FA 5D C2 C5 EA 5C C0 C5 F0 55 C0 C5 F0 57 C9 C5 F8 2E C1 77 14",
    disp: 4,
    end: 8,
};
/// The "switch disabled" byte (`test byte [rip + X], 1; jnz` before a character switch starts).
const SWITCH: Wanted = Wanted {
    name: "character switch",
    pattern: "F6 05 ?? ?? ?? ?? 01 0F 85 C4 00 00 00 C7 05 ?? ?? ?? ?? 01 00 00 00 8B AC 24 18 01 00 00 44 8A A4 24 10 01 00",
    disp: 2,
    end: 7,
};
/// The game's timer update, a call (`lea rcx, [rip + X]; call update`): the time scales are held at
/// normal speed when it returns.
const UPDATE: &str = "7C 24 40 C5 F8 29 74 24 30 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 35 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 48 C7 05 ?? ?? ?? ?? 00 00 00 00 48 85 C0 74 6E";
/// Offset of that `call` in [`UPDATE`].
const UPDATE_CALL: usize = 16;
const SLOTS: usize = 7;

static SCALES_AT: AtomicUsize = AtomicUsize::new(0);
static EFFECTIVE_AT: AtomicUsize = AtomicUsize::new(0);
static SWITCH_AT: AtomicUsize = AtomicUsize::new(0);
/// The switch byte was set here (and is cleared again when the rule allows it).
static SWITCH_HELD: AtomicBool = AtomicBool::new(false);
/// The first slowed time held back was logged.
static TOLD: AtomicBool = AtomicBool::new(false);
/// `slow_motion = off` in a session: the timer update holds the scales too.
static HOLDING: AtomicBool = AtomicBool::new(false);

/// Finds the values in the mapped title, before its threads start.
pub(super) fn install(image: &LoadedImage) {
    let base = image.base();
    // SAFETY: the title is mapped as a module: its PE headers stay readable.
    let Some((size, sections)) = (unsafe { layout(base) }) else {
        tracing::warn!("VIEngine game locks: the title's headers are not readable; slow_motion and character_switch cannot be held");
        return;
    };
    for (wanted, slot) in [(&SCALES, &SCALES_AT), (&EFFECTIVE, &EFFECTIVE_AT), (&SWITCH, &SWITCH_AT)] {
        let pattern = parse(wanted.pattern);
        let at = sections.iter().find_map(|&(start, len)| {
            // SAFETY: an executable section of the mapped title, inside its image.
            let code = unsafe { std::slice::from_raw_parts(start as *const u8, len) };
            let hit = find(code, &pattern)?;
            let disp = i32::from_le_bytes(code[hit + wanted.disp..hit + wanted.disp + 4].try_into().ok()?);
            let target = (start + hit + wanted.end).checked_add_signed(disp as isize)?;
            (target >= base && target + SLOTS * 4 <= base + size).then_some(target)
        });
        match at {
            Some(at) => {
                slot.store(at, Ordering::Release);
                tracing::info!(name = wanted.name, rva = format_args!("{:#x}", at - base), "VIEngine game locks: found");
            }
            None => tracing::warn!(name = wanted.name, "VIEngine game locks: not found in this build of the game; its rule cannot hold it"),
        }
    }
    if SCALES_AT.load(Ordering::Relaxed) == 0 {
        return;
    }
    let pattern = parse(UPDATE);
    let site = sections.iter().find_map(|&(start, len)| {
        // SAFETY: as above.
        let code = unsafe { std::slice::from_raw_parts(start as *const u8, len) };
        let hit = find(code, &pattern)?;
        let old: [u8; 5] = code[hit + UPDATE_CALL..hit + UPDATE_CALL + 5].try_into().ok()?;
        Some((start + hit + UPDATE_CALL, old))
    });
    let Some((site, old)) = site else {
        tracing::warn!("VIEngine game locks: the timer update is not found in this build; the cameras' slow motion may show");
        return;
    };
    // SAFETY: a direct call of the title's code (`E8` checked by call_after), found by its bytes, to a
    // function that returns to it; no title thread runs yet.
    match unsafe { viengine_loader::call_after(site, &old, after_update, 0) } {
        Ok(()) => tracing::info!(rva = format_args!("{:#x}", site - base), "VIEngine game locks: the timer update holds the time (slow_motion)"),
        Err(error) => tracing::warn!(?error, "VIEngine game locks: the timer update could not be followed"),
    }
}

/// After each timer update of the game, on its own thread.
fn after_update(_rcx: usize, _cookie: usize) {
    if HOLDING.load(Ordering::Relaxed) {
        hold_scales();
    }
}

/// `slow_motion`: each frame on the game's script thread while a server's rules are known.
pub(super) fn hold_time(allowed: bool) {
    HOLDING.store(!allowed, Ordering::Relaxed);
    if !allowed {
        hold_scales();
    }
}

fn hold_scales() {
    let scales = SCALES_AT.load(Ordering::Acquire);
    if scales != 0 {
        for i in 0..SLOTS {
            normal_speed((scales + i * 4) as *mut f32);
        }
    }
    let effective = EFFECTIVE_AT.load(Ordering::Acquire);
    if effective != 0 {
        normal_speed(effective as *mut f32);
    }
}

fn normal_speed(scale: *mut f32) {
    // SAFETY: one of the game's time scales found in install, in the title's own data; a lone
    // aligned f32 that the game also writes from its threads.
    unsafe {
        let value = scale.read_volatile();
        if value > 0.0 && value < 0.99 {
            scale.write_volatile(1.0);
            if !TOLD.swap(true, Ordering::Relaxed) {
                tracing::info!(value, "VIEngine game locks: the game slowed its time down; held at normal speed (slow_motion = off)");
            }
        }
    }
}

/// `character_switch`: each frame on the game's script thread while a server's rules are known.
pub(super) fn character_switch(allowed: bool) {
    let at = SWITCH_AT.load(Ordering::Acquire);
    if at == 0 {
        return;
    }
    let flag = at as *mut u8;
    // SAFETY: the game's "switch disabled" byte found in install, in the title's own data.
    unsafe {
        let value = flag.read_volatile();
        if !allowed {
            if value & 1 == 0 {
                flag.write_volatile(value | 1);
                if !SWITCH_HELD.swap(true, Ordering::Relaxed) {
                    tracing::info!("VIEngine game locks: the story character switch is off (character_switch = off)");
                }
            }
        } else if SWITCH_HELD.swap(false, Ordering::Relaxed) {
            flag.write_volatile(value & !1);
        }
    }
}

/// Just before this player's character is changed: the game's own scripts set the "switch disabled"
/// byte too, and the change is refused while it is set (user test 2026-12-18 15:35: refused for
/// 20 s, then taken by chance). Cleared for this call; held again by [`character_switch`] next frame.
pub(super) fn switch_free() {
    let at = SWITCH_AT.load(Ordering::Acquire);
    if at == 0 {
        return;
    }
    let flag = at as *mut u8;
    // SAFETY: the byte found in install, as in character_switch.
    unsafe { flag.write_volatile(flag.read_volatile() & !1) };
    SWITCH_HELD.store(false, Ordering::Relaxed);
}

/// The session ended: what was held is given back.
pub(super) fn reset() {
    HOLDING.store(false, Ordering::Relaxed);
    character_switch(true);
    TOLD.store(false, Ordering::Relaxed);
}

/// `(SizeOfImage, executable sections as (address, length))` of a mapped PE image.
///
/// # Safety
/// `base` must be the start of a mapped PE image.
unsafe fn layout(base: usize) -> Option<(usize, Vec<(usize, usize)>)> {
    // SAFETY: the caller's promise; every offset read is inside the headers it describes.
    unsafe {
        let u16_at = |at: usize| (at as *const u16).read_unaligned();
        let u32_at = |at: usize| (at as *const u32).read_unaligned();
        if u16_at(base) != 0x5A4D {
            return None;
        }
        let nt = base + u32_at(base + 0x3C) as usize;
        if u32_at(nt) != 0x4550 {
            return None;
        }
        let count = u16_at(nt + 6) as usize;
        let optional = nt + 24;
        let size = u32_at(optional + 56) as usize;
        let table = optional + u16_at(nt + 20) as usize;
        let mut sections = Vec::new();
        for i in 0..count.min(96) {
            let section = table + i * 40;
            let (length, rva, flags) = (u32_at(section + 8) as usize, u32_at(section + 12) as usize, u32_at(section + 36));
            if flags & 0x2000_0000 != 0 && rva + length <= size {
                sections.push((base + rva, length));
            }
        }
        Some((size, sections))
    }
}

/// `"48 8B ?? 06"` -> bytes, `None` for a wildcard.
fn parse(pattern: &str) -> Vec<Option<u8>> {
    pattern.split_whitespace().map(|b| u8::from_str_radix(b, 16).ok()).collect()
}

/// The first place in `code` that matches `pattern` (which starts with a fixed byte).
fn find(code: &[u8], pattern: &[Option<u8>]) -> Option<usize> {
    let first = (*pattern.first()?)?;
    let last = code.len().checked_sub(pattern.len())?;
    (0..=last).find(|&i| code[i] == first && pattern.iter().zip(&code[i..]).all(|(p, b)| p.is_none_or(|p| p == *b)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_pattern_with_wildcards_is_found_and_its_target_read() {
        let pattern = parse(SWITCH.pattern);
        assert_eq!(pattern.len(), 37);
        let mut code = vec![0x90u8; 64];
        let bytes: Vec<u8> = pattern.iter().map(|b| b.unwrap_or(0)).collect();
        code[10..10 + bytes.len()].copy_from_slice(&bytes);
        code[12..16].copy_from_slice(&100i32.to_le_bytes());
        let hit = find(&code, &pattern).unwrap();
        assert_eq!(hit, 10);
        let disp = i32::from_le_bytes(code[hit + SWITCH.disp..hit + SWITCH.disp + 4].try_into().unwrap());
        assert_eq!(hit + SWITCH.end + disp as usize, 117);
        assert_eq!(find(&code[..30], &pattern), None);
    }
}
