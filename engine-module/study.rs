//! Native study (diagnostic, `VI_NATIVE_STUDY=1` only): every native handler of the game counts its
//! calls. The natives called in the first minute of a session are the game's everyday ones; after
//! that, each native called for the first time is written once in VIMP.log with the time. Opening
//! the phone, calling the companion or the focus then shows which natives they use, so a server
//! rule can stop them in the engine. One not called for [`QUIET`] is written again when it comes back, with
//! its arguments: opening, closing and a second cash machine all show (user, 2026-12-19). (User, 2026-12-18: everything must be stopped at the native).
//!
//! Off by default: hooking every handler costs time on each call.

use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, AtomicU8, AtomicU32, AtomicUsize, Ordering};
use std::time::{Duration, Instant};

use viengine_loader::callhook::{self, Before, Regs};

/// Most handlers hooked (each needs its own counting routine).
const MOST: usize = 8192;
const BASELINE: Duration = Duration::from_secs(60);
/// A native not called for this long is news again at its next call.
const QUIET: Duration = Duration::from_secs(12);

static COUNTS: [AtomicU32; MOST] = [const { AtomicU32::new(0) }; MOST];
static HASHES: Mutex<Vec<u64>> = Mutex::new(Vec::new());
static ON: AtomicBool = AtomicBool::new(false);
/// The code range the handlers were found in (start address, length).
static RANGE: [AtomicUsize; 2] = [const { AtomicUsize::new(0) }; 2];

/// After the baseline: each native's first call also notes the script threads found in the call's
/// stack (the script calling it runs on one of them), written in the log by `tick`.
static ARMED: AtomicBool = AtomicBool::new(false);
/// Natives already known (called once before): their calls note nothing.
static KNOWN: [AtomicBool; MOST] = [const { AtomicBool::new(false) }; MOST];
/// Natives whose arguments are not known yet and are needed: the first calls the game makes of each are
/// written with their arguments (lips moving with the voice, falls, police patrols).
const WANTED: [(u64, &str); 8] = [
    (0x5363_FF12_1E19_A357, "PLAY_FACIAL_ANIM"),
    (0x5979_1CA1_1BEA_E9E6, "_SET_PLAYER_FACIAL_MOOD"),
    (0x192B_8E72_3343_1AB2, "_PED_APPLY_SPEECH_GESTURES"),
    (0xD72B_DB9D_71FB_0122, "PLAY_PED_AMBIENT_SPEECH_NATIVE"),
    (0x54B6_2956_7F80_CD9A, "_REQUEST_RAGDOLL_FOR_PED"),
    (0x5B81_B076_8A34_0DF4, "_CREATE_LAW_DISPATCH_RESPONSE_FOR_COORDS"),
    (0x7042_B9CC_AD69_C9EC, "SET_DISPATCH_COPS_FOR_PLAYER"),
    (0xD7E5_7470_B7F6_F964, "_SET_MISSION_DISPATCH_ENABLED"),
];
/// The place in [`WANTED`] plus one of each hooked handler; 0 for the others.
static WANTED_AT: [AtomicU8; MOST] = [const { AtomicU8::new(0) }; MOST];
static WANTED_SEEN: [AtomicU32; WANTED.len()] = [const { AtomicU32::new(0) }; WANTED.len()];
const WANTED_MOST: u32 = 12;
static WANTED_CALLS: Mutex<Vec<(usize, String, String)>> = Mutex::new(Vec::new());

#[cold]
fn note_arguments(w: usize, regs: *mut Regs) {
    if regs.is_null() || WANTED_SEEN[w].load(Ordering::Relaxed) >= WANTED_MOST {
        return;
    }
    // SAFETY: the hook supplies the saved registers; RCX holds the native's context on this build.
    let Some(args) = (unsafe { super::native::arguments((*regs).rcx as usize) }) else { return };
    let Ok(mut calls) = WANTED_CALLS.try_lock() else { return };
    WANTED_SEEN[w].fetch_add(1, Ordering::Relaxed);
    calls.push((w, cells_text(&args), scripts_text(&scripts_on_stack(regs as usize))));
}

/// Arguments as the log writes them, with the text of those that point to one.
fn cells_text(args: &[u64]) -> String {
    args.iter().map(|&a| text_at(a as usize).map_or_else(|| format!("{a:x}"), |t| format!("{a:x}={t:?}"))).collect::<Vec<_>>().join(" ")
}

/// The short plain text an argument points to, when it is one.
fn text_at(at: usize) -> Option<String> {
    if !(0x1_0000..0x7FFF_FFFF_0000).contains(&at) {
        return None;
    }
    let len = readable_end(at).checked_sub(at)?.min(64);
    // SAFETY: `at..at + len` is committed and readable (VirtualQuery).
    let bytes = unsafe { std::slice::from_raw_parts(at as *const u8, len) };
    let end = bytes.iter().position(|&b| b == 0)?;
    (end >= 3 && bytes[..end].iter().all(|b| (0x20..0x7F).contains(b))).then(|| String::from_utf8_lossy(&bytes[..end]).into_owned())
}

/// Handler, arguments, scripts on the stack of a call to write.
static CALLERS: Mutex<Vec<(usize, String, Vec<(u32, u16)>)>> = Mutex::new(Vec::new());
/// Bytes of the stack read above the saved registers (the script machine's frames are there).
const STACK_READ: usize = 4096;
/// The bytes of a thread an address in the stack may point into.
const THREAD_SIZE: usize = 0x400;

unsafe extern "C" fn seen<const I: usize>(regs: *mut Regs) {
    let wanted = WANTED_AT[I].load(Ordering::Relaxed);
    if wanted != 0 {
        note_arguments(usize::from(wanted) - 1, regs);
    }
    if COUNTS[I].fetch_add(1, Ordering::Relaxed) == 0 && ARMED.load(Ordering::Relaxed) && !KNOWN[I].load(Ordering::Relaxed) {
        note_callers(I, regs);
    }
}

/// The counting routine of handler `i` (`i < MOST`): `seen::<i>`, one per handler, because the
/// thunk passes only the saved registers. The table is built once, on the first [`install`].
fn routine(i: usize) -> Before {
    static TABLE: std::sync::OnceLock<Vec<Before>> = std::sync::OnceLock::new();
    TABLE.get_or_init(|| {
        let mut t: Vec<Before> = Vec::with_capacity(MOST);
        macro_rules! r1 { ($b:expr) => { t.push(seen::<{ $b }> as Before); }; }
        macro_rules! r2 { ($b:expr) => { r1!($b); r1!($b + 1); }; }
        macro_rules! r4 { ($b:expr) => { r2!($b); r2!($b + 2); }; }
        macro_rules! r8 { ($b:expr) => { r4!($b); r4!($b + 4); }; }
        macro_rules! r16 { ($b:expr) => { r8!($b); r8!($b + 8); }; }
        macro_rules! r32 { ($b:expr) => { r16!($b); r16!($b + 16); }; }
        macro_rules! r64 { ($b:expr) => { r32!($b); r32!($b + 32); }; }
        macro_rules! r128 { ($b:expr) => { r64!($b); r64!($b + 64); }; }
        macro_rules! r256 { ($b:expr) => { r128!($b); r128!($b + 128); }; }
        macro_rules! r512 { ($b:expr) => { r256!($b); r256!($b + 256); }; }
        macro_rules! r1024 { ($b:expr) => { r512!($b); r512!($b + 512); }; }
        macro_rules! r2048 { ($b:expr) => { r1024!($b); r1024!($b + 1024); }; }
        macro_rules! r4096 { ($b:expr) => { r2048!($b); r2048!($b + 2048); }; }
        macro_rules! r8192 { ($b:expr) => { r4096!($b); r4096!($b + 4096); }; }
        r8192!(0usize);
        debug_assert_eq!(t.len(), MOST);
        t
    })[i]
}

#[cold]
fn note_callers(i: usize, regs: *mut Regs) {
    if regs.is_null() {
        return;
    }
    let Ok(mut callers) = CALLERS.try_lock() else { return };
    if callers.len() >= 64 || callers.iter().any(|c| c.0 == i) {
        return;
    }
    // SAFETY: the hook supplies the saved registers; RCX holds the native's context on this build.
    let cells = unsafe { super::native::arguments((*regs).rcx as usize) }.map(|a| cells_text(&a)).unwrap_or_default();
    callers.push((i, cells, scripts_on_stack(regs as usize)));
}

/// The script threads that the `STACK_READ` bytes of stack above `stack` point into: `(name hash,
/// how many words)`, at most 8. The script calling a native runs on one of them. `stack` must be an
/// address on the current thread's stack, inside a native call of the script machine (many frames
/// deep, so the bytes above it are that stack's own).
pub(super) fn scripts_on_stack(stack: usize) -> Vec<(u32, u16)> {
    let threads = super::scripts::threads();
    let mut hits: Vec<(u32, u16)> = Vec::new();
    // Never past the top of this thread's stack: a script just started has few frames above the call,
    // and reading 4 KB went off the stack and crashed the game (user test 2026-12-18 11:32:31).
    let top = stack_top(stack);
    if top <= stack {
        return hits;
    }
    let len = (STACK_READ / 8).min((top - stack) / 8);
    // SAFETY: `stack..stack + 8 * len` is inside the committed region `stack` is in (VirtualQuery).
    let words = unsafe { std::slice::from_raw_parts(stack as *const usize, len) };
    for &word in words {
        if let Some(&(hash, _)) = threads.iter().find(|&&(_, p)| word >= p && word < p + THREAD_SIZE) {
            if let Some(h) = hits.iter_mut().find(|h| h.0 == hash) {
                h.1 = h.1.saturating_add(1);
            } else if hits.len() < 8 {
                hits.push((hash, 1));
            }
        }
    }
    hits
}

/// The end of the readable memory `at` is in; 0 when it cannot be read.
fn readable_end(at: usize) -> usize {
    use windows_sys::Win32::System::Memory::{MEM_COMMIT, MEMORY_BASIC_INFORMATION, PAGE_GUARD, PAGE_NOACCESS, VirtualQuery};
    // SAFETY: an all-zero MEMORY_BASIC_INFORMATION is valid; VirtualQuery only fills it.
    let mut info: MEMORY_BASIC_INFORMATION = unsafe { std::mem::zeroed() };
    // SAFETY: queries this process's own memory; writes only `info`.
    let got = unsafe { VirtualQuery(at as *const _, &mut info, std::mem::size_of::<MEMORY_BASIC_INFORMATION>()) };
    // Execute-only pages (0x10) cannot be read either.
    if got == 0 || info.State != MEM_COMMIT || info.Protect == 0 || info.Protect & (PAGE_GUARD | PAGE_NOACCESS | 0x10) != 0 {
        return 0;
    }
    info.BaseAddress as usize + info.RegionSize
}

/// The end of the committed memory `at` is in (the stack the title's script threads run on may be
/// the engine's own, not the thread's Windows stack): reading stops there.
fn stack_top(at: usize) -> usize {
    use windows_sys::Win32::System::Memory::{MEM_COMMIT, MEMORY_BASIC_INFORMATION, VirtualQuery};
    // SAFETY: an all-zero MEMORY_BASIC_INFORMATION is valid; VirtualQuery only fills it.
    let mut info: MEMORY_BASIC_INFORMATION = unsafe { std::mem::zeroed() };
    // SAFETY: queries this process's own memory; writes only `info`.
    let got = unsafe { VirtualQuery(at as *const _, &mut info, std::mem::size_of::<MEMORY_BASIC_INFORMATION>()) };
    if got == 0 || info.State != MEM_COMMIT {
        return 0;
    }
    info.BaseAddress as usize + info.RegionSize
}

/// `scripts_on_stack` as the log writes it: `hash x words`, space separated.
pub(super) fn scripts_text(hits: &[(u32, u16)]) -> String {
    hits.iter().map(|(h, n)| format!("{h:08x}x{n}")).collect::<Vec<_>>().join(" ")
}

/// Where the native handlers are (from the features' lookup), for [`install`].
pub(super) fn remember(start: usize, len: usize) {
    RANGE[0].store(start, Ordering::Relaxed);
    RANGE[1].store(len, Ordering::Relaxed);
}

/// After every other hook of ours, before the title's threads start. `skip`: handlers hooked already.
pub(super) fn install(skip: &[usize]) {
    if std::env::var("VI_NATIVE_STUDY").as_deref() != Ok("1") {
        return;
    }
    let (start, len) = (RANGE[0].load(Ordering::Relaxed), RANGE[1].load(Ordering::Relaxed));
    if start == 0 {
        return;
    }
    // SAFETY: the mapped code range the features' lookup read; it stays readable.
    let code = unsafe { std::slice::from_raw_parts(start as *const u8, len) };
    let mut hashes = Vec::new();
    let mut refused = 0usize;
    for hit in super::scan::scan_all(code) {
        let entry = start + hit.start;
        if hashes.len() >= MOST || skip.contains(&entry) {
            continue;
        }
        let Some(prologue) = super::native::safe_prologue(entry) else {
            refused += 1;
            continue;
        };
        // SAFETY: no title thread runs yet; the prologue was decoded as whole position-independent
        // instructions; a handler hooked already has other bytes and is refused unchanged.
        match unsafe { callhook::hook_entry(entry, &prologue, routine(hashes.len())) } {
            Ok(()) => {
                if let Some(w) = WANTED.iter().position(|w| w.0 == hit.hash) {
                    WANTED_AT[hashes.len()].store(w as u8 + 1, Ordering::Relaxed);
                }
                hashes.push(hit.hash);
            }
            Err(_) => refused += 1,
        }
    }
    tracing::info!(hooked = hashes.len(), refused, "VIEngine native study: every native counts its calls (VI_NATIVE_STUDY=1)");
    *HASHES.lock().unwrap_or_else(|e| e.into_inner()) = hashes;
    ON.store(true, Ordering::Release);
}

struct Study {
    since: Option<Instant>,
    last: Option<Instant>,
    known: Vec<bool>,
    /// When each was last called.
    called: Vec<Instant>,
    told: bool,
}
static STUDY: Mutex<Study> = Mutex::new(Study { since: None, last: None, known: Vec::new(), called: Vec::new(), told: false });

/// Each frame on the game's script thread, in a session.
pub(super) fn tick(now: Instant) {
    if !ON.load(Ordering::Acquire) {
        return;
    }
    let mut s = STUDY.lock().unwrap_or_else(|e| e.into_inner());
    if s.last.is_some_and(|t| now.duration_since(t) < Duration::from_secs(1)) {
        return;
    }
    s.last = Some(now);
    for (w, arguments, scripts) in std::mem::take(&mut *WANTED_CALLS.lock().unwrap_or_else(|e| e.into_inner())) {
        tracing::info!(native = WANTED[w].1, arguments, scripts, "VIEngine native study: a wanted native is called");
    }
    let since = *s.since.get_or_insert(now);
    let hashes = HASHES.lock().unwrap_or_else(|e| e.into_inner());
    if s.known.len() != hashes.len() {
        s.known = vec![false; hashes.len()];
        s.called = vec![now; hashes.len()];
    }
    let learning = now.duration_since(since) < BASELINE;
    let callers = std::mem::take(&mut *CALLERS.lock().unwrap_or_else(|e| e.into_inner()));
    for (i, hash) in hashes.iter().enumerate() {
        let calls = COUNTS[i].swap(0, Ordering::Relaxed);
        if calls == 0 {
            if s.known[i] && now.duration_since(s.called[i]) >= QUIET {
                KNOWN[i].store(false, Ordering::Relaxed);
            }
            continue;
        }
        s.called[i] = now;
        let again = std::mem::replace(&mut s.known[i], true);
        if again && KNOWN[i].load(Ordering::Relaxed) {
            continue;
        }
        KNOWN[i].store(true, Ordering::Relaxed);
        if !learning {
            let (arguments, scripts) = callers.iter().find(|c| c.0 == i).map(|c| (c.1.as_str(), scripts_text(&c.2))).unwrap_or_default();
            if again {
                tracing::info!(hash = format_args!("{hash:016X}"), calls, arguments, scripts, "VIEngine native study: called again after a while");
            } else {
                tracing::info!(hash = format_args!("{hash:016X}"), calls, arguments, scripts, "VIEngine native study: a native called for the first time");
            }
        }
    }
    if !learning && !s.told {
        s.told = true;
        ARMED.store(true, Ordering::Relaxed);
        let everyday = s.known.iter().filter(|k| **k).count();
        tracing::info!(everyday, "VIEngine native study: the everyday natives are known; now open the phone, the companion, the focus...");
    }
}
