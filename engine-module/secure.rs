//! Client side of VIMP's authenticated TCP channel.
//!
//! The handshake and frame format match the VIMP server's secure channel:
//! ephemeral ECDH P-256, pinned ECDSA server identity, directional HMAC keys,
//! then ordered AES-256-GCM frames with the four-byte length as AAD.

use std::io::{Read, Write};
use std::mem::size_of;
use std::net::TcpStream;
use std::ptr::{null, null_mut};

use anyhow::{Context, Result, bail};
use windows_sys::Win32::Security::Cryptography as cng;

const MAX_FRAME: usize = 16 * 1024 * 1024;
const MAX_HANDSHAKE_LINE: usize = 4096;
const AES_GCM_MODE: [u16; 16] = [
    b'C' as u16,
    b'h' as u16,
    b'a' as u16,
    b'i' as u16,
    b'n' as u16,
    b'i' as u16,
    b'n' as u16,
    b'g' as u16,
    b'M' as u16,
    b'o' as u16,
    b'd' as u16,
    b'e' as u16,
    b'G' as u16,
    b'C' as u16,
    b'M' as u16,
    0,
];

struct Key(cng::BCRYPT_KEY_HANDLE);

impl Drop for Key {
    fn drop(&mut self) {
        if !self.0.is_null() {
            // SAFETY: this wrapper uniquely owns the CNG key handle.
            unsafe { cng::BCryptDestroyKey(self.0) };
        }
    }
}

struct Secret(cng::BCRYPT_SECRET_HANDLE);

impl Drop for Secret {
    fn drop(&mut self) {
        if !self.0.is_null() {
            // SAFETY: this wrapper uniquely owns the CNG shared-secret handle.
            unsafe { cng::BCryptDestroySecret(self.0) };
        }
    }
}

struct Hash(cng::BCRYPT_HASH_HANDLE);

impl Drop for Hash {
    fn drop(&mut self) {
        if !self.0.is_null() {
            // SAFETY: this wrapper uniquely owns the CNG hash handle.
            unsafe { cng::BCryptDestroyHash(self.0) };
        }
    }
}

/// Algorithm providers are declared after the keys in `SecureChannel`, so keys
/// are destroyed before their providers are closed.
struct Providers {
    sha256: cng::BCRYPT_ALG_HANDLE,
    hmac_sha256: cng::BCRYPT_ALG_HANDLE,
    ecdh_p256: cng::BCRYPT_ALG_HANDLE,
    ecdsa_p256: cng::BCRYPT_ALG_HANDLE,
    aes_gcm: cng::BCRYPT_ALG_HANDLE,
}

impl Providers {
    fn open_one(name: windows_sys::core::PCWSTR, flags: u32) -> Result<cng::BCRYPT_ALG_HANDLE> {
        let mut handle = null_mut();
        // SAFETY: `name` is a static, null-terminated CNG algorithm name.
        let status = unsafe { cng::BCryptOpenAlgorithmProvider(&mut handle, name, null(), flags) };
        check(status, "BCryptOpenAlgorithmProvider")?;
        if handle.is_null() {
            bail!("BCryptOpenAlgorithmProvider returned a null handle");
        }
        Ok(handle)
    }

    fn new() -> Result<Self> {
        let sha256 = Self::open_one(cng::BCRYPT_SHA256_ALGORITHM, 0)?;
        let hmac_sha256 = match Self::open_one(
            cng::BCRYPT_SHA256_ALGORITHM,
            cng::BCRYPT_ALG_HANDLE_HMAC_FLAG,
        ) {
            Ok(handle) => handle,
            Err(error) => {
                // SAFETY: `sha256` was opened above and is not shared.
                unsafe { cng::BCryptCloseAlgorithmProvider(sha256, 0) };
                return Err(error);
            }
        };
        let ecdh_p256 = match Self::open_one(cng::BCRYPT_ECDH_P256_ALGORITHM, 0) {
            Ok(handle) => handle,
            Err(error) => {
                // SAFETY: both providers were opened above and are not shared.
                unsafe {
                    cng::BCryptCloseAlgorithmProvider(hmac_sha256, 0);
                    cng::BCryptCloseAlgorithmProvider(sha256, 0);
                }
                return Err(error);
            }
        };
        let ecdsa_p256 = match Self::open_one(cng::BCRYPT_ECDSA_P256_ALGORITHM, 0) {
            Ok(handle) => handle,
            Err(error) => {
                // SAFETY: these providers were opened above and are not shared.
                unsafe {
                    cng::BCryptCloseAlgorithmProvider(ecdh_p256, 0);
                    cng::BCryptCloseAlgorithmProvider(hmac_sha256, 0);
                    cng::BCryptCloseAlgorithmProvider(sha256, 0);
                }
                return Err(error);
            }
        };
        let aes_gcm = match Self::open_one(cng::BCRYPT_AES_ALGORITHM, 0) {
            Ok(handle) => handle,
            Err(error) => {
                // SAFETY: these providers were opened above and are not shared.
                unsafe {
                    cng::BCryptCloseAlgorithmProvider(ecdsa_p256, 0);
                    cng::BCryptCloseAlgorithmProvider(ecdh_p256, 0);
                    cng::BCryptCloseAlgorithmProvider(hmac_sha256, 0);
                    cng::BCryptCloseAlgorithmProvider(sha256, 0);
                }
                return Err(error);
            }
        };
        // SAFETY: the provider is valid and the value is a null-terminated UTF-16 property.
        let status = unsafe {
            cng::BCryptSetProperty(
                aes_gcm,
                cng::BCRYPT_CHAINING_MODE,
                AES_GCM_MODE.as_ptr().cast(),
                size_of::<[u16; 16]>() as u32,
                0,
            )
        };
        if let Err(error) = check(status, "BCryptSetProperty(ChainingModeGCM)") {
            // SAFETY: these providers were opened above and are not shared.
            unsafe {
                cng::BCryptCloseAlgorithmProvider(aes_gcm, 0);
                cng::BCryptCloseAlgorithmProvider(ecdsa_p256, 0);
                cng::BCryptCloseAlgorithmProvider(ecdh_p256, 0);
                cng::BCryptCloseAlgorithmProvider(hmac_sha256, 0);
                cng::BCryptCloseAlgorithmProvider(sha256, 0);
            }
            return Err(error);
        }
        Ok(Self {
            sha256,
            hmac_sha256,
            ecdh_p256,
            ecdsa_p256,
            aes_gcm,
        })
    }

    fn random(&self, len: usize) -> Result<Vec<u8>> {
        let mut bytes = vec![0; len];
        // SAFETY: `bytes` is writable for exactly `len` bytes; null selects the system RNG.
        let status = unsafe {
            cng::BCryptGenRandom(
                null_mut(),
                bytes.as_mut_ptr(),
                len as u32,
                cng::BCRYPT_USE_SYSTEM_PREFERRED_RNG,
            )
        };
        check(status, "BCryptGenRandom")?;
        Ok(bytes)
    }

    fn hash(&self, keyed: bool, key: &[u8], parts: &[&[u8]]) -> Result<Vec<u8>> {
        let algorithm = if keyed { self.hmac_sha256 } else { self.sha256 };
        let mut raw = null_mut();
        let (key_ptr, key_len) = if keyed {
            (key.as_ptr(), key.len() as u32)
        } else {
            (null(), 0)
        };
        // SAFETY: provider and optional key bytes remain valid for the call.
        let status = unsafe {
            cng::BCryptCreateHash(
                algorithm,
                &mut raw,
                null_mut(),
                0,
                key_ptr,
                key_len,
                0,
            )
        };
        check(status, "BCryptCreateHash")?;
        let hash = Hash(raw);
        for part in parts {
            // SAFETY: `part` points to `part.len()` readable bytes.
            let status = unsafe {
                cng::BCryptHashData(hash.0, part.as_ptr(), part.len() as u32, 0)
            };
            check(status, "BCryptHashData")?;
        }
        let mut output = vec![0; 32];
        // SAFETY: output is writable for the SHA-256 digest length.
        let status = unsafe { cng::BCryptFinishHash(hash.0, output.as_mut_ptr(), 32, 0) };
        check(status, "BCryptFinishHash")?;
        Ok(output)
    }

    fn new_key(&self, algorithm: cng::BCRYPT_ALG_HANDLE) -> Result<Key> {
        let mut raw = null_mut();
        // SAFETY: algorithm is an open P-256 provider and `raw` is writable.
        let status = unsafe { cng::BCryptGenerateKeyPair(algorithm, &mut raw, 256, 0) };
        check(status, "BCryptGenerateKeyPair")?;
        // SAFETY: `raw` was returned by BCryptGenerateKeyPair.
        let status = unsafe { cng::BCryptFinalizeKeyPair(raw, 0) };
        if let Err(error) = check(status, "BCryptFinalizeKeyPair") {
            // SAFETY: this is the unfinalized key handle created above.
            unsafe { cng::BCryptDestroyKey(raw) };
            return Err(error);
        }
        Ok(Key(raw))
    }

    fn export_public(&self, key: &Key) -> Result<Vec<u8>> {
        let mut blob = vec![0; 8 + 64];
        let mut written = 0;
        // SAFETY: key is a finalized P-256 ECDH key; blob has the exact expected capacity.
        let status = unsafe {
            cng::BCryptExportKey(
                key.0,
                null_mut(),
                cng::BCRYPT_ECCPUBLIC_BLOB,
                blob.as_mut_ptr(),
                blob.len() as u32,
                &mut written,
                0,
            )
        };
        check(status, "BCryptExportKey")?;
        if written != blob.len() as u32 {
            bail!("BCryptExportKey returned an unexpected P-256 public key length");
        }
        Ok(blob[8..].to_vec())
    }

    fn import_public(
        &self,
        algorithm: cng::BCRYPT_ALG_HANDLE,
        magic: u32,
        raw: &[u8],
    ) -> Result<Key> {
        if raw.len() != 64 {
            bail!("invalid P-256 public key length");
        }
        let mut blob = Vec::with_capacity(8 + raw.len());
        blob.extend_from_slice(&magic.to_le_bytes());
        blob.extend_from_slice(&32u32.to_le_bytes());
        blob.extend_from_slice(raw);
        let mut key = null_mut();
        // SAFETY: blob has a BCRYPT_ECCKEY_BLOB header and 64-byte P-256 point.
        let status = unsafe {
            cng::BCryptImportKeyPair(
                algorithm,
                null_mut(),
                cng::BCRYPT_ECCPUBLIC_BLOB,
                &mut key,
                blob.as_ptr(),
                blob.len() as u32,
                0,
            )
        };
        check(status, "BCryptImportKeyPair")?;
        if key.is_null() {
            bail!("BCryptImportKeyPair returned a null handle");
        }
        Ok(Key(key))
    }

    fn derive(&self, private: &Key, peer: &Key, salt: &[u8], label: &[u8]) -> Result<Vec<u8>> {
        if salt.len() != 32 {
            bail!("invalid secure-channel transcript length");
        }
        let mut raw = null_mut();
        // SAFETY: both handles are P-256 keys and `raw` is writable.
        let status = unsafe { cng::BCryptSecretAgreement(private.0, peer.0, &mut raw, 0) };
        check(status, "BCryptSecretAgreement")?;
        let secret = Secret(raw);
        let mut hash_name: Vec<u16> = "SHA256\0".encode_utf16().collect();
        let mut salt_copy = salt.to_vec();
        let mut label_copy = label.to_vec();
        let mut buffers = [
            cng::BCryptBuffer {
                cbBuffer: (hash_name.len() * size_of::<u16>()) as u32,
                BufferType: cng::KDF_HASH_ALGORITHM,
                pvBuffer: hash_name.as_mut_ptr().cast(),
            },
            cng::BCryptBuffer {
                cbBuffer: salt_copy.len() as u32,
                BufferType: cng::KDF_HMAC_KEY,
                pvBuffer: salt_copy.as_mut_ptr().cast(),
            },
            cng::BCryptBuffer {
                cbBuffer: label_copy.len() as u32,
                BufferType: cng::KDF_SECRET_PREPEND,
                pvBuffer: label_copy.as_mut_ptr().cast(),
            },
        ];
        let mut desc = cng::BCryptBufferDesc {
            ulVersion: cng::BCRYPTBUFFER_VERSION,
            cBuffers: buffers.len() as u32,
            pBuffers: buffers.as_mut_ptr(),
        };
        let mut output = vec![0; 32];
        let mut written = 0;
        // SAFETY: descriptor buffers remain alive and writable through the KDF call.
        let status = unsafe {
            cng::BCryptDeriveKey(
                secret.0,
                cng::BCRYPT_KDF_HMAC,
                &mut desc,
                output.as_mut_ptr(),
                output.len() as u32,
                &mut written,
                0,
            )
        };
        check(status, "BCryptDeriveKey")?;
        if written != 32 {
            bail!("BCryptDeriveKey returned an unexpected key length");
        }
        Ok(output)
    }

    fn verify_server(&self, public_key: &[u8], transcript: &[u8], signature: &[u8]) -> Result<bool> {
        let key = self.import_public(
            self.ecdsa_p256,
            cng::BCRYPT_ECDSA_PUBLIC_P256_MAGIC,
            public_key,
        )?;
        if transcript.len() != 32 || signature.len() != 64 {
            return Ok(false);
        }
        // SAFETY: key, digest and fixed-width P-256 signature are valid buffers.
        let status = unsafe {
            cng::BCryptVerifySignature(
                key.0,
                null(),
                transcript.as_ptr(),
                transcript.len() as u32,
                signature.as_ptr(),
                signature.len() as u32,
                0,
            )
        };
        Ok(status >= 0)
    }

    fn aes_key(&self, bytes: &[u8]) -> Result<Key> {
        if bytes.len() != 32 {
            bail!("invalid AES-256 key length");
        }
        let mut key = null_mut();
        // SAFETY: AES provider and key bytes are valid; CNG allocates the key object.
        let status = unsafe {
            cng::BCryptGenerateSymmetricKey(
                self.aes_gcm,
                &mut key,
                null_mut(),
                0,
                bytes.as_ptr(),
                bytes.len() as u32,
                0,
            )
        };
        check(status, "BCryptGenerateSymmetricKey")?;
        Ok(Key(key))
    }
}

impl Drop for Providers {
    fn drop(&mut self) {
        for handle in [
            self.aes_gcm,
            self.ecdsa_p256,
            self.ecdh_p256,
            self.hmac_sha256,
            self.sha256,
        ] {
            if !handle.is_null() {
                // SAFETY: this provider set uniquely owns each opened handle.
                unsafe { cng::BCryptCloseAlgorithmProvider(handle, 0) };
            }
        }
    }
}

/// Authenticated, ordered channel for one TCP connection.
pub(crate) struct SecureChannel {
    send_key: Key,
    recv_key: Key,
    _providers: Providers,
    send_sequence: u64,
    recv_sequence: u64,
}

impl SecureChannel {
    /// Performs the existing VIMP client handshake and requires the pinned
    /// server identity key from the launcher.
    pub(crate) fn client_handshake(
        stream: &mut TcpStream,
        expected_identity_hex: &str,
    ) -> Result<(Self, Vec<u8>)> {
        let expected_identity = decode_hex(expected_identity_hex, 64)
            .context("VI_MP_SERVERKEY is not a 128-character server key")?;
        let providers = Providers::new()?;
        let ephemeral = providers.new_key(providers.ecdh_p256)?;
        let client_public = providers.export_public(&ephemeral)?;
        let client_random = providers.random(32)?;
        let client_public_hex = encode_hex(&client_public);
        let client_random_hex = encode_hex(&client_random);
        stream
            .write_all(format!("VIC1\t{client_public_hex}\t{client_random_hex}\n").as_bytes())
            .context("sending VIMP secure-channel hello")?;

        let mut pending = Vec::new();
        let response = read_plain_line(stream, &mut pending, MAX_HANDSHAKE_LINE)?;
        let fields: Vec<&str> = response.split('\t').collect();
        if fields.len() != 4 || fields[0] != "VIS1" {
            bail!("server does not speak the VIMP secure-channel protocol");
        }
        let server_public = decode_hex(fields[1], 64).context("invalid server ECDH key")?;
        let server_identity = decode_hex(fields[2], 64).context("invalid server identity key")?;
        let signature = decode_hex(fields[3], 64).context("invalid server signature")?;
        if !constant_time_eq(&expected_identity, &server_identity) {
            bail!("server identity key differs from the key pinned by VIMP");
        }

        let transcript = providers.hash(
            false,
            &[],
            &[
                b"VI-MP secure channel 1",
                &client_public,
                &client_random,
                &server_public,
                &server_identity,
            ],
        )?;
        if !providers.verify_server(&server_identity, &transcript, &signature)? {
            bail!("server identity signature is invalid");
        }
        let peer = providers.import_public(
            providers.ecdh_p256,
            cng::BCRYPT_ECDH_PUBLIC_P256_MAGIC,
            &server_public,
        )?;
        let client_to_server = providers.derive(&ephemeral, &peer, &transcript, b"c2s")?;
        let server_to_client = providers.derive(&ephemeral, &peer, &transcript, b"s2c")?;
        let send_key = providers.aes_key(&client_to_server)?;
        let recv_key = providers.aes_key(&server_to_client)?;
        Ok((
            Self {
                send_key,
                recv_key,
                _providers: providers,
                send_sequence: 0,
                recv_sequence: 0,
            },
            pending,
        ))
    }

    pub(crate) fn send(&mut self, stream: &mut TcpStream, plaintext: &[u8]) -> Result<()> {
        if plaintext.is_empty() || plaintext.len() > MAX_FRAME {
            bail!("secure-channel frame length is invalid");
        }
        let len = u32::try_from(plaintext.len()).context("secure-channel frame is too large")?;
        let header = len.to_be_bytes();
        let nonce = nonce(self.send_sequence);
        let mut ciphertext = vec![0; plaintext.len()];
        let mut tag = [0; 16];
        let mut info = cipher_info(&nonce, &header, &mut tag);
        let mut written = 0;
        // SAFETY: input, output, nonce, AAD and tag are valid for this frame.
        let status = unsafe {
            cng::BCryptEncrypt(
                self.send_key.0,
                plaintext.as_ptr(),
                plaintext.len() as u32,
                (&mut info as *mut cng::BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO).cast(),
                null_mut(),
                0,
                ciphertext.as_mut_ptr(),
                ciphertext.len() as u32,
                &mut written,
                0,
            )
        };
        check(status, "BCryptEncrypt(AES-GCM)")?;
        if written as usize != ciphertext.len() {
            bail!("AES-GCM returned an unexpected ciphertext length");
        }
        stream.write_all(&header)?;
        stream.write_all(&ciphertext)?;
        stream.write_all(&tag)?;
        self.send_sequence = self
            .send_sequence
            .checked_add(1)
            .context("secure-channel send counter exhausted")?;
        Ok(())
    }

    /// Opens every complete frame in `wire`, appending plaintext to `output`.
    /// An invalid tag, replay, or oversized frame is fatal to the connection.
    pub(crate) fn open(&mut self, wire: &mut Vec<u8>, output: &mut Vec<u8>) -> Result<()> {
        let mut consumed = 0usize;
        while wire.len().saturating_sub(consumed) >= 4 {
            let header: [u8; 4] = wire[consumed..consumed + 4]
                .try_into()
                .expect("four-byte length checked");
            let len = u32::from_be_bytes(header) as usize;
            if len == 0 || len > MAX_FRAME {
                bail!("secure-channel frame length is invalid");
            }
            let frame_len = 4usize
                .checked_add(len)
                .and_then(|n| n.checked_add(16))
                .context("secure-channel frame length overflow")?;
            if wire.len().saturating_sub(consumed) < frame_len {
                break;
            }

            let ciphertext_at = consumed + 4;
            let tag_at = ciphertext_at + len;
            let mut tag: [u8; 16] = wire[tag_at..tag_at + 16]
                .try_into()
                .expect("tag length checked");
            let nonce = nonce(self.recv_sequence);
            let mut info = cipher_info(&nonce, &header, &mut tag);
            let mut plaintext = vec![0; len];
            let mut written = 0;
            // SAFETY: wire contains a complete frame and output buffers have the stated sizes.
            let status = unsafe {
                cng::BCryptDecrypt(
                    self.recv_key.0,
                    wire[ciphertext_at..tag_at].as_ptr(),
                    len as u32,
                    (&mut info as *mut cng::BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO).cast(),
                    null_mut(),
                    0,
                    plaintext.as_mut_ptr(),
                    plaintext.len() as u32,
                    &mut written,
                    0,
                )
            };
            check(status, "BCryptDecrypt(AES-GCM)")
                .context("secure-channel authentication failed")?;
            if written as usize != plaintext.len() {
                bail!("AES-GCM returned an unexpected plaintext length");
            }
            output.extend_from_slice(&plaintext);
            consumed += frame_len;
            self.recv_sequence = self
                .recv_sequence
                .checked_add(1)
                .context("secure-channel receive counter exhausted")?;
        }
        if consumed != 0 {
            wire.drain(..consumed);
        }
        Ok(())
    }
}

fn cipher_info(
    nonce: &[u8; 12],
    header: &[u8; 4],
    tag: &mut [u8; 16],
) -> cng::BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO {
    cng::BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO {
        cbSize: size_of::<cng::BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO>() as u32,
        dwInfoVersion: cng::BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO_VERSION,
        pbNonce: nonce.as_ptr() as *mut u8,
        cbNonce: nonce.len() as u32,
        pbAuthData: header.as_ptr() as *mut u8,
        cbAuthData: header.len() as u32,
        pbTag: tag.as_mut_ptr(),
        cbTag: tag.len() as u32,
        ..Default::default()
    }
}

fn nonce(sequence: u64) -> [u8; 12] {
    let mut nonce = [0; 12];
    nonce[4..].copy_from_slice(&sequence.to_be_bytes());
    nonce
}

fn read_plain_line(stream: &mut TcpStream, pending: &mut Vec<u8>, max: usize) -> Result<String> {
    loop {
        if let Some(newline) = pending.iter().position(|byte| *byte == b'\n') {
            if newline > max {
                bail!("secure-channel handshake line is too large");
            }
            let mut line: Vec<u8> = pending.drain(..=newline).collect();
            line.pop();
            if line.last() == Some(&b'\r') {
                line.pop();
            }
            return String::from_utf8(line).context("handshake line is not UTF-8");
        }
        if pending.len() > max {
            bail!("secure-channel handshake line is too large");
        }
        let mut chunk = [0; 1024];
        let count = stream.read(&mut chunk).context("reading secure-channel handshake")?;
        if count == 0 {
            bail!("server closed during secure-channel handshake");
        }
        pending.extend_from_slice(&chunk[..count]);
    }
}

fn decode_hex(hex: &str, expected: usize) -> Result<Vec<u8>> {
    if hex.len() != expected * 2 || !hex.is_ascii() {
        bail!("invalid hexadecimal field length");
    }
    let bytes = hex.as_bytes();
    let mut output = Vec::with_capacity(expected);
    for pair in bytes.chunks_exact(2) {
        let high = hex_digit(pair[0]).context("invalid hexadecimal field")?;
        let low = hex_digit(pair[1]).context("invalid hexadecimal field")?;
        output.push((high << 4) | low);
    }
    Ok(output)
}

fn hex_digit(byte: u8) -> Option<u8> {
    match byte {
        b'0'..=b'9' => Some(byte - b'0'),
        b'a'..=b'f' => Some(byte - b'a' + 10),
        b'A'..=b'F' => Some(byte - b'A' + 10),
        _ => None,
    }
}

fn encode_hex(bytes: &[u8]) -> String {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    let mut out = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        out.push(DIGITS[(byte >> 4) as usize] as char);
        out.push(DIGITS[(byte & 0x0f) as usize] as char);
    }
    out
}

fn constant_time_eq(left: &[u8], right: &[u8]) -> bool {
    if left.len() != right.len() {
        return false;
    }
    left.iter()
        .zip(right)
        .fold(0u8, |diff, (a, b)| diff | (a ^ b))
        == 0
}

fn check(status: i32, operation: &str) -> Result<()> {
    if status >= 0 {
        Ok(())
    } else {
        bail!("{operation} failed with NTSTATUS {status:#x}")
    }
}
