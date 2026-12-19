//! Network debug (VI Launcher, VIMP's Settings > Advanced; `VI_NET_DEBUG=1`): what goes between this game
//! and the server, as lines for the staff console (F2, VIMPServer, through `GetNetworkDebug`) and the log.
//!
//! One line for each message; the streams (positions, voice, traffic...) and bursts are counted in one line
//! a second, or nothing else could be read. What scripts send each other is named, its content is not
//! written: it can be private. The session's secrets never come here (they are sent before).

use std::collections::{BTreeMap, VecDeque};
use std::sync::atomic::{AtomicU32, AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};

/// Always counted, never a line each.
const STREAMS: [&str; 10] = ["PING", "PONG", "POS", "VOICE", "VEH", "VEHICLE", "TRAFFIC", "CHAR", "CROWD", "VEHMOVE"];
/// The console's own questions, each 2.5 s while it is open.
const CONSOLE: [&str; 2] = ["VIMPAdmin:audit", "VIMPAdmin:history"];
/// Lines of one kind in a second; the next ones are only counted.
const BURST: u32 = 4;
const KEPT: usize = 400;
const WIDTH: usize = 110;

struct Second {
    since: Instant,
    heard: Instant,
    /// The longest time without anything from the server.
    silence: Duration,
    /// Messages and bytes, received then sent.
    total: [(u32, usize); 2],
    /// (sent, kind): how many, and how many of them had no line of their own.
    kinds: BTreeMap<(bool, String), (u32, u32)>,
}

impl Second {
    fn new(now: Instant) -> Self {
        Self { since: now, heard: now, silence: Duration::ZERO, total: [(0, 0); 2], kinds: BTreeMap::new() }
    }

    /// One message; its line, when it has one.
    fn message(&mut self, sent: bool, line: &str, now: Instant) -> Option<String> {
        let line = line.trim_end_matches(['\r', '\n']);
        let total = &mut self.total[usize::from(sent)];
        *total = (total.0 + 1, total.1 + line.len() + 1);
        if !sent {
            self.silence = self.silence.max(now.saturating_duration_since(self.heard));
            self.heard = now;
        }
        let mut fields = line.split('\t');
        let tag = fields.next().unwrap_or_default();
        let named = matches!(tag, "CEVENT" | "SEVENT" | "CSCRIPT" | "CSTART" | "CSTOP" | "VOICECFG");
        let name = fields.next().unwrap_or_default();
        let count = self.kinds.entry((sent, tag.chars().take(16).collect())).or_default();
        count.0 += 1;
        if STREAMS.contains(&tag) || CONSOLE.contains(&name) || count.0 - count.1 > BURST {
            count.1 += 1;
            return None;
        }
        let what = if named { name.to_owned() } else { line.get(tag.len()..).unwrap_or_default().trim().replace('\t', " ") };
        let way = if sent { "OUT" } else { "IN " };
        Some(short(&format!("[net] {way} {tag} {what} ({} B)", line.len() + 1)))
    }

    /// Once a second: the counts, then a new second. Nothing when nothing passed.
    fn over(&mut self, now: Instant) -> Option<String> {
        let long = now.saturating_duration_since(self.since);
        if long < Duration::from_secs(1) {
            return None;
        }
        let silence = self.silence.max(now.saturating_duration_since(self.heard));
        let [(heard, heard_bytes), (said, said_bytes)] = self.total;
        let list = |sent: bool| {
            let mut kinds: Vec<(u32, &str)> = self.kinds.iter().filter(|(k, n)| k.0 == sent && n.1 > 0).map(|(k, n)| (n.0, k.1.as_str())).collect();
            kinds.sort_by(|a, b| b.cmp(a));
            kinds.iter().map(|(n, tag)| format!(" {tag} {n}")).collect::<String>()
        };
        let text = (heard + said > 0 || silence >= Duration::from_secs(1)).then(|| {
            let kb = |bytes: usize| bytes as f32 / 1024.0;
            short(&format!(
                "[net] 1 s: in {heard} ({:.1} KB){} | out {said} ({:.1} KB){} | silence {} ms",
                kb(heard_bytes), list(false), kb(said_bytes), list(true), silence.as_millis()
            ))
        });
        *self = Self { heard: self.heard, ..Self::new(now) };
        text
    }
}

fn short(text: &str) -> String {
    let text: String = text.chars().map(|c| if c.is_control() { ' ' } else { c }).collect();
    if text.chars().count() <= WIDTH { text } else { text.chars().take(WIDTH - 3).chain("...".chars()).collect() }
}

/// What each side said of itself in the last second, in milliseconds (`waiting`: bytes the server has not
/// sent to this player yet). `None`: not known (a server without it, no answer yet).
#[derive(Clone, Copy, Default)]
struct Sides {
    ping: Option<u32>,
    /// A question without an answer, since when.
    unanswered: u32,
    server: Option<[u32; 3]>,
    /// The longest time between two frames of the game's scripts, and two turns of this thread.
    game: u32,
    own: u32,
}

impl Sides {
    /// Which side is slow. The limits are ours: what a player starts to see.
    fn verdict(&self) -> String {
        let [late, scripts, waiting] = self.server.unwrap_or_default();
        let here = self.game >= 250 || self.own >= 250;
        let mut slow = Vec::new();
        if here {
            slow.push("THIS GAME slow");
        }
        if late >= 150 {
            slow.push("SERVER slow");
        }
        if scripts >= 300 {
            slow.push("SERVER SCRIPTS slow");
        }
        if self.unanswered >= 1500 {
            slow.push("NO ANSWER (server or network)");
        } else if self.ping.is_some_and(|p| p.saturating_sub(late + self.own) >= 150) || (waiting >= 64 * 1024 && !here) {
            slow.push("NETWORK slow");
        }
        if slow.is_empty() { "OK".to_owned() } else { slow.join(", ") }
    }

    fn line(&self) -> String {
        let ping = match self.ping {
            _ if self.unanswered >= 1500 => format!("no answer for {} ms", self.unanswered),
            Some(ms) => format!("ping {ms} ms"),
            None => "ping ?".to_owned(),
        };
        let server = self.server.map_or("server ?".to_owned(), |[late, scripts, waiting]| {
            format!("server {late} ms, scripts {scripts} ms, to send {} KB", waiting / 1024)
        });
        short(&format!("[net] {}: {ping} | {server} | game {} ms", self.verdict(), self.game.max(self.own)))
    }
}

#[derive(Default)]
struct Check {
    asked: Option<(u32, Instant)>,
    number: u32,
    ping: Option<u32>,
    server: Option<[u32; 3]>,
    turned: Option<Instant>,
    own: u32,
    /// Seconds since the last line.
    quiet: u32,
}

impl Check {
    fn answer(&mut self, line: &str, now: Instant) {
        let mut fields = line.trim_end().split('\t').skip(1).map(|v| v.parse::<u32>().ok());
        let number = fields.next().flatten();
        if let Some((asked, at)) = self.asked
            && number.is_none_or(|n| n == asked)
        {
            self.asked = None;
            self.ping = Some(millis(now, at));
            let said: Vec<u32> = fields.map_while(|v| v).collect();
            self.server = said.try_into().ok();
        }
    }

    fn turn(&mut self, now: Instant) {
        if let Some(last) = self.turned.replace(now) {
            self.own = self.own.max(millis(now, last));
        }
    }

    /// Once a second: the line when something is slow, else every 5 s; and the next question to send.
    fn second(&mut self, game: u32, now: Instant) -> (Option<String>, Option<String>) {
        let unanswered = self.asked.map_or(0, |(_, at)| millis(now, at));
        let sides = Sides { ping: self.ping, unanswered, server: self.server, game, own: std::mem::take(&mut self.own) };
        self.quiet += 1;
        let told = (sides.ping.is_some() || unanswered >= 1500) && (self.quiet >= 5 || sides.verdict() != "OK");
        if told {
            self.quiet = 0;
        }
        let question = self.asked.is_none().then(|| {
            self.number = self.number.wrapping_add(1);
            self.asked = Some((self.number, now));
            format!("PING\t{}\n", self.number)
        });
        (told.then(|| sides.line()), question)
    }
}

fn millis(now: Instant, before: Instant) -> u32 {
    now.saturating_duration_since(before).as_millis().min(u128::from(u32::MAX)) as u32
}

static CHECK: Mutex<Option<Check>> = Mutex::new(None);
/// The game's script thread: its last frame (ms of its clock) and the longest wait since last read.
static GAME_LAST: AtomicU64 = AtomicU64::new(0);
static GAME_GAP: AtomicU32 = AtomicU32::new(0);

/// Each frame on the game's script thread, `ms` on one clock. Its own loading is not counted.
pub(super) fn game_frame(ms: u64) {
    if !on() {
        return;
    }
    let last = if viengine_hle::modules::vi_loading::in_world() { GAME_LAST.swap(ms, Ordering::Relaxed) } else { 0 };
    if last != 0 {
        GAME_GAP.fetch_max(ms.saturating_sub(last).min(u64::from(u32::MAX)) as u32, Ordering::Relaxed);
    }
}

static SECOND: Mutex<Option<Second>> = Mutex::new(None);
static LINES: Mutex<VecDeque<String>> = Mutex::new(VecDeque::new());

pub(super) fn on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| std::env::var("VI_NET_DEBUG").as_deref() == Ok("1"))
}

fn write(line: String) {
    tracing::info!("{line}");
    keep(line);
}

fn keep(line: String) {
    let mut lines = LINES.lock().unwrap_or_else(|e| e.into_inner());
    if lines.len() >= KEPT {
        lines.pop_front();
    }
    lines.push_back(line);
}

/// What a resource's script prints in this game, and its errors (the log has them already).
pub(super) fn script(resource: &str, text: &str, error: bool) {
    if on() {
        script_lines(resource, text, error).into_iter().for_each(keep);
    }
}

/// At most 6 console lines: a long error keeps its file, its line and its reason.
fn script_lines(resource: &str, text: &str, error: bool) -> Vec<String> {
    let head = format!("[client] {resource}: {}", if error { "SCRIPT ERROR: " } else { "" });
    let whole: Vec<char> = text.lines().take(6).flat_map(|l| [head.as_str(), l.trim_end(), "\n"].concat().chars().collect::<Vec<_>>()).collect();
    let mut out = Vec::new();
    for line in whole.split(|c| *c == '\n').filter(|l| !l.is_empty()) {
        out.extend(line.chunks(WIDTH).map(|part| short(&part.iter().collect::<String>())));
    }
    out.truncate(6);
    out
}

/// What happens to the connection itself.
pub(super) fn say(text: &str) {
    if on() {
        write(short(&format!("[net] {text}")));
    }
}

/// A new connection: its first second.
pub(super) fn begin() {
    if on() {
        *SECOND.lock().unwrap_or_else(|e| e.into_inner()) = Some(Second::new(Instant::now()));
        *CHECK.lock().unwrap_or_else(|e| e.into_inner()) = Some(Check::default());
        say("connected");
    }
}

pub(super) fn message(sent: bool, line: &str) {
    if !on() {
        return;
    }
    let now = Instant::now();
    if !sent && line.starts_with("PONG")
        && let Some(check) = CHECK.lock().unwrap_or_else(|e| e.into_inner()).as_mut()
    {
        check.answer(line, now);
    }
    let text = SECOND.lock().unwrap_or_else(|e| e.into_inner()).get_or_insert_with(|| Second::new(now)).message(sent, line, now);
    if let Some(text) = text {
        write(text);
    }
}

/// On the network thread, often.
pub(super) fn tick() {
    if !on() {
        return;
    }
    let now = Instant::now();
    let (text, second) = {
        let mut held = SECOND.lock().unwrap_or_else(|e| e.into_inner());
        let Some(s) = held.as_mut() else { return };
        let second = now.saturating_duration_since(s.since) >= Duration::from_secs(1);
        (s.over(now), second)
    };
    let (line, question) = {
        let mut held = CHECK.lock().unwrap_or_else(|e| e.into_inner());
        let Some(check) = held.as_mut() else { return };
        check.turn(now);
        if second { check.second(GAME_GAP.swap(0, Ordering::Relaxed), now) } else { (None, None) }
    };
    for text in text.into_iter().chain(line) {
        write(text);
    }
    if let Some(question) = question {
        super::network::send_line(question);
    }
}

/// The lines not read yet, at most 60 at once; `None` when the mode is off.
pub(super) fn take() -> Option<String> {
    on().then(|| {
        let mut lines = LINES.lock().unwrap_or_else(|e| e.into_inner());
        let many = lines.len().min(60);
        lines.drain(..many).collect::<Vec<_>>().join("\n")
    })
}

#[test]
fn a_script_s_error_is_whole() {
    assert_eq!(script_lines("shop", "client.lua:12: attempt to index a nil value", true), ["[client] shop: SCRIPT ERROR: client.lua:12: attempt to index a nil value"]);
    assert_eq!(script_lines("shop", "a\nb", false), ["[client] shop: a", "[client] shop: b"]);
    let long = script_lines("shop", &"x".repeat(300), true);
    assert!(long.len() == 3 && long.iter().all(|l| l.chars().count() <= WIDTH), "{long:?}");
    assert_eq!(script_lines("shop", &"x\n".repeat(50), false).len(), 6);
}

#[test]
fn the_slow_side_is_named() {
    let fine = Sides { ping: Some(20), unanswered: 0, server: Some([0, 3, 0]), game: 17, own: 9 };
    assert_eq!(fine.verdict(), "OK");
    assert_eq!(fine.line(), "[net] OK: ping 20 ms | server 0 ms, scripts 3 ms, to send 0 KB | game 17 ms");
    assert_eq!(Sides { ping: Some(400), ..fine }.verdict(), "NETWORK slow");
    assert_eq!(Sides { ping: Some(400), server: Some([390, 3, 0]), ..fine }.verdict(), "SERVER slow");
    assert_eq!(Sides { server: Some([0, 900, 0]), ..fine }.verdict(), "SERVER SCRIPTS slow");
    assert_eq!(Sides { ping: Some(600), game: 700, own: 590, ..fine }.verdict(), "THIS GAME slow", "its own wait is not the network's");
    assert_eq!(Sides { unanswered: 2000, ..fine }.verdict(), "NO ANSWER (server or network)");

    let (mut c, start) = (Check::default(), Instant::now());
    let at = |ms| start + Duration::from_millis(ms);
    let (line, question) = c.second(17, at(0));
    assert_eq!((line, question.as_deref()), (None, Some("PING\t1\n")));
    c.answer("PONG\t9\t0\t0\t0", at(10));
    assert!(c.asked.is_some(), "another question's answer");
    c.answer("PONG\t1\t2\t3\t4096", at(30));
    assert_eq!((c.ping, c.server), (Some(30), Some([2, 3, 4096])));
    assert!(c.second(17, at(1000)).0.is_none(), "fine: not each second");
    c.answer("PONG", at(1040));
    assert_eq!((c.ping, c.server), (Some(40), None), "a server without the figures");
    assert!(c.second(17, at(2000)).1.is_some());
    assert!(c.second(17, at(3000)).1.is_none(), "one question at a time");
    assert!(c.second(17, at(4000)).0.unwrap().contains("no answer for 2000 ms"));
}

#[test]
fn messages_have_a_line_streams_and_bursts_are_counted() {
    let start = Instant::now();
    let mut s = Second::new(start);
    assert_eq!(s.message(false, "TIME\t12\t30", start).as_deref(), Some("[net] IN  TIME 12 30 (11 B)"));
    assert!(s.message(true, "POS\t1\t2\t3\n", start).is_none());
    let event = s.message(true, "SEVENT\tchat\t[\"private words\"]\n", start).unwrap();
    assert!(event.contains("SEVENT chat") && !event.contains("private"));
    assert!(s.message(true, "SEVENT\tVIMPAdmin:audit\t[]\n", start).is_none());
    assert_eq!((0..10).filter(|_| s.message(false, "HURT\t1\t5", start).is_some()).count(), 4);
    assert!(s.over(start + Duration::from_millis(900)).is_none());
    let told = s.over(start + Duration::from_millis(1000)).unwrap();
    assert!(told.contains("in 11") && told.contains("HURT 10") && told.contains("out 3") && told.contains("POS 1") && !told.contains("TIME"), "{told}");
    assert!(told.ends_with("silence 1000 ms"), "{told}");
    assert!(s.message(false, "HURT\t1\t5", start + Duration::from_millis(1100)).is_some(), "a new second");
    assert_eq!(short(&"é".repeat(300)).chars().count(), WIDTH);
}
