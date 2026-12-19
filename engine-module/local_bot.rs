//! Opt-in local rehearsal. Both sockets always use the fixed loopback endpoint.
use super::*;
use crate::multiplayer::replica::{GROUNDED, SEATED};
use crate::multiplayer::sync::{FullState, PlayerSnapshot, Vec3, VehicleSeatRole};

pub(super) const ADDRESS: &str = "127.0.0.1:49879";

fn start_key() -> Option<bool> {
    use windows_sys::Win32::UI::{
        Input::KeyboardAndMouse::{GetAsyncKeyState, VK_B, VK_CONTROL},
        WindowsAndMessaging::{GetForegroundWindow, GetWindowThreadProcessId},
    };
    let mut pid = 0;
    // SAFETY: foreground ownership is checked before querying either key.
    unsafe {
        GetWindowThreadProcessId(GetForegroundWindow(), &mut pid);
        if pid != std::process::id() {
            return None;
        }
        Some(GetAsyncKeyState(VK_CONTROL as i32) < 0 && GetAsyncKeyState(VK_B as i32) < 0)
    }
}

fn start_pressed(armed: &mut bool, key: Option<bool>) -> bool {
    let pressed = *armed && key == Some(true);
    *armed = key == Some(false);
    pressed
}

#[test]
fn manual_rehearsal_gate() {
    let mut armed = false;
    for (state, expected) in [
        (Some(true), false),
        (Some(false), false),
        (None, false),
        (Some(true), false),
        (Some(false), false),
        (Some(true), true),
        (Some(true), false),
        (Some(false), false),
        (Some(true), true),
    ] {
        assert_eq!(start_pressed(&mut armed, state), expected);
    }
}

pub(super) fn start(
    address: &str,
    identity: &str,
    stop: Arc<AtomicBool>,
) -> Option<JoinHandle<()>> {
    if address != ADDRESS || std::env::var("VIENGINE_LOCAL_BOT").as_deref() != Ok("1") {
        return None;
    }
    let key = identity.to_owned();
    thread::Builder::new()
        .name("local-rehearsal".into())
        .spawn(move || {
            let mut armed = false;
            tracing::info!("VIMPBot: waiting for Ctrl+B");
            while !stop.load(Ordering::Acquire) {
                if start_pressed(&mut armed, start_key()) {
                    if !LOCAL_PLAYER_ID_VALID.load(Ordering::Acquire)
                        || crate::multiplayer::characters::flying()
                        || !SHOW_PLAYERS.load(Ordering::Acquire)
                        || !crate::multiplayer::local_player_sample()
                            .is_some_and(|p| matches!(p.seat, viengine_hle::vehicle::Seat::None))
                    {
                        tracing::warn!("VIMPBot: start requires a connected player on foot");
                        continue;
                    }
                    let id = LOCAL_PLAYER_ID.load(Ordering::Acquire);
                    if let Err(e) = cycle(&key, id, &stop) {
                        tracing::warn!(error=%e, "Local rehearsal interrupted");
                    }
                    tracing::info!("VIMPBot: waiting for Ctrl+B");
                }
                thread::park_timeout(Duration::from_millis(30));
            }
        })
        .map_err(|e| tracing::warn!(%e,"Local rehearsal unavailable"))
        .ok()
}

/// A place from the first player's: metres to the right and forward.
fn beside(anchor: &RemotePlayerSnapshot, x: f32, y: f32) -> [f32; 3] {
    let (s, c) = anchor.heading.sin_cos();
    [anchor.position[0] + c * x - s * y, anchor.position[1] + s * x + c * y, anchor.position[2]]
}
/// Where its vehicle waits, where it is left, and the driver's door there.
const WAITS: [f32; 2] = [6., 12.];
const LEFT: [f32; 2] = [-10., 6.];
const DOOR: [f32; 2] = [-7.9, 6.];
fn car_heading(anchor: &RemotePlayerSnapshot) -> f32 {
    (anchor.heading + std::f32::consts::FRAC_PI_2).rem_euclid(std::f32::consts::TAU)
}

/// `length` metres from a stand to a stand: how far and how fast after `t` seconds.
fn stretch(t: f32, length: f32, speed: f32, gain: f32) -> (f32, f32) {
    let (ramp, end) = (speed / gain, length / speed + speed / gain);
    let t = t.clamp(0., end);
    if t < ramp {
        (0.5 * gain * t * t, gain * t)
    } else if t < end - ramp {
        (0.5 * gain * ramp * ramp + speed * (t - ramp), speed)
    } else {
        (length - 0.5 * gain * (end - t) * (end - t), gain * (end - t))
    }
}

/// What it does `t` seconds in, told whole, as a real game does.
pub(in crate::multiplayer) fn pose(anchor: &RemotePlayerSnapshot, t: f32, model: u64) -> (&'static str, PlayerSnapshot) {
    use std::f32::consts::{FRAC_PI_2, PI};
    // On foot it walks, runs and stops as a body can. Its drive: 10 m straight, a quarter turn
    // to the left 6 m wide, then it parks.
    let quarter = 6. * FRAC_PI_2;
    // Right, forward, speed and heading, from the first player's place and heading.
    let (label, x, y, speed, way, driving) = match t {
        t if t < 3. => ("idle", 0., 6., 0., PI, false),
        t if t < 9. => {
            let (d, v) = stretch(t - 3., 6., 1.5, 2.);
            ("walk", -d, 6., v, FRAC_PI_2, false)
        }
        t if t < 13.5 => {
            let (d, v) = stretch(t - 9., 12., 4., 3.);
            ("run", d - 6., 6., v, -FRAC_PI_2, false)
        }
        t if t < 17. => {
            let (d, v) = stretch(t - 13.5, 3.6, 1.5, 2.);
            ("turn", 6., 6. + d, v, 0., false)
        }
        t if t < 27. => ("driver", WAITS[0], WAITS[1], 0., FRAC_PI_2, true),
        t if t < 33. => {
            let (d, v) = stretch(t - 27., 10. + quarter, 5., 2.5);
            let a = ((d - 10.) / 6.).max(0.);
            ("drive", WAITS[0] - d.min(10.) - 6. * a.sin(), 6. + 6. * a.cos(), v, FRAC_PI_2 + a, true)
        }
        t if t < 35. => ("park", LEFT[0], LEFT[1], 0., PI, true),
        t if t < 40. => ("exit", DOOR[0], DOOR[1], 0., PI, false),
        t => {
            let (d, v) = stretch(t - 40., -DOOR[0], 1.5, 2.);
            ("return", DOOR[0] + d, DOOR[1], v, -FRAC_PI_2, false)
        }
    };
    let [px, py, z] = beside(anchor, x, y);
    let heading = anchor.heading + way;
    let (vx, vy) = (-heading.sin() * speed, heading.cos() * speed);
    let mut p = PlayerSnapshot::default();
    p.heading = Some(heading.rem_euclid(std::f32::consts::TAU));
    p.seat_role = driving.then_some(VehicleSeatRole::Driver);
    p.transform.position = Some(Vec3 {
        x: px,
        y: py,
        z,
    });
    p.transform.velocity = Some(Vec3 {
        x: vx,
        y: vy,
        z: 0.,
    });
    p.full = Some(FullState {
        at_ms: 1 + (t.max(0.) * 1000.) as u64,
        health: 200,
        vehicle: if driving { model } else { 0 },
        flags: GROUNDED | if driving { SEATED } else { 0 },
        heading: p.heading,
        velocity: p.transform.velocity,
        ..FullState::default()
    });
    (label, p)
}

pub(super) fn cycle(key: &str, id: u32, stop: &AtomicBool) -> Result<()> {
    let (_lobby, mut game, remote) = join_with_id("VIMPBot", key)?;
    struct Session;
    impl Drop for Session {
        fn drop(&mut self) {
            REHEARSAL_ID.store(0, Ordering::Release);
        }
    }
    let _session = Session;
    REHEARSAL_ID.store(u64::from(remote) + 1, Ordering::Release);
    let mut seq = HashMap::new();
    let mut origin = None;
    let model = crate::multiplayer::calls::ask("carmodel", "sultan")
        .and_then(|v| v.parse::<i64>().ok())
        .map_or_else(|| crate::multiplayer::calls::model_key("sultan"), |v| v as u64);
    let mut last = "";
    let mut next = Instant::now();
    while !stop.load(Ordering::Acquire)
        && LOCAL_PLAYER_ID_VALID.load(Ordering::Acquire)
        && LOCAL_PLAYER_ID.load(Ordering::Acquire) == id
        && SHOW_PLAYERS.load(Ordering::Acquire)
    {
        let line = game.expect("POS\t")?;
        let fields: Vec<_> = line.split('\t').collect();
        if fields.get(1).and_then(|v| v.parse::<u32>().ok()) != Some(id) {
            continue;
        }
        let Some(p) = parse_remote_player(&fields, &mut seq)? else {
            continue;
        };
        let now = Instant::now();
        if now < next {
            continue;
        }
        next = now + Duration::from_millis(45);
        if origin.is_none() {
            // Its vehicle stands there first: it walks to it and gets in, as a player would.
            let [x, y, z] = beside(&p, WAITS[0], WAITS[1]);
            game.send(&format!("VEH\t{model}\t{x:.3}\t{y:.3}\t{z:.3}\t{:.3}\n", car_heading(&p)))?;
        }
        let (anchor, start) = origin.get_or_insert((p, now));
        let elapsed = now.duration_since(*start).as_secs_f32();
        if elapsed >= 47. {
            let [x, y, z] = beside(anchor, LEFT[0], LEFT[1]);
            game.send(&format!("VEHDEL\t{x:.3}\t{y:.3}\t{z:.3}\n"))?;
            thread::sleep(Duration::from_millis(300));
            break;
        }
        let (phase, sample) = pose(anchor, elapsed, model);
        if last != phase {
            tracing::info!(phase, "Local rehearsal: VIMPBot");
            last = phase;
        }
        game.send(&encode_player_snapshot(&sample).context("invalid rehearsal pose")?)?;
    }
    Ok(())
}

pub(super) struct Peer(TcpStream, SecureChannel, Vec<u8>, Vec<u8>);
impl Peer {
    pub(super) fn expect(&mut self, tag: &str) -> Result<String> {
        let until = Instant::now() + Duration::from_secs(5);
        while Instant::now() < until {
            self.1.open(&mut self.2, &mut self.3)?;
            while let Some(i) = self.3.iter().position(|b| *b == b'\n') {
                let msg = String::from_utf8(self.3.drain(..=i).collect())?;
                if msg.starts_with(tag) {
                    return Ok(msg.trim_end().to_owned());
                }
                if msg.starts_with("KICK") || msg.starts_with("GAMEFAIL") {
                    bail!("local session refused")
                }
            }
            let mut buf = [0; 8192];
            if self.2.len() + self.3.len() > MAX_PLAIN_BUFFER {
                bail!("local buffer full")
            }
            let n = self.0.read(&mut buf)?;
            if n == 0 {
                bail!("EOF before {tag}")
            }
            self.2.extend_from_slice(&buf[..n]);
        }
        bail!("Timed out waiting for {tag}")
    }
    pub(super) fn send(&mut self, msg: &str) -> Result<()> {
        self.1.send(&mut self.0, msg.as_bytes())
    }
}
#[cfg(test)]
pub(super) fn join(name: &str, key: &str) -> Result<(Peer, Peer)> {
    let (l, g, _) = join_with_id(name, key)?;
    Ok((l, g))
}
pub(super) fn join_with_id(name: &str, key: &str) -> Result<(Peer, Peer, u32)> {
    let (lobby, session) = join_lobby(name, key)?;
    let (game, id) = join_game(&session, key)?;
    Ok((lobby, game, id))
}
pub(super) fn join_lobby(name: &str, key: &str) -> Result<(Peer, String)> {
    let mut s = TcpStream::connect_timeout(&ADDRESS.parse()?, CONNECT_TIMEOUT)?;
    s.set_write_timeout(Some(CONNECT_TIMEOUT))?;
    s.set_read_timeout(Some(Duration::from_secs(4)))?;
    let (sec, pending) = SecureChannel::client_handshake(&mut s, key)?;
    let mut lobby = Peer(s, sec, pending, vec![]);
    lobby.send(&format!("HELLO\t1\t{name}\t\t1.4.0-s12\tpc\n"))?;
    lobby.expect("NEEDPC")?;
    lobby.send(&format!(
        "HWID\t{}\n",
        if name == "VIMPBot" {
            "c".repeat(64)
        } else {
            name.repeat(64)
        }
    ))?;
    let session = lobby
        .expect("SESSION")?
        .split('\t')
        .nth(1)
        .context("missing local session")?
        .to_owned();
    Ok((lobby, session))
}
/// The game connection of a player in the lobby; also one that comes back after a lost one.
pub(super) fn join_game(session: &str, key: &str) -> Result<(Peer, u32)> {
    let (s, sec, pending) = connect(&Config {
        address: ADDRESS.to_owned(),
        session: session.to_owned(),
        server_identity: key.to_owned(),
    })?;
    s.set_read_timeout(Some(Duration::from_secs(4)))?;
    let mut game = Peer(s, sec, pending, vec![]);
    let id = game
        .expect("GAMEOK\t")?
        .split('\t')
        .nth(1)
        .context("missing local id")?
        .parse()?;
    Ok((game, id))
}
