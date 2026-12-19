//! Commands from a resource are sampled only on the game's script thread.
use super::{API, action, characters_car, bits, xy};
use std::sync::Mutex;
use std::time::{Duration, Instant};
use viengine_hle::vehicle::{self, PlayerPosition, Seat};

#[derive(Default)]
struct Requests {
    position: Option<[f32; 3]>,
    heading: Option<f32>,
    vehicle: Option<(Instant, [u64; 3])>,
    last_car: Option<Instant>,
}
static REQUESTS: std::sync::LazyLock<Mutex<Requests>> = std::sync::LazyLock::new(Default::default);
pub(crate) fn reset() {
    *REQUESTS.lock().unwrap_or_else(|e| e.into_inner()) = Requests::default();
}

pub(crate) fn enqueue(op: &str, arg: &str) -> bool {
    if API.get().is_none() || super::super::network::local_player_id().is_none() {
        return false;
    }
    let mut q = REQUESTS.lock().unwrap_or_else(|e| e.into_inner());
    match op {
        "position" => {
            let Ok(v) = arg
                .split_whitespace()
                .map(str::parse::<f32>)
                .collect::<Result<Vec<_>, _>>()
            else {
                return false;
            };
            if v.len() != 3 || !v.iter().all(|n| n.is_finite() && n.abs() < 99999.) {
                return false;
            }
            q.position = Some([v[0], v[1], v[2]]);
        }
        "heading" => {
            let Ok(h) = arg.parse::<f32>() else {
                return false;
            };
            if !h.is_finite() {
                return false;
            }
            q.heading = Some(h.rem_euclid(std::f32::consts::TAU));
        }
        "car" if arg == "sultan_base_spec" => {
            if q.vehicle.is_some()
                || q.last_car
                    .is_some_and(|t| t.elapsed() < Duration::from_secs(10))
            {
                return false;
            }
            q.vehicle = Some((Instant::now(), [0; 3]));
            q.last_car = Some(Instant::now());
        }
        _ => return false,
    }
    true
}

pub(crate) fn tick(sample: Option<(PlayerPosition, [u64; 2])>, seat: Seat) {
    let (Some(api), Some((pos, ped))) = (API.get(), sample) else {
        return;
    };
    let Ok(mut q) = REQUESTS.try_lock() else {
        return;
    };
    if !matches!(seat, Seat::None) || super::super::network::local_player_id().is_none() {
        q.position = None;
        q.heading = None;
        q.vehicle = None;
        return;
    }
    let position = q.position.take();
    let heading = q.heading.take();
    let vehicle = q.vehicle.take();
    drop(q);
    if let Some([x, y, z]) = position {
        if action(api, 7, ped, &[xy(x, y), bits(z), 0, 0, 0, bits(-1.)]) != 1 {
            tracing::warn!("Freeroam position refused");
        }
    }
    if let Some(h) = heading {
        if action(api, 8, ped, &[bits(h)]) != 1 {
            tracing::warn!("Freeroam heading refused");
        }
    }
    if let Some((at, mut car)) = vehicle {
        let h = vehicle::on_foot_heading().unwrap_or_default();
        let point = [
            xy(pos.x - 5. * h.sin(), pos.y + 5. * h.cos()),
            bits(pos.z),
            bits(h),
        ];
        let op = if car[2] == 0 { 0 } else { 1 };
        // SAFETY: the existing bridge checks this build and only loads or submits
        // the fixed model here. All buffers live until the call returns.
        let result = unsafe {
            characters_car(
                api,
                op,
                car.as_mut_ptr(),
                ped.as_ptr(),
                ped.as_ptr(),
                point.as_ptr(),
            )
        };
        if (result == 0 || (op == 0 && result == 1)) && at.elapsed() < Duration::from_secs(10) {
            let mut q = REQUESTS.lock().unwrap_or_else(|e| e.into_inner());
            if q.last_car == Some(at) {
                q.vehicle = Some((at, car));
            }
        } else if result != 1 {
            tracing::warn!("Freeroam vehicle unavailable or spawn point occupied");
        }
    }
}
