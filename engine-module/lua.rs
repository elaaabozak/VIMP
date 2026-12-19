//! The Lua layer: the client scripts a server sends ([`super::resources`])
//! run here, inside the engine, on a thread of their own. They never touch
//! the game's memory or its threads: what they ask for (`api.lua`) goes
//! through [`answer`] to the module's own parts: the features, the pages the
//! overlay draws, the events to the server.
//!
//! Each resource has its own state (`lua_shim.c`): no files, no system, no
//! native code, 64 MB at most, and [`DEADLINE`] for each entry.

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};
use std::ffi::{CStr, CString, c_char, c_int, c_void};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::mpsc::{Receiver, RecvTimeoutError, Sender, channel};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};

use super::features::{self, Feature};
use super::resources::Script;
use viengine_hle::modules::{page_input, page_keys};

static COMMANDS: std::sync::Mutex<BTreeMap<String,String>> = std::sync::Mutex::new(BTreeMap::new());

const MEMORY: usize = 64 << 20;
const DEADLINE: Duration = Duration::from_millis(250);
/// A file's first run builds its tables.
const LOAD_DEADLINE: Duration = Duration::from_secs(3);
// Twice in a game frame at 60: at 16 ms it beat against the game's frames and the minimap jerked.
const TICK: Duration = Duration::from_millis(8);
/// Errors written to the log per resource; a script that fails each tick says no more.
const MOST_ERRORS: u32 = 40;
const MOST_WAITING: usize = 256;
/// Events of the server not handled yet: the later ones are dropped beyond that.
const MOST_EVENTS: usize = 4096;
const MOST_EVENTS_BYTES: usize = 16 << 20;
/// Values shared per bag, the server's and the player's own, and all bags together.
const MOST_KEYS: usize = 320;
const MOST_STATE_BYTES: usize = 32 << 20;
const MOST_STATES: usize = 128;
const MOST_EVENT_BYTES: usize = 60 * 1024;
const API: &str = include_str!("api.lua");
/// The server's copy too, where it is a C++ literal: between its first and last lines.
const SHARED: &str = include_str!("../../../../server/lua_shared.inc");
const AFTER: &str = include_str!("api_after.lua");
/// VIMP's own pause menu and microphone: scripts of ours, with functions no server's script has (the
/// player's friends, settings and keys), so no resource of a server may take this name.
const MENU: &str = "VIMP";
const MENU_FILES: [(&str, &str); 3] = [
    ("pictures.lua", include_str!("menu/pictures.lua")),
    ("ui.lua", include_str!("../../../../server/resources/VIMPServer/client/ui.lua")),
    ("pause.lua", include_str!("menu/pause.lua")),
];

enum Message {
    Start(String, Vec<Script>),
    Stop(String),
    /// `name`, then its arguments as a json list.
    Event(String),
    Reset,
}

static TO_SCRIPTS: OnceLock<Sender<Message>> = OnceLock::new();
/// Events sent to the scripts and not handled yet, and their bytes.
static WAITING: (AtomicUsize, AtomicUsize) = (AtomicUsize::new(0), AtomicUsize::new(0));
/// Lines for the server, sent by the network thread.
static TO_SERVER: Mutex<Vec<String>> = Mutex::new(Vec::new());
/// The values shared with the server: by bag, then by key, as json.
static STATE: Mutex<BTreeMap<String, BTreeMap<String, String>>> = Mutex::new(BTreeMap::new());

fn shared_state() -> std::sync::MutexGuard<'static, BTreeMap<String, BTreeMap<String, String>>> {
    STATE.lock().unwrap_or_else(|e| e.into_inner())
}
/// `["bag","key",value]`, null to forget it.
fn keep_state(json: &str) -> Option<()> {
    let (bag, rest) = json.strip_prefix("[\"")?.split_once("\",\"")?;
    let (key, value) = rest.strip_suffix(']')?.split_once("\",")?;
    let mut all = shared_state();
    if value == "null" {
        all.get_mut(bag)?.remove(key);
    } else {
        let known = all.get(bag);
        let old = known.and_then(|b| b.get(key)).map(String::len);
        let room = known.map_or(all.len() < 4096, |b| old.is_some() || b.len() < MOST_KEYS);
        // Counted only for what could matter: small values never reach the limit.
        let bytes = |all: &BTreeMap<String, BTreeMap<String, String>>| all.values().flat_map(|b| b.values()).map(String::len).sum::<usize>();
        if !room || (value.len() > old.unwrap_or(0).max(64) && bytes(&all) + value.len() > MOST_STATE_BYTES) {
            return None;
        }
        all.entry(bag.to_owned()).or_default().insert(key.to_owned(), value.to_owned());
    }
    Some(())
}
/// The values from before a lost connection that the server has not told again yet.
static STALE: Mutex<BTreeSet<(String, String)>> = Mutex::new(BTreeSet::new());
fn stale() -> std::sync::MutexGuard<'static, BTreeSet<(String, String)>> {
    STALE.lock().unwrap_or_else(|e| e.into_inner())
}
/// Whether a value told after a lost connection is the one known already: the scripts hear nothing.
fn told_again(json: &str) -> Option<bool> {
    let (bag, rest) = json.strip_prefix("[\"")?.split_once("\",\"")?;
    let (key, value) = rest.strip_suffix(']')?.split_once("\",")?;
    let was_stale = stale().remove(&(bag.to_owned(), key.to_owned()));
    Some(was_stale && shared_state().get(bag).and_then(|b| b.get(key)).is_some_and(|v| v == value))
}
/// The connection is lost and waited for: the scripts and the values stay.
pub(super) fn connection_lost() {
    let keys: Vec<_> = shared_state().iter().flat_map(|(bag, b)| b.keys().map(|k| (bag.clone(), k.clone()))).collect();
    stale().extend(keys);
}
/// The server told its values again: those it did not are gone.
pub(super) fn synced() {
    let gone = std::mem::take(&mut *stale()); // let go before the loop: `event` takes it too
    for (bag, key) in gone {
        event("__state", &format!("[\"{bag}\",\"{key}\",null]"));
    }
}
pub(super) fn player_left(id: u32) {
    shared_state().remove(&format!("player:{id}"));
}

fn tell(message: Message) {
    let sender = TO_SCRIPTS.get_or_init(|| {
        let (sender, receiver) = channel();
        if let Err(error) = std::thread::Builder::new().name("viengine-lua".into()).spawn(move || run(&receiver)) {
            tracing::error!(%error, "VIEngine Lua: no thread, the server's scripts do not run");
        }
        sender
    });
    let _ = sender.send(message);
}

pub(super) fn start(name: &str, files: Vec<Script>) {
    tell(Message::Start(name.to_owned(), files));
}

pub(super) fn stop(name: &str) {
    tell(Message::Stop(name.to_owned()));
}

pub(super) fn event(name: &str, arguments: &str) {
    match name {
        "__game" => {
            super::calls::order(arguments);
            return;
        }
        "__state" => {
            if told_again(arguments) == Some(true) {
                return;
            }
            if keep_state(arguments).is_none() {
                return;
            }
        }
        _ => {}
    }
    let text = format!("{name}\t{arguments}");
    if WAITING.0.load(Ordering::Relaxed) >= MOST_EVENTS || WAITING.1.load(Ordering::Relaxed) + text.len() > MOST_EVENTS_BYTES {
        return;
    }
    WAITING.0.fetch_add(1, Ordering::Relaxed);
    WAITING.1.fetch_add(text.len(), Ordering::Relaxed);
    tell(Message::Event(text));
}

/// The session ended: no script of its server stays.
pub(super) fn reset() {
    super::characters::local::reset();
    if TO_SCRIPTS.get().is_some() {
        tell(Message::Reset);
    }
    TO_SERVER.lock().unwrap_or_else(|e| e.into_inner()).clear();
    stale().clear();
    shared_state().clear();
}

/// The lines the scripts want sent.
pub(super) fn outbound() -> Vec<String> {
    std::mem::take(&mut *TO_SERVER.lock().unwrap_or_else(|e| e.into_inner()))
}

type Host = extern "C" fn(*mut c_void, *const c_char, *const c_char, usize, *mut c_char, usize) -> c_int;
type Expired = extern "C" fn(*mut c_void) -> c_int;

unsafe extern "C" {
    fn vi_lua_new(ctx: *mut c_void, host: Host, expired: Expired, limit: usize) -> *mut c_void;
    fn vi_lua_close(v: *mut c_void);
    fn vi_lua_run(v: *mut c_void, name: *const c_char, text: *const c_char, len: usize, err: *mut c_char, cap: usize) -> c_int;
    fn vi_lua_call(v: *mut c_void, f: *const c_char, arg: *const c_char, len: usize, err: *mut c_char, cap: usize) -> c_int;
}

/// What a state's callbacks reach: it outlives the state.
struct Context {
    resource: String,
    until: Instant,
    errors: u32,
    /// Events for the other resources, as json.
    events: Vec<String>,
}

type Running = BTreeMap<String, (*mut c_void, *const Context)>;
thread_local! {
    /// The states of this thread, for a call from one to another ([`export`]).
    static RUNNING: RefCell<Running> = const { RefCell::new(BTreeMap::new()) };
    /// Those running now, the last one called by the one before.
    static BUSY: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
    static EXPORTED: RefCell<Option<String>> = const { RefCell::new(None) };
}

/// Calls an export of another resource: `resource name json`, its answer as json.
fn export(context: &Context, argument: &str) -> Option<String> {
    let (resource, call) = argument.split_once('\t')?;
    // One already running is in the middle of its own call: not entered again.
    if BUSY.with_borrow(|b| b.iter().any(|n| n == resource)) {
        return None;
    }
    let (lua, theirs) = RUNNING.with_borrow(|r| r.get(resource).copied())?;
    // SAFETY: the state is alive while it is in `RUNNING`, and only this thread uses it. It is
    // not running: nothing else holds its context now.
    unsafe { (*theirs.cast_mut()).until = context.until };
    EXPORTED.take();
    BUSY.with_borrow_mut(|b| b.push(resource.to_owned()));
    let mut error = [0u8; 2048];
    // SAFETY: as above; a NUL-terminated name, the text with its length, and the error's own buffer.
    let ok = unsafe {
        vi_lua_call(lua, c"__exported".as_ptr(), call.as_ptr().cast(), call.len(), error.as_mut_ptr().cast(), error.len())
    };
    BUSY.with_borrow_mut(|b| b.pop());
    if ok == 0 { None } else { EXPORTED.take() }
}

struct State {
    lua: *mut c_void,
    context: Box<Context>,
}

impl State {
    fn new(resource: &str) -> Option<State> {
        let mut context = Box::new(Context {
            resource: resource.to_owned(),
            until: Instant::now() + LOAD_DEADLINE,
            errors: 0,
            events: Vec::new(),
        });
        // SAFETY: the context is boxed and lives as long as the state; both
        // callbacks have the types the shim declares.
        let lua = unsafe { vi_lua_new((&raw mut *context).cast(), host, expired, MEMORY) };
        if lua.is_null() {
            return None;
        }
        let state = State { lua, context };
        RUNNING.with_borrow_mut(|r| r.insert(resource.to_owned(), (lua, &raw const *state.context)));
        Some(state)
    }

    /// The functions scripts get.
    fn prepare(&mut self) -> bool {
        let shared = SHARED.split_once('\n').and_then(|(_, rest)| rest.rsplit_once(")LUA\"")).map_or("", |v| v.0);
        self.file("api", API) && self.file("shared", shared) && self.file("api_after", AFTER)
    }

    fn enter(&mut self, limit: Duration, f: impl FnOnce(*mut c_void, *mut c_char, usize) -> c_int) -> bool {
        self.context.until = Instant::now() + limit;
        let mut error = [0u8; 2048];
        BUSY.with_borrow_mut(|b| b.push(self.context.resource.clone()));
        let ok = f(self.lua, error.as_mut_ptr().cast(), error.len()) != 0;
        BUSY.with_borrow_mut(|b| b.pop());
        if !ok {
            let text = CStr::from_bytes_until_nul(&error).map(|t| t.to_string_lossy().into_owned()).unwrap_or_default();
            self.context.failed(&text);
        }
        ok
    }

    fn file(&mut self, name: &str, text: &str) -> bool {
        let Ok(name) = CString::new(format!("@{}/{name}", self.context.resource)) else { return false };
        // SAFETY: a live state, a NUL-terminated name, and the text with its length.
        self.enter(LOAD_DEADLINE, |v, e, n| unsafe { vi_lua_run(v, name.as_ptr(), text.as_ptr().cast(), text.len(), e, n) })
    }

    fn call(&mut self, function: &CStr, argument: &str) -> bool {
        // SAFETY: as above.
        self.enter(DEADLINE, |v, e, n| unsafe {
            vi_lua_call(v, function.as_ptr(), argument.as_ptr().cast(), argument.len(), e, n)
        })
    }
}

impl Drop for State {
    fn drop(&mut self) {
        RUNNING.with_borrow_mut(|r| {
            if r.get(&self.context.resource).is_some_and(|(lua, _)| *lua == self.lua) {
                r.remove(&self.context.resource);
            }
        });
        // SAFETY: made by `vi_lua_new`, closed once, before its context goes.
        unsafe { vi_lua_close(self.lua) };
        page_input::clear(&self.context.resource);
        if self.context.resource == MENU {
            page_input::own_pause(false);
        }
        COMMANDS.lock().unwrap_or_else(|e|e.into_inner()).retain(|_,r|r!=&self.context.resource);
        viengine_hle::modules::pages::clear(&self.context.resource);
        super::minimap::stop(&self.context.resource);
    }
}

impl Context {
    fn failed(&mut self, text: &str) {
        #[cfg(test)]
        eprintln!("{}: {text}",self.resource);
        self.errors += 1;
        if self.errors <= MOST_ERRORS {
            tracing::warn!(resource = %self.resource, "VIEngine Lua: {text}");
            super::netdebug::script(&self.resource, text, true);
        }
        if self.errors == MOST_ERRORS {
            tracing::warn!(resource = %self.resource, "VIEngine Lua: its further errors are not written");
        }
    }
}

extern "C" fn expired(context: *mut c_void) -> c_int {
    // SAFETY: the state's own boxed context; only its thread runs it.
    let context = unsafe { &*context.cast::<Context>() };
    c_int::from(Instant::now() > context.until)
}

extern "C" fn host(
    context: *mut c_void,
    op: *const c_char,
    argument: *const c_char,
    len: usize,
    out: *mut c_char,
    cap: usize,
) -> c_int {
    let answered = std::panic::catch_unwind(|| {
        // SAFETY: the shim gives the context it was made with, a
        // NUL-terminated operation and `len` bytes of argument.
        let (context, op, argument) = unsafe {
            (
                &mut *context.cast::<Context>(),
                CStr::from_ptr(op).to_str().unwrap_or(""),
                std::slice::from_raw_parts(argument.cast::<u8>(), len),
            )
        };
        answer(context, op, &String::from_utf8_lossy(argument))
    });
    match answered {
        Ok(Some(text)) if text.len() <= cap => {
            // SAFETY: `out` holds `cap` bytes.
            unsafe { std::ptr::copy_nonoverlapping(text.as_ptr(), out.cast(), text.len()) };
            text.len() as c_int
        }
        _ => -1,
    }
}

/// VIMP's pause menu, or the engine's own settings, are open.
pub(super) fn pause_open() -> bool {
    viengine_hle::settings::is_open() || page_input::owned_by(MENU)
}

fn yes(v: bool) -> Option<String> {
    Some(if v { "1" } else { "0" }.to_owned())
}

/// Answers a script's `__host(op, argument)`; `None` is nil.
fn answer(context: &mut Context, op: &str, argument: &str) -> Option<String> {
    match op {
        "flight" if context.resource=="VIMPServer" => super::characters::menu_command(argument),
        "game" => {
            let (op, args) = argument.split_once('\t')?;
            let asked = Instant::now();
            let answer = super::calls::ask(op, args);
            // The time the game took is not the script's.
            context.until += asked.elapsed().min(Duration::from_millis(250));
            answer
        }
        "natives" => Some(super::calls::listing()),
        // A resource's downloaded file (manifest "files"), part by part: `<size>\t<base64>` (api.lua).
        "cachefile" => {
            let mut at = argument.split('\t');
            let (resource, file, part) = (at.next()?, at.next()?, at.next()?.parse().ok()?);
            super::cache::part(resource, file, part)
        }
        "talking" => yes(match argument.parse::<u32>() {
            Ok(id) if Some(id) != super::network::player_id() => super::voice::player_talking(id),
            _ => super::voice::talking(),
        }),
        "voice" => yes(super::voice::here()),
        "netdebug" => super::netdebug::take(),
        "rule" => super::rules::allowed(argument).map(|v| if v { "1" } else { "0" }.to_owned()),
        "native" => yes(super::calls::found(argument)),
        "list" => Some(match argument {
            "vehicles" => include_str!("vehicles.txt"),
            _ => include_str!("weapons.txt"),
        }.to_owned()),
        "state" => {
            let (bag, key) = argument.split_once('\t')?;
            shared_state().get(bag)?.get(key).cloned()
        }
        "export" => export(context, argument),
        "exported" => {
            EXPORTED.set(Some(argument.to_owned()));
            None
        }
        "resource" => Some(context.resource.clone()),
        "move" => yes(super::characters::local::enqueue("position",argument)),
        "face" => yes(super::characters::local::enqueue("heading",argument)),
        "car" => yes(super::characters::local::enqueue("car",argument)),
        "screen" => viengine_gpu::overlay::loading_client().map(|[w,h]|format!("{w} {h}")),
        "device" => {
            use viengine_hle::modules::gameinput::{last_input,LastInput};
            Some(match last_input(){
                Some(LastInput::PlayStationPad)=>"playstation",
                Some(LastInput::NintendoPad)=>"nintendo",
                Some(LastInput::Pad)=>"xbox",
                _=>"keyboard"
            }.into())
        }
        "facing" => viengine_hle::vehicle::on_foot_heading().or_else(super::calls::own_heading).map(|v|v.to_string()),
        "carmodel" => super::calls::own_vehicle_model().map(|m| (m as i64).to_string()),
        "carheading" => super::rules::car_heading().map(|v| v.to_string()),
        "vitals" => super::calls::vitals(),
        "drive" => super::calls::drive(),
        "clip" | "view" => {
            let (id,values)=argument.split_once('\t')?;
            let a=values.split_whitespace().map(str::parse::<f32>).collect::<Result<Vec<_>,_>>().ok()?;
            if a.len()!=4 || !a.iter().all(|v|v.is_finite()){return yes(false)}
            yes(viengine_hle::modules::pages::image_view(&context.resource,id,[a[0],a[1],a[2],a[3]],op=="clip"))
        }
        "turn" => {
            let (id,values)=argument.split_once('\t')?;
            let a=values.split_whitespace().map(str::parse::<f32>).collect::<Result<Vec<_>,_>>().ok()?;
            if a.len()!=4 || !a.iter().all(|v|v.is_finite()){return yes(false)}
            yes(viengine_hle::modules::pages::image_turn(&context.resource,id,a[0],[a[1],a[2]],a[3].clamp(0.,1.)))
        }
        "measure" => {
            let f:Vec<&str>=argument.splitn(4,'\t').collect();
            let size=f.first()?.parse::<f32>().ok().filter(|v|v.is_finite())?.clamp(0.005,0.2);
            Some(viengine_hle::modules::pages::measure(cut(f.get(3)?,1000),size,f[1]=="1",f[2]=="1").to_string())
        }
        "flyspeed" if context.resource=="VIMPServer" => yes(super::characters::set_flight_speed(argument.parse().ok()?)),
        "flying" => yes(super::characters::flying()),
        // This player's own place, and nothing a script chose.
        "copyplace" => {
            let p=super::local_player_position()?;
            let h=viengine_hle::vehicle::on_foot_heading().unwrap_or(0.);
            let text=format!("x = {:.2}, y = {:.2}, z = {:.2}, heading = {:.2}",p.x,p.y,p.z,h);
            page_input::copy_text(&text).then_some(text)
        }
        "menu" if context.resource == MENU => {
            let (op, rest) = argument.split_once('\t').unwrap_or((argument, ""));
            menu(op, rest)
        }
        "capture" => yes(page_input::capture(&context.resource,argument)),
        "typing" => yes(page_input::typing()),
        "bind" => {
            let f: Vec<&str> = argument.splitn(3, '\t').collect();
            yes(f.len() == 3 && page_keys::add(&context.resource, f[0], f[1], f[2]))
        }
        "keyof" => page_keys::key_of(&context.resource, argument),
        "pause" => yes(pause_open()),
        "minimap" => yes(super::minimap::set(&context.resource, argument)),
        "command" => {
            let mut registry=COMMANDS.lock().unwrap_or_else(|e|e.into_inner());
            if registry.len()>=1024 || argument.is_empty() || argument.len()>64 {return yes(false)}
            yes(registry.entry(argument.into()).or_insert_with(||context.resource.clone())==&context.resource)
        }
        "resolve" => COMMANDS.lock().unwrap_or_else(|e|e.into_inner()).get(argument).cloned(),
        "log" => {
            tracing::info!(resource = %context.resource, "VIEngine Lua: {}", cut(argument, 2000));
            super::netdebug::script(&context.resource, cut(argument, 2000), false);
            None
        }
        "error" => {
            context.failed(cut(argument, 2000));
            None
        }
        "event" => {
            if context.events.len() < MOST_WAITING && argument.len() <= 1 << 20 {
                context.events.push(argument.to_owned());
            }
            None
        }
        "server" if context.resource != MENU => {
            let line = format!("SEVENT\t{argument}\n");
            let good = line.len() <= MOST_EVENT_BYTES
                && argument.matches('\t').count() == 1
                && !argument.contains(['\n', '\r'])
                && !argument.starts_with('\t');
            let mut waiting = TO_SERVER.lock().unwrap_or_else(|e| e.into_inner());
            let sent = good && waiting.len() < MOST_WAITING;
            if sent {
                waiting.push(line);
            }
            yes(sent)
        }
        "players" => {
            let players: Vec<String> = super::network::scene_players(Instant::now())
                .iter()
                .map(|p| {
                    format!(
                        "{{\"id\":{},\"name\":{},\"x\":{},\"y\":{},\"z\":{},\"heading\":{},\"health\":{}}}",
                        p.player_id,
                        quoted(&p.name),
                        p.position[0],
                        p.position[1],
                        p.position[2],
                        p.heading,
                        p.health.map_or("null".to_owned(), |h| h.to_string())
                    )
                })
                .collect();
            Some(format!("[{}]", players.join(",")))
        }
        "me" => super::network::player_id().map(|id| id.to_string()),
        "myname" => std::env::var("VI_PLAYER_NAME").ok(),
        "position" => {
            super::local_player_position().map(|p| format!("{{\"x\":{},\"y\":{},\"z\":{}}}", p.x, p.y, p.z))
        }
        "weapon" => super::local_player_sample().and_then(|s| s.weapon_hash).map(|w| w.to_string()),
        "health" => super::replica::own_health().map(|(now, full)| format!("{now} {full}")),
        "radar" => yes(super::game_parts::radar(match argument { "1" => Some(true), "0" => Some(false), _ => None })),
        "heal" => yes(argument.parse().is_ok_and(super::replica::ask_health)),
        "attacker" => super::replica::last_attacker().map(|(id, ago)| format!("{id} {ago}")),
        "language" => Some(std::env::var("VI_LANG").ok().map(|v| v.trim().to_ascii_lowercase()).filter(|v| !v.is_empty()).unwrap_or_else(|| "en".into())),
        "ready" => yes(viengine_hle::modules::vi_loading::in_world() && super::local_player_position().is_some()),
        "feature" => {
            let (name, value) = argument.split_once('\t')?;
            let on = match value {
                "1" => Some(true),
                "0" => Some(false),
                _ => None,
            };
            let feature = Feature::named(name);
            if let Some(feature) = feature {
                features::script_sets(feature, on);
            }
            yes(feature.is_some())
        }
        "featured" => yes(features::enabled(Feature::named(argument)?)),
        "draw" => yes(draw(&context.resource, argument).is_some()),
        "undraw" => {
            viengine_hle::modules::pages::remove(&context.resource, argument);
            None
        }
        "status" => {
            viengine_hle::modules::vi_loading::set_status(cut(argument, 160));
            None
        }
        "loadhold" => {
            if context.resource == "VIMPFreeroam" && argument == "1" {
                super::network::defer_random_character();
            }
            viengine_hle::modules::vi_loading::hold_cover(argument == "1");
            yes(true)
        }
        _ => None,
    }
}

fn cut(text: &str, most: usize) -> &str {
    &text[..text.floor_char_boundary(most)]
}

/// `text` as a json string.
fn quoted(text: &str) -> String {
    let mut out = String::from("\"");
    for c in text.chars() {
        match c {
            '"' | '\\' => out.extend(['\\', c]),
            c if c.is_control() => out.push(' '),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

/// How an element is drawn, after its kind: `kind|layer|name=value|...`.
fn look(text: &str) -> Option<viengine_hle::modules::pages::Look> {
    use viengine_hle::modules::pages::{Look, Shape};
    let mut parts = text.split('|');
    let mut look = Look { layer: parts.next()?.parse().ok()?, ..Look::default() };
    for part in parts {
        let (name, value) = part.split_once('=').unwrap_or((part, ""));
        let part = || value.parse::<f32>().ok().filter(|v| v.is_finite()).map(|v| v.clamp(0.0, 1.0));
        match name {
            "to" => {
                let mut c = value.split('.').map(|v| v.parse::<u8>().ok());
                look.to = Some([c.next()??, c.next()??, c.next()??, c.next()??]);
            }
            "down" => look.down = true,
            "line" => look.line = part()?,
            "soft" => look.soft = part()?,
            "title" => look.title = true,
            "middle" => look.middle = true,
            "shape" => {
                look.shape = match value {
                    "heart" => Shape::Heart,
                    "bolt" => Shape::Bolt,
                    "caret" => Shape::Caret,
                    "shield" => Shape::Shield,
                    _ => Shape::Box,
                }
            }
            _ => {}
        }
    }
    Some(look)
}

/// One element of a page: `id kind x y w h r g b a size align radius text`.
fn draw(resource: &str, argument: &str) -> Option<()> {
    use viengine_hle::modules::pages::{self, Align, Element, Kind};
    let f: Vec<&str> = argument.splitn(14, '\t').collect();
    let number = |i: usize| f.get(i)?.parse::<f32>().ok().filter(|v| v.is_finite());
    let part = |i: usize| f.get(i)?.parse::<u8>().ok();
    let payload=*f.get(13)?;
    let text = cut(payload, 4000).to_owned();
    let (name, how) = f[1].split_once('|').unwrap_or((f[1], "0"));
    let kind = match name {
        "picture" => {
            let (width, height, rgba) = pages::decode(&super::resources::decode_bytes(payload).ok()?)?;
            Kind::Image { width, height, rgba: std::sync::Arc::new(rgba), align: Align::Left, clip: None }
        }
        "image" => {
            let (width, height)=(f[10].parse::<usize>().ok()?, f[12].parse::<usize>().ok()?);
            let bytes=super::resources::decode_bytes(payload).ok()?;
            if width.checked_mul(height)?.checked_mul(4)? != bytes.len() {return None}
            let rgba=bytes.chunks_exact(4).map(|p|{
                let channel=|i:usize| (p[i] as u32*255/p[3].max(1) as u32).min(255) as u8;
                [channel(2),channel(1),channel(0),p[3]]
            }).collect();
            let align=match f[11] {"right"=>Align::Right,"center"=>Align::Center,_=>Align::Left};
            Kind::Image{width,height,rgba:std::sync::Arc::new(rgba),align,clip:None}
        }
        "rect" => Kind::Rect { radius: number(12)? },
        "text" | "bold" => Kind::Text {
            text,
            size: number(10)?.clamp(0.005, 0.2),
            bold: name == "bold",
            align: match f[11] {
                "center" => Align::Center,
                "right" => Align::Right,
                _ => Align::Left,
            },
        },
        _ => return None,
    };
    let place = [number(2)?, number(3)?, number(4)?, number(5)?];
    pages::set(resource, f[0], Element { kind, place, colour: [part(6)?, part(7)?, part(8)?, part(9)?], look: look(how)? }).then_some(())
}

fn menu_state() -> Option<State> {
    let mut menu = State::new(MENU)?;
    (menu.prepare() && MENU_FILES.iter().all(|(name, text)| menu.file(name, text))).then_some(menu)
}

/// How the launcher knows what the player chose: its exit codes, and the server to join beside the friends' file.
const TO_BROWSER: u32 = 0x5642;
const TO_FRIEND: u32 = 0x5646;

/// What the pause menu asks of the engine; only it can.
fn menu(op: &str, argument: &str) -> Option<String> {
    use viengine_hle::modules::gameinput::mouse;
    use viengine_hle::modules::lifecycle::end_with;
    let friends = || std::env::var_os("VI_MP_FRIENDS").map(std::path::PathBuf::from);
    let line = |fields: &[&str]| fields.iter().map(|f| f.replace(['\t', '\n', '\r'], " ")).collect::<Vec<_>>().join("\t") + "\n";
    match op {
        "settings" => Some(
            viengine_hle::settings::rows()
                .iter()
                .map(|r| {
                    let flag = |on: bool| if on { "1" } else { "0" };
                    line(&[r.key, r.tab, r.label, r.about, &r.value, &r.index.to_string(), &r.count.to_string(), flag(r.locked), flag(r.restart), &r.shown])
                })
                .collect(),
        ),
        "choose" => {
            let (key, forward) = argument.split_once('\t')?;
            yes(viengine_hle::settings::step(key, forward == "1"))
        }
        "controls" => {
            let names: Vec<&str> = argument.split(',').collect();
            Some(mouse::control_keys(&names).iter().map(|(name, keys)| line(&[name, keys])).collect())
        }
        "control" => {
            let (name, key) = argument.split_once('\t')?;
            let vk = if key.is_empty() { 0 } else { page_keys::vk(key)? };
            yes(mouse::bind_control(name, vk))
        }
        "resetcontrols" => yes(mouse::reset_controls()),
        "sensitivity" => Some(format!("{:.2}", mouse::change_sensitivity(argument.parse().ok()?))),
        "mappings" => Some(
            page_keys::list()
                .iter()
                .filter(|m| m.resource != MENU)
                .map(|m| line(&[&m.resource, &m.command, &m.description, &m.key, &m.default]))
                .collect(),
        ),
        "remap" => {
            let f: Vec<&str> = argument.splitn(3, '\t').collect();
            let key = *f.get(2)?;
            yes(page_keys::choose(f[0], f[1], (key != "default").then_some(key)))
        }
        "friends" => {
            let text = std::fs::read(friends()?).ok().filter(|t| t.len() <= 1 << 18)?;
            Some(String::from_utf8_lossy(&text).into_owned())
        }
        "scripts" => Some(RUNNING.with_borrow(|r| r.keys().filter(|n| *n != MENU).count()).to_string()),
        "pausekeys" => {
            page_input::own_pause(argument == "1");
            yes(true)
        }
        "leave" => {
            let code = match argument.split_once('\t') {
                None if argument == "desktop" => 0,
                None if argument == "browser" => TO_BROWSER,
                Some(("join", address))
                    if !address.is_empty() && address.len() <= 128 && address.chars().all(|c| c.is_ascii_alphanumeric() || ".:-_[]".contains(c)) =>
                {
                    std::fs::write(friends()?.with_extension("join"), address).ok()?;
                    TO_FRIEND
                }
                _ => return yes(false),
            };
            tracing::info!(argument, "VIMP: the player leaves from the pause menu");
            end_with(code);
            yes(true)
        }
        _ => None,
    }
}

fn run(messages: &Receiver<Message>) {
    let began = Instant::now();
    let mut states: BTreeMap<String, State> = BTreeMap::new();
    let mut next = Instant::now();
    // Turns over 12 ms since the last one written in the log, and when that was.
    let mut slow: (u32, Option<Instant>) = (0, None);
    loop {
        match messages.recv_timeout(next.saturating_duration_since(Instant::now())) {
            Ok(Message::Start(name, files)) => {
                if name == MENU {
                    tracing::error!("VIEngine Lua: the name VIMP is the engine's own, this resource does not run");
                    continue;
                }
                states.remove(&name);
                if states.len() >= MOST_STATES {
                    tracing::error!(resource = %name, "VIEngine Lua: too many resources, this one does not run");
                    continue;
                }
                let Some(mut state) = State::new(&name) else {
                    tracing::error!(resource = %name, "VIEngine Lua: no state for the resource");
                    continue;
                };
                if state.prepare() {
                    let good = files.iter().filter(|f| state.file(&f.name, &f.source)).count();
                    tracing::info!(resource = %name, files = files.len(), good, "VIEngine Lua: resource started");
                    states.insert(name.clone(), state);
                    notify(&mut states, "onClientResourceStart", &name);
                    if !states.contains_key(MENU)
                        && let Some(menu) = menu_state()
                    {
                        states.insert(MENU.to_owned(), menu);
                    }
                }
            }
            Ok(Message::Stop(name)) => {
                notify(&mut states, "onClientResourceStop", &name);
                if states.remove(&name).is_some() {
                    tracing::info!(resource = %name, "VIEngine Lua: resource stopped");
                }
            }
            Ok(Message::Event(text)) => {
                WAITING.0.fetch_sub(1, Ordering::Relaxed);
                WAITING.1.fetch_sub(text.len(), Ordering::Relaxed);
                // A notice of the server itself is one resource's to show.
                let few = if text.starts_with("__notify\t") { 1 } else { usize::MAX };
                for state in states.values_mut().take(few) {
                    state.call(c"__server", &text);
                }
            }
            Ok(Message::Reset) => {
                states.clear();
                // No script left to say go: the loading screen is not held for one.
                viengine_hle::modules::vi_loading::hold_cover(false);
            }
            Err(RecvTimeoutError::Timeout) => {
                next = Instant::now() + if states.is_empty() { Duration::from_millis(250) } else { TICK };
                for (resource,event) in page_input::drain() {
                    if let Some(state)=states.get_mut(&resource) {
                        state.call(c"__input",&event);
                    }
                }
                let now = began.elapsed().as_millis().to_string();
                for (name, state) in &mut states {
                    let turn = Instant::now();
                    state.call(c"__tick", &now);
                    let took = turn.elapsed();
                    if took > Duration::from_millis(12) {
                        slow.0 += 1;
                        if slow.1.is_none_or(|at| at.elapsed() > Duration::from_secs(5)) {
                            tracing::info!(resource = %name, ms = took.as_millis() as u64, since_last = slow.0, "VIEngine Lua: a resource held the scripts' thread (the minimap waits)");
                            slow = (0, Some(Instant::now()));
                        }
                    }
                }
            }
            Err(RecvTimeoutError::Disconnected) => return,
        }
        pass_events(&mut states);
        viengine_hle::modules::pages::show();
    }
}

fn notify(states: &mut BTreeMap<String, State>, event: &str, resource: &str) {
    let text = format!("[\"{event}\",{{\"n\":1,\"v\":[{}]}}]", quoted(resource));
    for state in states.values_mut() {
        state.call(c"__local", &text);
    }
}

/// Events a resource raised, to the others; those they raise in turn wait for the next pass.
fn pass_events(states: &mut BTreeMap<String, State>) {
    let raised: Vec<(String, String)> = states
        .iter_mut()
        .flat_map(|(name, s)| std::mem::take(&mut s.context.events).into_iter().map(|e| (name.clone(), e)))
        .collect();
    for (from, text) in raised {
        for (name, state) in states.iter_mut() {
            if *name != from {
                state.call(c"__local", &text);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn state(resource: &str) -> State {
        let mut s = State::new(resource).expect("a state");
        assert!(s.prepare(), "the functions are there");
        s
    }

    /// What the engine answers a resource.
    fn host_call(resource: &str, op: &str, argument: &str) -> Option<String> {
        let mut context = Context { resource: resource.to_owned(), until: Instant::now(), errors: 0, events: Vec::new() };
        answer(&mut context, op, argument)
    }

    fn sent() -> Vec<String> {
        outbound()
    }

    #[test]
    fn the_server_s_values_stay_through_a_lost_connection() {
        let _alone = super::super::replica::tests::alone();
        shared_state().clear();
        for line in [r#"["test:lost","a",1]"#, r#"["test:lost","b",2]"#, r#"["test:lost","c",3]"#] {
            keep_state(line);
        }
        connection_lost();
        assert_eq!(told_again(r#"["test:lost","a",1]"#), Some(true));
        assert_eq!(told_again(r#"["test:lost","b",5]"#), Some(false), "another value: the scripts hear it");
        assert_eq!(told_again(r#"["test:lost","a",1]"#), Some(false), "set again later: heard as always");
        assert_eq!(stale().iter().map(|k| k.1.as_str()).collect::<Vec<_>>(), ["c"]);
        synced();
        let left = shared_state().remove("test:lost").unwrap();
        assert_eq!(left.keys().collect::<Vec<_>>(), ["a", "b"]);
        assert!(stale().is_empty());
    }

    #[test]
    fn resource_thread_starts_and_stops() {
        let _alone = super::super::replica::tests::alone();
        let name="ui-smoke";
        start(name,vec![Script{name:"client.lua".into(),source:"SetOverlayText('test','ready',0,0)".into()}]);
        for _ in 0..100 {
            if viengine_hle::modules::pages::count(name)>0 {break}
            std::thread::sleep(Duration::from_millis(10));
        }
        assert_eq!(viengine_hle::modules::pages::count(name),1);
        stop(name);
        for _ in 0..100 {
            if viengine_hle::modules::pages::count(name)==0 {return}
            std::thread::sleep(Duration::from_millis(10));
        }
        panic!("resource overlay survived stop");
    }

    #[test]
    fn freeroam_selects_only_granted_weapons_without_giving_again() {
        let _alone = super::super::replica::tests::alone();
        let mut menu = state("VIMPFreeroam");
        assert!(menu.file("config.lua", include_str!("../../../../server/resources/VIMPFreeroam/config.lua")));
        let source = concat!(include_str!("../../../../server/resources/VIMPFreeroam/client/freeroam.lua"), r#"
local selected = {}
function IsPauseMenuOpen() return false end
function IsTextInputOpen() return false end
function PlayerPedId() return 7 end
function GiveWeapon() error("selection must not grant") end
function SetCurrentPedWeapon(ped, spec)
    assert(ped == 7)
    selected[#selected+1] = spec
    return true
end
switchWeapon(1)
assert(#selected == 0)
rememberWeapon('a')
rememberWeapon('b')
rememberWeapon('b')
switchWeapon(1)
switchWeapon(-1)
switchWeapon(0)
switchWeapon(-1)
assert(table.concat(selected, ',') == 'a,b,unarmed,b')
"#);
        assert!(menu.file("freeroam.lua", source));
    }

    #[test]
    fn bundled_menus_and_chat() {
        let _alone = super::super::replica::tests::alone();
        let root=std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../server/resources");
        let mut states=BTreeMap::new();
        for name in ["VIMPServer","VIMPChat","VIMPFreeroam","VIMPGuard","VIMPHealth","VIMPMaps"] {
            let mut s=state(name);
            let dir=root.join(name);
            for line in std::fs::read_to_string(dir.join("fxmanifest.lua")).unwrap().lines() {
                if line.starts_with("shared_script ") || line.starts_with("client_script ") {
                    let path=line.split(char::from(39)).nth(1).unwrap();
                    assert!(s.file(path,&std::fs::read_to_string(dir.join(path)).unwrap()),"{name}/{path}");
                }
            }
            assert!(s.call(c"__tick","1"));
            states.insert(name.to_owned(),s);
        }
        // In the world, where the pause menu may open.
        use viengine_hle::vehicle::{PlayerPosition, Seat};
        crate::multiplayer::publish_local_state(Some(PlayerPosition{x:1.,y:2.,z:3.}),None,Seat::None);
        let mut pause=menu_state().expect("our own menu");
        // The isolated Lua fixture has no loading screen. Do not signal a real game session.
        assert!(pause.file("test-world.lua", "function IsWorldReady() return true end"));
        assert!(pause.call(c"__tick","1"));
        states.insert(MENU.to_owned(),pause);
        let menu=states.get_mut("VIMPFreeroam").unwrap();
        assert!(menu.call(c"__input","run:freeroam"));
        assert!(page_input::captured());
        assert!(viengine_hle::modules::pages::count("VIMPFreeroam")>3);
        assert!(menu.call(c"__input","DOWN"));
        assert!(menu.call(c"__input","ESCAPE"));
        assert!(!page_input::captured());
        let chat=states.get_mut("VIMPChat").unwrap();
        assert!(chat.call(c"__input","run:openchat"));
        assert!(page_input::typing());
        for c in "/freeroam".chars(){assert!(chat.call(c"__input",&format!("char:{c}")));}
        assert!(chat.call(c"__input","RETURN"));
        pass_events(&mut states);
        assert!(page_input::captured() && !page_input::typing());
        for (name,s) in &states {assert_eq!(s.context.errors,0,"{name}");}
        assert!(states.get_mut("VIMPFreeroam").unwrap().call(c"__input","ESCAPE"));
        let map=states.get_mut("VIMPMaps").unwrap();
        assert!(map.call(c"__input","run:map"));
        pass_events(&mut states);
        assert!(page_input::owned_by(MENU),"M opens VIMP's pause menu, on the map");
        pass_events(&mut states);
        assert!(viengine_hle::modules::pages::count("VIMPMaps")>3 && viengine_hle::modules::pages::count(MENU)>40);
        assert!(states.get_mut(MENU).unwrap().call(c"__input","ESCAPE"));
        assert!(!page_input::captured());
        pass_events(&mut states);
        // The server takes the pause menu away: the map opens by itself.
        let map=states.get_mut("VIMPMaps").unwrap();
        assert!(map.file("off.lua","SetPauseMenuEnabled(false)") && map.call(c"__input","run:map"));
        assert!(page_input::owned_by("VIMPMaps"));
        assert!(map.call(c"__input","ESCAPE"));
        assert_eq!(map.context.errors,0);
        drop(states);
        crate::multiplayer::publish_local_state(None,None,Seat::None);
        assert!(!page_input::captured());
    }

    #[test]
    fn a_text_input_can_be_closed_by_its_script() {
        let _alone = super::super::replica::tests::alone();
        let mut s = state("closing");
        assert!(s.file("closing.lua", r#"
            local got='nothing yet'
            assert(CloseTextInput()==false)
            assert(OpenTextInput({prompt='Name: '},function(text) got=text end))
            assert(CloseTextInput() and got==nil)
            assert(CloseTextInput()==false)
            assert(OpenTextInput({},function() end) and CloseTextInput())
            assert(SetEntityHealth(0,50)==false and GetEntityHealth(0)==nil)
            local id,ago=GetLastAttacker()
            assert(id==0 and ago==-1)
        "#));
        assert_eq!(s.context.errors, 0);
        assert_eq!(viengine_hle::modules::pages::count("closing"), 0);
    }

    #[test]
    fn the_functions_both_sides_share() {
        let _alone = super::super::replica::tests::alone();
        let mut s = state("shared-a");
        assert!(s.file("vectors.lua", r#"
            local a, b = vector3(1, 2, 2), vec3(0, 0, 0)
            assert(#(a - b) == 3 and a * 2 == vector3(2, 4, 4) and -a == vector3(-1, -2, -2) and (a / 2).y == 1)
            assert(a.xy == vector2(1, 2) and vector4(1, 2, 3, 4).h == 4 and #a:normalize() - 1 < 1e-6)
            assert(tostring(a) == 'vector3(1, 2, 2)' and vector3({ x = 1, y = 2, z = 2 }) == a)
            assert(json.encode(vector3(1, 2, 2)):find('"z":2'), 'a vector is sent by its names')
            assert(GetDistanceBetweenCoords(0, 0, 0, 3, 4, 12, true) == 13 and GetDistanceBetweenCoords(a, b) == 3)
            assert(GetHashKey('sultan_base_spec') == 0xe9ac8678 and joaat(5) == 5)
            assert(#string.split('a,b,,c', ',') == 4 and string.trim('  x ') == 'x' and math.round(2.456, 2) == 2.46)
            assert(table.contains({ 'a', 'b' }, 'b') and math.clamp(9, 1, 3) == 3)
        "#));
        assert!(s.file("time.lua", r#"
            done = {}
            local id = SetTimeout(10, function() done.never = true end)
            ClearTimeout(id)
            local n, every = 0, nil
            every = SetInterval(function() n = n + 1 if n == 3 then ClearInterval(every) done.n = n end end, 10)
            local p = promise.new()
            CreateThread(function() done.value = Citizen.Await(p) end)
            CreateThread(function() done.refused = not pcall(Citizen.Await, promise.new(), 30) end)
            SetTimeout(20, function() p:resolve('yes') end)
        "#));
        for t in (0..40).map(|t| t * 16) {
            assert!(s.call(c"__tick", &t.to_string()));
        }
        assert!(s.file("time2.lua", "assert(done.n == 3 and done.value == 'yes' and done.refused and not done.never)"));

        // Without a game behind, every function is there and says nothing.
        assert!(s.file("game.lua", r#"
            assert(GetEntityModel(1) == nil and not IsPedJumping(1) and SetEntityVelocity(65536, vector3(1, 2, 3)) == false)
            assert(#GetGamePool('CVehicle') == 0 and GetClosestVehicle(1, 2, 3, 5) == 0 and not IsNativeAvailable('GetEntityModel'))
            assert(SpawnVehicle('sultan') == false and not GiveWeapon('weaponspec_melee_bat_default') and AddBlipForCoord(1, 2, 3) == nil)
            assert(#GetVehicleList() > 300 and #GetWeaponList() > 90 and GetVehicleList()[1].spec)
            assert(not pcall(InvokeNative, 0x1234) and InvokeNative(0x6DEF2C9A2589560C, 1) == nil)
            assert(GetEntityCoords(0) == nil and GetVehiclePedIsIn(1) == 0 and GetOwnVehicleLook() == false)
        "#));

        // Exports: to another resource and back, errors told, and no way round in circles.
        let mut b = state("shared-b");
        assert!(b.file("b.lua", r#"
            exports('add', function(a, b, t) return a + b, t.deep[2], nil, 'last' end)
            exports('bad', function() error('no!') end)
            exports('back', function() return pcall(function() return exports['shared-a']:own() end) end)
        "#));
        assert!(s.file("a.lua", r#"
            exports('own', function() return 'mine' end)
            local sum, deep, hole, last = exports['shared-b']:add(2, 3, { deep = { 1, vector3(1, 2, 3) } })
            assert(sum == 5 and deep.z == 3 and hole == nil and last == 'last')
            local ok, why = pcall(function() return exports['shared-b']:bad() end)
            assert(not ok and why:find('no!'))
            assert(not pcall(function() return exports.nobody:x() end) and not pcall(function() return exports['shared-b']:missing() end))
            assert(exports['shared-a']:own() == 'mine')
            assert(exports['shared-b']:back() == false)
        "#));
        assert_eq!(b.context.errors, 0);

        // Values shared with the server, and its changes.
        assert!(s.file("state.lua", r#"
            seen = {}
            AddStateBagChangeHandler('job', nil, function(bag, key, value) seen[#seen + 1] = { bag, key, value } end)
            AddStateBagChangeHandler('', 'global', function(bag, key, value) seen.global = value end)
        "#));
        event("__state", r#"["player:7","job",{"name":"police","rank":3}]"#);
        event("__state", r#"["global","weather","rain"]"#);
        event("__state", "garbage");
        assert!(s.call(c"__server", "__state\t[\"player:7\",\"job\",{\"name\":\"police\"}]"));
        assert!(s.call(c"__server", "__state\t[\"global\",\"weather\",\"rain\"]"));
        assert!(s.file("state2.lua", r#"
            assert(Player(7).state.job.rank == 3 and GlobalState.weather == 'rain' and Player(8).state.job == nil)
            assert(#seen == 1 and seen[1][1] == 'player:7' and seen[1][3].name == 'police' and seen.global == 'rain')
            assert(not pcall(function() GlobalState.weather = 'sun' end), 'only the server sets it')
        "#));
        player_left(7);
        assert!(s.file("state3.lua", "assert(Player(7).state.job == nil and GlobalState.weather == 'rain')"));
        assert_eq!(s.context.errors, 0);
    }

    /// The staff's menu as a player uses it: what Enter, the arrows and Escape ask of the server.
    #[test]
    fn the_staff_menu() {
        let _alone = super::super::replica::tests::alone();
        let _ = sent();
        let mut s = state("VIMPServer");
        for (name, source) in [
            ("icons.lua", include_str!("../../../../server/resources/VIMPServer/client/icons.lua")),
            ("ui.lua", include_str!("../../../../server/resources/VIMPServer/client/ui.lua")),
            ("admin.lua", include_str!("../../../../server/resources/VIMPServer/client/admin.lua")),
        ] {
            assert!(s.file(name, source), "{name}");
        }
        assert!(s.call(c"__server", "VIMPAdmin:unseen\t[[]]"));
        assert!(s.call(c"__input", "run:vimpadmin"));
        assert!(sent().iter().any(|l| l.contains("VIMPAdmin:open")));
        assert!(!page_input::captured(), "only once the server said who this is");
        assert!(s.call(c"__server", "VIMPAdmin:opened\t[2,[{\"id\":0,\"name\":\"me\",\"staff\":2,\"inGame\":true}]]"));
        assert!(page_input::captured());
        let press = |s: &mut State, keys: &[&str]| {
            for key in keys {
                assert!(s.call(c"__input", key), "{key}");
            }
            sent().iter().filter(|l| l.contains("VIMPAdmin:do")).cloned().collect::<Vec<_>>().join(" ")
        };
        assert!(press(&mut s, &["RETURN"]).contains("\"god\""));
        assert!(press(&mut s, &["RETURN"]).contains("\"ungod\""));
        assert!(press(&mut s, &["DOWN", "RETURN"]).contains("\"invisible\""));
        assert!(press(&mut s, &["E", "E", "E", "RIGHT"]).contains("\"time\",15"));
        assert_eq!(press(&mut s, &["ESCAPE"]), "");
        assert!(!page_input::captured());
        assert_eq!(viengine_hle::modules::pages::count("VIMPServer"), 0);
        assert!(s.call(c"__input", "run:vimpconsole"));
        assert!(page_input::typing());
        assert!(s.call(c"__server", "VIMPAdmin:history\t[[\"Joined #1\",\"Left #1\"]]"));
        assert!(viengine_hle::modules::pages::count("VIMPServer") >= 3);
        assert!(s.call(c"__input", "ESCAPE"));
        assert!(!page_input::typing());
        assert_eq!(s.context.errors, 0);
    }

    /// The player's friends, settings and keys are the engine's own menu's: no server's script reaches them.
    #[test]
    fn only_our_menu_asks_the_engine() {
        let _alone = super::super::replica::tests::alone();
        let mut s = state("curious");
        assert!(s.file("curious.lua", "assert(MenuAsk == nil)"));
        assert!(host_call("curious", "menu", "friends").is_none());
        assert!(host_call(MENU, "menu", "scripts").is_some());
        assert_eq!(host_call(MENU, "menu", "leave\tjoin\tbad address").as_deref(), Some("0"));
        assert!(host_call(MENU, "server", "x\t[]").is_none(), "nothing of it goes to the server");
    }

    #[test]
    fn how_an_element_is_drawn() {
        use viengine_hle::modules::pages::Shape;
        let l = look("12|to=1.2.3.4|down|line=0.00150|soft=0.2|shape=heart|title|middle").unwrap();
        assert_eq!((l.layer, l.to, l.down, l.shape, l.title, l.middle), (12, Some([1, 2, 3, 4]), true, Shape::Heart, true, true));
        assert!((l.line - 0.0015).abs() < 1e-6 && (l.soft - 0.2).abs() < 1e-6);
        assert!(look("x").is_none() && look("0|to=1.2").is_none() && look("0|soft=nan").is_none());
    }

    /// Each of these held the script thread for good, or for minutes.
    #[test]
    fn no_script_outlives_its_time() {
        let _alone = super::super::replica::tests::alone();
        for (name, text) in [
            ("pcall", "while true do pcall(function() while true do end end) end"),
            ("xpcall", "while true do xpcall(function() while true do end end, function(e) return e end) end"),
            ("resume", "while true do coroutine.resume(coroutine.create(function() while true do end end)) end"),
            ("wrap", "while true do pcall(coroutine.wrap(function() while true do pcall(function() while true do end end) end end)) end"),
            ("pattern", "while true do pcall(string.find, ('a'):rep(60), ('a?'):rep(60) .. ('a'):rep(60) .. 'b') end"),
            ("balance", "while true do pcall(string.find, ('('):rep(1000000), '%b()') end"),
            ("class", "while true do pcall(string.find, ('a'):rep(1000000), '[' .. ('b'):rep(1000000) .. ']') end"),
            ("plain", "while true do pcall(string.find, ('a'):rep(8000000), ('a'):rep(4000000) .. 'b', 1, true) end"),
            ("move", "while true do pcall(table.move, {}, 1, 1 << 60, 2) end"),
            ("insert", "local t = setmetatable({}, { __len = function() return 1 << 60 end }) while true do pcall(table.insert, t, 1, 1) end"),
            ("remove", "local t = setmetatable({}, { __len = function() return 1 << 60 end }) while true do pcall(table.remove, t, 1) end"),
        ] {
            let mut s = state("endless");
            let began = Instant::now();
            assert!(!s.enter(DEADLINE, |v, e, n| unsafe {
                vi_lua_run(v, c"@endless".as_ptr(), text.as_ptr().cast(), text.len(), e, n)
            }), "{name}");
            assert!(began.elapsed() < Duration::from_secs(8), "{name}: {:?}", began.elapsed());
            eprintln!("{name}: {:?}", began.elapsed());
            assert!(s.file("after.lua", "assert(pcall(function() return 1 end))"), "{name}: the state goes on");
        }
    }

    #[test]
    fn protected_calls_are_as_lua_s_own() {
        let _alone = super::super::replica::tests::alone();
        let mut s = state("protected");
        assert!(s.file("p.lua", r#"
            assert(not pcall(setmetatable, {}, { __gc = function() end }))
            assert(getmetatable(setmetatable({}, { __index = { a = 1 } })).__index.a == 1)
            assert(select('#', pcall(function(...) return ... end, 1, nil, 3)) == 4)
            local ok, why = pcall(error, { code = 5 })
            assert(not ok and why.code == 5 and not pcall(pcall))
            local good, text = xpcall(function(a) error(a, 0) end, function(e) return e .. '!' end, 'no')
            assert(not good and text == 'no!' and select(3, xpcall(function(a, b) return a, b end, print, 1, 2)) == 2)
            local co = coroutine.create(function(a) local b = coroutine.yield(a + 1) error('end ' .. b, 0) end)
            assert(select(2, coroutine.resume(co, 1)) == 2)
            local r, e = coroutine.resume(co, 'x')
            assert(not r and e == 'end x' and coroutine.status(co) == 'dead')
            CreateThread(function() ended = { pcall(function() Wait(20) error('late', 0) end) } end)
            assert(('a-b-c'):gsub('%-', '+') == 'a+b+c' and ('k = v'):match('^(%w+)%s*=%s*(%w+)$') == 'k')
        "#));
        for t in ["0", "16", "32"] {
            assert!(s.call(c"__tick", t));
        }
        assert!(s.file("p2.lua", "assert(ended[1] == false and ended[2] == 'late')"));
        assert_eq!(s.context.errors, 0);
    }

    #[test]
    fn only_who_was_asked_answers() {
        let _alone = super::super::replica::tests::alone();
        let _ = sent();
        let mut s = state("asking");
        assert!(s.file("ask.lua", r#"
            got = {}
            TriggerServerCallback('sum', function(n) got[#got + 1] = n end, 2, 3)
        "#));
        assert_eq!(sent(), ["SEVENT\t__ask:sum\t[\"asking\",1,2,3]\n"]);
        assert!(s.call(c"__server", "__answer:asking\t[1,5]"));
        assert!(s.call(c"__server", "__answer:asking\t[1,6]"));
        assert!(s.file("ask2.lua", "assert(#got == 1 and got[1] == 5)"));
    }

    #[test]
    fn a_server_cannot_fill_the_memory() {
        let _alone = super::super::replica::tests::alone();
        shared_state().clear();
        for k in 0..1000 {
            keep_state(&format!("[\"player:9\",\"k{k}\",1]"));
        }
        assert_eq!(shared_state()["player:9"].len(), MOST_KEYS);
        let big = "1".repeat(1 << 20);
        let kept = (0..100).filter(|k| keep_state(&format!("[\"b{k}\",\"v\",{big}]")).is_some()).count();
        assert_eq!(kept, 31);
        shared_state().clear();
    }

    /// One test: the lines for the server are the process's.
    #[test]
    fn scripts_run_wait_answer_events_and_stay_in_their_box() {
        let _alone = super::super::replica::tests::alone();
        let _ = sent();
        let mut s = state("test");
        assert!(s.file(
            "client.lua",
            r#"
            RegisterNetEvent('hello', function(who, t)
                TriggerServerEvent('answer', who, t.list[2], t.deep.ok, source)
            end)
            AddEventHandler('private', function() TriggerServerEvent('never') end)
            CreateThread(function()
                while true do Wait(100) TriggerServerEvent('tick', GetGameTimer()) end
            end)
            "#
        ));
        // An event from the server, with accents, a null and nested tables.
        assert!(s.call(c"__server", "hello\t[\"L\\u00e9a \\\"x\\\"\",{\"list\":[1,2.5],\"deep\":{\"ok\":true}}]"));
        assert_eq!(sent(), ["SEVENT\tanswer\t[\"Léa \\\"x\\\"\",2.5,true,65535]\n"]);
        // One the resource did not register for the network does nothing.
        assert!(s.call(c"__server", "private\t[]"));
        assert!(sent().is_empty());
        // Wait holds a thread for its time.
        for now in ["0", "50", "99"] {
            assert!(s.call(c"__tick", now));
        }
        assert!(sent().is_empty());
        assert!(s.call(c"__tick", "100"));
        assert_eq!(sent(), ["SEVENT\ttick\t[100]\n"]);

        // The box: nothing of the system, no bytecode.
        assert!(s.file("box.lua", "assert(not io and not os and not package and not debug and not require and not dofile)"));
        assert!(s.file("load.lua", "assert(load('return 1')() == 1) assert(not load('\\27Lua', 'x'))"));
        assert!(!s.file("bytecode.lua", "\u{1b}Lua"));

        // A line that would be two, or too long, is refused.
        assert!(s.file("cut.lua", "assert(not pcall(TriggerServerEvent, 'a', print))"));
        assert!(s.file("long.lua", "TriggerServerEvent('a', ('x'):rep(70000))"));
        assert!(s.file("name.lua", "TriggerServerEvent('a\\tb\\nc')"));
        assert!(sent().is_empty());

        // Endless loops and endless memory end with an error, and the state goes on.
        let began = Instant::now();
        s.context.until = Instant::now();
        assert!(!s.call(c"__missing", ""));
        assert!(s.file("loop.lua", "AddEventHandler('spin', function() while true do end end)"));
        assert!(!s.call(c"__local", "[\"spin\",{\"n\":0,\"v\":[]}]"));
        assert!(s.file("spin.lua", "CreateThread(function() Wait(1) while true do end end) CreateThread(function() Wait(1) after = true end)"));
        assert!(s.call(c"__tick", "110"));
        assert!(!s.call(c"__tick", "120") && s.call(c"__tick", "130"));
        assert!(s.file("spun.lua", "assert(after)"), "the other threads go on");
        assert!(began.elapsed() < Duration::from_secs(5));
        assert!(!s.file("memory.lua", "local t = {} for i = 1, 1e9 do t[i] = ('x'):rep(1000) .. i end"));
        assert!(s.call(c"__tick", "200"));
        assert_eq!(sent(), ["SEVENT\ttick\t[200]\n"]);

        // The game's functions.
        assert!(s.file(
            "features.lua",
            "assert(IsGameFeatureEnabled('traffic')) assert(SetGameFeature('traffic', false))
             assert(not IsGameFeatureEnabled('traffic')) assert(SetGameFeature('traffic', nil))
             assert(IsGameFeatureEnabled('traffic')) assert(not SetGameFeature('gravity', false))
             assert(IsGameFeatureEnabled('gravity') == nil)"
        ));

        // Events between resources.
        let mut states = BTreeMap::from([("test".to_owned(), s), ("other".to_owned(), state("other"))]);
        assert!(states.get_mut("other").unwrap().file("o.lua", "AddEventHandler('ping', function(a, b) TriggerServerEvent('pong', a, b) end)"));
        assert!(states.get_mut("test").unwrap().file("t.lua", "TriggerEvent('ping', nil, 'deux')"));
        pass_events(&mut states);
        assert_eq!(sent(), ["SEVENT\tpong\t[null,\"deux\"]\n"]);

        // Pages are made of elements, and go with their resource.
        assert!(states.get_mut("test").unwrap().file(
            "page.lua",
            "ShowPage('menu', { title = 'Bonjour', text = { 'une', 'deux' }, progress = 0.5 }) SetOverlayText('a', '^1rouge', 0.1, 0.1, { background = true })"
        ));
        assert_eq!(viengine_hle::modules::pages::count("test"), 8);
        assert!(states.get_mut("test").unwrap().file("hide.lua", "HidePage('menu')"));
        assert_eq!(viengine_hle::modules::pages::count("test"), 2);
        states.remove("test");
        assert_eq!(viengine_hle::modules::pages::count("test"), 0);
    }
}
