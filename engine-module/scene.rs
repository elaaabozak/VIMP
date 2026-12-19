//! Original low-poly multiplayer models. World-space geometry, projected with
//! the current viewport. Local depth buffer only, no title collision or depth.
use crate::multiplayer::network::{RemotePlayerSnapshot, scene_players};
use crate::multiplayer::sync::VehicleSeatRole::*;
use viengine_gpu::overlay::SceneTile;
type V = [f32; 3];
type Color = [u8; 3];
fn dot(a: V, b: V) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn sub(a: V, b: V) -> V {
    std::array::from_fn(|i| a[i] - b[i])
}
fn add(a: V, b: V) -> V {
    std::array::from_fn(|i| a[i] + b[i])
}
fn scale(a: V, s: f32) -> V {
    a.map(|x| x * s)
}
struct Camera {
    right: V,
    up: V,
    forward: V,
    eye: V,
    f: f32,
    w: f32,
    h: f32,
}
impl Camera {
    fn new(w: u32, h: u32, m: [[f32; 4]; 4], vertical: f32) -> Option<Self> {
        if !(5.0..150.).contains(&vertical) || w == 0 || h == 0 {
            return None;
        }
        let [right, forward, up, eye] = m.map(|r| [r[0], r[1], r[2]]);
        if !eye.iter().all(|v| v.is_finite())
            || ![right, forward, up]
                .iter()
                .all(|&a| (0.95..1.05).contains(&dot(a, a)))
            || dot(right, forward).abs() > 0.03
            || dot(forward, up).abs() > 0.03
            || dot(right, up).abs() > 0.03
        {
            return None;
        }
        Some(Self {
            right,
            forward,
            up,
            eye,
            w: w as f32,
            h: h as f32,
            f: 0.5 * h as f32 / (0.5 * vertical.to_radians()).tan(),
        })
    }
    fn project(&self, p: V) -> Option<V> {
        let d = sub(p, self.eye);
        let z = dot(d, self.forward);
        if !(0.15..350.).contains(&z) {
            return None;
        }
        Some([
            self.w * 0.5 + self.f * dot(d, self.right) / z,
            self.h * 0.5 - self.f * dot(d, self.up) / z,
            1. / z,
        ])
    }
}
struct Mesh<'a> {
    cam: &'a Camera,
    base: V,
    s: f32,
    c: f32,
    tris: Vec<([V; 3], Color)>,
}
impl Mesh<'_> {
    fn block(&mut self, center: V, size: V, tilt: f32, color: Color) {
        let (a, b) = tilt.sin_cos();
        let vertices: [Option<V>; 8] = std::array::from_fn(|i| {
            let [x, y, z] =
                std::array::from_fn(|j| size[j] * if i & (1 << j) == 0 { -0.5 } else { 0.5 });
            let [x, y, z] = add(center, [x, y * b - z * a, z * b + y * a]);
            self.cam.project(add(
                self.base,
                [self.c * x - self.s * y, self.s * x + self.c * y, z],
            ))
        });
        for (face, k) in [
            ([0, 1, 3, 2], 0.48),
            ([4, 5, 7, 6], 1.),
            ([0, 1, 5, 4], 0.74),
            ([2, 3, 7, 6], 0.88),
            ([0, 2, 6, 4], 0.65),
            ([1, 3, 7, 5], 0.8),
        ] {
            let [Some(a), Some(b), Some(c), Some(d)] = face.map(|i| vertices[i]) else {
                continue;
            };
            // Reject faces outside the viewport before growing the upload tile.
            let corners = [a, b, c, d];
            if corners.iter().all(|v| v[0] < 0.)
                || corners.iter().all(|v| v[1] < 0.)
                || corners.iter().all(|v| v[0] >= self.cam.w)
                || corners.iter().all(|v| v[1] >= self.cam.h)
            {
                continue;
            }
            let tint = color.map(|v| (v as f32 * k) as u8);
            self.tris.push(([a, b, c], tint));
            self.tris.push(([a, c, d], tint));
        }
    }
    fn limb(&mut self, start: V, len: f32, width: f32, angle: f32, col: Color) -> V {
        let delta = [0., angle.sin() * len, -angle.cos() * len];
        self.block(
            add(start, scale(delta, 0.5)),
            [width, width, len + 0.015],
            angle,
            col,
        );
        add(start, delta)
    }
    fn avatar(&mut self, p: &RemotePlayerSnapshot, seated: bool) {
        let speed = p.speed.clamp(0., 7.);
        let phase = p.stride * std::f32::consts::TAU / if speed > 3.5 { 2.8 } else { 1.55 };
        let amp = if seated { 0. } else { (speed * 0.25).min(0.88) };
        let swing = phase.sin() * amp;
        let hip = if seated {
            -0.14
        } else {
            -0.02 + 0.06 * swing.abs()
        };
        let jacket = if p.player_id % 2 == 0 {
            [35, 200, 224]
        } else {
            [232, 58, 139]
        };
        let denim = [53, 64, 96];
        let skin = [203, 146, 109];
        self.block([0., 0., hip + 0.30], [0.42, 0.25, 0.61], 0., jacket);
        self.block([0., 0., hip + 0.65], [0.135, 0.135, 0.13], 0., skin);
        self.block([0., 0.015, hip + 0.79], [0.218, 0.225, 0.25], 0., skin);
        self.block(
            [0., -0.01, hip + 0.89],
            [0.238, 0.25, 0.092],
            0.,
            [49, 33, 45],
        );
        self.block(
            [0., 0.125, hip + 0.81],
            [0.207, 0.028, 0.05],
            0.,
            [25, 26, 48],
        );
        for sign in [-1., 1.] {
            let angle = sign * swing;
            let knee = self.limb(
                [sign * 0.112, 0., hip],
                0.42,
                0.17,
                if seated { 1.55 } else { angle },
                denim,
            );
            let heel = self.limb(
                knee,
                0.39,
                0.14,
                if seated {
                    0.26
                } else {
                    angle - amp * (phase.cos() * sign).max(0.)
                },
                denim,
            );
            self.block(
                add(heel, [0., 0.065, -0.04]),
                [0.16, 0.27, 0.115],
                0.,
                [215, 219, 229],
            );
            let elbow = self.limb(
                [sign * 0.263, 0., hip + 0.52],
                0.30,
                0.125,
                if seated { 0.72 } else { -angle },
                jacket,
            );
            let hand = self.limb(
                elbow,
                0.255,
                0.10,
                if seated { 1.6 } else { 0.22 + amp - angle },
                skin,
            );
            self.block(hand, [0.105, 0.12, 0.125], 0., skin);
        }
    }
    fn vehicle(&mut self, p: &RemotePlayerSnapshot) {
        let body = [57, 112, 175];
        let dark = [29, 36, 53];
        if p.seat_role == Some(AircraftPilot) {
            self.block([0., 0., -0.18], [1.44, 4.7, 0.65], 0., [215, 222, 230]);
            self.block([0., 1.95, 0.22], [1.34, 0.92, 0.32], 0.2, body);
            self.block([0., -2.95, 0.08], [0.68, 3.8, 0.47], -0.08, body);
            self.block([0., 0.22, 0.78], [1.45, 1.8, 0.12], 0., body);
            self.block([0., 0.15, 0.05], [9.1, 1.31, 0.16], 0., [209, 220, 229]);
            self.block([0., -4.1, 0.35], [3.3, 0.78, 0.14], 0., body);
            self.block([0., -4.22, 0.91], [0.13, 0.81, 1.32], 0.25, body);
            for side in [-1., 1.] {
                self.block([side * 1.95, 0.28, -0.15], [0.49, 1.94, 0.59], 0., dark);
                self.block([side * 0.68, 0.82, 0.45], [0.08, 0.1, 0.8], 0.2, dark);
            }
            return;
        }
        self.block([0., 0., -0.23], [1.81, 4.14, 0.57], 0., body);
        self.block([0., -0.23, 0.04], [1.69, 2.38, 0.22], 0., dark);
        self.block([0., -0.23, 0.81], [1.67, 2.35, 0.10], 0., body);
        for side in [-1., 1.] {
            for end in [-1., 1.] {
                self.block(
                    [side * 0.79, -0.23 + end * 1.08, 0.45],
                    [0.09, 0.11, 0.77],
                    0.,
                    dark,
                );
                self.block(
                    [side * 0.61, end * 2.08, -0.1],
                    [0.42, 0.04, 0.13],
                    0.,
                    if end > 0. {
                        [207, 251, 255]
                    } else {
                        [255, 52, 81]
                    },
                );
                for i in 0..4 {
                    self.block(
                        [side * 0.87, end * 1.36, -0.4],
                        [0.23, 0.26, 0.65],
                        i as f32 * std::f32::consts::FRAC_PI_4 + p.stride / 0.34,
                        dark,
                    );
                }
                self.block(
                    [side * 0.99, end * 1.36, -0.4],
                    [0.03, 0.32, 0.32],
                    p.stride / 0.34,
                    [163, 173, 192],
                );
            }
        }
    }
}
fn edge(a: V, b: V, p: V) -> f32 {
    (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])
}
fn raster(cam: &Camera, tris: Vec<([V; 3], Color)>) -> Option<SceneTile> {
    let mut lo = [cam.w, cam.h];
    let mut hi = [0f32; 2];
    for (tri, _) in &tris {
        for p in tri {
            for i in 0..2 {
                lo[i] = lo[i].min(p[i]);
                hi[i] = hi[i].max(p[i]);
            }
        }
    }
    let [x, y] = lo.map(|v| v.floor() as u32);
    let w = (hi[0].ceil().min(cam.w) as u32).checked_sub(x)?;
    let h = (hi[1].ceil().min(cam.h) as u32).checked_sub(y)?;
    let count = (w as usize).checked_mul(h as usize)?;
    if count == 0 || count > 16_777_216 {
        return None;
    }
    let mut pixels = vec![[0u8; 4]; count];
    let mut depth = vec![0f32; count];
    // Bound fragment work even if many remote clients occupy the camera.
    let mut budget = 12_000_000usize;
    for ([a, b, c], color) in tris {
        let area = edge(a, b, c);
        if area.abs() < 0.01 {
            continue;
        }
        let min = |i: usize| a[i].min(b[i]).min(c[i]).floor() as u32;
        let max = |i: usize| a[i].max(b[i]).max(c[i]).ceil() as u32;
        let rows = min(1).max(y)..max(1).min(y + h);
        let cols = min(0).max(x)..max(0).min(x + w);
        let work = rows.len() * cols.len();
        if work > budget {
            continue;
        }
        budget -= work;
        for row in rows {
            for col in cols.clone() {
                let p = [col as f32 + 0.5, row as f32 + 0.5, 0.];
                let u = edge(b, c, p) / area;
                let v = edge(c, a, p) / area;
                let q = 1. - u - v;
                if u.min(v).min(q) < -0.00001 {
                    continue;
                }
                let z = u * a[2] + v * b[2] + q * c[2];
                let i = ((row - y) * w + col - x) as usize;
                if z > depth[i] {
                    depth[i] = z;
                    pixels[i] = [color[0], color[1], color[2], 255];
                }
            }
        }
    }
    Some(SceneTile {
        origin: (x, y),
        size: (w, h),
        pixels,
    })
}
fn render(cam: &Camera, mut players: Vec<RemotePlayerSnapshot>) -> Option<SceneTile> {
    players.sort_by_key(|p| p.player_id);
    let mut mesh = Mesh {
        cam,
        base: [0.; 3],
        s: 0.,
        c: 1.,
        tris: Vec::new(),
    };
    for p in &players {
        let mut origin = p.position;
        let mut heading = p.heading;
        let seated = p.seat_role.is_some();
        let passenger = p.seat_role == Some(Passenger);
        let driver = if passenger {
            players.iter().find(|q| {
                matches!(q.seat_role, Some(Driver | AircraftPilot)) && {
                    let d = sub(q.position, origin);
                    match (p.vehicle_id, q.vehicle_id) {
                        (Some(a), Some(b)) => a == b,
                        _ => dot(d, d) < 2.25,
                    }
                }
            })
        } else {
            None
        };
        if let Some(q) = driver {
            origin = q.position;
            heading = q.heading;
        }
        if cam.project(origin).is_none() {
            continue;
        }
        mesh.base = origin;
        (mesh.s, mesh.c) = heading.sin_cos();
        if seated {
            if driver.is_none() && !passenger {
                mesh.vehicle(p);
            }
            let offset = if passenger { 0.38 } else { -0.38 };
            mesh.base = add(origin, [mesh.c * offset, mesh.s * offset, 0.]);
        }
        mesh.avatar(p, seated);
    }
    raster(cam, mesh.tris)
}
pub(super) fn paint(w: u32, h: u32) -> Option<SceneTile> {
    let players = scene_players(std::time::Instant::now());
    if players.is_empty() {
        return None;
    }
    let (m, v) = viengine_hle::fov::camera_frame()?;
    render(&Camera::new(w, h, m, v)?, players)
}

#[cfg(test)]
pub(crate) fn verify_projection(mut p: RemotePlayerSnapshot) {
    let [x, y, z] = p.position;
    let matrix = [
        [1., 0., 0., 0.],
        [0., 1., 0., 0.],
        [0., 0., 1., 0.],
        [x, y - 8., z, 1.],
    ];
    let cam = Camera::new(1280, 720, matrix, 50.).unwrap();
    assert!(Camera::new(1280, 720, [[0.; 4]; 4], 50.).is_none());
    assert!(Camera::new(1280, 720, matrix, f32::NAN).is_none());
    let t = render(&cam, vec![p.clone()]).unwrap();
    assert!(t.origin.0 + t.size.0 <= 1280 && t.origin.1 + t.size.1 <= 720);
    assert!(t.pixels.iter().filter(|v| v[3] > 0).count() > 300);
    if p.seat_role == Some(Driver) {
        assert!(t.size.0 > 260);
    }
    if p.seat_role.is_none() {
        p.speed = 2.2;
        p.stride = 0.37;
        let walk = render(&cam, vec![p.clone()]).unwrap();
        assert_ne!((walk.size, walk.pixels == t.pixels), (t.size, true));
        p.position[0] += 2.;
        assert!(render(&cam, vec![p.clone()]).unwrap().origin.0 > t.origin.0);
    }
    p.position[1] -= 10.;
    assert!(render(&cam, vec![p]).is_none());
}
