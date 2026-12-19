//! The server's minimap, drawn by the engine for every picture shown, the generated ones included.
//! `VIMPMaps` drew it from Lua: at the game's rate, through the scripts' thread and the pages' pictures, so
//! it moved about 45 times a second under a picture shown 140 times (user, 2026-12-19: "still jerky, put it in the
//! engine"). The resource now only says where it goes, its zoom, its icons and the GPS point
//! (`SetEngineMinimap`); the rule `vimp_minimap` of `server.cfg` turns it off.
//!
//! The player's place and heading are noted at each game frame, with the time. A picture shown between two game
//! frames gets the place between them: the map glides. Tiles are read and put together on a thread of their own.

use std::collections::{HashMap, VecDeque};
use std::f32::consts::{PI, TAU};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, OnceLock};
use std::time::{Duration, Instant};

use viengine_gpu::overlay::SceneTile;

type Pixel = [u8; 4];

/// A tile's side, in its own pixels.
const TILE: i32 = 512;
/// Decoded tiles kept by the reading thread (1 MB each), besides the whole-map level.
const KEPT: usize = 12;
const GROUND: Pixel = [62, 74, 98, 255];
const TRACE: Pixel = [40, 160, 255, 255];
const PURPLE: Pixel = [120, 50, 200, 255];
const WHITE: Pixel = [255, 255, 255, 255];
/// The dark light around the map, in pixels of a 1440p screen.
const SHADE: f32 = 12.;
/// A move longer than this between two game frames is a teleport: the map goes there at once.
const JUMP: f32 = 60.;

#[derive(Clone, Copy, Debug, PartialEq)]
struct Level {
    level: u32,
    cols: i32,
    rows: i32,
    origin: [f32; 2],
    /// The game's units one pixel covers.
    upp: f32,
}

impl Level {
    fn pixel(&self, at: [f32; 2]) -> [f32; 2] {
        [self.origin[0] + at[0] / self.upp, self.origin[1] - at[1] / self.upp]
    }
}

/// A server's map: the resource its tiles came with, and their levels, the whole-map one first.
#[derive(Debug, PartialEq)]
struct Map {
    resource: String,
    levels: Vec<Level>,
}

impl Map {
    fn sharp(&self) -> &Level {
        &self.levels[self.levels.len() - 1]
    }
}

/// What the resource asked for.
#[derive(Clone, Debug, Default, PartialEq)]
struct Setup {
    /// Its place: x, y, width and height, parts of the screen.
    area: [f32; 4],
    zoom: f32,
    /// The heading's sign, and the degrees added to it on foot and in a vehicle.
    sign: f32,
    foot: f32,
    car: f32,
    players: bool,
    goal: Option<[f32; 2]>,
    blips: Vec<[f32; 2]>,
    hidden: Vec<u32>,
}

/// The part of the sharpest level around the player, in one picture.
struct Patch {
    map: Arc<Map>,
    /// Its first pixel, in the level's pixels.
    from: [i32; 2],
    side: i32,
    pixels: Vec<Pixel>,
}

/// A patch to make: its map, its middle and its side.
type Wanted = (Arc<Map>, [i32; 2], i32);

static SHOWN: Mutex<Option<(Arc<Map>, Arc<Setup>)>> = Mutex::new(None);
static PATCH: Mutex<Option<Arc<Patch>>> = Mutex::new(None);
/// The patch the reading thread makes next.
static WANTED: Mutex<Option<Wanted>> = Mutex::new(None);
static ASKED: Condvar = Condvar::new();
static READING: AtomicBool = AtomicBool::new(false);
static TRACK: Mutex<Track> = Mutex::new(Track::new());

fn held<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// `SetEngineMinimap`: `place and options \t icons \t GPS point \t hidden players`; empty: not shown any more.
/// False when the engine cannot draw it (no tiles on this PC): the resource then draws it itself.
pub(super) fn set(resource: &str, text: &str) -> bool {
    if text.is_empty() {
        stop(resource);
        return true;
    }
    let Some(setup) = parse(text) else { return false };
    let mut shown = held(&SHOWN);
    let map = match &*shown {
        Some((map, _)) if map.resource == resource => map.clone(),
        _ => {
            let Some(map) = map_of(resource) else { return false };
            Arc::new(map)
        }
    };
    let first = shown.is_none();
    *shown = Some((map, Arc::new(setup)));
    drop(shown);
    if first {
        tracing::info!(resource, "VIMP minimap: drawn by the engine, for each picture shown");
        viengine_gpu::overlay::minimap(Some(Arc::new(|w, h| picture(w, h, Instant::now()))));
    }
    true
}

/// The resource stopped, or turned its minimap off.
pub(super) fn stop(resource: &str) {
    let mut shown = held(&SHOWN);
    if shown.as_ref().is_some_and(|(map, _)| map.resource == resource) {
        *shown = None;
        drop(shown);
        viengine_gpu::overlay::minimap(None);
        *held(&PATCH) = None;
    }
}

fn numbers(text: &str) -> Option<Vec<f32>> {
    text.split_whitespace().map(|v| v.parse::<f32>().ok().filter(|v| v.is_finite())).collect()
}

fn parse(text: &str) -> Option<Setup> {
    let mut parts = text.split('\t');
    let a = numbers(parts.next()?)?;
    let &[x, y, w, h, zoom, sign, foot, car, players] = a.as_slice() else { return None };
    if !(0. ..1.).contains(&x) || !(0. ..1.).contains(&y) || w <= 0. || h <= 0. || x + w > 1.001 || y + h > 1.001 {
        return None;
    }
    let pairs = |t: Option<&str>| Some(numbers(t.unwrap_or(""))?.chunks_exact(2).map(|p| [p[0], p[1]]).collect::<Vec<_>>());
    let mut blips = pairs(parts.next())?;
    blips.truncate(512);
    let goal = pairs(parts.next())?.first().copied();
    let hidden = parts.next().unwrap_or("").split_whitespace().filter_map(|v| v.parse().ok()).collect();
    let sign = if sign < 0. { -1. } else { 1. };
    Some(Setup { area: [x, y, w, h], zoom: zoom.clamp(0.4, 8.), sign, foot, car, players: players != 0., goal, blips, hidden })
}

/// The levels of the resource's `tiles/tiles.txt`.
fn map_of(resource: &str) -> Option<Map> {
    let text = super::cache::read(resource, "tiles/tiles.txt")?;
    let levels = levels(&String::from_utf8_lossy(&text));
    (!levels.is_empty()).then(|| Map { resource: resource.to_owned(), levels })
}

fn levels(text: &str) -> Vec<Level> {
    let mut all: Vec<Level> = text
        .lines()
        .filter_map(|line| {
            let v = numbers(line)?;
            let &[level, cols, rows, ox, oy, upp] = v.as_slice() else { return None };
            ((0. ..16.).contains(&level) && (1. ..=512.).contains(&cols) && (1. ..=512.).contains(&rows) && upp > 0.)
                .then_some(Level { level: level as u32, cols: cols as i32, rows: rows as i32, origin: [ox, oy], upp })
        })
        .collect();
    all.sort_by_key(|l| l.level);
    all
}

// ---- The player's place and heading between two game frames ----

#[derive(Clone, Copy, Debug)]
struct Pose {
    at: Instant,
    place: [f32; 2],
    /// Counted on past a whole turn, so that going from one to the next never goes the long way round.
    heading: f32,
    car: bool,
}

struct Track {
    poses: VecDeque<Pose>,
    /// The time between two game frames, smoothed, in seconds.
    every: f32,
    /// Game frames in a row whose heading jumped.
    odd: u8,
}

impl Track {
    const fn new() -> Track {
        Track { poses: VecDeque::new(), every: 0.02, odd: 0 }
    }

    fn note(&mut self, at: Instant, place: [f32; 2], heading: f32, car: bool) {
        let Some(&last) = self.poses.back() else {
            return self.poses.push_back(Pose { at, place, heading, car });
        };
        let passed = at.saturating_duration_since(last.at).as_secs_f32();
        if passed < 0.001 {
            return;
        }
        if (place[0] - last.place[0]).hypot(place[1] - last.place[1]) > JUMP {
            self.poses.clear();
            return self.poses.push_back(Pose { at, place, heading, car });
        }
        // One wrong heading now and then: believed once it lasts.
        let mut turned = (heading - last.heading + PI).rem_euclid(TAU) - PI;
        if turned.abs() > PI / 2. && car == last.car && self.odd < 3 {
            self.odd += 1;
            turned = 0.;
        } else {
            self.odd = 0;
        }
        self.every += (passed.min(0.1) - self.every) * 0.08;
        self.poses.push_back(Pose { at, place, heading: last.heading + turned, car });
        while self.poses.len() > 12 {
            self.poses.pop_front();
        }
    }

    /// The pose shown at `now`: a little more than one game frame ago, so that there is nearly always a game
    /// frame on each side of it.
    fn shown(&self, now: Instant) -> Option<Pose> {
        let newest = *self.poses.back()?;
        let Some(then) = now.checked_sub(Duration::from_secs_f32((self.every * 1.4).clamp(0.006, 0.08))) else { return Some(newest) };
        if then >= newest.at {
            return Some(newest);
        }
        let Some(after) = self.poses.iter().position(|p| p.at > then).filter(|&i| i > 0) else { return self.poses.front().copied() };
        let (a, b) = (self.poses[after - 1], self.poses[after]);
        let t = then.duration_since(a.at).as_secs_f32() / b.at.duration_since(a.at).as_secs_f32().max(1e-6);
        let mix = |x: f32, y: f32| x + (y - x) * t;
        Some(Pose { at: then, place: [mix(a.place[0], b.place[0]), mix(a.place[1], b.place[1])], heading: mix(a.heading, b.heading), car: b.car })
    }
}

/// The player's place at this game frame. On the title's script thread.
pub(super) fn note(place: [f32; 2]) {
    if held(&SHOWN).is_none() {
        return;
    }
    let car = viengine_hle::vehicle::occupied_transform().map(|(_, heading)| heading);
    let Some(heading) = car.or_else(viengine_hle::vehicle::on_foot_heading) else { return };
    held(&TRACK).note(Instant::now(), place, heading, car.is_some());
}

// ---- The tiles ----

/// Asks the reading thread for a patch, in place of one it has not begun.
fn ask(map: &Arc<Map>, middle: [i32; 2], side: i32) {
    *held(&WANTED) = Some((map.clone(), middle, side));
    ASKED.notify_one();
    if !READING.swap(true, Ordering::AcqRel)
        && let Err(error) = std::thread::Builder::new().name("VIMP minimap".into()).spawn(reading)
    {
        READING.store(false, Ordering::Release);
        tracing::warn!(%error, "VIMP minimap: no thread to read its tiles");
    }
}

fn reading() {
    let mut tiles = Tiles::default();
    loop {
        let (map, middle, side) = {
            let mut wanted = held(&WANTED);
            loop {
                match wanted.take() {
                    Some(w) => break w,
                    None => wanted = ASKED.wait(wanted).unwrap_or_else(|e| e.into_inner()),
                }
            }
        };
        let patch = tiles.patch(&map, middle, side, &|level, x, y| {
            let file = super::cache::read(&map.resource, &format!("tiles/{level}_{x}_{y}.jpg"))?;
            viengine_hle::modules::pages::decode(&file).filter(|t| (t.0, t.1) == (TILE as usize, TILE as usize)).map(|t| t.2)
        });
        // Turned off meanwhile: nothing is kept.
        let still = held(&SHOWN).as_ref().is_some_and(|(m, _)| Arc::ptr_eq(m, &map));
        if still {
            *held(&PATCH) = Some(Arc::new(patch));
        }
    }
}

type Read<'a> = &'a dyn Fn(u32, i32, i32) -> Option<Vec<Pixel>>;
/// A decoded tile (`None`: there is none), and when it was last used.
type Tile = (Option<Arc<Vec<Pixel>>>, u64);

#[derive(Default)]
struct Tiles {
    of: Option<Arc<Map>>,
    tiles: HashMap<(u32, i32, i32), Tile>,
    used: u64,
}

impl Tiles {
    fn tile(&mut self, level: &Level, x: i32, y: i32, read: Read<'_>) -> Option<Arc<Vec<Pixel>>> {
        if !(0..level.cols).contains(&x) || !(0..level.rows).contains(&y) {
            return None;
        }
        self.used += 1;
        let used = self.used;
        let tile = self.tiles.entry((level.level, x, y)).or_insert_with(|| (read(level.level, x, y).map(Arc::new), used));
        tile.1 = used;
        tile.0.clone()
    }

    fn patch(&mut self, map: &Arc<Map>, middle: [i32; 2], side: i32, read: Read<'_>) -> Patch {
        if !self.of.as_ref().is_some_and(|m| Arc::ptr_eq(m, map)) {
            self.tiles.clear();
            self.of = Some(map.clone());
        }
        let from = [middle[0] - side / 2, middle[1] - side / 2];
        let mut pixels = vec![GROUND; (side * side) as usize];
        let (sharp, whole) = (*map.sharp(), map.levels[0]);
        for ty in from[1].div_euclid(TILE)..=(from[1] + side - 1).div_euclid(TILE) {
            for tx in from[0].div_euclid(TILE)..=(from[0] + side - 1).div_euclid(TILE) {
                // The part of the patch this tile covers, in the level's pixels.
                let (x0, x1) = ((tx * TILE).max(from[0]), ((tx + 1) * TILE).min(from[0] + side));
                let (y0, y1) = ((ty * TILE).max(from[1]), ((ty + 1) * TILE).min(from[1] + side));
                if let Some(tile) = self.tile(&sharp, tx, ty, read) {
                    for y in y0..y1 {
                        let to = ((y - from[1]) * side + x0 - from[0]) as usize;
                        let at = ((y - ty * TILE) * TILE + x0 - tx * TILE) as usize;
                        let n = (x1 - x0) as usize;
                        pixels[to..to + n].copy_from_slice(&tile[at..at + n]);
                    }
                } else if whole != sharp {
                    // No sharp tile there: the whole-map level, larger.
                    let k = sharp.upp / whole.upp;
                    for y in y0..y1 {
                        let wy = (whole.origin[1] + (y as f32 + 0.5 - sharp.origin[1]) * k).floor() as i32;
                        for x in x0..x1 {
                            let wx = (whole.origin[0] + (x as f32 + 0.5 - sharp.origin[0]) * k).floor() as i32;
                            if let Some(tile) = self.tile(&whole, wx.div_euclid(TILE), wy.div_euclid(TILE), read) {
                                pixels[((y - from[1]) * side + x - from[0]) as usize] = tile[(wy.rem_euclid(TILE) * TILE + wx.rem_euclid(TILE)) as usize];
                            }
                        }
                    }
                }
            }
        }
        while self.tiles.len() > KEPT + (whole.cols * whole.rows).min(16) as usize {
            let Some(oldest) = self.tiles.iter().min_by_key(|(_, t)| t.1).map(|(k, _)| *k) else { break };
            self.tiles.remove(&oldest);
        }
        Patch { map: map.clone(), from, side, pixels }
    }
}

// ---- The picture ----

/// The minimap for one shown picture of `w` x `h`.
fn picture(w: u32, h: u32, now: Instant) -> Option<SceneTile> {
    if super::rules::allowed("vimp_minimap") == Some(false) || super::lua::pause_open() || !viengine_hle::modules::vi_loading::in_world() {
        return None;
    }
    let (map, setup) = held(&SHOWN).clone()?;
    let pose = held(&TRACK).shown(now)?;
    let others = if setup.players { others(now, &setup.hidden) } else { vec![] };
    // The window's shape: the picture is stretched to it.
    let screen = viengine_gpu::overlay::loading_client().filter(|s| s[0] > 0 && s[1] > 0).unwrap_or([w, h]);
    let patch = held(&PATCH).clone().filter(|p| Arc::ptr_eq(&p.map, &map));
    // A new patch before this one's edge comes into view.
    let reach = reach(&setup, screen);
    let me = map.sharp().pixel(pose.place).map(|v| v as i32);
    let side = (2 * reach + 512).clamp(1024, 4096);
    let near = patch.as_ref().is_some_and(|p| (0..2).all(|i| (me[i] - p.from[i] - p.side / 2).abs() <= p.side / 2 - reach - 60));
    if !near {
        // One at a time: the thread may still be at the last.
        static LAST: Mutex<Option<Instant>> = Mutex::new(None);
        let mut last = held(&LAST);
        if last.is_none_or(|at| now.saturating_duration_since(at) > Duration::from_millis(250)) {
            *last = Some(now);
            ask(&map, me, side);
        }
    }
    paint([w, h], screen.map(|v| v as f32), &map, &setup, patch.as_deref(), pose, &others)
}

/// The other players' places; the last known ones while the network's thread holds them.
fn others(now: Instant, hidden: &[u32]) -> Vec<[f32; 2]> {
    static LAST: Mutex<Vec<[f32; 2]>> = Mutex::new(Vec::new());
    let mut last = held(&LAST);
    if let Some(players) = super::network::try_players(now) {
        *last = players.iter().filter(|p| !hidden.contains(&p.player_id)).map(|p| [p.position[0], p.position[1]]).collect();
    }
    last.clone()
}

/// How far from the player the map is seen when turned, in the sharpest level's pixels.
fn reach(setup: &Setup, screen: [u32; 2]) -> i32 {
    let (w, h) = (setup.area[2] * screen[0] as f32, setup.area[3] * screen[1] as f32);
    (w.hypot(h) / 2. / (setup.zoom * screen[1] as f32 / 1440.)) as i32 + 4
}

/// `colour` over `under`, `cover` (0 to 1) of it.
fn over(under: &mut Pixel, colour: Pixel, cover: f32) {
    let a = f32::from(colour[3]) / 255. * cover.clamp(0., 1.);
    let below = f32::from(under[3]) / 255. * (1. - a);
    let whole = a + below;
    if whole <= 0. {
        return;
    }
    for i in 0..3 {
        under[i] = ((f32::from(colour[i]) * a + f32::from(under[i]) * below) / whole + 0.5) as u8;
    }
    under[3] = (whole * 255. + 0.5) as u8;
}

/// The patch between its pixels, at `x`, `y` in 1/65536 of a pixel.
fn sample(patch: &Patch, x: i64, y: i64) -> Pixel {
    let (ix, iy) = ((x >> 16) as i32, (y >> 16) as i32);
    if ix < 0 || iy < 0 || ix + 1 >= patch.side || iy + 1 >= patch.side {
        return GROUND;
    }
    let at = (iy * patch.side + ix) as usize;
    let below = at + patch.side as usize;
    let (fx, fy) = ((x >> 8 & 255) as u32, (y >> 8 & 255) as u32);
    let (top, low) = (&patch.pixels[at..at + 2], &patch.pixels[below..below + 2]);
    let (a, b, c, d) = ((256 - fx) * (256 - fy), fx * (256 - fy), (256 - fx) * fy, fx * fy);
    let mix = |i: usize| ((u32::from(top[0][i]) * a + u32::from(top[1][i]) * b + u32::from(low[0][i]) * c + u32::from(low[1][i]) * d) >> 16) as u8;
    [mix(0), mix(1), mix(2), 255]
}

/// What is painted: pixels of the output, and the screen's pixels each covers.
struct Canvas {
    size: [i32; 2],
    /// The screen's place of its first pixel, and the screen pixels one of its own covers.
    from: [f32; 2],
    step: [f32; 2],
    /// The map's box on the screen (x0, y0, x1, y1) and the roundness of its corners.
    bounds: [f32; 4],
    round: f32,
    pixels: Vec<Pixel>,
}

impl Canvas {
    /// How far outside the box a place of the screen is (negative inside).
    fn outside(&self, x: f32, y: f32) -> f32 {
        let [x0, y0, x1, y1] = self.bounds;
        let dx = (x - (x0 + x1) / 2.).abs() - (x1 - x0) / 2. + self.round;
        let dy = (y - (y0 + y1) / 2.).abs() - (y1 - y0) / 2. + self.round;
        dx.max(0.).hypot(dy.max(0.)) + dx.max(dy).min(0.) - self.round
    }

    /// Paints the pixels within `far` of a place of the screen: `paint` gives the colour and how much of it there.
    fn around(&mut self, at: [f32; 2], far: f32, paint: impl Fn(f32, f32) -> (Pixel, f32)) {
        let ends = |i: usize| {
            let a = ((at[i] - far - self.from[i]) / self.step[i]).floor() as i32;
            let b = ((at[i] + far - self.from[i]) / self.step[i]).ceil() as i32;
            a.max(0)..b.min(self.size[i])
        };
        let (rows, columns) = (ends(1), ends(0));
        for row in rows {
            for col in columns.clone() {
                let x = self.from[0] + (col as f32 + 0.5) * self.step[0];
                let y = self.from[1] + (row as f32 + 0.5) * self.step[1];
                let (colour, cover) = paint(x - at[0], y - at[1]);
                if cover > 0. {
                    over(&mut self.pixels[(row * self.size[0] + col) as usize], colour, cover);
                }
            }
        }
    }

    fn disc(&mut self, at: [f32; 2], across: f32, colour: Pixel) {
        let r = across / 2.;
        self.around(at, r + 1., |x, y| (colour, r + 0.5 - x.hypot(y)));
    }

    fn dot(&mut self, at: [f32; 2], across: f32, colour: Pixel, ring: Pixel) {
        self.disc(at, across + 4., ring);
        self.disc(at, across, colour);
    }
}

fn paint(output: [u32; 2], screen: [f32; 2], map: &Map, setup: &Setup, patch: Option<&Patch>, pose: Pose, others: &[[f32; 2]]) -> Option<SceneTile> {
    let k = screen[1] / 1440.;
    let step = [screen[0] / output[0] as f32, screen[1] / output[1] as f32];
    let [x, y, w, h] = setup.area;
    let bounds = [x * screen[0], y * screen[1], (x + w) * screen[0], (y + h) * screen[1]];
    let shade = SHADE * k;
    let first: [i32; 2] = std::array::from_fn(|i| (((bounds[i] - shade) / step[i]) as i32).max(0));
    let last: [i32; 2] = std::array::from_fn(|i| (((bounds[i + 2] + shade) / step[i]).ceil() as i32).min(output[i] as i32));
    let size = [last[0] - first[0], last[1] - first[1]];
    if size[0] <= 0 || size[1] <= 0 {
        return None;
    }
    let mut canvas = Canvas {
        size,
        from: [first[0] as f32 * step[0], first[1] as f32 * step[1]],
        step,
        bounds,
        round: 8. / 745. * screen[1],
        pixels: vec![[0; 4]; (size[0] * size[1]) as usize],
    };
    let middle = [(bounds[0] + bounds[2]) / 2., (bounds[1] + bounds[3]) / 2.];
    // The map turns the other way: where the player looks is up.
    let angle = -(setup.sign * pose.heading + (if pose.car { setup.car } else { setup.foot }).to_radians());
    let (sin, cos) = angle.sin_cos();
    let level = map.sharp();
    let scale = setup.zoom * k; // the screen's pixels for one of the level's
    let me = level.pixel(pose.place);

    // The map itself. Its artwork alone is 2 pixels off north (seen in game, maps.lua); players and icons are not.
    let unit = |v: f32| (f64::from(v) * 65536.) as i64;
    let (ax, ay) = (unit(cos * step[0] / scale), unit(-sin * step[0] / scale));
    let start = patch.map(|p| [me[0] - p.from[0] as f32 - 0.5, me[1] + 2. / setup.zoom - p.from[1] as f32 - 0.5]);
    for row in 0..size[1] {
        let sy = canvas.from[1] + (row as f32 + 0.5) * step[1];
        let (rx, ry) = (canvas.from[0] + 0.5 * step[0] - middle[0], sy - middle[1]);
        let (mut u, mut v) = start.map_or((0, 0), |s| (unit(s[0] + (rx * cos + ry * sin) / scale), unit(s[1] + (ry * cos - rx * sin) / scale)));
        // Far enough from the corners and the edges, a pixel is wholly the map's.
        let plain = sy > bounds[1] + canvas.round + 1. && sy < bounds[3] - canvas.round - 1.;
        for col in 0..size[0] {
            let sx = canvas.from[0] + (col as f32 + 0.5) * step[0];
            let colour = |u, v| patch.map_or(GROUND, |p| sample(p, u, v));
            let pixel = (row * size[0] + col) as usize;
            if plain && sx > bounds[0] + 1. && sx < bounds[2] - 1. {
                canvas.pixels[pixel] = colour(u, v);
            } else {
                let out = canvas.outside(sx, sy);
                if out < shade {
                    let dark = (1. - out.max(0.) / shade).powi(2);
                    let mut p = [0, 0, 8, (120. * dark) as u8];
                    if out < 0.5 {
                        over(&mut p, colour(u, v), 0.5 - out);
                    }
                    canvas.pixels[pixel] = p;
                }
            }
            u += ax;
            v += ay;
        }
    }

    let edge = [0.004 * screen[0], 0.007 * screen[1]];
    let place = |at: [f32; 2]| {
        let p = level.pixel(at);
        let (dx, dy) = ((p[0] - me[0]) * scale, (p[1] - me[1]) * scale);
        let s = [middle[0] + dx * cos - dy * sin, middle[1] + dx * sin + dy * cos];
        let inside = (0..2).all(|i| s[i] >= bounds[i] + edge[i] && s[i] <= bounds[i + 2] - edge[i]);
        (s, inside)
    };
    // The GPS point: a line of small dots to it, and the point once in view.
    if let Some(goal) = setup.goal {
        let (end, seen) = place(goal);
        let (dx, dy) = (end[0] - middle[0], end[1] - middle[1]);
        let far = dx.hypot(dy);
        let gap = 10. * k;
        // Counted from the point, not from the player: the dots stay on the ground and go by.
        let mut d = far.rem_euclid(gap);
        while d < far {
            let at = [middle[0] + dx / far * d, middle[1] + dy / far * d];
            if canvas.outside(at[0], at[1]) > -edge[1] {
                break;
            }
            canvas.disc(at, 6. * k, TRACE);
            d += gap;
        }
        if seen {
            canvas.dot(end, 13. * k, PURPLE, WHITE);
        }
    }
    for &blip in &setup.blips {
        if let (at, true) = place(blip) {
            canvas.dot(at, 8. * k, [176, 132, 255, 255], [30, 12, 40, 235]);
        }
    }
    for &player in others {
        if let (at, true) = place(player) {
            canvas.dot(at, 10. * k, WHITE, PURPLE);
        }
    }
    // This player: a pink dot in the middle, with its light.
    let light = 17. * k;
    canvas.around(middle, light, |x, y| {
        let t = (1. - x.hypot(y) / light).clamp(0., 1.);
        ([84, 200, 255, 190], t * t * (3. - 2. * t))
    });
    canvas.dot(middle, 15. * k, [255, 92, 190, 255], [255, 255, 255, 235]);
    // "N" on the box's edge, where north is.
    let (nx, ny) = (sin, -cos);
    let margin = 15. * k;
    let t = (((bounds[2] - bounds[0]) / 2. - margin) / nx.abs().max(1e-6)).min(((bounds[3] - bounds[1]) / 2. - margin) / ny.abs().max(1e-6));
    let north = [middle[0] + nx * t, middle[1] + ny * t];
    canvas.disc(north, 22. * k, [8, 8, 12, 255]);
    letter(&mut canvas, north, 16. * k);

    Some(SceneTile { origin: (first[0] as u32, first[1] as u32), size: (size[0] as u32, size[1] as u32), pixels: canvas.pixels })
}

/// The "N", `height` screen pixels high, its middle at `at`.
fn letter(canvas: &mut Canvas, at: [f32; 2], height: f32) {
    // Drawn once, large; made smaller where it is put, so that it glides too.
    const SIDE: usize = 64;
    static LETTER: OnceLock<Vec<u8>> = OnceLock::new();
    let letter = LETTER.get_or_init(|| viengine_hle::modules::pages::title_cover("N", (SIDE, SIDE), 48).unwrap_or_default());
    if letter.len() != SIDE * SIDE {
        return;
    }
    let k = 48. / height; // the letter's pixels for one of the screen's
    let n = (k.ceil() as i32).clamp(1, 6);
    canvas.around(at, height * 0.7, |x, y| {
        let mut sum = 0u32;
        for j in 0..n {
            for i in 0..n {
                let u = (x * k + SIDE as f32 / 2. + ((i as f32 + 0.5) / n as f32 - 0.5) * k).floor() as i32;
                let v = (y * k + SIDE as f32 / 2. + ((j as f32 + 0.5) / n as f32 - 0.5) * k).floor() as i32;
                if (0..SIDE as i32).contains(&u) && (0..SIDE as i32).contains(&v) {
                    sum += u32::from(letter[v as usize * SIDE + u as usize]);
                }
            }
        }
        ([255, 240, 250, 255], sum as f32 / (n * n * 255) as f32)
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    const TEXT: &str = "0 3 4 862.9 888.4 12.0\r\n2 10 13 3451.6 3553.6 3.0\r\n1 5 7 1725.8 1776.8 6.0\r\n";

    fn map() -> Arc<Map> {
        Arc::new(Map { resource: "VIMPMaps".into(), levels: levels(TEXT) })
    }
    fn setup() -> Setup {
        parse("0.02 0.75 0.127 0.1436 1.6 -1 0 0 1\t100 100\t0 900\t7").unwrap()
    }
    fn pose(place: [f32; 2], heading: f32) -> Pose {
        Pose { at: Instant::now(), place, heading, car: false }
    }
    /// The colour of a level's pixel: where it is can be read back.
    fn colour(x: i32, y: i32) -> Pixel {
        [(x / 8 % 256) as u8, (y / 8 % 256) as u8, 0, 255]
    }

    #[test]
    fn what_the_resource_says_is_read() {
        let s = setup();
        assert_eq!((s.zoom, s.sign, s.players), (1.6, -1., true));
        assert_eq!((s.blips.as_slice(), s.goal, s.hidden.as_slice()), (&[[100., 100.]][..], Some([0., 900.]), &[7][..]));
        assert!(parse("0.02 0.75 0.127 0.1436 1.6 -1 0 0 1\t\t\t").is_some_and(|s| s.goal.is_none() && s.blips.is_empty()));
        assert!(parse("2 0 1 1 1 1 0 0 1").is_none() && parse("nan 0 1 1 1 1 0 0 1").is_none() && parse("x").is_none());
        let l = levels(TEXT);
        assert_eq!(l.iter().map(|l| l.level).collect::<Vec<_>>(), [0, 1, 2]);
    }

    /// 45 game frames a second under 140 pictures: every picture moves, by nearly the same.
    #[test]
    fn the_map_glides_between_two_game_frames() {
        let mut track = Track::new();
        let start = Instant::now() + Duration::from_secs(1);
        let (mut next, mut frame) = (0., 0);
        let mut moves = vec![];
        let mut before: Option<Pose> = None;
        for picture in 0..280 {
            let t = f64::from(picture) / 140.;
            while next <= t {
                track.note(start + Duration::from_secs_f64(next), [30. * next as f32, 0.], (2. * next as f32).rem_euclid(TAU), true);
                frame += 1;
                next = f64::from(frame) / 45. + if frame % 2 == 0 { 0.003 } else { 0. };
            }
            let now = track.shown(start + Duration::from_secs_f64(t)).unwrap();
            if let Some(b) = before.filter(|_| picture > 100) {
                moves.push((now.place[0] - b.place[0], now.heading - b.heading));
            }
            before = Some(now);
        }
        let even = 30. / 140.;
        assert!(moves.iter().all(|m| (m.0 - even).abs() < even * 0.1), "{moves:?}");
        assert!(moves.iter().all(|m| (m.1 - 2. / 140.).abs() < 0.002), "{moves:?}");
    }

    #[test]
    fn a_wrong_heading_is_not_believed_at_once_and_a_teleport_is() {
        let mut track = Track::new();
        let t0 = Instant::now() + Duration::from_secs(1);
        let at = |i: u64| t0 + Duration::from_millis(20 * i);
        for i in 0..5 {
            track.note(at(i), [0., 0.], 1., false);
        }
        track.note(at(5), [0., 0.], 1. + PI, false);
        track.note(at(6), [0., 0.], 1., false);
        assert!((track.poses.back().unwrap().heading - 1.).abs() < 1e-5);
        for i in 7..12 {
            track.note(at(i), [0., 0.], 1. + PI, false);
        }
        assert!((track.poses.back().unwrap().heading - 1.).abs() > 3.);
        track.note(at(12), [500., 0.], 1., false);
        assert_eq!(track.shown(at(12)).unwrap().place, [500., 0.]);
    }

    #[test]
    fn the_patch_is_the_tiles_side_by_side_and_the_whole_map_where_one_lacks() {
        let map = map();
        let mut tiles = Tiles::default();
        let read = |level: u32, tx: i32, ty: i32| {
            if level == 2 && (tx, ty) == (6, 6) {
                return None;
            }
            Some((0..TILE * TILE).map(|i| if level == 2 { colour(tx * TILE + i % TILE, ty * TILE + i / TILE) } else { [9, 9, 9, 255] }).collect())
        };
        let patch = tiles.patch(&map, [3500, 3500], 1024, &read);
        let at = |x: i32, y: i32| patch.pixels[((y - patch.from[1]) * 1024 + x - patch.from[0]) as usize];
        assert_eq!((patch.from, at(3583, 3500)), ([2988, 2988], [9, 9, 9, 255]));
        assert_eq!((at(3583, 3071), at(3584, 3600), at(2990, 2990)), (colour(3583, 3071), colour(3584, 3600), colour(2990, 2990)));
        // Past the map's edge: the ground.
        assert!(tiles.patch(&map, [0, 0], 1024, &read).pixels[0] == GROUND);
        assert!(tiles.tiles.len() <= KEPT + 12);
    }

    #[test]
    fn where_the_player_looks_is_up() {
        let map = map();
        let s = Setup { goal: None, blips: vec![], players: false, ..setup() };
        // North of the player red, the rest green.
        let me = map.sharp().pixel([0., 0.]);
        let from = me.map(|v| v as i32 - 512);
        let pixels = (0..1024 * 1024).map(|i| if i / 1024 < 512 { [255, 0, 0, 255] } else { [0, 255, 0, 255] }).collect();
        let patch = Patch { map: map.clone(), from, side: 1024, pixels };
        let seen = |heading: f32, x: f32, y: f32| {
            let t = paint([2560, 1440], [2560., 1440.], &map, &s, Some(&patch), pose([0., 0.], heading), &[]).unwrap();
            // A place of the box, 0 to 1.
            let px = ((0.02 + 0.127 * x) * 2560.) as u32 - t.origin.0;
            let py = ((0.75 + 0.1436 * y) * 1440.) as u32 - t.origin.1;
            t.pixels[(py * t.size.0 + px) as usize]
        };
        let (red, green) = ([255, 0, 0, 255], [0, 255, 0, 255]);
        assert_eq!((seen(0., 0.3, 0.2), seen(0., 0.3, 0.8)), (red, green));
        assert_eq!((seen(PI, 0.3, 0.2), seen(PI, 0.3, 0.8)), (green, red));
        // Heading a quarter turn counter-clockwise (west): north is on the right.
        assert_eq!((seen(PI / 2., 0.15, 0.5), seen(PI / 2., 0.8, 0.5)), (green, red));
        // Outside the box's rounded corner: only its shade.
        assert_eq!(seen(0., 0., 0.)[0], 0);
    }

    #[test]
    fn a_stretched_window_keeps_the_dots_round() {
        let map = map();
        let s = Setup { goal: None, blips: vec![], players: false, ..setup() };
        let t = paint([2560, 1440], [3440., 1440.], &map, &s, None, pose([0., 0.], 0.), &[]).unwrap();
        let pink = |p: &Pixel| p[0] > 240 && p[1] < 130 && p[2] > 150;
        let wide = t.pixels.chunks(t.size.0 as usize).map(|r| r.iter().filter(|p| pink(p)).count()).max().unwrap() as f32;
        let high = t.pixels.chunks(t.size.0 as usize).filter(|r| r.iter().any(pink)).count() as f32;
        assert!((wide * 3440. / 2560. / high - 1.).abs() < 0.2, "{wide} {high}");
    }

    /// What it costs the presenting thread (`--ignored --nocapture`), and a picture of it to look at.
    #[test]
    #[ignore]
    fn minimap_engine_cost() {
        let map = map();
        let dir = std::env::var("VI_TILES").ok();
        let read = |level: u32, x: i32, y: i32| {
            let file = std::fs::read(format!("{}/{level}_{x}_{y}.jpg", dir.as_ref()?)).ok()?;
            viengine_hle::modules::pages::decode(&file).map(|t| t.2)
        };
        let place = [-700., 300.];
        let s = Setup { goal: Some([-400., 900.]), blips: vec![[-650., 330.]], ..setup() };
        let began = Instant::now();
        let patch = Tiles::default().patch(&map, map.sharp().pixel(place).map(|v| v as i32), 1024, &read);
        println!("patch: {:?}", began.elapsed());
        for out in [[2560u32, 1440u32], [3840, 2160]] {
            let began = Instant::now();
            let mut tile = None;
            for i in 0..100 {
                tile = paint(out, out.map(|v| v as f32), &map, &s, Some(&patch), pose(place, 0.6 + i as f32 * 0.0001), &[[-740., 280.]]);
            }
            println!("{out:?}: {:?} a picture", began.elapsed() / 100);
            if let (Some(t), Ok(to)) = (tile, std::env::var("VI_MINIMAP_OUT")) {
                // A .bmp: 32 bits, rows from the top.
                let (w, h) = t.size;
                let mut file = b"BM".to_vec();
                for v in [54 + w * h * 4, 0, 54, 40, w, h.wrapping_neg(), 1 | 32 << 16, 0, w * h * 4, 2835, 2835, 0, 0] {
                    file.extend(v.to_le_bytes());
                }
                for p in &t.pixels {
                    let mut under = [120, 130, 110, 255];
                    over(&mut under, *p, 1.);
                    file.extend([under[2], under[1], under[0], 255]);
                }
                std::fs::write(format!("{to}/minimap-{}.bmp", out[1]), file).unwrap();
            }
        }
    }
}
