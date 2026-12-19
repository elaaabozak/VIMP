//! The files a server's resources ship (manifest `files`), for the scripts' `LoadResourceFile`.
//!
//! VI Launcher downloads them before the game starts and keeps them encrypted in
//! `Content\cache\VIMP\<server>\files` (`VI_MP_FILES`): see "The cache of a server's files" in
//! `client\vimp_client.inc`, whose format this reads. A file there is 12 bytes of nonce then the
//! bytes, ChaCha20 (RFC 8439, block counter from 1) with the key of this Windows user (32 bytes in
//! `Content\cache\VIMP\files.key`, protected by DPAPI); its name is the FNV-1a 64 of the key, a
//! line feed and `resource/file`, in hex, `.bin`. Opened in Explorer they are noise.

use std::path::PathBuf;
use std::sync::Mutex;

/// The largest file a script may read.
const MOST: usize = 64 << 20;
/// Bytes of a file in one answer to a script: its base64 stays under the Lua layer's 256 KB answer,
/// and is a multiple of 3, so the parts' base64 put end to end is the file's.
pub(super) const PART: usize = 150_000;

/// The key, once read.
static KEY: Mutex<Option<[u8; 32]>> = Mutex::new(None);

fn files_dir() -> Option<PathBuf> {
    std::env::var_os("VI_MP_FILES").map(PathBuf::from).filter(|p| !p.as_os_str().is_empty())
}

/// `Content\cache\VIMP\files.key`, two folders above the server's `files`.
fn key() -> Option<[u8; 32]> {
    let mut held = KEY.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(key) = *held {
        return Some(key);
    }
    let dir = files_dir()?;
    let sealed = std::fs::read(dir.parent()?.parent()?.join("files.key")).ok()?;
    let key = unprotect(&sealed)?;
    *held = Some(key);
    Some(key)
}

#[cfg(windows)]
fn unprotect(sealed: &[u8]) -> Option<[u8; 32]> {
    use windows_sys::Win32::Foundation::LocalFree;
    use windows_sys::Win32::Security::Cryptography::{CRYPT_INTEGER_BLOB, CRYPTPROTECT_UI_FORBIDDEN, CryptUnprotectData};
    let input = CRYPT_INTEGER_BLOB { cbData: u32::try_from(sealed.len()).ok()?, pbData: sealed.as_ptr().cast_mut() };
    let mut output = CRYPT_INTEGER_BLOB { cbData: 0, pbData: std::ptr::null_mut() };
    // SAFETY: `input` points at `sealed`, which DPAPI only reads; `output` is filled by it and freed below.
    let ok = unsafe {
        CryptUnprotectData(
            &input,
            std::ptr::null_mut(),
            std::ptr::null(),
            std::ptr::null(),
            std::ptr::null(),
            CRYPTPROTECT_UI_FORBIDDEN,
            &mut output,
        )
    };
    if ok == 0 || output.pbData.is_null() {
        return None;
    }
    // SAFETY: DPAPI gave `cbData` bytes at `pbData`.
    let plain = unsafe { std::slice::from_raw_parts(output.pbData, output.cbData as usize) };
    let key = <[u8; 32]>::try_from(plain).ok();
    // SAFETY: the same bytes, wiped, then given back to the heap they came from (LocalAlloc).
    unsafe {
        std::ptr::write_bytes(output.pbData, 0, output.cbData as usize);
        LocalFree(output.pbData.cast());
    }
    key
}

#[cfg(not(windows))]
fn unprotect(_: &[u8]) -> Option<[u8; 32]> {
    None
}

/// A cached file's name: what the launcher calls it (`CachePath`).
fn name(key: &[u8; 32], resource: &str, file: &str) -> String {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for &b in key.iter().chain(b"\n").chain(resource.as_bytes()).chain(b"/").chain(file.as_bytes()) {
        h = (h ^ u64::from(b)).wrapping_mul(0x0100_0000_01b3);
    }
    format!("{h:016x}.bin")
}

/// ChaCha20 (RFC 8439, section 2.4), block counter from 1: encrypts and decrypts alike.
fn chacha20(key: &[u8; 32], nonce: &[u8; 12], data: &mut [u8]) {
    let word = |b: &[u8]| u32::from_le_bytes([b[0], b[1], b[2], b[3]]);
    let mut state = [0u32; 16];
    state[..4].copy_from_slice(&[0x6170_7865, 0x3320_646e, 0x7962_2d32, 0x6b20_6574]);
    for k in 0..8 {
        state[4 + k] = word(&key[4 * k..]);
    }
    state[12] = 1;
    for k in 0..3 {
        state[13 + k] = word(&nonce[4 * k..]);
    }
    for block in data.chunks_mut(64) {
        let mut x = state;
        let mut quarter = |a: usize, b: usize, c: usize, d: usize| {
            x[a] = x[a].wrapping_add(x[b]);
            x[d] = (x[d] ^ x[a]).rotate_left(16);
            x[c] = x[c].wrapping_add(x[d]);
            x[b] = (x[b] ^ x[c]).rotate_left(12);
            x[a] = x[a].wrapping_add(x[b]);
            x[d] = (x[d] ^ x[a]).rotate_left(8);
            x[c] = x[c].wrapping_add(x[d]);
            x[b] = (x[b] ^ x[c]).rotate_left(7);
        };
        for _ in 0..10 {
            quarter(0, 4, 8, 12);
            quarter(1, 5, 9, 13);
            quarter(2, 6, 10, 14);
            quarter(3, 7, 11, 15);
            quarter(0, 5, 10, 15);
            quarter(1, 6, 11, 12);
            quarter(2, 7, 8, 13);
            quarter(3, 4, 9, 14);
        }
        for (k, byte) in block.iter_mut().enumerate() {
            *byte ^= (x[k / 4].wrapping_add(state[k / 4]) >> (8 * (k % 4))) as u8;
        }
        state[12] = state[12].wrapping_add(1);
    }
}

/// A file of the cache, decrypted.
fn open(key: &[u8; 32], at: &std::path::Path) -> Option<Vec<u8>> {
    let raw = std::fs::read(at).ok()?;
    if raw.len() < 12 || raw.len() - 12 > MOST {
        return None;
    }
    let nonce: [u8; 12] = raw[..12].try_into().ok()?;
    let mut plain = raw[12..].to_vec();
    chacha20(key, &nonce, &mut plain);
    Some(plain)
}

/// A resource's downloaded file, whole. `None` when the server sent no such file.
pub(super) fn read(resource: &str, file: &str) -> Option<Vec<u8>> {
    if resource.is_empty() || file.is_empty() || resource.contains(['/', '\\']) {
        return None;
    }
    let key = key()?;
    let file = file.replace('\\', "/");
    open(&key, &files_dir()?.join(name(&key, resource, file.trim_start_matches("./"))))
}

/// Part `part` of a file for a script: `<size>\t<base64 of up to PART bytes>`.
pub(super) fn part(resource: &str, file: &str, part: usize) -> Option<String> {
    let bytes = read(resource, file)?;
    let from = part.checked_mul(PART)?.min(bytes.len());
    let to = (from + PART).min(bytes.len());
    Some(format!("{}\t{}", bytes.len(), base64(&bytes[from..to])))
}

fn base64(bytes: &[u8]) -> String {
    const ABC: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(bytes.len().div_ceil(3) * 4);
    for chunk in bytes.chunks(3) {
        let n = (u32::from(chunk[0]) << 16) | (u32::from(*chunk.get(1).unwrap_or(&0)) << 8) | u32::from(*chunk.get(2).unwrap_or(&0));
        for k in 0..4 {
            out.push(if k <= chunk.len() { char::from(ABC[(n >> (18 - 6 * k)) as usize & 63]) } else { '=' });
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn chacha20_is_rfc_8439() {
        let key: [u8; 32] = std::array::from_fn(|i| i as u8);
        let nonce = [0, 0, 0, 0, 0, 0, 0, 0x4a, 0, 0, 0, 0];
        let text = b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
        let mut data = text.to_vec();
        chacha20(&key, &nonce, &mut data);
        assert_eq!(data[..16], [0x6e, 0x2e, 0x35, 0x9a, 0x25, 0x68, 0xf9, 0x80, 0x41, 0xba, 0x07, 0x28, 0xdd, 0x0d, 0x69, 0x81]);
        assert_eq!(data[data.len() - 2..], [0x87, 0x4d]);
        chacha20(&key, &nonce, &mut data);
        assert_eq!(data, text);
    }

    #[test]
    fn a_cached_file_reads_back_by_parts() {
        let key = [7u8; 32];
        let dir = std::env::temp_dir().join(format!("vimp-cache-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let plain: Vec<u8> = (0..PART + 1000).map(|i| (i * 31) as u8).collect();
        let nonce = [9u8; 12];
        let mut sealed = plain.clone();
        chacha20(&key, &nonce, &mut sealed);
        let at = dir.join(name(&key, "VIMPMaps", "data/a.json"));
        std::fs::write(&at, [&nonce[..], &sealed].concat()).unwrap();
        assert_eq!(open(&key, &at).unwrap(), plain);
        assert_eq!(base64(b"Man"), "TWFu");
        assert_eq!(base64(b"Ma"), "TWE=");
        assert_eq!(base64(b"M"), "TQ==");
        std::fs::remove_dir_all(&dir).ok();
    }
}
