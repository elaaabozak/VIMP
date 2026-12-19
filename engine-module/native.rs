//! VIEngine-owned access to the build 1.0.2.1 native handlers.
//!
//! PLAYER_PED_ID captures the local character on a game script
//! thread. Native calls are made there, never from the render/gameplay tick.

use std::cell::Cell;
use std::sync::LazyLock;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicUsize, Ordering};
use std::time::Instant;

use iced_x86::{Decoder, DecoderOptions, FlowControl};
use viengine_loader::LoadedImage;
use viengine_loader::callhook::{self, Regs};
use windows_sys::Win32::System::Threading::GetCurrentThreadId;

const BUILD_PREFIX: &str = "b99f876b74d4a77f";
const PLAYER_PED_ID_RVA: u32 = 0x0450_4480;
const GET_ENTITY_COORDS_RVA: u32 = 0x03c0_9d00;
const PLAYER_PED_ID_HASH: u64 = 0x6471_f11f_f69d_8a77;
const GET_ENTITY_COORDS_HASH: u64 = 0x6c66_0bb2_5792_a0f9;
const CAPTURE_INTERVAL_MS: u64 = 50;
const APPLY_INTERVAL_MS: u64 = 5;
static LAST_APPLIED_MS: AtomicU64 = AtomicU64::new(0);
/// The copies move between two states too, about once a frame.
const COPIES_INTERVAL_MS: u64 = 12;
static LAST_COPIES_MS: AtomicU64 = AtomicU64::new(0);
const HASH_SCAN_BYTES: usize = 0x200;

static INSTALLED: AtomicBool = AtomicBool::new(false);
static PLAYER_PED_ID_HANDLER: AtomicUsize = AtomicUsize::new(0);
static GET_ENTITY_COORDS_HANDLER: AtomicUsize = AtomicUsize::new(0);
static SCRIPT_THREAD_ID: AtomicU32 = AtomicU32::new(0);
static LAST_CAPTURE_MS: AtomicU64 = AtomicU64::new(0);
static START: LazyLock<Instant> = LazyLock::new(Instant::now);

thread_local! {
    static CAPTURING: Cell<bool> = const { Cell::new(false) };
    static OWN_PED: Cell<Option<[u64; 2]>> = const { Cell::new(None) };
}

#[repr(C)]
struct NativeContext {
    args: *mut u64,
    ret: *mut u64,
    argc: i32,
    padding: i32,
    opaque: [u64; 28],
}

type NativeHandler = unsafe extern "system" fn(*mut NativeContext);

#[repr(align(32))]
struct Aligned<T>(T);

struct CaptureGuard;

impl Drop for CaptureGuard {
    fn drop(&mut self) {
        CAPTURING.with(|active| active.set(false));
    }
}

/// Installs the build-checked PLAYER_PED_ID handler hook before title threads start.
/// The callback records the script thread and captures a small native snapshot there.
pub fn install(hash: &str, image: &LoadedImage) {
    if !crate::mods::is_multiplayer() || INSTALLED.load(Ordering::Acquire) {
        return;
    }
    if !hash.to_ascii_lowercase().starts_with(BUILD_PREFIX) {
        tracing::warn!("VIEngine natives: unsupported build; native synchronization stays off");
        return;
    }

    let player = match image.code_address(PLAYER_PED_ID_RVA) {
        Ok(address) => address,
        Err(error) => {
            tracing::warn!(%error, "VIEngine natives: PLAYER_PED_ID handler RVA is not code");
            return;
        }
    };
    let coords = match image.code_address(GET_ENTITY_COORDS_RVA) {
        Ok(address) => address,
        Err(error) => {
            tracing::warn!(%error, "VIEngine natives: GET_ENTITY_COORDS handler RVA is not code");
            return;
        }
    };
    if !handler_hash_matches(image, PLAYER_PED_ID_RVA, PLAYER_PED_ID_HASH)
        || !handler_hash_matches(image, GET_ENTITY_COORDS_RVA, GET_ENTITY_COORDS_HASH)
    {
        tracing::warn!("VIEngine natives: handler hashes differ from the 1.0.2.1 profile");
        return;
    }
    let Some(prologue) = safe_prologue(player) else {
        tracing::warn!("VIEngine natives: PLAYER_PED_ID prologue is unsupported");
        return;
    };

    find_features(image,hash);
    PLAYER_PED_ID_HANDLER.store(player, Ordering::Release);
    GET_ENTITY_COORDS_HANDLER.store(coords, Ordering::Release);
    // SAFETY: this runs before spawn_main starts any title thread. The code
    // address and full prologue were checked against this exact image/profile.
    match unsafe { callhook::hook_entry(player, &prologue, player_ped_id_entered) } {
        Ok(()) => {
            install_light_observers();
            super::study::install(&[player]);
            INSTALLED.store(true, Ordering::Release);
            tracing::info!("VIEngine natives: own script-thread capture hook installed");
        }
        Err(error) => {
            PLAYER_PED_ID_HANDLER.store(0, Ordering::Release);
            GET_ENTITY_COORDS_HANDLER.store(0, Ordering::Release);
            tracing::warn!(%error, "VIEngine natives: could not install script-thread hook");
        }
    }
}

/// Looks the features' natives up in the title's code section, the one that
/// holds the handlers known by address.
fn find_features(image: &LoadedImage, hash:&str) {
    let base = image.base();
    // The section runs on both sides of a known handler; its ends are found page by page.
    let code = |rva: u32| image.code_address(rva).is_ok();
    let (mut first, mut last) = (PLAYER_PED_ID_RVA & !0xFFF, PLAYER_PED_ID_RVA & !0xFFF);
    while first >= 0x1000 && code(first - 0x1000) {
        first -= 0x1000;
    }
    while last.checked_add(0x1000).is_some_and(code) {
        last += 0x1000;
    }
    // SAFETY: each page from `first` up to `last` is the mapped image's code, which stays readable.
    let bytes = unsafe { std::slice::from_raw_parts((base + first as usize) as *const u8, (last - first) as usize) };
    let hits=super::features::find(bytes, base + first as usize);
    super::replica::install(&hits, base + first as usize);
    super::calls::install(&hits, base + first as usize);
    super::characters::install(image, hash, first, last, &hits);
    install_money_filters();
    install_time_scale_filter();
    install_native_blocks(bytes, base + first as usize);
    install_control_filter(bytes, base + first as usize);
    install_crash_watch(bytes, base + first as usize);
    install_lost_link_guard(image);
    install_link_owner_guard(image);
    super::game_parts::install(image);
    super::population::install(image);
    super::scripts::install(image);
    super::game_locks::install(image);
    super::study::remember(base + first as usize, (last - first) as usize);
    name_crash_natives(bytes, first);
}

// The native under the crash of 2026-12-18 (16:46, 16:49, 17:02, 17:49, 18:41; alone too, with or without
// the native study): a game script calls it and the game reads a null entity in it. Not stopped (what it
// returns is not known); each call with new arguments is written, five a second at most, with the scripts
// asking, so the last lines before the next crash tell which script and which entity.
const CRASH_NATIVE: u64 = 0x50F5_DDF1_0038_C824;
static CRASH_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static CRASH_LAST: std::sync::Mutex<(Vec<u64>, Option<Instant>, u32)> = std::sync::Mutex::new((Vec::new(), None, 0));

fn install_crash_watch(code: &[u8], start: usize) {
    let hits = super::scan::scan(code, &[CRASH_NATIVE]);
    let mut found = hits.iter().filter(|h| h.hash == CRASH_NATIVE);
    let (Some(hit), None) = (found.next(), found.next()) else {
        tracing::warn!("VIEngine natives: crash watch unavailable: no unique handler");
        return;
    };
    let entry = start + hit.start;
    let Some(bytes) = safe_prologue(entry) else {
        tracing::warn!("VIEngine natives: crash watch unavailable: unsupported entry");
        return;
    };
    // SAFETY: a unique handler of this build, found before title startup; same native ABI, whole
    // position-independent instructions only. The watch only reads the arguments and forwards.
    match unsafe { viengine_loader::detour(entry, &bytes, &[], crash_watch as *const () as usize, &CRASH_ORIGINAL) } {
        Ok(_) => tracing::info!(hash = %format!("{CRASH_NATIVE:016X}"), "VIEngine natives: crash watch installed"),
        Err(error) => tracing::warn!(?error, "VIEngine natives: crash watch unavailable"),
    }
}

// Cause of the crash under CRASH_NATIVE (found 2026-12-18 19:55 in the image): the native looks up
// the calling script's handler, then a link in it (handler +0x4b8 +0xb0: a flag at +0, an object id at
// +8). The game clears that link and hands the object found by that id to the function at
// LOST_LINK_RVA, without checking that the object still exists. When the object was deleted meanwhile
// (multiplayer deletes game entities), the lookup gives null and the function reads null +0x40c.
// The guard returns when it gets no object; the game clears the link right after the call. But the
// link then stays in its owner's list: see the owner guard below, which takes it out of there.
const LOST_LINK_RVA: u32 = 0x0139_b390;
/// The function's first bytes in this build: push rsi; push rdi; push rbx; sub rsp,0x20; lea rsi,[rcx+0x3f0].
const LOST_LINK_START: [u8; 14] = [0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8D, 0xB1, 0xF0, 0x03, 0x00, 0x00];
static LOST_LINK_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static LOST_LINK_SKIPS: AtomicU32 = AtomicU32::new(0);

fn install_lost_link_guard(image: &LoadedImage) {
    let Ok(entry) = image.code_address(LOST_LINK_RVA) else {
        tracing::warn!("VIEngine natives: lost link guard unavailable: address outside the code");
        return;
    };
    // SAFETY: code_address checked the address; the build hash was checked in install().
    let start = unsafe { std::slice::from_raw_parts(entry as *const u8, LOST_LINK_START.len()) };
    if start != LOST_LINK_START {
        tracing::warn!("VIEngine natives: lost link guard unavailable: unexpected code");
        return;
    }
    let Some(bytes) = safe_prologue(entry) else {
        tracing::warn!("VIEngine natives: lost link guard unavailable: unsupported entry");
        return;
    };
    // SAFETY: the bytes were matched above; the title has not started; whole position-independent
    // instructions only. The guard only reads its first argument.
    match unsafe { viengine_loader::detour(entry, &bytes, &[], lost_link_guard as *const () as usize, &LOST_LINK_ORIGINAL) } {
        Ok(_) => tracing::info!(rva = %format!("{LOST_LINK_RVA:#x}"), "VIEngine natives: lost link guard installed"),
        Err(error) => tracing::warn!(?error, "VIEngine natives: lost link guard unavailable"),
    }
}

unsafe extern "system" fn lost_link_guard(object: *mut u8, link: *mut u8) {
    if object.is_null() {
        let skips = LOST_LINK_SKIPS.fetch_add(1, Ordering::Relaxed) + 1;
        if skips <= 20 || skips.is_power_of_two() {
            let here = 0usize;
            let scripts = super::study::scripts_text(&super::study::scripts_on_stack(std::ptr::addr_of!(here) as usize));
            tracing::info!(skips, scripts, "VIEngine natives: a script's link points to a deleted object; left to the game to clear (crash avoided)");
        }
        let owner = DYING_OWNER.get();
        if !owner.is_null() {
            // SAFETY: the owner is being taken down on this thread, its list still there.
            unsafe { unlink(owner, link) };
        } else if !link.is_null() {
            // SAFETY: the game hands its own link, whose owner's id is cleared only after this call.
            let id = unsafe { link.add(LINK_OWNER).cast::<u32>().read_unaligned() };
            let mut lost = LOST_LINKS.lock().unwrap_or_else(|e| e.into_inner());
            if lost.len() >= 256 {
                lost.remove(0);
            }
            lost.push((id, link as usize));
        }
        return;
    }
    // SAFETY: the game's own arguments.
    unsafe { unlink(object, link) };
}

/// The game's own function: takes a link out of its owner's list, nothing when it is not there.
///
/// # Safety
/// `owner` is a live owner of the game; `link` is only compared.
unsafe fn unlink(owner: *mut u8, link: *mut u8) {
    // SAFETY: detour publishes the original trampoline before the guard runs; same arguments.
    let original: unsafe extern "system" fn(*mut u8, *mut u8) = unsafe { std::mem::transmute(LOST_LINK_ORIGINAL.load(Ordering::Acquire)) };
    unsafe { original(owner, link) };
}

// Cause of the freezes of 2026-12-19 (four out of four, each within two seconds of one lost link): the
// function at OWNER_END_RVA takes an owner down, and repeats "clear the first link of my list" until the
// list is empty. Clearing (LINK_CLEAR_RVA) does nothing for a link already cleared, and the guard above
// had cleared one without taking it out of the list: the loop never ended, and the game's watchdog
// stopped the game 30 s later. Now the links lost before are taken out first, and one that is still first
// in the list once cleared is taken out by the game's own function.
const OWNER_END_RVA: u32 = 0x029d_18b0;
/// push r15; push r14; push rsi; push rdi; push rbx; sub rsp,0x30; mov rsi,rcx.
const OWNER_END_START: [u8; 14] = [0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xCE];
const LINK_CLEAR_RVA: u32 = 0x0139_b230;
/// push r15; push r14; push r12; push rsi; push rdi; push rbx; sub rsp,0x38.
const LINK_CLEAR_START: [u8; 13] = [0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38];
/// The owner's id, in the owner and in a link.
const OWNER_ID: usize = 0x348;
const LINK_OWNER: usize = 8;
static OWNER_END_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static LINK_CLEAR_ORIGINAL: AtomicUsize = AtomicUsize::new(0);
/// Links cleared but still in their owner's list: the owner's id and the link.
static LOST_LINKS: std::sync::Mutex<Vec<(u32, usize)>> = std::sync::Mutex::new(Vec::new());
thread_local! {
    /// The owner this thread is taking down.
    static DYING_OWNER: Cell<*mut u8> = const { Cell::new(std::ptr::null_mut()) };
}

fn install_link_owner_guard(image: &LoadedImage) {
    // The clearing first: it changes nothing by itself while no owner is marked.
    for (rva, start, hook, original) in [
        (LINK_CLEAR_RVA, &LINK_CLEAR_START[..], link_clear_guard as *const () as usize, &LINK_CLEAR_ORIGINAL),
        (OWNER_END_RVA, &OWNER_END_START[..], owner_end_guard as *const () as usize, &OWNER_END_ORIGINAL),
    ] {
        let rva_text = format!("{rva:#x}");
        let Ok(entry) = image.code_address(rva) else {
            tracing::warn!(rva = %rva_text, "VIEngine natives: link owner guard unavailable: address outside the code");
            return;
        };
        // SAFETY: code_address checked the address; the build hash was checked in install().
        if unsafe { std::slice::from_raw_parts(entry as *const u8, start.len()) } != start {
            tracing::warn!(rva = %rva_text, "VIEngine natives: link owner guard unavailable: unexpected code");
            return;
        }
        let Some(bytes) = safe_prologue(entry) else {
            tracing::warn!(rva = %rva_text, "VIEngine natives: link owner guard unavailable: unsupported entry");
            return;
        };
        // SAFETY: the bytes were matched above; the title has not started; whole position-independent
        // instructions only; the hooks have the functions' signature.
        match unsafe { viengine_loader::detour(entry, &bytes, &[], hook, original) } {
            Ok(_) => tracing::info!(rva = %rva_text, "VIEngine natives: link owner guard installed"),
            Err(error) => {
                tracing::warn!(?error, rva = %rva_text, "VIEngine natives: link owner guard unavailable");
                return;
            }
        }
    }
}

unsafe extern "system" fn owner_end_guard(owner: *mut u8) {
    // SAFETY: the game hands an owner that is still whole.
    let id = unsafe { owner.add(OWNER_ID).cast::<u32>().read_unaligned() };
    let lost: Vec<usize> = {
        let mut all = LOST_LINKS.lock().unwrap_or_else(|e| e.into_inner());
        let mine = all.iter().filter(|l| l.0 == id).map(|l| l.1).collect();
        all.retain(|l| l.0 != id);
        mine
    };
    for &link in &lost {
        // SAFETY: the owner is whole; the link is only compared, never read.
        unsafe { unlink(owner, link as *mut u8) };
    }
    if !lost.is_empty() {
        tracing::info!(links = lost.len(), "VIEngine natives: lost links taken out of their owner's list (freeze avoided)");
    }
    let before = DYING_OWNER.replace(owner);
    // SAFETY: detour publishes the original trampoline before the guard runs; same argument.
    let original: unsafe extern "system" fn(*mut u8) = unsafe { std::mem::transmute(OWNER_END_ORIGINAL.load(Ordering::Acquire)) };
    unsafe { original(owner) };
    DYING_OWNER.set(before);
}

unsafe extern "system" fn link_clear_guard(link: *mut u8) {
    let owner = DYING_OWNER.get();
    // SAFETY: the game reads the same first field at once.
    if !owner.is_null() && unsafe { link.cast::<u32>().read_unaligned() } == 0 {
        // Cleared already: the game would return here, with the link still in the list.
        // SAFETY: the owner is being taken down on this thread, its list still there.
        unsafe { unlink(owner, link) };
        return;
    }
    // SAFETY: detour publishes the original trampoline before the guard runs; same argument.
    let original: unsafe extern "system" fn(*mut u8) = unsafe { std::mem::transmute(LINK_CLEAR_ORIGINAL.load(Ordering::Acquire)) };
    unsafe { original(link) };
}

#[cfg(test)]
mod link_tests {
    use super::*;

    // The game's functions in small: an owner whose list is a Rust one, kept aside by the test's thread.
    thread_local! { static LIST: std::cell::RefCell<Vec<usize>> = const { std::cell::RefCell::new(Vec::new()) }; }
    unsafe extern "system" fn game_unlink(_: *mut u8, link: *mut u8) {
        LIST.with_borrow_mut(|l| {
            if let Some(i) = l.iter().position(|&x| x == link as usize) {
                l.swap_remove(i);
            }
        });
    }
    /// The owner is not found any more by its id, as in the freezes.
    unsafe extern "system" fn game_clear(link: *mut u8) {
        let cells = link.cast::<u32>();
        unsafe {
            if *cells == 0 {
                return;
            }
            *cells = 0;
            lost_link_guard(std::ptr::null_mut(), link);
            *cells.add(2) = 0;
        }
    }
    unsafe extern "system" fn game_end(_: *mut u8) {
        for _ in 0..100 {
            let Some(first) = LIST.with_borrow(|l| l.first().copied()) else { return };
            unsafe { link_clear_guard(first as *mut u8) };
        }
        panic!("the list never empties: the freeze");
    }

    #[test]
    fn an_owner_s_end_always_empties_its_list() {
        LOST_LINK_ORIGINAL.store(game_unlink as *const () as usize, Ordering::Release);
        LINK_CLEAR_ORIGINAL.store(game_clear as *const () as usize, Ordering::Release);
        OWNER_END_ORIGINAL.store(game_end as *const () as usize, Ordering::Release);
        let mut owner = vec![0u32; 0x400 / 4];
        owner[OWNER_ID / 4] = 77;
        // Set, cleared before by someone else, and lost by the guard while its owner was not found.
        let mut links = [[5u32, 0, 77], [0, 0, 77], [6, 0, 77]];
        let at: Vec<usize> = links.iter_mut().map(|l| l.as_mut_ptr() as usize).collect();
        LIST.set(at.clone());
        unsafe { link_clear_guard(at[2] as *mut u8) };
        assert_eq!(LIST.with_borrow(Vec::len), 3, "lost: cleared, still listed");
        assert!(LOST_LINKS.lock().unwrap().contains(&(77, at[2])));
        unsafe { owner_end_guard(owner.as_mut_ptr().cast()) };
        assert!(LIST.with_borrow(Vec::is_empty));
        assert!(LOST_LINKS.lock().unwrap().iter().all(|l| l.0 != 77));
        assert!(DYING_OWNER.get().is_null());
    }
}

/// The argument cells of a native call (eight at most), from the context the VM gave it.
///
/// # Safety
/// `ctx` is the first argument of a native handler's call, or null.
pub(super) unsafe fn arguments(ctx: usize) -> Option<Vec<u64>> {
    let ctx = ctx as *const NativeContext;
    if ctx.is_null() || unsafe { (*ctx).argc } < 0 || unsafe { (*ctx).args }.is_null() {
        return None;
    }
    let count = (unsafe { (*ctx).argc } as usize).min(8);
    Some((0..count).map(|i| unsafe { (*ctx).args.add(i).read_unaligned() }).collect())
}

unsafe extern "system" fn crash_watch(ctx: *mut NativeContext) {
    // SAFETY: the VM supplies the context; at most eight argument cells are read, none written.
    if !ctx.is_null() && !unsafe { (*ctx).args }.is_null() && unsafe { (*ctx).argc } >= 0 {
        let count = (unsafe { (*ctx).argc } as usize).min(8);
        let args: Vec<u64> = (0..count).map(|i| unsafe { (*ctx).args.add(i).read_unaligned() }).collect();
        let now = Instant::now();
        let mut last = CRASH_LAST.lock().unwrap_or_else(|e| e.into_inner());
        if last.1.is_none_or(|t| now.duration_since(t).as_secs() >= 1) {
            (last.1, last.2) = (Some(now), 0);
        }
        if last.0 != args && last.2 < 5 {
            last.0.clone_from(&args);
            last.2 += 1;
            drop(last);
            let here = 0usize;
            let scripts = super::study::scripts_text(&super::study::scripts_on_stack(std::ptr::addr_of!(here) as usize));
            let cells = args.iter().map(|a| format!("{a:x}")).collect::<Vec<_>>().join(" ");
            tracing::info!(argc = unsafe { (*ctx).argc }, cells, scripts, "VIEngine natives: crash watch, the native is called");
        }
    }
    // SAFETY: detour publishes the original trampoline before the filter runs.
    let handler: NativeHandler = unsafe { std::mem::transmute(CRASH_ORIGINAL.load(Ordering::Acquire)) };
    unsafe { handler(ctx) };
}

/// Game code addresses (image offsets) seen in the crash log under a script's native call (both
/// players crashed there on 2026-12-18, also without the native study).
const CRASH_RVAS: [u32; 1] = [0x029C_C5A1];

/// Writes the native whose handler starts nearest below each [`CRASH_RVAS`] address, once at start:
/// the native a script was calling when the game crashed (the handler may call a helper, so the
/// two nearest are written).
fn name_crash_natives(bytes: &[u8], first: u32) {
    let mut handlers: Vec<(u32, u64)> = super::scan::scan_all(bytes)
        .into_iter()
        .filter_map(|h| u32::try_from(h.start).ok().and_then(|s| first.checked_add(s)).map(|rva| (rva, h.hash)))
        .collect();
    handlers.sort_unstable();
    for crash in CRASH_RVAS {
        let below = handlers.partition_point(|&(rva, _)| rva <= crash);
        for &(rva, hash) in handlers[..below].iter().rev().take(2) {
            tracing::info!(
                crash = %format!("{crash:#x}"),
                rva = %format!("{rva:#x}"),
                hash = %format!("{hash:016X}"),
                "VIEngine natives: the native nearest below a crash address"
            );
        }
    }
}

fn handler_hash_matches(image: &LoadedImage, rva: u32, hash: u64) -> bool {
    let Some(end_rva) = rva.checked_add(HASH_SCAN_BYTES as u32) else {
        return false;
    };
    if image.code_address(end_rva).is_err() {
        return false;
    }
    let Ok(start) = image.code_address(rva) else {
        return false;
    };
    // SAFETY: code_address checked both ends of this range in the mapped image.
    let bytes = unsafe { std::slice::from_raw_parts(start as *const u8, HASH_SCAN_BYTES) };
    let needle = hash.to_le_bytes();
    bytes.windows(needle.len()).any(|window| window == needle)
}

pub(super) fn safe_prologue(entry: usize) -> Option<Vec<u8>> {
    // SAFETY: entry is in the image's executable section, with the build hash verified.
    let bytes = unsafe { std::slice::from_raw_parts(entry as *const u8, 32) };
    let mut decoder = Decoder::with_ip(64, bytes, entry as u64, DecoderOptions::NONE);
    let mut length = 0usize;
    while length < 5 {
        let instruction = decoder.decode();
        if instruction.is_invalid()
            || instruction.len() == 0
            || instruction.flow_control() != FlowControl::Next
            || instruction.is_ip_rel_memory_operand()
        {
            return None;
        }
        length = length.checked_add(instruction.len())?;
        if length > 19 {
            return None;
        }
    }
    Some(bytes[..length].to_vec())
}

// Observe only script commands, never the writes that redraw remote vehicles.
// The callbacks use the same supported native context as PLAYER_PED_ID.
fn install_light_observers() {
    use super::replica::{N, handler_of};
    let observers: [(N, callhook::Before); 3] = [
        (N::Lights, observe_light::<0>),
        (N::Beam, observe_light::<1>),
        (N::Indicator, observe_light::<2>),
    ];
    for (native, before) in observers {
        let Some(entry) = handler_of(native) else { continue };
        let Some(bytes) = safe_prologue(entry) else {
            tracing::warn!(?native, "VIEngine vehicle signals: unsupported lighting entry");
            continue;
        };
        // SAFETY: the supported title is mapped but has not started yet. The
        // handler is unique and the copied instructions were checked above.
        if let Err(error) = unsafe { callhook::hook_entry(entry, &bytes, before) } {
            tracing::warn!(?native, ?error, "VIEngine vehicle signals: observer unavailable");
        }
    }
}

unsafe extern "C" fn observe_light<const KIND: usize>(regs: *mut Regs) {
    // SAFETY: hook_entry supplies the saved register frame. RCX holds the
    // NativeContext on this build. Ignore probes, other threads and replays.
    if regs.is_null() || SCRIPT_THREAD_ID.load(Ordering::Acquire) != unsafe { GetCurrentThreadId() }
        || CAPTURING.try_with(Cell::get).unwrap_or(true)
    {
        return;
    }
    let ctx = unsafe { (*regs).rcx as *const NativeContext };
    let count = if KIND == 2 { 4 } else { 3 };
    if ctx.is_null() || unsafe { (*ctx).argc } != count { return; }
    let args = unsafe { (*ctx).args };
    if args.is_null() { return; }
    // SAFETY: the argument count covers the two handle cells and the
    // command's one or two integer cells. No VM pointer is retained.
    let car = unsafe { args.cast::<[u64; 2]>().read_unaligned() };
    let value = unsafe { args.add(2).read_unaligned() } as u32;
    let enabled = if KIND == 2 { (unsafe { args.add(3).read_unaligned() }) as u32 } else { 0 };
    let native = match KIND {
        0 => super::replica::N::Lights,
        1 => super::replica::N::Beam,
        _ => super::replica::N::Indicator,
    };
    super::replica::observe_lights(car, native, value, enabled);
}

unsafe extern "C" fn player_ped_id_entered(_regs: *mut Regs) {
    let _ = std::panic::catch_unwind(capture_on_script_thread);
}

fn capture_on_script_thread() {
    // SAFETY: Windows returns the current OS thread identifier.
    let thread_id = unsafe { GetCurrentThreadId() };
    if thread_id == 0 {
        return;
    }
    let selected = SCRIPT_THREAD_ID.load(Ordering::Acquire);
    if selected == 0 {
        let _ =
            SCRIPT_THREAD_ID.compare_exchange(0, thread_id, Ordering::AcqRel, Ordering::Acquire);
    }
    if SCRIPT_THREAD_ID.load(Ordering::Acquire) != thread_id {
        return;
    }

    let already_capturing = CAPTURING.with(|active| active.replace(true));
    if already_capturing {
        return;
    }
    let _guard = CaptureGuard;

    let now = START.elapsed().as_millis() as u64;
    super::netdebug::game_frame(now);
    static LAST_SWITCHES_MS: AtomicU64 = AtomicU64::new(0);
    if now.saturating_sub(LAST_SWITCHES_MS.load(Ordering::Relaxed)) >= 100 {
        LAST_SWITCHES_MS.store(now, Ordering::Relaxed);
        super::features::apply_switches(now, |handler, arguments| {
            let _ = call_native(handler, arguments);
        });
    }
    // Several times a frame would say the same; less often would miss one.
    if now.saturating_sub(LAST_APPLIED_MS.load(Ordering::Relaxed)) >= APPLY_INTERVAL_MS
        && super::local_player_position().is_some()
    {
        LAST_APPLIED_MS.store(now, Ordering::Relaxed);
        super::features::apply(now, |handler, argument| {
            let _ = call_native(handler, &[argument]);
        });
    }
    if now.saturating_sub(LAST_COPIES_MS.load(Ordering::Relaxed)) >= COPIES_INTERVAL_MS {
        LAST_COPIES_MS.store(now, Ordering::Relaxed);
        if let Some(ped) = OWN_PED.get() {
            super::replica::watch_shots(ped);
        }
        super::native_entities::tick(Instant::now(), OWN_PED.get());
    }
    if OWN_PED.get().is_some() {
        super::calls::serve(Instant::now());
        super::replica::with_world(|game, world, me| super::rules::tick(game, world, me, Instant::now()));
    } else if viengine_hle::modules::vi_loading::in_world() {
        super::replica::with_world(|game, _, _| super::rules::hold_commands_now(game));
    }
    // The own position is read and published each game frame: what reads it on the host (the
    // minimap) moved in 50 ms steps before (user test 2026-12-18: "very slow, jerky minimap").
    let sample = local_player_position_from_natives();
    let position=sample.map(|s|s.0);
    if let Some(at) = position {
        super::minimap::note([at.x, at.y]);
    }
    let weapon = viengine_hle::vehicle::equipped_weapon_hash();
    let seat = viengine_hle::vehicle::seat();
    // Flight each game frame: in 50 ms steps it jerked (user test 2026-12-18).
    super::characters::flight_tick(sample, seat, Instant::now());
    let previous = LAST_CAPTURE_MS.load(Ordering::Relaxed);
    if previous != 0 && now.saturating_sub(previous) < CAPTURE_INTERVAL_MS {
        if position.is_some() {
            crate::multiplayer::publish_local_state(position, weapon, seat);
        }
        return;
    }
    LAST_CAPTURE_MS.store(now.max(1), Ordering::Release);

    super::characters::local::tick(sample,seat);
    super::characters::body::tick(sample, seat, Instant::now());
    if let Some((at, ped)) = sample {
        let ground = super::replica::ground_there(ped);
        super::arrival::tick(Some([at.x, at.y, at.z]), ped, ground, super::characters::body::changing(), Instant::now());
    } else {
        super::arrival::tick(None, [0; 2], false, false, Instant::now());
    }
    OWN_PED.set(sample.map(|s| s.1));
    *MONEY_PED.lock().unwrap_or_else(|e| e.into_inner()) = OWN_PED.get();
    super::replica::observe(sample.map(|s| s.1), Instant::now());
    crate::multiplayer::publish_local_state(position, weapon, seat);
    crate::multiplayer::network::queue_captured_local_player();
}

fn local_player_position_from_natives() -> Option<(viengine_hle::vehicle::PlayerPosition,[u64;2])> {
    let player_handler = PLAYER_PED_ID_HANDLER.load(Ordering::Acquire);
    let coords_handler = GET_ENTITY_COORDS_HANDLER.load(Ordering::Acquire);
    if player_handler == 0 || coords_handler == 0 {
        return None;
    }

    // The native returns the game's two-cell Entity handle.
    let player = call_native(player_handler, &[])?;
    let entity_type = player[0];
    let entity_id = player[1];
    if entity_type == 0 {
        return None;
    }

    // Entity is two cells, followed by the alive-only flag.
    let coords = call_native(coords_handler, &[entity_type, entity_id, 0])?;
    let x = f32::from_bits(coords[0] as u32);
    let y = f32::from_bits((coords[0] >> 32) as u32);
    let z = f32::from_bits(coords[1] as u32);
    (x.is_finite() && y.is_finite() && z.is_finite())
        .then_some((viengine_hle::vehicle::PlayerPosition { x, y, z },[entity_type,entity_id]))
}

fn call_native(handler: usize, args: &[u64]) -> Option<[u64; 8]> {
    if args.len() > 32 {
        return None;
    }

    let mut arguments = Aligned([0u64; 32]);
    arguments.0[..args.len()].copy_from_slice(args);
    let mut returns = Aligned([0u64; 8]);
    let mut context = NativeContext {
        args: arguments.0.as_mut_ptr(),
        ret: returns.0.as_mut_ptr(),
        argc: i32::try_from(args.len()).ok()?,
        padding: 0,
        opaque: [0; 28],
    };
    // SAFETY: the handler is from the build-checked profile, and callers only
    // reach this function from the selected game's script-native thread.
    let function: NativeHandler = unsafe { std::mem::transmute(handler) };
    unsafe { function(&mut context) };
    Some(returns.0)
}

// The script VM may dispatch the money handlers on a different thread.
// Keep the two cells together. Never change the actual balance or inventory.
static MONEY_PED: std::sync::Mutex<Option<[u64; 2]>> = std::sync::Mutex::new(None);
static READ_BALANCE: AtomicUsize = AtomicUsize::new(0);
static WRITE_BALANCE: AtomicUsize = AtomicUsize::new(0);

fn install_money_filters() {
    for (name, filter, original) in [
        ("GetPedMoney", read_money as NativeHandler, &READ_BALANCE),
        ("SetPedMoney", write_money as NativeHandler, &WRITE_BALANCE),
    ] {
        let Some(entry) = super::calls::handler(name) else {
            tracing::warn!(name, "VIMP money filter unavailable: no unique handler");
            continue;
        };
        let Some(bytes) = safe_prologue(entry) else {
            tracing::warn!(name, "VIMP money filter unavailable: unsupported entry");
            continue;
        };
        // SAFETY: build and unique handler checked before title startup, same
        // native ABI, whole position-independent instructions only.
        if let Err(error) = unsafe {
            viengine_loader::detour(entry, &bytes, &[], filter as usize, original)
        } {
            tracing::warn!(name, ?error, "VIMP money filter unavailable");
        }
    }
}

// Focus (the slow-motion aim) is the game's scripts slowing the time down. With the server's
// slow_motion rule off, the native that does it never goes below normal speed: the focus may
// start, nothing slows down, and the engine ends it (rules.rs).
static TIME_SCALE: AtomicUsize = AtomicUsize::new(0);

fn install_time_scale_filter() {
    let Some(entry) = super::replica::handler_of(super::replica::N::SetTimeScale) else {
        tracing::warn!("VIMP slow motion filter unavailable: no unique handler");
        return;
    };
    let Some(bytes) = safe_prologue(entry) else {
        tracing::warn!("VIMP slow motion filter unavailable: unsupported entry");
        return;
    };
    // SAFETY: build and unique handler checked before title startup, same native ABI, whole
    // position-independent instructions only.
    match unsafe { viengine_loader::detour(entry, &bytes, &[], time_scale as *const () as usize, &TIME_SCALE) } {
        Ok(_) => tracing::info!("VIMP slow motion filter installed"),
        Err(error) => tracing::warn!(?error, "VIMP slow motion filter unavailable"),
    }
}

unsafe extern "system" fn time_scale(ctx: *mut NativeContext) {
    if super::rules::allowed("slow_motion") == Some(false) && !ctx.is_null() {
        // SAFETY: the VM supplies the context; one float argument, in the low half of its cell.
        if unsafe { (*ctx).argc } == 1 && !unsafe { (*ctx).args }.is_null() {
            let arg = unsafe { (*ctx).args };
            let scale = f32::from_bits(unsafe { arg.read_unaligned() } as u32);
            if scale.is_nan() || scale < 1.0 {
                unsafe { arg.write_unaligned(u64::from(1.0f32.to_bits())) };
            }
        }
    }
    // SAFETY: detour publishes the original trampoline before the filter runs.
    let handler: NativeHandler = unsafe { std::mem::transmute(TIME_SCALE.load(Ordering::Acquire)) };
    unsafe { handler(ctx) };
}

// The game's parts a server rule turns off, stopped at the native that starts them (user, 2026-12-18:
// "block the native", never a key). Found with the native study (VI_NATIVE_STUDY=1): the first native
// the game called, once, when the part opened. While the rule is off the native does nothing and
// returns 0. Its rule allowed, the game's own handler runs unchanged.
const BLOCKS: [(u64, &'static str); 39] = [
    (0xB495_7DE3_3325_19CD, "pedestrians"), // TASK_USE_SCENARIO_POINT (void)
    // The set that stopped the WAiNKit, the companion and the focus in the user's test of 2026-12-18 (11:56,
    // 12:11, given then by an environment variable). Built in: the server's rule alone says no, nothing to
    // set on the player's PC (user 14:36: "the server must tell the player's engine no").
    (0x1C97_BB4B_5767_1734, "phone"), // the phone's first native (10:33)
    (0xFB43_FED3_F2BB_8213, "phone"), // the WAiNKit opens (10:37)
    (0x29CB_6E04_F1C0_B50D, "phone"), // WAiNKit, deep in the main script (12:11)
    (0xB349_B422_3936_5CDF, "phone"),
    (0x84E2_FFF3_873A_9475, "phone"),
    (0x199A_58B6_202B_1C44, "phone"),
    (0x651F_95D8_1107_C58A, "phone"),
    (0xEB31_C3C7_A18D_FDD6, "phone"),
    (0xEB1A_870A_7237_E037, "phone"),
    (0xBDEA_986F_F1E8_C879, "phone"),
    (0x9C29_E204_1DC3_644D, "phone"),
    (0x99AD_1AF8_5893_C271, "companion"), // the companion is called (10:34)
    (0x4750_A74C_6472_A2B3, "companion"), // the meet-up menu (11:56)
    (0x1232_269F_0A20_39BD, "companion"),
    (0x00E2_81C3_F672_57A4, "companion"),
    (0x6377_BDA0_9140_EF83, "companion"),
    (0x0F85_5950_1E73_048A, "companion"),
    (0xD809_B4AB_263B_9F59, "companion"),
    (0xCE11_2549_2239_B0A1, "companion"),
    (0x05FF_605F_3F80_37EC, "companion"),
    (0x5C23_C2F2_A366_875D, "slow_motion"), // focus starts (11:28, 12:12)
    (0xC690_FFD5_2BAA_B827, "slow_motion"),
    (0xDF7A_164C_C726_2AF0, "slow_motion"),
    (0x39D4_C7A1_A4BE_6172, "slow_motion"),
    (0xCFD4_D778_F92C_407C, "slow_motion"),
    (0x9969_DAA0_EF7B_46F3, "slow_motion"),
    // _SUBMIT_LOCATION_REQUEST (place hash) -> yes/no, read in its handler: the game's map and its vehicle
    // screen (L1 / R1) choose one of the game's own places with it, missions included (user test 20:49, 20:55).
    (0xC348_5200_EFB3_AAFE, "game_map"),
    // The prompts the game's scripts put in the world (shops, cash machines: user test 2026-12-18 21:08), each
    // read in its handler: just pressed, pressed, hold completed (prompt) -> yes/no, and [`PROMPT_SHOWN`].
    (0xE2C0_533A_D878_339E, "interactions"),
    (0xFF79_9680_DE19_F1DC, "interactions"),
    (0xBF10_F9E8_1F09_A0F9, "interactions"),
    (PROMPT_SHOWN[0], "interactions"),
    (PROMPT_SHOWN[1], "interactions"),
    // CAN_START_ITEM_INTERACTION -> yes/no, asked for each line of a soda machine's list (user test 2026-12-18
    // 21:17): should that list still open, nothing in it can be bought, and "back" still leaves it.
    (0x09D9_3418_D2E6_43B2, "interactions"),
    // _SET_ENTITY_INTERACTION_ENABLED: a pump, a machine, a till never turned on (user test 2026-12-19 04:07).
    (TOLD_NO[2].0, "interactions"),
    // _REGISTER_ENTITY_INTERACTION (the till, 04:14, a shop's jukebox, 04:20) and _REGISTER_STANDALONE_INTERACTION -> a number, 0 when the game
    // cannot (read in their handlers; its scripts carry 0 around, seen in the log).
    (0x4324_8C36_1426_8FBD, "interactions"),
    // The second is also asked for as a hideout's menu opens (its places, its vehicles; user test 2026-12-19 04:18).
    (0x8035_4D9F_D1E3_C19F, "interactions"),
    (CONVERSATION, "voices"),
    // The siren of a car the game's main script drives near the player (supposed: on at 04:19:33, off at 04:20:07,
    // user test 2026-12-19 04:19:30). Read in its handler: nothing returned.
    (TOLD_NO[3].0, "police"),
    // Photo, render target and outfit queries are unrelated to menu activation.
    // Not here any more: 0xE903678CC2989C3D (character_switch). The game calls it on opening its pause too;
    // stopped, the pause and VIMP's own menu broke (user test 2026-12-18 12:03). The characters' wheel is now
    // the game's command `input_character_wheel`, disabled (rules.rs).
    // Not here: 0xEA1B663679B66ED1 (the game's map opens). Stopped, the game's script read a null
    // from it and the game crashed (user test, 10:52); the map's movie is taken off the draw list
    // instead (game_parts.rs, rule game_map). Natives whose result the script uses as an address
    // must never be stopped this way: only natives that return nothing or a yes/no.
];
/// _UI_PROMPT_SET_ENABLED and _UI_PROMPT_SET_VISIBLE (prompt, bool): not skipped but told "no", so a prompt
/// shown before the rule came goes as well.
const PROMPT_SHOWN: [u64; 2] = [0xC59C_F2DE_75F0_4B2F, 0x021F_8A11_8EDE_A533];
/// Natives that turn something on or off, and which of their arguments says so: told "off" while their rule is.
const TOLD_NO: [(u64, usize); 4] = [(PROMPT_SHOWN[0], 1), (PROMPT_SHOWN[1], 1), (0x7B6D_151A_C33A_A2EA, 3), (0x1B91_07B9_A2DD_FF65, 2)];
/// _PLAY_SCRIPTED_CONVERSATION (conversation) -> a state: the street scenes' voices, still heard once their
/// characters were gone (user test 2026-12-19 04:11). Stopped, it answers what the game does for one it does not have.
const CONVERSATION: u64 = 0x8B83_97A4_EF56_FD70;
const NO_CONVERSATION: u64 = 5;
const SLOTS: usize = BLOCKS.len();
const BLOCKERS: [NativeHandler; SLOTS] = [blocked::<0>, blocked::<1>, blocked::<2>, blocked::<3>, blocked::<4>, blocked::<5>, blocked::<6>, blocked::<7>, blocked::<8>, blocked::<9>, blocked::<10>, blocked::<11>, blocked::<12>, blocked::<13>, blocked::<14>, blocked::<15>, blocked::<16>, blocked::<17>, blocked::<18>, blocked::<19>, blocked::<20>, blocked::<21>, blocked::<22>, blocked::<23>, blocked::<24>, blocked::<25>, blocked::<26>, blocked::<27>, blocked::<28>, blocked::<29>, blocked::<30>, blocked::<31>, blocked::<32>, blocked::<33>, blocked::<34>, blocked::<35>, blocked::<36>, blocked::<37>, blocked::<38>];
/// The native and rule of each slot, set before the title starts.
static BLOCK_TABLE: std::sync::OnceLock<Vec<(u64, &'static str)>> = std::sync::OnceLock::new();
static BLOCK_ORIGINAL: [AtomicUsize; SLOTS] = [const { AtomicUsize::new(0) }; SLOTS];
/// How many stops of each native were written in the log (the first few, with the calling scripts).
static BLOCK_TOLD: [AtomicU32; SLOTS] = [const { AtomicU32::new(0) }; SLOTS];
const BLOCK_TELL: u32 = 4;

// IS_CONTROL_JUST_PRESSED(pad, command): a command a server rule turns off reads "not pressed". Disabling the
// command each frame was not enough, the phone and the WAiNKit still opened (user test 2026-12-18 12:39): the game
// reads the key before the disable of that frame. Only these commands of the game; the keys themselves, and a
// server's own key mappings, are untouched.
const IS_CONTROL_JUST_PRESSED: u64 = 0xE224_B6D0_A7FB_E8EF;
const IS_CONTROL_PRESSED: u64 = 0x6A8D_A5B5_0C5D_E432;
const IS_CONTROL_JUST_RELEASED: u64 = 0x62C7_BE19_AF06_BFDA;
// The game's main script (0x5b5eeffe) still opened the phone with these three filtered (user test 2026-12-18
// 14:48): it reads the command through another query. Every query of a command answers "not pressed".
const IS_CONTROL_RELEASED: u64 = 0x0C77_8822_9B71_1C18;
const GET_CONTROL_NORMAL: u64 = 0xACD8_4A9C_13C3_6472;
const GET_CONTROL_UNBOUND_NORMAL: u64 = 0x13AD_F63A_A47B_2F63;
const GET_CONTROL_VALUE: u64 = 0x9792_D3D8_26A1_8617;
// How long ago a command was pressed: none of the queries above ever said "pressed" to the game's scripts
// (user test 2026-12-18 15:35, no command logged pressed), so the main script times the phone's tap (phone)
// and hold (WAiNKit) with this one. A command turned off answers "pressed very long ago".
const GET_CONTROL_HOW_LONG_AGO: u64 = 0x6D51_2745_282D_D0AA;
static CONTROL_ORIGINAL: [AtomicUsize; 8] = [const { AtomicUsize::new(0) }; 8];
static CONTROL_TOLD: AtomicBool = AtomicBool::new(false);

fn install_control_filter(code: &[u8], start: usize) {
    let hits = super::scan::scan(code, &[IS_CONTROL_JUST_PRESSED, IS_CONTROL_PRESSED, IS_CONTROL_JUST_RELEASED,
        IS_CONTROL_RELEASED, GET_CONTROL_NORMAL, GET_CONTROL_UNBOUND_NORMAL, GET_CONTROL_VALUE, GET_CONTROL_HOW_LONG_AGO]);
    install_query::<0>(&hits, start, IS_CONTROL_JUST_PRESSED);
    install_query::<1>(&hits, start, IS_CONTROL_PRESSED);
    install_query::<2>(&hits, start, IS_CONTROL_JUST_RELEASED);
    install_query::<3>(&hits, start, IS_CONTROL_RELEASED);
    install_query::<4>(&hits, start, GET_CONTROL_NORMAL);
    install_query::<5>(&hits, start, GET_CONTROL_UNBOUND_NORMAL);
    install_query::<6>(&hits, start, GET_CONTROL_VALUE);
    install_query::<7>(&hits, start, GET_CONTROL_HOW_LONG_AGO);
}

fn install_query<const I: usize>(hits: &[super::scan::Hit], start: usize, hash: u64) {
    let mut found = hits.iter().filter(|h| h.hash == hash);
    let (Some(hit), None) = (found.next(), found.next()) else {
        tracing::warn!("VIMP control filter unavailable: no unique handler");
        return;
    };
    let entry = start + hit.start;
    let Some(bytes) = safe_prologue(entry) else {
        tracing::warn!("VIMP control filter unavailable: unsupported entry");
        return;
    };
    // SAFETY: a unique handler of this build, found before title startup; same native ABI, whole
    // position-independent instructions only.
    match unsafe { viengine_loader::detour(entry, &bytes, &[], control_filter::<I> as *const () as usize, &CONTROL_ORIGINAL[I]) } {
        Ok(_) => tracing::info!(query = I, "VIMP control filter installed"),
        Err(error) => tracing::warn!(?error, "VIMP control filter unavailable"),
    }
}

unsafe extern "system" fn control_filter<const I: usize>(ctx: *mut NativeContext) {
    // Each query must forward to its own original handler.
    // IS_CONTROL_RELEASED says yes for a command not pressed; the others 0.
    let idle = match I {
        3 => 1,
        7 => 0x7FFF_FFFF,
        _ => 0,
    };
    unsafe { dispatch_control_as(ctx, I != 0, idle, CONTROL_ORIGINAL[I].load(Ordering::Acquire)) }
}

#[cfg(test)]
unsafe fn dispatch_control(ctx: *mut NativeContext, held: bool, original: usize) {
    unsafe { dispatch_control_as(ctx, held, 0, original) }
}

unsafe fn dispatch_control_as(ctx: *mut NativeContext, held: bool, idle: u64, original: usize) {
    // SAFETY: the VM supplies the context; two cells (the pad, the command's hash) on this build.
    if !ctx.is_null() && unsafe { (*ctx).argc } >= 2 && !unsafe { (*ctx).args }.is_null() {
        let control = unsafe { (*ctx).args.add(1).read_unaligned() } as u32;
        // WAiNKit can poll the held phone command after the initial press.
        if (!held || super::rules::held_menu_command(control)) && super::rules::control_off(control) {
            let result = unsafe { (*ctx).ret };
            if !result.is_null() {
                unsafe { result.write_unaligned(idle) };
            }
            if !CONTROL_TOLD.swap(true, Ordering::Relaxed) {
                tracing::info!(control = format_args!("{control:08X}"), "VIMP: a command the server turned off was pressed; read as not pressed");
            }
            return;
        }
    }
    // SAFETY: detour publishes the original trampoline before the filter runs.
    let handler: NativeHandler = unsafe { std::mem::transmute(original) };
    unsafe { handler(ctx) };
    // Each command seen pressed for the first time, with the scripts that asked: tells which command
    // opens a part the rules must stop (the phone still opened with its known commands off, user test
    // 2026-12-18 15:23). Only for "just pressed", once per command.
    if !held && !ctx.is_null() && unsafe { (*ctx).argc } >= 2 && !unsafe { (*ctx).args }.is_null() {
        let result = unsafe { (*ctx).ret };
        if !result.is_null() && unsafe { (result as *const u32).read_unaligned() } != 0 {
            let control = unsafe { (*ctx).args.add(1).read_unaligned() } as u32;
            let mut seen = PRESSED_SEEN.lock().unwrap_or_else(|e| e.into_inner());
            if seen.len() < 256 && !seen.contains(&control) {
                seen.push(control);
                drop(seen);
                let here = 0usize;
                let scripts = super::study::scripts_text(&super::study::scripts_on_stack(std::ptr::addr_of!(here) as usize));
                tracing::info!(control = format_args!("{control:08X}"), scripts, "VIMP: a game command pressed for the first time");
            }
        }
    }
}
static PRESSED_SEEN: std::sync::Mutex<Vec<u32>> = std::sync::Mutex::new(Vec::new());

fn install_native_blocks(code: &[u8], start: usize) {
    let table = BLOCK_TABLE.get_or_init(|| BLOCKS.to_vec());
    let hashes: Vec<u64> = table.iter().map(|b| b.0).collect();
    let hits = super::scan::scan(code, &hashes);
    for (i, &(hash, rule)) in table.iter().enumerate() {
        let mut found = hits.iter().filter(|h| h.hash == hash);
        let (Some(hit), None) = (found.next(), found.next()) else {
            tracing::warn!(rule, hash = %format!("{hash:016X}"), "VIMP native block unavailable: no unique handler");
            continue;
        };
        let entry = start + hit.start;
        let Some(bytes) = safe_prologue(entry) else {
            tracing::warn!(rule, hash = %format!("{hash:016X}"), "VIMP native block unavailable: unsupported entry");
            continue;
        };
        // SAFETY: a unique handler of this build, found before title startup; same native ABI, whole
        // position-independent instructions only.
        match unsafe { viengine_loader::detour(entry, &bytes, &[], BLOCKERS[i] as usize, &BLOCK_ORIGINAL[i]) } {
            Ok(_) => tracing::info!(rule, hash = %format!("{hash:016X}"), "VIMP: a game native is stopped while its rule is off"),
            Err(error) => tracing::warn!(rule, ?error, "VIMP native block unavailable"),
        }
    }
}

unsafe extern "system" fn blocked<const I: usize>(ctx: *mut NativeContext) {
    // Installed only after its slot was set.
    let (hash, rule) = BLOCK_TABLE.get().and_then(|t| t.get(I).copied()).unwrap_or((0, ""));
    // The scenario task: with the pedestrians off, or the street scenes (not the story's own, in co-op).
    let off = if rule == "pedestrians" {
        super::features::server_cleared().0 || (super::features::scenes_cleared().0 && !super::rules::coop())
    } else if rule == "police" {
        super::features::police_off() && !super::rules::coop()
    } else if rule == "voices" {
        super::features::scenes_cleared().0 && !super::rules::coop()
    } else if matches!(rule, "interactions" | "game_map") && !viengine_hle::modules::vi_loading::in_world() {
        false // the game's own loading is left alone: it may need an answer
    } else { super::rules::allowed(rule) == Some(false) };
    let told = TOLD_NO.iter().find(|t| t.0 == hash).map(|t| t.1);
    if off && let Some(which) = told {
        if !ctx.is_null() && unsafe { (*ctx).argc } as usize > which && !unsafe { (*ctx).args }.is_null() {
            // SAFETY: the VM supplies the context and its argument cells, more than `which`; the call goes on below.
            unsafe { (*ctx).args.add(which).write_unaligned(0) };
        }
    } else if off && !ctx.is_null() {
        if rule == "pedestrians" { return; }
        // SAFETY: the VM supplies the context; a null result cell is left alone.
        let result = unsafe { (*ctx).ret };
        if !result.is_null() {
            unsafe { result.write_unaligned(if hash == CONVERSATION { NO_CONVERSATION } else { 0 }) };
        }
        if BLOCK_TOLD[I].fetch_add(1, Ordering::Relaxed) < BLOCK_TELL {
            // The scripts on this call's stack: the one asking for the part is among them, to stop it
            // at its source when stopping this native is not enough (user test 2026-12-18 11:24: the
            // phone still opened).
            let here = 0usize;
            let scripts = super::study::scripts_text(&super::study::scripts_on_stack(std::ptr::addr_of!(here) as usize));
            tracing::info!(rule, hash = %format!("{hash:016X}"), scripts, "VIMP: the game asked for a part the server turned off; stopped at its native");
        }
        return;
    }
    // SAFETY: detour publishes the original trampoline before the filter runs.
    let handler: NativeHandler = unsafe { std::mem::transmute(BLOCK_ORIGINAL[I].load(Ordering::Acquire)) };
    unsafe { handler(ctx) };
}

unsafe extern "system" fn read_money(ctx: *mut NativeContext) {
    // SAFETY: installed only on the matching native.
    unsafe { dispatch_money(ctx, true, READ_BALANCE.load(Ordering::Acquire)) }
}

unsafe extern "system" fn write_money(ctx: *mut NativeContext) {
    // SAFETY: installed only on the matching native.
    unsafe { dispatch_money(ctx, false, WRITE_BALANCE.load(Ordering::Acquire)) }
}

unsafe fn dispatch_money(ctx: *mut NativeContext, read: bool, original: usize) {
    if super::rules::allowed("money") == Some(false) && !ctx.is_null() {
        // SAFETY: the VM supplies the native context. Ignore registration
        // probes (negative count) and unexpected signatures.
        let expected = if read { 2 } else { 3 };
        if unsafe { (*ctx).argc } == expected && !unsafe { (*ctx).args }.is_null() {
            let args = unsafe { (*ctx).args };
            // SAFETY: both known signatures start with a two-cell handle.
            let ped = unsafe { args.cast::<[u64; 2]>().read_unaligned() };
            if ped[0] != 0 && *MONEY_PED.lock().unwrap_or_else(|e| e.into_inner()) == Some(ped) {
                if read {
                    // SAFETY: the getter returns one integer in its result cell.
                    let result = unsafe { (*ctx).ret };
                    if !result.is_null() {
                        unsafe { result.write_unaligned(0) };
                    }
                }
                return;
            }
        }
    }
    // SAFETY: detour publishes the original trampoline before the filter runs.
    let handler: NativeHandler = unsafe { std::mem::transmute(original) };
    unsafe { handler(ctx) };
}

#[test]
fn money_filter_only_masks_the_current_player_during_the_rule() {
    use super::{replica::tests::alone, rules};
    let _guard = alone();
    unsafe extern "system" fn original(ctx: *mut NativeContext) {
        // SAFETY: the test supplies a valid result cell.
        unsafe { *(*ctx).ret = 77 };
    }
    let test = |ped: [u64; 2], count, read| {
        let mut result = 55;
        let mut args = [ped[0], ped[1], 500];
        let mut ctx = NativeContext {
            args: args.as_mut_ptr(), ret: &mut result, argc: count, padding: 0, opaque: [0; 28],
        };
        // SAFETY: same ABI, valid arguments and output for this call.
        unsafe { dispatch_money(&mut ctx, read, original as *const () as usize) };
        assert_eq!(args[2], 500);
        result
    };
    let me = [1, 42];
    rules::session_ended();
    *MONEY_PED.lock().unwrap() = Some(me);
    assert_eq!(test(me, 2, true), 77);
    rules::receive(&["RULES", "0"]);
    assert_eq!(test(me, 2, true), 0);
    assert_eq!(test(me, 3, false), 55);
    assert_eq!(test([1, 43], 3, false), 77);
    assert_eq!(test([2, 42], 2, true), 77);
    assert_eq!(test(me, -1, false), 77);
    assert_eq!(test(me, 2, false), 77);
    rules::receive(&["RULES", "32"]);
    assert_eq!(test(me, 3, false), 77);
    rules::receive(&["RULES", "0"]);
    rules::session_ended();
    assert_eq!(test(me, 2, true), 77);
    *MONEY_PED.lock().unwrap() = None;
}

#[test]
#[ignore = "requires local title file (VI_TEST_TITLE)"]
fn money_handlers_have_unique_supported_entries() {
    let file = std::fs::read(std::env::var_os("VI_TEST_TITLE").unwrap()).unwrap();
    let hits = super::scan::scan(&file, &super::features::wanted_hashes());
    for (name, hash) in [("GetPedMoney", 0x45784518C096EBA4), ("SetPedMoney", 0x797B3E4A563769F1)] {
        let entries: Vec<_> = hits.iter().filter(|h| h.hash == hash).collect();
        assert_eq!(entries.len(), 1, "{name}");
        let bytes = &file[entries[0].start..][..32];
        assert!(safe_prologue(bytes.as_ptr() as usize).is_some(), "{name}");
    }
}

#[test]
#[ignore = "requires local title file (VI_TEST_TITLE)"]
fn lighting_entries_are_unique_and_supported() {
    let file = std::fs::read(std::env::var_os("VI_TEST_TITLE").unwrap()).unwrap();
    let hits = super::scan::scan(&file, &super::features::wanted_hashes());
    for hash in [0x6AD351829D60F5F1, 0x9408EC238C9C66B2, 0x1561A233A564614A] {
        let found: Vec<_> = hits.iter().filter(|h| h.hash == hash).collect();
        assert_eq!(found.len(), 1, "{hash:x}");
        let bytes = &file[found[0].start..][..32];
        assert!(safe_prologue(bytes.as_ptr() as usize).is_some(), "{hash:x}");
    }
}

#[test]
#[ignore = "requires local title file (VI_TEST_TITLE)"]
fn weather_spin_entries() {
    let file = std::fs::read(std::env::var_os("VI_TEST_TITLE").unwrap()).unwrap();
    let hits = super::scan::scan(&file, &super::features::wanted_hashes());
    for hash in [0xA0A8_2DD5_D52B_BF6E, 0xA117_AF47_CF2C_2E11, 0x45C3_1B9F_8782_A497,
                 0x3ECF_DDB4_6CE4_A0B3, 0xFBEE_AF5B_0048_18B1, 0xD97C_F029_E6C2_03FA,
                 0x23FB_5660_2FF3_D27D, 0x9749_C5EA_51F1_FB46, 0x6C02_4422_F1CA_C1EA] {
        assert_eq!(hits.iter().filter(|h| h.hash == hash).count(), 1, "{hash:x}");
    }
}

#[test]
fn phone_hold_respects_server_rule_and_leaves_other_holds_alone() {
    use super::{replica::tests::alone, rules};
    let _guard = alone();
    unsafe extern "system" fn original(ctx: *mut NativeContext) {
        unsafe { *(*ctx).ret = 1 };
    }
    let test = |command: u32, held, argc| {
        let mut result = 9;
        let mut args = [0, u64::from(command), 1];
        let mut ctx = NativeContext {
            args: args.as_mut_ptr(), ret: &mut result, argc, padding: 0, opaque: [0; 28],
        };
        unsafe { dispatch_control(&mut ctx, held, original as *const () as usize) };
        result
    };
    rules::session_ended();
    assert_eq!(test(rules::INPUT_PHONE, true, 2), 1);
    rules::receive(&["RULES", "0"]);
    for held in [false, true] {
        assert_eq!(test(rules::INPUT_PHONE, held, 2), 0);
        assert_eq!(test(rules::INPUT_PHONE, held, 3), 0);
        assert_eq!(test(0x094A_0D55, held, 3), 0);
    }
    assert_eq!(test(rules::INPUT_PHONE, true, 1), 1);
    assert_eq!(test(0x972F_8D1E, true, 2), 1);
    assert_eq!(test(0xE31C_6A41, true, 2), 0);
    rules::receive(&["RULES", "128"]);
    assert_eq!(test(rules::INPUT_PHONE, true, 2), 1);
    rules::session_ended();
}

#[test]
#[ignore = "requires local title file (VI_TEST_TITLE)"]
fn phone_queries_have_unique_supported_entries() {
    let file = std::fs::read(std::env::var_os("VI_TEST_TITLE").unwrap()).unwrap();
    let queries = [IS_CONTROL_JUST_PRESSED, IS_CONTROL_PRESSED, IS_CONTROL_JUST_RELEASED, 0xB495_7DE3_3325_19CD];
    let hits = super::scan::scan(&file, &queries);
    for hash in queries {
        let entries: Vec<_> = hits.iter().filter(|h| h.hash == hash).collect();
        assert_eq!(entries.len(), 1, "{hash:x}");
        let bytes = &file[entries[0].start..][..32];
        assert!(safe_prologue(bytes.as_ptr() as usize).is_some(), "{hash:x}");
    }
}
