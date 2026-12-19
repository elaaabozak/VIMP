use super::*;

/// Tests that use the process's own queues run one after the other.
pub(crate) fn alone() -> std::sync::MutexGuard<'static, ()> {
    static ALONE: Mutex<()> = Mutex::new(());
    ALONE.lock().unwrap_or_else(|e| e.into_inner())
}

/// A pretend game: entities with a place, and every call kept.
#[derive(Default)]
pub(crate) struct Fake {
    pub(crate) calls: Vec<(N, Vec<u64>)>,
    pub(crate) entities: BTreeMap<u64, Body>,
    without: Vec<N>,
    contact: bool,
    spin: [f32; 3],
    seats: HashMap<(u64,u64),u64>,
    inside: HashMap<u64, u64>,
    occupied: u8,
    shooting: bool,
    projectile: Option<Handle>,
    camera: [f32; 3],
    next: u64,
    clock: (i32, i32),
    weather: u32,
    /// Explosions going off: where, which kind.
    blasts: Vec<([f32; 3], u64)>,
    list: Vec<Handle>,
    hurt_by_me: bool,
    /// Its characters lie on the ground (a ragdoll).
    down: bool,
    looks: HashMap<u64, (u32, Vec<u32>)>,
    wearing: HashMap<u64, Vec<(u32, u32)>>,
    /// The one outfit being made.
    outfit: Vec<(u32, u32)>,
    outfits_held: i32,
    streamed: bool,
    broken: Vec<u64>,
    /// The characters in a street scene.
    scenes: Vec<u64>,
    /// Held by a game script.
    held: Vec<u64>,
}
#[derive(Clone, Default)]
pub(crate) struct Body {
    pub(crate) at: [f32; 3],
    pub(crate) heading: f32,
    velocity: [f32; 3],
    pub(crate) health: i32,
    pub(crate) model: u64,
    weapon: u32,
    damage: [u8; 6],
}
const fn h(id: u64) -> Handle {
    [1, id]
}
fn v(a: &[u64]) -> [f32; 3] {
    [a[0] as u32, (a[0] >> 32) as u32, a[1] as u32].map(f32::from_bits)
}
fn cells(c: &[u64]) -> Option<Cells> {
    let mut out = [0; 8];
    out[..c.len()].copy_from_slice(c);
    Some(out)
}
impl Fake {
    pub(crate) fn count(&self, n: N) -> usize {
        self.calls.iter().filter(|c| c.0 == n).count()
    }
    pub(crate) fn add(&mut self, id: u64, at: [f32; 3]) -> Handle {
        self.entities.insert(id, Body { at, health: 200, damage: PRISTINE, ..Body::default() });
        h(id)
    }
    /// Moves what has a velocity.
    fn run(&mut self, dt: f32) {
        for b in self.entities.values_mut() {
            for i in 0..3 {
                b.at[i] += b.velocity[i] * dt;
            }
        }
    }
}
impl Game for Fake {
    fn has(&self, n: N) -> bool {
        !self.without.contains(&n)
    }
    fn give(&mut self, ped: Handle, weapon: u32) -> bool {
        self.entities.get_mut(&ped[1]).unwrap().weapon = weapon;
        true
    }
    fn submit(&mut self, model: u64, at: [f32; 3], heading: f32) -> bool {
        self.next += 1;
        let id = 1000 + self.next;
        self.add(id, at);
        let b = self.entities.get_mut(&id).unwrap();
        (b.model, b.heading) = (model, heading);
        true
    }
    fn look(&mut self, car: Handle) -> Option<(u32, Vec<u32>)> {
        self.looks.get(&car[1]).cloned()
    }
    fn outfit(&mut self, _: u32) -> Option<Vec<(u32, u32)>> {
        Some(self.outfit.clone())
    }
    fn stream_outfit(&mut self, _: u32) -> bool {
        true
    }
    fn call(&mut self, n: N, a: &[u64]) -> Option<Cells> {
        if !self.has(n) {
            return None;
        }
        self.calls.push((n, a.to_vec()));
        let id = a.get(1).copied().unwrap_or(0);
        let mut none = Body::default();
        let b = self.entities.get_mut(&id).unwrap_or(&mut none);
        let vector = |x: [f32; 3]| cells(&[xy(x[0], x[1]), bits(x[2])]);
        let real = |x: f32| cells(&[bits(x)]);
        let part = |i: usize, b: &Body| cells(&[u64::from(b.damage[i] & (1 << a[2]) != 0)]);
        match n {
            N::Exists => cells(&[u64::from(self.entities.contains_key(&id))]),
            N::Coords => vector(b.at),
            N::Velocity => vector(b.velocity),
            N::Heading => real(b.heading),
            N::Health => cells(&[b.health as u32 as u64]),
            N::MaxHealth => cells(&[200]),
            N::Dead => cells(&[u64::from(b.health <= 0)]),
            N::DamagedBy => cells(&[u64::from(self.hurt_by_me)]),
            N::SetHealth => {
                b.health = a[2] as u32 as i32;
                cells(&[])
            }
            N::SetVelocity => {
                b.velocity = v(&a[2..]);
                cells(&[])
            }
            N::SetCoords => {
                b.at = v(&a[2..]);
                cells(&[])
            }
            N::SetTurning => {
                b.heading += f32::from_bits(a[3] as u32) * 0.016;
                cells(&[])
            }
            N::Rotation => vector([0.; 3]),
            N::LeaveVehicle => {
                self.inside.remove(&id); // out by the door
                cells(&[])
            }
            N::SetHeading => {
                b.heading = f32::from_bits(a[2] as u32);
                cells(&[])
            }
            N::Model => cells(&[b.model]),
            N::OnGround | N::ModelLoaded | N::Armed | N::CollisionHere => cells(&[1]),
            N::Spin => vector(self.spin),
            N::Collided => cells(&[u64::from(self.contact)]),
            N::Ragdoll => cells(&[u64::from(self.down)]),
            N::SeatPed => cells(&self.seats.get(&(id,a[2])).map_or([0,0],|p|h(*p))),
            N::SeatFree => cells(&[u64::from(self.occupied & (1 << (a[2] & 7)) == 0)]),
            N::HeldSpec => cells(&[u64::from(b.weapon)]),
            N::SetWeapon => {
                b.weapon = if a[2] as u32 == UNARMED { 0 } else { a[2] as u32 };
                cells(&[])
            }
            N::CamRotation => vector(self.camera),
            N::Projectile => cells(&self.projectile.unwrap_or_default()),
            N::Shooting => cells(&[u64::from(self.shooting)]),
            N::VehicleIn => cells(&self.inside.get(&id).map_or([0, 0], |c| h(*c))),
            N::InVehicle => cells(&[u64::from(self.inside.get(&id) == Some(&a[3]))]),
            N::IntoVehicle | N::EnterVehicle => {
                self.inside.insert(id, a[3]);
                if n == N::IntoVehicle { self.seats.insert((a[3],a[4]),id); }
                cells(&[])
            }
            N::MakeSet => cells(&[77]),
            N::Near => {
                let (at, r) = (v(a), f32::from_bits(a[2] as u32));
                self.list = self.entities.iter().filter(|(_, b)| b.model != 0 && gap(b.at, at) < r).map(|(i, _)| h(*i)).collect();
                cells(&[])
            }
            N::SetSize => cells(&[self.list.len() as u64]),
            N::SetItem => cells(&[a[0] + 1]),
            N::OutfitMake => {
                self.outfits_held += 1;
                self.outfit.clear();
                cells(&[5])
            }
            N::OutfitDrop => {
                self.outfits_held -= 1;
                cells(&[])
            }
            N::OutfitCapture => {
                self.outfit = self.wearing.get(&id).cloned().unwrap_or_default();
                cells(&[1])
            }
            N::OutfitAdd => {
                self.outfit.push((a[1] as u32, (a[1] >> 32) as u32));
                cells(&[1])
            }
            N::OutfitRequest => cells(&[11, 12]),
            N::OutfitLoaded => cells(&[u64::from(self.streamed && a == [11, 12])]),
            N::OutfitWear => {
                self.wearing.insert(id, self.outfit.clone());
                cells(&[1])
            }
            N::VehiclePreset => {
                self.looks.insert(id, (a[2] as u32, vec![1, 2, 3]));
                cells(&[])
            }
            N::VehicleItemOn => {
                self.looks.get_mut(&id).unwrap().1.push(a[2] as u32);
                cells(&[])
            }
            N::VehicleItemOff => {
                self.looks.get_mut(&id).unwrap().1.retain(|i| *i != a[2] as u32);
                cells(&[])
            }
            N::ObjectBroken => cells(&[u64::from(self.broken.contains(&id))]),
            N::BreakObject => {
                self.broken.push(id);
                cells(&[])
            }
            N::Attached => cells(&[0]),
            N::IsMission => cells(&[u64::from(self.held.contains(&id))]),
            N::InScenario => cells(&[u64::from(self.scenes.contains(&id))]),
            N::ItemObject | N::ItemVehicle | N::ItemPed => cells(&self.list[a[0] as usize - 1]),
            N::DeleteVehicle | N::DeletePed | N::DeleteEntity => {
                // SAFETY: the caller's own two cells.
                let id = unsafe { *(a[0] as *const u64).add(1) };
                self.entities.remove(&id);
                cells(&[])
            }
            N::ExplosionIn => {
                let (at, r) = (v(&a[1..3]), f32::from_bits(a[3] as u32));
                let any = a[0] == (-1i64) as u64;
                cells(&[u64::from(self.blasts.iter().any(|&(p, k)| (any || k == a[0]) && gap(p, at) <= r))])
            }
            N::ExplosionInBox => {
                let (lo, hi) = (v(&a[1..3]), v(&a[3..5]));
                let any = a[0] == (-1i64) as u64;
                cells(&[u64::from(self.blasts.iter().any(|&(p, k)| (any || k == a[0]) && (0..3).all(|i| lo[i] <= p[i] && p[i] <= hi[i])))])
            }
            N::AddExplosion => {
                self.blasts.push((v(&a[2..4]), a[4]));
                cells(&[])
            }
            N::WeatherNext => cells(&[u64::from(self.weather)]),
            N::SetWeatherNow => {
                self.weather = a[0] as u32;
                cells(&[])
            }
            N::ClockHours => cells(&[self.clock.0 as u64]),
            N::ClockMinutes => cells(&[self.clock.1 as u64]),
            N::SetClock => {
                self.clock = (a[0] as i32, a[1] as i32);
                cells(&[])
            }
            N::BodyHealth => real(f32::from(b.damage[4]) / 250.),
            N::EngineHealth => real(f32::from(b.damage[5]) / 250.),
            N::DoorOpen => part(0, b),
            N::DoorBroken => part(1, b),
            N::TyreBurst => part(2, b),
            N::WindowIntact => cells(&[u64::from(b.damage[3] & (1 << a[2]) == 0)]),
            N::OpenDoor => {
                b.damage[0] |= 1 << a[2];
                cells(&[])
            }
            N::ShutDoor => {
                b.damage[0] &= !(1 << a[2]);
                cells(&[])
            }
            N::BreakDoor => {
                b.damage[1] |= 1 << a[2];
                cells(&[])
            }
            N::BurstTyre => {
                b.damage[2] |= 1 << a[2];
                cells(&[])
            }
            N::RemoveWindow => {
                b.damage[3] |= 1 << a[2];
                cells(&[])
            }
            N::SetBodyHealth => {
                b.damage[4] = (f32::from_bits(a[2] as u32) * 250.).round() as u8;
                cells(&[])
            }
            N::SetEngineHealth => {
                b.damage[5] = (f32::from_bits(a[2] as u32) * 250.).round() as u8;
                cells(&[])
            }
            N::Repair => {
                b.damage = PRISTINE;
                cells(&[])
            }
            _ => cells(&[]),
        }
    }
}

pub(crate) const PED: Handle = h(1);
const CAR_MODEL: u64 = 0xABCD_EF01_2345;
fn ms(n: u64) -> Duration {
    Duration::from_millis(n)
}
/// A whole state line as the server relays it.
fn player(extra: &str) -> Player {
    let line = format!("POS\t7\tSpyro\t{extra}");
    network::parse_remote_player(&line.split('\t').collect::<Vec<_>>(), &mut HashMap::new()).unwrap().unwrap()
}
fn standing() -> Player {
    player("0\t0\t10\t0\t0\t0\t200\t0\t5000\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0")
}
fn driving() -> Player {
    player(&format!("0\t0\t10\t0\t12\t{CAR_MODEL}\t200\t0\t5000\t0\t12\t0\t0\t0\t0\t5\t0\t0\t0\t0"))
}
fn around() -> Surroundings {
    Surroundings { ped: h(99), weapon: 0x1234, ..Surroundings::default() }
}

#[test]
fn every_native_is_listed_once() {
    let mut hashes: Vec<_> = wanted().collect();
    hashes.sort_unstable();
    hashes.dedup();
    assert_eq!(hashes.len(), COUNT);
    for (i, (native, _)) in TABLE.iter().enumerate() {
        assert_eq!(*native as usize, i);
    }
}

#[test]
fn a_whole_state_is_read_back() {
    let p = driving();
    assert_eq!((p.vehicle_model, p.owner_id, p.server_time_ms), (Some(CAR_MODEL), Some(0), Some(5000)));
    assert_eq!(p.seat_role, Some(super::super::sync::VehicleSeatRole::Driver));
    assert_eq!(p.velocity, Some([0., 12., 0.]));
    let p = standing();
    assert_eq!((p.vehicle_model, p.seat_role, p.health), (None, None, Some(200.)));
}

#[test]
fn walks_with_one_order_until_the_way_changes() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let t = Instant::now();
    let mut p = standing();
    p.velocity = Some([0., 1.5, 0.]);
    for i in 0..60 {
        p.position[1] = 1.5 * i as f32 * 0.016;
        g.entities.get_mut(&1).unwrap().at[1] = p.position[1];
        assert_eq!(c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16)), Outcome::Keep);
    }
    assert_eq!(g.count(N::GoTo), 1);
    assert_eq!(g.count(N::MinPace), 60);
    assert_eq!(g.count(N::SetCoords), 0);
    // Turned: a new order. Stopped: one more, to where they stand. Lost: put there.
    p.velocity = Some([1.5, 0., 0.]);
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(1400));
    assert_eq!(g.count(N::GoTo), 2);
    p.velocity = Some([0.; 3]);
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(1420));
    assert_eq!((g.count(N::GoTo), g.count(N::StandStill), g.count(N::ClearMinPace)), (2, 1, 1));
    p.position[0] += 30.;
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(1440));
    assert_eq!(g.entities[&1].at, p.position);
}

#[test]
fn a_character_goes_with_its_player() {
    let _alone = alone();
    let (mut g, mut world) = (Fake::default(), World::default());
    g.add(1, [0., 0., 10.]);
    world.remove(&mut g, PED);
    assert!(!g.entities.contains_key(&1) && world.leftovers.is_empty());
    assert_eq!((g.count(N::Mission), g.count(N::DeletePed), g.count(N::DeleteEntity)), (1, 1, 0));
    // Kept by the game: hidden, then asked for again until it goes.
    g.add(1, [0., 0., 10.]);
    g.without = vec![N::DeletePed, N::DeleteEntity];
    world.remove(&mut g, PED);
    assert_eq!((world.leftovers.len(), g.count(N::Visible)), (1, 1));
    g.without.clear();
    world.tick(&mut g, [None, None], [0.; 3], Instant::now());
    assert!(!g.entities.contains_key(&1) && world.leftovers.is_empty());
}

#[test]
fn jumps_climbs_crouches_and_falls_once_each() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let t = Instant::now();
    let mut p = standing();
    let mut at = 0;
    let mut play = |g: &mut Fake, flags: u32, n: u64| {
        p.state_flags = Some(flags);
        for _ in 0..n {
            at += 16;
            c.step(g, &mut world, around(), &p, PED, t + ms(at));
        }
    };
    play(&mut g, JUMPING, 30);
    play(&mut g, 0, 100);
    play(&mut g, CLIMBING, 30);
    play(&mut g, 0, 100);
    assert_eq!((g.count(N::Jump), g.count(N::Climb)), (1, 1));
    play(&mut g, CROUCHED, 60);
    assert_eq!(g.count(N::Duck), 1);
    let before = g.count(N::KnockOut);
    play(&mut g, FALLEN, 60);
    assert_eq!(g.count(N::KnockOut), before + 1);
    play(&mut g, 0, 200);
    let ragdoll: Vec<_> = g.calls.iter().filter(|c| c.0 == N::CanRagdoll).map(|c| c.1[2]).collect();
    assert_eq!(ragdoll, [1, 0]);
}

#[test]
fn holds_the_weapon_aims_and_fires_each_shot_once() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let t = Instant::now();
    let mut p = standing();
    (p.weapon_hash, p.shots, p.aim) = (Some(0xBEEF), Some(40), Some([0., 0.]));
    p.state_flags = Some(AIMING);
    for i in 0..10 {
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16));
    }
    assert_eq!((g.entities[&1].weapon, c.weapon), (0xBEEF, 0xBEEF));
    assert_eq!((g.count(N::Shoot), g.count(N::AimGoTo)), (0, 1));
    p.shots = Some(42);
    for i in 10..20 {
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16));
    }
    let shots: Vec<_> = g.calls.iter().filter(|c| c.0 == N::Shoot).collect();
    assert_eq!(shots.len(), 2);
    let args = &shots[0].1;
    assert_eq!(args.len(), 16);
    assert_eq!((args[4], args[6]), (0, 0xBEEF)); // no damage, their weapon
    assert!(v(&args[2..])[1] > 149.); // ahead: heading 0 looks along +y
    // A counter that went back is a game that started again, not four billion shots.
    p.shots = Some(0);
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(400));
    assert_eq!(g.count(N::Shoot), 2);
    p.weapon_hash = Some(0);
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(420));
    assert_eq!(g.entities[&1].weapon, 0);
}

#[test]
fn the_vehicle_is_made_once_followed_then_left_and_taken_back() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let t = Instant::now();
    let mut p = driving();
    let dt = 0.016;
    for i in 0..600u64 {
        p.position[1] = 12. * i as f32 * dt;
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16));
        g.run(dt);
    }
    let cars: Vec<_> = g.entities.iter().filter(|(_, b)| b.model == CAR_MODEL).map(|(i, _)| *i).collect();
    assert_eq!(cars.len(), 1, "one vehicle for one driver");
    let car = &g.entities[&cars[0]];
    // Shown a little ahead of the state, where its driver is now (see LEAD_S).
    let now_at = p.position[1] + p.velocity.unwrap_or_default()[1] * LEAD_S;
    assert!((car.at[1] - now_at).abs() < 1.0, "{} against {}", car.at[1], now_at);
    assert_eq!((g.inside[&1], world.cars[&7]), (cars[0], h(cars[0])));
    // Out of it: it stays, stopped. Back in: the same one.
    let mut foot = standing();
    foot.position = p.position;
    c.step(&mut g, &mut world, around(), &foot, PED, t + ms(10_000));
    assert_eq!(g.entities[&cars[0]].velocity, [0.; 3]);
    assert_eq!((world.cars.len(), world.parked.len()), (0, 1));
    for i in 0..5 {
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(11_000 + i * 16));
    }
    assert_eq!(world.cars[&7], h(cars[0]));
    assert!(world.parked.is_empty());
    assert_eq!(g.entities.values().filter(|b| b.model == CAR_MODEL).count(), 1);
}

/// The test bot's whole round, through the same code as a real player.
#[test]
fn the_rehearsal_gets_in_drives_and_gets_out() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    let line = "POS\t9\tme\t100\t200\t10\t1\t0".split('\t').collect::<Vec<_>>();
    let anchor = network::parse_remote_player(&line, &mut HashMap::new()).unwrap().unwrap();
    let t = Instant::now();
    let told = |s: f32| {
        let (_, sample) = network::local_bot::pose(&anchor, s, CAR_MODEL);
        let line = network::encode_player_snapshot(&sample).unwrap().replacen("POS", "POS\t7\tVIMPBot", 1);
        network::parse_remote_player(&line.trim_end().split('\t').collect::<Vec<_>>(), &mut HashMap::new()).unwrap().unwrap()
    };
    let waits = told(20.);
    g.add(1, told(0.).position);
    g.add(50, waits.position);
    (g.entities.get_mut(&50).unwrap().model, g.entities.get_mut(&50).unwrap().heading) = (CAR_MODEL, waits.heading);
    world.park(&mut g, h(50), CAR_MODEL);
    let dt = 0.016;
    let mut seen = (0., 0.);
    for i in 0..2930u64 {
        let s = i as f32 * dt;
        let p = told(s);
        if p.seat_role.is_none() && !g.inside.contains_key(&1) {
            g.entities.get_mut(&1).unwrap().at = p.position; // it walks as it is asked to
        }
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16));
        g.run(dt);
        if s > 18. && s < 34.8 {
            assert_eq!(g.inside.get(&1), Some(&50), "{s}: in its vehicle");
            // The fake game has no ground: only the place on the map counts.
            seen.0 = f32::max(seen.0, flat(std::array::from_fn(|k| g.entities[&50].at[k] - p.position[k])));
        } else if s > 35.2 {
            assert!(world.cars.is_empty() && world.parked.len() == 1, "{s}: out of it");
            seen.1 = f32::max(seen.1, flat(std::array::from_fn(|k| g.entities[&1].at[k] - p.position[k])));
        }
    }
    assert_eq!((g.count(N::EnterVehicle), g.count(N::IntoVehicle)), (1, 0), "by the door");
    assert_eq!(g.entities.values().filter(|b| b.model == CAR_MODEL).count(), 1, "no second vehicle");
    assert!(seen.0 < 1., "{seen:?}");
    assert_eq!((g.count(N::EngineOn), g.count(N::Handbrake), g.count(N::LeaveVehicle)), (1, 2, 1));
    // Parked as told, a quarter turn further to the left.
    assert!(turn(g.entities[&50].heading, told(34.).heading).abs() < 0.15, "{}", g.entities[&50].heading);
}

#[test]
fn a_vehicle_that_never_appears_is_asked_for_once() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    g.without.push(N::ItemVehicle);
    let t = Instant::now();
    let p = driving();
    for i in 0..1000 {
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16));
    }
    assert_eq!(g.next, 1);
    assert_eq!(g.entities[&1].at, p.position); // carried along
}

#[test]
fn seat_hint_requires_one_occupied_slot() {
    let mut g = Fake::default();
    for mask in 0u8..8 {
        g.occupied = mask;
        let expected = (mask.count_ones() == 1).then_some(mask.trailing_zeros() as u8);
        assert_eq!(single_occupied_seat(&mut g, h(42)), expected);
    }
}

#[test]
fn keyed_cars_do_not_swap_when_parked_together() {
    let (mut g, mut world) = (Fake::default(), World::default());
    for id in [42, 43] {
        let car = g.add(id, [0.; 3]);
        world.park(&mut g, car, CAR_MODEL);
        world.keys.insert(car, id as u32);
    }
    assert_eq!(world.unpark(&mut g, CAR_MODEL, [0.; 3], Some(43)), Some(h(43)));
    assert_eq!(world.unpark(&mut g, CAR_MODEL, [0.; 3], Some(44)), None);
    assert_eq!(world.unpark(&mut g, CAR_MODEL, [0.; 3], Some(42)), Some(h(42)));
}

#[test]
fn a_passenger_sits_in_the_driver_s_vehicle() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let car = g.submit(CAR_MODEL, [30., 0., 10.], 0.);
    assert!(car);
    world.cars.insert(3, h(1001));
    let p = player("0\t0\t10\t0\t0\t0\t200\t3\t5000\t0\t0\t0\t0\t0\t0\t1\t0\t0\t0\t0");
    assert_eq!(p.seat_role, Some(super::super::sync::VehicleSeatRole::Passenger));
    let mut p = p;
    p.seat_index = Some(2);
    let t = Instant::now();
    for i in 0..20 {
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16));
    }
    assert_eq!(g.inside.get(&1), Some(&1001));
    assert_eq!(g.count(N::IntoVehicle), 1);
    assert!(g.calls.iter().any(|(n, args)| *n == N::IntoVehicle && args[4] == 2));
}

#[test]
fn parked_damage_waits_for_the_matching_key_and_applies_once() {
    let _alone = alone();
    let mut world = World::default();
    let car = h(1001);
    world.parked.push(Parked { car, model: CAR_MODEL, settled: true, asked: None, told: None });
    world.keys.insert(car, 42);
    assert!(receive(&["DMG", "0", "43", "0102040878fa"]));
    assert!(world.take_parked_damage().is_empty());
    world.keys.insert(car, 43);
    assert_eq!(world.take_parked_damage(), vec![(car, damage_from("0102040878fa").unwrap())]);
    assert!(world.take_parked_damage().is_empty());
}

#[test]
fn a_standing_vehicle_is_not_given_a_dying_engine() {
    let mut g = Fake::default();
    let car = g.add(2, [0.; 3]);
    assert_eq!(standing_damage(&mut g, car, [0, 0, 1, 0, 176, 15]), [0, 0, 1, 0, 176, 50]);
    assert_eq!(standing_damage(&mut g, car, [0, 0, 1, 0, 176, 200]), [0, 0, 1, 0, 176, 200]);
    // Burning here already: not put out.
    g.entities.get_mut(&2).unwrap().damage[5] = 5;
    assert_eq!(standing_damage(&mut g, car, [0, 0, 1, 0, 176, 15])[5], 5);
}

#[test]
fn damage_goes_both_ways_and_is_repaired() {
    let mut g = Fake::default();
    g.submit(CAR_MODEL, [0.; 3], 0.);
    let car = h(1001);
    let want = damage_from("0102040878fa").unwrap();
    show_damage(&mut g, car, want);
    assert_eq!(read_damage(&mut g, car), Some(want));
    let partial = damage_from("0100040078fa").unwrap();
    show_damage(&mut g, car, partial);
    assert_eq!(read_damage(&mut g, car), Some(partial));
    show_damage(&mut g, car, PRISTINE);
    assert_eq!(read_damage(&mut g, car), Some(PRISTINE));
    assert_eq!(damage_from("0102"), None);
    assert_eq!(damage_from("01020408zzfa"), None);
}

#[test]
fn death_is_shown_then_a_new_character_is_wanted() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let t = Instant::now();
    let mut p = standing();
    p.health = Some(0.);
    for i in 0..5 {
        assert_eq!(c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16)), Outcome::Keep);
    }
    assert_eq!((g.entities[&1].health, g.count(N::SetHealth)), (0, 1));
    p.health = Some(200.);
    assert_eq!(c.step(&mut g, &mut world, around(), &p, PED, t + ms(200)), Outcome::Remake);
}

#[test]
fn a_hit_on_a_copy_is_given_back() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    g.hurt_by_me = true;
    g.entities.get_mut(&1).unwrap().health = 170;
    assert_eq!(c.step(&mut g, &mut world, around(), &standing(), PED, Instant::now()), Outcome::Keep);
    assert_eq!((g.entities[&1].health, g.count(N::ForgetDamage)), (200, 1));
    // Killed here while its player lives: the same character comes back, not a new one.
    g.entities.get_mut(&1).unwrap().health = 0;
    assert_eq!(c.step(&mut g, &mut world, around(), &standing(), PED, Instant::now()), Outcome::Keep);
    assert_eq!((g.entities[&1].health, g.count(N::Resurrect)), (200, 1));
    // A game where it cannot be brought back makes a new one.
    g.without.push(N::Resurrect);
    g.entities.get_mut(&1).unwrap().health = 0;
    assert_eq!(c.step(&mut g, &mut world, around(), &standing(), PED, Instant::now()), Outcome::Remake);
}

#[test]
fn a_blow_leaves_the_copy_to_its_stagger() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let me = g.add(2, [1., 0., 10.]);
    g.hurt_by_me = true;
    g.entities.get_mut(&1).unwrap().at = [6., 0., 10.]; // pushed away by the blow
    g.entities.get_mut(&1).unwrap().health = 180;
    let t = Instant::now();
    let mut p = standing();
    p.position = [0., 0., 10.];
    let around = Surroundings { ped: me, ..around() };
    c.step(&mut g, &mut world, around, &p, PED, t);
    let (places, orders) = (g.count(N::SetCoords), g.count(N::GoTo));
    for i in 1..50 {
        c.step(&mut g, &mut world, around, &p, PED, t + ms(i * 16));
    }
    assert_eq!((g.count(N::SetCoords), g.count(N::GoTo)), (places, orders), "nothing during the stagger");
    for i in 0..10 {
        c.step(&mut g, &mut world, around, &p, PED, t + ms(1000 + i * 16));
    }
    assert!(g.count(N::GoTo) > orders, "then it walks back");
    assert_eq!(g.count(N::SetCoords), places, "without a jump");
}

#[test]
fn a_native_that_is_missing_takes_only_its_effect() {
    let _alone = alone();
    let t = Instant::now();
    for &(native, _) in TABLE {
        let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
        g.add(1, [0., 0., 10.]);
        g.without.push(native);
        let mut p = driving();
        for i in 0..400u64 {
            if i == 200 {
                p = standing();
                (p.weapon_hash, p.shots, p.aim) = (Some(5), Some(i as u32), Some([1., 0.]));
            }
            p.state_flags = Some(if i < 200 { SEATED | ROTATION } else { 1 << (1 + i % 7) & !SEATED });
            c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 16));
            world.tick(&mut g, [None, None], [0.; 3], t + ms(i * 16));
        }
        assert!(g.next <= 2, "{native:?}: {} vehicles asked", g.next);
    }
}

/// The messages of the network share one box: in one test, one after another.
#[test]
fn messages_of_the_server() {
    let _alone = alone();
    let get = |line: &str| receive(&line.split('\t').collect::<Vec<_>>());
    let t = Instant::now();
    let mut g = Fake::default();
    // The clock: set when far, left alone when near.
    g.clock = (3, 0);
    assert!(get("TIME\t43200\t0"));
    CLOCK_AT.set(None);
    keep_time(&mut g, t);
    assert_eq!(g.clock, (12, 0));
    g.clock = (12, 1);
    keep_time(&mut g, t + ms(2100));
    assert_eq!((g.clock, g.count(N::SetClock)), ((12, 1), 1));
    get("TIME\t90000\t0");
    get("TIME\t\t");
    // The weather: given when another game leads, told (not changed) when this one does.
    g.weather = 0x36A8_3D84;
    assert!(get("WEATHER\t54a69840\t0"));
    WEATHER_AT.set(None);
    keep_weather(&mut g, t);
    assert_eq!((g.weather, g.count(N::SetWeatherNow)), (0x54A6_9840, 1));
    keep_weather(&mut g, t + ms(5100));
    assert_eq!(g.count(N::SetWeatherNow), 1, "already the session's");
    get("WEATHER\t36a83d84\t0");
    g.weather = 0;
    keep_weather(&mut g, t + ms(5150));
    assert_eq!(g.weather, 0x36A8_3D84);
    get("WEATHER\t54a69840\t1");
    g.weather = 0x36A8_3D84;
    keep_weather(&mut g, t + ms(10_200));
    assert_eq!((g.weather, WEATHER_TOLD.get().map(|w| w.0)), (0x36A8_3D84, Some(0x36A8_3D84)));
    get("WEATHER\t0\t0");
    g.weather = 0x30FD_AF5C;
    keep_weather(&mut g, t + ms(15_300));
    assert_eq!(g.weather, 0x30FD_AF5C, "each game its own");
    get("WEATHER\tzz");
    // Hurt by another player, then healed by a script.
    let me = g.add(5, [0.; 3]);
    let mut own = Me::default();
    get("HURT\t9\t60");
    get("HURT\t9\t-5");
    get("HURT\t9\tnan");
    own_damage(&mut g, &mut own, me, Some(200), t);
    assert_eq!(g.entities[&5].health, 140);
    assert_eq!((own_health(), last_attacker().map(|a| a.0)), (Some((140, 200)), Some(9)));
    assert!(ask_health(999));
    own_damage(&mut g, &mut own, me, Some(140), t);
    assert_eq!(g.entities[&5].health, 200);
    // Characters and standing vehicles.
    get("CHAR\t4\t359C45C3DC9C9E9C");
    assert_eq!(character(4), Some(0x359C_45C3_DC9C_9E9C));
    get("CHAR\t4\t0000000000000000");
    assert_eq!(character(4), None);
    let mut world = World::default();
    get(&format!("VEH\t2\t{CAR_MODEL}\t20\t0\t5\t1.5"));
    get(&format!("VEH\t2\t{CAR_MODEL}\tinf\t0\t5\t1.5"));
    for i in 0..200 {
        world.tick(&mut g, [None, None], [0.; 3], t + ms(i * 16));
    }
    assert_eq!((g.next, world.parked.len(), world.parked[0].settled), (1, 1, true));
    // Sent again after a reconnection: the one here is kept.
    get(&format!("VEH\t2\t{CAR_MODEL}\t20\t0\t5\t1.5"));
    for i in 200..400 {
        world.tick(&mut g, [None, None], [0.; 3], t + ms(i * 16));
    }
    assert_eq!((g.next, world.parked.len()), (1, 1));
    get("VEHCLEAR\t20\t0\t5\t30");
    world.tick(&mut g, [None, None], [0.; 3], t + ms(7000));
    assert!(world.parked.is_empty() && !g.entities.contains_key(&1001));
    // The session's end takes the rest.
    g.submit(CAR_MODEL, [0.; 3], 0.);
    world.park(&mut g, h(1002), CAR_MODEL);
    session_ended();
    world.tick(&mut g, [None, None], [0.; 3], t + ms(7100));
    assert!(world.parked.is_empty() && !g.entities.contains_key(&1002));
    assert!(!get("POS\t1"));
}

#[test]
fn a_lost_connection_changes_nothing_here() {
    let _alone = alone();
    let (mut g, mut world) = (Fake::default(), World::default());
    let get = |line: &str| receive(&line.split('\t').collect::<Vec<_>>());
    let t = Instant::now();
    // 41 stays, 42 was moved by another, 43 was cleared, 44 is driven, 45 was left during the cut.
    for (id, x) in [(41, 10.), (42, 20.), (43, 30.), (44, 40.), (45, 50.)] {
        let car = g.add(id, [x, 0., 5.]);
        world.keys.insert(car, id as u32);
        if id != 44 {
            let told = (id != 45).then_some(([x, 0., 5.], [0.; 3]));
            world.parked.push(Parked { car, model: CAR_MODEL, settled: true, asked: None, told });
        }
    }
    let own = [Some(h(44)), Some(h(45))];
    world.driven = own[0];
    connection_lost();
    world.tick(&mut g, own, [0.; 3], t);
    assert_eq!((world.parked.len(), world.keys.len()), (4, 5), "nothing goes during the cut");
    for (id, x) in [(41, 10.), (42, 26.), (44, 35.), (45, 90.)] {
        get(&format!("VEH\t2\t{CAR_MODEL}\t{x}\t0\t5\t1.5\t{id}"));
    }
    synced();
    for i in 1..200 {
        world.tick(&mut g, own, [0.; 3], t + ms(i * 16));
    }
    let has = |world: &World, id: u64| world.parked.iter().any(|p| p.car == h(id));
    assert!(has(&world, 41) && has(&world, 42) && has(&world, 45) && !has(&world, 43));
    assert!(!g.entities.contains_key(&43), "cleared meanwhile");
    assert_eq!(world.keys.get(&h(44)), Some(&44), "the vehicle driven keeps its key");
    assert_eq!((g.entities[&41].at[0], g.entities[&42].at[0], g.entities[&44].at[0]), (10., 26., 40.));
    assert_eq!(g.entities[&45].at[0], 50., "left where this player left it");
    assert_eq!(g.next, 0, "none was made twice");
    session_ended();
    world.tick(&mut g, [None, None], [0.; 3], t + ms(9000));
}

#[test]
fn this_player_s_own_state() {
    let _alone = alone();
    let mut g = Fake::default();
    let ped = g.add(5, [1., 2., 3.]);
    let (mut me, mut world) = (Me::default(), World::default());
    let t = Instant::now();
    g.entities.get_mut(&5).unwrap().weapon = 0xC0DE;
    // One pull of the trigger is one shot, however often it is looked at.
    for on in [true, true, false, true, false] {
        g.camera = [0.25, 0., if on { 1. } else { 2. }];
        g.shooting = on;
        shots(&mut g, &mut me, ped, t);
    }
    let s = read_self(&mut g, &mut me, &world, ped, t).unwrap();
    assert_eq!(s.aim, [1., 0.25]);
    assert!(me.pending_aim.is_none());
    assert_eq!((s.health, s.weapon, s.shots, s.flags & SEATED, s.vehicle), (200, 0xC0DE, 2, 0, 0));
    assert!(s.at_ms > 0);
    // At the wheel of this player's own vehicle, then in another player's.
    g.submit(CAR_MODEL, [1., 2., 3.], 0.);
    g.inside.insert(5, 1001);
    let s = read_self(&mut g, &mut me, &world, ped, t).unwrap();
    assert_eq!((s.vehicle, s.owner, s.weapon), (CAR_MODEL, 0, 0));
    assert_eq!(s.flags, SEATED | ROTATION);
    g.contact = true;
    for expected in [IMPACT, 0] {
        assert_eq!(read_self(&mut g, &mut me, &world, ped, t).unwrap().flags & IMPACT, expected);
    }
    g.contact = false;
    g.spin = [2., 0., 0.];
    for (dt, expected) in [(100,0), (150,IMPACT), (200,0), (300,IMPACT), (1500,0)] {
        let state = read_self(&mut g, &mut me, &world, ped, t + ms(dt)).unwrap();
        assert_eq!(state.flags & IMPACT, expected);
    }
    world.cars.insert(8, h(1001));
    world.keys.insert(h(1001), 12);
    g.seats.insert((1001, 0), 11);
    g.seats.insert((1001, 2), 5);
    let s = read_self(&mut g, &mut me, &world, ped, t).unwrap();
    assert_eq!((s.vehicle, s.owner), (0, 8));
    assert_eq!(s.preferred_seat, Some(2));
}

#[test]
fn a_copy_wears_its_player_s_clothes() {
    let _alone = alone();
    use super::super::appearance::{Dress, capture, outfit_from, outfit_text};
    let mut g = Fake::default();
    g.add(1, [0.; 3]);
    g.wearing.insert(1, vec![(0xB, 2), (0xA, 1)]);
    let text = outfit_text(capture(&mut g, PED).unwrap());
    assert_eq!((text.as_str(), g.outfits_held), ("a:1,b:2", 0));
    let want = outfit_from(&text).unwrap();
    assert_eq!(outfit_from("a:1,zz"), None);
    assert_eq!(outfit_from(""), None);

    let copy = g.add(2, [0.; 3]);
    let mut d = Dress::default();
    let t = Instant::now();
    assert!(!d.step(&mut g, copy, &want, t));
    assert!(!d.step(&mut g, copy, &want, t + ms(50)), "not streamed in yet");
    g.streamed = true;
    assert!(d.step(&mut g, copy, &want, t + ms(100)));
    assert_eq!((g.wearing[&2].clone(), g.outfits_held), (want.clone(), 0));
    let calls = g.calls.len();
    assert!(d.step(&mut g, copy, &want, t + ms(5000)));
    assert_eq!(g.calls.len(), calls, "worn once");
    // One that never streams in is given up, and every outfit of the game's pool is given back.
    g.streamed = false;
    for i in 0..60 {
        d.step(&mut g, copy, &[(7, 7)], t + ms(6000 + i * 1000));
    }
    assert!(d.step(&mut g, copy, &[(7, 7)], t + ms(80_000)));
    assert_eq!(g.outfits_held, 0);
}

#[test]
fn a_parked_vehicle_receives_its_keyed_look() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(3, [0.; 3]);
    g.looks.insert(3, (0x10, vec![9]));
    let mut world = World::default();
    world.keys.insert(car, 42);
    world.parked.push(Parked { car, model: CAR_MODEL, settled: true, asked: None, told: None });
    assert!(receive(&["LOOK", "0", "42", "15", "1,4"]));
    let start = Instant::now();
    for i in 0..12 { world.paint_parked(&mut g, None, start + ms(i * 1000)); }
    assert_eq!(Look::of(&mut g, car).unwrap().text(), "15\t1,4");
    assert!(world.painting.is_empty());
}

#[test]
fn a_vehicle_takes_its_driver_s_look() {
    let _alone = alone();
    use super::super::appearance::{Look, Paint};
    let mut g = Fake::default();
    let car = g.add(3, [0.; 3]);
    g.looks.insert(3, (0x10, vec![9]));
    let want = Look::from("20", "3,2,4").unwrap();
    assert_eq!(want.text(), "20\t2,3,4");
    let (mut p, t) = (Paint::default(), Instant::now());
    for i in 0..12 {
        p.step(&mut g, car, &want, t + ms(i * 1000));
    }
    let mut have = g.looks[&3].clone();
    have.1.sort_unstable();
    assert_eq!(have, (0x20, vec![2, 3, 4]));
    assert_eq!((g.count(N::VehiclePreset), g.count(N::VehicleItemOn), g.count(N::VehicleItemOff)), (1, 1, 1));
}

#[test]
fn a_moved_object_is_moved_for_the_others() {
    let _alone = alone();
    use super::super::appearance::{Moved, Objects};
    let mut g = Fake::default();
    let o = g.add(4, [5., 0., 1.]);
    g.entities.get_mut(&4).unwrap().model = 0xBEEF;
    let moved = Moved::from_fields(&"PROP\tbeef\t5\t0\t1\t8\t1\t1\t0\t0\t90\t1".split('\t').collect::<Vec<_>>()).unwrap();
    let (mut objects, t) = (Objects::default(), Instant::now());
    objects.tick(&mut g, [500., 0., 0.], std::iter::once(moved), t);
    assert_eq!(g.entities[&4].at, [5., 0., 1.], "too far to be loaded");
    objects.tick(&mut g, [0.; 3], std::iter::empty(), t + ms(1100));
    assert_eq!((g.entities[&4].at, g.broken.len()), ([8., 1., 1.], 4));
    // Not told back; one this player moves is.
    for i in 2..8 {
        objects.tick(&mut g, [0.; 3], std::iter::empty(), t + ms(1100 * i));
    }
    assert!(Moved::from_fields(&["PROP", "0"]).is_none());
    let _ = o;
}

#[test]
fn an_explosion_is_told_once_and_made_once() {
    let _alone = alone();
    let get = |line: &str| receive(&line.split('\t').collect::<Vec<_>>());
    let (t, world) = (Instant::now(), World::default());
    let mut g = Fake::default();
    let mut b = Blasts::default();
    // One goes off 30 m away: found within 3 m, its kind too.
    g.blasts.push(([30., -12., 4.], 7));
    b.tick(&mut g, &world, [0.; 3], t);
    let (at, _, kind) = *b.seen.back().unwrap();
    assert_eq!(kind, 7);
    assert!(gap(at, [30., -12., 4.]) < 3., "{at:?}");
    let asked = g.count(N::ExplosionIn);
    assert!(asked < 120, "{asked} questions");
    // Still burning: not told again.
    b.tick(&mut g, &world, [0.; 3], t + ms(200));
    assert_eq!(b.seen.len(), 1);
    // Another player's, where one already went off here: not made twice.
    assert!(get("BLAST\t4\t31\t-12\t4\t7"));
    b.tick(&mut g, &world, [0.; 3], t + ms(250));
    assert_eq!(g.count(N::AddExplosion), 0);
    // Elsewhere: made here, and not told back when it is seen.
    g.blasts.clear();
    get("BLAST\t4\t-50\t20\t2\t3");
    get("BLAST\t4\tx\t20\t2\t3");
    get("BLAST\t4\t1\t2\t3\t900");
    b.tick(&mut g, &world, [0.; 3], t + ms(400));
    assert_eq!((g.count(N::AddExplosion), g.blasts[0]), (1, ([-50., 20., 2.], 3)));
    b.tick(&mut g, &world, [0.; 3], t + ms(600));
    assert_eq!(b.seen.len(), 2, "its own explosion is not a new one");
    // Nothing around: one question every 150 ms.
    g.blasts.clear();
    let before = g.count(N::ExplosionIn);
    b.tick(&mut g, &world, [0.; 3], t + ms(10_000));
    assert_eq!(g.count(N::ExplosionIn), before + 1);
    assert!(b.seen.is_empty(), "forgotten after 6 s");
}

#[test]
fn the_crowd_is_told_by_one_game_and_shown_by_the_others() {
    let _alone = alone();
    let get = |line: &str| receive(&line.split('\t').collect::<Vec<_>>());
    let (t, world) = (Instant::now(), World::default());
    let mut g = Fake::default();
    let me = g.add(1, [0.; 3]);
    g.entities.get_mut(&1).unwrap().model = 9;
    for (id, x) in [(2, 10.), (3, 40.), (4, 300.)] {
        g.add(id, [x, 0., 0.]);
        g.entities.get_mut(&id).unwrap().model = 0x6F4A_92E7_7592_F563;
    }
    let mut c = Crowd::default();
    // Leading, someone near: its pedestrians are listed (not its own character, not those far away).
    c.tick(&mut g, &world, me, [0.; 3], (true, true), t);
    let told: Vec<_> = c.serials.iter().map(|(p, _)| *p).collect();
    assert_eq!(told, vec![h(2), h(3)]);
    let first = c.serials.clone();
    c.tick(&mut g, &world, me, [0.; 3], (true, true), t + ms(600));
    assert_eq!(c.serials, first, "the same pedestrian keeps its serial");
    // Nobody to see them: nothing is listed.
    let asked = g.count(N::Near);
    c.tick(&mut g, &world, me, [0.; 3], (true, false), t + ms(1200));
    assert_eq!(g.count(N::Near), asked);
    // Another game leads: its walkers are shown here, bad ones left out, the nearest first.
    assert!(get("CROWD\t3\t5,6f4a92e77592f563,20,0,1,1.5,1.2;6,6f4a92e77592f563,5,0,1,0,0;7,zz,1,1,1,0,0;8,6f4a92e77592f563,500,0,0,0,0"));
    c.tick(&mut g, &world, me, [0.; 3], (false, true), t + ms(1300));
    let shown = c.shown([0.; 3]);
    assert_eq!(shown.iter().map(|(_, p)| p.player_id).collect::<Vec<_>>(), vec![walker_id(3, 6), walker_id(3, 5)]);
    let (_, w) = &shown[1];
    assert_eq!((w.character, w.heading, w.speed, w.server_time_ms), (Some(0x6F4A_92E7_7592_F563), 1.5, 1.2, None));
    assert!(super::super::features::enabled(super::super::features::Feature::Pedestrians) == false, "its own pedestrians stop");
    // No longer told: the copies go after 3 s, and its own pedestrians come back.
    c.tick(&mut g, &world, me, [0.; 3], (false, true), t + ms(4400));
    assert!(c.shown([0.; 3]).is_empty());
    assert!(super::super::features::enabled(super::super::features::Feature::Pedestrians));
}

#[test]
fn what_a_game_script_holds_stays_hidden_until_it_is_a_player_s() {
    let _alone = alone();
    super::super::features::reset();
    super::super::rules::world_mode(false);
    super::super::rules::receive(&["RULES", &(1_048_575u32 & !262_144).to_string()]);
    let (mut g, mut sweep, world, t) = (Fake::default(), Sweep::default(), World::default(), Instant::now());
    g.add(2, [2., 0., 0.]);
    g.entities.get_mut(&2).unwrap().model = CAR_MODEL;
    g.scenes.push(2);
    g.held.push(2);
    sweep.tick(&mut g, &world, [None; 2], PED, &[], &[], [0.; 3], t);
    assert!(g.alive(h(2)), "never deleted: its script holds it");
    assert_eq!(g.count(N::ScriptVisible), 1);
    // Before the next sweep: hidden again all the same.
    sweep.tick(&mut g, &world, [None; 2], PED, &[], &[], [0.; 3], t + ms(20));
    assert_eq!(g.count(N::ScriptVisible), 2);
    assert_eq!(g.calls.last(), Some(&(N::Visible, vec![1, 2, 0, 0])));
    // It is this player's character now: shown, and left alone.
    sweep.tick(&mut g, &world, [None; 2], h(2), &[], &[], [0.; 3], t + ms(40));
    assert_eq!(g.calls.last(), Some(&(N::Visible, vec![1, 2, 1, 0])));
    assert!(sweep.hidden.is_empty());
    super::super::rules::session_ended();
}

/// The vehicle a player left went away when they sat in another one.
#[test]
fn the_vehicle_left_stays_when_another_one_is_taken() {
    let _alone = alone();
    super::super::features::reset();
    super::super::rules::world_mode(false);
    super::super::rules::receive(&["RULES", &(1_048_575u32 & !524_288).to_string()]);
    let (mut g, mut world, t) = (Fake::default(), World::default(), Instant::now());
    for id in [2, 4] {
        g.add(id, [id as f32 * 4., 0., 0.]);
        g.entities.get_mut(&id).unwrap().model = CAR_MODEL;
    }
    let (first, second) = (h(2), h(3));
    let mut at = 0;
    let mut step = |g: &mut Fake, world: &mut World, own: [Option<Handle>; 2]| {
        at += 300;
        world.tick(g, own, [0.; 3], t + ms(at));
        Sweep::default().tick(g, world, own, PED, &[], &[], [0.; 3], t + ms(at));
    };
    step(&mut g, &mut world, [Some(first), Some(first)]);
    assert!(!g.alive(h(4)), "the game's own one goes");
    step(&mut g, &mut world, [None, Some(first)]);
    g.add(3, [12., 0., 0.]);
    g.entities.get_mut(&3).unwrap().model = CAR_MODEL;
    // Straight into the other one, just made: the first is neither driven nor the last one driven.
    step(&mut g, &mut world, [Some(second), Some(second)]);
    step(&mut g, &mut world, [Some(second), Some(second)]);
    assert!(g.alive(first) && world.standing(first));
    // Back in the first, with no moment on foot seen: both stay, each looked after once.
    step(&mut g, &mut world, [Some(first), Some(first)]);
    assert_eq!((g.alive(second), world.standing(second), world.standing(first)), (true, true, false));
    super::super::rules::session_ended();
}

#[test]
fn what_is_hidden_is_silent_until_it_is_given_back() {
    let mut g = Fake::default();
    g.add(2, [2., 0., 0.]);
    let mut sweep = Sweep::default();
    sweep.hide(&mut g, h(2), true);
    assert!(g.calls.contains(&(N::EngineOn, vec![1, 2, 0, 1, 1])));
    assert!(g.calls.contains(&(N::MuteSirens, vec![1, 2, 1])) && g.calls.contains(&(N::SirenSet, vec![1, 2, 0])) && g.calls.contains(&(N::SpecialLights, vec![1, 2, 0])));
    sweep.hold(&mut g, (true, true), |_| true);
    assert!(g.calls.contains(&(N::MuteSirens, vec![1, 2, 0])));
    assert!(g.calls.contains(&(N::EngineOn, vec![1, 2, 0, 1, 0])));
}

#[test]
fn scenes_and_parked_cars_go_alone_by_their_rule() {
    let _alone = alone();
    super::super::features::reset();
    let sweep = |g: &mut Fake, off: u32| {
        super::super::rules::receive(&["RULES", &(1_048_575 & !off).to_string()]);
        Sweep::default().tick(g, &World::default(), [None; 2], PED, &[], &[], [0.; 3], Instant::now());
        super::super::rules::session_ended();
    };
    let mut g = Fake::default();
    for id in 2..=5 {
        g.add(id, [id as f32, 0., 0.]);
        g.entities.get_mut(&id).unwrap().model = CAR_MODEL;
    }
    sweep(&mut g, 0);
    assert_eq!(g.entities.len(), 4, "both rules on: nothing goes");
    // 2 is in a street scene, 3 only walks.
    g.scenes.push(2);
    sweep(&mut g, 262_144);
    assert_eq!(g.entities.keys().copied().collect::<Vec<_>>(), vec![3, 4, 5]);
    // 3 has a driver, 4 rolls, 5 is parked.
    g.seats.insert((3, u64::from(u32::MAX)), 9);
    g.entities.get_mut(&4).unwrap().velocity = [3., 0., 0.];
    // (Held by nobody: deleted, not silenced.)
    sweep(&mut g, 524_288);
    assert_eq!(g.entities.keys().copied().collect::<Vec<_>>(), vec![3, 4]);
}

#[test]
fn ambient_traffic_preserves_player_cars_and_avoids_existing_handles() {
    let _alone = alone();
    let mut g = Fake::default();
    let mut traffic = Traffic::default();
    let world = World::default();
    let start = Instant::now();
    g.submit(CAR_MODEL, [0.; 3], 0.);
    let list = format!("1,{CAR_MODEL:x},0,0,0,0,0,0,0;2,{CAR_MODEL:x},0,0,0,0,0,0,0");
    receive(&["TRAFFIC", "2", &list]);
    for i in 0..4 {
        traffic.tick(&mut g, &world, [None; 2], [0.; 3], (false, true), start + ms(i * 50));
    }
    let first = traffic.copies[&(2,1)].car.unwrap();
    let second = traffic.copies[&(2,2)].car.unwrap();
    assert_ne!(first, second);
    assert!(![first,second].contains(&h(1001)));
    channels(16383 & !8192);
    traffic.tick(&mut g, &world, [Some(first), None], [0.; 3], (false, true), start + ms(250));
    assert!(traffic.copies.is_empty());
    assert!(g.alive(first) && g.alive(h(1001)) && !g.alive(second));
}

#[test]
fn traffic_seats_respect_existing_occupants() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(77, [0.; 3]);
    let other = g.add(42, [0.; 3]);
    g.occupied = 128;
    assert!(!seat_traffic_occupant(&mut g, other, car, SEATS[0]));
    g.occupied = 0;
    for (i,seat) in SEATS.into_iter().enumerate() {
        let id = i as u64 + 7;
        let ped = g.add(id, [0.; 3]);
        g.entities.get_mut(&id).unwrap().model = id;
        assert!(seat_traffic_occupant(&mut g, ped, car, seat));
        assert!(seat_traffic_occupant(&mut g, ped, car, seat));
        assert!(!seat_traffic_occupant(&mut g, other, car, seat));
    }
    assert_eq!(g.count(N::IntoVehicle),4);
    assert_eq!(traffic_seats(&mut g,&World::default(),car),[7,8,9,10]);
}

#[test]
fn traffic_replays_an_impact_once_per_report() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(77,[0.;3]);
    let now = Instant::now();
    let mut traffic = Traffic::default();
    let r = riders_of(7,"1,ab,0,0,0,1,2,3,4,1234,0,bc,99,1,-2,90,1,-2,3")[0];
    assert_eq!(r.occupants,[0x1234,0,0xbc,0x99]);
    assert!(riders_of(7,"1,ab,0,0,0,1,2,3,4,1234,0,bc,99,1,-2,361").is_empty());
    traffic.copies.insert((7,1),Copied {rider:Some(r),car:Some(car),told:Some(now),..Copied::default()});
    for t in [now,now+ms(20)] {
        traffic.drive(&mut g,&World::default(),[None;2],[0.;3],t);
    }
    assert_eq!(g.count(N::SetRotation),1);
    assert_eq!(g.count(N::SetVelocity),1);
    assert_eq!(g.count(N::SetTurning),1);
}

#[test]
fn disabling_channels_clears_queued_updates_but_keeps_independent_channels() {
    let _alone = alone();
    receive(&["TIME","123","2000"]);
    receive(&["LOOK","1","42","ab","1,4"]);
    receive(&["DMG","1","42","0102040878fa"]);
    channels(16383 & !(128 | 512));
    {
        let q = inbox();
        assert!(q.clock.is_none() && q.looks.is_empty());
        assert!(q.damage.contains_key(&42));
    }
    channels(16383 & !2);
    assert!(inbox().damage.is_empty());
}

#[test]
fn driver_signals_expire_and_do_not_spam_native_setters() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(77, [0.;3]);
    let now = Instant::now();
    let mut receiver = signals::Receiver::default();
    let state = signals::Signals::parse(&["1","1","-","30"]).unwrap();
    for dt in [0, 40, 100] {
        receiver.apply(&mut g,car,Some((state,now)),now+ms(dt));
    }
    assert_eq!(g.count(N::HornPlay),1);
    assert_eq!(g.count(N::SirenSet),1);
    assert_eq!(g.count(N::Lights),1);
    assert_eq!(g.count(N::Beam),1);
    assert_eq!(g.count(N::Indicator),2);
    receiver.apply(&mut g,car,Some((state,now)),now+ms(500));
    assert_eq!(g.count(N::HornStop),1);
    assert_eq!(g.count(N::SirenSet),1);
    receiver.apply(&mut g,car,Some((state,now)),now+ms(2600));
    assert_eq!(g.count(N::SirenSet),2);
    assert_eq!(g.count(N::Lights),2);
    assert_eq!(g.count(N::Indicator),4);
    receive(&["SIGNAL","5","7","1","1","-","30"]);
    assert_eq!(inbox().signals.get(&7).unwrap().0,5);
    channels(16383 & !2);
    assert!(inbox().signals.is_empty());
}

#[test]
fn shared_climate_expires() {
    let _alone = alone();
    let mut g = Fake::default();
    g.weather = 1;
    WEATHER_AT.set(None);
    FORCED_CLIMATE.set(None);
    receive(&["WEATHER", "00000001", "0", "0.625", "12.5"]);
    let t = Instant::now();
    keep_weather(&mut g, t);
    keep_weather(&mut g, t + ms(5100));
    assert_eq!(g.count(N::SetRain), 1);
    assert_eq!(g.count(N::SetWindSpeed), 1);
    assert_eq!(FORCED_CLIMATE.get(), Some([0.625, 12.5]));
    keep_weather(&mut g, t + ms(15100));
    assert!(FORCED_CLIMATE.get().is_none());
    for n in [N::SetRain, N::SetWindSpeed] {
        assert_eq!(g.count(n), 2);
        assert!(g.calls.contains(&(n, vec![bits(-1.)])));
    }
    receive(&["WEATHER", "00000001", "0", "NaN", "12.5"]);
    assert!(inbox().climate.is_none());
    receive(&["WEATHER", "00000000", "0"]);
    WEATHER_AT.set(None);
}

#[test]
fn shared_direction_releases_and_does_not_repeat() {
    let _alone = alone();
    let mut g = Fake::default();
    let t = Instant::now();
    WEATHER_AT.set(None);
    FORCED_DIRECTION.set(None);
    receive(&["WEATHER","00000000","1","W=90"]);
    keep_weather(&mut g, t);
    assert!(g.calls.contains(&(N::WindDirection,vec![bits(90f32.to_radians())])));
    receive(&["WEATHER","00000001","0","W=90","0.1","12"]);
    assert_eq!(inbox().climate.map(|c| c.0), Some([0.1,12.]));
    keep_weather(&mut g,t+ms(5100));
    assert_eq!(g.count(N::WindDirection),1);
    receive(&["WEATHER","00000000","0"]);
    keep_weather(&mut g,t+ms(10200));
    assert_eq!(g.count(N::ClearWind),1);
    WEATHER_AT.set(None);
}

#[test]
fn one_native_launch_uses_relative_origin_and_initial_velocity() {
    let _alone = alone();
    let mut g = Fake::default();
    let ped = g.add(5,[10.,20.,30.]);
    let obj = g.add(6,[11.,20.,31.]);
    g.projectile = Some(obj);
    g.entities.get_mut(&5).unwrap().weapon = 123;
    g.entities.get_mut(&6).unwrap().velocity = [30.,0.,0.];
    g.shooting = true;
    let mut me = Me::default();
    shots(&mut g,&mut me,ped,Instant::now());
    g.entities.get_mut(&6).unwrap().at[0] += 5.;
    let now = Instant::now();
    let s = read_self(&mut g,&mut me,&World::default(),ped,now).unwrap();
    assert_eq!(s.flight,Some([1.,0.,1.,30.,0.,0.]));
    assert!(launch_sample(&mut g,&mut me,ped).is_none());
    let mut p = standing();
    p.weapon_hash = Some(123);
    p.flight = s.flight;
    p.shots = Some(1);
    let mut c = Copy { shots: Some(0), ..Copy::default() };
    for _ in 0..2 { c.shoots(&mut g,&p,ped,0,now); }
    assert_eq!(g.count(N::Shoot),1);
    let args = &g.calls.iter().find(|c| c.0 == N::Shoot).unwrap().1;
    assert_eq!(v(args),[11.,20.,31.]);
    assert_eq!(v(&args[2..]),[161.,20.,31.]);
    assert_eq!((args[4],args[10]),(0,bits(30.)));
    assert!(!valid_flight(&[5.,0.,0.,30.,0.,0.]));
    assert!(!valid_flight(&[0.,0.,0.,f32::NAN,0.,0.]));
}

#[test]
fn normal_packet_does_not_cancel_impact() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(7,[0.,0.,10.]);
    let mut c = Copy::default();
    let mut p = driving();
    let t = Instant::now();
    p.state_flags = Some(IMPACT | ROTATION);
    p.spin = Some([1.,2.,3.]);
    c.follow(&mut g,&p,car,None,t);
    p.state_flags = Some(ROTATION);
    p.server_time_ms = Some(5050);
    c.follow(&mut g,&p,car,None,t+ms(50));
    assert_eq!(g.count(N::SetVelocity),1);
    assert_eq!(g.count(N::SetTurning),1);
    c.follow(&mut g,&p,car,None,t+ms(110));
    assert_eq!(g.count(N::SetVelocity),2);
}

/// The last front wheel angle a copy was given.
fn last_wheel(g: &Fake) -> f32 {
    g.calls.iter().rev().find(|c| c.0 == N::SteerBias).map_or(0., |c| f32::from_bits(c.1[2] as u32))
}

#[test]
fn the_wheels_follow_the_turn_both_ways_and_stay_at_a_stop() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(7, [0., 0., 10.]);
    let mut c = Copy::default();
    let mut p = driving();
    p.state_flags = Some(0);
    let t = Instant::now();
    // Forward along +y (heading 0), turning left (the heading grows).
    p.velocity = Some([0., 10., 0.]);
    for i in 0..60u64 {
        p.heading = 0.3 * i as f32 * 0.016;
        p.position = [0., 10. * i as f32 * 0.016, 10.];
        g.entities.get_mut(&7).unwrap().heading = p.heading;
        c.follow(&mut g, &p, car, None, t + ms(i * 16));
    }
    let left = last_wheel(&g);
    assert!(left > 0.05, "left turn shows wheels left: {left}");
    // The same turn backing up: the wheels are turned the other way.
    let mut c = Copy::default();
    p.velocity = Some([0., -10., 0.]);
    for i in 0..60u64 {
        p.heading = 0.3 * i as f32 * 0.016;
        p.position = [0., -10. * i as f32 * 0.016, 10.];
        g.entities.get_mut(&7).unwrap().at = p.position;
        g.entities.get_mut(&7).unwrap().heading = p.heading;
        c.follow(&mut g, &p, car, None, t + ms(i * 16));
    }
    let back = last_wheel(&g);
    assert!(back < -0.05, "backing up turns them the other way: {back}");
    // Slowing to walking pace: held as they were, not snapped straight.
    p.velocity = Some([0., -0.5, 0.]);
    c.follow(&mut g, &p, car, None, t + ms(60 * 16));
    assert_eq!(last_wheel(&g), back);
}

#[test]
fn against_this_player_s_car_the_copy_is_left_to_the_physics() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(7, [0., 0., 10.]);
    let mine = g.add(8, [0., 3., 10.]);
    let mut c = Copy::default();
    let mut p = driving();
    p.state_flags = Some(0);
    p.velocity = Some([0., 5., 0.]);
    p.position = [0., 1., 10.];
    let t = Instant::now();
    g.contact = true;
    c.follow(&mut g, &p, car, Some(mine), t);
    c.follow(&mut g, &p, car, Some(mine), t + ms(16));
    assert_eq!((g.count(N::SetVelocity), g.count(N::SetCoords)), (0, 0), "not pushed into it");
    // Against something else, far from where its player is: put there, not ground along it.
    g.entities.get_mut(&8).unwrap().at = [100., 100., 10.];
    p.position = [0., 6., 10.];
    c.follow(&mut g, &p, car, Some(mine), t + ms(32));
    assert_eq!(g.count(N::SetCoords), 1);
    // Once apart, followed again.
    g.contact = false;
    p.position = [0., 6.5, 10.];
    c.follow(&mut g, &p, car, Some(mine), t + ms(400));
    assert_eq!(g.count(N::SetVelocity), 1);
}

#[test]
fn a_trigger_held_down_counts_its_burst() {
    let _alone = alone();
    let mut g = Fake::default();
    let ped = g.add(1, [0., 0., 10.]);
    let mut me = Me::default();
    let t = Instant::now();
    // A single pull, seen over a few frames: one shot.
    g.shooting = true;
    for i in 0..4 {
        shots(&mut g, &mut me, ped, t + ms(i * 12));
    }
    g.shooting = false;
    shots(&mut g, &mut me, ped, t + ms(60));
    assert_eq!(me.shots, 1);
    // Held one second: about nine.
    g.shooting = true;
    for i in 0..84 {
        shots(&mut g, &mut me, ped, t + ms(200 + i * 12));
    }
    assert!((9..=10).contains(&me.shots.wrapping_sub(1)), "{}", me.shots);
}

#[test]
fn a_copy_s_car_burns_and_blows_up_with_its_driver_s() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(7, [10., 0., 0.]);
    let mut c = Copy::default();
    let p = driving();
    let t = Instant::now();
    BLASTS.with_borrow_mut(|b| b.seen.clear());
    // Engine dead in the driver's game, no explosion by it: hurt here, not blown up.
    c.wreck(&mut g, &p, car, true, t);
    assert_eq!((g.count(N::AddExplosion), c.drive.wrecked), (0, false));
    // An explosion by it a moment ago (told by its driver's game, or made by this player): blown up once.
    BLASTS.with_borrow_mut(|b| b.seen.push_back(([11., 1., 0.], t, 7)));
    c.wreck(&mut g, &p, car, true, t + ms(500));
    c.wreck(&mut g, &p, car, true, t + ms(1000));
    assert_eq!((g.count(N::AddExplosion), c.drive.wrecked), (1, true));
    // One long gone does not count.
    let mut late = Copy::default();
    late.wreck(&mut g, &p, car, true, t + ms(WRECK_MS + 100));
    assert_eq!(g.count(N::AddExplosion), 1);
    // Repaired in its driver's game: kept whole again.
    c.wreck(&mut g, &p, car, false, t + ms(5000));
    assert!(!c.drive.wrecked && !c.drive.burning);
    BLASTS.with_borrow_mut(|b| b.seen.clear());
}

#[test]
fn a_copy_shot_down_here_only_gets_up_again() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let t = Instant::now();
    let p = standing();
    // Down in this game, standing in its player's: a moment of stagger, then up.
    g.down = true;
    c.step(&mut g, &mut world, around(), &p, PED, t);
    assert_eq!(g.count(N::ClearTasksNow), 0);
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(DOWN_MS + 10));
    assert_eq!(g.count(N::ClearTasksNow), 1);
    // Its player fell too: it stays down.
    let mut fell = standing();
    fell.state_flags = Some(FALLEN);
    c.step(&mut g, &mut world, around(), &fell, PED, t + ms(600));
    c.step(&mut g, &mut world, around(), &fell, PED, t + ms(1200));
    assert_eq!(g.count(N::ClearTasksNow), 1);
}

#[test]
fn a_fall_keeps_this_player_down_a_moment_and_always_ends() {
    let _alone = alone();
    let (mut g, mut me, t) = (Fake::default(), Me::default(), Instant::now());
    g.add(PED[1], [0.; 3]);
    stay_down(&mut g, &mut me, PED, true, false, t);
    stay_down(&mut g, &mut me, PED, false, false, t + ms(1000));
    assert_eq!((g.count(N::BlockGetUp), g.count(N::UnblockGetUp)), (1, 0));
    stay_down(&mut g, &mut me, PED, false, false, t + ms(STAY_DOWN_MS + 10));
    assert_eq!((g.count(N::BlockGetUp), g.count(N::UnblockGetUp)), (1, 1));
    // Dead while down: ended at once, and a fall while dead holds nothing.
    stay_down(&mut g, &mut me, PED, true, false, t + ms(5000));
    stay_down(&mut g, &mut me, PED, true, true, t + ms(5100));
    assert_eq!((g.count(N::BlockGetUp), g.count(N::UnblockGetUp)), (2, 2));
}

#[test]
fn a_fall_told_for_too_long_is_no_longer_shown() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let t = Instant::now();
    let mut p = standing();
    p.state_flags = Some(FALLEN);
    for i in 0..20 {
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 250));
    }
    let knocked = g.count(N::KnockOut);
    assert!((4..=6).contains(&knocked), "a real fall is shown: {knocked}");
    for i in 20..60 {
        c.step(&mut g, &mut world, around(), &p, PED, t + ms(i * 250));
    }
    assert_eq!(g.count(N::KnockOut), knocked, "not past {FALL_MOST_MS} ms");
}

#[test]
fn a_vehicle_the_game_will_not_seat_it_in_is_given_up() {
    let _alone = alone();
    let mut g = Fake::default();
    g.add(1, [0., 0., 10.]);
    let car = g.add(9, [0., 0., 10.]);
    let mut c = Copy::default();
    let t = Instant::now();
    g.without.push(N::EnterVehicle); // only the "at once" way, which the fake never takes here
    for i in 0..20u64 {
        c.board(&mut g, PED, car, 0, true, t + ms(i * 1100));
    }
    assert_eq!(g.count(N::IntoVehicle), BOARD_TRIES as usize);
}

#[test]
fn a_rocket_waits_for_its_flight() {
    let _alone = alone();
    let (mut g, mut world, mut c) = (Fake::default(), World::default(), Copy { health: 200, ..Copy::default() });
    g.add(1, [0., 0., 10.]);
    let t = Instant::now();
    let mut p = standing();
    (p.weapon_hash, p.shots, p.aim) = (Some(0x7115_D13A), Some(1), Some([0., 0.]));
    c.step(&mut g, &mut world, around(), &p, PED, t);
    // A first rocket with its flight: the weapon is known to throw its shots.
    (p.shots, p.flight) = (Some(2), Some([0., 0.5, 0.5, 0., 40., 0.]));
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(16));
    let fast = |g: &Fake| g.calls.iter().filter(|c| c.0 == N::Shoot && f32::from_bits(c.1[10] as u32) > 0.).count();
    assert_eq!((g.count(N::Shoot), fast(&g)), (1, 1));
    // The next one comes before its flight: held, then shot with it.
    (p.shots, p.flight) = (Some(3), Some([0., 0.5, 0.5, 0., 40., 0.]));
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(32));
    assert_eq!(g.count(N::Shoot), 1, "the same flight is not used twice: held");
    p.flight = Some([0., 0.5, 0.5, 1., 40., 0.]);
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(150));
    assert_eq!((g.count(N::Shoot), fast(&g)), (2, 2));
    // One whose flight never comes is shot all the same, a moment later.
    p.shots = Some(4);
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(200));
    c.step(&mut g, &mut world, around(), &p, PED, t + ms(200 + FLIGHT_WAIT_MS + 10));
    assert_eq!(g.count(N::Shoot), 3);
}

#[test]
fn shots_on_a_copy_s_car_are_told_and_given_back() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(7, [10., 0., 0.]);
    let mut c = Copy::default();
    c.car_hits(&mut g, around(), car, 5, Instant::now());
    assert_eq!(c.drive.kept, Some((1., 1.)));
    // Shot here: what it lost is given back, its driver's game decides.
    g.hurt_by_me = true;
    g.entities.get_mut(&7).unwrap().damage[4] = 200;
    c.car_hits(&mut g, around(), car, 5, Instant::now());
    assert_eq!(g.entities[&7].damage[4], 250);
    assert_eq!(g.count(N::DamagedBy), 1);
    assert_eq!(c.drive.owed, (50, 0));
    c.car_hits(&mut g, around(), car, 5, Instant::now());
    assert_eq!(c.drive.owed, (0, 0));
    // Burning in its driver's game: left hurt.
    c.drive.burning = true;
    g.entities.get_mut(&7).unwrap().damage[5] = 100;
    c.car_hits(&mut g, around(), car, 5, Instant::now());
    assert_eq!(g.entities[&7].damage[5], 100);
}

#[test]
fn another_player_s_shots_hurt_this_player_s_car() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(3, [0.; 3]);
    let mut world = World::default();
    world.keys.insert(car, 42);
    assert!(receive(&["VHURT", "6", "42", "50", "25"]));
    assert!(receive(&["VHURT", "6", "41", "50", "25"]));
    assert!(receive(&["VHURT", "6", "42", "251", "0"]));
    world.take_car_hurt(&mut g, Some(car));
    assert_eq!((g.entities[&3].damage[4], g.entities[&3].damage[5]), (200, 225));
}

#[test]
fn a_pushed_parked_car_is_told_and_put_there_elsewhere() {
    let _alone = alone();
    let mut g = Fake::default();
    let car = g.add(3, [0.; 3]);
    let mut world = World::default();
    world.keys.insert(car, 42);
    world.parked.push(Parked { car, model: CAR_MODEL, settled: true, asked: None, told: None });
    world.tell_moves(&mut g, None, [0.; 3]);
    assert_eq!(world.parked[0].told, Some(([0.; 3], [0.; 3])));
    // Pushed 2 m and still: told.
    g.entities.get_mut(&3).unwrap().at = [2., 0., 0.];
    world.tell_moves(&mut g, None, [0.; 3]);
    assert_eq!(world.parked[0].told.map(|t| t.0), Some([2., 0., 0.]));
    // Another game turned it over: put there.
    assert!(receive(&["VEHMOVE", "42", "5", "1", "0", "0", "170", "90"]));
    world.take_moves(&mut g, None);
    assert_eq!(g.entities[&3].at, [5., 1., 0.]);
    assert!(g.count(N::SetRotation) >= 1);
    assert!(!moved_enough([0.; 3], [0., 0., 179.], [0.; 3], [0., 0., -179.]));
    assert!(moved_enough([0.; 3], [0.; 3], [0.; 3], [0., 25., 0.]));
}
