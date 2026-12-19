use super::*;
use std::sync::atomic::{AtomicBool, Ordering};
use viengine_hle::vehicle::{PlayerPosition, Seat};
use windows_sys::Win32::UI::{
    Input::KeyboardAndMouse::*,
    WindowsAndMessaging::{GetForegroundWindow, GetWindowThreadProcessId},
};

static CAMERA: OnceLock<usize> = OnceLock::new();
static ACTIVE: AtomicBool = AtomicBool::new(false);
static TOGGLE: AtomicBool = AtomicBool::new(false);
/// Metres a second; four times that with Shift. W A S D move, Space goes up and C down.
static SPEED: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(10);
pub(crate) fn set_flight_speed(speed: u32) -> bool {
    let good = (1..=200).contains(&speed);
    if good {
        SPEED.store(speed, Ordering::Relaxed);
    }
    good
}
/// The server says who its admins are (`ROLE`), and only they fly.
fn allowed_here() -> bool {
    crate::multiplayer::network::session_admin() && CAMERA.get().is_some()
}
pub(crate) fn menu_command(command: &str) -> Option<String> {
    if !allowed_here() {
        return None;
    }
    if command == "can" {
        return Some("1".into());
    }
    let mut pid = 0;
    // SAFETY: only query the menu controls while the game owns focus.
    unsafe {
        GetWindowThreadProcessId(GetForegroundWindow(), &mut pid);
    }
    if pid != std::process::id() {
        return None;
    }
    let down = |key: u16| unsafe { GetAsyncKeyState(key.into()) } < 0;
    match command {
        "keys" => Some(
            ((down(VK_F1) as u8)
                | ((down(VK_RETURN) as u8) << 1)
                | ((down(VK_ESCAPE) as u8) << 2)
                | ((flying() as u8) << 3))
                .to_string(),
        ),
        "toggle"
            if crate::multiplayer::network::rehearsal_id().is_none()
                && crate::multiplayer::local_player_sample()
                    .is_some_and(|p| matches!(p.seat, Seat::None)) =>
        {
            TOGGLE.store(true, Ordering::Release);
            Some("1".into())
        }
        _ => None,
    }
}
pub(crate) fn flying() -> bool {
    ACTIVE.load(Ordering::Acquire)
}
pub(super) fn install(image: &LoadedImage, first: u32, hits: &[Hit]) {
    let mut found = hits.iter().filter(|h| h.hash == 0x7A22D9359FD97A42);
    if let (Some(h), None) = (found.next(), found.next()) {
        if let Ok(addr) = image.code_address(first + h.start as u32) {
            let _ = CAMERA.set(addr);
        }
    }
}
unsafe extern "C" {
    fn characters_yaw(api: &Api, cam: usize, yaw: *mut f32) -> i32;
}
#[derive(Default)]
struct Flight {
    anchor: Option<([u64; 2], [f32; 3], Instant)>,
}
fn advance(p: &mut [f32; 3], yaw: f32, forward: f32, right: f32, up: f32, step: f32) {
    let (s, c) = yaw.sin_cos();
    p[0] += (right * c - forward * s) * step;
    p[1] += (right * s + forward * c) * step;
    p[2] += up * step;
}
pub(crate) fn flight_tick(sample: Option<(PlayerPosition, [u64; 2])>, seat: Seat, now: Instant) {
    thread_local! { static STATE:std::cell::RefCell<Flight>=Default::default(); }
    let toggle = TOGGLE.swap(false, Ordering::AcqRel);
    if !allowed_here() && !flying() {
        return;
    }
    STATE.with_borrow_mut(|state| {
        let allowed = allowed_here()
            && matches!(seat, Seat::None)
            && crate::multiplayer::network::rehearsal_id().is_none();
        let (Some((pos, ped)), Some(api), Some(&cam)) =
            (sample.filter(|_| allowed), API.get(), CAMERA.get())
        else {
            *state = Flight::default();
            ACTIVE.store(false, Ordering::Release);
            return;
        };
        let mut pid = 0;
        // SAFETY: the foreground window may be null. No input from other apps is read.
        unsafe {
            GetWindowThreadProcessId(GetForegroundWindow(), &mut pid);
        }
        let focus = pid == std::process::id();
        // Not while a page (the staff menu, the chat) holds the keyboard.
        let keys = focus && !viengine_hle::modules::page_input::captured();
        let down = |key: u16| keys && unsafe { GetAsyncKeyState(key.into()) } < 0;
        if focus && toggle {
            state.anchor = if state.anchor.is_some() {
                None
            } else {
                Some((ped, [pos.x, pos.y, pos.z], now))
            };
            ACTIVE.store(state.anchor.is_some(), Ordering::Release);
            tracing::info!(active = flying(), "VIMPBot: flight");
        }
        let Some((owner, p, last)) = &mut state.anchor else {
            return;
        };
        let mut yaw = 0.;
        // SAFETY: verified title profile, script thread, valid output pointer.
        if *owner != ped || unsafe { characters_yaw(api, cam, &mut yaw) } != 1 {
            state.anchor = None;
            ACTIVE.store(false, Ordering::Release);
            return;
        }
        let dt = now.saturating_duration_since(*last).as_secs_f32().min(0.1);
        *last = now;
        let axis = |a, b| (down(a) as i32 - down(b) as i32) as f32;
        advance(
            p,
            yaw,
            axis(b'W' as u16, b'S' as u16),
            axis(b'D' as u16, b'A' as u16),
            axis(VK_SPACE, b'C' as u16),
            dt * SPEED.load(Ordering::Relaxed) as f32 * if down(VK_SHIFT) { 4. } else { 1. },
        );
        // No persistent physics, collision or gravity overrides survive a disconnect.
        if p.iter().any(|v| !v.is_finite() || v.abs() > 99_999.)
            || action(
                api,
                7,
                ped,
                &[xy(p[0], p[1]), bits(p[2]), 0, 0, 0, bits(-1.)],
            ) != 1
            || action(api, 26, ped, &[0, 0]) != 1
        {
            state.anchor = None;
            ACTIVE.store(false, Ordering::Release);
        }
    });
}
#[test]
fn flight_axes() {
    let mut p = [0.; 3];
    advance(&mut p, 0., 1., 0., 1., 2.);
    assert_eq!(p, [0., 2., 2.]);
    advance(&mut p, std::f32::consts::FRAC_PI_2, 1., 0., -1., 2.);
    assert!((p[0] + 2.).abs() < 0.001 && (p[1] - 2.).abs() < 0.001 && p[2] == 0.);
}
