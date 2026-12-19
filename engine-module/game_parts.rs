//! The game's own screens a server turns off: its HUD (money, health, focus and stamina), its
//! phone (with its apps, the scanner among them), its minimap and its own pause map. Not by holding keys back (a
//! server's own key mappings must keep working, user 2026-12-17): each is a movie component in the
//! game's draw list, and is taken off it with the game's own unregister, as the game does when it
//! hides one. The game may put one back by itself; it is taken off again on the next pass.
//!
//! Build 1.0.2.1 only: every address is checked against its first bytes before it is used. The
//! names of the movies on screen are logged once each, to check what a name below stands for.

use std::collections::HashSet;
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::time::Instant;

use viengine_loader::LoadedImage;

/// `void Lock_Enter(lock)`, `void Lock_Leave(lock)`: the draw list's recursive lock.
const LOCK_ENTER: (u32, &[u8]) = (0x0000_4B40, &[0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x28]);
const LOCK_LEAVE: (u32, &[u8]) = (0x04D9_DAB0, &[0x48, 0x8b, 0x01, 0xff, 0x49, 0x10, 0x75, 0x2a, 0x49, 0xb8, 0x00, 0x00]);
/// `void MovieDraw_Unregister(component)`.
const UNREGISTER: (u32, &[u8]) = (0x0102_D8E0, &[0x56, 0x57, 0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0xce, 0x48, 0x8d, 0x0d]);
/// The draw list `{u32 capacity, u32 count, Component** items}`, its lock, and the movie class.
const DRAW_LIST_LOCK: u32 = 0x074F_7688;
const DRAW_LIST: u32 = 0x074F_76A8;
const MOVIE_VTABLE: u32 = 0x061B_4FA0;
/// `char*`: the component's name in the game's UI data.
const NAME: usize = 184;

/// The movies of each part. The HUD's is one movie for money, health, focus and stamina.
const HUD: &[&str] = &["hud"];
const MINIMAP: &[&str] = &["minimap"];
/// The phone and its apps: any movie whose name holds one of these.
const PHONE: &[&str] = &["phone", "cellphone"];
/// The game's own map of the pause screen (user test 2026-12-18: its movie on the draw list).
const GAME_MAP: &[&str] = &["map_scripted_movie"];
/// The subtitles of the voices the game still plays (scenario characters, the story): with the HUD.
const SUBTITLES: &[&str] = &["subtitle"];

const EVERY_MS: u128 = 250;

/// Diagnostic: more of the game's screens to take off while the server's `game_hud` rule is off,
/// `VI_HIDE_MOVIES=name,name` (exact names as the log writes them). For finding the one that draws the
/// key hints on the right that stay with the phone and the pause (user tests 2026-12-18 11:57-12:05).
static EXTRA: std::sync::LazyLock<Vec<String>> = std::sync::LazyLock::new(|| {
    let list: Vec<String> = std::env::var("VI_HIDE_MOVIES")
        .unwrap_or_default()
        .split([',', ' ', ';'])
        .map(str::trim)
        .filter(|s| !s.is_empty() && s.len() <= 64)
        .take(8)
        .map(str::to_owned)
        .collect();
    if !list.is_empty() {
        tracing::info!(names = list.join(" "), "VIEngine game parts: more screens to take off from VI_HIDE_MOVIES");
    }
    list
});

static BASE: AtomicUsize = AtomicUsize::new(0);
static READY: AtomicBool = AtomicBool::new(false);
/// A resource asked for the game's minimap to go (VIMPMaps draws its own): `DisplayRadar(false)`.
static RADAR_OFF: AtomicBool = AtomicBool::new(false);
static SEEN: Mutex<Option<HashSet<String>>> = Mutex::new(None);
static LAST: Mutex<Option<Instant>> = Mutex::new(None);

/// Checks the addresses in the mapped title, before its threads start.
pub(super) fn install(image: &LoadedImage) {
    let base = image.base();
    let ok = [LOCK_ENTER, LOCK_LEAVE, UNREGISTER].iter().all(|&(rva, bytes)| {
        image.code_address(rva).is_ok_and(|at| {
            // SAFETY: code_address checked that the handler is in the mapped code section.
            let have = unsafe { std::slice::from_raw_parts(at as *const u8, bytes.len()) };
            have == bytes
        })
    });
    if !ok {
        tracing::warn!("VIEngine game parts: the draw list functions differ from the 1.0.2.1 profile; the game's HUD stays");
        return;
    }
    BASE.store(base, Ordering::Release);
    READY.store(true, Ordering::Release);
    tracing::info!("VIEngine game parts: the game's draw list is found");
}

/// `DisplayRadar(on)` of a resource; returns whether the game's minimap is shown.
pub(super) fn radar(on: Option<bool>) -> bool {
    if let Some(on) = on {
        RADAR_OFF.store(!on, Ordering::Relaxed);
    }
    !RADAR_OFF.load(Ordering::Relaxed)
}

/// The session ended: a resource's minimap choice goes with it.
pub(super) fn reset() {
    RADAR_OFF.store(false, Ordering::Relaxed);
}

/// Each frame, on the game's script thread: what is allowed stays, the rest is taken off.
pub(super) fn tick(hud: bool, phone: bool, minimap: bool, game_map: bool, now: Instant) {
    if !READY.load(Ordering::Acquire) {
        return;
    }
    {
        let mut last = LAST.lock().unwrap_or_else(|e| e.into_inner());
        if last.is_some_and(|t| now.duration_since(t).as_millis() < EVERY_MS) {
            return;
        }
        *last = Some(now);
    }
    let minimap = minimap && !RADAR_OFF.load(Ordering::Relaxed);
    let off = |name: &str| {
        (!hud && (HUD.contains(&name) || EXTRA.iter().any(|e| e == name) || SUBTITLES.iter().any(|p| name.to_ascii_lowercase().contains(p))))
            || (!minimap && MINIMAP.contains(&name))
            || (!phone && PHONE.iter().any(|p| name.to_ascii_lowercase().contains(p)))
            || (!game_map && GAME_MAP.contains(&name))
    };
    let base = BASE.load(Ordering::Acquire);
    let (enter, leave, unregister): (extern "C" fn(usize), extern "C" fn(usize), extern "C" fn(usize)) =
        // SAFETY: each address was checked against its first bytes in install; the game's own ABI.
        unsafe {
            (
                std::mem::transmute(base + LOCK_ENTER.0 as usize),
                std::mem::transmute(base + LOCK_LEAVE.0 as usize),
                std::mem::transmute(base + UNREGISTER.0 as usize),
            )
        };
    let lock = base + DRAW_LIST_LOCK as usize;
    let list = base + DRAW_LIST as usize;
    let mut drop = Vec::new();
    let mut names = Vec::new();
    enter(lock);
    // SAFETY: the list is read under its lock; each item is checked by class before its name is read.
    unsafe {
        let count = ((list + 4) as *const u32).read_unaligned().min(256) as usize;
        let items = ((list + 8) as *const usize).read_unaligned();
        if items != 0 {
            for i in 0..count {
                let c = ((items + 8 * i) as *const usize).read_unaligned();
                if c == 0 || (c as *const usize).read_unaligned() != base + MOVIE_VTABLE as usize {
                    continue;
                }
                let text = ((c + NAME) as *const *const std::ffi::c_char).read_unaligned();
                if text.is_null() {
                    continue;
                }
                let name = std::ffi::CStr::from_ptr(text).to_string_lossy().into_owned();
                if off(&name) {
                    drop.push(c);
                }
                names.push(name);
            }
        }
    }
    leave(lock);
    for c in drop {
        unregister(c);
    }
    let mut seen = SEEN.lock().unwrap_or_else(|e| e.into_inner());
    let seen = seen.get_or_insert_with(HashSet::new);
    for name in names {
        if seen.len() < 128 && seen.insert(name.clone()) {
            tracing::info!(name, hidden = off(&name), "VIEngine game parts: a game screen on the draw list");
        }
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn nothing_happens_before_the_draw_list_is_found() {
        super::tick(false, false, false, false, std::time::Instant::now());
        assert!(super::radar(None));
        assert!(!super::radar(Some(false)));
        super::reset();
        assert!(super::radar(None));
    }
}
