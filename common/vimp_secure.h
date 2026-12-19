// VI-MP secure channel (security review, finding 1): every lobby and game connection is encrypted and the
// server proves who it is. Windows CNG (bcrypt) only, no other dependency.
//
//   client -> "VIC1\t<client ECDH P-256 public key, 128 hex>\t<32 random bytes, 64 hex>\n"
//   server -> "VIS1\t<server ECDH P-256 public key>\t<server identity key, ECDSA P-256>\t<signature>\n"
//
// The signature is made with the server's identity key (server.key beside Launch Server.exe) over both
// exchange keys and the client's random bytes: nobody on the path can stand in for the server, and a
// recorded answer is worth nothing on another connection. The client compares the identity key with the
// one the signed master list gives, or the one it saw the first time (known_servers.txt), and refuses a
// server whose key changed.
// Keys: HMAC-SHA256(key = hash of the whole exchange, "c2s" or "s2c" || ECDH secret), one per direction.
// After the exchange, every byte is in frames: 4-byte big-endian length, AES-256-GCM ciphertext, 16-byte
// tag. The nonce is the frame's number, so a frame that is changed, dropped, replayed or reordered fails
// its tag and ends the connection.
#pragma once
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <atomic>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#pragma comment(lib, "bcrypt.lib")

namespace vimp_sec
{
    constexpr std::size_t kMaxFrame = 16u << 20;   // one frame's plain text at most (a client script can be large)
    enum : int { kSha256, kHmac, kEcdh, kEcdsa, kAes };

    inline BCRYPT_ALG_HANDLE Alg(int which)
    {
        static BCRYPT_ALG_HANDLE h[5] = {};
        static std::once_flag once;
        std::call_once(once, [] {
            BCryptOpenAlgorithmProvider(&h[kSha256], BCRYPT_SHA256_ALGORITHM, nullptr, 0);
            BCryptOpenAlgorithmProvider(&h[kHmac], BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
            BCryptOpenAlgorithmProvider(&h[kEcdh], BCRYPT_ECDH_P256_ALGORITHM, nullptr, 0);
            BCryptOpenAlgorithmProvider(&h[kEcdsa], BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
            if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&h[kAes], BCRYPT_AES_ALGORITHM, nullptr, 0)))
                BCryptSetProperty(h[kAes], BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                                  static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)), 0);
        });
        return h[which];
    }

    inline std::string Hex(const std::string& bytes)
    {
        static const char* d = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2);
        for (const unsigned char b : bytes)
            out += d[b >> 4], out += d[b & 15];
        return out;
    }
    inline bool Unhex(const std::string& hex, std::string& out, std::size_t size)
    {
        if (hex.size() != size * 2)
            return false;
        out.assign(size, '\0');
        for (std::size_t i = 0; i < hex.size(); ++i)
        {
            const char ch = hex[i];
            const int v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
            if (v < 0)
                return false;
            out[i / 2] = static_cast<char>(out[i / 2] << 4 | v);
        }
        return true;
    }
    inline bool IsKeyHex(const std::string& s)
    {
        std::string bytes;
        return Unhex(s, bytes, 64);
    }
    inline std::string Random(std::size_t n)
    {
        std::string out(n, '\0');
        if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(out.data()), static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
            return {};
        return out;
    }

    // SHA-256 (no key) or HMAC-SHA256 (key) of the parts, one after the other.
    inline std::string Hash(const std::string& key, std::initializer_list<std::string> parts)
    {
        BCRYPT_HASH_HANDLE hh = nullptr;
        if (!BCRYPT_SUCCESS(BCryptCreateHash(Alg(key.empty() ? kSha256 : kHmac), &hh, nullptr, 0,
                                             key.empty() ? nullptr : reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())), static_cast<ULONG>(key.size()), 0)))
            return {};
        bool ok = true;
        for (const std::string& p : parts)
            ok = ok && BCRYPT_SUCCESS(BCryptHashData(hh, reinterpret_cast<PUCHAR>(const_cast<char*>(p.data())), static_cast<ULONG>(p.size()), 0));
        std::string out(32, '\0');
        ok = ok && BCRYPT_SUCCESS(BCryptFinishHash(hh, reinterpret_cast<PUCHAR>(out.data()), 32, 0));
        BCryptDestroyHash(hh);
        return ok ? out : std::string();
    }

    // Compares in constant time.
    inline bool Same(const std::string& a, const std::string& b)
    {
        if (a.size() != b.size())
            return false;
        unsigned char diff = 0;
        for (std::size_t i = 0; i < a.size(); ++i)
            diff |= static_cast<unsigned char>(a[i] ^ b[i]);
        return diff == 0;
    }

    // Short form of an identity key for people to compare: 8 groups of 4 hex digits of its SHA-256.
    inline std::string Fingerprint(const std::string& keyHex)
    {
        std::string bytes;
        if (!Unhex(keyHex, bytes, 64))
            return {};
        const std::string h = Hex(Hash({}, { bytes })).substr(0, 32);
        std::string out;
        for (std::size_t i = 0; i < h.size(); i += 4)
            out += (i ? "-" : "") + h.substr(i, 4);
        return out;
    }

    struct Key
    {
        BCRYPT_KEY_HANDLE h = nullptr;
        Key() = default;
        Key(const Key&) = delete;
        Key& operator=(const Key&) = delete;
        ~Key()
        {
            if (h)
                BCryptDestroyKey(h);
        }
    };

    inline bool NewKey(int alg, Key& k)
    {
        return BCRYPT_SUCCESS(BCryptGenerateKeyPair(Alg(alg), &k.h, 256, 0)) && BCRYPT_SUCCESS(BCryptFinalizeKeyPair(k.h, 0));
    }
    // blobType BCRYPT_ECCPUBLIC_BLOB: X || Y (64 bytes); BCRYPT_ECCPRIVATE_BLOB: X || Y || d (96 bytes).
    inline std::string Export(const Key& k, LPCWSTR blobType, std::size_t size)
    {
        std::string blob(sizeof(BCRYPT_ECCKEY_BLOB) + size, '\0');
        ULONG got = 0;
        if (!BCRYPT_SUCCESS(BCryptExportKey(k.h, nullptr, blobType, reinterpret_cast<PUCHAR>(blob.data()), static_cast<ULONG>(blob.size()), &got, 0)) ||
            got != blob.size())
            return {};
        return blob.substr(sizeof(BCRYPT_ECCKEY_BLOB));
    }
    inline bool Import(int alg, const std::string& raw, bool isPrivate, Key& k)
    {
        if (raw.size() != (isPrivate ? 96u : 64u))
            return false;
        std::string blob(sizeof(BCRYPT_ECCKEY_BLOB), '\0');
        auto* head = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob.data());
        head->dwMagic = alg == kEcdh ? (isPrivate ? BCRYPT_ECDH_PRIVATE_P256_MAGIC : BCRYPT_ECDH_PUBLIC_P256_MAGIC)
                                     : (isPrivate ? BCRYPT_ECDSA_PRIVATE_P256_MAGIC : BCRYPT_ECDSA_PUBLIC_P256_MAGIC);
        head->cbKey = 32;
        blob += raw;
        // CNG checks the point is on the curve (no BCRYPT_NO_KEY_VALIDATION).
        return BCRYPT_SUCCESS(BCryptImportKeyPair(Alg(alg), nullptr, isPrivate ? BCRYPT_ECCPRIVATE_BLOB : BCRYPT_ECCPUBLIC_BLOB, &k.h,
                                                  reinterpret_cast<PUCHAR>(blob.data()), static_cast<ULONG>(blob.size()), 0));
    }

    inline std::string Derive(const Key& mine, const Key& peer, const std::string& salt, const char* label)
    {
        BCRYPT_SECRET_HANDLE sh = nullptr;
        if (salt.size() != 32 || !BCRYPT_SUCCESS(BCryptSecretAgreement(mine.h, peer.h, &sh, 0)))
            return {};
        BCryptBuffer b[3];
        b[0] = { static_cast<ULONG>(sizeof(BCRYPT_SHA256_ALGORITHM)), KDF_HASH_ALGORITHM, const_cast<wchar_t*>(BCRYPT_SHA256_ALGORITHM) };
        b[1] = { 32, KDF_HMAC_KEY, const_cast<char*>(salt.data()) };
        b[2] = { static_cast<ULONG>(std::strlen(label)), KDF_SECRET_PREPEND, const_cast<char*>(label) };
        BCryptBufferDesc desc{ BCRYPTBUFFER_VERSION, 3, b };
        std::string out(32, '\0');
        ULONG got = 0;
        const bool ok = BCRYPT_SUCCESS(BCryptDeriveKey(sh, BCRYPT_KDF_HMAC, &desc, reinterpret_cast<PUCHAR>(out.data()), 32, &got, 0)) && got == 32;
        BCryptDestroySecret(sh);
        return ok ? out : std::string();
    }

    inline std::string Sign(const Key& k, const std::string& hash32)
    {
        std::string sig(64, '\0');
        ULONG got = 0;
        if (!BCRYPT_SUCCESS(BCryptSignHash(k.h, nullptr, reinterpret_cast<PUCHAR>(const_cast<char*>(hash32.data())), 32, reinterpret_cast<PUCHAR>(sig.data()), 64,
                                           &got, 0)) ||
            got != 64)
            return {};
        return sig;
    }
    inline bool Verify(const std::string& publicHex, const std::string& hash32, const std::string& sigHex)
    {
        std::string pub, sig;
        Key k;
        return hash32.size() == 32 && Unhex(publicHex, pub, 64) && Unhex(sigHex, sig, 64) && Import(kEcdsa, pub, false, k) &&
               BCRYPT_SUCCESS(BCryptVerifySignature(k.h, nullptr, reinterpret_cast<PUCHAR>(const_cast<char*>(hash32.data())), 32,
                                                    reinterpret_cast<PUCHAR>(sig.data()), 64, 0));
    }

    // One direction's AES-256-GCM. The nonce is 4 zero bytes and the frame's 64-bit number.
    inline bool Gcm(BCRYPT_KEY_HANDLE k, bool seal, unsigned long long n, const unsigned char head[4], const unsigned char* in, ULONG len, unsigned char* out,
                    unsigned char tag[16])
    {
        unsigned char nonce[12] = {};
        for (int i = 0; i < 8; ++i)
            nonce[4 + i] = static_cast<unsigned char>(n >> (56 - 8 * i));
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = nonce;
        info.cbNonce = 12;
        info.pbAuthData = const_cast<unsigned char*>(head);
        info.cbAuthData = 4;
        info.pbTag = tag;
        info.cbTag = 16;
        ULONG got = 0;
        const NTSTATUS st = seal ? BCryptEncrypt(k, const_cast<unsigned char*>(in), len, &info, nullptr, 0, out, len, &got, 0)
                                 : BCryptDecrypt(k, const_cast<unsigned char*>(in), len, &info, nullptr, 0, out, len, &got, 0);
        return BCRYPT_SUCCESS(st) && got == len;
    }

    inline bool SendRaw(SOCKET s, const std::string& data)
    {
        const char* at = data.data();
        int left = static_cast<int>(data.size());
        while (left > 0)
        {
            const int n = send(s, at, left, 0);
            if (n <= 0)
                return false;
            at += n;
            left -= n;
        }
        return true;
    }

    class Channel
    {
    public:
        Channel() = default;
        Channel(const Channel&) = delete;
        Channel& operator=(const Channel&) = delete;
        ~Channel() { ResetLocked(); }
        bool Ready() const { return ready_.load(std::memory_order_acquire); }
        void Reset()
        {
            std::lock_guard<std::mutex> l(sendLock_);
            ResetLocked();
        }
        bool Setup(const std::string& sendKey, const std::string& recvKey)
        {
            std::lock_guard<std::mutex> l(sendLock_);
            ResetLocked();
            if (sendKey.size() != 32 || recvKey.size() != 32 ||
                !BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(Alg(kAes), &send_, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(sendKey.data())), 32, 0)) ||
                !BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(Alg(kAes), &recv_, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(recvKey.data())), 32, 0)))
                return false;
            ready_.store(true, std::memory_order_release);
            return true;
        }
        // One frame for this plain text (empty: failed).
        std::string Seal(const std::string& plain)
        {
            std::lock_guard<std::mutex> l(sendLock_);
            if (!Ready() || plain.empty() || plain.size() > kMaxFrame)
                return {};
            std::string out(4 + plain.size() + 16, '\0');
            auto* o = reinterpret_cast<unsigned char*>(out.data());
            const auto len = static_cast<unsigned>(plain.size());
            o[0] = static_cast<unsigned char>(len >> 24), o[1] = static_cast<unsigned char>(len >> 16), o[2] = static_cast<unsigned char>(len >> 8),
            o[3] = static_cast<unsigned char>(len);
            if (!Gcm(send_, true, sendN_++, o, reinterpret_cast<const unsigned char*>(plain.data()), len, o + 4, o + 4 + len))
                return {};
            return out;
        }
        // Seal and send under one lock, so frames leave in the order of their numbers.
        bool Send(SOCKET s, const std::string& plain)
        {
            std::lock_guard<std::mutex> l(orderLock_);
            const std::string frame = Seal(plain);
            return !frame.empty() && SendRaw(s, frame);
        }
        // Takes the whole frames out of `wire` and adds their plain text to `plain`. False: a frame is too big
        // or was changed, replayed or reordered: close the connection.
        bool Open(std::string& wire, std::string& plain)
        {
            std::size_t at = 0;
            while (wire.size() - at >= 4)
            {
                const auto* w = reinterpret_cast<const unsigned char*>(wire.data()) + at;
                const std::size_t len = static_cast<std::size_t>(w[0]) << 24 | static_cast<std::size_t>(w[1]) << 16 | static_cast<std::size_t>(w[2]) << 8 | w[3];
                if (len == 0 || len > kMaxFrame)
                    return false;
                if (wire.size() - at < 4 + len + 16)
                    break;
                const std::size_t from = plain.size();
                plain.resize(from + len);
                unsigned char tag[16];
                std::memcpy(tag, w + 4 + len, 16);
                if (!Ready() || !Gcm(recv_, false, recvN_++, w, w + 4, static_cast<ULONG>(len), reinterpret_cast<unsigned char*>(plain.data()) + from, tag))
                    return false;
                at += 4 + len + 16;
            }
            wire.erase(0, at);
            return true;
        }

    private:
        void ResetLocked()
        {
            ready_ = false;
            if (send_)
                BCryptDestroyKey(send_), send_ = nullptr;
            if (recv_)
                BCryptDestroyKey(recv_), recv_ = nullptr;
            sendN_ = recvN_ = 0;
        }
        BCRYPT_KEY_HANDLE send_ = nullptr, recv_ = nullptr;
        unsigned long long sendN_ = 0, recvN_ = 0;
        std::mutex sendLock_, orderLock_;
        std::atomic<bool> ready_{ false };
    };

    inline std::string Transcript(const std::string& cPub, const std::string& cRand, const std::string& sPub, const std::string& sId)
    {
        return Hash({}, { std::string("VI-MP secure channel 1"), cPub, cRand, sPub, sId });
    }

    // Reads one line (without its end) from a socket that has a receive timeout; what came after it stays in `rest`.
    inline bool ReadLine(SOCKET s, std::string& line, std::string& rest, std::size_t max)
    {
        char chunk[1024];
        for (;;)
        {
            if (const auto nl = rest.find('\n'); nl != std::string::npos)
            {
                line = rest.substr(0, nl);
                rest.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                return true;
            }
            if (rest.size() > max)
                return false;
            const int n = recv(s, chunk, sizeof(chunk), 0);
            if (n <= 0)
                return false;
            rest.append(chunk, n);
        }
    }

    inline std::vector<std::string> Split(const std::string& line)
    {
        std::vector<std::string> f;
        for (std::size_t from = 0;;)
        {
            const auto t = line.find('\t', from);
            f.push_back(line.substr(from, t == std::string::npos ? std::string::npos : t - from));
            if (t == std::string::npos)
                return f;
            from = t + 1;
        }
    }

    // --- Client side ------------------------------------------------------------------------------
    // Blocking: sets a 10 s receive timeout for the answer, then puts it back to none. expectKey: the identity
    // key (128 hex) this server must show, empty for any (the caller then keeps `serverKey`). On a refusal,
    // `error` says why ("nokey": not a VI-MP 1.3 server; "changed": another identity key; "bad": a bad answer).
    inline bool ClientHandshake(SOCKET s, Channel& ch, const std::string& expectKey, std::string& serverKey, std::string& rest, std::string& error)
    {
        Key eph;
        const std::string cRand = Random(32);
        std::string cPub;
        if (!NewKey(kEcdh, eph) || (cPub = Export(eph, BCRYPT_ECCPUBLIC_BLOB, 64)).empty() || cRand.empty())
        {
            error = "crypto";
            return false;
        }
        DWORD wait = 10000, none = 0;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&wait), sizeof(wait));
        std::string line;
        const bool got = SendRaw(s, "VIC1\t" + Hex(cPub) + "\t" + Hex(cRand) + "\n") && ReadLine(s, line, rest, 4096);
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&none), sizeof(none));
        const std::vector<std::string> f = Split(line);
        std::string sPub, sId;
        if (!got || f.size() < 4 || f[0] != "VIS1")
        {
            error = "nokey";
            return false;
        }
        if (!Unhex(f[1], sPub, 64) || !Unhex(f[2], sId, 64))
        {
            error = "bad";
            return false;
        }
        serverKey = Hex(sId);
        if (!expectKey.empty() && !Same(serverKey, expectKey))
        {
            error = "changed";
            return false;
        }
        const std::string th = Transcript(cPub, cRand, sPub, sId);
        Key peer;
        if (th.empty() || !Verify(f[2], th, f[3]) || !Import(kEcdh, sPub, false, peer))
        {
            error = "bad";
            return false;
        }
        const std::string c2s = Derive(eph, peer, th, "c2s"), s2c = Derive(eph, peer, th, "s2c");
        if (!ch.Setup(c2s, s2c))
        {
            error = "crypto";
            return false;
        }
        return true;
    }

    // --- Server side ------------------------------------------------------------------------------
    struct Identity
    {
        Key key;
        std::string publicHex;   // 128 hex: what clients pin
    };

    // server.key: the identity key's private part (hex). Made at the first start; keep it (players who joined
    // know the server by it) and never share it.
    inline bool LoadOrCreateIdentity(const std::wstring& path, Identity& id)
    {
        std::string hex;
        if (HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); f != INVALID_HANDLE_VALUE)
        {
            char buf[256];
            DWORD got = 0;
            if (ReadFile(f, buf, sizeof(buf), &got, nullptr))
                hex.assign(buf, got);
            CloseHandle(f);
        }
        while (!hex.empty() && (hex.back() == '\n' || hex.back() == '\r' || hex.back() == ' '))
            hex.pop_back();
        std::string raw;
        if (Unhex(hex, raw, 96) && Import(kEcdsa, raw, true, id.key))
        {
            id.publicHex = Hex(raw.substr(0, 64));
            return true;
        }
        if (!NewKey(kEcdsa, id.key) || (raw = Export(id.key, BCRYPT_ECCPRIVATE_BLOB, 96)).empty())
            return false;
        id.publicHex = Hex(raw.substr(0, 64));
        const std::string text = Hex(raw) + "\n";
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE)
            return true;   // works for this run; a new key at the next start
        DWORD put = 0;
        WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &put, nullptr);
        CloseHandle(f);
        return true;
    }

    // hello: the client's "VIC1" line (without its end). Sends the answer and sets up the channel.
    inline bool ServerHandshake(SOCKET s, const Identity& id, const std::string& hello, Channel& ch)
    {
        const std::vector<std::string> f = Split(hello);
        std::string cPub, cRand, sId;
        Key peer, eph;
        if (f.size() < 3 || f[0] != "VIC1" || !Unhex(f[1], cPub, 64) || !Unhex(f[2], cRand, 32) || !Unhex(id.publicHex, sId, 64) ||
            !Import(kEcdh, cPub, false, peer) || !NewKey(kEcdh, eph))
            return false;
        const std::string sPub = Export(eph, BCRYPT_ECCPUBLIC_BLOB, 64);
        const std::string th = sPub.empty() ? std::string() : Transcript(cPub, cRand, sPub, sId);
        const std::string sig = th.empty() ? std::string() : Sign(id.key, th);
        if (sig.empty())
            return false;
        const std::string c2s = Derive(eph, peer, th, "c2s"), s2c = Derive(eph, peer, th, "s2c");
        return ch.Setup(s2c, c2s) && SendRaw(s, "VIS1\t" + Hex(sPub) + "\t" + id.publicHex + "\t" + Hex(sig) + "\n");
    }
}
