//! Proximity voice: hold N to talk; the players near you hear you, louder
//! the nearer they are. 20 ms Opus frames at 48 kHz mono (`opus-pure`, the
//! same codec the engine already decodes the game's audio with), about
//! 24 kbit/s while talking and nothing otherwise.
//!
//! The server says whether there is voice and how far it carries
//! (`VOICECFG <range m>`, server.cfg `voice` and `voice_range`), passes each
//! frame only to the players of the same bucket within that range, and the
//! `voice` rule can mute one player or everyone. The microphone is opened
//! only while the key is held (and a second after), so Windows' microphone
//! icon is not on the rest of the time.
//!
//! One thread of its own does it all: the microphone (waveIn), the decoding
//! and the mix of everyone heard (waveOut). The launcher's VOICE settings
//! choose the key, the devices and the volumes ([`Settings`]).

use std::collections::{HashMap, VecDeque};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Mutex, Once, OnceLock};
use std::time::{Duration, Instant};

use opus_pure::{Application, OpusDecoder, OpusEncoder};

pub(super) const RATE: u32 = 48_000;
/// 20 ms.
pub(super) const FRAME: usize = 960;
pub(super) const CODEC_OPUS: u16 = 1;
const BITRATE: i32 = 24_000;
const MAX_PACKET: usize = 1275;
/// Frames kept for a speaker before the oldest go (200 ms behind at most).
const MOST_QUEUED: usize = 10;
/// Frames waited for before a speaker is heard (40 ms), against the network's jitter.
const START_AFTER: usize = 2;
/// Frames given to the sound card ahead (60 ms).
const AHEAD: usize = 3;

static ACTIVE: AtomicBool = AtomicBool::new(false);
/// How far a voice carries, metres (f32 bits).
static RANGE: AtomicU32 = AtomicU32::new(0);
/// Whether this player is talking now (for scripts).
static TALKING: AtomicBool = AtomicBool::new(false);
static INBOX: Mutex<VecDeque<(u32, Vec<u8>)>> = Mutex::new(VecDeque::new());
/// Who was heard last, and when (for scripts).
static HEARD: Mutex<Vec<(u32, Instant)>> = Mutex::new(Vec::new());

/// The launcher's VOICE settings, given as `VI_VOICE_*` when the game starts.
#[derive(Clone, Debug, PartialEq)]
pub(super) struct Settings {
    /// The push-to-talk key (Windows virtual key).
    pub(super) key: u32,
    /// Device names; empty: Windows' default.
    pub(super) mic: String,
    pub(super) out: String,
    /// The microphone, 0..2 (0 to 200 %).
    pub(super) mic_volume: f32,
    /// The others' voices, 0..1.
    pub(super) volume: f32,
}
impl Settings {
    pub(super) fn from(var: impl Fn(&str) -> Option<String>) -> Self {
        let percent = |name: &str, most: f32| {
            var(name).and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).map_or(1.0, |v| v.clamp(0.0, most) / 100.0)
        };
        Self {
            key: var("VI_VOICE_KEY").and_then(|v| v.trim().parse().ok()).filter(|k| (1..256).contains(k)).unwrap_or(0x4E),
            mic: var("VI_VOICE_MIC").unwrap_or_default(),
            out: var("VI_VOICE_OUT").unwrap_or_default(),
            mic_volume: percent("VI_VOICE_MIC_VOLUME", 200.0),
            volume: percent("VI_VOICE_VOLUME", 100.0),
        }
    }
}
fn settings() -> &'static Settings {
    static SETTINGS: OnceLock<Settings> = OnceLock::new();
    SETTINGS.get_or_init(|| {
        let s = Settings::from(|name| std::env::var(name).ok());
        tracing::info!(key = s.key, mic = %s.mic, out = %s.out, mic_volume = s.mic_volume, volume = s.volume, "VIMP voice settings");
        s
    })
}

fn lock<T>(m: &Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// `VOICECFG <range m>`: the server has voice this far; 0 turns it off.
pub(super) fn configure(fields: &[&str]) {
    let range = fields
        .get(1)
        .and_then(|v| v.parse::<f32>().ok())
        .filter(|r| r.is_finite() && (0.0..=1000.0).contains(r))
        .unwrap_or(0.0);
    RANGE.store(range.to_bits(), Ordering::Relaxed);
    ACTIVE.store(range > 0.0, Ordering::Relaxed);
    if range > 0.0 {
        start();
    }
}

pub(super) fn session_ended() {
    ACTIVE.store(false, Ordering::Relaxed);
    TALKING.store(false, Ordering::Relaxed);
    lock(&INBOX).clear();
    lock(&HEARD).clear();
}

/// `VOICE <player> <sequence> <codec> <rate> <hex>` from the server.
pub(super) fn receive(fields: &[&str]) {
    if !ACTIVE.load(Ordering::Relaxed) || fields.len() != 6 {
        return;
    }
    let (Ok(id), Ok(CODEC_OPUS), Ok(RATE)) = (fields[1].parse::<u32>(), fields[3].parse::<u16>(), fields[4].parse::<u32>()) else {
        return;
    };
    let Some(packet) = from_hex(fields[5]).filter(|p| !p.is_empty() && p.len() <= MAX_PACKET) else { return };
    let mut inbox = lock(&INBOX);
    if inbox.len() < 256 {
        inbox.push_back((id, packet));
    }
}

/// For scripts: whether VIMP's own voice works for this player here (`voice` and `voice_range`).
pub(super) fn here() -> bool {
    ACTIVE.load(Ordering::Relaxed) && super::rules::allowed("voice") != Some(false)
}
/// For scripts: whether this player is talking.
pub(super) fn talking() -> bool {
    TALKING.load(Ordering::Relaxed)
}
/// For scripts: whether another player was heard in the last 300 ms.
pub(super) fn player_talking(id: u32) -> bool {
    lock(&HEARD).iter().any(|&(who, at)| who == id && at.elapsed() < Duration::from_millis(300))
}

pub(super) fn to_hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}
pub(super) fn from_hex(text: &str) -> Option<Vec<u8>> {
    if !text.len().is_multiple_of(2) || text.len() > 2 * MAX_PACKET {
        return None;
    }
    (0..text.len()).step_by(2).map(|i| u8::from_str_radix(text.get(i..i + 2)?, 16).ok()).collect()
}

/// How loud a voice is heard: full next to the speaker, nothing at the range.
pub(super) fn gain(me: [f32; 3], them: [f32; 3], range: f32) -> f32 {
    let d = ((me[0] - them[0]).powi(2) + (me[1] - them[1]).powi(2) + (me[2] - them[2]).powi(2)).sqrt();
    if range.is_nan() || range <= 0.0 || !d.is_finite() || d >= range {
        return 0.0;
    }
    // Clear up to a fifth of the range, then fading.
    ((range - d) / (range * 0.8)).min(1.0)
}

/// This player's voice, encoded for the server.
pub(super) struct Talker {
    encoder: OpusEncoder,
    sequence: u32,
}
impl Talker {
    pub(super) fn new() -> Option<Self> {
        let mut encoder = OpusEncoder::new(RATE as i32, 1, Application::Voip).ok()?;
        encoder.bitrate_bps = BITRATE;
        Some(Self { encoder, sequence: 0 })
    }
    /// The server's line for 20 ms of the microphone.
    pub(super) fn line(&mut self, pcm: &[i16], volume: f32) -> Option<String> {
        if pcm.len() != FRAME {
            return None;
        }
        let input: Vec<f32> = pcm.iter().map(|&v| (f32::from(v) / 32768.0 * volume).clamp(-1.0, 1.0)).collect();
        let mut packet = [0u8; MAX_PACKET];
        let n = self.encoder.encode(&input, FRAME, &mut packet).ok()?;
        if n == 0 {
            return None;
        }
        self.sequence = self.sequence.wrapping_add(1);
        Some(format!("VOICE\t{}\t{CODEC_OPUS}\t{RATE}\t{}\n", self.sequence, to_hex(&packet[..n])))
    }
}

struct Speaker {
    decoder: OpusDecoder,
    frames: VecDeque<Vec<f32>>,
    playing: bool,
    last: Instant,
}

/// Everyone heard: one queue of decoded frames each, mixed 20 ms at a time.
#[derive(Default)]
pub(super) struct Mixer {
    speakers: HashMap<u32, Speaker>,
}
impl Mixer {
    pub(super) fn push(&mut self, id: u32, packet: &[u8], now: Instant) {
        if !self.speakers.contains_key(&id) {
            if self.speakers.len() >= 64 {
                return;
            }
            let Ok(decoder) = OpusDecoder::new(RATE as i32, 1) else { return };
            self.speakers.insert(id, Speaker { decoder, frames: VecDeque::new(), playing: false, last: now });
        }
        let Some(s) = self.speakers.get_mut(&id) else { return };
        let mut pcm = vec![0f32; FRAME];
        if let Ok(n) = s.decoder.decode(packet, FRAME, &mut pcm) {
            pcm.truncate(n.min(FRAME));
            s.frames.push_back(pcm);
        }
        while s.frames.len() > MOST_QUEUED {
            s.frames.pop_front();
        }
        s.last = now;
    }
    pub(super) fn is_empty(&self) -> bool {
        self.speakers.is_empty()
    }
    /// The next 20 ms of everyone heard, each at its gain; `None` when nobody is.
    pub(super) fn mix(&mut self, gain_of: &mut impl FnMut(u32) -> f32, now: Instant, heard: &mut Vec<u32>) -> Option<Vec<i16>> {
        let mut out = [0f32; FRAME];
        let mut any = false;
        for (&id, s) in &mut self.speakers {
            if !s.playing {
                if s.frames.len() < START_AFTER {
                    continue;
                }
                s.playing = true;
            }
            let Some(frame) = s.frames.pop_front() else {
                s.playing = false;
                continue;
            };
            let g = gain_of(id);
            if g <= 0.0 {
                continue;
            }
            any = true;
            heard.push(id);
            for (o, v) in out.iter_mut().zip(&frame) {
                *o += v * g;
            }
        }
        self.speakers.retain(|_, s| now.saturating_duration_since(s.last) < Duration::from_secs(30));
        any.then(|| out.iter().map(|v| (v.clamp(-1.0, 1.0) * 32767.0) as i16).collect())
    }
}

fn start() {
    static STARTED: Once = Once::new();
    STARTED.call_once(|| {
        let _ = std::thread::Builder::new().name("VIMP voice".into()).spawn(run);
    });
}

fn run() {
    let settings = settings();
    let mut talker = Talker::new();
    let mut mixer = Mixer::default();
    let mut mic: Option<device::Mic> = None;
    let mut out: Option<device::Out> = None;
    let (mut held_at, mut mic_tried, mut out_tried): (Option<Instant>, Option<Instant>, Option<Instant>) = (None, None, None);
    let mut heard = Vec::new();
    loop {
        if !ACTIVE.load(Ordering::Relaxed) {
            (mic, out, mixer) = (None, None, Mixer::default());
            TALKING.store(false, Ordering::Relaxed);
            std::thread::sleep(Duration::from_millis(200));
            continue;
        }
        let now = Instant::now();
        let talk = device::push_to_talk(settings.key) && super::rules::allowed("voice") != Some(false);
        TALKING.store(talk, Ordering::Relaxed);
        if talk {
            held_at = Some(now);
            if mic.is_none() && mic_tried.is_none_or(|t| now.duration_since(t) > Duration::from_secs(5)) {
                mic_tried = Some(now);
                mic = device::Mic::open(&settings.mic);
                if mic.is_none() {
                    tracing::warn!("VIMP voice: no microphone could be opened");
                }
            }
        } else if held_at.is_none_or(|t| now.duration_since(t) > Duration::from_secs(1)) {
            mic = None;
        }
        if let Some(m) = &mut mic {
            m.take(|pcm| {
                if talk && let Some(line) = talker.as_mut().and_then(|t| t.line(pcm, settings.mic_volume)) {
                    super::network::send_line(line);
                }
            });
        }
        let packets = std::mem::take(&mut *lock(&INBOX));
        for (id, packet) in &packets {
            mixer.push(*id, packet, now);
        }
        if !mixer.is_empty() && out.is_none() && out_tried.is_none_or(|t| now.duration_since(t) > Duration::from_secs(5)) {
            out_tried = Some(now);
            out = device::Out::open(&settings.out);
            if out.is_none() {
                tracing::warn!("VIMP voice: no sound output could be opened");
            }
        }
        if let Some(o) = &mut out {
            let range = f32::from_bits(RANGE.load(Ordering::Relaxed));
            let me = super::local_player_sample().map(|s| [s.position.x, s.position.y, s.position.z]);
            let mut gain_of = |id: u32| match (me, super::network::sample_remote_player(id)) {
                (Some(me), Some(them)) => gain(me, them.position, range) * settings.volume,
                _ => 0.0,
            };
            while o.queued() < AHEAD {
                let Some(pcm) = mixer.mix(&mut gain_of, now, &mut heard) else { break };
                o.play(&pcm);
            }
        } else if !packets.is_empty() {
            // Nothing to play it on: not kept.
            mixer = Mixer::default();
        }
        if !heard.is_empty() {
            let mut list = lock(&HEARD);
            list.retain(|&(who, at)| !heard.contains(&who) && at.elapsed() < Duration::from_secs(1));
            list.extend(heard.drain(..).map(|id| (id, now)));
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}

#[cfg(windows)]
mod device {
    use super::FRAME;
    use std::ptr::{addr_of, addr_of_mut, null_mut};
    use windows_sys::Win32::Media::Audio::{
        CALLBACK_NULL, HWAVEIN, HWAVEOUT, WAVE_FORMAT_PCM, WAVE_MAPPER, WAVEFORMATEX, WAVEHDR, WAVEINCAPSW, WAVEOUTCAPSW,
        WHDR_DONE, waveInAddBuffer, waveInClose, waveInGetDevCapsW, waveInGetNumDevs, waveInOpen, waveInPrepareHeader,
        waveInReset, waveInStart, waveInUnprepareHeader, waveOutClose, waveOutGetDevCapsW, waveOutGetNumDevs, waveOutOpen,
        waveOutPrepareHeader, waveOutReset, waveOutUnprepareHeader, waveOutWrite,
    };

    const BUFFERS: usize = 4;
    const SIZE: u32 = size_of::<WAVEHDR>() as u32;

    /// The header first and 8-aligned: its flags (offset 24) are read aligned although WAVEHDR is packed.
    #[repr(C, align(8))]
    struct Buffer {
        header: WAVEHDR,
        pcm: [i16; FRAME],
        queued: bool,
    }
    /// Never grown afterwards: the device keeps pointers into them.
    fn buffers() -> Vec<Buffer> {
        let mut all: Vec<Buffer> =
            (0..BUFFERS).map(|_| Buffer { header: WAVEHDR::default(), pcm: [0; FRAME], queued: false }).collect();
        for b in &mut all {
            b.header.lpData = b.pcm.as_mut_ptr().cast();
            b.header.dwBufferLength = (FRAME * 2) as u32;
        }
        all
    }
    fn format() -> WAVEFORMATEX {
        WAVEFORMATEX {
            wFormatTag: WAVE_FORMAT_PCM as u16,
            nChannels: 1,
            nSamplesPerSec: super::RATE,
            nAvgBytesPerSec: super::RATE * 2,
            nBlockAlign: 2,
            wBitsPerSample: 16,
            cbSize: 0,
        }
    }
    /// The device sets the flags from its own thread.
    fn done(b: &Buffer) -> bool {
        // SAFETY: a field of our own buffer, read as the device may have written it.
        unsafe { std::ptr::read_volatile(addr_of!(b.header.dwFlags)) & WHDR_DONE != 0 }
    }

    fn name(chars: &[u16]) -> String {
        String::from_utf16_lossy(&chars[..chars.iter().position(|&c| c == 0).unwrap_or(chars.len())])
    }
    /// The device of that name (as the launcher lists them); Windows' default when empty or gone.
    fn device(wanted: &str, mic: bool) -> u32 {
        if wanted.is_empty() {
            return WAVE_MAPPER;
        }
        // SAFETY: plain queries into structures of our own.
        let n = unsafe { if mic { waveInGetNumDevs() } else { waveOutGetNumDevs() } }.min(64);
        for i in 0..n {
            let found = if mic {
                let mut caps = WAVEINCAPSW::default();
                // SAFETY: as above.
                (unsafe { waveInGetDevCapsW(i as usize, &mut caps, size_of::<WAVEINCAPSW>() as u32) } == 0).then(|| name(&{ caps.szPname }))
            } else {
                let mut caps = WAVEOUTCAPSW::default();
                // SAFETY: as above.
                (unsafe { waveOutGetDevCapsW(i as usize, &mut caps, size_of::<WAVEOUTCAPSW>() as u32) } == 0).then(|| name(&{ caps.szPname }))
            };
            if found.as_deref() == Some(wanted) {
                return i;
            }
        }
        tracing::warn!(device = wanted, "VIMP voice: this sound device is not there, Windows' default is used");
        WAVE_MAPPER
    }

    /// Hold the key to talk, only while the game's window is in front and no text is being typed.
    pub(super) fn push_to_talk(key: u32) -> bool {
        use windows_sys::Win32::UI::Input::KeyboardAndMouse::GetAsyncKeyState;
        use windows_sys::Win32::UI::WindowsAndMessaging::{GetForegroundWindow, GetWindowThreadProcessId};
        let mut pid = 0;
        // SAFETY: plain queries of the foreground window and the key state.
        unsafe {
            GetWindowThreadProcessId(GetForegroundWindow(), &mut pid);
            pid == std::process::id()
                && GetAsyncKeyState(key as i32) < 0
                && !viengine_hle::modules::page_input::typing()
        }
    }

    /// The default microphone, 48 kHz mono, four 20 ms buffers.
    pub(super) struct Mic {
        handle: HWAVEIN,
        buffers: Vec<Buffer>,
        next: usize,
    }
    // SAFETY: the handle and the buffers are only used from the voice thread.
    unsafe impl Send for Mic {}
    impl Mic {
        pub(super) fn open(wanted: &str) -> Option<Self> {
            let mut handle: HWAVEIN = null_mut();
            // SAFETY: a format of our own; no callback.
            if unsafe { waveInOpen(&mut handle, device(wanted, true), &format(), 0, 0, CALLBACK_NULL) } != 0 {
                return None;
            }
            let mut mic = Mic { handle, buffers: buffers(), next: 0 };
            for b in &mut mic.buffers {
                // SAFETY: boxed buffers that live until the device is reset and closed (Drop).
                unsafe {
                    waveInPrepareHeader(handle, addr_of_mut!(b.header), SIZE);
                    b.queued = waveInAddBuffer(handle, addr_of_mut!(b.header), SIZE) == 0;
                }
            }
            // SAFETY: an open device.
            unsafe { waveInStart(handle) };
            Some(mic)
        }
        /// Each 20 ms the microphone filled, in order; then given back to it.
        pub(super) fn take(&mut self, mut f: impl FnMut(&[i16])) {
            for _ in 0..BUFFERS {
                let b = &mut self.buffers[self.next];
                if !b.queued || !done(b) {
                    break;
                }
                if b.header.dwBytesRecorded as usize == FRAME * 2 {
                    f(&b.pcm);
                }
                b.header.dwFlags &= !WHDR_DONE;
                b.header.dwBytesRecorded = 0;
                // SAFETY: the same prepared header, back to the device.
                b.queued = unsafe { waveInAddBuffer(self.handle, addr_of_mut!(b.header), SIZE) } == 0;
                self.next = (self.next + 1) % BUFFERS;
            }
        }
    }
    impl Drop for Mic {
        fn drop(&mut self) {
            // SAFETY: reset gives every buffer back before they are unprepared and freed.
            unsafe {
                waveInReset(self.handle);
                for b in &mut self.buffers {
                    waveInUnprepareHeader(self.handle, addr_of_mut!(b.header), SIZE);
                }
                waveInClose(self.handle);
            }
        }
    }

    /// The default sound output, 48 kHz mono.
    pub(super) struct Out {
        handle: HWAVEOUT,
        buffers: Vec<Buffer>,
    }
    // SAFETY: as Mic.
    unsafe impl Send for Out {}
    impl Out {
        pub(super) fn open(wanted: &str) -> Option<Self> {
            let mut handle: HWAVEOUT = null_mut();
            // SAFETY: a format of our own; no callback.
            if unsafe { waveOutOpen(&mut handle, device(wanted, false), &format(), 0, 0, CALLBACK_NULL) } != 0 {
                return None;
            }
            let mut out = Out { handle, buffers: buffers() };
            for b in &mut out.buffers {
                // SAFETY: boxed buffers that live until the device is reset and closed (Drop).
                unsafe { waveOutPrepareHeader(handle, addr_of_mut!(b.header), SIZE) };
            }
            Some(out)
        }
        /// Buffers the device has not played yet.
        pub(super) fn queued(&mut self) -> usize {
            for b in &mut self.buffers {
                if b.queued && done(b) {
                    b.queued = false;
                }
            }
            self.buffers.iter().filter(|b| b.queued).count()
        }
        pub(super) fn play(&mut self, pcm: &[i16]) {
            let Some(b) = self.buffers.iter_mut().find(|b| !b.queued) else { return };
            let n = pcm.len().min(FRAME);
            b.pcm[..n].copy_from_slice(&pcm[..n]);
            b.pcm[n..].fill(0);
            b.header.dwFlags &= !WHDR_DONE;
            // SAFETY: a prepared header of ours, not with the device now.
            b.queued = unsafe { waveOutWrite(self.handle, addr_of_mut!(b.header), SIZE) } == 0;
        }
    }
    impl Drop for Out {
        fn drop(&mut self) {
            // SAFETY: reset gives every buffer back before they are unprepared and freed.
            unsafe {
                waveOutReset(self.handle);
                for b in &mut self.buffers {
                    waveOutUnprepareHeader(self.handle, addr_of_mut!(b.header), SIZE);
                }
                waveOutClose(self.handle);
            }
        }
    }
}

/// Outside Windows (the tests): no devices.
#[cfg(not(windows))]
mod device {
    pub(super) fn push_to_talk(_: u32) -> bool {
        false
    }
    pub(super) struct Mic;
    impl Mic {
        pub(super) fn open(_: &str) -> Option<Self> {
            None
        }
        pub(super) fn take(&mut self, _: impl FnMut(&[i16])) {}
    }
    pub(super) struct Out;
    impl Out {
        pub(super) fn open(_: &str) -> Option<Self> {
            None
        }
        pub(super) fn queued(&mut self) -> usize {
            0
        }
        pub(super) fn play(&mut self, _: &[i16]) {}
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_voice_goes_through_and_fades_with_distance() {
        let mut talker = Talker::new().unwrap();
        let tone: Vec<i16> = (0..FRAME).map(|i| ((i as f32 * 0.05).sin() * 12_000.0) as i16).collect();
        let mut mixer = Mixer::default();
        let t = Instant::now();
        for _ in 0..5 {
            let line = talker.line(&tone, 1.0).unwrap();
            let fields: Vec<&str> = line.trim_end().split('\t').collect();
            assert_eq!((fields[0], fields[2], fields[3]), ("VOICE", "1", "48000"));
            assert!(fields[4].len() < 400, "about 24 kbit/s: {}", fields[4].len());
            mixer.push(7, &from_hex(fields[4]).unwrap(), t);
        }
        let mut heard = Vec::new();
        let mut loud = |_: u32| 1.0;
        let mut energy = 0f64;
        while let Some(pcm) = mixer.mix(&mut loud, t, &mut heard) {
            energy += pcm.iter().map(|&v| f64::from(v).abs()).sum::<f64>();
        }
        assert!(energy > 1_000_000.0, "{energy}");
        assert!(heard.contains(&7));
        // Far away: not heard.
        assert_eq!(gain([0.0; 3], [40.0, 0.0, 0.0], 30.0), 0.0);
        assert_eq!(gain([0.0; 3], [3.0, 0.0, 0.0], 30.0), 1.0);
        assert!((gain([0.0; 3], [18.0, 0.0, 0.0], 30.0) - 0.5).abs() < 1e-5);
        assert_eq!(gain([0.0; 3], [1.0, 0.0, 0.0], 0.0), 0.0);
    }

    #[test]
    fn the_launcher_settings_are_read() {
        let none = Settings::from(|_| None);
        assert_eq!((none.key, none.mic.as_str(), none.mic_volume, none.volume), (0x4E, "", 1.0, 1.0));
        let s = Settings::from(|name| {
            Some(match name {
                "VI_VOICE_KEY" => "5",
                "VI_VOICE_MIC" => "Micro (USB Audio)",
                "VI_VOICE_MIC_VOLUME" => "350",
                "VI_VOICE_VOLUME" => "40",
                _ => "",
            }.to_owned())
        });
        assert_eq!((s.key, s.mic.as_str(), s.out.as_str(), s.mic_volume, s.volume), (5, "Micro (USB Audio)", "", 2.0, 0.4));
        assert_eq!(Settings::from(|n| (n == "VI_VOICE_KEY").then(|| "999".to_owned())).key, 0x4E);
        // Silence stays silence; a louder microphone is louder, never past full scale.
        let mut t = Talker::new().unwrap();
        assert!(t.line(&[0; FRAME], 2.0).is_some() && t.line(&[30_000; FRAME], 2.0).is_some());
    }

    #[test]
    fn the_server_lines_are_checked() {
        assert_eq!(from_hex("0aff"), Some(vec![10, 255]));
        assert!(from_hex("0af").is_none() && from_hex("zz").is_none());
        session_ended();
        configure(&["VOICECFG", "nan"]);
        assert!(!ACTIVE.load(Ordering::Relaxed));
        // Not active: nothing kept.
        receive(&["VOICE", "3", "1", "1", "48000", "f8"]);
        assert!(lock(&INBOX).is_empty());
        ACTIVE.store(true, Ordering::Relaxed);
        receive(&["VOICE", "3", "1", "2", "48000", "f8"]);
        receive(&["VOICE", "3", "1", "1", "16000", "f8"]);
        assert!(lock(&INBOX).is_empty(), "another codec or rate");
        receive(&["VOICE", "3", "1", "1", "48000", "f8"]);
        assert_eq!(lock(&INBOX).len(), 1);
        session_ended();
        assert!(lock(&INBOX).is_empty() && !talking() && !player_talking(3));
    }
}
