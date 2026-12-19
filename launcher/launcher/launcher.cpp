// One launcher, two runtime modes. Include the multiplayer UI in this translation unit.
#define VI_MP 1
//
// VI Launcher: a menu of square tiles over Developper\assets\Launcher.jpg (built in):
// CONTINUE (NEW GAME when there is no save yet), UPDATES, VIMP, SETTINGS. Settings
// are the launcher's own (mode, frame rate, player name, language) and every option of
// the runner's Content\data\7952987A\settings.ini, written back in place.
// PLAY starts Content\bin\VIEngine.exe directly, without a console, then
// a full-screen cover hides the pipeline loading; when it is done the cover shows
// "Play" and the key of the connected input, and fades when that key is pressed (the
// key goes on to the game, which never loses the focus to the cover).
//
// VIMP: the server browser (servers.json in Content\config). Join connects to a VIMP server
// (TCP 30120 by default); Host starts Server\Launch Server.exe on this PC and joins it. The
// lobby shows the players and the chat; Play starts the game as PLAY does.


#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <dxgi1_6.h>
#pragma comment(lib,"dxgi.lib")
#include <winsock2.h>
#include <ws2tcpip.h>
#include <wincodec.h>
#include <mmsystem.h>
#include <Xinput.h>
#include <shellapi.h>
#include <commdlg.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <winhttp.h>
#include <wincrypt.h>
#include "../../VIEngine/common/vimp_secure.h"   // VIMP's encrypted connections (security review, finding 1)
#include <tlhelp32.h>
#include "../common/version.h"
#include <wrl/client.h>

#include <algorithm>
#include <charconv>
#include <random>
#include <xaudio2.h>
#include <atomic>
#include <cctype>
#include <cwctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <deque>
#include <memory>
#if defined(VI_MP) && defined(VIMP_SOCIAL_SDK)
// Discord's Social SDK (assets\DiscordSocialSdk-*, see CMakeLists.txt): friends, Rich Presence, global chat.
#define DISCORDPP_IMPLEMENTATION
#include "discordpp.h"
#endif

namespace
{
    namespace fs = std::filesystem;
    using Microsoft::WRL::ComPtr;

    std::atomic<bool> g_mpMode{false};
    constexpr const wchar_t* kAppTitle = L"VI Launcher";
    constexpr const wchar_t* kClassName = L"VILauncher";
    constexpr const wchar_t* kMutexName = L"Local\\VI-Launcher.SingleInstance";
    bool IsMp() { return g_mpMode.load(); }
    // The game's log in Content\logs: VIEngine.log for the solo game, VIMP.log for VIMP's.
    const wchar_t* RunLogName() { return IsMp() ? L"VIMP.log" : L"VIEngine.log"; }

    constexpr int kWidth = 1200, kHeight = 675;
    // VIMP: the menus are drawn at the screen's DPI scale (GDI's world transform, so text and
    // shapes stay sharp), the same size as the launcher's at that DPI, and laid out over the
    // whole window (full screen or a window): a bigger screen shows more, not bigger menus.
    bool g_full = false;
    // Solo full screen (Settings > Display, user 2026-12-18): the launcher's own layout, scaled to fit and centred.
    bool Scaled() { return IsMp() || g_full; }
    struct View { float scale = 1; int x = 0, y = 0; };
    View ViewOf(HWND hwnd)
    {
        RECT c{};
        GetClientRect(hwnd, &c);
        if (!Scaled() || c.right <= 0 || c.bottom <= 0)
            return {};
        if (!IsMp())
        {
            const float fit = std::max(0.5f, std::min(c.right / static_cast<float>(kWidth), c.bottom / static_cast<float>(kHeight)));
            return { fit, static_cast<int>((c.right - kWidth * fit) / 2), static_cast<int>((c.bottom - kHeight * fit) / 2) };
        }
        // The screen's scale, a little more on very big screens (1440p and up), so the menus
        // keep their proportions instead of looking lost.
        const float dpi = GetDpiForWindow(hwnd) / 96.0f * std::max(1.0f, c.bottom / (1200.0f * GetDpiForWindow(hwnd) / 96.0f));
        const float s = std::max(0.5f, std::min({ dpi, c.right / static_cast<float>(kWidth), c.bottom / static_cast<float>(kHeight) }));
        return { s, 0, 0 };
    }
    // The menus' layout area (the window in unscaled units).
    RECT LogicalRect(HWND hwnd)
    {
        RECT c{};
        GetClientRect(hwnd, &c);
        const View v = ViewOf(hwnd);
        if (!Scaled() || c.right <= 0 || c.bottom <= 0 || !IsMp())
            return Scaled() ? RECT{ 0, 0, kWidth, kHeight } : c;
        return { 0, 0, std::max(kWidth, static_cast<int>(c.right / v.scale)), std::max(kHeight, static_cast<int>(c.bottom / v.scale)) };
    }
    // A point of the window as a point of the menus' layout.
    POINT ToLayout(HWND hwnd, POINT p)
    {
        const View v = ViewOf(hwnd);
        if (!Scaled())
            return p;
        return { static_cast<LONG>((p.x - v.x) / v.scale), static_cast<LONG>((p.y - v.y) / v.scale) };
    }
    constexpr COLORREF kPink = RGB(233, 30, 140), kPurple = RGB(120, 50, 200), kWhite = RGB(255, 255, 255);
    std::wstring g_webJoin;
    constexpr UINT_PTR kSplashTimer = 1, kSaveTimer = 2, kAnimTimer = 3;
    constexpr int kMpNavW = 0;     // VIMP: no side bar any more (its pages are tabs at the top, vimp_client.inc)
    constexpr UINT kPingDone = WM_APP + 1, kGameEnded = WM_APP + 2, kUpdateFound = WM_APP + 3, kBenchDone = WM_APP + 40;
    // VIMP: the game's "Disconnect" (its pause menu) posts this to our window just before it closes:
    // once the game has ended, VIMP leaves the server and shows the server browser again instead of closing.
    constexpr UINT kBackToBrowser = WM_APP + 60;
    bool g_backToBrowser = false;
    constexpr const wchar_t* kVersion = VI_VERSION_WSTR;
    constexpr const wchar_t* kDiscordUrl = L"https://discord.gg/YNVrER9hCG";
    constexpr const wchar_t* kUpdateRoot = L"https://www.vimp.fr/Vimp/Download/";
    constexpr const wchar_t* kTitleId = L"7952987A";   // the game's data folder in Content\data

    // --- Language ------------------------------------------------------------------
    int g_lang = 0;   // 0 English, 1 French, 2 Russian, 3 Italian, 4 Spanish, 5 German (launcher.ini lang=en|fr|ru|it|es|de; else Windows' display language)
    constexpr int kLangs = 6;

    // Russian: the English text looked up in lang_ru.inc (not there: English).
    struct RuText { const wchar_t* en; const wchar_t* ru; };
    const RuText kRu[] = {
#include "lang_ru.inc"
    };
    const wchar_t* Russian(const wchar_t* en)
    {
        static const std::map<std::wstring, const wchar_t*> table = [] {
            std::map<std::wstring, const wchar_t*> m;
            for (const RuText& t : kRu)
                m.emplace(t.en, t.ru);
            return m;
        }();
        const auto it = table.find(en);
        return it != table.end() ? it->second : en;
    }
    // Italian, Spanish, German: the English text looked up in lang_eu.inc (not there: English).
    struct EuText { const wchar_t* en; const wchar_t* it; const wchar_t* es; const wchar_t* de; };
    const EuText kEu[] = {
#include "lang_eu.inc"
    };
    const wchar_t* European(const wchar_t* en, int lang)
    {
        static const std::map<std::wstring, const EuText*> table = [] {
            std::map<std::wstring, const EuText*> m;
            for (const EuText& t : kEu)
                m.emplace(t.en, &t);
            return m;
        }();
        const auto it = table.find(en);
        if (it == table.end())
            return en;
        return lang == 3 ? it->second->it : lang == 4 ? it->second->es : it->second->de;
    }
    const wchar_t* T(const wchar_t* en, const wchar_t* fr) { return g_lang == 1 ? fr : g_lang == 2 ? Russian(en) : g_lang >= 3 ? European(en, g_lang) : en; }
    const wchar_t* LangCode() { static const wchar_t* codes[kLangs] = { L"en", L"fr", L"ru", L"it", L"es", L"de" }; return codes[std::clamp(g_lang, 0, kLangs - 1)]; }

    // --- Small helpers -------------------------------------------------------------
    // The game folder (Content, Server and VI Launcher.exe): VI Launcher's own folder; VIMP
    // (VIMP.exe) lives in Content\App, two folders under it.
    fs::path ExeDirectory()
    {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        const fs::path dir = fs::path(path).parent_path();
        if ((_wcsicmp(dir.filename().c_str(), L"App") == 0 || _wcsicmp(dir.filename().c_str(), L"bin") == 0) &&
            _wcsicmp(dir.parent_path().filename().c_str(), L"Content") == 0)
            return dir.parent_path().parent_path();
        return dir;
    }

    // The launchers' settings and lists: Content\config (the files once beside the exes move there).
    fs::path ConfigFile(const wchar_t* name);
    fs::path LiveFriendsFile() { return ConfigFile(L"friends-live.txt"); }   // for the game's pause menu (WriteLiveFriends)
    fs::path ConfigFile(const wchar_t* name)
    {
        const fs::path dir = ExeDirectory() / L"Content" / L"config", file = dir / name, old = ExeDirectory() / name;
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (!fs::exists(file, ec) && fs::exists(old, ec))
        {
            fs::rename(old, file, ec);
            if (ec)
            {
                ec.clear();
                if (fs::copy_file(old, file, ec))
                    fs::remove(old, ec);
            }
        }
        return file;
    }

    std::wstring Trim(const std::wstring& s)
    {
        const auto b = s.find_first_not_of(L" \t\r\n");
        const auto e = s.find_last_not_of(L" \t\r\n");
        return b == std::wstring::npos ? std::wstring() : s.substr(b, e - b + 1);
    }

    std::wstring Widen(const std::string& s)
    {
        if (s.empty())
            return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }

    std::string Narrow(const std::wstring& w)
    {
        if (w.empty())
            return {};
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }

    COLORREF Mix(COLORREF a, COLORREF b, float t)
    {
        t = std::clamp(t, 0.0f, 1.0f);
        return RGB(static_cast<int>(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t), static_cast<int>(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t),
                   static_cast<int>(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t));
    }

    // --- Images (WIC → a 32-bit DIB section) -----------------------------------------
    struct Image
    {
        HBITMAP bmp = nullptr;
        int w = 0, h = 0;
        explicit operator bool() const { return bmp != nullptr; }
    };

    Image MakeImage(IWICBitmapSource* source)
    {
        Image img;
        UINT w = 0, h = 0;
        source->GetSize(&w, &h);
        if (!w || !h)
            return img;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = static_cast<LONG>(w);
        bi.bmiHeader.biHeight = -static_cast<LONG>(h);
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp)
            return img;
        if (FAILED(source->CopyPixels(nullptr, w * 4, w * h * 4, static_cast<BYTE*>(bits))))
        {
            DeleteObject(bmp);
            return img;
        }
        img.bmp = bmp;
        img.w = static_cast<int>(w);
        img.h = static_cast<int>(h);
        return img;
    }

    Image DecodeImageBytes(const void* bytes, std::size_t size, UINT maxW);

    // An image built into the exe (RCDATA id), at most maxW pixels wide (scaled by WIC).
    Image LoadImageResource(int id, UINT maxW)
    {
        HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
        HGLOBAL data = res ? LoadResource(nullptr, res) : nullptr;
        if (!data)
            return {};
        return DecodeImageBytes(LockResource(data), SizeofResource(nullptr, res), maxW);
    }

    // An image file's bytes (PNG, JPEG...) decoded, at most maxW pixels wide (any thread with COM).
    Image DecodeImageBytes(const void* bytes, std::size_t size, UINT maxW)
    {
        if (!bytes || !size)
            return {};
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || FAILED(wic->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(bytes)), static_cast<DWORD>(size))) ||
            FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) || FAILED(decoder->GetFrame(0, &frame)) ||
            FAILED(wic->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            return {};
        UINT w = 0, h = 0;
        converter->GetSize(&w, &h);
        // Pictures from servers and the web: nothing huge (at most 16384 a side, 64 million pixels, and
        // never more than four times as tall as the width kept), refused before any pixel is made
        // (security review, finding 12).
        const UINT keptW = std::min(w, maxW);
        if (!w || !h || w > 16384 || h > 16384 || static_cast<unsigned long long>(w) * h > 64ull * 1024 * 1024 ||
            static_cast<unsigned long long>(h) * keptW / w > 4ull * std::max<UINT>(keptW, 1080))
            return {};
        if (w > maxW && w && h)
        {
            ComPtr<IWICBitmapScaler> scaler;
            if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(converter.Get(), maxW, std::max<UINT>(1, h * maxW / w), WICBitmapInterpolationModeFant)))
                return MakeImage(scaler.Get());
        }
        return MakeImage(converter.Get());
    }

    // The part of img that covers r (keeping proportions), around (fx, fy) in 0..1, zoomed in by zoom.
    void DrawCover(HDC dc, const RECT& r, const Image& img, float fx = 0.5f, float fy = 0.5f, float zoom = 1.0f)
    {
        const int tw = r.right - r.left, th = r.bottom - r.top;
        if (!img || tw <= 0 || th <= 0)
            return;
        const double scale = std::max(static_cast<double>(tw) / img.w, static_cast<double>(th) / img.h) * zoom;
        const int sw = std::min(img.w, static_cast<int>(tw / scale)), sh = std::min(img.h, static_cast<int>(th / scale));
        const int sx = static_cast<int>((img.w - sw) * fx), sy = static_cast<int>((img.h - sh) * fy);
        // Big pictures (the world map, banners, the news picture, the background cards): scaled once with
        // HALFTONE at the size they take on screen, then copied 1:1 each frame. Scaling a 1600 px picture
        // with HALFTONE at every repaint made the VIMP menus lag on big screens (2026-12-16).
        {
            POINT p[2] = { { r.left, r.top }, { r.right, r.bottom } };
            LPtoDP(dc, p, 2);
            const int dw = std::abs(p[1].x - p[0].x), dh = std::abs(p[1].y - p[0].y);
            if (dw * dh >= 40000 && dw <= 4096 && dh <= 4096)
            {
                struct Cached { HBITMAP src = nullptr; int iw = 0, ih = 0, dw = 0, dh = 0, sx = 0, sy = 0, sw = 0, sh = 0; HBITMAP bmp = nullptr; };
                static Cached cache[24];
                static int next = 0;
                Cached* hit = nullptr;
                for (Cached& c : cache)
                    if (c.bmp && c.src == img.bmp && c.iw == img.w && c.ih == img.h && c.dw == dw && c.dh == dh && c.sx == sx && c.sy == sy && c.sw == sw && c.sh == sh)
                        hit = &c;
                HDC mem = CreateCompatibleDC(dc);
                if (!hit)
                {
                    Cached& c = cache[next];
                    next = (next + 1) % 24;
                    if (c.bmp)
                        DeleteObject(c.bmp);
                    HDC screen = GetDC(nullptr);
                    c = Cached{ img.bmp, img.w, img.h, dw, dh, sx, sy, sw, sh, CreateCompatibleBitmap(screen, dw, dh) };
                    ReleaseDC(nullptr, screen);
                    HDC src = CreateCompatibleDC(dc);
                    HGDIOBJ os = SelectObject(src, img.bmp);
                    HGDIOBJ om = SelectObject(mem, c.bmp);
                    SetStretchBltMode(mem, HALFTONE);
                    SetBrushOrgEx(mem, 0, 0, nullptr);
                    StretchBlt(mem, 0, 0, dw, dh, src, sx, sy, sw, sh, SRCCOPY);
                    SelectObject(mem, om);
                    SelectObject(src, os);
                    DeleteDC(src);
                    hit = &c;
                }
                HGDIOBJ old = SelectObject(mem, hit->bmp);
                const int mode = SetStretchBltMode(dc, COLORONCOLOR);
                StretchBlt(dc, r.left, r.top, tw, th, mem, 0, 0, dw, dh, SRCCOPY);
                SetStretchBltMode(dc, mode);
                SelectObject(mem, old);
                DeleteDC(mem);
                return;
            }
        }
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, img.bmp);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchBlt(dc, r.left, r.top, tw, th, mem, sx, sy, sw, sh, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
    }

    // A gradient from (c0, a0) to (c1, a1), horizontal or vertical, alpha shaped by t^curve.
    void BlendGradient(HDC dc, const RECT& r, COLORREF c0, COLORREF c1, BYTE a0, BYTE a1, float curve = 1.0f, bool vertical = false)
    {
        const int w = r.right - r.left, h = r.bottom - r.top;
        if (w <= 0 || h <= 0)
            return;
        const int n = vertical ? h : w;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = vertical ? 1 : n;
        bi.bmiHeader.biHeight = vertical ? -n : 1;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp)
            return;
        auto* px = static_cast<std::uint32_t*>(bits);
        for (int i = 0; i < n; ++i)
        {
            const float t = n > 1 ? static_cast<float>(i) / (n - 1) : 0.0f;
            const float a = (a0 + (a1 - a0) * std::pow(t, curve)) / 255.0f;
            const COLORREF c = Mix(c0, c1, t);
            px[i] = (static_cast<std::uint32_t>(a * 255.0f) << 24) | (static_cast<std::uint32_t>(GetRValue(c) * a) << 16) |
                    (static_cast<std::uint32_t>(GetGValue(c) * a) << 8) | static_cast<std::uint32_t>(GetBValue(c) * a);
        }
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, bmp);
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        AlphaBlend(dc, r.left, r.top, w, h, mem, 0, 0, vertical ? 1 : n, vertical ? n : 1, bf);
        SelectObject(mem, old);
        DeleteDC(mem);
        DeleteObject(bmp);
    }

    void BlendRect(HDC dc, const RECT& r, COLORREF c, BYTE alpha)
    {
        BlendGradient(dc, r, c, c, alpha, alpha);
    }

    // Without pictures (the public build has none): a sunset gradient, a different
    // tint for each variant (0 background, 1.. tiles).
    void Backdrop(HDC dc, const RECT& r, int variant)
    {
        static const COLORREF top[5] = { RGB(58, 24, 92), RGB(120, 30, 110), RGB(70, 40, 140), RGB(150, 40, 90), RGB(40, 50, 120) };
        static const COLORREF bottom[5] = { RGB(236, 120, 110), RGB(250, 160, 90), RGB(230, 90, 150), RGB(250, 190, 120), RGB(200, 110, 200) };
        const int v = std::clamp(variant, 0, 4);
        BlendGradient(dc, r, top[v], bottom[v], 255, 255, 1.0f, true);
        // A soft pink glow from the left.
        BlendGradient(dc, r, kPink, kPurple, 90, 0, 0.7f);
    }

    // A square outline of thickness t, blended.
    void Outline(HDC dc, const RECT& r, COLORREF c, BYTE alpha, int t)
    {
        BlendRect(dc, RECT{ r.left, r.top, r.right, r.top + t }, c, alpha);
        BlendRect(dc, RECT{ r.left, r.bottom - t, r.right, r.bottom }, c, alpha);
        BlendRect(dc, RECT{ r.left, r.top + t, r.left + t, r.bottom - t }, c, alpha);
        BlendRect(dc, RECT{ r.right - t, r.top + t, r.right, r.bottom - t }, c, alpha);
    }

    // --- Boxes, outlines, shadows and glows (anti-aliased, drawn at the device's resolution) ---------
    // The menus are laid out in their own units; VIMP scales them with GDI's world transform.
    // These shapes are made at the device's size and blended without the transform, so their
    // edges stay as sharp as the text at any scale.
    struct DeviceBox { int x = 0, y = 0, w = 0, h = 0; float s = 1; };
    DeviceBox ToDevice(HDC dc, const RECT& r)
    {
        XFORM x{ 1, 0, 0, 1, 0, 0 };
        if (GetGraphicsMode(dc) == GM_ADVANCED)
            GetWorldTransform(dc, &x);
        POINT org{};
        GetViewportOrgEx(dc, &org);
        DeviceBox b;
        b.s = x.eM11 > 0 ? x.eM11 : 1.0f;
        b.x = static_cast<int>(std::floor(r.left * b.s + x.eDx)) + org.x;
        b.y = static_cast<int>(std::floor(r.top * b.s + x.eDy)) + org.y;
        b.w = std::max(0, static_cast<int>(std::ceil((r.right - r.left) * b.s)));
        b.h = std::max(0, static_cast<int>(std::ceil((r.bottom - r.top) * b.s)));
        return b;
    }

    // Blends a premultiplied 32-bit DIB (device pixels) at a device position, ignoring the world transform.
    void BlendDevice(HDC dc, HDC src, const DeviceBox& b, BYTE alpha = 255, bool opaque = false)
    {
        const bool advanced = GetGraphicsMode(dc) == GM_ADVANCED;
        XFORM saved{};
        POINT org{};
        if (advanced)
        {
            GetWorldTransform(dc, &saved);
            ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
        }
        SetViewportOrgEx(dc, 0, 0, &org);
        if (opaque)
            BitBlt(dc, b.x, b.y, b.w, b.h, src, 0, 0, SRCCOPY);
        else
        {
            BLENDFUNCTION bf{ AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
            AlphaBlend(dc, b.x, b.y, b.w, b.h, src, 0, 0, b.w, b.h, bf);
        }
        SetViewportOrgEx(dc, org.x, org.y, nullptr);
        if (advanced)
            SetWorldTransform(dc, &saved);
    }

    // Signed distance from (px, py) to a rounded box of half size (hx, hy) centred at 0 (negative inside).
    float RoundBoxDistance(float px, float py, float hx, float hy, float radius)
    {
        const float qx = std::fabs(px) - (hx - radius), qy = std::fabs(py) - (hy - radius);
        const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
        return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - radius;
    }

    // A box (square corners when radius is 0, as the menus use) filled with a gradient from (c0, a0) to (c1, a1) (left to right, or top to
    // bottom), or only its outline when ring > 0 (thickness). feather > 1 softens the edge over that
    // many units (shadows, glows).
    // A gradient strip (1 x n or n x 1, premultiplied) stretched over a device box: square, sharp
    // boxes cost one AlphaBlend instead of a pass over every pixel.
    void RampDevice(HDC dc, const DeviceBox& b, COLORREF c0, COLORREF c1, BYTE a0, BYTE a1, bool vertical)
    {
        if (b.w <= 0 || b.h <= 0)
            return;
        const int n = c0 == c1 && a0 == a1 ? 1 : vertical ? b.h : b.w;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = vertical ? 1 : n;
        bi.bmiHeader.biHeight = vertical ? -n : 1;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp)
            return;
        auto* px = static_cast<std::uint32_t*>(bits);
        for (int i = 0; i < n; ++i)
        {
            const float t = n > 1 ? static_cast<float>(i) / (n - 1) : 0.0f;
            const COLORREF c = Mix(c0, c1, t);
            const float a = (a0 + (a1 - a0) * t) / 255.0f;
            px[i] = (static_cast<std::uint32_t>(a * 255.0f + 0.5f) << 24) | (static_cast<std::uint32_t>(GetRValue(c) * a) << 16) |
                    (static_cast<std::uint32_t>(GetGValue(c) * a) << 8) | static_cast<std::uint32_t>(GetBValue(c) * a);
        }
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, bmp);
        const bool advanced = GetGraphicsMode(dc) == GM_ADVANCED;
        XFORM saved{};
        POINT org{};
        if (advanced)
        {
            GetWorldTransform(dc, &saved);
            ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
        }
        SetViewportOrgEx(dc, 0, 0, &org);
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        AlphaBlend(dc, b.x, b.y, b.w, b.h, mem, 0, 0, vertical ? 1 : n, vertical ? n : 1, bf);
        SetViewportOrgEx(dc, org.x, org.y, nullptr);
        if (advanced)
            SetWorldTransform(dc, &saved);
        SelectObject(mem, old);
        DeleteDC(mem);
        DeleteObject(bmp);
    }

    // Soft shapes (shadows, glows) are kept once made (by size, colours, softness): an animation
    // changes only how strongly they are blended, so they are not made again every frame.
    struct SoftShape
    {
        int w = 0, h = 0;
        COLORREF c0 = 0, c1 = 0;
        BYTE a0 = 0, a1 = 0;
        bool vertical = false;
        float ring = 0, feather = 0, radius = 0;
        HBITMAP bmp = nullptr;
        std::uint64_t used = 0;
    };
    std::vector<SoftShape> g_softShapes;
    std::uint64_t g_softClock = 0;

    void BoxShape(HDC dc, const RECT& r, float radius, COLORREF c0, COLORREF c1, BYTE a0, BYTE a1, bool vertical = false, float ring = 0,
                    float feather = 1)
    {
        const DeviceBox b = ToDevice(dc, r);
        if (b.w <= 0 || b.h <= 0)
            return;
        // Square and sharp (nearly everything): gradient strips, no pass over the pixels.
        if (radius * b.s < 0.5f && feather * b.s <= 1.0f)
        {
            if (ring <= 0)
            {
                RampDevice(dc, b, c0, c1, a0, a1, vertical);
                return;
            }
            const int t = std::max(1, static_cast<int>(ring * b.s + 0.5f));
            if (2 * t >= b.w || 2 * t >= b.h)
            {
                RampDevice(dc, b, c0, c1, a0, a1, vertical);
                return;
            }
            const DeviceBox top{ b.x, b.y, b.w, t, b.s }, bottom{ b.x, b.y + b.h - t, b.w, t, b.s };
            const DeviceBox left{ b.x, b.y + t, t, b.h - 2 * t, b.s }, right{ b.x + b.w - t, b.y + t, t, b.h - 2 * t, b.s };
            if (vertical)
            {
                RampDevice(dc, top, c0, c0, a0, a0, false);
                RampDevice(dc, bottom, c1, c1, a1, a1, false);
                RampDevice(dc, left, c0, c1, a0, a1, true);
                RampDevice(dc, right, c0, c1, a0, a1, true);
            }
            else
            {
                RampDevice(dc, top, c0, c1, a0, a1, false);
                RampDevice(dc, bottom, c0, c1, a0, a1, false);
                RampDevice(dc, left, c0, c0, a0, a0, true);
                RampDevice(dc, right, c1, c1, a1, a1, true);
            }
            return;
        }
        // Soft: from the cache, made at full strength; one alpha for the whole shape blends it.
        const bool flat = a0 == a1;
        const BYTE k0 = flat ? 255 : a0, k1 = flat ? 255 : a1;
        SoftShape* hit = nullptr;
        for (SoftShape& sh : g_softShapes)
            if (sh.w == b.w && sh.h == b.h && sh.c0 == c0 && sh.c1 == c1 && sh.a0 == k0 && sh.a1 == k1 && sh.vertical == vertical && sh.ring == ring &&
                sh.feather == feather && sh.radius == radius)
                hit = &sh;
        if (!hit)
        {
            if (g_softShapes.size() >= 96)
            {
                auto oldest = std::min_element(g_softShapes.begin(), g_softShapes.end(), [](const SoftShape& x, const SoftShape& y) { return x.used < y.used; });
                DeleteObject(oldest->bmp);
                g_softShapes.erase(oldest);
            }
            g_softShapes.push_back(SoftShape{ b.w, b.h, c0, c1, k0, k1, vertical, ring, feather, radius, nullptr, 0 });
            hit = &g_softShapes.back();
            BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = b.w;
        bi.bmiHeader.biHeight = -b.h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp)
        {
            g_softShapes.pop_back();
            return;
        }
        auto* px = static_cast<std::uint32_t*>(bits);
        const float hx = b.w * 0.5f, hy = b.h * 0.5f;
        const float rad = std::clamp(radius * b.s, 0.0f, std::min(hx, hy));
        const float th = ring * b.s, fe = std::max(1.0f, feather * b.s);
        const int n = vertical ? b.h : b.w;
        std::vector<std::uint32_t> ramp(n);   // the gradient's colour per column or row, premultiplied later
        std::vector<float> rampA(n);
        for (int i = 0; i < n; ++i)
        {
            const float t = n > 1 ? static_cast<float>(i) / (n - 1) : 0.0f;
            const COLORREF c = Mix(c0, c1, t);
            ramp[i] = RGB(GetBValue(c), GetGValue(c), GetRValue(c));   // BGR order for the DIB
            rampA[i] = (k0 + (k1 - k0) * t) / 255.0f;
        }
        for (int y = 0; y < b.h; ++y)
        {
            const float py = y + 0.5f - hy;
            for (int x = 0; x < b.w; ++x)
            {
                const float d = RoundBoxDistance(x + 0.5f - hx, py, hx, hy, rad);
                // fe > 1: the edge fades from d = -fe to 0, so a shadow's box is where it is fully gone.
                float cover = fe > 1.0f ? std::clamp(-d / fe, 0.0f, 1.0f) : std::clamp(0.5f - d, 0.0f, 1.0f);
                if (th > 0)
                    cover = std::min(cover, std::clamp(0.5f + d + th, 0.0f, 1.0f));
                const int i = vertical ? y : x;
                const float a = cover * rampA[i];
                const std::uint32_t c = ramp[i];
                px[y * b.w + x] = (static_cast<std::uint32_t>(a * 255.0f + 0.5f) << 24) |
                                  (static_cast<std::uint32_t>(((c >> 16) & 255) * a) << 16) |
                                  (static_cast<std::uint32_t>(((c >> 8) & 255) * a) << 8) | static_cast<std::uint32_t>((c & 255) * a);
            }
        }
        hit->bmp = bmp;
        }
        hit->used = ++g_softClock;
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, hit->bmp);
        BlendDevice(dc, mem, b, flat ? a0 : 255);
        SelectObject(mem, old);
        DeleteDC(mem);
    }

    void FillBox(HDC dc, const RECT& r, float radius, COLORREF c, BYTE alpha) { BoxShape(dc, r, radius, c, c, alpha, alpha); }
    void BoxOutline(HDC dc, const RECT& r, float radius, COLORREF c, BYTE alpha, float t) { BoxShape(dc, r, radius, c, c, alpha, alpha, false, t); }

    // A soft shadow under a box: dark, spread by 'blur', pushed down by 'drop'.
    void SoftShadow(HDC dc, const RECT& r, float radius, int blur, int drop, BYTE alpha)
    {
        const RECT s{ r.left - blur, r.top - blur + drop, r.right + blur, r.bottom + blur + drop };
        BoxShape(dc, s, radius + blur, RGB(6, 2, 12), RGB(6, 2, 12), alpha, alpha, false, 0, static_cast<float>(blur) * 2);
    }

    // An offscreen layer: drawing into layer.dc uses the same coordinates as the target (same scale),
    // and End() blends it back (with its corners cut, anti-aliased, when radius > 0).
    struct BoxLayer
    {
        HDC target = nullptr, dc = nullptr;
        HBITMAP bmp = nullptr;
        HGDIOBJ old = nullptr;
        std::uint32_t* px = nullptr;
        DeviceBox box;
        RECT r{};

        BoxLayer(HDC t, const RECT& rect) : target(t), r(rect)
        {
            box = ToDevice(t, rect);
            if (box.w <= 0 || box.h <= 0)
                return;
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = box.w;
            bi.bmiHeader.biHeight = -box.h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            void* bits = nullptr;
            bmp = CreateDIBSection(t, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!bmp)
                return;
            px = static_cast<std::uint32_t*>(bits);
            dc = CreateCompatibleDC(t);
            old = SelectObject(dc, bmp);
            SetGraphicsMode(dc, GM_ADVANCED);
            const XFORM x{ box.s, 0, 0, box.s, -r.left * box.s, -r.top * box.s };
            SetWorldTransform(dc, &x);
            SetStretchBltMode(dc, HALFTONE);
            SetBkMode(dc, TRANSPARENT);
        }

        void End(float radius, BYTE alpha = 255)
        {
            if (!dc)
                return;
            GdiFlush();
            const float hx = box.w * 0.5f, hy = box.h * 0.5f, rad = std::clamp(radius * box.s, 0.0f, std::min(hx, hy));
            if (rad < 0.5f && alpha == 255)
            {
                // Square and opaque: copied as it is (no pass over its pixels).
                ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
                BlendDevice(target, dc, box, 255, true);
                return;
            }
            const float a = alpha / 255.0f;
            for (int y = 0; y < box.h; ++y)
            {
                const float py = y + 0.5f - hy;
                const bool corner = std::fabs(py) > hy - rad - 1;
                for (int x = 0; x < box.w; ++x)
                {
                    std::uint32_t& p = px[y * box.w + x];
                    float cover = a;
                    if (corner && std::fabs(x + 0.5f - hx) > hx - rad - 1)
                        cover *= std::clamp(0.5f - RoundBoxDistance(x + 0.5f - hx, py, hx, hy, rad), 0.0f, 1.0f);
                    if (cover >= 0.999f)
                        p |= 0xFF000000u;
                    else
                        p = (static_cast<std::uint32_t>(cover * 255.0f + 0.5f) << 24) | (static_cast<std::uint32_t>(((p >> 16) & 255) * cover) << 16) |
                            (static_cast<std::uint32_t>(((p >> 8) & 255) * cover) << 8) | static_cast<std::uint32_t>((p & 255) * cover);
                }
            }
            // The layer's own transform must be gone before it is read back: GDI applies a source
            // DC's world transform when blending from it (the tile's pixels would be read off its bitmap).
            ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
            BlendDevice(target, dc, box);
        }

        ~BoxLayer()
        {
            if (dc)
            {
                SelectObject(dc, old);
                DeleteDC(dc);
            }
            if (bmp)
                DeleteObject(bmp);
        }
        BoxLayer(const BoxLayer&) = delete;
        BoxLayer& operator=(const BoxLayer&) = delete;
    };

    void ShadowText(HDC dc, const std::wstring& text, RECT r, UINT format, COLORREF colour = kWhite)
    {
        SetBkMode(dc, TRANSPARENT);
        RECT s{ r.left + 1, r.top + 1, r.right + 1, r.bottom + 1 };
        SetTextColor(dc, RGB(8, 5, 14));
        DrawTextW(dc, text.c_str(), -1, &s, format);
        SetTextColor(dc, colour);
        DrawTextW(dc, text.c_str(), -1, &r, format);
    }

    // The menus' colours: dark panels, light text, a muted grey-violet for labels, pink as the accent.
    constexpr COLORREF kPanel = RGB(13, 11, 20), kText = RGB(236, 232, 244), kMuted = RGB(146, 136, 166), kSoftPink = RGB(255, 132, 196);

    // Text with no shadow (on the dark panels).
    void PlainText(HDC dc, const std::wstring& text, RECT r, UINT format, COLORREF colour = kText)
    {
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, colour);
        DrawTextW(dc, text.c_str(), -1, &r, format);
    }

    int TextWidth(HDC dc, HFONT font, const std::wstring& text)
    {
        SelectObject(dc, font);
        SIZE size{};
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
        return size.cx;
    }

    // 1.3.0 style (the menus' concept): the menus' colours for cards, tabs and key caps.
    constexpr COLORREF kCard = RGB(38, 14, 50), kTabOff = RGB(34, 14, 46), kTabText = RGB(240, 230, 245), kTabOnText = RGB(40, 20, 50),
                       kSubTitle = RGB(214, 180, 222);

    // A key cap: a small white box with the key's name in dark capitals (ENTER, ESC, Q, E, LB...).
    // Draws it with its left at x, centred on cy, h tall; returns its width.
    int KeyCap(HDC dc, HFONT font, int x, int cy, int h, const std::wstring& key, bool draw = true)
    {
        std::wstring up = key;
        CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
        const int w = std::max(h, TextWidth(dc, font, up) + 14);
        if (draw)
        {
            const RECT r{ x, cy - h / 2, x + w, cy + h / 2 };
            FillBox(dc, r, 4, RGB(250, 246, 252), 245);
            SelectObject(dc, font);
            PlainText(dc, up, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kTabOnText);
        }
        return w;
    }

    // --- Fonts, images, state ------------------------------------------------------
    struct Fonts
    {
        HFONT row = nullptr, head = nullptr, tab = nullptr, tiny = nullptr, normal = nullptr, bold = nullptr, big = nullptr, tile = nullptr, title = nullptr, play = nullptr, glyph = nullptr,
              logo = nullptr, icon = nullptr, iconBig = nullptr,   // logo: VIMP's side bar; icon: Segoe MDL2 Assets
              compact = nullptr, iconCompact = nullptr, light = nullptr;   // light: regular weight (Social)                // VIMP's compact lists (friends, achievements)
    } g_font;

    Image g_background;          // Launcher.jpg (RCDATA 4)
    Image g_loading;             // loading.png (RCDATA 3)
    Image g_serverCover;         // VIMP: the joined server's loading picture (LOADING), if it has one
    Image g_tileImage[4];        // optional tile_*.jpg (RCDATA 10..13)
    Image g_mpCard[2];           // VIMP's cards, our own pictures (RCDATA 20, 21)
    Image g_mpBanner;            // VIMP's default server banner (RCDATA 25, src/launcher/art/vimp_banner.jpg)
    Image g_worldMap;            // VIMP Home's neon world map (RCDATA 26, src/launcher/art/vimp_worldmap.jpg)
    fs::path g_content;
    // The runner's folder: Content\App (Content\bin before 1.2.0, used while it is still there alone).
    fs::path BinDir()
    {
        std::error_code ec;
        const fs::path app = g_content / L"App";
        return fs::exists(app, ec) || !fs::exists(g_content / L"bin", ec) ? app : g_content / L"bin";
    }
    std::wstring g_status;
    HWND g_main = nullptr;
    HANDLE g_runner = nullptr;

    // --- Input: keyboard, Xbox pad (XInput), PlayStation pad (HID, Sony) ------------
    enum class Pad { Keyboard, Xbox, PlayStation };
    Pad g_pad = Pad::Keyboard;
    // VIMP: the input last used (keyboard / mouse, or the pad): the prompts and the tab keys follow it, so a
    // pad left plugged in does not show L1 / R1 while the keyboard and mouse are used (2026-12-16).
    bool g_kbmInput = false;   // starts on the pad when one is plugged in; a key or a click switches to the keyboard
    Pad ShownPad() { return g_kbmInput ? Pad::Keyboard : g_pad; }   // solo launcher too (2026-12-16)

    bool IsSony(HANDLE device)
    {
        RID_DEVICE_INFO info{};
        info.cbSize = sizeof(info);
        UINT size = sizeof(info);
        return GetRawInputDeviceInfoW(device, RIDI_DEVICEINFO, &info, &size) != static_cast<UINT>(-1) && info.dwType == RIM_TYPEHID &&
               info.hid.dwVendorId == 0x054C;
    }

    // The pads are looked for away from the window's thread, every 2 s: asking an empty XInput slot, and the
    // raw input devices, can take tens of milliseconds, and the launcher stopped that long every 2 s (user
    // 2026-12-18: the launcher very slow, not smooth). The window reads what was found.
    Pad DetectPad();
    std::atomic<int> g_padFound{ 0 };   // a Pad
    std::atomic<int> g_padSlot{ -1 };   // the connected XInput slot, -1 none
    void StartPadWatch()
    {
        static bool started = false;
        if (started)
            return;
        started = true;
        if (HANDLE t = CreateThread(nullptr, 0, [](LPVOID) -> DWORD
            {
                for (;;)
                {
                    int slot = -1;
                    for (DWORD i = 0; i < XUSER_MAX_COUNT && slot < 0; ++i)
                    {
                        XINPUT_STATE s{};
                        if (XInputGetState(i, &s) == ERROR_SUCCESS)
                            slot = static_cast<int>(i);
                    }
                    g_padSlot.store(slot);
                    g_padFound.store(static_cast<int>(DetectPad()));
                    Sleep(2000);
                }
            }, nullptr, 0, nullptr))
            CloseHandle(t);
    }

    Pad DetectPad()
    {
        UINT count = 0;
        if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) == 0 && count)
        {
            std::vector<RAWINPUTDEVICELIST> list(count);
            const UINT got = GetRawInputDeviceList(list.data(), &count, sizeof(RAWINPUTDEVICELIST));
            for (UINT i = 0; i < got && got != static_cast<UINT>(-1); ++i)
                if (list[i].dwType == RIM_TYPEHID && IsSony(list[i].hDevice))
                    return Pad::PlayStation;
        }
        for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i)
        {
            XINPUT_STATE s{};
            if (XInputGetState(i, &s) == ERROR_SUCCESS)
                return Pad::Xbox;
        }
        return Pad::Keyboard;
    }

    // Any button of a Sony pad held in one HID report (DualShock 4 / DualSense, USB or
    // Bluetooth): the face buttons (high nibble of the first button byte) and the next byte.
    bool SonyAnyButton(const BYTE* r, DWORD n, DWORD product)
    {
        if (n < 12)
            return false;
        const bool dualSense = product == 0x0CE6 || product == 0x0DF2;
        std::size_t at = 0;
        if (r[0] == 0x01)
            at = dualSense ? 8 : 5;     // USB
        else if (r[0] == 0x31)
            at = 9;                     // DualSense Bluetooth
        else if (r[0] == 0x11)
            at = 7;                     // DualShock 4 Bluetooth
        return at && at + 1 < n && ((r[at] & 0xF0) != 0 || r[at + 1] != 0);
    }

    DWORD HidProduct(HANDLE device)
    {
        RID_DEVICE_INFO info{};
        info.cbSize = sizeof(info);
        UINT size = sizeof(info);
        return GetRawInputDeviceInfoW(device, RIDI_DEVICEINFO, &info, &size) != static_cast<UINT>(-1) && info.dwType == RIM_TYPEHID ? info.hid.dwProductId : 0;
    }

    // Glyph of the "confirm" (ok) or "back" input of the current pad; returns its width.
    // The shoulder buttons' names for the input in use: LB / RB (Xbox), L1 / R1 (PlayStation), the
    // page keys on the keyboard.
    const wchar_t* ShoulderLabel(bool right)
    {
        if (ShownPad() == Pad::Keyboard)
            return right ? L"PgDn" : L"PgUp";
        if (ShownPad() == Pad::Xbox)
            return right ? L"RB" : L"LB";
        return right ? L"R1" : L"L1";
    }

    int DrawGlyph(HDC dc, int x, int cy, bool ok, bool draw = true)
    {
        const int d = 26;
        if (ShownPad() == Pad::Keyboard)
        {
            const std::wstring key = ok ? T(L"Enter", L"Entrée") : T(L"Esc", L"Échap");
            return KeyCap(dc, g_font.glyph, x, cy, d, key, draw);
        }
        if (draw)
        {
            const RECT r{ x, cy - d / 2, x + d, cy + d / 2 };
            if (ShownPad() == Pad::Xbox)
            {
                HBRUSH b = CreateSolidBrush(ok ? RGB(16, 124, 16) : RGB(200, 30, 30));
                HGDIOBJ ob = SelectObject(dc, b);
                HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
                Ellipse(dc, r.left, r.top, r.right + 1, r.bottom + 1);
                SelectObject(dc, op);
                SelectObject(dc, ob);
                DeleteObject(b);
                SelectObject(dc, g_font.glyph);
                SetTextColor(dc, kWhite);
                SetBkMode(dc, TRANSPARENT);
                RECT t = r;
                DrawTextW(dc, ok ? L"A" : L"B", -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            else
            {
                HPEN pen = CreatePen(PS_SOLID, 2, kWhite);
                HGDIOBJ op = SelectObject(dc, pen);
                HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
                Ellipse(dc, r.left, r.top, r.right, r.bottom);
                if (ok)
                {
                    // Cross.
                    MoveToEx(dc, r.left + 8, r.top + 8, nullptr);
                    LineTo(dc, r.right - 8, r.bottom - 8);
                    MoveToEx(dc, r.right - 9, r.top + 8, nullptr);
                    LineTo(dc, r.left + 7, r.bottom - 8);
                }
                else
                    Ellipse(dc, r.left + 7, r.top + 7, r.right - 7, r.bottom - 7);   // circle
                SelectObject(dc, ob);
                SelectObject(dc, op);
                DeleteObject(pen);
            }
        }
        return d;
    }

    // --- launcher.ini (VI Launcher) / VIMP.ini (VIMP) -------------------------------
    bool g_seriesS = false;                 // Performance Mode (Series S); Quality Mode (Series X) otherwise
    int g_controls = 0;                     // 0 automatic, 1 controller only (no mouse), 2 keyboard and mouse
    int g_display = 0;                      // 0 full screen, 1 windowed, 2 borderless (VIEngine)
    int g_launcherDisplay = 1;              // solo: the launcher's own window, the same values; a window by default (user, 2026-12-18)
    void StatJoin(const std::wstring& address);   // VIMP's achievements (vimp_client.inc)
    void StatHost();
    void StatMinute();
    bool g_streamer = false;                // VIMP streamer mode: the Discord name hidden (Home, Profile, the top right)
    int g_mpDisplay = 1;                    // VIMP (borderless at the first start): 0 full screen, 1 borderless (full screen, not on top), 2 window (Settings)
    int g_music = 50;                       // the music's volume, 0..100 (Settings)
    // VIMP voice: the push-to-talk key (virtual key), the devices by name (empty: Windows' default) and the
    // volumes. Given to VIEngine as VI_VOICE_* when the game starts.
    UINT g_voiceKey = 'N';
    std::wstring g_voiceMic, g_voiceOut;
    int g_micVolume = 100;                  // the microphone, 0..200 %
    int g_voiceVolume = 100;                // the other players' voices, 0..100 %
    int g_lastMenuTrack = 0;
    bool g_menuMusicOn = true;              // VIMP: its menus' music (the button at the top right)
    constexpr int kMenuMusicVol = 14;       // low at first
    int g_menuMusicVol = kMenuMusicVol;     // VIMP: that music's volume, 0..100 (its bar, MenuMusicVolume)
    bool g_fps = false;                     // the FPS counter in the game's top right corner (Settings)
    std::wstring g_benchName;               // a benchmark runs: its files' name (benchmark-<date>_<time>)
    std::atomic<bool> g_benchActive{ false };   // from the start of a benchmark until its results screen is closed
    std::wstring g_benchReport;             // the results screen's text
    int g_benchScroll = 0, g_benchMax = 0;  // the results text, scrolled (pixels)
    bool g_benchOk = false;                 // the benchmark went to the end (there are results)
    int g_benchMinutes = 4;                 // the benchmark's recorded play, in minutes (Settings > Benchmark length: 1, 2, 4 or 8)
    constexpr int kBenchLengths[] = { 1, 2, 4, 8 };
    bool g_mods = true;                     // solo: the mods of Content\mods loaded (Settings > Advanced)
    bool g_debug = false;                   // debug mode: the full performance panel (profiler) and the log file
    // VIEngine's texture streaming fixes, each on by default: Settings > Advanced turns one
    // off (VI_<env>=0) if it misbehaves. Kept in launcher.ini / VIMP.ini as engine_<key>=on|off.
    struct EngineFix { const char* key; const wchar_t* env; const wchar_t* labelEn; const wchar_t* labelFr; const wchar_t* aboutEn; const wchar_t* aboutFr; };
    constexpr EngineFix kEngineFixes[] = {
        { "texture_precreate", L"TEXTURE_PRECREATE", L"Textures made ahead", L"Textures préparées à l'avance",
          L"Makes the graphics card's copy of a streamed texture before the game needs it, so aiming and gunfights do not stall while textures arrive. Applied at the next start.",
          L"Prépare la copie d'une texture sur la carte graphique avant que le jeu en ait besoin, pour que la visée et les fusillades ne saccadent pas pendant l'arrivée des textures. Appliqué au prochain lancement." },
        { "async_resident", L"ASYNC_RESIDENT", L"Textures loaded in the background", L"Textures chargées en arrière-plan",
          L"New textures are made resident on the graphics card in the background instead of in the middle of a frame. Fewer hitches. Applied at the next start.",
          L"Les nouvelles textures sont placées sur la carte graphique en arrière-plan plutôt qu'au milieu d'une image. Moins de saccades. Appliqué au prochain lancement." },
        { "upload_arena_shared", L"UPLOAD_ARENA_SHARED", L"Shared texture uploads", L"Envois de textures partagés",
          L"Textures share their upload memory instead of each taking its own, which saves memory and time when many arrive at once. Applied at the next start.",
          L"Les textures partagent leur mémoire d'envoi au lieu d'en prendre chacune une, ce qui économise mémoire et temps quand beaucoup arrivent en même temps. Appliqué au prochain lancement." },
        { "heap_grow_one", L"HEAP_GROW_ONE", L"Graphics memory grown smoothly", L"Mémoire graphique agrandie en douceur",
          L"The graphics memory pools grow one at a time, and the upload ones ahead of need, instead of many at once in the middle of play. Applied at the next start.",
          L"Les réserves de mémoire graphique grandissent une à la fois, et celles d'envoi en avance, au lieu de plusieurs d'un coup en pleine partie. Appliqué au prochain lancement." },
        { "clzero_patch", L"CLZERO_PATCH", L"Fast memory clearing", L"Effacement mémoire rapide",
          L"Runs the game's memory clearing loops natively instead of emulating each instruction. Faster loading and fewer stalls. Applied at the next start.",
          L"Exécute directement les boucles d'effacement mémoire du jeu au lieu d'émuler chaque instruction. Chargements plus rapides et moins de blocages. Appliqué au prochain lancement." },
    };
    constexpr std::size_t kEngineFixCount = sizeof(kEngineFixes) / sizeof(kEngineFixes[0]);
    bool g_engineOn[kEngineFixCount] = { true, true, true, true, true };
    bool g_discord = true;                  // "VI-Single Player" on the Discord profile while the solo game runs (VIEngine, discord.rs)
    bool g_netDebug = false;                // VIMP: the network's messages in the staff console, F2 (Settings > Advanced)
    bool g_logs = false;                    // Content\logs\VIEngine.log (VIMP.log in multiplayer) written (Settings > Advanced; off: no log)
    std::wstring g_playerName = L"Username";
    std::size_t g_nameCaret = std::wstring::npos;   // where typing goes in the name (npos: at its end; arrows move it)
    std::size_t NameCaret() { return std::min(g_nameCaret, g_playerName.size()); }
    // The name with the caret drawn at its place (blinking), for the name's field and row.
    std::wstring NameWithCaret(bool on)
    {
        std::wstring s = g_playerName;
        s.insert(NameCaret(), on ? L"|" : L"\x200A");
        return s;
    }
    float g_downloadShare = -1.0f;          // VIMP: a server's files arriving (0..1), -1 none
    std::wstring g_mpServer, g_mpSession;   // VIMP: the joined server and our session (vimp_client.inc)
    std::wstring g_mpServerKeyW;            // VIMP: the joined server's identity key, checked again by the game (finding 1)
    std::wstring g_lobbyName;               // VIMP: the joined server's name (WELCOME)
    // VIMP: the joined server's loading screen (LOADING): its picture and music (by hash, kept in
    // Content\data\servers), its line and its Discord invite.
    struct ServerLoading { std::string image, music; std::wstring text, discord; bool known = false; } g_srvLoading;
    // A server's files (loading picture, music...): Content\cache\VIMP\<server's id>\, one folder per server
    // (its id from WELCOME; an older server: a hash of its address). Names with emoji never make a path.
    std::wstring g_serverId;
    fs::path ServerCacheDir()
    {
        std::wstring id = g_serverId;
        if (id.empty())
        {
            unsigned long long h = 1469598103934665603ull;
            for (const wchar_t ch : g_mpServer)
                h = (h ^ static_cast<unsigned>(ch)) * 1099511628211ull;
            wchar_t hex[17];
            swprintf(hex, 17, L"%016llx", h);
            id = hex;
        }
        return g_content / L"cache" / L"VIMP" / id;
    }
    fs::path ServerFile(const std::string& hash, const wchar_t* ext) { return ServerCacheDir() / (Widen(hash) + ext); }
    fs::path FilesDir() { return ServerCacheDir() / L"files"; }   // the resources' downloaded files (vimp_client.inc)
    fs::path ServerMusicFile()
    {
        std::error_code ec;
        const fs::path f = g_srvLoading.music.empty() ? fs::path() : ServerFile(g_srvLoading.music, L".mp3");
        return !f.empty() && fs::exists(f, ec) ? f : fs::path();
    }
    std::string g_masterUrl = "http://127.0.0.1:30110";   // VIMP: the master server list (launcher.ini master_list=)
    constexpr const wchar_t* kMpVersion = VI_MP_VERSION_WSTR;
    void LayerLog(const std::wstring& text);   // Content\logs\VI-Launcher.log (vimp_client.inc)
    void MenuMusicStop();                      // VIMP's menus' music (vimp_client.inc)
    void MenuMusicApply();
    std::wstring g_rate = L"60";            // options.ini frame_rate

    // VI Launcher's choices in launcher.ini, VIMP's in VIMP.ini (made from launcher.ini the first time).
    fs::path PrefsFile()
    {
        if (!IsMp())
            return ConfigFile(L"launcher.ini");
        const fs::path mp = ConfigFile(L"VIMP.ini");
        std::error_code ec;
        if (!fs::exists(mp, ec))
            fs::copy_file(ConfigFile(L"launcher.ini"), mp, ec);
        return mp;
    }

    std::wstring CleanName(const std::wstring& s)
    {
        std::wstring out;
        for (wchar_t c : s)
            if (out.size() < 20 && (iswalnum(c) || c == L'_' || c == L'-' || (c == L' ' && !out.empty() && out.back() != L' ')))
                out += c;
        while (!out.empty() && out.back() == L' ')
            out.pop_back();
        return out;
    }

    // The card the engine takes (the fastest, as Windows ranks them): its maker and its memory in MiB, 0: not known.
    struct Card
    {
        unsigned vendor = 0;
        unsigned long long mb = 0;
    };
    const Card& TheCard()
    {
        static const Card card = []() -> Card {
            ComPtr<IDXGIFactory1> factory;
            if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
                return {};
            ComPtr<IDXGIFactory6> modern;
            factory.As(&modern);
            for (UINT i = 0;; ++i)
            {
                ComPtr<IDXGIAdapter1> adapter;
                const HRESULT hr = modern ? modern->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))
                                          : factory->EnumAdapters1(i, &adapter);
                if (FAILED(hr))
                    return {};
                DXGI_ADAPTER_DESC1 desc{};
                if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                    return { desc.VendorId, static_cast<unsigned long long>(desc.DedicatedVideoMemory) >> 20 };
            }
        }();
        return card;
    }
    // A card known to be another maker's than NVIDIA: no DLSS, no Reflex.
    bool NoDlssCard() { return TheCard().vendor && TheCard().vendor != 0x10de; }
    unsigned long long CardMemoryMb() { return TheCard().mb; }
    // Never chosen yet: Performance (Series S) on a card under 14 GB, Quality above or when it is not known.
    constexpr bool PerformanceFor(unsigned long long cardMb) { return cardMb && cardMb < 14000; }
    // The streaming budget: the game's own for the mode, held to half the card in Quality. Never under Performance's:
    // at 2500 MB the textures stay blurred (seen in game). The engine never raises the game's.
    constexpr unsigned long long BudgetFor(bool seriesS, unsigned long long cardMb)
    {
        const unsigned long long least = 3977, own = seriesS ? least : 6236, half = cardMb ? cardMb / 2 : own;
        return half >= own ? own : half > least ? half : least;
    }
    static_assert(BudgetFor(true, 6144) == 3977 && BudgetFor(true, 12242) == 3977 && BudgetFor(true, 0) == 3977);
    static_assert(BudgetFor(false, 8192) == 4096 && BudgetFor(false, 6144) == 3977 && BudgetFor(false, 12242) == 6121);
    static_assert(BudgetFor(false, 16000) == 6236 && BudgetFor(false, 0) == 6236);
    static_assert(PerformanceFor(12242) && !PerformanceFor(16000) && !PerformanceFor(0));

    void ReadPrefs()
    {
        std::ifstream in(PrefsFile());
        std::string line;
        bool modeChosen = false;
        int lang = -1;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.rfind("mode=", 0) == 0)
                g_seriesS = line.find("performance") != std::string::npos, modeChosen = true;
            else if (line.rfind("name=", 0) == 0)
                g_playerName = CleanName(Widen(line.substr(5)));
            else if (line.rfind("lang=", 0) == 0)
                lang = line.find("fr") != std::string::npos ? 1 : line.find("ru") != std::string::npos ? 2 : line.find("it") != std::string::npos ? 3 :
                       line.find("es") != std::string::npos ? 4 : line.find("de") != std::string::npos ? 5 : 0;
            else if (line.rfind("display=", 0) == 0)
                g_display = line.find("windowed") != std::string::npos ? 1 : line.find("borderless") != std::string::npos ? 2 : 0;
            else if (line.rfind("launcher_display=", 0) == 0)
                g_launcherDisplay = line.find("windowed") != std::string::npos ? 1 : line.find("borderless") != std::string::npos ? 2 : 0;
            else if (line.rfind("streamer=", 0) == 0)
                g_streamer = line.find("on") != std::string::npos;
            else if (line.rfind("mp_display=", 0) == 0)
                g_mpDisplay = line.find("window") != std::string::npos ? 2 : line.find("borderless") != std::string::npos ? 1 : 0;
            else if (line.rfind("menu_first=", 0) == 0 && line.size() == 12)
                g_lastMenuTrack = line.back() - '0';
            else if (line.rfind("menu_music=", 0) == 0)
                g_menuMusicOn = line.find("off") == std::string::npos;
            else if (line.rfind("menu_volume=", 0) == 0)   // (menu_music_volume=, before 2026-12-16: another scale, ignored)
                g_menuMusicVol = std::clamp(atoi(line.c_str() + 12), 0, 100);
            else if (line.rfind("voice_key=", 0) == 0)
            {
                const int vk = atoi(line.c_str() + 10);
                if (vk > 0 && vk < 256)
                    g_voiceKey = static_cast<UINT>(vk);
            }
            else if (line.rfind("voice_mic=", 0) == 0)
                g_voiceMic = Widen(line.substr(10));
            else if (line.rfind("voice_out=", 0) == 0)
                g_voiceOut = Widen(line.substr(10));
            else if (line.rfind("mic_volume=", 0) == 0)
                g_micVolume = std::clamp(atoi(line.c_str() + 11), 0, 200) / 10 * 10;
            else if (line.rfind("voice_volume=", 0) == 0)
                g_voiceVolume = std::clamp(atoi(line.c_str() + 13), 0, 100) / 10 * 10;
            else if (line.rfind("music=", 0) == 0)
                g_music = std::clamp(atoi(line.c_str() + 6), 0, 100) / 25 * 25;
            else if (line.rfind("fps=", 0) == 0)
                g_fps = line.find("on") != std::string::npos;
            else if (line.rfind("discord=", 0) == 0)
                g_discord = line.find("off") == std::string::npos;
            else if (line.rfind("logs=", 0) == 0)
                g_logs = line.find("on") != std::string::npos;
            else if (line.rfind("mods=", 0) == 0)
                g_mods = line.find("off") == std::string::npos;
            else if (line.rfind("bench_minutes=", 0) == 0)
            {
                const int m = atoi(line.c_str() + 14);
                for (const int l : kBenchLengths)
                    if (m == l)
                        g_benchMinutes = m;
            }
            // engine_<fix>=off of older versions is ignored: the texture streaming fixes are always on (1.3.0).
            else if (line.rfind("net_debug=", 0) == 0)
                g_netDebug = line.find("on") != std::string::npos;
            else if (line.rfind("debug=", 0) == 0)
                g_debug = line.find("on") != std::string::npos;
            else if (line.rfind("master_list=", 0) == 0 && line.size() > 12)
            {
                g_masterUrl = line.substr(12);   // kept as written (1.3.0: no silent rewrite of a loopback list; security review, finding 5)
            }
            else if (line.rfind("controls=", 0) == 0)
                g_controls = line.find("pad") != std::string::npos ? 1 : line.find("mnk") != std::string::npos ? 2 : 0;
        }
        if (!modeChosen)
            g_seriesS = PerformanceFor(CardMemoryMb());
        if (g_playerName.empty())
            g_playerName = L"Username";
        const LANGID ui = PRIMARYLANGID(GetUserDefaultUILanguage());
        g_lang = lang >= 0 ? lang : ui == LANG_FRENCH ? 1 : ui == LANG_RUSSIAN ? 2 : ui == LANG_ITALIAN ? 3 : ui == LANG_SPANISH ? 4 : ui == LANG_GERMAN ? 5 : 0;
    }

    void WritePrefs()
    {
        std::ofstream out(PrefsFile(), std::ios::trunc);
        out << "mode=" << (g_seriesS ? "performance" : "quality") << "\n";
        out << "name=" << Narrow(g_playerName.empty() ? std::wstring(L"Username") : g_playerName) << "\n";
        out << "lang=" << Narrow(LangCode()) << "\n";
        out << "controls=" << (g_controls == 1 ? "pad" : g_controls == 2 ? "mnk" : "auto") << "\n";
        out << "display=" << (g_display == 1 ? "windowed" : g_display == 2 ? "borderless" : "fullscreen") << "\n";
        out << "mp_display=" << (g_mpDisplay == 2 ? "window" : g_mpDisplay == 1 ? "borderless" : "fullscreen") << "\n";
        out << "launcher_display=" << (g_launcherDisplay == 1 ? "windowed" : g_launcherDisplay == 2 ? "borderless" : "fullscreen") << "\n";
        out << "streamer=" << (g_streamer ? "on" : "off") << "\n";
        out << "music=" << g_music << "\n";
        if (IsMp())
        {
            out << "menu_first=" << g_lastMenuTrack << "\n";
            out << "menu_music=" << (g_menuMusicOn ? "on" : "off") << "\n";
            out << "menu_volume=" << g_menuMusicVol << "\n";
            out << "voice_key=" << g_voiceKey << "\n";
            out << "voice_mic=" << Narrow(g_voiceMic) << "\n";
            out << "voice_out=" << Narrow(g_voiceOut) << "\n";
            out << "mic_volume=" << g_micVolume << "\n";
            out << "voice_volume=" << g_voiceVolume << "\n";
        }
        out << "fps=" << (g_fps ? "on" : "off") << "\n";
        out << "discord=" << (g_discord ? "on" : "off") << "\n";
        out << "logs=" << (g_logs ? "on" : "off") << "\n";
        out << "mods=" << (g_mods ? "on" : "off") << "\n";
        out << "net_debug=" << (g_netDebug ? "on" : "off") << "\n";
        out << "debug=" << (g_debug ? "on" : "off") << "\n";
        out << "bench_minutes=" << g_benchMinutes << "\n";
        out << "master_list=" << g_masterUrl << "\n";
    }

    // --- Content\options.ini: exactly two lines --------------------------------------
    std::wstring Budget() { return std::to_wstring(BudgetFor(g_seriesS, CardMemoryMb())); }

    void ReadOptions()
    {
        std::ifstream in(g_content / L"Data/options.ini", std::ios::binary);
        if(!in) in.open(g_content / L"options.ini",std::ios::binary);
        std::string line;
        while (std::getline(in, line))
        {
            std::wstring t = Trim(Widen(line));
            if (t.rfind(L"frame_rate", 0) == 0)
            {
                const auto eq = t.find(L'=');
                const std::wstring v = eq == std::wstring::npos ? L"" : Trim(t.substr(eq + 1));
                if (v == L"30" || v == L"40" || v == L"60")
                    g_rate = v;
            }
        }
    }

    bool WriteOptions()
    {
        const std::string text = "frame_rate=" + Narrow(g_rate) + "\r\nstream_budget=" + Narrow(Budget());
        std::error_code ec;
        fs::create_directories(g_content / L"Data",ec);
        const fs::path path = g_content / L"Data/options.ini", temp = g_content / L"Data/options.ini.tmp";
        {
            std::ofstream file(temp, std::ios::binary | std::ios::trunc);
            if (!file)
                return false;
            file.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!file)
                return false;
        }
        return MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }

    // --- The runner's settings.ini (Content\data\7952987A\settings.ini) -------------
    // Each option is a "key = value" line after its comment: "; Label. Description." then
    // "; Values: a, b, c. Takes effect ...". Only the value of a line is ever rewritten.
    struct Option
    {
        std::wstring key, value, label, about, effect, section;
        std::wstring previousOutput;   // Restore when cycling past 2K → 4K in this menu.
        std::vector<std::wstring> values;
        std::size_t line = 0;
    };
    struct FrText { const wchar_t* key; const wchar_t* label; const wchar_t* about; };
    const FrText kFr[] = {
#include "settings_fr.inc"
    };

    std::vector<std::string> g_iniLines;   // settings.ini, each line with its own ending
    std::vector<Option> g_options;
    bool g_iniDirty = false;

    // The game's settings: settings.ini for the solo game, settings-mp.ini for VIMP's (VIEngine reads the
    // same names), each with its own choices; VIMP's starts as a copy of the solo one.
    fs::path SettingsFile()
    {
        const fs::path dir = g_content / L"data" / kTitleId;
        if (!IsMp())
            return dir / L"settings.ini";
        std::error_code ec;
        if (!fs::exists(dir / L"settings-mp.ini", ec) && fs::exists(dir / L"settings.ini", ec))
            fs::copy_file(dir / L"settings.ini", dir / L"settings-mp.ini", ec);
        return dir / L"settings-mp.ini";
    }

    struct RuOption { const wchar_t* key; const wchar_t* label; const wchar_t* about; };
    const RuOption kRuOptions[] = {
#include "settings_ru.inc"
    };
    const RuOption* RussianOption(const std::wstring& key)
    {
        for (const RuOption& o : kRuOptions)
            if (key == o.key)
                return &o;
        return nullptr;
    }

    const FrText* French(const std::wstring& key)
    {
        for (const FrText& f : kFr)
            if (key == f.key)
                return &f;
        return nullptr;
    }

    // Our own label and description of each option, in both languages (settings_text.inc).
    struct OurText { const wchar_t* key; const wchar_t* labelEn; const wchar_t* labelFr; const wchar_t* aboutEn; const wchar_t* aboutFr; };
    const OurText kOurs[] = {
#include "settings_text.inc"
    };

    const OurText* Ours(const std::wstring& key)
    {
        for (const OurText& t : kOurs)
            if (key == t.key)
                return &t;
        return nullptr;
    }

    std::wstring CutSentence(std::wstring& s)   // the text up to the first ". ", removed from s
    {
        const auto at = s.find(L". ");
        std::wstring head = at == std::wstring::npos ? s : s.substr(0, at + 1);
        s = at == std::wstring::npos ? L"" : Trim(s.substr(at + 2));
        if (!head.empty() && head.back() == L'.' && (head.size() < 2 || head[head.size() - 2] != L'.'))
            head.pop_back();
        return Trim(head);
    }

    // What the options left at "default" really are, written by VIEngine at each start of the game beside the
    // settings file ("key=value" lines, settings.rs default_values_path).
    std::map<std::wstring, std::wstring> g_gameValues;
    std::wstring g_screenSize;   // the screen's size, as one of the game's resolutions
    // The main screen's own size when the game has it, else the game's largest size that fits on it.
    std::wstring ScreenSize()
    {
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode))
            return L"";
        static const std::pair<DWORD, DWORD> sizes[] = {   // VIEngine-game settings.rs, "resolution"; largest first
            { 3840, 2160 }, { 5120, 1440 }, { 3440, 1440 }, { 3840, 1200 }, { 2560, 1440 }, { 1920, 1080 }, { 1664, 936 }, { 1280, 720 } };
        for (const auto& [w, h] : sizes)
            if (w <= mode.dmPelsWidth && h <= mode.dmPelsHeight)
                return std::to_wstring(w) + L"x" + std::to_wstring(h);
        return L"";
    }
    void LoadGameValues()
    {
        g_gameValues.clear();
        g_screenSize = ScreenSize();
        const fs::path ini = SettingsFile();
        std::ifstream in(ini.parent_path() / (ini.stem().wstring() + L"-values.txt"), std::ios::binary);
        for (std::string line; std::getline(in, line);)
            if (const auto eq = line.find('='); eq != std::string::npos)
                g_gameValues[Trim(Widen(line.substr(0, eq)))] = Trim(Widen(line.substr(eq + 1)));
    }

    std::wstring DefaultReal(const std::wstring& key);

    // One entry per value: "default" takes the place of the listed value it stands for ("Off" was there twice).
    // The player's own choice of that same value stays as it is in the file, and then stands for both.
    void MergeDefault(Option& o)
    {
        const std::wstring real = DefaultReal(o.key);
        const std::wstring def = L"default";
        const auto has = [&](const std::wstring& v) { return std::find(o.values.begin(), o.values.end(), v) != o.values.end(); };
        if (!real.empty() && has(def) && has(real))
        {
            o.values.erase(std::remove(o.values.begin(), o.values.end(), def), o.values.end());
            if (o.value != real)
                std::replace(o.values.begin(), o.values.end(), real, def);
        }
        else if (!real.empty() && o.value == real && has(def))
            std::replace(o.values.begin(), o.values.end(), def, real);
        else if (!real.empty() && o.value == def && has(real))
            std::replace(o.values.begin(), o.values.end(), real, def);
        if (!has(o.value))
            o.values.insert(o.values.begin(), o.value);
    }

    void LoadSettingsIni()
    {
        LoadGameValues();
        g_iniLines.clear();
        g_options.clear();
        // No settings.ini yet (never played): the runner's own default file (built in,
        // RCDATA 5), written there at the first change; IVGame reads an existing file as is.
        std::string bytes;
        if (std::ifstream in(SettingsFile(), std::ios::binary); in)
            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        else if (HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(5), RT_RCDATA))
            if (HGLOBAL data = LoadResource(nullptr, res))
                bytes.assign(static_cast<const char*>(LockResource(data)), SizeofResource(nullptr, res));
        if (bytes.empty())
            return;
        for (std::size_t at = 0; at < bytes.size();)
        {
            auto end = bytes.find('\n', at);
            end = end == std::string::npos ? bytes.size() : end + 1;
            g_iniLines.push_back(bytes.substr(at, end - at));
            at = end;
        }
        std::vector<std::wstring> comments;
        std::wstring section;
        for (std::size_t i = 0; i < g_iniLines.size(); ++i)
        {
            const std::wstring t = Trim(Widen(g_iniLines[i]));
            if (t.empty())
                comments.clear();
            else if (t[0] == L';' || t[0] == L'#')
                comments.push_back(Trim(t.substr(1)));
            else if (t[0] == L'[')
            {
                section = Trim(t.substr(1, t.find(L']') - 1));
                comments.clear();
            }
            else if (const auto eq = t.find(L'='); eq != std::wstring::npos && eq > 0)
            {
                Option o;
                o.key = Trim(t.substr(0, eq));
                o.value = Trim(t.substr(eq + 1));
                o.section = section;
                o.line = i;
                for (const std::wstring& c : comments)
                {
                    if (c.rfind(L"Values:", 0) == 0)
                    {
                        std::wstring rest = Trim(c.substr(7));
                        const std::wstring list = CutSentence(rest);
                        // The effect sentence, without the one saying that an environment variable wins over it.
                        auto cut = rest.find(L" wins over it");
                        if (cut != std::wstring::npos)
                        {
                            const auto start = rest.rfind(L". ", cut);
                            cut = start == std::wstring::npos ? 0 : start + 2;
                        }
                        o.effect = Trim(cut == std::wstring::npos ? rest : rest.substr(0, cut));
                        for (std::size_t a = 0; a <= list.size();)
                        {
                            auto b = list.find(L", ", a);
                            if (b == std::wstring::npos)
                                b = list.size();
                            const std::wstring v = Trim(list.substr(a, b - a));
                            const auto to = v.find(L" to ");
                            if (to != std::wstring::npos)
                            {
                                const int lo = _wtoi(v.substr(0, to).c_str()), hi = _wtoi(v.substr(to + 4).c_str());
                                for (int k = lo; k <= hi && hi - lo <= 100; ++k)
                                    o.values.push_back(std::to_wstring(k));
                            }
                            else if (!v.empty() && _wcsnicmp(v.c_str(), L"ditto", 5) != 0)   // DittoSR: not shipped
                                                                                                 // (mvfg back as VI-Engine, 2026-12-17)
                                o.values.push_back(v);
                            a = b + 2;
                        }
                    }
                    else if (o.label.empty())
                    {
                        std::wstring rest = c;
                        o.label = CutSentence(rest);
                        o.about = rest;
                    }
                }
                if (o.label.empty())
                    o.label = o.key;
                // Fixed render heights (VIEngine 1.4.0): a settings.ini written by an older VIEngine keeps the old
                // "Values:" comment, so they are added here.
                if (o.key == L"upscaler_mode")
                    for (const wchar_t* h : { L"540p", L"720p", L"900p", L"1080p", L"1260p", L"1440p", L"1620p", L"1800p" })
                        if (std::find(o.values.begin(), o.values.end(), h) == o.values.end())
                            o.values.push_back(h);
                // The upscaler and its quality have no "default" entry (2026-12-16, user): the upscaler is off
                // unless picked, its quality Performance (VIEngine's own defaults, so the file means the same).
                // The upscaler's choices (2026-12-17, user): None (the game at the chosen resolution), VI-Engine
                // (fixed render heights), DLSS, FSR. DittoSR stays readable in the file but is not offered.
                if (o.key == L"upscaler")
                {
                    o.values.erase(std::remove(o.values.begin(), o.values.end(), std::wstring(L"dittosr")), o.values.end());
                    if (std::find(o.values.begin(), o.values.end(), L"vi-engine") == o.values.end())
                    {
                        const auto off = std::find(o.values.begin(), o.values.end(), L"off");
                        o.values.insert(off == o.values.end() ? o.values.end() : off + 1, L"vi-engine");
                    }
                }
                if (o.key == L"upscaler" || o.key == L"upscaler_mode")
                {
                    o.values.erase(std::remove(o.values.begin(), o.values.end(), std::wstring(L"default")), o.values.end());
                    if (o.value == L"default")
                        o.value = o.key == L"upscaler" ? L"off" : L"performance";
                }
                // DLSS only where it works (2026-12-17, user): an AMD or Intel card is not offered it, and
                // what was left on it goes to FSR. On an NVIDIA card the generator's automatic choice is DLSS.
                if (o.key == L"upscaler" || o.key == L"frame_generator")
                {
                    const bool generator = o.key == L"frame_generator";
                    const auto drop = [&](const wchar_t* v) { o.values.erase(std::remove(o.values.begin(), o.values.end(), std::wstring(v)), o.values.end()); };
                    if (NoDlssCard())
                    {
                        drop(L"dlss");
                        if (generator)
                            drop(L"default");
                        if (o.value == L"dlss" || (generator && o.value == L"default"))
                            o.value = L"fsr";
                    }
                    else if (generator && std::find(o.values.begin(), o.values.end(), L"default") != o.values.end())
                    {
                        drop(L"dlss");
                        if (o.value == L"dlss")
                            o.value = L"default";
                    }
                }
                if (o.key == L"resolution" && std::find(o.values.begin(), o.values.end(), L"3840x1200") == o.values.end())
                    o.values.push_back(L"3840x1200");
                MergeDefault(o);
                comments.clear();
                if (o.key != L"frame_rate" && o.section != L"layer")   // frame_rate: the launcher's own (its environment variable wins); [layer]: paths
                    g_options.push_back(std::move(o));
            }
        }
    }

    bool SaveSettingsIni()
    {
        g_iniDirty = false;
        if (g_iniLines.empty())
            return true;
        for (const Option& o : g_options)
        {
            std::string& line = g_iniLines[o.line];
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::size_t start = eq + 1;
            while (start < line.size() && (line[start] == ' ' || line[start] == '\t'))
                ++start;
            std::size_t end = line.size();
            while (end > start && (line[end - 1] == '\n' || line[end - 1] == '\r'))
                --end;
            line = line.substr(0, start) + Narrow(o.value) + line.substr(end);
        }
        std::string text;
        for (const std::string& l : g_iniLines)
            text += l;
        const fs::path path = SettingsFile(), temp = SettingsFile().wstring() + L".tmp";
        std::error_code dirError;
        fs::create_directories(path.parent_path(), dirError);   // data/7952987A (never the saves folder)
        {
            std::ofstream file(temp, std::ios::binary | std::ios::trunc);
            if (!file)
                return false;
            file.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!file)
                return false;
        }
        return MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }

    std::wstring ShowValue(const std::wstring& v)
    {
        static const std::pair<const wchar_t*, const wchar_t*> words[] = {
            { L"dlss", L"DLSS" }, { L"fsr", L"FSR" }, { L"vi-engine", L"VI-Engine" }, { L"mvfg", L"VI-Engine" }, { L"dittosr", L"DittoSR" }, { L"ditto", L"DittoSR" },
            { L"en", L"English" }, { L"de", L"Deutsch" }, { L"fr", L"Français" }, { L"pl", L"Polski" }, { L"tr", L"Türkçe" },
            { L"zh-CN", L"简体中文" }, { L"zh-TW", L"繁體中文" }, { L"es", L"Español" }, { L"pt-BR", L"Português (Brasil)" }, { L"ru", L"Русский" },
        };
        for (const auto& p : words)
            if (v == p.first)
                return p.second;
        std::wstring out = v;
        if (g_lang == 1)
        {
            static const std::pair<const wchar_t*, const wchar_t*> fr[] = {
                { L"default", L"par défaut" }, { L"off", L"désactivé" }, { L"on", L"activé" }, { L"low", L"bas" }, { L"medium", L"moyen" },
                { L"custom", L"personnalisé" }, { L"high", L"élevé" }, { L"ultra", L"ultra" }, { L"full", L"complète" }, { L"1 level down", L"1 niveau en dessous" },
                { L"2 levels down", L"2 niveaux en dessous" }, { L"centered", L"centré" }, { L"screen edges", L"bords de l'écran" },
                { L"native", L"natif" }, { L"ultra quality", L"ultra qualité" }, { L"quality", L"qualité" }, { L"balanced", L"équilibré" },
                { L"performance", L"performance" }, { L"ultra performance", L"ultra performance" }, { L"boost", L"boost" },
            };
            for (const auto& p : fr)
                if (v == p.first)
                    out = p.second;
        }
        else if (g_lang >= 3)
        {
            // Italian, Spanish, German.
            static const wchar_t* const eu[][4] = {
                { L"default", L"predefinito", L"predeterminado", L"Standard" }, { L"off", L"disattivato", L"desactivado", L"aus" },
                { L"on", L"attivato", L"activado", L"an" }, { L"low", L"basso", L"bajo", L"niedrig" }, { L"medium", L"medio", L"medio", L"mittel" },
                { L"custom", L"personalizzato", L"personalizado", L"eigener Wert" }, { L"high", L"alto", L"alto", L"hoch" }, { L"ultra", L"ultra", L"ultra", L"ultra" }, { L"full", L"completo", L"completo", L"voll" },
                { L"1 level down", L"1 livello in meno", L"1 nivel menos", L"1 Stufe niedriger" },
                { L"2 levels down", L"2 livelli in meno", L"2 niveles menos", L"2 Stufen niedriger" }, { L"centered", L"centrato", L"centrado", L"zentriert" },
                { L"screen edges", L"bordi dello schermo", L"bordes de la pantalla", L"Bildschirmränder" }, { L"native", L"nativa", L"nativa", L"nativ" },
                { L"ultra quality", L"ultra qualità", L"ultra calidad", L"Ultra-Qualität" }, { L"quality", L"qualità", L"calidad", L"Qualität" },
                { L"balanced", L"bilanciato", L"equilibrado", L"ausgewogen" }, { L"performance", L"prestazioni", L"rendimiento", L"Leistung" },
                { L"ultra performance", L"ultra prestazioni", L"ultra rendimiento", L"Ultra-Leistung" }, { L"boost", L"boost", L"boost", L"Boost" },
            };
            for (const auto& p : eu)
                if (v == p[0])
                    out = p[g_lang - 2];
        }
        else if (g_lang == 2)
        {
            static const std::pair<const wchar_t*, const wchar_t*> ru[] = {
                { L"default", L"по умолчанию" }, { L"off", L"выкл." }, { L"on", L"вкл." }, { L"low", L"низкое" }, { L"medium", L"среднее" },
                { L"custom", L"своё" }, { L"high", L"высокое" }, { L"ultra", L"ультра" }, { L"full", L"полное" }, { L"1 level down", L"на 1 уровень ниже" },
                { L"2 levels down", L"на 2 уровня ниже" }, { L"centered", L"по центру" }, { L"screen edges", L"края экрана" },
                { L"native", L"нативное" }, { L"ultra quality", L"ультра качество" }, { L"quality", L"качество" }, { L"balanced", L"баланс" },
                { L"performance", L"производительность" }, { L"ultra performance", L"ультра производительность" }, { L"boost", L"boost" },
                { L"Русский", L"Русский" },
            };
            for (const auto& p : ru)
                if (v == p.first)
                    out = p.second;
        }
        if (!out.empty())
            CharUpperBuffW(out.data(), 1);   // "Par défaut", "Élevé", "High" (accents too)
        return out;
    }

    // --- Plain value names (Settings) ------------------------------------------------------
    // Players see words (Normal, Low, High, Ultra...) or percentages instead of the file's numbers
    // (-1, 0.5, 2/3...). Only the text shown changes: the same value is written to settings.ini.
    const wchar_t* LevelWord(int level)   // -4 .. +4 around the game's normal (0)
    {
        switch (std::clamp(level, -4, 4))
        {
        case -4: return T(L"Minimum", L"Minimum");
        case -3: return T(L"Very low", L"Très bas");
        case -2: return T(L"Low", L"Bas");
        case -1: return T(L"Medium", L"Moyen");
        case 0: return T(L"Normal", L"Normal");
        case 1: return T(L"High", L"Élevé");
        case 2: return T(L"Very high", L"Très élevé");
        case 3: return T(L"Ultra", L"Ultra");
        default: return T(L"Maximum", L"Maximum");
        }
    }

    bool IsNumber(const std::wstring& v, double& out)
    {
        if (v.empty())
            return false;
        wchar_t* end = nullptr;
        out = wcstod(v.c_str(), &end);
        return end && *end == 0;
    }

    std::wstring Percent(double share)
    {
        return std::to_wstring(static_cast<int>(share * 100.0 + 0.5)) + L" %";
    }

    // How an option's numbers read: a scale around a "normal" value (1, or 0 for a bias), where higher
    // is better (+1) or worse (-1, a bias or a cut-off); a plain ladder (lowest to highest); a share
    // shown as a percentage; or the number itself.
    enum class ValueStyle { Number, Scale, Ladder, Percent, Fraction };
    struct ValueRule { const wchar_t* key; ValueStyle style; double normal; int better; };
    const ValueRule kValueRules[] = {
        { L"scaling_mode", ValueStyle::Fraction, 0, 1 },
        { L"upscaler_sharpening", ValueStyle::Percent, 0, 1 },
        { L"sharpen_intensity", ValueStyle::Percent, 0, 1 },
        { L"motion_blur_scale", ValueStyle::Percent, 0, 1 },
        { L"grass_lod", ValueStyle::Scale, 1, 1 },
        { L"object_detail_distance", ValueStyle::Scale, 1, 1 },
        { L"texture_distance_", ValueStyle::Scale, 1, 1 },   // every texture_distance_* (prefix)
        { L"vehicle_lod_bias", ValueStyle::Scale, 0, -1 },
        { L"texture_level_bias", ValueStyle::Scale, 0, -1 },
        { L"small_cull_threshold", ValueStyle::Ladder, 0, -1 },
        { L"decoration_texture_shift", ValueStyle::Ladder, 0, -1 },
        { L"lens_flares_screen_res_div_exponent", ValueStyle::Ladder, 0, -1 },
        { L"taa", ValueStyle::Ladder, 0, 1 },
        { L"motion_blur_limit", ValueStyle::Ladder, 0, 1 },
        { L"ssro_sample_count", ValueStyle::Ladder, 0, 1 },
        { L"water_reflection_res_", ValueStyle::Ladder, 0, 1 },
        { L"vehicle_hd_count", ValueStyle::Ladder, 0, 1 },
        { L"texture_upgrades_a_frame", ValueStyle::Ladder, 0, 1 },
        { L"graphics_quality_preset", ValueStyle::Ladder, 0, 1 },
        { L"directional_screen_space_shadow_quality", ValueStyle::Ladder, 0, 1 },
        { L"world_height_shadow_quality", ValueStyle::Ladder, 0, 1 },
    };

    const ValueRule* RuleOf(const std::wstring& key)
    {
        for (const ValueRule& r : kValueRules)
        {
            const std::wstring k = r.key;
            if (key == k || (k.back() == L'_' && key.rfind(k, 0) == 0))
                return &r;
        }
        return nullptr;
    }

    // The size VIEngine renders at before upscaling for an upscaler_mode value (dlss.rs render_size): each side
    // a part of the output's, or a fixed height ("720p") with the width following the output's shape, never
    // above the output nor below a third of it, on a 16-pixel grid. Empty when the output size is not known.
    std::wstring UpscalerRenderSize(const std::wstring& v)
    {
        int ow = 0, oh = 0;
        for (const Option& o : g_options)
            if (o.key == L"resolution")
            {
                const std::wstring size = o.value == L"default" ? DefaultReal(o.key) : o.value;
                if (const auto x = size.find(L'x'); x != std::wstring::npos)
                {
                    ow = _wtoi(size.substr(0, x).c_str());
                    oh = _wtoi(size.substr(x + 1).c_str());
                }
            }
        if (ow <= 0 || oh <= 0)
            return L"";
        static const std::pair<const wchar_t*, double> modes[] = {
            { L"default", 0.5 }, { L"native", 1.0 }, { L"ultra quality", 0.77 }, { L"quality", 2.0 / 3.0 },
            { L"balanced", 0.58 }, { L"performance", 0.5 }, { L"ultra performance", 1.0 / 3.0 },
        };
        double scale = 0, x = 0;
        for (const auto& m : modes)
            if (v == m.first)
                scale = m.second;
        if (scale == 0 && v.size() > 1 && (v.back() == L'p' || v.back() == L'P') && IsNumber(v.substr(0, v.size() - 1), x) && x > 0)
            scale = std::clamp(x / oh, 1.0 / 3.0, 1.0);
        else if (scale == 0 && IsNumber(v, x) && x >= 0.33 && x <= 1.0)
            scale = x;
        if (scale <= 0)
            return L"";
        const auto side = [scale](int out) {
            const int lines = static_cast<int>(std::floor(out * static_cast<double>(static_cast<float>(scale)) / 16.0 + 0.5));
            return std::max(1, std::min(lines, out / 16)) * 16;
        };
        return std::to_wstring(side(ow)) + L"\u00D7" + std::to_wstring(side(oh)) + L" \u2192 " +   // "2560×1440 → 3840×2160"
               std::to_wstring(ow) + L"\u00D7" + std::to_wstring(oh);
    }

    // What "default" means for VIEngine's own options (VIEngine-game settings.rs layer_default), as one of
    // the option's values; "" where VIEngine has no single value (DefaultText says it then).
    const wchar_t* DefaultValue(const std::wstring& k)
    {
        static const std::pair<const wchar_t*, const wchar_t*> m[] = {
            { L"upscaler", L"off" }, { L"upscaler_mode", L"performance" }, { L"upscaler_sharpening", L"off" }, { L"exposure", L"0.0" },
            { L"hdr", L"off" }, { L"hdr_paper_white", L"150" }, { L"hud_placement", L"centered" }, { L"hud_scale", L"100%" },
            { L"reflex", L"on" }, { L"antilag2", L"off" }, { L"frame_generation", L"off" }, { L"texture_detail", L"full" },
            { L"nvapi_cvv", L"off" }, { L"first_person", L"off" }, { L"vignette", L"on" }, { L"film_grain", L"on" },
            { L"lens_flares", L"on" }, { L"weather_fix", L"off" },
            { L"fov_third_on_foot", L"79" }, { L"fov_third_vehicle", L"79" }, { L"fov_first_on_foot", L"79" }, { L"fov_first_vehicle", L"79" },
        };
        for (const auto& p : m)
            if (k == p.first)
                return p.second;
        return L"";
    }
    // What "default" is, as one of the option's values: VIEngine's own default, the screen's size, the value
    // VIEngine read in the game at its last start, or (before the first start) the values it wrote on 2026-12-16 (RTX 5080, no PC profile).
    std::wstring DefaultReal(const std::wstring& key)
    {
        if (key == L"resolution")
            return g_screenSize;
        if (const wchar_t* own = DefaultValue(key); *own)
            return own;
        if (const auto it = g_gameValues.find(key); it != g_gameValues.end())
            return it->second;
        static const std::pair<const wchar_t*, const wchar_t*> known[] = {
            { L"scaling_mode", L"1/1" }, { L"taa", L"2" }, { L"motion_blur", L"on" }, { L"motion_blur_limit", L"16" }, { L"motion_blur_scale", L"1" },
            { L"gamma", L"15" }, { L"sync_interval", L"2" }, { L"desired_fps", L"30" }, { L"directional_shadow_quality", L"high" },
            { L"global_illumination_quality", L"medium" }, { L"graphics_quality_preset", L"0" }, { L"lighting_quality", L"medium" },
            { L"local_shadow_quality", L"high" }, { L"mirror_quality", L"high" }, { L"particle_quality", L"medium" },
            { L"reflection_quality", L"low" }, { L"subsurface_scatter_quality", L"medium" }, { L"tessellation", L"high" },
            { L"texture_quality", L"high" }, { L"volumetrics_quality", L"custom" }, { L"water_quality", L"custom" },
            { L"async_compute_enabled", L"on" }, { L"alpha_transmission", L"high" }, { L"bvh_quality", L"high" }, { L"damage_models_enabled", L"on" },
            { L"decal_quality", L"high" }, { L"decoration_texture_shift", L"0" }, { L"deepsurface_quality", L"high" },
            { L"directional_screen_space_shadow_quality", L"0" }, { L"fur_display_quality", L"medium" }, { L"grass_lod", L"1" },
            { L"hair_gpu_memory_budget", L"high" }, { L"hair_simulation_quality", L"high" }, { L"object_detail_distance", L"1" },
            { L"texture_distance_all", L"1" }, { L"texture_distance_high_mat", L"0.25" }, { L"texture_distance_medium_mat", L"0.5" },
            { L"texture_distance_low_mat", L"1" }, { L"texture_distance_buildings", L"1" }, { L"texture_distance_objects", L"1" },
            { L"texture_distance_hd_models", L"1" }, { L"texture_distance_lone_hd", L"1" }, { L"texture_distance_distant", L"2" },
            { L"texture_distance_far_1", L"4" }, { L"texture_distance_far_2", L"8" }, { L"texture_distance_far_3", L"16" },
            { L"texture_distance_far_4", L"32" }, { L"small_cull_threshold", L"1" }, { L"texture_upgrades_a_frame", L"5" },
            { L"texture_streaming_quality", L"medium" }, { L"lens_flares_screen_res_div_exponent", L"2" }, { L"people_texture_limit", L"ultra" },
            { L"people_props_texture_limit", L"ultra" }, { L"pom_quality", L"medium" }, { L"rt_directional_shadows", L"low" },
            { L"rt_local_shadows", L"low" }, { L"rt_lod_light_shadows", L"off" }, { L"rt_dynamic_shadows", L"on" },
            { L"shadow_alpha_shadow_quality", L"medium" }, { L"shadow_alpha_tinted_shadows", L"on" }, { L"shadow_grass_shadows", L"medium" },
            { L"shadow_long_shadows", L"off" }, { L"shadow_particle_shadows", L"on" }, { L"shadow_soft_shadows", L"high" },
            { L"sharpen_intensity", L"1" }, { L"ssro_sample_count", L"2" }, { L"transfer_queues_enabled", L"on" }, { L"tree_quality", L"medium" },
            { L"tree_tessellation_enabled", L"off" }, { L"imposter_quality", L"medium" }, { L"vehicle_lod_bias", L"0" },
            { L"vehicle_texture_limit", L"ultra" }, { L"vehicle_hd_count", L"2" }, { L"volumetrics_lighting_quality", L"medium" },
            { L"volumetrics_raymarch_resolution_unclamped", L"off" }, { L"water_lighting_quality", L"high" }, { L"water_reflection_res_x", L"512" },
            { L"water_reflection_res_y", L"256" }, { L"water_reflection_ssr", L"on" }, { L"water_simulation_quality", L"high" },
            { L"water_surface_wave_sim_quality", L"high" }, { L"water_tessellation_quality", L"low" }, { L"weapon_texture_limit", L"medium" },
            { L"world_height_shadow_quality", L"0" }, { L"map_msaa", L"off" }, { L"vrs_enabled", L"off" }, { L"timecycle_quality", L"medium" },
            { L"texture_level_bias", L"0" },
        };
        for (const auto& k : known)
            if (key == k.first)
                return k.second;
        return L"";
    }

    // The setting in use when the file says "default" (2026-12-16, user: show it, not "Normal (default)").
    std::wstring DefaultText(const std::wstring& k)
    {
        if (k == L"frame_generator")
            return L"DLSS";
        if (k == L"hdr_peak_nits")
            return T(L"Screen's own", L"Celle de l'écran");
        return L"Auto";   // not read in the game yet (its first start with this version writes it)
    }

    // A runtime override only. The settings file retains the player's manual value.
    bool AutoSharpening()
    {
        bool engine = false, low = false;
        for (const Option& o : g_options)
        {
            if (o.key == L"upscaler") engine = o.value == L"vi-engine";
            if (o.key == L"upscaler_mode") low = o.value == L"540p" || o.value == L"720p";
        }
        return engine && low;
    }

    // Upscaler quality and sharpening do nothing while the upscaler is off: greyed out and not changeable.
    // The frame generator likewise while Frame generation is off (its row then reads "Off").
    bool OptionLocked(const Option& o)
    {
        if (o.key == L"frame_generator")
        {
            for (const Option& u : g_options)
                if (u.key == L"frame_generation")
                    return u.value == L"off" || u.value == L"default";
            return false;
        }
        if (o.key == L"upscaler_sharpening" && AutoSharpening()) return true;
        if (o.key != L"upscaler_mode" && o.key != L"upscaler_sharpening")
            return false;
        for (const Option& u : g_options)
            if (u.key == L"upscaler")
                return u.value == L"off" || u.value == L"default";
        return false;
    }

    // Preset names describe the intended display. Keep the engine values in the INI.
    struct UpscalePreset { const wchar_t* height; const wchar_t* label; };
    constexpr UpscalePreset kUpscalePresets[] = { { L"540p", L"1080p" }, { L"720p", L"2K" }, { L"1080p", L"4K" }, { L"1440p", L"2K → 4K" } };

    bool UsesEngineUpscaler()
    {
        return std::any_of(g_options.begin(), g_options.end(), [](const Option& u) {
            return u.key == L"upscaler" && u.value == L"vi-engine";
        });
    }

    bool Has4KOutput()
    {
        return std::any_of(g_options.begin(), g_options.end(), [](const Option& o) {
            return o.key == L"resolution" && (o.value == L"default" ? DefaultReal(o.key) : o.value) == L"3840x2160";
        });
    }

    // Only an explicit preset selection may change output. Existing 1440p
    // settings at other resolutions remain custom and keep their original size.
    void ApplyPresetOutput(Option& changed)
    {
        if (changed.key == L"resolution")
        {
            changed.previousOutput.clear();
            return;
        }
        if (changed.key != L"upscaler_mode" && changed.key != L"upscaler")
            return;
        for (Option& output : g_options)
            if (output.key == L"resolution")
            {
                if (changed.key == L"upscaler_mode" && UsesEngineUpscaler() && changed.value == L"1440p")
                {
                    if (!Has4KOutput())
                    {
                        output.previousOutput = output.value;
                        output.value = L"3840x2160";
                    }
                }
                else if (!output.previousOutput.empty())
                {
                    if (output.value == L"3840x2160")
                        output.value = output.previousOutput;
                    output.previousOutput.clear();
                }
                return;
            }
    }

    // A fixed render height ("720p"), VI-Engine's quality values.
    bool IsRenderHeight(const std::wstring& v) { return v.size() > 1 && (v.back() == L'p' || v.back() == L'P') && iswdigit(v.front()); }

    // The values offered for `o`: the upscaler's quality follows the upscaler (VI-Engine: the render heights;
    // DLSS and FSR: native to ultra performance).
    std::vector<std::wstring> ShownValues(const Option& o)
    {
        if (o.key != L"upscaler_mode")
            return o.values;
        std::vector<std::wstring> shown;
        if (UsesEngineUpscaler())
        {
            for (const auto& preset : kUpscalePresets)
                shown.emplace_back(preset.height);
            return shown;
        }
        for (const std::wstring& v : o.values)
            if (!IsRenderHeight(v))
                shown.push_back(v);
        return shown.empty() ? o.values : shown;
    }

    // After the upscaler changed: its quality is one the new upscaler offers.
    void FitUpscalerMode()
    {
        for (Option& m : g_options)
            if (m.key == L"upscaler_mode")
            {
                const std::vector<std::wstring> shown = ShownValues(m);
                if (std::find(shown.begin(), shown.end(), m.value) != shown.end())
                    return;
                const wchar_t* want = IsRenderHeight(shown.front()) ? L"720p" : L"performance";
                m.value = std::find(shown.begin(), shown.end(), want) != shown.end() ? want : shown.front();
            }
    }

    std::wstring OptionValueText(const Option& o, const std::wstring& v)
    {
        if (o.key == L"upscaler" && v == L"off")
            return T(L"None (native game)", L"Aucun (jeu natif)");
        if (o.key == L"upscaler" && v == L"vi-engine")
            return T(L"VI-Engine (recommended)", L"VI-Engine (recommandé)");
        if (o.key == L"frame_generator" && v == L"mvfg")   // the engine's own frame generation (2026-12-17, user: MFG for older cards)
            return T(L"VI-Engine (any card, up to 6x)", L"VI-Engine (toutes cartes, jusqu'à 6x)");
        if (o.key == L"frame_generator" && v == L"dlss")   // NVIDIA's multi frame generation (RTX 50, RTX 40 unlocked, RTX 20/30 with the unlocker DLL)
            return T(L"DLSS MFG (NVIDIA, up to 6x)", L"DLSS MFG (NVIDIA, jusqu'à 6x)");
        if (v == L"default")
            if (const std::wstring real = DefaultReal(o.key); !real.empty() && real != v)
                return OptionValueText(o, real);
        if (o.key.rfind(L"fov_", 0) == 0 && v != L"default")
            return ShowValue(v) + L"\u00B0";   // horizontal degrees at 16:9
        if (o.key == L"upscaler_mode")   // "Performance (1280×720)": the size rendered (the output is the Resolution row's)
        {
            if (UsesEngineUpscaler())
                for (const auto& preset : kUpscalePresets)
                    if (v == preset.height && (v != L"1440p" || Has4KOutput()))
                        return preset.label;
            const std::wstring base = ShowValue(v);
            std::wstring size = UpscalerRenderSize(v);
            if (const auto arrow = size.find(L" \u2192"); arrow != std::wstring::npos)
                size.erase(arrow);
            return size.empty() ? base : base + L" (" + size + L")";
        }
        if (v == L"default")
            return DefaultText(o.key);
        const ValueRule* rule = RuleOf(o.key);
        if (!rule)
            return ShowValue(v);
        double x = 0;
        switch (rule->style)
        {
        case ValueStyle::Fraction:   // "2/3": 67 %
        {
            const auto slash = v.find(L'/');
            double a = 0, b = 0;
            if (slash != std::wstring::npos && IsNumber(v.substr(0, slash), a) && IsNumber(v.substr(slash + 1), b) && b > 0)
                return Percent(a / b);
            return ShowValue(v);
        }
        case ValueStyle::Percent:
            if (v == L"off")
                return ShowValue(v);
            return IsNumber(v, x) ? Percent(x) : ShowValue(v);
        case ValueStyle::Scale:
        {
            if (!IsNumber(v, x))
                return ShowValue(v);
            // The other numbers of the list, on the same side of normal, nearer to it: its step.
            int steps = 0;
            for (const std::wstring& other : o.values)
            {
                double y = 0;
                if (!IsNumber(other == L"default" ? DefaultReal(o.key) : other, y))
                    continue;
                if (x > rule->normal && y > rule->normal && y <= x)
                    ++steps;
                if (x < rule->normal && y < rule->normal && y >= x)
                    --steps;
            }
            return LevelWord(steps * rule->better);
        }
        case ValueStyle::Ladder:
        {
            if (!IsNumber(v, x))
                return ShowValue(v);
            std::vector<double> nums;
            for (const std::wstring& other : o.values)
                if (double y = 0; IsNumber(other == L"default" ? DefaultReal(o.key) : other, y))
                    nums.push_back(y);
            std::sort(nums.begin(), nums.end());
            nums.erase(std::unique(nums.begin(), nums.end()), nums.end());
            if (rule->better < 0)
                std::reverse(nums.begin(), nums.end());
            const int n = static_cast<int>(nums.size());
            int at = 0;
            for (int i = 0; i < n; ++i)
                if (nums[i] == x)
                    at = i;
            // The lowest to the highest quality, spread over the words (2: Low High, 3: Low Normal High...).
            static const int ladders[9][8] = {
                { 0 }, { 0 }, { -2, 1 }, { -2, 0, 1 }, { -2, -1, 1, 3 }, { -3, -2, -1, 1, 3 },
                { -3, -2, -1, 1, 2, 3 }, { -4, -3, -2, -1, 1, 2, 3 }, { -4, -3, -2, -1, 1, 2, 3, 4 },
            };
            if (o.key == L"taa" && x == 0)
                return T(L"Off", L"Désactivé");
            if (n < 2 || n > 8)
                return ShowValue(v);
            return LevelWord(ladders[n][at]);
        }
        default:
            return ShowValue(v);
        }
    }

    // --- Saves: CONTINUE when Content\data\7952987A\saves holds anything --------------
    bool HasSave()
    {
        std::error_code ec;
        const fs::path saves = g_content / L"data" / kTitleId / L"saves";
        return fs::is_directory(saves, ec) && !fs::is_empty(saves, ec);
    }

    // --- Starting the game ---------------------------------------------------------
    // Content\bin\VIEngine.exe runs Content\game_scarlett_master.exe:
    //   run "<game>" --execute [--console series-s] --stream-budget N   (the intro video plays)
    // in Content\, with only these VI_* variables: cache and data folders in Content\,
    // the frame rate, the DLSS/FSR folders, DS triggers, automatic prompts, trainer.
    // Output goes to Content\logs\VIEngine.log (VIMP.log for VIMP), written anew.
    // Both modes use VIEngine. VI_MODE selects the multiplayer profile.
    fs::path RunnerPath()
    {
        return BinDir() / L"VIEngine.exe";
    }

    // VIEngine itself (VIEngine.exe or Content\bin\VIEngine.exe), not an older runner.
    bool IsViSp(const fs::path& runner) { return _wcsicmp(runner.filename().c_str(), L"VIEngine.exe") == 0; }

    bool IsRunnerName(const wchar_t* exe) { return _wcsicmp(exe, L"VIEngine.exe") == 0 || _wcsicmp(exe, L"IVGame.exe") == 0; }

    // The game: the runner this launcher started; else (a game already running, started by
    // VIMP or the other launcher) the owner of a visible window whose program is the runner.
    // No list of every process is taken.
    // Launch Server.exe already running (started from its folder or by Host).
    bool ServerRunning()
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return false;
        PROCESSENTRY32W e{ sizeof(e) };
        bool found = false;
        for (BOOL ok = Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e))
            found = _wcsicmp(e.szExeFile, L"Launch Server.exe") == 0;
        CloseHandle(snap);
        return found;
    }

    DWORD FindGamePid()
    {
        if (g_runner && WaitForSingleObject(g_runner, 0) == WAIT_TIMEOUT)
            return GetProcessId(g_runner);
        DWORD found = 0;
        EnumWindows([](HWND h, LPARAM p) -> BOOL
        {
            if (!IsWindowVisible(h))
                return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!proc)
                return TRUE;
            wchar_t path[MAX_PATH] = {};
            DWORD n = MAX_PATH;
            // A runner in Content\bin only (an older VIMP's menus were a VIEngine.exe too, beside Content).
            const bool runner = QueryFullProcessImageNameW(proc, 0, path, &n) && IsRunnerName(fs::path(path).filename().c_str()) &&
                                _wcsicmp(fs::path(path).parent_path().c_str(), BinDir().c_str()) == 0;
            CloseHandle(proc);
            if (runner)
            {
                *reinterpret_cast<DWORD*>(p) = pid;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&found));
        return found;
    }

    HWND GameWindow(DWORD pid)
    {
        struct Find { DWORD pid; HWND hwnd; } f{ pid, nullptr };
        EnumWindows([](HWND h, LPARAM p) -> BOOL
        {
            auto* f = reinterpret_cast<Find*>(p);
            DWORD owner = 0;
            GetWindowThreadProcessId(h, &owner);
            RECT r{};
            if (owner == f->pid && IsWindowVisible(h) && GetWindowRect(h, &r) && r.right - r.left >= 320)
            {
                f->hwnd = h;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&f));
        return f.hwnd;
    }

    fs::path GameTitle(bool prompt = true)
    {
        const auto file = ConfigFile(L"game-dir.txt");
        std::ifstream in(file, std::ios::binary);
        if(!in) in.open(g_content / L"game-dir.txt",std::ios::binary);
        std::string line;
        std::getline(in, line);
        in.close();
        if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
        auto value = Trim(Widen(line));
        if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
            value = value.substr(1, value.size() - 2);
        fs::path title(value);
        constexpr auto name = L"game_scarlett_master.exe";
        if (_wcsicmp(title.filename().c_str(), name)) title /= name;
        std::error_code ec;
        if (title.is_absolute() && fs::is_regular_file(title, ec)) return title;
        if (fs::is_regular_file(g_content / name, ec)) return g_content / name;
        if (!prompt) return {};
        wchar_t selected[MAX_PATH]{};
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = g_main;
        dialog.lpstrTitle = T(L"Locate your game", L"Sélectionnez le fichier exécutable du jeu");
        dialog.lpstrFilter = L"Game\0game_scarlett_master.exe\0";
        dialog.lpstrFile = selected;
        dialog.nMaxFile = MAX_PATH;
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetOpenFileNameW(&dialog)) return {};
        title = selected;
        if (_wcsicmp(title.filename().c_str(), name)) return {};
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        if (!(out << Narrow(title.parent_path().wstring())).flush())
            MessageBoxW(g_main, L"Chemin du jeu non enregistré.", L"VIEngine", MB_ICONWARNING);
        return title;
    }

    // NVIDIA shader heap (the runner's own "nv-profile" command): the driver
    // keeps compiled shaders in 512 MiB by default, too small for this game (Device Lost
    // crashes, 0x887A0005). The fix is a driver profile setting of 2048 MiB for the exe
    // name IVGame.exe: persistent, needs administrator rights once.
    // Before a launch: "IVGame.exe nv-profile" (read-only, hidden) tells the current value;
    // not NVIDIA: nothing; not 2048 MiB: the player is asked, then
    // "IVGame.exe nv-profile --mb 2048" runs with the administrator prompt (UAC).
    std::string RunHidden(const fs::path& exe, const std::wstring& args, DWORD timeoutMs, DWORD& exitCode)
    {
        exitCode = static_cast<DWORD>(-1);
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        HANDLE readPipe = nullptr, writePipe = nullptr;
        if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
            return {};
        SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = writePipe;
        si.hStdError = writePipe;
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
        const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, exe.parent_path().c_str(), &si, &pi);
        CloseHandle(writePipe);
        std::string out;
        if (ok)
        {
            char buffer[1024];
            DWORD read = 0;
            const std::uint64_t until = GetTickCount64() + timeoutMs;
            while (GetTickCount64() < until)
            {
                DWORD avail = 0;
                if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail)
                {
                    if (!ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) || !read)
                        break;
                    out.append(buffer, read);
                }
                else if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0)
                {
                    while (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail && ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) && read)
                        out.append(buffer, read);
                    break;
                }
            }
            GetExitCodeProcess(pi.hProcess, &exitCode);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        CloseHandle(readPipe);
        return out;
    }

    constexpr int HeapTarget(unsigned long long bytes)
    {
        return !bytes ? 0 : bytes < (8ull<<30) ? 1024 : 2048;
    }
    static_assert(HeapTarget(0)==0 && HeapTarget(6ull<<30)==1024 && HeapTarget(8ull<<30)==2048);
    int NvidiaTarget()
    {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 0;
        ComPtr<IDXGIFactory6> modern;
        factory.As(&modern);
        for (UINT i=0;;++i)
        {
            ComPtr<IDXGIAdapter1> adapter;
            auto hr=modern?modern->EnumAdapterByGpuPreference(i,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,IID_PPV_ARGS(&adapter)):factory->EnumAdapters1(i,&adapter);
            if (FAILED(hr)) return 0;
            DXGI_ADAPTER_DESC1 desc{};
            if(SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) && desc.VendorId==0x10de && desc.DedicatedVideoMemory)
                return HeapTarget(desc.DedicatedVideoMemory);
        }
    }

    int NvidiaHeapState(const fs::path& runner,int target)
    {
        DWORD code = 0;
        const std::string out = RunHidden(runner, L"nv-profile", 8000, code);
        if (code != 0)
            return -1;   // no NVIDIA driver (the command fails), or an older runner
        const std::string own = Narrow(runner.filename().wstring()) + ":";
        const auto at = out.find(own);
        if (at == std::string::npos)
            return -1;
        const std::string line = out.substr(at, out.find('\n', at) - at);
        return line.find("shader heap "+std::to_string(target)+" MiB") != std::string::npos ? 1 : 0;
    }

    bool g_nvAskedThisRun = false;

    void EnsureNvidiaHeap(const fs::path& runner)
    {
        if (g_nvAskedThisRun || !IsViSp(runner)) return;
        g_nvAskedThisRun=true;
        const int target=NvidiaTarget();
        if (!target || NvidiaHeapState(runner,target)!=0) return;
        const auto parameters=L"nv-profile --mb "+std::to_wstring(target);
        SHELLEXECUTEINFOW sei{ sizeof(sei) };
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.hwnd = g_main;
        sei.lpVerb = L"runas";
        const std::wstring file = runner.wstring(), dir = runner.parent_path().wstring();
        sei.lpFile = file.c_str();
        sei.lpParameters = parameters.c_str();
        sei.lpDirectory = dir.c_str();
        sei.nShow = SW_HIDE;
        if (ShellExecuteExW(&sei) && sei.hProcess)
        {
            WaitForSingleObject(sei.hProcess, 15000);
            CloseHandle(sei.hProcess);
        }
        g_status = NvidiaHeapState(runner,target)==1 ? L"NVIDIA · "+std::to_wstring(target)+L" MiB"
                                                : T(L"NVIDIA setting not applied (administrator rights refused?).",
                                                    L"Réglage NVIDIA non appliqué (droits administrateur refusés ?).");
    }

    fs::path ExtractMusic();

    // --- Benchmark (Settings) -------------------------------------------------------------
    fs::path BenchDir() { return g_content / L"data" / L"benchmark"; }

    std::wstring BenchNow(bool forFile)
    {
        SYSTEMTIME t{};
        GetLocalTime(&t);
        wchar_t b[64];
        swprintf_s(b, forFile ? L"%04u-%02u-%02u_%02u-%02u-%02u" : L"%04u-%02u-%02u %02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        return b;
    }

    std::wstring CpuName()
    {
        wchar_t name[256]{};
        DWORD size = sizeof(name);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, name, &size) != ERROR_SUCCESS)
            return L"n/a";
        std::wstring s = name;
        while (!s.empty() && s.back() == L' ')
            s.pop_back();
        return s.substr(s.find_first_not_of(L' ') == std::wstring::npos ? 0 : s.find_first_not_of(L' '));
    }

    // Windows' name, version and build, e.g. "Windows 11 Pro 25H2 (build 26200.7462)" (registry;
    // the product name still says 10 on Windows 11, so the build decides).
    std::wstring WindowsVersion()
    {
        const auto get = [](const wchar_t* value) {
            wchar_t text[256]{};
            DWORD size = sizeof(text);
            return RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", value, RRF_RT_REG_SZ, nullptr, text, &size) == ERROR_SUCCESS
                       ? std::wstring(text)
                       : std::wstring();
        };
        std::wstring product = get(L"ProductName"), build = get(L"CurrentBuild"), display = get(L"DisplayVersion");
        DWORD ubr = 0, size = sizeof(ubr);
        RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, nullptr, &ubr, &size);
        if (product.empty())
            product = L"Windows";
        if (_wtoi(build.c_str()) >= 22000)
            if (const auto at = product.find(L"Windows 10"); at != std::wstring::npos)
                product.replace(at, 10, L"Windows 11");
        return product + (display.empty() ? L"" : L" " + display) + L" (build " + build + L"." + std::to_wstring(ubr) + L")";
    }

    // The display adapter with the most memory of its own (the game's), from the registry's
    // display class: its name, memory and driver version (no device created).
    void GpuInfo(std::wstring& name, std::wstring& vram, std::wstring& driver)
    {
        name = vram = driver = L"n/a";
        HKEY cls{};
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}", 0, KEY_READ, &cls) != ERROR_SUCCESS)
            return;
        unsigned long long best = 0;
        wchar_t sub[256];
        for (DWORD i = 0;; ++i)
        {
            DWORD len = 256;
            if (RegEnumKeyExW(cls, i, sub, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
                break;
            unsigned long long mem = 0;
            DWORD size = sizeof(mem);
            if (RegGetValueW(cls, sub, L"HardwareInformation.qwMemorySize", RRF_RT_REG_QWORD, nullptr, &mem, &size) != ERROR_SUCCESS)
            {
                DWORD m32 = 0;
                size = sizeof(m32);
                if (RegGetValueW(cls, sub, L"HardwareInformation.MemorySize", RRF_RT_REG_DWORD | RRF_RT_REG_BINARY, nullptr, &m32, &size) != ERROR_SUCCESS)
                    continue;
                mem = m32;
            }
            if (mem <= best)
                continue;
            wchar_t text[256]{};
            size = sizeof(text);
            if (RegGetValueW(cls, sub, L"DriverDesc", RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS)
                continue;
            best = mem;
            name = text;
            wchar_t ver[128]{};
            size = sizeof(ver);
            driver = RegGetValueW(cls, sub, L"DriverVersion", RRF_RT_REG_SZ, nullptr, ver, &size) == ERROR_SUCCESS ? ver : L"n/a";
        }
        RegCloseKey(cls);
        if (best)
            vram = std::to_wstring((best + (1ull << 29)) >> 30) + L" GB";
    }

    std::wstring OptionShown(const wchar_t* key)
    {
        for (const Option& o : g_options)
            if (o.key == key)
                return OptionValueText(o, o.key == L"upscaler_sharpening" && AutoSharpening() ? L"1" : o.value);
        return L"n/a";
    }

    // visp_bench exports one decimal place. Score in tenths for exact parity with the site.
    int BenchPoints(const std::wstring& average, const std::wstring& low, const std::wstring& resolution)
    {
        auto tenths = [](const std::wstring& value) {
            const auto dot = value.find(L'.');
            if (dot == std::wstring::npos || dot == 0 || dot + 2 != value.size())
                return -1;
            int n = 0;
            for (size_t i = 0; i < value.size(); ++i) {
                if (i == dot) continue;
                if (value[i] < L'0' || value[i] > L'9') return -1;
                n = std::min(600, n * 10 + (value[i] - L'0'));
            }
            return n;
        };
        const int a = tenths(average), b = tenths(low);
        if (a < 0 || b < 0) return -1;
        int width = 0, height = 0;
        wchar_t extra = 0;
        if (swscanf_s(resolution.c_str(), L"%6dx%6d%lc", &width, &height, &extra, 1u) != 2 ||
            width <= 0 || height <= 0) return -1;
        // 80% base + 20% output pixel count relative to UHD. Round only once.
        constexpr long long uhd = 3840LL * 2160;
        const auto pixels = std::min(uhd, 1LL * width * height);
        return static_cast<int>(((7 * a + 3 * b) * (4 * uhd + pixels) * 5 + 3 * uhd / 2) / (3 * uhd));
    }

    wchar_t BenchRank(int points)
    {
        return points >= 45000 ? L'S' : points >= 37500 ? L'A' : points >= 30000 ? L'B'
             : points >= 22500 ? L'C' : points >= 15000 ? L'D' : L'E';
    }

    // The report, formatted as the Discord template, from VIEngine's measured figures.
    std::wstring BenchReport(const std::vector<std::pair<std::wstring, std::wstring>>& r)
    {
        auto get = [&](const wchar_t* k) -> std::wstring
        {
            for (const auto& p : r)
                if (p.first == k)
                    return p.second;
            return L"n/a";
        };
        auto gb = [&](const wchar_t* k) -> std::wstring
        {
            const std::wstring v = get(k);
            if (v == L"n/a")
                return v;
            wchar_t b[32];
            swprintf_s(b, L"%.1f GB", _wtof(v.c_str()) / 1024.0);
            return b;
        };
        MEMORYSTATUSEX m{ sizeof(m) };
        GlobalMemoryStatusEx(&m);
        std::wstring gpu, vram, driver;
        GpuInfo(gpu, vram, driver);
        LoadSettingsIni();
        std::wstring rt;
        for (const wchar_t* k : { L"rt_directional_shadows", L"rt_dynamic_shadows", L"rt_local_shadows", L"rt_lod_light_shadows" })
            if (const std::wstring v = OptionShown(k); v != L"n/a")
                rt += (rt.empty() ? L"" : L", ") + std::wstring(k + 3) + L" " + v;
        std::wstring s;
        s += L"VIEngine BENCHMARK  " + BenchNow(false) + L"  (VI " + std::wstring(VI_BUILD_NAME_W) + L")\r\n\r\n";
        s += L"PC SPECIFICATIONS\r\n";
        s += L"CPU: " + CpuName() + L"\r\n";
        s += L"GPU: " + gpu + L" (driver " + driver + L")\r\n";
        s += L"VRAM: " + vram + L"\r\n";
        s += L"RAM: " + std::to_wstring((m.ullTotalPhys + (1ull << 29)) >> 30) + L" GB\r\n";
        s += L"OS: " + WindowsVersion() + L"\r\n\r\n";
        s += L"TEST SETTINGS\r\n";
        s += L"Resolution: " + OptionShown(L"resolution") + L" (window " + get(L"resolution") + L", " +
             (g_display == 1 ? L"windowed" : g_display == 2 ? L"borderless" : L"full screen") + L")\r\n";
        s += L"Graphics Preset: " + OptionShown(L"graphics_quality_preset") + L" (" + (g_seriesS ? L"Performance" : L"Quality") + L" mode, " + g_rate + L" FPS cap)\r\n";
        s += L"DLSS / FSR / XeSS: " + OptionShown(L"upscaler") + L" " + OptionShown(L"upscaler_mode") + L"\r\n";
        s += L"Frame Generation: " + OptionShown(L"frame_generation") + L" (" + OptionShown(L"frame_generator") + L")\r\n";
        s += L"Ray Tracing: " + (rt.empty() ? std::wstring(L"n/a") : rt) + L"\r\n\r\n";
        s += L"RESULTS (" + get(L"duration_s") + L" s of play, " + get(L"frames") + L" frames)\r\n";
        const int points = BenchPoints(get(L"avg_fps"), get(L"low1_fps"), get(L"resolution"));
        if (points >= 0) {
            s += T(L"VI-Engine Score", L"Score VI-Engine");
            s += L": " + std::to_wstring(points) + L" / 50000  |  ";
            s += T(L"Rank", L"Rang");
            s += L": ";
            s += BenchRank(points);
            s += L"\r\n";
        }
        s += L"Average FPS: " + get(L"avg_fps") + L"\r\n";
        s += L"Minimum FPS: " + get(L"min_fps") + L"\r\n";
        s += L"Maximum FPS: " + get(L"max_fps") + L"\r\n";
        s += L"1% low: " + get(L"low1_fps") + L" FPS / 0.1% low: " + get(L"low01_fps") + L" FPS\r\n";
        s += L"Frame time: " + get(L"avg_ms") + L" ms average, " + get(L"p99_ms") + L" ms 99th percentile, " + get(L"max_ms") + L" ms longest\r\n";
        s += L"Stutters: " + get(L"stutters") + L"\r\n";
        s += L"GPU Usage: " + get(L"gpu_avg") + L"% average, " + get(L"gpu_peak") + L"% peak\r\n";
        s += L"VRAM Usage: " + gb(L"vram_avg_mb") + L" average, " + gb(L"vram_peak_mb") + L" peak (of " + gb(L"vram_total_mb") + L")\r\n";
        s += L"CPU Usage: " + get(L"cpu_avg") + L"% average, " + get(L"cpu_peak") + L"% peak\r\n";
        s += L"RAM Usage: " + gb(L"ram_avg_mb") + L" average, " + gb(L"ram_peak_mb") + L" peak (of " + gb(L"ram_total_mb") + L")\r\n";
        return s;
    }

    void CopyText(HWND hwnd, const std::wstring& text)
    {
        if (!OpenClipboard(hwnd))
            return;
        EmptyClipboard();
        const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes))
        {
            memcpy(GlobalLock(h), text.c_str(), bytes);
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h))
                GlobalFree(h);
        }
        CloseClipboard();
    }

    // After the game: the report written beside VIEngine's figures and shown, with
    // "Copy for Discord" (Yes) and "Open folder" (No).
    // The benchmark's results, read from its files once the game has closed: g_benchReport, and the
    // report saved as text beside them. Shown on the results screen (Screen::Bench).
    void BuildBenchResults()
    {
        const std::wstring name = g_benchName;
        g_benchName.clear();
        const fs::path dir = BenchDir();
        std::ifstream in(dir / (name + L".results"));
        std::vector<std::pair<std::wstring, std::wstring>> r;
        for (std::string line; std::getline(in, line);)
            if (const auto eq = line.find('='); eq != std::string::npos)
                r.emplace_back(Widen(line.substr(0, eq)), Widen(line.substr(eq + 1)));
        g_benchOk = !r.empty();
        if (!g_benchOk)
        {
            g_benchReport = T(L"The benchmark did not finish: the game was closed before the end of the measure, so there are no results.",
                              L"Le benchmark n'est pas allé au bout : le jeu a été fermé avant la fin de la mesure, il n'y a donc pas de résultats.");
            return;
        }
        g_benchReport = BenchReport(r);
        g_benchScroll = 0;
        std::ofstream out(dir / (name + L".txt"), std::ios::binary | std::ios::trunc);
        const std::string utf8 = Narrow(g_benchReport);
        out.write("\xEF\xBB\xBF", 3);
        out.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    }

    void MuteUntilInWorld(DWORD pid);
    void UnmuteLeft(DWORD pid);
    // The legacy runners do not acquire the Rust runtime's instance guard.
    // Pass a handle to the child so the lock survives launcher shutdown.
    struct LegacyGameGuard
    {
        HANDLE handle = nullptr;
        bool acquire()
        {
            SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
            handle = CreateMutexW(&sa, FALSE, L"Local\\VIEngine.Game");
            return handle && GetLastError() != ERROR_ALREADY_EXISTS;
        }
        ~LegacyGameGuard() { if (handle) CloseHandle(handle); }
    };
    bool g_shadersReady = false;
    bool g_shaderMusic = false;
    fs::path ShaderReceipt() { return g_content / L"cache" / L"pipelines" / L"vimp-prepared-v1.txt"; }
    // Only consult this installation and the user's selected game. The GPU
    // reader merges descriptors and shader records, never foreign driver blobs.
    fs::path PipelineReference(const fs::path& runner, const fs::path& title, const fs::path& current)
    {
        std::error_code ec;
        const auto game = title.parent_path();
        for (const auto& dir : {runner.parent_path() / L"pipeline-catalog",
                                game / L"cache" / L"pipelines",
                                game / L"pipeline-catalog"})
        {
            if (!dir.is_absolute() || fs::equivalent(dir, current, ec)) continue;
            bool complete = true;
            for (const auto* name : {L"created-pipelines.bin", L"created-shaders.bin"})
            {
                const auto file = dir / name;
                if (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) <= 8 || ec)
                    complete = false;
            }
            if (complete) return dir;
        }
        return {};
    }
    fs::path ShaderIndex()
    {
        return g_content / L"cache" / L"shaders" / L"extra-shaders-v2.txt";
    }

    bool ShaderEntriesPresent()
    {
        const auto indexFile = ShaderIndex();
        const auto root = indexFile.parent_path();
        std::error_code ec;
        const auto bytes = fs::file_size(indexFile, ec);
        if (ec || bytes <= 129 || bytes > 8 * 1024 * 1024) return false;
        std::ifstream input(indexFile, std::ios::binary);
        std::string entry;
        if (!std::getline(input, entry) || entry.size() != 129 || entry[64] != ' ') return false;
        std::set<std::string> seen;
        while (std::getline(input, entry))
        {
            if (input.eof() || entry.size() < 66 || entry[64] != ' ') return false;
            const auto key = entry.substr(0, 64);
            if (key.find_first_not_of("0123456789abcdef") != std::string::npos || !seen.insert(key).second) return false;
            std::uintmax_t size = 0;
            const char* end = entry.data() + entry.size();
            const auto parsed = std::from_chars(entry.data() + 65, end, size);
            if (parsed.ec != std::errc{} || parsed.ptr != end || size == 0) return false;
            if (fs::file_size(root / key.substr(0, 2) / key.substr(2), ec) != size || ec) return false;
        }
        return input.eof() && !input.bad() && !seen.empty();
    }

    std::string ShaderReferenceStamp()
    {
        const auto ref = PipelineReference(RunnerPath(), GameTitle(false), ShaderReceipt().parent_path());
        std::string stamp = g_seriesS ? "world-recipes-v6-s" : "world-recipes-v6-x";
        for (const fs::path& file : {fs::path(RunnerPath()), GameTitle(false).parent_path() / L"shaders.rpf", ShaderIndex()})
        {
            std::error_code ec;
            const auto time = fs::last_write_time(file, ec);
            if (ec) return {};
            stamp += "-" + std::to_string(time.time_since_epoch().count());
            const auto bytes = fs::file_size(file, ec);
            if (ec) return {};
            stamp += "-" + std::to_string(bytes);
        }
        if (ref.empty()) return stamp;
        for (const auto* name : {L"created-pipelines.bin", L"created-shaders.bin", L"quad-pipelines.txt"})
        {
            std::error_code ec;
            const auto bytes = fs::file_size(ref / name, ec);
            stamp += "-" + std::to_string(ec ? 0 : bytes);
        }
        return stamp;
    }
    bool HasPreparedShaders()
    {
        std::ifstream input(ShaderReceipt());
        std::string receipt;
        std::error_code ec;
        const auto catalog = ShaderReceipt().parent_path() / L"created-pipelines.bin";
        return std::getline(input,receipt) && !receipt.empty() && receipt == ShaderReferenceStamp()
            && fs::file_size(catalog,ec)>8 && !ec
            && fs::file_size(catalog.parent_path() / L"created-shaders.bin",ec)>8 && !ec && ShaderEntriesPresent();
    }
    std::wstring PreparationError()
    {
        return T(L"Shader preparation did not finish. Check the game files and pipeline catalog.",
                 L"Préparation inachevée. Vérifiez les fichiers du jeu et le catalogue des pipelines.");
    }
    // The shader preparation runs the game on a throwaway profile (cache\shader-bootstrap), so it never reads
    // or writes the player's saves and settings. Nothing in it is of use once it has ended.
    void RemovePreparationProfile()
    {
        std::error_code ec;
        fs::remove_all(g_content / L"cache" / L"shader-bootstrap", ec);
    }
    // VIMP's save of the session that ended (Launch makes a fresh one each time). The story's is saves\.
    void RemoveMpSaves()
    {
        std::error_code ec;
        fs::remove_all(g_content / L"data" / kTitleId / L"saves-mp", ec);
    }
    // At start: what earlier versions left in Content\cache. cache\vi-mp is now cache\VIMP, and the logs the
    // preparation wrote in cache\logs go with the others. Not while a game runs.
    void TidyCache()
    {
        if (FindGamePid())
            return;
        std::error_code ec;
        const fs::path cache = g_content / L"cache", logs = cache / L"logs";
        if (fs::is_directory(cache / L"vi-mp", ec) && !fs::exists(cache / L"VIMP", ec))
            fs::rename(cache / L"vi-mp", cache / L"VIMP", ec);
        if ((g_logs || g_debug) && fs::is_directory(logs, ec))
        {
            std::vector<fs::path> files;
            for (fs::directory_iterator it(logs, ec), end; !ec && it != end; it.increment(ec))
                files.push_back(it->path());
            fs::create_directories(g_content / L"logs", ec);
            for (const fs::path& f : files)
                if (const fs::path to = g_content / L"logs" / (L"preparation-" + f.filename().wstring()); !fs::exists(to, ec))
                    fs::rename(f, to, ec);
            fs::remove(logs, ec);   // only once empty
        }
        RemovePreparationProfile();
        RemoveMpSaves();   // the launcher was closed before the game
        // VIMP's save is built into this program: its older copy in Content\App\mp goes.
        if (FindResourceW(nullptr, MAKEINTRESOURCEW(24), RT_RCDATA))
        {
            fs::remove_all(BinDir() / L"mp" / L"saves-default", ec);
            fs::remove(BinDir() / L"mp", ec);   // only once empty
        }
    }
    bool FinishPreparation()
    {
        DWORD code = 0;
        const bool ok = GetExitCodeProcess(g_runner,&code) && code == 0x564B;
        CloseHandle(g_runner);
        g_runner = nullptr;
        RemovePreparationProfile();
        std::ofstream receipt(ShaderReceipt(), std::ios::trunc);
        if (!ok || !receipt) return false;
        const auto stamp = ShaderReferenceStamp();
        if (stamp.empty()) return false;
        receipt << stamp << '\n';
        receipt.close();
        return receipt.good() && HasPreparedShaders();
    }
    bool Launch(bool prepare = false)
    {
        if (IsMp() && !prepare && !g_shadersReady) return false;
        LegacyGameGuard instance;
        if (FindGamePid() || !instance.acquire())
        {
            g_status = T(L"The game is already running.", L"Le jeu est déjà lancé.");
            return false;
        }
        const auto title = GameTitle();
        if (title.empty()) return false;
        WriteOptions();
        const fs::path content = g_content, bin = BinDir();
        const fs::path runner = RunnerPath();
        if (!fs::exists(runner) || !fs::exists(title))
        {
            g_status = fs::exists(runner) ? T(L"Game not found: put VI Launcher in the folder that holds Content with your game files.",
                                              L"Jeu introuvable : place VI Launcher dans le dossier qui contient Content avec les fichiers du jeu.")
                                          : T(L"Content\\App\\VIEngine.exe not found: install VI Launcher again.",
                                              L"Content\\App\\VIEngine.exe introuvable : réinstalle VI Launcher.");
            return false;
        }
        // VIMP never touches the story: the game reads and writes saves-mp (VIEngine, VI_MODE=mp), a fresh copy
        // of VIMP's generic save made here at each start.
        const auto dataRoot = prepare ? content / L"cache" / L"shader-bootstrap" : content / L"data";
        if (IsMp() && !prepare)
        {
            std::error_code se;
            const fs::path dataDir = dataRoot / kTitleId;
            const fs::path mpSaves = dataDir / L"saves-mp";
            // VIMP always starts from its own generic save, built into this program (RCDATA 24, a zip): the same
            // world for every player, and the player's story save never read or written. Put in place here at each
            // start, deleted when the game ends (RemoveMpSaves): no copy of it stays on the disk.
            fs::remove_all(mpSaves, se);
            fs::create_directories(mpSaves, se);
            SetFileAttributesW(mpSaves.c_str(), FILE_ATTRIBUTE_HIDDEN);
            if (HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(24), RT_RCDATA))
                if (HGLOBAL data = LoadResource(nullptr, res))
                {
                    // In VIMP's own cache (not the shared temp folder), extracted by Windows' own tar.exe
                    // by its full path (security review, finding 15).
                    const fs::path zipDir = g_content / L"cache" / L"VIMP";
                    fs::create_directories(zipDir, se);
                    const fs::path zip = zipDir / L"vimp-save.zip";
                    {
                        std::ofstream out(zip, std::ios::binary | std::ios::trunc);
                        out.write(static_cast<const char*>(LockResource(data)), SizeofResource(nullptr, res));
                    }
                    wchar_t system[MAX_PATH] = L"";
                    GetSystemDirectoryW(system, MAX_PATH);
                    const std::wstring tar = std::wstring(system) + L"\\tar.exe";
                    std::wstring cmd = L"\"" + tar + L"\" -xf \"" + zip.wstring() + L"\" -C \"" + mpSaves.wstring() + L"\"";
                    STARTUPINFOW si{ sizeof(si) };
                    PROCESS_INFORMATION pi{};
                    DWORD code = 1;
                    if (CreateProcessW(tar.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, system, &si, &pi))
                    {
                        if (WaitForSingleObject(pi.hProcess, 20000) == WAIT_OBJECT_0)
                            GetExitCodeProcess(pi.hProcess, &code);
                        CloseHandle(pi.hThread);
                        CloseHandle(pi.hProcess);
                    }
                    fs::remove(zip, se);
                    if (code != 0)
                        RemoveMpSaves();   // half a save is worse than none
                }
            if (!fs::is_directory(mpSaves, se) || fs::is_empty(mpSaves, se))
            {
                g_status = T(L"VIMP's save could not be prepared: install VIEngine again.",
                             L"La sauvegarde de VIMP n'a pas pu être préparée : réinstallez VIEngine.");
                MessageBoxW(nullptr, g_status.c_str(), L"VIEngine", MB_OK | MB_ICONINFORMATION);
                return false;
            }
        }
        EnsureNvidiaHeap(runner);   // NVIDIA: the shader heap at 2048 MiB (asks once if needed)
        std::error_code ec;
        fs::create_directories(content / L"cache", ec);
        fs::create_directories(content / L"data", ec);
        if (g_logs || g_debug) fs::create_directories(content / L"logs", ec);

        std::vector<std::wstring> vars;
        if (wchar_t* env = GetEnvironmentStringsW())
        {
            for (const wchar_t* v = env; *v; v += wcslen(v) + 1)
                if (_wcsnicmp(v, L"VI_", 3) != 0)
                    vars.emplace_back(v);
            FreeEnvironmentStringsW(env);
        }
        // VIEngine reads VI_<NAME> (its own names).
        const std::wstring P = L"VI_";
        // NATIVE-STUDY-ON.bat (setx VI_NATIVE_STUDY 1): the engine's native study is passed on, the only VI_ variable kept.
        if (wchar_t study[4]{}; GetEnvironmentVariableW(L"VI_NATIVE_STUDY", study, 4) == 1 && study[0] == L'1')
            vars.push_back(P + L"NATIVE_STUDY=1");
        // HIDE-MOVIES.bat (setx VI_HIDE_MOVIES "name,..."): more of the game's screens to take off with game_hud = off.
        if (wchar_t movies[512]{}; GetEnvironmentVariableW(L"VI_HIDE_MOVIES", movies, 512) - 1u < 511u)
            vars.push_back(P + L"HIDE_MOVIES=" + movies);
        vars.push_back(P + L"CACHE_DIR=" + (content / L"cache").wstring());
        vars.push_back(P + L"SHADER_ARCHIVE=" + (title.parent_path() / L"shaders.rpf").wstring());
        // AMD's Windows driver drops the card seconds into the world (0x887A0006) without these two. Said from here: the
        // translator's own files are its shader cache's key, so a change there remakes every player's shaders.
        if (TheCard().vendor == 0x1002)
        {
            vars.push_back(P + L"NO_LIVE_QUADS=1");
            vars.push_back(P + L"HEAP_FIRST_LANE=1");
        }
        const auto reference = PipelineReference(runner, title, content / L"cache" / L"pipelines");
        if (!reference.empty())
            vars.push_back(P + L"PIPELINE_REFERENCE=" + reference.wstring());
        if (g_logs || g_debug)
            LayerLog(reference.empty() ? L"Pipeline reference unavailable. Using session cache and live game creation."
                                       : L"Pipeline reference (read only): " + reference.wstring());
        fs::create_directories(dataRoot, ec);
        if (ec) return false;
        if (prepare)
            SetFileAttributesW(dataRoot.c_str(), FILE_ATTRIBUTE_HIDDEN);   // the game writes there; deleted at the end
        vars.push_back(P + L"DATA_DIR=" + dataRoot.wstring());
        vars.push_back(P + L"FRAME_RATE=" + g_rate);
        vars.push_back(P + L"DLSS_PATH=" + (bin / L"dlss").wstring());
        vars.push_back(P + L"FSR_PATH=" + (bin / L"fsr").wstring());
        vars.push_back(P + L"DS_TRIGGERS=1");
        // Controls (Settings): the runner's own switch; "pad" never captures the mouse.
        vars.push_back(P + L"CONTROLS=" + (g_controls == 1 ? L"pad" : g_controls == 2 ? L"mnk" : L"auto"));
        vars.push_back(P + L"PROMPTS=" + (g_controls == 2 ? L"keys" : L"auto"));
        vars.push_back(P + ((IsMp() || prepare) ? L"TRAINER=0" : L"TRAINER=1"));
        // Display mode (Settings): windowed, borderless, or full screen (a borderless window over the monitor).
        vars.push_back(P + L"DISPLAY_MODE=" + (g_display == 1 ? L"windowed" : g_display == 2 ? L"borderless" : L"fullscreen"));
        // The shader preparation process has a separate settings directory.
        if (!g_iniDirty)
            LoadSettingsIni();   // Read launcher settings even if Settings was never opened
        // Persist the bundled first-run preset even when Settings was never opened.
        std::error_code settingsError;
        if (!fs::exists(SettingsFile(), settingsError) && !settingsError && !g_iniLines.empty())
            SaveSettingsIni();
        if (AutoSharpening())
            vars.push_back(P + L"SHARPENING=1");
        for (const Option& option : g_options)
            if (option.key == L"resolution" && !option.value.empty())
            {
                // Left at default: the screen's size, given to the game too.
                const std::wstring size = option.value == L"default" ? DefaultReal(option.key) : option.value;
                if (!size.empty())
                    vars.push_back(L"VI_LOADING_SIZE=" + size);
                if (!size.empty() && option.value == L"default")
                    vars.push_back(P + L"RESOLUTION=" + size);
            }
        // Texture streaming fixes (Settings > Advanced): on is the runner's default, only an off one is passed.
        for (std::size_t f = 0; f < kEngineFixCount; ++f)
            if (!g_engineOn[f])
                vars.push_back(P + kEngineFixes[f].env + L"=0");
        // VIEngine: started from VIMP (window title and icon).
        if (IsMp() || prepare)
        {
            if (!prepare) vars.push_back(L"VI_MODE=mp");
            if (prepare)
            {
                vars.push_back(L"VI_PRELOAD=1");
                vars.push_back(L"VI_VIMP_PREPARE=1");
            }
            vars.push_back(L"VI_SKIP_INTRO=1");   // VIMP: no intro movie
        }
        // VIMP in a server's lobby: VIEngine joins the same server as the game (walking sync).
        if (IsMp() && !prepare && !g_mpSession.empty() && !g_mpServer.empty())
        {
            vars.push_back(L"VI_MP_SERVER=" + g_mpServer);
            StatJoin(g_mpServer);   // achievements: a server joined
            vars.push_back(L"VI_MP_SESSION=" + g_mpSession);
            vars.push_back(L"VI_MP_SERVERKEY=" + g_mpServerKeyW);
            vars.push_back(L"VI_MP_FILES=" + FilesDir().wstring());   // the resources' downloaded files (LoadResourceFile)   // the game's connection must reach the same server (finding 1)
            vars.push_back(L"VI_MP_NAME=" + g_playerName);
            vars.push_back(L"VI_MP_FRIENDS=" + LiveFriendsFile().wstring());                 // the pause menu's friends
            vars.push_back(L"VI_MP_KEYS=" + ConfigFile(L"server-keys.txt").wstring());      // the keys chosen for servers' resources
            if (const unsigned maker = TheCard().vendor)                                    // what the pause menu's graphics offer
                vars.push_back(maker == 0x10de ? L"VI_CARD_MAKER=nvidia" : maker == 0x1002 ? L"VI_CARD_MAKER=amd" : L"VI_CARD_MAKER=other");
            if (g_netDebug)
                vars.push_back(L"VI_NET_DEBUG=1");
            vars.push_back(L"VI_VOICE_KEY=" + std::to_wstring(g_voiceKey));
            vars.push_back(L"VI_VOICE_MIC=" + g_voiceMic);
            vars.push_back(L"VI_VOICE_OUT=" + g_voiceOut);
            vars.push_back(L"VI_VOICE_MIC_VOLUME=" + std::to_wstring(g_micVolume));
            vars.push_back(L"VI_VOICE_VOLUME=" + std::to_wstring(g_voiceVolume));
            // The server's loading screen, drawn by VIEngine while the game loads.
            vars.push_back(L"VI_LOADING_TITLE=" + g_lobbyName);
            if (!g_srvLoading.text.empty())
                vars.push_back(L"VI_LOADING_TEXT=" + g_srvLoading.text);
            if (!g_srvLoading.discord.empty())
                vars.push_back(L"VI_LOADING_DISCORD=" + g_srvLoading.discord);
            std::error_code noFile;
            if (!g_srvLoading.image.empty() && fs::exists(ServerFile(g_srvLoading.image, L".bmp"), noFile))
                vars.push_back(L"VI_LOADING_IMAGE=" + ServerFile(g_srvLoading.image, L".bmp").wstring());
        }
        if (!IsMp())
            vars.push_back(std::wstring(L"VI_DISCORD=") + (g_discord ? L"1" : L"0"));
        // Show FPS (Settings): the runner's small performance line (rate, frame time, 1 % low), top right.
        if (g_benchName.size())
        {
            // Benchmark (Settings): VIEngine records the play for g_benchMinutes, writes its figures
            // into Content\data\benchmark and closes the game; the performance panel shows meanwhile.
            vars.push_back(L"VI_BENCHMARK=" + std::to_wstring(g_benchMinutes * 60));
            vars.push_back(L"VI_BENCHMARK_OUT=" + BenchDir().wstring());
            vars.push_back(L"VI_BENCHMARK_NAME=" + g_benchName);
            vars.push_back(P + L"PERF_OVERLAY=medium");
            vars.push_back(P + L"PANEL_CORNER=top-right");
        }
        else if (g_debug)
        {
            // Debug mode: the full performance panel from the start.
            vars.push_back(P + L"PERF_OVERLAY=medium");
            vars.push_back(P + L"PANEL_CORNER=top-right");
        }
        else if (g_fps)
        {
            vars.push_back(P + L"PERF_OVERLAY=mini");
            vars.push_back(P + L"PANEL_CORNER=top-right");
        }
        else
            vars.push_back(P + L"PERF_OVERLAY=off");
        // Mods off (solo; VIMP never loads them).
        if (!g_mods || IsMp() || prepare)
            vars.push_back(P + L"NO_MODS=1");
        // Explicitly disable the engine file sink as well as output to stderr.
        if (!g_logs && !g_debug)
            vars.push_back(P + L"LOG=off");
        // Debug mode: the engine paints its log panel itself, in the game's frames (VIEngine).
        if (g_debug)
            vars.push_back(L"VI_DEBUG_PANEL=1");
        // The loading screen's language (VIEngine).
        vars.push_back(std::wstring(L"VI_LANG=") + LangCode());
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        HANDLE log = (g_logs || g_debug) ? CreateFileW((content / L"logs" / RunLogName()).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)
                            : CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        if ((g_logs || g_debug) && log != INVALID_HANDLE_VALUE)
            vars.push_back(L"VI_LOG_REDIRECTED=1");
        std::sort(vars.begin(), vars.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
        std::wstring block;
        for (const std::wstring& v : vars)
        {
            block += v;
            block += L'\0';
        }
        block += L'\0';

        std::wstring cmd = L"\"" + runner.wstring() + L"\" run \"" + title.wstring() + L"\" --execute";
        if (IsMp() && !prepare)
            MenuMusicStop();   // the server takes over after the browser
        if (IsMp())
            LayerLog(L"launch " + runner.filename().wstring() + L", server " + (g_mpServer.empty() ? L"-" : g_mpServer) + L", session " + (g_mpSession.empty() ? L"no" : L"yes"));
        if (g_seriesS)
            cmd += L" --console series-s";
        cmd += L" --stream-budget " + Budget();
        // No -skipToIIS: the intro video plays (VIEngine shows it after its loading screen).

        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_SHOWNORMAL;
        si.hStdOutput = log;
        si.hStdError = log;
        PROCESS_INFORMATION pi{};
        BOOL ok = FALSE;
        if (!IsMp() && !prepare)
            ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, block.data(),
                                       content.c_str(), &si, &pi);
        else
        {
            // Apply before loading user DLLs. Do not prohibit executable memory (JIT) or vendor DLLs.
            STARTUPINFOEXW extended{};
            extended.StartupInfo = si;
            extended.StartupInfo.cb = sizeof(extended);
            SIZE_T bytes = 0;
            InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
            std::vector<unsigned char> storage(bytes);
            extended.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
            if (bytes && InitializeProcThreadAttributeList(extended.lpAttributeList, 1, 0, &bytes))
            {
                DWORD64 policy = PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
                                 PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
                                 PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON |
                                 PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON;
                if (UpdateProcThreadAttribute(extended.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
                                              &policy, sizeof(policy), nullptr, nullptr))
                    ok = CreateProcessW(runner.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                                        block.data(), content.c_str(), &extended.StartupInfo, &pi);
                const DWORD error = GetLastError();
                DeleteProcThreadAttributeList(extended.lpAttributeList);
                SetLastError(error);
            }
        }
        const DWORD launchError = ok ? ERROR_SUCCESS : GetLastError();
        if (log != INVALID_HANDLE_VALUE)
            CloseHandle(log);
        if (!ok)
        {
            g_status = T(L"Could not start the game (error ", L"Impossible de lancer le jeu (erreur ") + std::to_wstring(launchError) + L").";
            return false;
        }
        AllowSetForegroundWindow(pi.dwProcessId);
        CloseHandle(pi.hThread);
        g_runner = pi.hProcess;
        if (IsMp() && !prepare)
            MuteUntilInWorld(pi.dwProcessId);
        else if (!prepare)
            UnmuteLeft(pi.dwProcessId);
        return true;
    }

    // VIMP: the game's own sounds (its loading screen's music) are muted while the server's loading
    // screen covers it; on again once the player is in the world (VIEngine sets "Local\VIMP.InWorld"),
    // or after 5 minutes at most. A thread of its own, through Windows' audio sessions of the game.
    // Windows remembers a muted program: the file says that this launcher did it, so that the next start
    // gives the sound back when the game ended first. Returns how many sessions were reached.
    fs::path MuteMark() { return g_content / L"cache" / L"game-muted"; }
    int SetGameMute(DWORD pid, bool mute)
    {
        int reached = 0;
        ComPtr<IMMDeviceEnumerator> devices;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) ||
            FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(manager.GetAddressOf()))) ||
            FAILED(manager->GetSessionEnumerator(&sessions)))
            return 0;
        int count = 0;
        sessions->GetCount(&count);
        for (int i = 0; i < count; ++i)
        {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> control2;
            ComPtr<ISimpleAudioVolume> volume;
            DWORD owner = 0;
            if (FAILED(sessions->GetSession(i, &control)) || FAILED(control.As(&control2)) || FAILED(control2->GetProcessId(&owner)) || owner != pid)
                continue;
            if (SUCCEEDED(control.As(&volume)))
                if (SUCCEEDED(volume->SetMute(mute ? TRUE : FALSE, nullptr)))
                    ++reached;
        }
        return reached;
    }
    // Gives back the sound an earlier game left muted: its session appears with its first sound.
    void UnmuteLeft(DWORD pid)
    {
        std::error_code ec;
        if (!fs::exists(MuteMark(), ec))
            return;
        if (HANDLE t = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            const DWORD pid = static_cast<DWORD>(reinterpret_cast<UINT_PTR>(p));
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            HANDLE game = OpenProcess(SYNCHRONIZE, FALSE, pid);
            const ULONGLONG until = GetTickCount64() + 5 * 60 * 1000;
            while (GetTickCount64() < until && !(game && WaitForSingleObject(game, 0) == WAIT_OBJECT_0))
            {
                if (SetGameMute(pid, false) > 0)
                {
                    std::error_code gone;
                    fs::remove(MuteMark(), gone);
                    break;
                }
                Sleep(500);
            }
            if (game)
                CloseHandle(game);
            CoUninitialize();
            return 0;
        }, reinterpret_cast<LPVOID>(static_cast<UINT_PTR>(pid)), 0, nullptr))
            CloseHandle(t);
    }
    void MuteUntilInWorld(DWORD pid)
    {
        if (HANDLE t = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            const DWORD pid = static_cast<DWORD>(reinterpret_cast<UINT_PTR>(p));
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            HANDLE game = OpenProcess(SYNCHRONIZE, FALSE, pid);
            const ULONGLONG until = GetTickCount64() + 5 * 60 * 1000;
            bool marked = false;
            for (;;)
            {
                HANDLE world = OpenEventW(SYNCHRONIZE, FALSE, L"Local\\VIMP.InWorld");
                const bool in = world && WaitForSingleObject(world, 0) == WAIT_OBJECT_0;
                if (world)
                    CloseHandle(world);
                if (in || GetTickCount64() > until || (game && WaitForSingleObject(game, 0) == WAIT_OBJECT_0))
                    break;
                if (SetGameMute(pid, true) > 0 && !marked)   // its sessions appear as it starts its sounds
                {
                    std::ofstream(MuteMark(), std::ios::binary) << '1';
                    marked = true;
                }
                Sleep(200);
            }
            Sleep(800);   // the cover fades first
            if (SetGameMute(pid, false) > 0)
            {
                std::error_code gone;
                fs::remove(MuteMark(), gone);
            }
            if (game)
                CloseHandle(game);
            CoUninitialize();
            return 0;
        }, reinterpret_cast<LPVOID>(static_cast<UINT_PTR>(pid)), 0, nullptr))
            CloseHandle(t);
    }

    // --- Cover while the pipelines load, then "Play" ---------------------------------
    struct Splash
    {
        HWND hwnd = nullptr;
        HANDLE game = nullptr;
        DWORD gamePid = 0;
        double angle = 0.0;
        std::uint64_t lastCompileLine = 0, start = 0;
        std::uintmax_t logRead = 0;
        int alpha = 255;
        bool fading = false, ready = false, preview = false;
        bool cacheStarted = false, cacheDone = false;
        bool padWasDown = true, crossDown = false;
        bool titled = false;
        double progress = -1.0;        // real share of pipelines made (IVGame's log), never goes back; < 0 unknown
        double shownProgress = 0.0;    // what the bar shows, easing toward progress
    } g_splash;

    void ReadPlayLog()
    {
        if (!g_logs && !g_debug) return;
        const fs::path path = g_content / L"logs" / RunLogName();
        std::error_code ec;
        const std::uintmax_t size = fs::file_size(path, ec);
        if (ec || size <= g_splash.logRead)
        {
            if (!ec && size < g_splash.logRead)
                g_splash.logRead = 0;
            return;
        }
        std::ifstream in(path, std::ios::binary);
        in.seekg(static_cast<std::streamoff>(g_splash.logRead));
        std::string line;
        while (std::getline(in, line))
        {
            std::string lower = line;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.find("pipelines:") != std::string::npos && lower.find("are queued") != std::string::npos)
                g_splash.cacheStarted = true;
            if (lower.find("every queued one is made") != std::string::npos)
            {
                g_splash.cacheDone = true;
                g_splash.progress = 1.0;
            }
            // IVGame: "ivgame progress: pipelines <made> / <of>".
            if (const auto p = lower.find("ivgame progress: pipelines "); p != std::string::npos && !g_splash.cacheDone)
            {
                double made = 0, of = 0;
                if (sscanf_s(lower.c_str() + p + 27, "%lf / %lf", &made, &of) == 2 && of > 0)
                    g_splash.progress = std::max(g_splash.progress, std::min(made / of, 0.99));   // 100 % only when all are made
            }
            if (lower.find("compil") != std::string::npos || lower.find("pipeline") != std::string::npos)
                g_splash.lastCompileLine = GetTickCount64();
        }
        g_splash.logRead = size;
    }

    void PaintSplash(HWND hwnd)
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT c;
        GetClientRect(hwnd, &c);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, c.right, c.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        HBRUSH black = CreateSolidBrush(RGB(8, 6, 12));
        FillRect(mem, &c, black);
        DeleteObject(black);
        if (IsMp() && g_serverCover)
            DrawCover(mem, c, g_serverCover);
        else if (g_loading || g_background)
            DrawCover(mem, c, g_loading ? g_loading : g_background);
        else
            Backdrop(mem, c, 0);
        const int cy = c.bottom - 60;
        if (IsMp() && !g_lobbyName.empty())
        {
            // VIMP: the joined server, its line and its Discord, top left.
            SelectObject(mem, g_font.play);
            ShadowText(mem, g_lobbyName, RECT{ 68, 54, c.right - 68, 110 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(mem, g_font.normal);
            int y = 116;
            for (const std::wstring& line : { g_srvLoading.text, g_srvLoading.discord.empty() ? std::wstring() : L"Discord : " + g_srvLoading.discord })
                if (!line.empty())
                {
                    ShadowText(mem, line, RECT{ 70, y, c.right - 68, y + 30 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                    y += 32;
                }
        }
        if (!g_splash.ready)
        {
            // Bottom left: a small spinning pink arc and the message.
            const int cx = 68, rad = 11;
            HPEN pen = CreatePen(PS_SOLID, 4, kPink);
            HGDIOBJ oldPen = SelectObject(mem, pen);
            const double a0 = g_splash.angle * 3.14159265 / 180.0, a1 = a0 + 4.2;
            SetArcDirection(mem, AD_CLOCKWISE);
            Arc(mem, cx - rad, cy - rad, cx + rad, cy + rad, cx + static_cast<int>(rad * std::cos(a0)), cy + static_cast<int>(rad * std::sin(a0)),
                cx + static_cast<int>(rad * std::cos(a1)), cy + static_cast<int>(rad * std::sin(a1)));
            SelectObject(mem, oldPen);
            DeleteObject(pen);
            SelectObject(mem, g_font.normal);
            ShadowText(mem, T(L"Compiling shaders, please wait. This may take a while.", L"Compilation des shaders, veuillez patienter. Cela peut prendre un moment."),
                       RECT{ cx + rad + 14, cy - 15, c.right - 460, cy + 15 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            // Bottom right: the real share of pipelines made (IVGame's count), and its percentage.
            if (g_splash.progress >= 0.0)
            {
                const double p = std::clamp(g_splash.cacheDone ? 1.0 : g_splash.shownProgress, 0.0, 1.0);
                const RECT bar{ c.right - 70 - 360, cy - 4, c.right - 70, cy + 4 };
                BlendRect(mem, bar, kWhite, 60);
                const int w = static_cast<int>((bar.right - bar.left) * p);
                if (w > 0)
                    BlendGradient(mem, RECT{ bar.left, bar.top, bar.left + w, bar.bottom }, kPink, kPurple, 255, 255);
                SelectObject(mem, g_font.bold);
                ShadowText(mem, std::to_wstring(static_cast<int>(p * 100.0)) + L" %", RECT{ bar.left, cy - 40, bar.right, cy - 10 },
                           DT_RIGHT | DT_BOTTOM | DT_SINGLELINE);
            }
        }
        else
        {
            // Bottom right, where the game shows its own prompt: "PLAY" and the key.
            const std::wstring play = T(L"PLAY", L"JOUER");
            const int glyphW = DrawGlyph(mem, 0, 0, true, false);
            const int textW = TextWidth(mem, g_font.play, play);
            const int x = c.right - 70 - glyphW - 16 - textW;
            SelectObject(mem, g_font.play);
            ShadowText(mem, play, RECT{ x, cy - 24, x + textW + 4, cy + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(mem, g_font.glyph);
            DrawGlyph(mem, x + textW + 16, cy, true);
        }
        BitBlt(dc, 0, 0, c.right, c.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
    }

    // A key or mouse button pressed while the cover says "Play" (the game has the focus):
    // seen through raw input sent to the cover window (RIDEV_INPUTSINK), only as "something
    // was pressed", never which key. No keyboard hook, no key state polling.
    bool g_inputPressed = false;

    // From "Play" on: the cover is told when a key or mouse button goes down (raw input).
    void WatchInput(HWND hwnd)
    {
        RAWINPUTDEVICE rid[2] = { { 0x01, 0x06, RIDEV_INPUTSINK, hwnd },     // keyboard
                                  { 0x01, 0x02, RIDEV_INPUTSINK, hwnd } };   // mouse
        RegisterRawInputDevices(rid, 2, sizeof(RAWINPUTDEVICE));
    }

    // Any key, any pad button (Xbox through XInput, PlayStation through raw input) or a
    // mouse click since the cover said "Play".
    bool ConfirmPressed()
    {
        const bool keys = g_inputPressed;
        g_inputPressed = false;
        bool pad = g_splash.crossDown;
        constexpr WORD buttons = XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y | XINPUT_GAMEPAD_START;
        for (DWORD i = 0; i < XUSER_MAX_COUNT && !pad; ++i)
        {
            XINPUT_STATE s{};
            if (XInputGetState(i, &s) == ERROR_SUCCESS && (s.Gamepad.wButtons & buttons))
                pad = true;
        }
        const bool pressed = keys || (pad && !g_splash.padWasDown);
        g_splash.padWasDown = pad;
        return pressed;
    }

    void SplashTick(HWND hwnd)
    {
        g_splash.angle = std::fmod(g_splash.angle + 12.0, 360.0);
        if (g_splash.preview)
        {
            if (ConfirmPressed())
                g_splash.fading = true;
        }
        else
        {
            if (!g_splash.game)
                if (const DWORD pid = FindGamePid())
                {
                    g_splash.gamePid = pid;
                    g_splash.game = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                }
            const bool gameGone = g_splash.game && WaitForSingleObject(g_splash.game, 0) == WAIT_OBJECT_0;
            const bool runnerGone = !g_splash.game && g_runner && WaitForSingleObject(g_runner, 0) == WAIT_OBJECT_0 && GetTickCount64() - g_splash.start > 15000;
            if (gameGone || runnerGone)
            {
                DestroyWindow(hwnd);
                return;
            }
            ReadPlayLog();
            HWND game = g_splash.gamePid ? GameWindow(g_splash.gamePid) : nullptr;
            if (game && !g_splash.titled)
            {
                DWORD_PTR r = 0;
                SendMessageTimeoutW(game, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"VI"), SMTO_ABORTIFHUNG, 200, &r);
                g_splash.titled = true;
            }
            const std::uint64_t since = GetTickCount64() - (g_splash.lastCompileLine ? g_splash.lastCompileLine : g_splash.start);
            const bool done = g_splash.cacheDone || (!g_splash.cacheStarted && since > 8000);
            if (g_splash.progress >= 0.0)
                g_splash.shownProgress += (g_splash.progress - g_splash.shownProgress) * 0.25;   // smooth, never back
            // The engine owns startup. Never send global keystrokes or take focus.
            if (!g_splash.ready && game && done)
                g_splash.fading = true;
            else if (g_splash.ready && ConfirmPressed())
                g_splash.fading = true;
            if (!g_splash.fading)
            {
                // Over the game only: its window's inside when it is a window (else its screen), and only
                // while the game is in front: another program brought in front (or the game minimised)
                // hides the cover, so the player can do something else while the shaders compile.
                HWND front = GetForegroundWindow();
                DWORD frontPid = 0;
                GetWindowThreadProcessId(front, &frontPid);
                const bool gameInFront = !game || frontPid == g_splash.gamePid || front == hwnd;
                if (!gameInFront || (game && IsIconic(game)))
                {
                    if (IsWindowVisible(hwnd))
                        ShowWindow(hwnd, SW_HIDE);
                }
                else
                {
                    RECT target{};
                    if (game && (GetWindowLongPtrW(game, GWL_STYLE) & WS_CAPTION))
                    {
                        GetClientRect(game, &target);
                        MapWindowPoints(game, nullptr, reinterpret_cast<POINT*>(&target), 2);
                    }
                    else
                    {
                        MONITORINFO mi{ sizeof(mi) };
                        GetMonitorInfoW(MonitorFromWindow(game ? game : hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
                        target = mi.rcMonitor;
                    }
                    if (!IsWindowVisible(hwnd))
                        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                    SetWindowPos(hwnd, HWND_TOPMOST, target.left, target.top, target.right - target.left, target.bottom - target.top, SWP_NOACTIVATE);
                }
            }
        }
        if (g_splash.fading)
        {
            g_splash.alpha = std::max(0, g_splash.alpha - 45);   // about 300 ms
            SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(g_splash.alpha), LWA_ALPHA);
            const std::wstring volume = L"setaudio bzmusic volume to " + std::to_wstring(g_splash.alpha * 50 / 255);
            mciSendStringW(volume.c_str(), nullptr, 0, nullptr);
            if (g_splash.alpha == 0)
            {
                if (HWND game = g_splash.gamePid ? GameWindow(g_splash.gamePid) : nullptr)
                    SetForegroundWindow(game);
                DestroyWindow(hwnd);
                return;
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    fs::path MusicFile()
    {
        wchar_t temp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, temp);
        return fs::path(temp) / (std::wstring(kAppTitle) + L" splash.mp3");
    }

    // The splash music (RCDATA 2) written to MusicFile(); empty when there is none.
    fs::path ExtractMusic()
    {
        HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(2), RT_RCDATA);
        HGLOBAL data = res ? LoadResource(nullptr, res) : nullptr;
        if (!data)
            return {};
        const fs::path music = MusicFile();
        std::error_code ec;
        if (fs::file_size(music, ec) == SizeofResource(nullptr, res))
        {
            // Already written (VIEngine may be playing it): kept only if its bytes are ours, not only its
            // size (security review, finding 20).
            std::ifstream in(music, std::ios::binary);
            const std::string have((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (have.size() == SizeofResource(nullptr, res) && std::memcmp(have.data(), LockResource(data), have.size()) == 0)
                return music;
        }
        std::ofstream out(music, std::ios::binary | std::ios::trunc);
        out.write(static_cast<const char*>(LockResource(data)), SizeofResource(nullptr, res));
        out.close();
        return out ? music : fs::path();
    }

    // VIMP's first shader compilation (the preparation run): the same loading music as a solo start
    // (RCDATA 2, at the Music volume setting), played here until the preparation ends. The menus'
    // own music (2 %) stays off meanwhile.
    bool g_prepareMusic = false;
    void PrepareMusic(bool on)
    {
        if (on == g_prepareMusic)
            return;
        if (!on)
        {
            for (int v = g_music; v > 0; v -= 5)
            {
                mciSendStringW((L"setaudio viprep volume to " + std::to_wstring(v * 10)).c_str(), nullptr, 0, nullptr);
                Sleep(15);
            }
            mciSendStringW(L"close viprep", nullptr, 0, nullptr);
            g_prepareMusic = false;
            return;
        }
        const fs::path music = ExtractMusic();
        if (g_music <= 0 || music.empty() ||
            mciSendStringW((L"open \"" + music.wstring() + L"\" type mpegvideo alias viprep").c_str(), nullptr, 0, nullptr) != 0)
            return;
        mciSendStringW((L"setaudio viprep volume to " + std::to_wstring(g_music * 10)).c_str(), nullptr, 0, nullptr);
        mciSendStringW(L"play viprep repeat", nullptr, 0, nullptr);
        g_prepareMusic = true;
    }

    LRESULT CALLBACK SplashProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_PAINT:
            PaintSplash(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_TIMER:
            SplashTick(hwnd);
            return 0;
        case WM_INPUT:
        {
            // A PlayStation pad's Cross (the game reads the pad itself; this only watches it).
            UINT size = 0;
            GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
            std::vector<BYTE> buffer(size);
            if (size && GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, buffer.data(), &size, sizeof(RAWINPUTHEADER)) == size)
            {
                const auto* raw = reinterpret_cast<const RAWINPUT*>(buffer.data());
                if (raw->header.dwType == RIM_TYPEKEYBOARD && !(raw->data.keyboard.Flags & RI_KEY_BREAK))
                    g_inputPressed = g_splash.ready;   // a key went down (which one is not kept)
                else if (raw->header.dwType == RIM_TYPEMOUSE &&
                         (raw->data.mouse.usButtonFlags & (RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_DOWN)))
                    g_inputPressed = g_splash.ready;
                else if (raw->header.dwType == RIM_TYPEHID && IsSony(raw->header.hDevice) && raw->data.hid.dwCount)
                    g_splash.crossDown = SonyAnyButton(raw->data.hid.bRawData, raw->data.hid.dwSizeHid, HidProduct(raw->header.hDevice));
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_DESTROY:
        {
            KillTimer(hwnd, kSplashTimer);
            mciSendStringW(L"close bzmusic", nullptr, 0, nullptr);
            std::error_code ec;
            fs::remove(MusicFile(), ec);
            // VIMP keeps the multiplayer layer for as long as the game runs.
            if (IsMp() && g_splash.game && WaitForSingleObject(g_splash.game, 0) == WAIT_TIMEOUT)
            {
                CreateThread(nullptr, 0, [](LPVOID) -> DWORD
                {
                    WaitForSingleObject(g_splash.game, INFINITE);
                    PostMessageW(g_main, kGameEnded, 0, 0);
                    return 0;
                }, nullptr, 0, nullptr);
            }
            else
                PostQuitMessage(0);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }

    void ShowSplash(bool readyPreview = false)
    {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = SplashProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"VILoadingCover";
        RegisterClassExW(&wc);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT m = mi.rcMonitor;
        g_splash.start = GetTickCount64();
        g_splash.logRead = 0;
        g_splash.preview = readyPreview;
        g_splash.ready = readyPreview;
        if (readyPreview)
            g_pad = DetectPad();
        // Never active, mouse passes through: the game keeps the keyboard and the pad.
        g_splash.hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, wc.lpszClassName, kAppTitle,
                                        WS_POPUP, m.left, m.top, m.right - m.left, m.bottom - m.top, nullptr, nullptr, wc.hInstance, nullptr);
        SetLayeredWindowAttributes(g_splash.hwnd, 0, 255, LWA_ALPHA);
        RAWINPUTDEVICE rid{ 0x01, 0x05, RIDEV_INPUTSINK, g_splash.hwnd };   // game pads
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
        if (readyPreview)
            WatchInput(g_splash.hwnd);
        ShowWindow(g_splash.hwnd, SW_SHOWNOACTIVATE);
        SetTimer(g_splash.hwnd, kSplashTimer, 50, nullptr);
        // Music (assets/SplashAudio.mp3, RCDATA 2) looped at 5 % until the cover fades.
        if (const fs::path music = IsMp() ? ServerMusicFile() : ExtractMusic(); !music.empty())   // VIMP: only the server's music
        {
            const std::wstring open = L"open \"" + music.wstring() + L"\" type mpegvideo alias bzmusic";
            if (mciSendStringW(open.c_str(), nullptr, 0, nullptr) == 0)
            {
                mciSendStringW(L"setaudio bzmusic volume to 50", nullptr, 0, nullptr);
                mciSendStringW(L"play bzmusic repeat", nullptr, 0, nullptr);
            }
        }
    }

    // --- Animations ----------------------------------------------------------------
    struct Anim
    {
        float hover = 0.0f, press = 0.0f;
        bool hot = false, down = false;
    };

    bool StepAnim(Anim& a, float dt)
    {
        const float speed = dt / 0.15f;
        const float h = a.hot ? 1.0f : 0.0f, p = a.down ? 1.0f : 0.0f;
        const float oh = a.hover, op = a.press;
        a.hover += std::clamp(h - a.hover, -speed, speed);
        a.press += std::clamp(p - a.press, -speed * 2.0f, speed * 2.0f);
        return oh != a.hover || op != a.press;
    }

    // --- Pad navigation in the menus (XInput) ------------------------------------------
    enum class Act { None, Up, Down, Left, Right, Ok, Back, PrevTab, NextTab };   // tabs: VIMP's side bar
    WORD g_padPrev = 0;

    // A PlayStation pad read natively (2026-12-16): its HID reports, sent to the launcher window by raw input
    // (game pads, while it has the focus), turned into XInput's button bits. DualShock 4 and DualSense, USB
    // and Bluetooth. A report older than 300 ms counts as nothing held (pad unplugged or out of range).
    WORD g_sonyButtons = 0;
    std::uint64_t g_sonyAt = 0;
    void ReadSonyReport(const BYTE* r, DWORD n, DWORD product)
    {
        if (n < 12)
            return;
        const bool dualSense = product == 0x0CE6 || product == 0x0DF2;
        std::size_t at = 0;
        if (r[0] == 0x01)
            at = dualSense ? 8 : 5;     // USB (and a DualShock 4's short Bluetooth report)
        else if (r[0] == 0x31)
            at = 9;                     // DualSense Bluetooth
        else if (r[0] == 0x11)
            at = 7;                     // DualShock 4 Bluetooth
        if (!at || at + 2 >= n)
            return;
        const std::size_t sticks = at - (dualSense ? 7 : 4);   // left stick X, then Y (0..255, 128 centred)
        WORD b = 0;
        switch (r[at] & 0x0F)   // the d-pad: 0 up, then clockwise; 8 none
        {
        case 0: b |= XINPUT_GAMEPAD_DPAD_UP; break;
        case 1: b |= XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_RIGHT; break;
        case 2: b |= XINPUT_GAMEPAD_DPAD_RIGHT; break;
        case 3: b |= XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_RIGHT; break;
        case 4: b |= XINPUT_GAMEPAD_DPAD_DOWN; break;
        case 5: b |= XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT; break;
        case 6: b |= XINPUT_GAMEPAD_DPAD_LEFT; break;
        case 7: b |= XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_LEFT; break;
        default: break;
        }
        if (r[at] & 0x10) b |= XINPUT_GAMEPAD_X;   // Square
        if (r[at] & 0x20) b |= XINPUT_GAMEPAD_A;   // Cross
        if (r[at] & 0x40) b |= XINPUT_GAMEPAD_B;   // Circle
        if (r[at] & 0x80) b |= XINPUT_GAMEPAD_Y;   // Triangle
        if (r[at + 1] & 0x01) b |= XINPUT_GAMEPAD_LEFT_SHOULDER;    // L1
        if (r[at + 1] & 0x02) b |= XINPUT_GAMEPAD_RIGHT_SHOULDER;   // R1
        if (r[at + 1] & 0x20) b |= XINPUT_GAMEPAD_START;            // Options
        if (sticks >= 1 && sticks + 1 < n)
        {
            const int x = r[sticks], y = r[sticks + 1];
            if (y < 40) b |= XINPUT_GAMEPAD_DPAD_UP;
            if (y > 215) b |= XINPUT_GAMEPAD_DPAD_DOWN;
            if (x > 215) b |= XINPUT_GAMEPAD_DPAD_RIGHT;
            if (x < 40) b |= XINPUT_GAMEPAD_DPAD_LEFT;
        }
        g_sonyButtons = b;
        g_sonyAt = GetTickCount64();
    }
    // The launcher window gets the game pads' raw input (the loading cover takes it while it is up).
    void WatchSonyPad(HWND hwnd)
    {
        RAWINPUTDEVICE rid{ 0x01, 0x05, 0, hwnd };
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
    }
    std::uint64_t g_padRepeat = 0;

    Act PollPad()
    {
        // Polling an empty slot is slow: the connected slot only; the others are looked at by StartPadWatch's thread.
        StartPadWatch();
        int slot = g_padSlot.load();
        XINPUT_STATE s{};
        WORD b = 0;
        if (slot >= 0 && XInputGetState(static_cast<DWORD>(slot), &s) != ERROR_SUCCESS)
        {
            slot = -1;
            g_padSlot.store(-1);   // not asked again until the watch finds a pad
        }
        if (slot >= 0)
            {
                b = s.Gamepad.wButtons;
                const SHORT x = s.Gamepad.sThumbLX, y = s.Gamepad.sThumbLY;
                if (y > 16000) b |= XINPUT_GAMEPAD_DPAD_UP;
                if (y < -16000) b |= XINPUT_GAMEPAD_DPAD_DOWN;
                if (x > 16000) b |= XINPUT_GAMEPAD_DPAD_RIGHT;
                if (x < -16000) b |= XINPUT_GAMEPAD_DPAD_LEFT;
            }
        if (GetTickCount64() - g_sonyAt < 300)
            b |= g_sonyButtons;   // a PlayStation pad, read natively
        const WORD pressed = b & ~g_padPrev;
        const WORD dirs = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT;
        const std::uint64_t now = GetTickCount64();
        WORD fire = pressed;
        if (pressed & dirs)
            g_padRepeat = now + 380;
        else if ((b & dirs) && now >= g_padRepeat)
        {
            fire |= b & dirs;
            g_padRepeat = now + 110;
        }
        g_padPrev = b;
        if (fire & XINPUT_GAMEPAD_DPAD_UP) return Act::Up;
        if (fire & XINPUT_GAMEPAD_DPAD_DOWN) return Act::Down;
        if (fire & XINPUT_GAMEPAD_DPAD_LEFT) return Act::Left;
        if (fire & XINPUT_GAMEPAD_DPAD_RIGHT) return Act::Right;
        if (fire & XINPUT_GAMEPAD_A) return Act::Ok;
        if (fire & XINPUT_GAMEPAD_B) return Act::Back;
        if (fire & XINPUT_GAMEPAD_LEFT_SHOULDER) return Act::PrevTab;
        if (fire & XINPUT_GAMEPAD_RIGHT_SHOULDER) return Act::NextTab;
        return Act::None;
    }

    Act KeyAct(WPARAM vk)
    {
        switch (vk)
        {
        case VK_UP: return Act::Up;
        case VK_DOWN: return Act::Down;
        case VK_LEFT: return Act::Left;
        case VK_RIGHT: return Act::Right;
        case VK_RETURN: return Act::Ok;
        case VK_ESCAPE: return Act::Back;
        case VK_PRIOR: return Act::PrevTab;
        case VK_NEXT: return Act::NextTab;
        default: return Act::None;
        }
    }

    // --- Common drawing: title, bottom hints, status -----------------------------------
    Image LogoResource(int id, UINT width)
    {
        Image im = LoadImageResource(id,width);
        DIBSECTION dib{};
        if (!im || !GetObjectW(im.bmp,sizeof dib,&dib)) return {};
        auto* p = static_cast<BYTE*>(dib.dsBm.bmBits);
        for (int i=0; i<im.w*im.h; ++i,p+=4)
            for(int c=0;c<3;c++) p[c]=BYTE(p[c]*p[3]/255);
        return im;
    }

    void BrandImage(HDC dc, const Image& mark, int cx, int cy, int width, BYTE opacity=255)
    {
        if (!mark || !opacity || width<=0) return;
        const int height=MulDiv(width,mark.h,mark.w);
        HDC src=CreateCompatibleDC(dc);
        auto old=SelectObject(src,mark.bmp);
        AlphaBlend(dc,cx-width/2,cy-height/2,width,height,src,0,0,mark.w,mark.h,{AC_SRC_OVER,0,opacity,AC_SRC_ALPHA});
        SelectObject(src,old);
        DeleteDC(src);
    }

    void PalmMark(HDC dc, int cx)
    {
        // Decoded (WIC, smooth) at exactly the size it takes on screen, so it is never scaled by AlphaBlend
        // (that left it pixelated on scaled screens); decoded again only when that size changes.
        POINT p[2] = { { 0, 0 }, { 144, 0 } };
        LPtoDP(dc, p, 2);
        const int devW = std::clamp(static_cast<int>(std::abs(p[1].x - p[0].x)), 32, 1024);
        static Image mark;
        static int markW = 0;
        if (markW != devW)
        {
            if (mark)
                DeleteObject(mark.bmp);
            mark = LogoResource(71, static_cast<UINT>(devW));
            markW = devW;
        }
        BrandImage(dc,mark,cx+9,72,144);
    }

    constexpr ULONGLONG kIntroMs = 2800;
    ULONGLONG g_introStart = 0;
    void BeginBrandIntro(HWND hwnd)
    {
        g_introStart = GetTickCount64();
        InvalidateRect(hwnd,nullptr,FALSE);
    }

    void DrawTitle(HDC dc, const wchar_t* text, int cx, int y, HFONT font = nullptr)
    {
        SelectObject(dc, font ? font : g_font.title);
        SIZE size{};
        GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &size);
        const int x = cx - size.cx / 2;
        SetBkMode(dc, TRANSPARENT);
        // The letters filled with the pink-to-purple gradient. No offset shadow: it showed through the
        // letters' holes (two dark squares in the P of VIMP), and the background is dark enough now.
        BeginPath(dc);
        TextOutW(dc, x, y, text, static_cast<int>(wcslen(text)));
        EndPath(dc);
        // Winding: the font draws some letters as overlapping shapes (the P's stem and loop); the
        // default alternate fill left their overlap empty (two dark squares in the P).
        const int fill = SetPolyFillMode(dc, WINDING);
        SelectClipPath(dc, RGN_COPY);
        SetPolyFillMode(dc, fill);
        TRIVERTEX v[2] = { { x, y, static_cast<COLOR16>(255 << 8), static_cast<COLOR16>(70 << 8), static_cast<COLOR16>(170 << 8), 0 },
                           { x + size.cx, y + size.cy, static_cast<COLOR16>(110 << 8), static_cast<COLOR16>(60 << 8), static_cast<COLOR16>(230 << 8), 0 } };
        GRADIENT_RECT gr{ 0, 1 };
        GradientFill(dc, v, 2, &gr, 1, GRADIENT_FILL_RECT_V);
        SelectClipRgn(dc, nullptr);
    }

    // Bottom-right hint pills: "<label> [glyph]" for ok, then back; both clickable.
    RECT g_hint[2]{};       // 0 back, 1 ok (empty when not shown)
    POINT g_mouse{ -1, -1 };

    void DrawHints(HDC dc, const RECT& client, const wchar_t* okLabel, const wchar_t* backLabel)
    {
        const int h = 40, y = client.bottom - 22 - h;
        int x = client.right - 40;
        const wchar_t* labels[2] = { backLabel, okLabel };
        for (int i = 0; i < 2; ++i)
        {
            g_hint[i] = RECT{};
            if (!labels[i])
                continue;
            // Like the game's own menus: the key (a white cap or the pad's button), then its action in
            // condensed capitals; no box around it. The mouse over it turns the action pink.
            std::wstring label = labels[i];
            if (IsMp())
            {
                // VIMP (the 2026-12-16 mockups): a dark rounded box with a thin light edge, the action in
                // plain words ("Select"), then the pad's button on its right.
                SelectObject(dc, g_font.glyph);
                const int gw = DrawGlyph(dc, 0, 0, i == 1, false);
                const int tw = TextWidth(dc, g_font.bold, label);
                const int w = 22 + tw + 12 + gw + 18;
                const RECT r{ x - w, y - 2, x, y + h + 2 };
                g_hint[i] = r;
                const bool hot = PtInRect(&r, g_mouse) != 0;
                FillBox(dc, r, 8, RGB(22, 18, 34), 215);
                BoxOutline(dc, r, 8, hot ? kSoftPink : kWhite, hot ? 170 : 70, 1.2f);
                SelectObject(dc, g_font.bold);
                PlainText(dc, label, RECT{ r.left + 22, r.top, r.left + 22 + tw + 4, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, hot ? kSoftPink : kWhite);
                SelectObject(dc, g_font.glyph);
                DrawGlyph(dc, r.right - 18 - gw, (r.top + r.bottom) / 2, i == 1);
                x = r.left - 18;
                continue;
            }
            CharUpperBuffW(label.data(), static_cast<DWORD>(label.size()));
            SelectObject(dc, g_font.glyph);
            const int gw = DrawGlyph(dc, 0, 0, i == 1, false);
            const int tw = TextWidth(dc, g_font.tab, label);
            const int w = gw + 10 + tw + 6;
            const RECT r{ x - w, y, x, y + h };
            g_hint[i] = r;
            const bool hot = PtInRect(&r, g_mouse) != 0;
            SelectObject(dc, g_font.glyph);
            DrawGlyph(dc, r.left, (r.top + r.bottom) / 2, i == 1);
            SelectObject(dc, g_font.tab);
            ShadowText(dc, label, RECT{ r.left + gw + 10, r.top, r.right, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, hot ? kSoftPink : kWhite);
            x = r.left - 26;
        }
        if (!IsMp() && g_status.empty())   // the engine version, where a message would be (VIMP has its own line)
        {
            SelectObject(dc, g_font.normal);
            ShadowText(dc, L"Engine " VI_VERSION_WSTR, RECT{ 40, y, x - 20, y + h }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
        }
        if (!g_status.empty() && !(IsMp() && g_downloadShare >= 0.0f))   // a download: its own card (PaintDownload)
        {
            // VIMP: right of the footer's line (version, music), against the hints, so they never overlap.
            SelectObject(dc, g_font.normal);
            const RECT line = IsMp() ? RECT{ 520, y, x - 20, y + h } : RECT{ 40, y, x - 20, y + h };
            ShadowText(dc, g_status, line, (IsMp() ? DT_RIGHT : DT_LEFT) | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, RGB(255, 225, 240));
        }
    }

    // A box blur of radius r over a 32-bit image, across then down (three times: close to a Gaussian).
    void BlurPixels(std::uint32_t* px, int w, int h, int r)
    {
        if (r <= 0 || w <= 0 || h <= 0)
            return;
        std::vector<std::uint32_t> line(std::max(w, h));
        auto pass = [&](int count, int length, auto at) {
            for (int k = 0; k < count; ++k)
            {
                for (int i = 0; i < length; ++i)
                    line[i] = *at(k, i);
                int sum[3] = {};
                auto add = [&](int i, int sign) {
                    const std::uint32_t p = line[std::clamp(i, 0, length - 1)];
                    sum[0] += sign * static_cast<int>(p & 255);
                    sum[1] += sign * static_cast<int>((p >> 8) & 255);
                    sum[2] += sign * static_cast<int>((p >> 16) & 255);
                };
                for (int i = -r; i <= r; ++i)
                    add(i, 1);
                const int n = 2 * r + 1;
                for (int i = 0; i < length; ++i)
                {
                    *at(k, i) = 0xFF000000u | (static_cast<std::uint32_t>(sum[2] / n) << 16) | (static_cast<std::uint32_t>(sum[1] / n) << 8) | static_cast<std::uint32_t>(sum[0] / n);
                    add(i + r + 1, 1);
                    add(i - r, -1);
                }
            }
        };
        for (int it = 0; it < 3; ++it)
        {
            pass(h, w, [&](int y, int x) { return px + y * w + x; });
            pass(w, h, [&](int x, int y) { return px + y * w + x; });
        }
    }

    // The background, cover-fit, kept at the screen's pixels (made again when the size changes).
    // Two cached frames: the sharp one (the menu's tiles) and the soft one (blurred and darker, behind
    // the panels of the other screens).
    HBITMAP g_bgFrame[2] = {};
    SIZE g_bgSize[2]{};

    void DrawBackground(HDC dc, const RECT& client, bool soft)
    {
        HBITMAP& frame = g_bgFrame[soft ? 1 : 0];
        SIZE& size = g_bgSize[soft ? 1 : 0];
        const DeviceBox dev = ToDevice(dc, client);
        if (!frame || size.cx != dev.w || size.cy != dev.h)
        {
            if (frame)
                DeleteObject(frame);
            frame = CreateCompatibleBitmap(dc, dev.w, dev.h);
            size = { dev.w, dev.h };
            HDC mem = CreateCompatibleDC(dc);
            HGDIOBJ old = SelectObject(mem, frame);
            const RECT all{ 0, 0, dev.w, dev.h };
            HBRUSH b = CreateSolidBrush(RGB(10, 8, 16));
            FillRect(mem, &all, b);
            DeleteObject(b);
            if (IsMp() && g_background)
            {
                DrawCover(mem,all,g_background);
                BlendRect(mem,all,RGB(14,17,28),72);
                BlendGradient(mem,RECT{0,0,dev.w/2,dev.h},RGB(112,53,191),RGB(112,53,191),62,0,1.4f);
                BlendGradient(mem,RECT{dev.w/2,0,dev.w,dev.h},RGB(32,132,205),RGB(32,132,205),0,58,0.8f);
            }
            else if (soft)
            {
                // Blurred: drawn at a quarter of the size (smoothly), blurred there, then brought back
                // to full size with a bilinear filter: soft, no blocks.
                const int sw = std::max(1, dev.w / 4), sh = std::max(1, dev.h / 4);
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
                bi.bmiHeader.biWidth = sw;
                bi.bmiHeader.biHeight = -sh;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                void* bits = nullptr;
                HBITMAP tiny = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
                BITMAPINFO bf = bi;
                bf.bmiHeader.biWidth = dev.w;
                bf.bmiHeader.biHeight = -dev.h;
                void* fullBits = nullptr;
                HBITMAP big = CreateDIBSection(dc, &bf, DIB_RGB_COLORS, &fullBits, nullptr, 0);
                if (tiny && big)
                {
                    HDC tdc = CreateCompatibleDC(dc);
                    HGDIOBJ told = SelectObject(tdc, tiny);
                    const RECT lowRes{ 0, 0, sw, sh };
                    if (g_background)
                        DrawCover(tdc, lowRes, g_background);
                    else
                        Backdrop(tdc, lowRes, 0);
                    GdiFlush();
                    auto* sp = static_cast<std::uint32_t*>(bits);
                    BlurPixels(sp, sw, sh, std::max(3, sw / 70));
                    auto* dp = static_cast<std::uint32_t*>(fullBits);
                    for (int y = 0; y < dev.h; ++y)
                    {
                        const float fy = std::clamp((y + 0.5f) * sh / dev.h - 0.5f, 0.0f, sh - 1.0f);
                        const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, sh - 1);
                        const float ty = fy - y0;
                        for (int x = 0; x < dev.w; ++x)
                        {
                            const float fx = std::clamp((x + 0.5f) * sw / dev.w - 0.5f, 0.0f, sw - 1.0f);
                            const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, sw - 1);
                            const float tx = fx - x0;
                            const std::uint32_t p00 = sp[y0 * sw + x0], p01 = sp[y0 * sw + x1], p10 = sp[y1 * sw + x0], p11 = sp[y1 * sw + x1];
                            std::uint32_t out = 0xFF000000u;
                            for (int c = 0; c < 24; c += 8)
                            {
                                const float top = ((p00 >> c) & 255) * (1 - tx) + ((p01 >> c) & 255) * tx;
                                const float bottom = ((p10 >> c) & 255) * (1 - tx) + ((p11 >> c) & 255) * tx;
                                out |= static_cast<std::uint32_t>(top * (1 - ty) + bottom * ty + 0.5f) << c;
                            }
                            dp[y * dev.w + x] = out;
                        }
                    }
                    // A light blur at full size: the bilinear steps leave no faint grid.
                    BlurPixels(dp, dev.w, dev.h, std::max(2, dev.w / 600));
                    HDC fdc = CreateCompatibleDC(dc);
                    HGDIOBJ fold = SelectObject(fdc, big);
                    BitBlt(mem, 0, 0, dev.w, dev.h, fdc, 0, 0, SRCCOPY);
                    SelectObject(fdc, fold);
                    DeleteDC(fdc);
                    SelectObject(tdc, told);
                    DeleteDC(tdc);
                }
                if (tiny)
                    DeleteObject(tiny);
                if (big)
                    DeleteObject(big);
                BlendRect(mem, all, RGB(9, 7, 15), 170);
            }
            else
            {
                if (g_background)
                    DrawCover(mem, all, g_background);
                else
                    Backdrop(mem, all, 0);
                BlendRect(mem, all, RGB(10, 8, 18), 150);   // darker: the tiles' pictures stand out
            }
            // Darker top (the title) and bottom (the hints), and darker sides (in screen pixels).
            const int k = std::max(1, static_cast<int>(dev.w * 1000 / std::max<LONG>(1, client.right)));   // per mille: layout units to pixels
            auto U = [&](int v) { return v * k / 1000; };
            if (!(IsMp() && g_background))
            {
                BlendGradient(mem, RECT{ 0, 0, dev.w, U(150) }, RGB(8, 6, 14), RGB(8, 6, 14), 150, 0, 1.0f, true);
                BlendGradient(mem, RECT{ 0, dev.h - U(240), dev.w, dev.h }, RGB(8, 6, 14), RGB(8, 6, 14), 0, 190, 1.3f, true);
                BlendGradient(mem, RECT{ 0, 0, U(220), dev.h }, RGB(8, 6, 14), RGB(8, 6, 14), 120, 0, 1.2f);
                BlendGradient(mem, RECT{ dev.w - U(220), 0, dev.w, dev.h }, RGB(8, 6, 14), RGB(8, 6, 14), 0, 120, 1.0f / 1.2f);
            }
            SelectObject(mem, old);
            DeleteDC(mem);
        }
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, frame);
        XFORM saved{};
        const bool advanced = GetGraphicsMode(dc) == GM_ADVANCED;
        if (advanced)
        {
            GetWorldTransform(dc, &saved);
            ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
        }
        BitBlt(dc, dev.x, dev.y, dev.w, dev.h, mem, 0, 0, SRCCOPY);
        if (advanced)
            SetWorldTransform(dc, &saved);
        SelectObject(mem, old);
        DeleteDC(mem);
    }

    // A panel: near-opaque dark, a hairline border, a pink-to-purple line on top.
    // Two falloffs share the same centre line. The bright core stays sharp at high DPI.
    constexpr COLORREF ice = RGB(66,232,255), rose = RGB(255,87,169);
    void Halo(HDC dc, RECT r, float rad, int reach, BYTE power, COLORREF left=ice, COLORREF right=rose)
    {
        InflateRect(&r,reach,reach);
        BoxShape(dc,r,rad+reach,left,right,power,power,false,reach+2.f,float(reach));
    }
    void NeonEdge(HDC dc, const RECT& r, float rad, bool large=false)
    {
        Halo(dc,r,rad,large?15:8,large?42:31);
        Halo(dc,r,rad,large?6:4,large?65:52);
        BoxShape(dc,r,rad,ice,rose,250,250,false,large?2.6f:1.7f);
        BoxOutline(dc,r,rad,kWhite,55,0.8f);
    }
    void Panel(HDC dc, const RECT& r)
    {
        BoxShape(dc,r,17,RGB(32,35,49),RGB(21,25,37),232,237,true);
        if (IsMp() && PtInRect(&r,g_mouse)) {
            const int save = SaveDC(dc);
            IntersectClipRect(dc,r.left+4,r.top+4,r.right-4,r.bottom-4);
            // A round light under the pointer (2026-12-17: it had a button's shape), brighter at its centre.
            for (const auto& [reach, power] : { std::pair<int, BYTE>{ 96, BYTE(20) }, std::pair<int, BYTE>{ 56, BYTE(22) } })
                BoxShape(dc,RECT{g_mouse.x-reach,g_mouse.y-reach,g_mouse.x+reach,g_mouse.y+reach},static_cast<float>(reach),
                         RGB(255,70,112),RGB(255,70,112),power,power,false,0,static_cast<float>(reach));
            RestoreDC(dc,save);
        }
        NeonEdge(dc,r,17,true);
    }
    void SelectionGlass(HDC dc, const RECT& r)
    {
        BoxShape(dc,r,9,ice,rose,48,48);
        NeonEdge(dc,r,9);
    }

    // A card's title (1.3.0, the menus' concept): condensed white capitals and a thin pink line under
    // them that fades out to the right ("PLAYER PROFILE", "FRIENDS LIST"...). r: the title's 20 px band.
    void SectionTitle(HDC dc, const std::wstring& text, const RECT& r, UINT format)
    {
        std::wstring up = text;
        CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
        SelectObject(dc, g_font.tab);
        PlainText(dc, up, RECT{ r.left, r.top - 7, r.right, r.bottom + 3 }, format, kWhite);
        if ((format & (DT_CENTER | DT_RIGHT)) == 0)
        {
            if (IsMp())   // VIMP (the 2026-12-16 mockups): a thin, faint white line under the whole title band
                BlendRect(dc, RECT{ r.left, r.bottom + 6, r.right, r.bottom + 7 }, kWhite, 38);
            else
                BlendGradient(dc, RECT{ r.left, r.bottom + 5, r.right, r.bottom + 7 }, RGB(240, 110, 170), RGB(170, 80, 220), 230, 0);
        }
    }

    // A small label: upper case, spaced letters, muted. In the accent pink it is a card's title
    // (SectionTitle: the 1.3.0 style), so every card of VI Launcher and VIMP has the same heading.
    void Label(HDC dc, const std::wstring& text, RECT r, UINT format = DT_LEFT | DT_VCENTER | DT_SINGLELINE, COLORREF colour = kMuted)
    {
        if (colour == kSoftPink)
        {
            SectionTitle(dc, text, r, format);
            return;
        }
        SelectObject(dc, g_font.tiny);
        std::wstring up = text;
        CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
        SetTextCharacterExtra(dc, 1);
        PlainText(dc, up, r, format, colour);
        SetTextCharacterExtra(dc, 0);
    }

    // A thin line across (between rows).
    void Rule(HDC dc, int left, int right, int y, BYTE alpha = 18)
    {
        BlendRect(dc, RECT{ left, y, right, y + 1 }, kWhite, alpha);
    }

    // A flat button: dark with a hairline border; the primary one in the accent gradient.
    void Button(HDC dc, const RECT& r, const std::wstring& label, HFONT font, bool primary, float hover, float press, float radius = 8.0f)
    {
        if (IsMp())
        {
            // 1.3.0 (the concept): the main action white with dark condensed capitals, the others dark
            // violet with a light edge (pink under the mouse).
            std::wstring up = label;
            CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
            if (primary)
            {
                Halo(dc,r,radius,11,90,ice,RGB(48,180,255));
                BoxShape(dc,r,radius,RGB(80,244,255),RGB(48,190,255),252,252);
                BoxOutline(dc,r,radius,kWhite,155,1.4f);
            }
            else
            {
                FillBox(dc, r, 5, kTabOff, static_cast<BYTE>(190 + 50 * hover));
                BoxOutline(dc, r, 5, hover > 0.01f ? kSoftPink : kWhite, static_cast<BYTE>(80 + 140 * hover), 1);
            }
            if (press > 0.01f)
                FillBox(dc, r, 5, RGB(0, 0, 0), static_cast<BYTE>(60 * press));
            SelectObject(dc, font == g_font.play || font == g_font.head ? font : g_font.tab);
            PlainText(dc, up, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, primary ? kTabOnText : kWhite);
            return;
        }
        if (primary)
        {
            SoftShadow(dc, r, 0, 10, 5, static_cast<BYTE>(110 + 60 * hover));
            BoxShape(dc, r, 0, kPink, kPurple, static_cast<BYTE>(225 + 30 * hover), static_cast<BYTE>(205 + 50 * hover));
            BlendRect(dc, RECT{ r.left, r.top, r.right, r.top + 1 }, kWhite, static_cast<BYTE>(60 + 60 * hover));
        }
        else
        {
            FillBox(dc, r, 0, kWhite, static_cast<BYTE>(10 + 16 * hover));
            if (hover > 0.01f)
                BoxShape(dc, r, 0, kPink, kPurple, static_cast<BYTE>(190 * hover), static_cast<BYTE>(150 * hover));
            BoxOutline(dc, r, 0, kWhite, static_cast<BYTE>(38 + 60 * hover), 1);
        }
        if (press > 0.01f)
            FillBox(dc, r, 0, RGB(0, 0, 0), static_cast<BYTE>(80 * press));
        SelectObject(dc, font);
        ShadowText(dc, label, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // A pill (1.3.0, the concept): a small rounded box with condensed capitals, white with dark letters
    // when on, dark violet with a light edge when off (the server list's lists and filters, tags).
    int PillWidth(HDC dc, const std::wstring& text)
    {
        std::wstring up = text;
        CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
        return TextWidth(dc, g_font.head, up) + 28;
    }
    void Pill(HDC dc, const RECT& r, const std::wstring& text, bool on, bool hot)
    {
        std::wstring up = text;
        CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
        if (on)
            FillBox(dc, r, 5, RGB(250, 246, 252), 250);
        else
        {
            FillBox(dc, r, 5, kTabOff, static_cast<BYTE>(hot ? 235 : 185));
            BoxOutline(dc, r, 5, hot ? kSoftPink : kWhite, static_cast<BYTE>(hot ? 200 : 70), 1);
        }
        SelectObject(dc, g_font.head);
        PlainText(dc, up, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, on ? kTabOnText : kTabText);
    }
    // VIMP's cyan pill (the 2026-12-16 mockups): on = filled cyan with dark letters and a soft glow (the
    // server list's Public / Recent / Favorites), off = dark with a cyan edge and cyan letters (Join).
    void CyanPill(HDC dc, const RECT& r, const std::wstring& text, bool on, bool hot)
    {
        constexpr COLORREF cyan = RGB(64, 224, 255);
        std::wstring up = text;
        CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
        if (on)
        {
            Halo(dc, r, 6, 8, 80, cyan, cyan);
            FillBox(dc, r, 6, cyan, 250);
        }
        else
        {
            FillBox(dc, r, 6, RGB(14, 22, 36), static_cast<BYTE>(hot ? 240 : 200));
            BoxOutline(dc, r, 6, cyan, static_cast<BYTE>(hot ? 255 : 190), 1.2f);
        }
        SelectObject(dc, g_font.head);
        PlainText(dc, up, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, on ? RGB(8, 24, 40) : (hot ? kWhite : RGB(150, 238, 255)));
    }

    // A text field: dark, with a border that lights up when it has the focus.
    void Field(HDC dc, const RECT& r, bool focus)
    {
        FillBox(dc, r, 0, RGB(0, 0, 0), 110);
        BoxOutline(dc, r, 0, focus ? kPink : kWhite, static_cast<BYTE>(focus ? 230 : 45), 1);
        if (focus)
            BlendRect(dc, RECT{ r.left, r.bottom - 2, r.right, r.bottom }, kPink, 255);
    }

    // A tile: its image in a square card over a soft shadow, darker when not selected; when it is,
    // a pink-to-purple glow and outline.
    constexpr float kTileRadius = 10, kPillRadius = 6, kPanelRadius = 14, kButtonRadius = 7;

    // picture: a picture of its own (VIMP's cards, cache slots 4 and 5), else the tile's.
    void DrawTile(HDC dc, const RECT& base, int imageIndex, float fx, float fy, float zoom, const std::wstring& label, const std::wstring& sub,
                  const Anim& a, HFONT labelFont, const Image* picture = nullptr)
    {
        constexpr int kMargin = 6;
        // VIMP (big screens): the tiles keep their size (their shadows and glows are then made once).
        const int grow = IsMp() ? 0 : std::clamp(static_cast<int>(a.hover * 5.0f - a.press * 5.0f), -kMargin, kMargin);
        const RECT r{ base.left - grow, base.top - grow, base.right + grow, base.bottom + grow };
        SoftShadow(dc, r, kTileRadius, 16, 10, static_cast<BYTE>(150 + 60 * a.hover));
        if (a.hover > 0.01f)
            Halo(dc,r,kTileRadius,14,static_cast<BYTE>(90*a.hover));
        BoxLayer layer(dc, r);
        HDC out = dc;   // the tile's own pixels go to its layer, the rest to dc
        dc = layer.dc ? layer.dc : out;
        // The picture is scaled once (smoothly), at the screen's pixels and the tile's largest size,
        // and kept; each frame copies its centre at the current size (a slight zoom), unscaled.
        const int slot = picture ? 4 + (imageIndex & 1) : imageIndex;
        static HBITMAP cache[6] = {};
        static SIZE cacheSize[6] = {};
        const DeviceBox fullBox = ToDevice(out, RECT{ base.left - kMargin, base.top - kMargin, base.right + kMargin, base.bottom + kMargin });
        const SIZE full{ fullBox.w, fullBox.h };
        if (!cache[slot] || cacheSize[slot].cx != full.cx || cacheSize[slot].cy != full.cy)
        {
            if (cache[slot])
                DeleteObject(cache[slot]);
            cache[slot] = CreateCompatibleBitmap(out, full.cx, full.cy);
            cacheSize[slot] = full;
            HDC mem = CreateCompatibleDC(out);
            HGDIOBJ old = SelectObject(mem, cache[slot]);
            const RECT all{ 0, 0, full.cx, full.cy };
            if (picture && *picture)
                DrawCover(mem, all, *picture);
            else if (g_tileImage[imageIndex])
                DrawCover(mem, all, g_tileImage[imageIndex]);
            else if (g_background)
                DrawCover(mem, all, g_background, fx, fy, zoom);
            else
                Backdrop(mem, all, imageIndex + 1);
            SelectObject(mem, old);
            DeleteDC(mem);
        }
        {
            HDC mem = CreateCompatibleDC(out);
            HGDIOBJ old = SelectObject(mem, cache[slot]);
            const DeviceBox at = ToDevice(dc, r);
            const int off = static_cast<int>((kMargin - grow) * fullBox.s);
            XFORM saved{};
            const bool advanced = GetGraphicsMode(dc) == GM_ADVANCED;
            if (advanced)
            {
                GetWorldTransform(dc, &saved);
                ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
            }
            BitBlt(dc, at.x, at.y, std::min<int>(at.w, full.cx - off), std::min<int>(at.h, full.cy - off), mem, off, off, SRCCOPY);
            if (advanced)
                SetWorldTransform(dc, &saved);
            SelectObject(mem, old);
            DeleteDC(mem);
        }
        BlendRect(dc, r, RGB(14, 6, 22), static_cast<BYTE>(std::clamp(30.0f * (1.0f - a.hover) + 60.0f * a.press, 0.0f, 255.0f)));
        const int h = r.bottom - r.top;
        BlendGradient(dc, RECT{ r.left, r.top + h * 2 / 5, r.right, r.bottom }, RGB(16, 6, 26), RGB(16, 6, 26), 0, 210, 1.3f, true);
        // A thin light along the top edge, like glass.
        BlendGradient(dc, RECT{ r.left, r.top, r.right, r.top + 40 }, kWhite, kWhite, 28, 0, 1.0f, true);
        SelectObject(dc, labelFont);
        const int bottom = r.bottom - (sub.empty() ? 18 : 62);
        if (!picture && imageIndex==1)
        {
            // Discord silhouette with transparent eyes, scaled to the tile.
            const int size=std::min(112,h*4/5), left=(r.left+r.right-size)/2, top=r.top+(h-size*4/5)/2;
            auto x=[&](int n){return left+MulDiv(n,size,100);};
            auto y=[&](int n){return top+MulDiv(n,size,100);};
            const int saved=SaveDC(dc);
            SelectObject(dc,GetStockObject(WHITE_BRUSH));
            SelectObject(dc,GetStockObject(NULL_PEN));
            SetPolyFillMode(dc,ALTERNATE);
            BeginPath(dc);
            MoveToEx(dc,x(16),y(7),nullptr);
            POINT edges[]={{x(22),y(4)},{x(29),y(1)},{x(36),y(0)}};
            PolyBezierTo(dc,edges,3);
            LineTo(dc,x(39),y(6)); LineTo(dc,x(61),y(6)); LineTo(dc,x(64),y(0));
            POINT curve[]={{x(71),y(1)},{x(78),y(4)},{x(84),y(7)},
                {x(96),y(24)},{x(101),y(46)},{x(99),y(64)},
                {x(91),y(71)},{x(81),y(76)},{x(70),y(79)}};
            PolyBezierTo(dc,curve,9);
            LineTo(dc,x(65),y(69)); LineTo(dc,x(76),y(63)); LineTo(dc,x(74),y(61));
            POINT mouth[]={{x(60),y(68)},{x(40),y(68)},{x(26),y(61)}};
            PolyBezierTo(dc,mouth,3);
            LineTo(dc,x(24),y(63)); LineTo(dc,x(35),y(69)); LineTo(dc,x(30),y(79));
            POINT side[]={{x(19),y(76)},{x(9),y(71)},{x(1),y(64)},
                {x(-1),y(46)},{x(4),y(24)},{x(16),y(7)}};
            PolyBezierTo(dc,side,6);
            CloseFigure(dc);
            for(int eye:{34,66}) Ellipse(dc,x(eye-9),y(33),x(eye+9),y(54));
            EndPath(dc);
            FillPath(dc);
            RestoreDC(dc,saved);
        }
        if (!picture && imageIndex==3)
        {
            static HFONT gear=CreateFontW(-44,0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,ANTIALIASED_QUALITY,0,L"Segoe MDL2 Assets");
            auto prev=SelectObject(dc,gear);
            ShadowText(dc,L"\xE713",RECT{r.left+26,r.top+8,r.left+88,bottom-45},DT_LEFT|DT_BOTTOM|DT_SINGLELINE);
            SelectObject(dc,prev);
        }
        if (!picture && imageIndex==2)
        {
            static const Image mpBrand=LogoResource(72,180);
            int side=std::min(h+10,180);
            BrandImage(dc,mpBrand,r.left+side/2+8,r.top+h/2,side);
        }
        else ShadowText(dc, label, RECT{ r.left + 26, r.top, r.right - 20, bottom }, DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
        if (!sub.empty())
        {
            const int tw = TextWidth(dc, g_font.normal, sub);
            SelectObject(dc, g_font.normal);
            ShadowText(dc, sub, RECT{ r.left + 26, r.bottom - 54, r.left + 26 + tw + 8, r.bottom - 22 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(225, 218, 236));
        }
        // An accent under the label of the selected tile.
        if (picture && a.hover > 0.01f)
        {
            const int y = r.bottom - (sub.empty() ? 12 : 60);
            BoxShape(dc, RECT{ r.left + 26, y, r.left + 26 + static_cast<int>(70 * a.hover), y + 4 }, 0, kPink, kPurple, 255, 255);
        }
        layer.End(kTileRadius);
        dc = out;
        if (a.hover > 0.01f)
        {
            BoxShape(dc, r, kTileRadius, RGB(64,225,249), kPink, static_cast<BYTE>(255 * a.hover), static_cast<BYTE>(255 * a.hover), false, 3);
            BoxOutline(dc, RECT{ r.left + 3, r.top + 3, r.right - 3, r.bottom - 3 }, kTileRadius-3, kWhite, static_cast<BYTE>(110 * a.hover), 1);
        }
        else BoxOutline(dc,r,kTileRadius,kWhite,86,1.4f);
    }

    // --- Keyboard (VI Launcher Settings > Keyboard): the keys of controls.ini ---------------------
    // VIEngine reads Content\controls.ini (then Content\data\7952987A\, then the runner's folder): the
    // launcher reads and writes the first of them that exists, else Content\controls.ini. Its F10
    // Controls tab edits the same file. "profile = classic" (the default, or no file) is the Classic PC
    // layout; a key changed here writes the whole layout once and makes it "custom", as F10 does.
    struct KeyBind { const char* key; const wchar_t* en; const wchar_t* fr; };
    const KeyBind kKeyBinds[] = {
        { "move_up", L"Move forward", L"Avancer" },
        { "move_down", L"Move back", L"Reculer" },
        { "move_left", L"Move left", L"Aller à gauche" },
        { "move_right", L"Move right", L"Aller à droite" },
        { "crouch", L"Run", L"Courir" },
        { "walk", L"Walk", L"Marcher" },
        { "sprint", L"Jump / Handbrake", L"Sauter / Frein à main" },
        { "reload", L"Crouch / Back", L"S'accroupir / Retour" },
        { "jump", L"Melee", L"Corps à corps" },
        { "enter_vehicle", L"Enter vehicle / Interact", L"Monter en véhicule / Interagir" },
        { "aim_key", L"Aim (key)", L"Viser (touche)" },
        { "shoot_key", L"Shoot (key)", L"Tirer (touche)" },
        { "weapon_wheel", L"Weapon wheel", L"Roue des armes" },
        { "cover", L"Cover", L"Se mettre à couvert" },
        { "look_behind", L"Look behind", L"Regarder derrière" },
        { "focus", L"Focus", L"Concentration" },
        { "view", L"Change view", L"Changer de vue" },
        { "dpad_up", L"Phone (D-pad up)", L"Téléphone (croix haut)" },
        { "horn", L"Horn", L"Klaxon" },
        { "headlights", L"Headlights", L"Phares" },
        { "radio_wheel", L"Radio", L"Radio" },
        { "pause", L"Pause", L"Pause" },
        { "map", L"Map", L"Carte" },
    };
    constexpr std::size_t kKeyBindCount = sizeof(kKeyBinds) / sizeof(kKeyBinds[0]);
    // VIEngine's Classic PC layout (CLASSIC_PRESET in its gameinput\mouse.rs): written whole on the first change.
    const std::pair<const char*, const char*> kClassicKeys[] = {
        { "move_up", "W" }, { "move_down", "S" }, { "move_left", "A" }, { "move_right", "D" }, { "walk", "G" },
        { "sprint", "SPACE" }, { "jump", "B" }, { "crouch", "SHIFT" }, { "reload", "CTRL" }, { "enter_vehicle", "F, E" },
        { "interact", "none" }, { "weapon_wheel", "TAB" }, { "cover", "Q, MOUSE3" }, { "look_behind", "C" }, { "focus", "CAPSLOCK" },
        { "confirm", "ENTER" }, { "cancel", "BACKSPACE" }, { "view", "V, M" }, { "menu", "ESC" }, { "pause", "P" }, { "map", "none" },
        { "dpad_up", "UP, T" }, { "dpad_down", "DOWN" }, { "dpad_left", "LEFT" }, { "dpad_right", "RIGHT" }, { "aim_key", "Z" },
        { "shoot_key", "X" }, { "handbrake", "SPACE" }, { "right_stick_mouse", "ALT" }, { "horn", "G" }, { "radio_wheel", "Q" },
        { "headlights", "H" }, { "left_stick_drag", "MOUSE4" }, { "right_stick_drag", "R, MOUSE5" },
        { "flight_throttle_up", "W, NUMADD" }, { "flight_throttle_down", "S, NUMSUBTRACT" }, { "flight_yaw_left", "A, NUM7" },
        { "flight_yaw_right", "D, NUM9" }, { "flight_pitch_down", "NUM8, I" }, { "flight_pitch_up", "NUM5, K" },
        { "flight_roll_left", "NUM4, J" }, { "flight_roll_right", "NUM6, L" }, { "flight_fire", "SPACE, NUM0" }, { "flight_gear", "G" },
    };
    std::vector<std::string> g_ctlLines;   // controls.ini, each line without its ending
    fs::path g_ctlPath;
    int g_capture = -1;                     // the Keyboard row waiting for a key (index in kKeyBinds), -1 none
    constexpr int kVoiceCapture = 1000;     // g_capture: the push-to-talk row waits for a key
    bool g_swallowUp = false;               // a mouse button just taken as a key: its button-up does nothing

    fs::path ControlsFile()
    {
        std::error_code ec;
        for (const fs::path& p : { g_content / L"controls.ini", g_content / L"data" / L"7952987A" / L"controls.ini", BinDir() / L"controls.ini" })
            if (fs::exists(p, ec))
                return p;
        return g_content / L"Data/7952987A/controls.ini";
    }

    std::string LowerAscii(std::string t)
    {
        for (char& c : t)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return t;
    }

    // The line of `key` (aliases aside: the launcher writes the canonical names), or -1.
    int ControlLine(const std::string& key)
    {
        for (std::size_t i = 0; i < g_ctlLines.size(); ++i)
        {
            std::string code = g_ctlLines[i].substr(0, g_ctlLines[i].find_first_of(";#"));
            const auto eq = code.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = code.substr(0, eq);
            k.erase(0, k.find_first_not_of(" \t\xEF\xBB\xBF"));
            k.erase(k.find_last_not_of(" \t") + 1);
            if (LowerAscii(k) == key)
                return static_cast<int>(i);
        }
        return -1;
    }

    std::string ControlValue(const std::string& key)
    {
        const int i = ControlLine(key);
        if (i < 0)
            return {};
        std::string v = g_ctlLines[i].substr(g_ctlLines[i].find('=') + 1);
        v = v.substr(0, v.find_first_of(";#"));
        v.erase(0, v.find_first_not_of(" \t"));
        v.erase(v.find_last_not_of(" \t") + 1);
        return v;
    }

    void SetControl(const std::string& key, const std::string& value)
    {
        const std::string line = key + " = " + value;
        if (const int i = ControlLine(key); i >= 0)
            g_ctlLines[i] = line;
        else
            g_ctlLines.push_back(line);
    }

    void LoadControls()
    {
        g_ctlPath = ControlsFile();
        g_ctlLines.clear();
        std::ifstream in(g_ctlPath, std::ios::binary);
        for (std::string line; std::getline(in, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            g_ctlLines.push_back(line);
        }
    }

    std::string ControlProfile() { return LowerAscii(ControlValue("profile")); }

    // The key shown for a row: the file's, else (Classic PC, the default) the layout's.
    std::wstring BindText(std::size_t b)
    {
        std::string v = ControlValue(kKeyBinds[b].key);
        if (v.empty() && ControlProfile() != "modern")
            for (const auto& [k, d] : kClassicKeys)
                if (kKeyBinds[b].key == std::string(k))
                    v = d;
        if (v.empty())
            return T(L"Game default", L"Par défaut du jeu");
        if (LowerAscii(v) == "none")
            return T(L"None", L"Aucune");
        std::wstring w = Widen(v);
        CharUpperBuffW(w.data(), static_cast<DWORD>(w.size()));
        return w;
    }

    // A key's name as VIEngine reads it (its parse_vk), or "" for one it does not take.
    std::string VkName(UINT vk)
    {
        if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
            return std::string(1, static_cast<char>(vk));
        if (vk >= VK_F1 && vk <= VK_F12)
            return "F" + std::to_string(vk - VK_F1 + 1);
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
            return "NUM" + std::to_string(vk - VK_NUMPAD0);
        switch (vk)
        {
        case VK_LBUTTON: return "MOUSE1";
        case VK_RBUTTON: return "MOUSE2";
        case VK_MBUTTON: return "MOUSE3";
        case VK_XBUTTON1: return "MOUSE4";
        case VK_XBUTTON2: return "MOUSE5";
        case VK_SPACE: return "SPACE";
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return "SHIFT";
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return "CTRL";
        case VK_MENU: case VK_LMENU: case VK_RMENU: return "ALT";
        case VK_TAB: return "TAB";
        case VK_RETURN: return "ENTER";
        case VK_BACK: return "BACKSPACE";
        case VK_UP: return "UP";
        case VK_DOWN: return "DOWN";
        case VK_LEFT: return "LEFT";
        case VK_RIGHT: return "RIGHT";
        case VK_CAPITAL: return "CAPSLOCK";
        case VK_INSERT: return "INSERT";
        case VK_DELETE: return "DELETE";
        case VK_HOME: return "HOME";
        case VK_END: return "END";
        case VK_PRIOR: return "PAGEUP";
        case VK_NEXT: return "PAGEDOWN";
        case VK_MULTIPLY: return "NUMMULTIPLY";
        case VK_ADD: return "NUMADD";
        case VK_SUBTRACT: return "NUMSUBTRACT";
        case VK_DECIMAL: return "NUMDECIMAL";
        case VK_DIVIDE: return "NUMDIVIDE";
        case VK_OEM_MINUS: return "MINUS";
        case VK_OEM_PLUS: return "EQUALS";
        case VK_OEM_COMMA: return "COMMA";
        case VK_OEM_PERIOD: return "PERIOD";
        case VK_OEM_2: return "SLASH";
        case VK_OEM_1: return "SEMICOLON";
        case VK_OEM_4: return "LBRACKET";
        case VK_OEM_6: return "RBRACKET";
        case VK_OEM_5: return "BACKSLASH";
        case VK_OEM_3: return "GRAVE";
        case VK_OEM_7: return "APOSTROPHE";
        default: return {};
        }
    }

    // Sets a row's key: the first change from a preset writes the Classic PC layout whole (a preset
    // file holds no keys, and "custom" reads only the file), then the one key, and saves.
    void BindKey(std::size_t b, const std::string& name)
    {
        LoadControls();
        if (ControlProfile() != "custom")
        {
            if (ControlProfile() != "modern")
                for (const auto& [k, d] : kClassicKeys)
                    if (ControlLine(k) < 0)
                        SetControl(k, d);
            SetControl("profile", "custom");
        }
        SetControl(kKeyBinds[b].key, name);
        std::error_code ec;
        fs::create_directories(g_ctlPath.parent_path(), ec);
        std::ofstream out(g_ctlPath, std::ios::binary | std::ios::trunc);
        for (const std::string& l : g_ctlLines)
            out << l << "\r\n";
    }

    // A key or mouse button pressed while a row waits for one: the Keyboard row's, or VIMP's push-to-talk key.
    void TakeKey(int capture, UINT vk)
    {
        const std::string name = VkName(vk);
        if (name.empty())
            return;
        if (capture == kVoiceCapture)
        {
            g_voiceKey = vk;
            WritePrefs();
        }
        else if (capture >= 0)
            BindKey(static_cast<std::size_t>(capture), name);
    }

    // Back to the Classic PC layout: profile = classic, every key line of the layout taken out.
    void ResetKeys()
    {
        LoadControls();
        std::vector<std::string> keep;
        for (const std::string& l : g_ctlLines)
        {
            std::string code = l.substr(0, l.find_first_of(";#"));
            std::string k = code.substr(0, code.find('='));
            k.erase(0, k.find_first_not_of(" \t\xEF\xBB\xBF"));
            k.erase(k.find_last_not_of(" \t") + 1);
            bool bind = code.find('=') != std::string::npos && LowerAscii(k) == "profile";
            for (const auto& [ck, d] : kClassicKeys)
                bind = bind || (code.find('=') != std::string::npos && LowerAscii(k) == ck);
            if (!bind)
                keep.push_back(l);
        }
        g_ctlLines = keep;
        SetControl("profile", "classic");
        std::ofstream out(g_ctlPath, std::ios::binary | std::ios::trunc);
        for (const std::string& l : g_ctlLines)
            out << l << "\r\n";
    }

    // --- Grouped settings (Settings > Advanced) ------------------------------------------
    // One row sets several of the game's settings.ini options at once. Level 0 is the game's own
    // values (default); a mix that matches no level shows as Custom. An option the file lacks is skipped.
    struct GroupMember { const wchar_t* key; const wchar_t* v[3]; };
    struct OptionGroup
    {
        const wchar_t* labelEn; const wchar_t* labelFr;
        const wchar_t* aboutEn; const wchar_t* aboutFr;
        GroupMember members[8];
        std::size_t count;
        int on;   // the level the switch turns on (a file at the other one shows On too)
    };
    const OptionGroup kGroups[] = {
        { L"Video memory saving", L"Économie de mémoire vidéo",
          L"For graphics cards that run out of video memory (VRAM). You notice it when the game stutters or textures stay blurry for a long time.\n\nOn loads lighter textures, so the picture is a little less sharp up close, but the game stays smooth. Off keeps the game's own quality.",
          L"Pour les cartes graphiques qui manquent de mémoire vidéo (VRAM). Ça se voit quand le jeu saccade ou que les textures restent floues longtemps.\n\nActivée, elle charge des textures plus légères. L'image est un peu moins nette de près, mais le jeu reste fluide. Désactivée garde la qualité du jeu.",
          { { L"texture_detail", { L"default", L"1 level down", L"2 levels down" } },
            { L"decoration_texture_shift", { L"default", L"1", L"2" } },
            { L"hair_gpu_memory_budget", { L"default", L"medium", L"low" } } },
          3, 1 },
        { L"Extra performance", L"Performances en plus",
          L"More frames per second for slower PCs, with a slightly simpler picture: fewer small details, lighter reflections on water and fog effects.\n\nOff keeps the game's own quality.",
          L"Plus d'images par seconde pour les PC moins puissants, avec une image un peu plus simple : moins de petits détails, des reflets dans l'eau et un brouillard plus légers.\n\nDésactivé garde la qualité du jeu.",
          { { L"vrs_enabled", { L"default", L"on", L"on" } },
            { L"small_cull_threshold", { L"default", L"1", L"2" } },
            { L"ssro_sample_count", { L"default", L"2", L"1" } },
            { L"water_reflection_res_x", { L"default", L"512", L"256" } },
            { L"water_reflection_res_y", { L"default", L"256", L"128" } },
            { L"lens_flares_screen_res_div_exponent", { L"default", L"1", L"2" } },
            { L"volumetrics_raymarch_resolution_unclamped", { L"default", L"off", L"off" } },
            { L"map_msaa", { L"default", L"off", L"off" } } },
          8, 2 },
    };
    constexpr std::size_t kGroupCount = sizeof(kGroups) / sizeof(kGroups[0]);

    Option* FindOption(const wchar_t* key)
    {
        for (Option& o : g_options)
            if (o.key == key)
                return &o;
        return nullptr;
    }

    // The level every present member of the group is at, or -1 (a mix: Custom).
    int GroupLevel(const OptionGroup& g)
    {
        for (int l = 0; l < 3; ++l)
        {
            bool all = true;
            for (std::size_t m = 0; m < g.count && all; ++m)
                if (const Option* o = FindOption(g.members[m].key))
                    all = o->value == g.members[m].v[l] ||
                          (l == 0 && !DefaultReal(o->key).empty() && o->value == DefaultReal(o->key));   // the same value, picked by hand
            if (all)
                return l;
        }
        return -1;
    }

    // Anti-stutter row: every texture streaming fix on (1), every one off (0), or a mix (-1).
    int EngineState()
    {
        std::size_t on = 0;
        for (std::size_t f = 0; f < kEngineFixCount; ++f)
            on += g_engineOn[f] ? 1 : 0;
        return on == kEngineFixCount ? 1 : on == 0 ? 0 : -1;
    }

    // --- Quality preset (Settings > Graphics; a player's suggestion, user's yes 2026-12-18) --------
    // Low, Medium, High in one row. High is the game's own quality ("default"); Medium and Low cap each of
    // these options at that rung (never above the game's own), and set the two groups above to their levels.
    // A mix that matches no level shows as Custom.
    const wchar_t* const kQualityKeys[] = {
        L"texture_quality", L"lighting_quality", L"directional_shadow_quality", L"local_shadow_quality", L"mirror_quality",
        L"particle_quality", L"reflection_quality", L"global_illumination_quality", L"tessellation", L"decal_quality",
        L"pom_quality", L"shadow_soft_shadows", L"tree_quality", L"volumetrics_lighting_quality", L"water_lighting_quality",
        L"timecycle_quality", L"fur_display_quality", L"subsurface_scatter_quality", L"shadow_grass_shadows", L"imposter_quality",
    };
    const wchar_t* const kLadder[] = { L"low", L"medium", L"high", L"ultra" };
    int LadderIndex(const std::wstring& v)
    {
        for (int i = 0; i < 4; ++i)
            if (v == kLadder[i])
                return i;
        return -1;
    }
    // The value of an option at preset level l (0 Low, 1 Medium, 2 High).
    std::wstring QualityValue(const Option& o, int level)
    {
        if (level >= 2)
            return L"default";
        const int own = LadderIndex(DefaultReal(o.key));
        return kLadder[own < 0 ? level : std::min(own, level)];
    }
    // The levels of the two groups (Video memory saving, Extra performance) at each preset level.
    constexpr int kQualityGroups[3][2] = { { 1, 2 }, { 0, 1 }, { 0, 0 } };
    bool SameValue(const Option& o, const std::wstring& want)
    {
        const std::wstring real = DefaultReal(o.key);
        return o.value == want || (want == L"default" && !real.empty() && o.value == real) || (o.value == L"default" && !real.empty() && real == want);
    }
    // The level every present option and group is at, or -1 (Custom).
    int QualityLevel()
    {
        for (int l = 0; l < 3; ++l)
        {
            bool all = true;
            for (const wchar_t* k : kQualityKeys)
                if (const Option* o = FindOption(k); o && all)
                    all = SameValue(*o, QualityValue(*o, l));
            for (std::size_t g = 0; g < 2 && g < kGroupCount && all; ++g)
                all = GroupLevel(kGroups[g]) == kQualityGroups[l][g];
            if (all)
                return l;
        }
        return -1;
    }
    void SetQuality(int level)
    {
        level = std::clamp(level, 0, 2);
        for (const wchar_t* k : kQualityKeys)
            if (Option* o = FindOption(k))
            {
                const std::wstring want = QualityValue(*o, level);
                if (want == L"default" || std::find(o->values.begin(), o->values.end(), want) != o->values.end() || DefaultReal(o->key) == want)
                {
                    o->value = want;
                    MergeDefault(*o);
                }
            }
        for (std::size_t g = 0; g < 2 && g < kGroupCount; ++g)
            for (std::size_t m = 0; m < kGroups[g].count; ++m)
                if (Option* o = FindOption(kGroups[g].members[m].key))
                {
                    o->value = kGroups[g].members[m].v[kQualityGroups[level][g]];
                    MergeDefault(*o);
                }
        g_iniDirty = true;
    }

    // --- Reset and shaders (Settings > Advanced; a player's suggestion, user's yes 2026-12-18) -----
    // Each asks once more before it acts: the first press asks, the second does it.
    int g_confirm = -1;   // the RowKind waiting for its second press, -1 none
    std::wstring g_confirmDone;   // what the last one did, shown on its row
    // Every option of the game's settings back to its default (the game's language stays the launcher's).
    void ResetSettings()
    {
        for (Option& o : g_options)
        {
            if (o.key == L"language")
                continue;
            o.value = o.key == L"upscaler" ? L"off" : o.key == L"upscaler_mode" ? L"performance" : L"default";
            MergeDefault(o);
        }
        g_iniDirty = true;
    }
    // The shaders and pipelines VIEngine made (Content\cache\pipelines and \shaders, its own files only): gone,
    // so the next start makes them again (a damaged cache, without reinstalling). Not while the game runs.
    bool RebuildShaders()
    {
        if (FindGamePid())
            return false;
        std::error_code ec;
        bool ok = true;
        for (const wchar_t* dir : { L"pipelines", L"shaders" })
        {
            fs::remove_all(g_content / L"cache" / dir, ec);
            ok = ok && !ec;
            ec.clear();
        }
        return ok;
    }

    // --- Settings list (VI Launcher) ---------------------------------------------------
    bool MultiplayerOnly();
    bool SoloOnly();
    std::wstring g_offlineBuildLabel;
    enum class RowKind { Discord, OfflineBuild, Header, Mode, Rate, Controls, Display, Name, Lang, Option, Fps, Bench, Logs, Music, Back, Mods, ModsFolder, Debug, NetDebug, Streamer, Engine, Group, EngineFix, Bind, KeysReset, BenchTime, VoiceKey, VoiceMic, MicVolume, VoiceOut, VoiceVolume, Quality, SettingsReset, ShaderRebuild, LauncherDisplay };
    struct Row
    {
        RowKind kind;
        std::size_t option = 0;     // index in g_options (Group: in kGroups, EngineFix: in kEngineFixes, Bind: in kKeyBinds)
        std::wstring header;
    };
    std::vector<Row> g_rows;
    std::vector<Anim> g_rowAnim;
    int g_rowFocus = 1, g_scroll = 0;
    constexpr int kRowH = 42;
    RECT g_list{}, g_track{}, g_info{};
    bool g_dragThumb = false;

    // The game's options sorted into tabs (the settings file's own sections mix them): display, frame
    // generation, gameplay, graphics, advanced (last). "" hides it: an empty one, the per-kind texture
    // distances ("all distances" sets them), the pipeline cache path.
    std::wstring TabOfOption(const Option& o)
    {
        const std::wstring& k = o.key;
        const auto has = [&](const wchar_t* part) { return k.find(part) != std::wstring::npos; };
        if (k == L"start_reason" || k == L"pipeline_cache_dir" || (k.rfind(L"texture_distance_", 0) == 0 && k != L"texture_distance_all"))
            return L"";
        // Advanced keeps the simple rows (Video memory saving / Extra performance set these at once, kGroups);
        // each option they set, and the ones few players need, stays changeable one by one in Expert.
        for (const OptionGroup& g : kGroups)
            for (std::size_t m = 0; m < g.count; ++m)
                if (k == g.members[m].key)
                    return L"expert";
        if (k == L"async_compute_enabled" || k == L"transfer_queues_enabled" || k == L"texture_upgrades_a_frame" ||
            k == L"texture_level_bias" || k == L"lens_flares")
            return L"expert";
        if (k == L"reflex" && NoDlssCard())
            return L"";   // NVIDIA cards only
        if (k == L"antilag2" && TheCard().vendor == 0x10de)
            return L"";   // AMD cards only
        // 2026-12-16 (user): frame generation sits in Graphics, HDR in Game (was Gameplay).
        if (k == L"frame_generation" || k == L"frame_generator" || k == L"reflex")
            return L"graphics";
        if (k == L"hdr" || k == L"hdr_paper_white" || k == L"hdr_peak_nits")
            return L"gameplay";
        if (k == L"sharpen_intensity")
            return L"";   // already at its 100 % by default, and no effect was found (2026-12-16, user)
        if (k == L"language")
            return L"";   // the launcher's Language sets the game's too
        // In Game, not Display (user, 2026-12-18): motion blur, the interface's place and size, brightness,
        // render scale and gamma.
        if (k == L"first_person" || k == L"damage_models_enabled" || has(L"motion_blur") || k == L"hud_placement" ||
            k == L"hud_scale" || k == L"exposure" || k == L"scaling_mode" || k == L"gamma")
            return L"gameplay";
        if (k == L"resolution" || k == L"frame_rate" || k == L"desired_fps" || k == L"sync_interval" || has(L"upscaler"))
            return L"display";
        if (k == L"async_compute_enabled" || k == L"transfer_queues_enabled" || k == L"nvapi_cvv" || k == L"keep_graphics_pipelines" ||
            k == L"texture_level_bias" || k == L"small_cull_threshold" || k == L"vrs_enabled" || k == L"hair_gpu_memory_budget" ||
            k == L"texture_upgrades_a_frame" || has(L"lens_flares") || k == L"ssro_sample_count" || has(L"water_reflection_res") ||
            has(L"raymarch") || k == L"map_msaa" || k == L"decoration_texture_shift" || k == L"texture_detail")
            return L"advanced";
        if (o.section == L"layer")
            return L"advanced";
        return L"graphics";
    }

    std::vector<Row> g_allRows;   // every tab's rows (each tab starts with its header); g_rows: the tab shown
    int g_tab = 0;

    void ShowTab(int tab)
    {
        std::vector<int> heads;
        for (int i = 0; i < static_cast<int>(g_allRows.size()); ++i)
            if (g_allRows[i].kind == RowKind::Header)
                heads.push_back(i);
        if (heads.empty())
            return;
        g_tab = (tab % static_cast<int>(heads.size()) + static_cast<int>(heads.size())) % static_cast<int>(heads.size());
        const int from = heads[g_tab], to = g_tab + 1 < static_cast<int>(heads.size()) ? heads[g_tab + 1] : static_cast<int>(g_allRows.size());
        g_rows.assign(g_allRows.begin() + from, g_allRows.begin() + to);
        g_rowAnim.assign(g_rows.size(), Anim{});
        g_rowFocus = g_rows.size() > 1 ? 1 : 0;
        g_scroll = 0;
    }

    int TabCount()
    {
        int n = 0;
        for (const Row& r : g_allRows)
            n += r.kind == RowKind::Header ? 1 : 0;
        return n;
    }

    std::wstring TabName(int tab)
    {
        int n = 0;
        for (const Row& r : g_allRows)
            if (r.kind == RowKind::Header && n++ == tab)
                return r.header;
        return L"";
    }

    // Reset all settings / Make the shaders again: the first press asks, the second does it.
    void ConfirmRow(HWND hwnd, RowKind k)
    {
        if (g_confirm != static_cast<int>(k))
        {
            g_confirm = static_cast<int>(k);
            g_confirmDone.clear();
        }
        else
        {
            g_confirm = -1;
            if (k == RowKind::SettingsReset)
            {
                ResetSettings();
                SaveSettingsIni();
                g_confirmDone = T(L"Every setting is back to its default.", L"Tous les réglages sont revenus par défaut.");
            }
            else if (RebuildShaders())
                g_confirmDone = T(L"Done: the next start makes the shaders again (it takes a while).",
                                  L"C'est fait : le prochain lancement refait les shaders (ça prend un moment).");
            else
                g_confirmDone = T(L"Close the game first, then try again.", L"Fermez d'abord le jeu, puis réessayez.");
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void BuildRows()
    {
        std::vector<Row>& rows = g_allRows;
        rows.clear();
        if (IsMp())
        {
            // VIMP's own tab first: its window (the game's display follows it), the player, sound, language.
            rows.push_back({ RowKind::Header, 0, L"vimp" });
            rows.push_back({ RowKind::Name });
            rows.push_back({ RowKind::Controls });
            rows.push_back({ RowKind::Music });
            rows.push_back({ RowKind::Lang });
            rows.push_back({ RowKind::Streamer });
            if (MultiplayerOnly()) rows.push_back({ RowKind::OfflineBuild });
            // Voice chat: the push-to-talk key, the microphone and the output, their volumes.
            rows.push_back({ RowKind::Header, 0, L"voice" });
            rows.push_back({ RowKind::VoiceKey });
            rows.push_back({ RowKind::VoiceMic });
            rows.push_back({ RowKind::MicVolume });
            rows.push_back({ RowKind::VoiceOut });
            rows.push_back({ RowKind::VoiceVolume });
        }
        else
        {
            rows.push_back({ RowKind::Header, 0, L"launcher" });
            rows.push_back({ RowKind::Mode });
            rows.push_back({ RowKind::Controls });
            rows.push_back({ RowKind::Bench });
            rows.push_back({ RowKind::BenchTime });
            rows.push_back({ RowKind::Music });
            rows.push_back({ RowKind::Lang });
            rows.push_back({ RowKind::Discord });
        }
        // Keyboard: VIEngine's keys (controls.ini), one row each, and back to the default layout. The same file
        // for both launchers.
        LoadControls();
        rows.push_back({ RowKind::Header, 0, L"keyboard" });
        for (std::size_t b = 0; b < kKeyBindCount; ++b)
            rows.push_back({ RowKind::Bind, b });
        rows.push_back({ RowKind::KeysReset });
        for (const wchar_t* tab : { L"display", L"gameplay", L"graphics", L"advanced", L"expert" })
        {
            rows.push_back({ RowKind::Header, 0, tab });
            if (std::wstring(tab) == L"display")
            {
                if (IsMp())
                {
                    rows.push_back({ RowKind::Display });           // the game's
                    rows.push_back({ RowKind::LauncherDisplay });   // VIMP's own window
                    rows.push_back({ RowKind::Mode });
                }
                rows.push_back({ RowKind::Rate });
                if (!IsMp())
                {
                    rows.push_back({ RowKind::Display });
                    rows.push_back({ RowKind::LauncherDisplay });
                }
                rows.push_back({ RowKind::Fps });
            }
            if (std::wstring(tab) == L"graphics")
                rows.push_back({ RowKind::Quality });
            if (std::wstring(tab) == L"advanced")
            {
                if (!IsMp())
                {
                    rows.push_back({ RowKind::Mods });
                    rows.push_back({ RowKind::ModsFolder });
                }
                rows.push_back({ RowKind::Debug });
                if (IsMp())
                    rows.push_back({ RowKind::NetDebug });
                rows.push_back({ RowKind::Logs });
                rows.push_back({ RowKind::SettingsReset });
                rows.push_back({ RowKind::ShaderRebuild });
                for (std::size_t g = 0; g < kGroupCount; ++g)
                    rows.push_back({ RowKind::Group, g });
            }
            for (std::size_t i = 0; i < g_options.size(); ++i)
                if (TabOfOption(g_options[i]) == tab)
                    rows.push_back({ RowKind::Option, i });
        }
        ShowTab(g_tab);
    }

    void ApplyMpDisplay(HWND hwnd);

    std::wstring HeaderText(const std::wstring& h)
    {
        if (h == L"vimp")
            return IsMp() ? std::wstring(L"VIMP") : std::wstring(T(L"MULTIPLAYER", L"MULTIJOUEUR"));
        if (h == L"game")
            return T(L"GAME", L"JEU");
        if (h == L"launcher")
            return T(L"LAUNCHER", L"LAUNCHER");
        if (h == L"picture")
            return T(L"PICTURE", L"IMAGE");
        if (h == L"advanced")
            return T(L"ADVANCED", L"AVANCÉ");
        if (h == L"keyboard")
            return T(L"KEYBOARD", L"CLAVIER");
        if (h == L"voice")
            return T(L"VOICE", L"VOIX");
        if (h == L"expert")
            return T(L"EXPERT", L"EXPERT");
        if (h == L"untested")
            return T(L"ADVANCED SETTINGS", L"PARAMÈTRES AVANCÉS");
        if (h == L"display")
            return T(L"DISPLAY", L"AFFICHAGE");
        if (h == L"framegen")
            return T(L"FRAME GENERATION", L"GÉNÉRATION D'IMAGES");
        if (h == L"gameplay")
            return T(L"GAME", L"JEU");
        if (h == L"graphics")
            return T(L"GRAPHICS", L"GRAPHISMES");
        std::wstring u = h;
        CharUpperBuffW(u.data(), static_cast<DWORD>(u.size()));
        return u;
    }

    std::wstring RowLabel(const Row& r)
    {
        switch (r.kind)
        {
        case RowKind::Header: return HeaderText(r.header);
        case RowKind::Mode: return T(L"Mode", L"Mode");
        case RowKind::Rate: return T(L"Frame rate", L"Images par seconde");
        case RowKind::Name: return T(L"Player name", L"Nom du joueur");
        case RowKind::Controls: return T(L"Controls", L"Contrôles");
        case RowKind::Display: return T(L"Display", L"Affichage");
        case RowKind::Lang: return T(L"Language", L"Langue");
        case RowKind::Discord: return T(L"Show on Discord", L"Afficher sur Discord");
        case RowKind::Fps: return T(L"Show FPS", L"Afficher les FPS");
        case RowKind::OfflineBuild: return T(L"Offline build", L"Portage hors ligne");
        case RowKind::Streamer: return T(L"Streamer mode", L"Mode streamer");
        case RowKind::Music: return T(L"Shader compilation music", L"Musique de compilation des shaders");
        case RowKind::VoiceKey: return T(L"Push-to-talk key", L"Touche push-to-talk");
        case RowKind::VoiceMic: return T(L"Microphone", L"Micro");
        case RowKind::MicVolume: return T(L"Microphone volume", L"Volume du micro");
        case RowKind::VoiceOut: return T(L"Voice output", L"Sortie de la voix");
        case RowKind::VoiceVolume: return T(L"Voice volume", L"Volume des voix");
        case RowKind::Bench: return T(L"Benchmark  \x25B8", L"Benchmark  \x25B8");
        case RowKind::BenchTime: return T(L"Benchmark length", L"Durée du benchmark");
        case RowKind::Logs: return T(L"Logs", L"Journaux (logs)");
        case RowKind::Mods: return T(L"Mods (solo)", L"Mods (solo)");
        case RowKind::ModsFolder: return T(L"Open the mods folder  \x25B8", L"Ouvrir le dossier des mods  \x25B8");
        case RowKind::Debug: return T(L"Debug mode (profiler)", L"Mode debug (profileur)");
        case RowKind::NetDebug: return T(L"Network debug", L"Débogage réseau");
        case RowKind::Back: return T(L"Back", L"Retour");
        case RowKind::Engine: return T(L"Anti-stutter", L"Anti-saccades");
        case RowKind::Group: return T(kGroups[r.option].labelEn, kGroups[r.option].labelFr);
        case RowKind::EngineFix: return T(kEngineFixes[r.option].labelEn, kEngineFixes[r.option].labelFr);
        case RowKind::Bind: return T(kKeyBinds[r.option].en, kKeyBinds[r.option].fr);
        case RowKind::KeysReset: return T(L"Default configuration  \x25B8", L"Configuration par défaut  \x25B8");
        case RowKind::Quality: return T(L"Graphics quality", L"Qualité graphique");
        case RowKind::LauncherDisplay: return T(L"Launcher window", L"Fenêtre du launcher");
        case RowKind::SettingsReset:
            if (g_confirm == static_cast<int>(RowKind::SettingsReset))
                return T(L"Press again to reset every setting  \x25B8", L"Appuyez encore pour tout remettre par défaut  \x25B8");
            return T(L"Reset all settings  \x25B8", L"Remettre tous les réglages par défaut  \x25B8");
        case RowKind::ShaderRebuild:
            if (g_confirm == static_cast<int>(RowKind::ShaderRebuild))
                return T(L"Press again to rebuild the shader cache  \x25B8", L"Appuyez encore pour recompiler le cache des shaders  \x25B8");
            return T(L"Rebuild the shader cache  \x25B8", L"Recompiler le cache des shaders  \x25B8");
        case RowKind::Option:
        {
            const Option& o = g_options[r.option];
            if (g_lang == 2)
                if (const RuOption* ru = RussianOption(o.key))
                    return ru->label;
            if (const OurText* t = Ours(o.key))
                return T(t->labelEn, t->labelFr);
            if (g_lang == 1)
                if (const FrText* f = French(o.key); f && *f->label)
                    return f->label;
            return o.label;
        }
        }
        return {};
    }

    std::wstring RowDescription(const Row& r)
    {
        switch (r.kind)
        {
        case RowKind::Mode:
            return T(L"Quality: the sharpest picture, with more detail in the distance and richer effects. It asks a lot from your PC: expect clearly fewer frames per second. For powerful graphics cards.\n\nPerformance: a lighter picture that keeps the game smooth and stable. Recommended for most PCs.",
                     L"Qualité : l'image la plus nette, avec plus de détails au loin et des effets plus riches. Elle demande beaucoup à votre PC : attendez-vous à nettement moins d'images par seconde. Pour les cartes graphiques puissantes.\n\nPerformance : une image plus légère qui garde le jeu fluide et stable. Recommandé pour la plupart des PC.");
        case RowKind::Rate: return T(L"Frame rate cap: 30, 40 or 60 frames per second.", L"Limite d'images par seconde : 30, 40 ou 60.");
        case RowKind::Name:
            return T(L"Name shown to other players in VIMP.\n\nUp to 20 letters, digits, spaces, _ or -. Type it when this row is selected.",
                     L"Nom affiché aux autres joueurs dans VIMP.\n\n20 lettres, chiffres, espaces, _ ou - au maximum. Saisissez-le quand cette ligne est sélectionnée.");
        case RowKind::Controls:
            return T(L"Controller: you play with a controller only. The mouse is never captured, so it cannot take over.\n\nKeyboard and mouse: you play with keyboard and mouse, and the keys are shown on screen.\n\nAutomatic: keyboard and mouse until you use a controller.",
                     L"Manette : vous jouez uniquement à la manette. La souris n'est jamais capturée, elle ne peut donc pas prendre la main.\n\nClavier et souris : vous jouez au clavier et à la souris, avec les touches affichées à l'écran.\n\nAutomatique : clavier et souris jusqu'à ce que vous utilisiez une manette.");
        case RowKind::Display:
            return T(L"How the game is shown: full screen (a borderless window over the whole screen), in a window, or borderless in its window size.",
                     L"Comment le jeu s'affiche : plein écran (une fenêtre sans bordure sur tout l'écran), en fenêtre, ou sans bordure à la taille de sa fenêtre.");
        case RowKind::Lang: return T(L"Language of the launcher and of the game (menus, subtitles, interface).",
                                     L"Langue du launcher et du jeu (menus, sous-titres, interface).");
        case RowKind::Music:
            return T(L"Volume of the music played while the game loads (0: no music).", L"Volume de la musique jouée pendant le chargement du jeu (0 : pas de musique).");
        case RowKind::VoiceKey:
            return T(L"Hold this key in the game to talk to the players near you. Click the row, then press a key or a mouse button (Esc: keep the current one).",
                     L"Maintenez cette touche en jeu pour parler aux joueurs proches. Cliquez sur la ligne, puis appuyez sur une touche ou un bouton de la souris (Échap : garder l'actuelle).");
        case RowKind::VoiceMic:
            return T(L"The microphone used for voice chat. Windows default: the one chosen in Windows' sound settings.",
                     L"Le micro utilisé pour le chat vocal. Défaut de Windows : celui choisi dans les paramètres de son de Windows.");
        case RowKind::MicVolume:
            return T(L"How loud the others hear you, from 0 to 200 % (100 %: as the microphone records).",
                     L"Le volume auquel les autres vous entendent, de 0 à 200 % (100 % : tel que le micro l'enregistre).");
        case RowKind::VoiceOut:
            return T(L"Where the other players' voices are played (headset, speakers...). Windows default: the device chosen in Windows.",
                     L"Où les voix des autres joueurs sont jouées (casque, enceintes...). Défaut de Windows : l'appareil choisi dans Windows.");
        case RowKind::VoiceVolume:
            return T(L"How loud you hear the other players (0: muted).", L"Le volume auquel vous entendez les autres joueurs (0 : coupé).");
        case RowKind::Bench:
            return T(L"Measures your PC in the game: it launches the game, you play normally for the time chosen in Benchmark length, the game closes by itself and the results are shown (average, minimum and maximum FPS, 1% low, frame time, GPU, VRAM, CPU and RAM use). Saved in Content\\data\\benchmark.",
                     L"Mesure les performances de votre PC : le jeu se lance, vous jouez normalement pendant la durée choisie dans Durée du benchmark, le jeu se ferme tout seul et les résultats s'affichent (FPS moyens, minimum et maximum, 1 % low, temps par image, utilisation GPU, VRAM, CPU et RAM). Enregistré dans Content\\data\\benchmark.");
        case RowKind::BenchTime:
            return T(L"How long the benchmark measures once you are in the game world: 1, 2, 4 or 8 minutes. Longer gives steadier figures (more places and situations in the measure).",
                     L"Combien de temps le benchmark mesure une fois dans le monde du jeu : 1, 2, 4 ou 8 minutes. Plus long donne des chiffres plus fiables (plus d'endroits et de situations mesurés).");
        case RowKind::Discord:
            return T(L"Shows \"VI-Single Player\" on your Discord profile while you play in solo. The Discord app must be open on this PC. Nothing to link and no permission to give.",
                     L"Affiche « VI-Single Player » sur votre profil Discord pendant que vous jouez en solo. L'application Discord doit être ouverte sur ce PC. Rien à lier, aucune autorisation à donner.");
        case RowKind::Fps:
            return T(L"Shows the frame rate in the top right corner of the game: FPS, frame time (ms) and 1 % low.",
                     L"Affiche les images par seconde en haut à droite du jeu : FPS, temps par image (ms) et 1 % low.");
        case RowKind::Mods:
            return T(L"Loads the mods of Content\\mods in solo (VIEngine): script mods in Content\\mods\\<ModName>\\ and native .dll / .asi files. Multiplayer never loads them. Off: the game starts without any mod.",
                     L"Charge les mods de Content\\mods en solo (VIEngine) : mods script dans Content\\mods\\<NomDuMod>\\ et fichiers .dll / .asi natifs. Le multijoueur ne les charge jamais. Désactivé : le jeu démarre sans aucun mod.");
        case RowKind::ModsFolder:
            return T(L"Opens Content\\mods. README.txt explains how to install a mod, and _ExampleMod is an example mod with its source code.",
                     L"Ouvrez Content\\mods. README.txt explique comment installer un mod, et _ExampleMod est un mod d'exemple avec son code source.");
        case RowKind::Debug:
            return T(L"For testing and troubleshooting. In the game, a log window at the bottom left shows every event as it happens (connection, players, sync, mods, errors). The full performance panel at the top right shows frame times and the use of the graphics card and memory. The log files are written too.",
                     L"Pour les tests et le dépannage. En jeu, une fenêtre de journal en bas à gauche montre chaque événement en direct (connexion, joueurs, synchronisation, mods, erreurs). Le panneau de performances complet en haut à droite montre les temps d'image et l'utilisation de la carte graphique et de la mémoire. Les fichiers journaux sont aussi écrits.");
        case RowKind::NetDebug:
            return T(L"Writes what goes between your game and the server in the in-game console (F2): each message, and the totals of every second.\n\nFor testing. It takes effect the next time you join a server.",
                     L"Écrit ce qui passe entre votre jeu et le serveur dans la console en jeu (F2) : chaque message, et les totaux de chaque seconde.\n\nPour les tests. Prend effet à la prochaine connexion à un serveur.");
        case RowKind::Streamer:
            return T(L"Hides your Discord name in VIMP (Home, Profile and the top right), for streams and videos.",
                     L"Cache votre nom Discord dans VIMP (Accueil, Profil et en haut à droite), pour les streams et les vidéos.");
        case RowKind::Logs:
            return T(L"Write diagnostic and crash logs. When both logging and the profiler are off, the engine writes no logs.",
                     L"Enregistre les diagnostics et les rapports de plantage. Lorsque les journaux et le profileur sont désactivés, le moteur n’écrit aucun journal.");
        case RowKind::OfflineBuild:
            return T(L"Choose a different offline build. Online sessions always use VIEngine.",
                     L"Choisissez un autre portage pour le jeu hors ligne. Les sessions en ligne utilisent toujours VIEngine.");
        case RowKind::Back: return T(L"Back to the main menu.", L"Retour au menu principal.");
        case RowKind::Engine:
            return T(L"Fewer stutters when you aim, in gunfights and when many textures load at once (phone, fast driving, new area). The game prepares and loads textures in the background instead of in the middle of a frame.\n\nOn by default. Turn it off only if the game has problems since this update. Applied at the next start.",
                     L"Moins de saccades quand vous visez, en fusillade et quand beaucoup de textures arrivent d'un coup (téléphone, conduite rapide, nouvelle zone). Le jeu prépare et charge les textures en arrière-plan au lieu de le faire au milieu d'une image.\n\nActivé par défaut. À désactiver seulement si le jeu pose problème depuis cette mise à jour. Appliqué au prochain lancement.");
        case RowKind::Group:
            return T(kGroups[r.option].aboutEn, kGroups[r.option].aboutFr);
        case RowKind::Bind:
            return T(L"Click the row, or press Enter, then press the new key (a mouse button works too: right, middle and side buttons). Esc cancels.\n\nThe game reads these keys at its next start.",
                     L"Cliquez sur la ligne, ou appuyez sur Entrée, puis appuyez sur la nouvelle touche (un bouton de la souris marche aussi : droit, molette et boutons latéraux). Échap annule.\n\nLe jeu lit ces touches à son prochain lancement.");
        case RowKind::KeysReset:
            return T(L"Puts every key back to the game's default layout (Classic PC).", L"Remet toutes les touches sur la disposition par défaut du jeu (PC classique).");
        case RowKind::LauncherDisplay:
            return T(L"How this launcher opens: in a window, full screen or borderless over the whole screen. The game's own display is the row above.",
                     L"Comment ce launcher s'ouvre : en fenêtre, en plein écran ou sans bordure sur tout l'écran. L'affichage du jeu est la ligne au-dessus.");
        case RowKind::Quality:
            return T(L"Low, Medium or High in one go: lighting, shadows, textures, reflections, water, trees and effects, with Video memory saving and Extra performance (Advanced).\n\nHigh is the game's own quality. Low gives the most frames per second. Changing one of these settings by hand shows Custom.",
                     L"Bas, Moyen ou Élevé d'un coup : éclairage, ombres, textures, reflets, eau, arbres et effets, avec Économie de mémoire vidéo et Performances en plus (Avancé).\n\nÉlevé est la qualité du jeu. Bas donne le plus d'images par seconde. Changer un de ces réglages à la main affiche Personnalisé.");
        case RowKind::SettingsReset:
            return g_confirmDone.empty()
                ? T(L"Puts every game setting (display, graphics, advanced) back to its default, to try things out without fear. The language stays.\n\nPress it twice: the first press asks.",
                    L"Remet chaque réglage du jeu (affichage, graphismes, avancé) par défaut, pour essayer sans crainte. La langue reste.\n\nAppuyez deux fois : le premier appui demande confirmation.")
                : g_confirmDone;
        case RowKind::ShaderRebuild:
            return g_confirmDone.empty()
                ? T(L"If the game shows broken graphics or crashes while loading, its shader cache may be damaged. This deletes the shaders and pipelines VIEngine made (its own cache only, never the game's files): the next start makes them again, which takes a while.\n\nPress it twice: the first press asks. Not while the game runs.",
                    L"Si le jeu affiche des graphismes cassés ou plante au chargement, son cache de shaders est peut-être abîmé. Ceci supprime les shaders et pipelines faits par VIEngine (son propre cache, jamais les fichiers du jeu) : le prochain lancement les refait, ce qui prend un moment.\n\nAppuyez deux fois : le premier appui demande confirmation. Pas pendant que le jeu tourne.")
                : g_confirmDone;
        case RowKind::EngineFix:
            return std::wstring(T(kEngineFixes[r.option].aboutEn, kEngineFixes[r.option].aboutFr)) +
                   T(L"\n\nPart of Anti-stutter (Advanced). On by default.", L"\n\nFait partie d'Anti-saccades (Avancé). Activé par défaut.");
        case RowKind::Option:
        {
            const Option& o = g_options[r.option];
            if (g_lang == 2)
                if (const RuOption* ru = RussianOption(o.key))
                    return ru->about;
            if (const OurText* t = Ours(o.key))
                return T(t->aboutEn, t->aboutFr);
            if (g_lang == 1)
                if (const FrText* f = French(o.key); f && *f->about)
                    return f->about;
            return o.about + (o.effect.empty() ? L"" : L"\n\n" + o.effect);
        }
        default: return {};
        }
    }

    // The sound devices Windows has, by the names VIEngine looks them up with (waveIn / waveOut); first "" (the default).
    std::vector<std::wstring> VoiceDevices(bool mic)
    {
        std::vector<std::wstring> names{ L"" };
        const UINT n = std::min<UINT>(mic ? waveInGetNumDevs() : waveOutGetNumDevs(), 64);
        for (UINT i = 0; i < n; ++i)
        {
            if (mic)
            {
                WAVEINCAPSW caps{};
                if (waveInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR && caps.szPname[0])
                    names.push_back(caps.szPname);
            }
            else
            {
                WAVEOUTCAPSW caps{};
                if (waveOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR && caps.szPname[0])
                    names.push_back(caps.szPname);
            }
        }
        return names;
    }

    bool RowHasValue(const Row& r) { return r.kind == RowKind::VoiceMic || r.kind == RowKind::VoiceOut || r.kind == RowKind::MicVolume || r.kind == RowKind::VoiceVolume || r.kind == RowKind::Mode || r.kind == RowKind::Rate || r.kind == RowKind::Lang || r.kind == RowKind::Controls || r.kind == RowKind::Display || r.kind == RowKind::Fps || r.kind == RowKind::Discord || r.kind == RowKind::Music || r.kind == RowKind::Logs || r.kind == RowKind::Option || r.kind == RowKind::Mods || r.kind == RowKind::Debug || r.kind == RowKind::NetDebug || r.kind == RowKind::Streamer || r.kind == RowKind::Engine || r.kind == RowKind::Group || r.kind == RowKind::EngineFix || r.kind == RowKind::BenchTime || r.kind == RowKind::Quality || r.kind == RowKind::LauncherDisplay; }
    // A volume, drawn as a slider: how full it is (0..100) and the number shown.
    bool IsSlider(const Row& r) { return r.kind == RowKind::Music || r.kind == RowKind::MicVolume || r.kind == RowKind::VoiceVolume; }
    int SliderFill(const Row& r) { return r.kind == RowKind::MicVolume ? g_micVolume / 2 : r.kind == RowKind::VoiceVolume ? g_voiceVolume : g_music; }
    int SliderNumber(const Row& r) { return r.kind == RowKind::MicVolume ? g_micVolume : r.kind == RowKind::VoiceVolume ? g_voiceVolume : g_music; }

    std::wstring RowValue(const Row& r)
    {
        switch (r.kind)
        {
        case RowKind::Mode: return g_seriesS ? L"Performance" : T(L"Quality", L"Qualité");
        case RowKind::Rate: return g_rate;
        case RowKind::Display: return g_display == 1 ? T(L"Windowed", L"Fenêtre") : g_display == 2 ? T(L"Borderless", L"Sans bordure") : T(L"Full screen", L"Plein écran");
        case RowKind::LauncherDisplay:
            if (IsMp())   // VIMP keeps its own value (mp_display)
                return g_mpDisplay == 2 ? T(L"Windowed", L"Fenêtre") : g_mpDisplay == 1 ? T(L"Borderless", L"Sans bordure") : T(L"Full screen", L"Plein écran");
            return g_launcherDisplay == 1 ? T(L"Windowed", L"Fenêtre") : g_launcherDisplay == 2 ? T(L"Borderless", L"Sans bordure") : T(L"Full screen", L"Plein écran");
        case RowKind::Controls: return g_controls == 1 ? T(L"Controller", L"Manette") : g_controls == 2 ? T(L"Keyboard and mouse", L"Clavier et souris") : T(L"Automatic", L"Automatique");
        case RowKind::Lang:
        {
            static const wchar_t* names[kLangs] = { L"English", L"Français", L"Русский", L"Italiano", L"Español", L"Deutsch" };
            return names[std::clamp(g_lang, 0, kLangs - 1)];
        }
        case RowKind::Discord: return g_discord ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");
        case RowKind::Fps: return g_fps ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");
        case RowKind::Music: return g_music == 0 ? T(L"Off", L"Coupée") : std::to_wstring(g_music) + L" %";
        case RowKind::MicVolume: return std::to_wstring(g_micVolume) + L" %";
        case RowKind::VoiceVolume: return std::to_wstring(g_voiceVolume) + L" %";
        case RowKind::VoiceMic: return g_voiceMic.empty() ? T(L"Windows default", L"Défaut de Windows") : g_voiceMic;
        case RowKind::VoiceOut: return g_voiceOut.empty() ? T(L"Windows default", L"Défaut de Windows") : g_voiceOut;
        case RowKind::VoiceKey: return Widen(VkName(g_voiceKey));
        case RowKind::Logs: return g_logs ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");
        case RowKind::Mods: return g_mods ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");
        case RowKind::Debug: return g_debug ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");
        case RowKind::NetDebug: return g_netDebug ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");
        case RowKind::Streamer: return g_streamer ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");
        case RowKind::Engine:
        {
            const int e = EngineState();
            return e == 1 ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");   // a switch: a mix shows Off
        }
        case RowKind::EngineFix: return g_engineOn[r.option] ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");
        case RowKind::Group:
        {
            const OptionGroup& g = kGroups[r.option];
            const int l = GroupLevel(g);
            return l > 0 ? T(L"On", L"Activé") : T(L"Off", L"Désactivé");   // always a switch (a mix of own choices: off)
        }
        case RowKind::Name: return g_playerName;
        case RowKind::BenchTime: return std::to_wstring(g_benchMinutes) + L" min";
        case RowKind::Quality:
        {
            const int l = QualityLevel();
            return l == 0 ? T(L"Low", L"Bas") : l == 1 ? T(L"Medium", L"Moyen") : l == 2 ? T(L"High", L"Élevé") : T(L"Custom", L"Personnalisé");
        }
        case RowKind::Option:
        {
            const Option& o = g_options[r.option];
            return OptionValueText(o, o.key == L"upscaler_sharpening" && AutoSharpening() ? L"1" : o.value);
        }
        default: return {};
        }
    }

    void ChangeRow(HWND hwnd, const Row& r, int dir)
    {
        switch (r.kind)
        {
        case RowKind::Mode:
            g_seriesS = !g_seriesS;
            WritePrefs();
            WriteOptions();
            break;
        case RowKind::Rate:
        {
            static const wchar_t* rates[3] = { L"30", L"40", L"60" };
            int k = 2;
            for (int i = 0; i < 3; ++i)
                if (g_rate == rates[i])
                    k = i;
            g_rate = rates[(k + dir + 3) % 3];
            WriteOptions();
            break;
        }
        case RowKind::Display:
            g_display = (g_display + dir + 3) % 3;
            WritePrefs();
            break;
        case RowKind::LauncherDisplay:
            if (IsMp())
                g_mpDisplay = (g_mpDisplay + dir + 3) % 3;
            else
                g_launcherDisplay = (g_launcherDisplay + dir + 3) % 3;
            WritePrefs();
            ApplyMpDisplay(hwnd);
            break;
        case RowKind::Discord:
            g_discord = !g_discord;
            WritePrefs();
            break;
        case RowKind::Fps:
            g_fps = !g_fps;
            WritePrefs();
            break;
        case RowKind::BenchTime:
        {
            constexpr int n = static_cast<int>(sizeof(kBenchLengths) / sizeof(kBenchLengths[0]));
            int k = 2;
            for (int i = 0; i < n; ++i)
                if (kBenchLengths[i] == g_benchMinutes)
                    k = i;
            g_benchMinutes = kBenchLengths[(k + dir + n) % n];
            WritePrefs();
            break;
        }
        case RowKind::Streamer:
            g_streamer = !g_streamer;
            WritePrefs();
            break;
        case RowKind::Music:
            g_music = std::clamp(g_music + 25 * dir, 0, 100);
            WritePrefs();
            break;
        case RowKind::MicVolume:
            g_micVolume = std::clamp(g_micVolume + 10 * dir, 0, 200);
            WritePrefs();
            break;
        case RowKind::VoiceVolume:
            g_voiceVolume = std::clamp(g_voiceVolume + 10 * dir, 0, 100);
            WritePrefs();
            break;
        case RowKind::VoiceMic:
        case RowKind::VoiceOut:
        {
            // The next device Windows has, by name; "" is Windows' default.
            const bool mic = r.kind == RowKind::VoiceMic;
            std::wstring& chosen = mic ? g_voiceMic : g_voiceOut;
            const std::vector<std::wstring> all = VoiceDevices(mic);
            const auto at = std::find(all.begin(), all.end(), chosen);
            const int n = static_cast<int>(all.size()), k = at == all.end() ? 0 : static_cast<int>(at - all.begin());
            chosen = all[static_cast<std::size_t>((k + dir + n) % n)];
            WritePrefs();
            break;
        }
        case RowKind::Logs:
            g_logs = !g_logs;
            WritePrefs();
            break;
        case RowKind::Mods:
            g_mods = !g_mods;
            WritePrefs();
            break;
        case RowKind::Debug:
            g_debug = !g_debug;
            WritePrefs();
            break;
        case RowKind::NetDebug:
            g_netDebug = !g_netDebug;
            WritePrefs();
            break;
        case RowKind::Engine:
        {
            const bool on = EngineState() != 1;   // a mix or all off: all on
            for (bool& f : g_engineOn)
                f = on;
            WritePrefs();
            break;
        }
        case RowKind::EngineFix:
            g_engineOn[r.option] = !g_engineOn[r.option];
            WritePrefs();
            break;
        case RowKind::Group:
        {
            const OptionGroup& g = kGroups[r.option];
            const int l = GroupLevel(g);
            const int next = l > 0 ? 0 : g.on;
            for (std::size_t m = 0; m < g.count; ++m)
                if (Option* o = FindOption(g.members[m].key))
                {
                    o->value = g.members[m].v[next];
                    MergeDefault(*o);
                }
            g_iniDirty = true;
            SetTimer(hwnd, kSaveTimer, 400, nullptr);
            break;
        }
        case RowKind::Controls:
            g_controls = (g_controls + dir + 3) % 3;
            WritePrefs();
            break;
        case RowKind::Quality:
        {
            const int l = QualityLevel();
            SetQuality(l < 0 ? (dir > 0 ? 2 : 0) : (l + dir + 3) % 3);
            SetTimer(hwnd, kSaveTimer, 400, nullptr);
            break;
        }
        case RowKind::Lang:
            g_lang = (g_lang + dir + kLangs) % kLangs;   // English, French, Russian, Italian, Spanish, German
            WritePrefs();
            g_status.clear();
            // The game in the same language (its settings file: solo's or VIMP's).
            for (Option& o : g_options)
                if (o.key == L"language")
                {
                    static const wchar_t* codes[kLangs] = { L"en", L"fr", L"ru", L"it", L"es", L"de" };
                    o.value = codes[std::clamp(g_lang, 0, kLangs - 1)];
                    SaveSettingsIni();
                }
            break;
        case RowKind::Option:
        {
            Option& o = g_options[r.option];
            if (o.values.empty() || OptionLocked(o))   // upscaler off: its quality and sharpening wait
                break;
            const std::vector<std::wstring> shown = ShownValues(o);
            auto at = std::find(shown.begin(), shown.end(), o.value);
            const int n = static_cast<int>(shown.size());
            const int fallback = dir > 0 && o.key == L"upscaler_mode" && UsesEngineUpscaler() ? -1 : 0;
            const int k = at == shown.end() ? fallback : static_cast<int>(at - shown.begin());
            o.value = shown[(k + dir + n) % n];
            if (o.key == L"upscaler")
                FitUpscalerMode();
            ApplyPresetOutput(o);
            g_iniDirty = true;
            SetTimer(hwnd, kSaveTimer, 400, nullptr);
            break;
        }
        default:
            break;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    int VisibleRows() { return (g_list.bottom - g_list.top) / kRowH; }
    RECT g_settingsTabs{};
    std::vector<std::pair<int, RECT>> g_tabRects;   // a section's header row, its tab

    // The section (its header row) a row is in.
    int SectionOf(int row)
    {
        for (int i = std::min(row, static_cast<int>(g_rows.size()) - 1); i >= 0; --i)
            if (g_rows[i].kind == RowKind::Header)
                return i;
        return -1;
    }
    // VIMP: the tab's header row (row 0, always first) is not drawn and takes no slot (2026-12-16: the first
    // rows ran into the card's title when scrolled).
    int RowOff() { return IsMp() ? 1 : 0; }
    int MaxScroll() { return std::max(0, static_cast<int>(g_rows.size()) - RowOff() - VisibleRows()); }

    void EnsureVisible()
    {
        if (g_rowFocus < g_scroll + 1)
            g_scroll = std::max(0, g_rowFocus - 1);
        if (g_rowFocus >= g_scroll + RowOff() + VisibleRows() - 1)
            g_scroll = g_rowFocus - RowOff() - VisibleRows() + 2;
        g_scroll = std::clamp(g_scroll, 0, MaxScroll());
    }

    void MoveRowFocus(int dir)
    {
        int i = g_rowFocus;
        do
            i = (i + dir + static_cast<int>(g_rows.size())) % static_cast<int>(g_rows.size());
        while (g_rows[i].kind == RowKind::Header);
        g_rowFocus = i;
        EnsureVisible();
    }

    void GoToSection(int header);
    // Settings: the section before / after the chosen row's, its first row chosen, its title at the top.
    void JumpSection(int dir)
    {
        ShowTab(g_tab + dir);   // one tab shown at a time: its rows only, its own scroll bar
    }
    void GoToSection(int tab)
    {
        ShowTab(tab);
    }

    RECT RowRect(int i) { i -= RowOff(); return RECT{ g_list.left, g_list.top + (i - g_scroll) * kRowH, g_list.right, g_list.top + (i - g_scroll + 1) * kRowH }; }
    RECT ValueRect(const RECT& row) { return RECT{ row.right - 300, row.top, row.right - 14, row.bottom }; }
    // The left of a value's two arrows (the < is 30 wide, the > beside it).
    int ValueArrows(const RECT& v) { return v.right - 64; }
    // A click on a slider's bar sets it where it was clicked (a click only went up, and stayed at the top:
    // the volume could not go down with the mouse, user 2026-12-18). False when the click is not on the bar.
    bool SliderClick(const Row& row, const RECT& v, int x)
    {
        const int left = v.right - 230, right = v.right - 60;   // the bar, as PaintSettings draws it
        if (x < left - 10 || x > right + 10)
            return false;
        const int share = std::clamp((x - left) * 100 / (right - left), 0, 100);
        if (row.kind == RowKind::Music)
            g_music = (share + 12) / 25 * 25;
        else if (row.kind == RowKind::MicVolume)
            g_micVolume = (share * 2 + 5) / 10 * 10;
        else if (row.kind == RowKind::VoiceVolume)
            g_voiceVolume = (share + 5) / 10 * 10;
        else
            return false;
        WritePrefs();
        return true;
    }

    int RowAt(POINT pt)
    {
        if (!PtInRect(&g_list, pt))
            return -1;
        const int i = g_scroll + RowOff() + (pt.y - g_list.top) / kRowH;
        return i >= 0 && i < static_cast<int>(g_rows.size()) && g_rows[i].kind != RowKind::Header ? i : -1;
    }

    RECT ThumbRect()
    {
        const int total = static_cast<int>(g_rows.size()) - RowOff(), vis = VisibleRows();
        const int th = g_track.bottom - g_track.top;
        if (total <= vis)
            return g_track;
        const int h = std::max(30, th * vis / total);
        const int y = g_track.top + (th - h) * g_scroll / std::max(1, MaxScroll());
        return RECT{ g_track.left, y, g_track.right, y + h };
    }

    // The value of an on / off row: a pill, pink with the knob on the right when on.
    bool IsToggle(const Row& r)
    {
        if (!RowHasValue(r) || IsSlider(r))   // a volume: 0 is "Off", but it is never a switch
            return false;
        const std::wstring v = RowValue(r);
        if (v != T(L"On", L"Activé") && v != T(L"Off", L"Désactivé"))
            return false;
        // A game option is a switch only when its two values are off and on (frame generation: off, 2x,
        // 3x, 4x stays a list, "Off" included).
        if (r.kind == RowKind::Option)
            return g_options[r.option].values.size() == 2;
        return true;
    }
    void DrawToggle(HDC dc, int right, int cy, bool on, bool dark)
    {
        if (IsMp())
        {
            // VIMP (2026-12-16 mockup): a small dark switch, a grey knob when off, pink with a white knob when on.
            const RECT pill{ right - 42, cy - 11, right, cy + 11 };
            FillBox(dc, pill, 11, on ? RGB(255, 80, 165) : RGB(52, 52, 66), 255);
            BoxOutline(dc, pill, 11, kWhite, static_cast<BYTE>(on ? 120 : 70), 1);
            const int kx = on ? pill.right - 11 : pill.left + 11;
            FillBox(dc, RECT{ kx - 8, cy - 8, kx + 8, cy + 8 }, 8, on ? RGB(255, 255, 255) : RGB(150, 150, 165), 255);
            (void)dark;
            return;
        }
        const RECT pill{ right - 60, cy - 15, right, cy + 15 };
        if (on)
            FillBox(dc, pill, 15, RGB(240, 110, 170), 255);
        else
            FillBox(dc, pill, 15, dark ? RGB(150, 140, 160) : RGB(110, 90, 130), 255);
        BoxOutline(dc, pill, 15, kWhite, static_cast<BYTE>(dark ? 60 : 90), 1);
        const int kx = on ? pill.right - 15 : pill.left + 15;
        FillBox(dc, RECT{ kx - 11, cy - 11, kx + 11, cy + 11 }, 11, RGB(255, 255, 255), 255);
    }
    void PaintSettings(HDC dc, const RECT& client)
    {
        if (!IsMp())   // VIMP: the page header says it
        {
            SelectObject(dc, g_font.play);
            ShadowText(dc, T(L"SETTINGS", L"PARAMÈTRES"), RECT{ g_list.left, 70, g_list.right, 120 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kWhite);
        }
        // The sections as tabs (LB / RB, PgUp / PgDn go from one to the next): the current one white.
        g_tabRects.clear();
        if (IsMp())
        {
            const LONG top = g_settingsTabs.top - 58, bottom = g_settingsTabs.bottom;
            Panel(dc, RECT{g_settingsTabs.left-16,top,g_settingsTabs.right+16,bottom});
            Panel(dc, RECT{g_list.left-16,top,g_track.right+12,bottom});
            Panel(dc, RECT{g_info.left-16,top,g_info.right+16,bottom});
            SectionTitle(dc,T(L"Category list",L"Catégories"),
                         RECT{g_settingsTabs.left,top+18,g_settingsTabs.right,top+38},DT_LEFT|DT_SINGLELINE);
            SectionTitle(dc,HeaderText(TabName(g_tab)),RECT{g_list.left,top+18,g_list.right,top+38},DT_LEFT|DT_SINGLELINE);
            SelectObject(dc, g_font.tab);
            int y = g_settingsTabs.top;
            const int step = std::min(44,static_cast<int>(bottom-y-12)/std::max(1,TabCount()));
            for (int t = 0; t < TabCount(); ++t)
            {
                const RECT r{ g_settingsTabs.left, y, g_settingsTabs.right, y + step - 4 };
                const bool on = t == g_tab, hot = PtInRect(&r, g_mouse) != 0;
                if (on) Halo(dc,r,8,9,90);
                BoxShape(dc,r,8,on?kWhite:RGB(54,58,77),on?RGB(255,204,231):RGB(47,45,63),on?255:hot?230:190,on?255:hot?230:190);
                BoxOutline(dc,r,8,kWhite,on?175:60,1);
                PlainText(dc, HeaderText(TabName(t)), RECT{ r.left + 14, r.top, r.right - 8, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                          on ? kTabOnText : kTabText);
                g_tabRects.push_back({ t, r });
                y += step;
            }
        }
        else
        {
            const int cur = g_tab;
            SelectObject(dc, g_font.tab);
            int x = g_settingsTabs.left;
            const auto pad = [&](const wchar_t* glyph)
            {
                const int h = g_settingsTabs.bottom - g_settingsTabs.top - 10;
                x += KeyCap(dc, g_font.glyph, x, (g_settingsTabs.top + g_settingsTabs.bottom) / 2, h, glyph) + 8;
                SelectObject(dc, g_font.tab);
            };
            pad(ShoulderLabel(false));
            for (int i = 0; i < TabCount(); ++i)
            {
                const std::wstring name = HeaderText(TabName(i));
                const int w = TextWidth(dc, g_font.tab, name) + 32;
                if (x + w > g_settingsTabs.right - 50)
                    break;
                const RECT r{ x, g_settingsTabs.top, x + w, g_settingsTabs.bottom };
                const bool on = i == cur, hot = PtInRect(&r, g_mouse) != 0;
                if (on) Halo(dc,r,8,9,90);
                BoxShape(dc,r,8,on?kWhite:RGB(54,58,77),on?RGB(255,204,231):RGB(47,45,63),on?255:hot?230:190,on?255:hot?230:190);
                BoxOutline(dc,r,8,kWhite,on?175:60,1);
                PlainText(dc, name, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, on ? kTabOnText : kTabText);
                g_tabRects.push_back({ i, r });
                x += w + 8;
            }
            x += 4;
            pad(ShoulderLabel(true));
        }
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, g_list.left, g_list.top, g_list.right, g_list.bottom);
        const int last = std::min(static_cast<int>(g_rows.size()), g_scroll + RowOff() + VisibleRows() + 1);
        for (int i = g_scroll; i < last; ++i)
        {
            const Row& row = g_rows[i];
            const RECT r = RowRect(i);
            if (row.kind == RowKind::Header)
            {
                if (IsMp())
                    continue;   // the card's title says it (2026-12-16 mockups)
                SelectObject(dc, g_font.tab);
                ShadowText(dc, RowLabel(row), RECT{ r.left + 2, r.top + 6, r.right, r.bottom }, DT_LEFT | DT_BOTTOM | DT_SINGLELINE, kWhite);
                continue;
            }
            const bool sel = i == g_rowFocus;
            const float a = g_rowAnim[i].hover;
            const RECT hr{ r.left, r.top + 1, r.right, r.bottom - 1 };
            if (sel)
            {
                SelectionGlass(dc,hr);
            }
            else if (a > 0.01f)
                FillBox(dc, hr, 0, kWhite, static_cast<BYTE>(22 * a));
            if (!sel)
                BlendRect(dc, RECT{ r.left, r.bottom - 1, r.right, r.bottom }, kWhite, 40);
            const bool locked = row.kind == RowKind::Option && OptionLocked(g_options[row.option]);   // greyed out
            const COLORREF text = locked ? RGB(120, 112, 130) : sel ? kWhite : RGB(240, 232, 245);
            SelectObject(dc, g_font.row);
            const RECT v = ValueRect(r);
            // A row with a value and arrows: the label takes its own width, up to a little over half the
            // row, and the value starts after it, so a long label and a long value never overlap.
            const bool valued = RowHasValue(row) && row.kind != RowKind::OfflineBuild && row.kind != RowKind::Name && !IsSlider(row) &&
                                row.kind != RowKind::Bind && !IsToggle(row);
            const LONG labelMost = valued ? r.left + (r.right - r.left) * 52 / 100 : v.left - 10;
            const RECT lr{ r.left + 16, r.top, labelMost, r.bottom };
            const LONG labelEnd = std::min<LONG>(lr.left + TextWidth(dc, g_font.row, RowLabel(row)), lr.right);
            if (sel)
                PlainText(dc, RowLabel(row), lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, text);
            else
                ShadowText(dc, RowLabel(row), lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, text);
            const int cy = (r.top + r.bottom) / 2;
            if (row.kind == RowKind::OfflineBuild)
            {
                const auto label = g_offlineBuildLabel.empty() ? std::wstring(T(L"Choose…", L"Choisir…")) : g_offlineBuildLabel + L"  ▸";
                PlainText(dc, label, v, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, text);
            }
            else if (row.kind == RowKind::Name)
            {
                // The name as a value, right-aligned like the others; a pencil, and a caret and a thin
                // line under it while it is typed in (the row chosen).
                std::wstring name = sel ? NameWithCaret((GetTickCount64() / 500) % 2 == 0) : g_playerName;
                SelectObject(dc, g_font.row);
                const RECT val{ v.left, r.top, v.right - 40, r.bottom };
                PlainText(dc, name, val, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, text);
                SelectObject(dc, g_font.icon);
                PlainText(dc, L"\xE70F", RECT{ v.right - 34, r.top, v.right - 4, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, sel ? RGB(30, 18, 40) : kMuted);
                if (sel)
                {
                    const int nw = std::min(TextWidth(dc, g_font.row, name), static_cast<int>(val.right - val.left));
                    FillBox(dc, RECT{ val.right - nw, cy + 13, val.right, cy + 15 }, 0, RGB(240, 110, 170), 255);
                }
            }
            else if (IsSlider(row))
            {
                // A slider: the pink bar, then the number.
                if (IsMp())
                {
                    // VIMP (2026-12-16 mockup): a thin dark track, the filled part pink, a round pink knob.
                    const RECT track{ v.right - 230, cy - 3, v.right - 60, cy + 3 };
                    FillBox(dc, track, 3, kWhite, 40);
                    const int fill = (track.right - track.left) * SliderFill(row) / 100;
                    if (fill > 3)
                        BoxShape(dc, RECT{ track.left, track.top, track.left + fill, track.bottom }, 3, RGB(255, 120, 200), RGB(255, 60, 150), 255, 255);
                    const int kx = track.left + fill;
                    Halo(dc, RECT{ kx - 8, cy - 8, kx + 8, cy + 8 }, 8, 5, 90, RGB(255, 90, 170), RGB(255, 90, 170));
                    FillBox(dc, RECT{ kx - 8, cy - 8, kx + 8, cy + 8 }, 8, RGB(255, 90, 170), 255);
                    BoxOutline(dc, RECT{ kx - 8, cy - 8, kx + 8, cy + 8 }, 8, kWhite, 120, 1);
                    SelectObject(dc, g_font.row);
                    PlainText(dc, std::to_wstring(SliderNumber(row)), RECT{ v.right - 50, r.top, v.right, r.bottom }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, text);
                    continue;
                }
                const RECT bar{ v.right - 230, cy - 6, v.right - 60, cy + 6 };
                BoxOutline(dc, bar, 0, sel ? RGB(60, 40, 70) : kWhite, 160, 1);
                const int fill = (bar.right - bar.left - 2) * SliderFill(row) / 100;
                if (fill > 0)
                    FillBox(dc, RECT{ bar.left + 1, bar.top + 1, bar.left + 1 + fill, bar.bottom - 1 }, 0, RGB(240, 110, 170), 255);
                FillBox(dc, RECT{ bar.left + fill - 1, cy - 10, bar.left + fill + 3, cy + 10 }, 0, sel ? RGB(60, 40, 70) : kWhite, 255);
                SelectObject(dc, g_font.row);
                PlainText(dc, std::to_wstring(SliderNumber(row)), RECT{ v.right - 50, r.top, v.right, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, text);
            }
            else if (row.kind == RowKind::Bind || row.kind == RowKind::VoiceKey)
            {
                SelectObject(dc, g_font.row);
                const bool voice = row.kind == RowKind::VoiceKey;
                const bool waiting = g_capture == (voice ? kVoiceCapture : static_cast<int>(row.option));
                const std::wstring key = waiting ? std::wstring(T(L"Press a key...", L"Appuyez sur une touche...")) : voice ? Widen(VkName(g_voiceKey)) : BindText(row.option);
                // The key in a small outlined box, like a keycap; pink while it waits.
                const int kw = std::min(TextWidth(dc, g_font.row, key) + 28, static_cast<int>(v.right - v.left));
                const RECT cap{ v.right - kw, cy - 15, v.right, cy + 15 };
                BoxOutline(dc, cap, 6, waiting ? RGB(240, 110, 170) : sel ? RGB(60, 40, 70) : kWhite, waiting ? 255 : 150, waiting ? 2.0f : 1.0f);
                PlainText(dc, key, cap, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, waiting ? RGB(240, 110, 170) : text);
            }
            else if (IsToggle(row))
            {
                const bool on = RowValue(row) == T(L"On", L"Activé");
                SelectObject(dc, g_font.row);
                PlainText(dc, RowValue(row), RECT{ v.left, r.top, v.right - (IsMp() ? 56 : 76), r.bottom }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, text);
                DrawToggle(dc, v.right - 4, cy, on, sel);
            }
            else if (RowHasValue(row))
            {
                // The value, "k / n" (where it is in the list), and the two arrows: < back, > forward.
                SelectObject(dc, g_font.row);
                std::wstring count;
                const bool unused = locked && g_options[row.option].key == L"frame_generator";
                if (row.kind == RowKind::Option && !locked)
                {
                    const std::vector<std::wstring> shown = ShownValues(g_options[row.option]);
                    const auto at = std::find(shown.begin(), shown.end(), g_options[row.option].value);
                    if (at != shown.end() && shown.size() > 1)
                        count = std::to_wstring(at - shown.begin() + 1) + L" / " + std::to_wstring(shown.size());
                }
                const int arrows = ValueArrows(v);
                if (!locked)
                {
                    PlainText(dc, L"\x2039", RECT{ arrows, r.top, arrows + 30, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, text);
                    PlainText(dc, L"\x203A", RECT{ arrows + 32, r.top, arrows + 62, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, text);
                }
                int right = locked ? v.right - 10 : arrows - 10;
                if (!count.empty())
                {
                    const int cw = TextWidth(dc, g_font.row, count) + 6;
                    PlainText(dc, count, RECT{ right - cw, r.top, right, r.bottom }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, text);
                    right -= cw + 18;
                }
                PlainText(dc, unused ? std::wstring(T(L"Off", L"Désactivé")) : RowValue(row), RECT{ std::max<LONG>(r.left + 200, labelEnd + 16), r.top, right, r.bottom }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, text);
            }
            else if (sel || a > 0.01f)
            {
                SelectObject(dc, g_font.row);
                PlainText(dc, L"\x203A", RECT{ v.right - 34, r.top, v.right, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, text);
            }
        }
        RestoreDC(dc, saved);
        // Vertical scroll bar: only when the tab's rows do not all fit, as tall as the rows shown.
        if (static_cast<int>(g_rows.size()) - RowOff() > VisibleRows())
        {
            FillBox(dc, g_track, 0, kWhite, 22);
            FillBox(dc, ThumbRect(), 0, kWhite, 120);
        }
        // Description on the right: its name, a pink line, the text.
        const Row& focus = g_rows[g_rowFocus];
        SelectObject(dc, g_font.tab);
        std::wstring head = RowLabel(focus);
        CharUpperBuffW(head.data(), static_cast<DWORD>(head.size()));
        if (IsMp())
        {
            // VIMP (2026-12-16 mockup): the name in pink, a faint line (the neon grid was removed: the user
            // saw it as broken lines).
            PlainText(dc, head, RECT{ g_info.left, g_info.top, g_info.right, g_info.top + 40 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, RGB(255, 120, 196));
            BlendRect(dc, RECT{ g_info.left, g_info.top + 46, g_info.right, g_info.top + 47 }, kWhite, 38);
        }
        else
        {
        ShadowText(dc, head, RECT{ g_info.left, g_info.top, g_info.right, g_info.top + 40 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        BoxShape(dc, RECT{ g_info.left, g_info.top + 46, g_info.right, g_info.top + 48 }, 0, RGB(240, 110, 170), RGB(240, 110, 170), 255, 0, true);
        }
        // The values line goes right under the text (never over it): both are measured first, and a long
        // text uses the smaller font so the two still fit.
        std::wstring valuesLine;
        if (focus.kind == RowKind::Option)
        {
            const Option& o = g_options[focus.option];
            std::wstring values;
            if (o.key == L"upscaler_sharpening" && AutoSharpening())
                values = OptionValueText(o, L"1");
            else for (const std::wstring& v : o.values)
                values += (values.empty() ? L"" : L", ") + OptionValueText(o, v);
            valuesLine = std::wstring(T(L"Values: ", L"Valeurs : ")) + values;
        }
        const std::wstring about = RowDescription(focus);
        const int bodyTop = g_info.top + 64, bodyBottom = g_info.bottom - 20;
        const auto measure = [&](HFONT font, const std::wstring& text)
        {
            RECT m{ g_info.left, 0, g_info.right, 0 };
            SelectObject(dc, font);
            DrawTextW(dc, text.c_str(), -1, &m, DT_LEFT | DT_WORDBREAK | DT_CALCRECT);
            return static_cast<int>(m.bottom - m.top);
        };
        const int valuesH = valuesLine.empty() ? 0 : measure(g_font.tiny, valuesLine) + 16;
        HFONT aboutFont = g_font.row;
        int aboutH = measure(aboutFont, about);
        if (bodyTop + aboutH + valuesH > bodyBottom)
        {
            aboutFont = g_font.normal;
            aboutH = measure(aboutFont, about);
        }
        SelectObject(dc, aboutFont);
        RECT body{ g_info.left, bodyTop, g_info.right, std::max(bodyTop, bodyBottom - valuesH) };
        SetTextColor(dc, RGB(240, 232, 245));
        DrawTextW(dc, about.c_str(), -1, &body, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
        if (!valuesLine.empty())
        {
            const int vy = std::min(bodyTop + aboutH, static_cast<int>(body.bottom)) + 16;
            RECT vr{ g_info.left, vy, g_info.right, bodyBottom };
            SelectObject(dc, g_font.tiny);
            SetTextColor(dc, kMuted);
            DrawTextW(dc, valuesLine.c_str(), -1, &vr, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
        }
        (void)client;
    }

    // --- Main menu (VI Launcher) ----------------------------------------------------------
    enum class Screen { Menu, Settings, Updates, Browser, Lobby, Bench, Profile, Friends, Init, Account };

    // The benchmark's results screen: the report, and Copy for Discord / Open the folder / Close.
    RECT g_benchPanel{}, g_benchSide{}, g_benchButtons[3]{}, g_benchView{};
    Anim g_benchAnim[3];
    int g_benchFocus = 0;
    bool g_benchCopied = false;
    Screen g_screen = IsMp() ? Screen::Init : Screen::Menu;   // VIMP: Discord sign-in first
    RECT g_tiles[4]{};
    Anim g_tileAnim[4];
    int g_tileFocus = 0, g_rightFocus = 1;
    bool g_hasSave = false;

    std::wstring TileLabel(int i)
    {
        switch (i)
        {
        case 0: return L"STORY MODE";
        case 1: return L"DISCORD";
        case 2: return T(L"MULTIPLAYER", L"MULTIJOUEUR");
        default: return T(L"SETTINGS", L"PARAMÈTRES");
        }
    }

    std::wstring TileSub(int i)
    {
        if (i == 2 && SoloOnly())
            return T(L"Available in a later version.", L"Disponible dans une prochaine version.");
        return i == 1 ? T(L"Join the community", L"Rejoignez la communauté") : L"";
    }

    // --- Update check ------------------------------------------------------------------
    // The dedicated server publishes a plain major.minor.patch. Never execute server text.
    std::wstring g_newVersion;      // e.g. "1.0.3", empty when up to date or unknown
    RECT g_updateBanner{};

    std::vector<int> VersionParts(const std::wstring& v)
    {
        std::vector<int> parts;
        int n = -1;
        for (wchar_t c : v)
            if (iswdigit(c))
                n = (n < 0 ? 0 : n * 10) + (c - L'0');
            else if (n >= 0)
            {
                parts.push_back(n);
                n = -1;
            }
        if (n >= 0)
            parts.push_back(n);
        return parts;
    }

    DWORD WINAPI CheckUpdate(LPVOID window)
    {
        HINTERNET session = WinHttpOpen(L"VIEngine", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) return 0;
        WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
        std::string body;
        if (auto server = WinHttpConnect(session, L"www.vimp.fr", INTERNET_DEFAULT_HTTPS_PORT, 0))
        {
            if (auto request = WinHttpOpenRequest(server, L"GET", L"/Vimp/Download/version.txt", nullptr,
                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH))
            {
                DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES, status = 0, size = sizeof(status);
                if (WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) &&
                    WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(request, nullptr) &&
                    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr) && status == 200)
                {
                    char buffer[64];
                    DWORD read = 0;
                    while (body.size() < sizeof(buffer))
                    {
                        if (!WinHttpReadData(request, buffer, sizeof(buffer), &read)) { body.clear(); break; }
                        if (!read) break;
                        body.append(buffer, read);
                    }
                }
                WinHttpCloseHandle(request);
            }
            WinHttpCloseHandle(server);
        }
        WinHttpCloseHandle(session);
        if (body.size() >= 64) return 0;
        while (!body.empty() && (body.back() == '\r' || body.back() == '\n')) body.pop_back();
        unsigned major, minor, patch;
        if (sscanf_s(body.c_str(), "%5u.%5u.%5u", &major, &minor, &patch) != 3 ||
            body != std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch)) return 0;
        const auto version = Widen(body);
        if (VersionParts(version) > VersionParts(kVersion))
        {
            auto* copy = new std::wstring(version);
            if (!PostMessageW(static_cast<HWND>(window), kUpdateFound, 0, reinterpret_cast<LPARAM>(copy))) delete copy;
        }
        return 0;
    }

    void OpenUpdate(HWND hwnd)
    {
        if (g_newVersion.empty() || g_newVersion.find_first_not_of(L"0123456789.") != std::wstring::npos) return;
        const auto url = std::wstring(kUpdateRoot) + L"VI-Update-" + g_newVersion + L".exe";
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            MessageBoxW(hwnd, T(L"Download unavailable.", L"Téléchargement indisponible."), L"VIEngine", MB_ICONERROR);
        else if (MessageBoxW(hwnd, T(L"Close the launcher now? Run the downloaded update after closing the game and server.",
            L"Souhaitez-vous fermer le lanceur ? Une fois le jeu et le serveur fermés, exécutez la mise à jour téléchargée."),
            L"VIEngine", MB_YESNO | MB_ICONINFORMATION) == IDYES)
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }

    RECT g_updateButton[2]{};

    void DrawUpdateBanner(HDC dc, const RECT& client)
    {
        g_updateBanner = g_updateButton[0] = g_updateButton[1] = RECT{};
        if (g_newVersion.empty())
            return;
        // Room: the right column, clear of the title (x 660 .. right - 40). The text gets
        // smaller, then shorter, then cut with "..." until text and buttons fit inside.
        const int left = 660, right = static_cast<int>(client.right) - 40, room = right - left;
        const wchar_t* labels[2] = { T(L"Download", L"Télécharger"), T(L"Later", L"Plus tard") };
        const int bw0 = TextWidth(dc, g_font.tiny, labels[0]) + 20, bw1 = TextWidth(dc, g_font.tiny, labels[1]) + 20;
        const int buttons = 12 + bw0 + 6 + bw1 + 6;
        std::wstring text = std::wstring(T(L"Update ", L"Mise à jour ")) + g_newVersion + T(L" available", L" dispo");
        HFONT font = g_font.bold;
        if (16 + TextWidth(dc, font, text) + buttons > room)
            font = g_font.normal;
        if (16 + TextWidth(dc, font, text) + buttons > room)
            text = std::wstring(T(L"Update ", L"Mise à jour ")) + g_newVersion;
        const int tw = std::min(TextWidth(dc, font, text), room - 16 - buttons);
        g_updateBanner = RECT{ right - (16 + tw + buttons), 84, right, 120 };
        SoftShadow(dc, g_updateBanner, 0, 8, 4, 130);
        BoxShape(dc, g_updateBanner, 0, kPink, kPurple, 245, 245);
        SelectObject(dc, font);
        ShadowText(dc, text, RECT{ g_updateBanner.left + 12, g_updateBanner.top, g_updateBanner.left + 12 + tw + 4, g_updateBanner.bottom },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        int x = g_updateBanner.left + 16 + tw + 12;
        for (int i = 0; i < 2; ++i)
        {
            const int bw = i == 0 ? bw0 : bw1;
            g_updateButton[i] = RECT{ x, g_updateBanner.top + 6, x + bw, g_updateBanner.bottom - 6 };
            const bool hot = PtInRect(&g_updateButton[i], g_mouse) != 0;
            FillBox(dc, g_updateButton[i], 0, hot ? kWhite : RGB(20, 10, 28), static_cast<BYTE>(hot ? 230 : 150));
            SelectObject(dc, g_font.tiny);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, hot ? kPink : kWhite);
            RECT t = g_updateButton[i];
            DrawTextW(dc, labels[i], -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            x += bw + 6;
        }
    }

    // A pink "IN DEVELOPMENT" badge with its top-right corner at (right, top).
    void DrawDevBadge(HDC dc, int right, int top)
    {
        const std::wstring text = SoloOnly() ? T(L"COMING SOON", L"BIENTÔT DISPONIBLE") : T(L"IN DEVELOPMENT", L"EN DÉVELOPPEMENT");
        const int w = TextWidth(dc, g_font.tiny, text) + 24;
        const RECT r{ right - w, top, right, top + 26 };
        SoftShadow(dc, r, 0, 6, 3, 120);
        BoxShape(dc, r, 0, kPink, kPurple, 245, 245);
        SelectObject(dc, g_font.tiny);
        ShadowText(dc, text, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    void PaintMenu(HDC dc)
    {
        // Tile pictures: parts of the background unless tile images were built in.
        static const float fx[4] = { 0.02f, 0.95f, 0.75f, 0.45f }, fy[4] = { 0.35f, 0.1f, 0.6f, 0.55f }, zoom[4] = { 1.15f, 1.9f, 2.2f, 2.0f };
        for (int i = 0; i < 4; ++i)
        {
            const std::wstring sub = i == 0 ? (g_hasSave ? T(L"Continue from where you left.", L"Reprenez là où vous vous êtes arrêté.")
                                                         : T(L"Start a new story.", L"Commence une nouvelle histoire."))
                                            : TileSub(i);
            if (i != g_tileFocus)
                DrawTile(dc, g_tiles[i], i, fx[i], fy[i], zoom[i], TileLabel(i), sub, g_tileAnim[i], i == 0 ? g_font.tile : g_font.play);
        }
        // The selected one last, over its neighbours.
        const int i = g_tileFocus;
        const std::wstring sub = i == 0 ? (g_hasSave ? T(L"Continue from where you left.", L"Reprenez là où vous vous êtes arrêté.")
                                                     : T(L"Start a new story.", L"Commence une nouvelle histoire."))
                                        : TileSub(i);
        DrawTile(dc, g_tiles[i], i, fx[i], fy[i], zoom[i], TileLabel(i), sub, g_tileAnim[i], i == 0 ? g_font.tile : g_font.play);
        const int grow = static_cast<int>(g_tileAnim[2].hover * 5.0f - g_tileAnim[2].press * 5.0f);
        if (SoloOnly())   // greyed out
            FillBox(dc, RECT{ g_tiles[2].left - grow, g_tiles[2].top - grow, g_tiles[2].right + grow, g_tiles[2].bottom + grow },
                    static_cast<int>(kTileRadius), RGB(46, 46, 56), 175);
        DrawDevBadge(dc, g_tiles[2].right + grow - 12, g_tiles[2].top - grow + 12);
    }

    // --- Updates (placeholder patch notes; updates.txt next to the exe replaces them) ---
    RECT g_updatesPanel{};

    std::wstring UpdatesText()
    {
        std::ifstream in(ExeDirectory() / L"updates.txt", std::ios::binary);
        if (in)
        {
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0)
                text.erase(0, 3);
            return Widen(text);
        }
        return T(L"VI Launcher\n\n"
                 L"\x2022 New menu: Continue / New game, Updates, VIEngine, Settings.\n"
                 L"\x2022 Settings: every option of the game's settings.ini, in English and French.\n"
                 L"\x2022 Loading screen: \"Play\" with the key of your keyboard or pad when the game is ready.\n"
                 L"\x2022 VIEngine: server browser (multiplayer in development).\n\n"
                 L"Our patch notes will be shown here.",
                 L"VI Launcher\n\n"
                 L"\x2022 Nouveau menu : Continuer / Nouvelle partie, Mises à jour, VIEngine, Paramètres.\n"
                 L"\x2022 Paramètres : toutes les options du settings.ini du jeu, en anglais et en français.\n"
                 L"\x2022 Écran de chargement : « Jouer » avec la touche de votre clavier ou de votre manette quand le jeu est prêt.\n"
                 L"\x2022 VIEngine : liste des serveurs (multijoueur en développement).\n\n"
                 L"Nos notes de mise à jour s'afficheront ici.");
    }

    void PaintUpdates(HDC dc)
    {
        Panel(dc, g_updatesPanel);
        SelectObject(dc, g_font.big);
        PlainText(dc, T(L"UPDATES", L"MISES À JOUR"), RECT{ g_updatesPanel.left + 32, g_updatesPanel.top + 24, g_updatesPanel.right, g_updatesPanel.top + 60 },
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE, kWhite);
        BoxShape(dc, RECT{ g_updatesPanel.left + 32, g_updatesPanel.top + 66, g_updatesPanel.left + 102, g_updatesPanel.top + 70 }, 0, kPink, kPurple, 255, 255);
        SelectObject(dc, g_font.normal);
        RECT body{ g_updatesPanel.left + 32, g_updatesPanel.top + 88, g_updatesPanel.right - 32, g_updatesPanel.bottom - 24 };
        SetTextColor(dc, RGB(238, 230, 245));
        DrawTextW(dc, UpdatesText().c_str(), -1, &body, DT_LEFT | DT_WORDBREAK);
    }

#include "../../VIEngine/client/vimp_client.inc"
#if defined(VI_MP) && defined(VIMP_SOCIAL_SDK)
#include "../../VIEngine/client/vimp_social.inc"
#endif

#ifdef VI_MP
    // The friends for the game's pause menu: a file of this PC, read by the engine alone (never by a server's
    // scripts). "discord<tab>linked<tab>version", then one line a friend: online, name, status, the server's address.
    void WriteLiveFriends()
    {
        static std::uint64_t last = 0;
        static std::string written;
        if (GetTickCount64() - last < 1000)
            return;
        last = GetTickCount64();
        bool linked = false;
#ifdef VIMP_SOCIAL_SDK
        linked = social::g_ready;
#endif
        const auto clean = [](const std::wstring& t) {
            std::string s = Narrow(t);
            std::replace_if(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 32; }, ' ');
            return s;
        };
        std::string text = std::string("discord\t") + (linked ? "1" : "0") + "\t" + Narrow(kMpVersion) + "\n";
        for (const Friend& f : g_friends)
        {
            const Seen* seen = FriendSeen(f.id);
            const std::wstring address = seen && !seen->address.empty() ? seen->address : f.server;
            std::wstring status = f.status;
            if (seen && !seen->server.empty())
                status = L"VIMP  \x2022  " + seen->server;
            if (status.empty())
                status = f.online ? L"Online" : L"Offline";
            text += std::string("friend\t") + (f.online || seen ? "1" : "0") + "\t" + clean(f.name) + "\t" + clean(status) + "\t" + clean(address) + "\n";
        }
        if (text == written)
            return;
        std::ofstream out(LiveFriendsFile(), std::ios::trunc | std::ios::binary);
        out << text;
        if (out)
            written = text;
    }
#endif

    // The name typed on the profile saved (the check at the end of its field, or Enter): cleaned (no
    // space at either end), written, then back to the Social page.
    void ShowScreen(HWND hwnd, Screen s);
    void SaveName(HWND hwnd)
    {
        g_playerName = CleanName(g_playerName);
        if (g_playerName.empty())
            g_playerName = L"Username";
        g_nameCaret = std::wstring::npos;
        WritePrefs();
        ShowScreen(hwnd, Screen::Friends);
        g_status = T(L"Name saved.", L"Nom enregistré.");
    }

    // --- Layout ---------------------------------------------------------------------------
    void Layout(const RECT& c)
    {
        // Laid out for 1200 x 675; a bigger area (VIMP on a big screen) widens the panels (up to
        // 1700 wide, centred) and lengthens them down to 90 above the bottom.
        // VIMP: the same, right of its side bar.
        const bool mp = IsMp();
        const int navW = mp ? kNavW : 0;
        const int cw = std::min<int>(c.right - navW, std::max(kWidth, 1700)), ox = navW + (c.right - navW - cw) / 2;
        const int t0 = mp ? 152 : 130;
        const auto X = [&](int x) { return ox + MulDiv(x, cw, kWidth); };
        const int bottom = c.bottom - 90;
        // Menu: one big tile on the left, three on the right.
        g_tiles[0] = { X(29), t0, X(651), bottom };
        const int top = t0, gap = 18, h = (bottom - top - 2 * gap) / 3;
        for (int i = 1; i < 4; ++i)
            g_tiles[i] = { X(690), top + (i - 1) * (h + gap), X(kWidth - 29), i == 3 ? bottom : top + (i - 1) * (h + gap) + h };
        // Settings.
        // Settings: the sections as tabs on one line, the rows under them, the description on the right.
        // VIMP: the tabs in a column on the left (its pages are the tabs at the top).
        g_settingsTabs = mp ? RECT{ X(56), t0 + 58, X(302), bottom } : RECT{ X(40), t0, X(kWidth - 40), t0 + 34 };
        // VIMP (2026-12-16 mockups): the tab's own header row is not drawn (the card's title names the tab),
        // so the list starts one row higher and its first option sits right under the title.
        const int l0 = mp ? t0 + 50 : t0 + 56;
        g_list = { mp ? X(350) : X(40), l0, mp ? X(810) : X(700), l0 + ((bottom - 16 - l0) / kRowH) * kRowH };
        g_track = { g_list.right + 8, g_list.top, g_list.right + 12, g_list.bottom };
        g_info = mp ? RECT{g_track.right+44,t0+12,X(kWidth-56),bottom} : RECT{g_track.right+40,l0,X(kWidth-40),g_list.bottom};
        g_updatesPanel = { X(40), t0, X(kWidth - 40), bottom };
        g_benchPanel = { X(40), t0, X(800), bottom };
        g_benchSide = { X(824), t0, X(kWidth - 40), bottom };
        g_benchButtons[0] = { g_benchSide.left + 20, g_benchSide.top + 96, g_benchSide.right - 20, g_benchSide.top + 160 };
        g_benchButtons[1] = { g_benchSide.left + 20, g_benchSide.top + 172, g_benchSide.right - 20, g_benchSide.top + 216 };
        g_benchButtons[2] = { g_benchSide.left + 20, g_benchSide.top + 228, g_benchSide.right - 20, g_benchSide.top + 272 };
        // VIMP.
        g_serverList = { X(46), t0 + 26, X(728), bottom - 8 };
        g_side = { X(770), t0 + 26, X(kWidth - 36), bottom };
        // Servers (1.3.0): the direct connect card at the bottom of the side: the address, Join (white,
        // full width), Host and Refresh side by side under it.
        {
            // Compact (the concept has no such card): its title with Host / Refresh at the right of it, then
            // the address and Join on one line.
            // 2026-12-16 mockups: one row at the bottom, DIRECT CONNECT (the address: it becomes the field
            // when clicked), HOST, REFRESH, JOIN (cyan).
            const int rowTop = g_side.bottom - 58, rowB = rowTop + 36;
            const int bl = g_side.left + 20, br = g_side.right - 20, gapB = 10;
            const int unit = (br - bl - 3 * gapB) * 100 / 445;
            const int dcW = unit * 145 / 100;
            g_addressBox = { bl, rowTop, bl + dcW, rowB };
            g_buttons[1] = { g_addressBox.right + gapB, rowTop, g_addressBox.right + gapB + unit, rowB };
            g_buttons[2] = { g_buttons[1].right + gapB, rowTop, g_buttons[1].right + gapB + unit, rowB };
            g_buttons[0] = { g_buttons[2].right + gapB, rowTop, br, rowB };
        }
        // VIMP side bar: the logo, Home / Profile / Servers / Friends / Settings, Quit at the bottom.
        // (VIMP's page tabs are placed as they are painted: PaintNav.)
        g_navPanel = {};
        // Server list: its two lists (public, recent) in the panel's header.
        g_listTabs[0] = { g_serverList.left + 20, g_serverList.top + 10, g_serverList.left + 130, g_serverList.top + 42 };
        g_listTabs[1] = { g_serverList.left + 134, g_serverList.top + 10, g_serverList.left + 244, g_serverList.top + 42 };
        g_listTabs[2] = { g_serverList.left + 248, g_serverList.top + 10, g_serverList.left + 358, g_serverList.top + 42 };
        // The filters' chips, right of the tabs.
        {
            static const int widths[kFilterChips] = { 84, 84, 120, 92, 108 };
            int x = g_serverList.right - 16;
            for (int k = kFilterChips - 1; k >= 0; --k)
            {
                g_filterChips[k] = { x - widths[k], g_serverList.top + 14, x, g_serverList.top + 40 };
                x -= widths[k] + 6;
            }
        }
        // Profile and Friends (1.3.0, the concept "Player profile"): profile then friends on the left half,
        // stats then Discord on the right. Friends: "+ Add friend" is the list's last row (the Discord id's
        // field, Add at its right end, placed as painted), Refresh and Copy my id in the Discord card.
        // Profile: the name in the profile card, the picture's two buttons in the Discord card.
        {
            const int l = X(40), r = X(kWidth - 40), w = r - l, dashGap = 26;
            const int leftR = l + (w - dashGap) / 2, rightL = leftR + dashGap;
            const int profileB = t0 + std::clamp((bottom-t0)*27/100,144,186), low = bottom;
            g_dashCards[0] = { l, t0, leftR, profileB };
            g_dashCards[1] = { l, profileB + 14, leftR, low };
            g_dashCards[2] = { rightL, t0, r, profileB };
            // Social page: Discord integration, then the achievements under it (2026-12-13, the user's call).
            const int discordB = profileB + 14 + std::clamp((low-profileB-28)*48/100,158,270);
            g_dashCards[3] = { rightL, profileB + 14, r, discordB };
            g_dashAch = { rightL, discordB + 14, r, low };
            const RECT& fc = g_dashCards[1];
            g_friendField = { fc.left + 1, fc.bottom - 44, fc.right - 1, fc.bottom - 1 };
            g_friendList = { fc.left + 1, fc.top + 58, fc.right - 1, g_friendField.top };
            const RECT& dc = g_dashCards[3];
            const int bTop = dc.bottom - 46, half = (dc.left + dc.right) / 2;
            g_friendButtons[1] = { dc.left + 18, bTop, half - 6, bTop + 34 };
            g_friendButtons[2] = { half + 6, bTop, dc.right - 18, bTop + 34 };
            g_accButtons[0] = g_friendButtons[1];
            g_accButtons[1] = g_friendButtons[2];
            g_accPicture = {};
        }
        // VIMP home (1.3.0, the concept "Vice City Launcher"): the main menu on the left (seven rows),
        // quick connect in the middle (the map, the modes, Play online = g_cards[0]), the last session
        // (Rejoin = g_cards[1]) and the friends online on the right.
        {
            // 2026-12-13, the user's concept: left = main menu, master server status, the player; middle = the
            // map card, then recommended & favorite servers; right = last session, friends online, news.
            // 2026-12-16 (the user's test on a big screen): the cards keep the mockup's proportions (never
            // taller than 45 % of their width), the left column is ONE card (menu, network status, player),
            // no Play online button under the map (the map fills its card).
            const int l = X(66), r = X(kWidth - 66), homeGap = 16, w = r - l;
            const int homeTop = t0;
            const int menuW = w * 24 / 100, sideW = w * 25 / 100;
            const int homeH = std::clamp(static_cast<int>(bottom) - homeTop, 446, std::max(446, w * 45 / 100));
            const int low = homeTop + homeH;
            const int rowH = std::clamp((homeH - 236) / kHomeItems, 36, 46);
            g_homeCards[0] = { l, homeTop, l + menuW, low };
            for (int i = 0; i < kHomeItems; ++i)
                g_homeMenu[i] = { l + 16, homeTop + 44 + i * rowH, l + menuW - 16, homeTop + 38 + (i + 1) * rowH };
            g_homeMe = { l + 16, low - 16 - 64, l + menuW - 16, low - 16 };
            g_homeMaster = { l + 16, std::max<int>(g_homeMenu[kHomeItems - 1].bottom + 14, g_homeMe.top - 12 - 104), l + menuW - 16, g_homeMe.top - 12 };
            const int midL = l + menuW + homeGap, midR = r - sideW - homeGap;
            const int mapB = homeTop + homeH * 60 / 100;
            g_homeCards[1] = { midL, homeTop, midR, mapB };
            g_homeRec = { midL, mapB + 16, midR, low };
            const int lastH = std::clamp(homeH * 27 / 100, 136, 176), friendsH = std::clamp(homeH * 24 / 100, 120, 170);
            g_homeCards[2] = { r - sideW, homeTop, r, homeTop + lastH };
            g_homeCards[3] = { r - sideW, g_homeCards[2].bottom + 16, r, g_homeCards[2].bottom + 16 + friendsH };
            g_homeNews = { r - sideW, g_homeCards[3].bottom + 16, r, low };
            const RECT& mc = g_homeCards[1];
            g_cards[0] = {};
            g_homeMap = { mc.left + 18, mc.top + 52, mc.right - 18, mc.bottom - 18 };
            const RECT& lc = g_homeCards[2];
            g_cards[1] = { lc.left + 16, lc.bottom - 12 - 32, lc.right - 16, lc.bottom - 12 };
        }
        // VIMP lobby: the chat on the left (its input at the bottom), players and buttons on the right.
        g_chatBox = { g_serverList.left + 18, g_serverList.bottom - 56, g_serverList.right - 18, g_serverList.bottom - 18 };
        g_lobbyButtons[0] = { g_side.left + 22, g_side.bottom - 196, g_side.right - 22, g_side.bottom - 126 };
        g_lobbyButtons[1] = { g_side.left + 22, g_side.bottom - 114, g_side.right - 22, g_side.bottom - 70 };
        g_lobbyButtons[2] = { g_side.left + 22, g_side.bottom - 62, g_side.right - 22, g_side.bottom - 18 };
    }

    // VIMP lobby: the server's name and message, the chat, the players, Play, Settings and Leave.
    void PaintLobby(HDC dc)
    {
        Panel(dc, g_serverList);
        Label(dc, T(L"Server", L"Serveur"), RECT{ g_serverList.left + 24, g_serverList.top + 16, g_serverList.right - 24, g_serverList.top + 36 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        SelectObject(dc, g_font.big);
        PlainText(dc, g_lobbyName, RECT{ g_serverList.left + 24, g_serverList.top + 36, g_serverList.right - 24, g_serverList.top + 66 },
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        SelectObject(dc, g_font.normal);
        PlainText(dc, g_lobbyMotd, RECT{ g_serverList.left + 24, g_serverList.top + 66, g_serverList.right - 24, g_serverList.top + 92 },
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
        Rule(dc, g_serverList.left + 24, g_serverList.right - 24, g_serverList.top + 104, 22);
        // Chat lines, newest at the bottom: notices muted, authors in the accent colour.
        SelectObject(dc, g_font.normal);
        int y = g_chatBox.top - 14;
        for (auto it = g_chat.rbegin(); it != g_chat.rend() && y - 24 > g_serverList.top + 112; ++it, y -= 26)
        {
            const RECT line{ g_serverList.left + 24, y - 24, g_serverList.right - 24, y };
            const std::wstring& text = *it;
            const auto sep = text.find(L" : ");
            if (!text.empty() && text[0] == L'\x2022')
                PlainText(dc, text.substr(1), line, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
            else if (sep != std::wstring::npos && sep < 40)
            {
                const std::wstring author = text.substr(0, sep);
                SelectObject(dc, g_font.bold);
                PlainText(dc, author, line, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
                const int aw = TextWidth(dc, g_font.bold, author);
                SelectObject(dc, g_font.normal);
                PlainText(dc, text.substr(sep + 3), RECT{ line.left + aw + 10, line.top, line.right, line.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
            }
            else
                PlainText(dc, text, line, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
        }
        Field(dc, g_chatBox, true);
        std::wstring input = g_chatInput.empty() ? std::wstring(T(L"Type a message or a /command, Enter to send", L"Saisissez un message ou une /commande, Entrée pour envoyer")) : g_chatInput;
        if (!g_chatInput.empty() && (GetTickCount64() / 500) % 2 == 0)
            input += L"|";
        PlainText(dc, input, RECT{ g_chatBox.left + 14, g_chatBox.top, g_chatBox.right - 8, g_chatBox.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                  g_chatInput.empty() ? kMuted : kWhite);
        // Players and buttons.
        Panel(dc, g_side);
        SelectObject(dc, g_font.tiny);
        const std::wstring label = T(L"Players", L"Joueurs");
        Label(dc, label, RECT{ g_side.left + 22, g_side.top + 16, g_side.right, g_side.top + 36 });
        std::wstring upper = label;
        CharUpperBuffW(upper.data(), static_cast<DWORD>(upper.size()));
        SetTextCharacterExtra(dc, 1);
        const int lw = TextWidth(dc, g_font.tiny, upper) + static_cast<int>(upper.size());
        SetTextCharacterExtra(dc, 0);
        Label(dc, std::to_wstring(g_lobbyPlayers.size()), RECT{ g_side.left + 22 + lw + 10, g_side.top + 16, g_side.right, g_side.top + 36 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        int py = g_side.top + 46;
        g_lobbyAdd.clear();
        for (const std::wstring& p : g_lobbyPlayers)
        {
            if (py + 36 > g_lobbyButtons[0].top - 40)
                break;
            Avatar(dc, RECT{ g_side.left + 22, py, g_side.left + 54, py + 32 }, p);
            SelectObject(dc, g_font.bold);
            PlainText(dc, p, RECT{ g_side.left + 66, py, g_side.right - 90, py + 32 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
            const auto prof = g_profiles.find(p);
            const bool me = p == g_playerName || (prof != g_profiles.end() && prof->second.first == g_discordId && !g_discordId.empty());
            if (me)
                Label(dc, T(L"you", L"vous"), RECT{ g_side.right - 90, py, g_side.right - 22, py + 32 }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            else if (prof != g_profiles.end() && !prof->second.first.empty())
            {
                // + : add as a friend (a tick when they are one; clicking again removes them).
                const RECT add{ g_side.right - 54, py + 2, g_side.right - 24, py + 30 };
                g_lobbyAdd.push_back({ add, p });
                const bool friendAlready = IsFriend(prof->second.first), hot = PtInRect(&add, g_mouse) != 0;
                if (friendAlready)
                    BoxShape(dc, add, 0, kPink, kPurple, 230, 230);
                else
                    FillBox(dc, add, 0, kWhite, static_cast<BYTE>(hot ? 50 : 16));
                SelectObject(dc, g_font.icon);
                PlainText(dc, friendAlready ? L"\xE73E" : L"\xE8FA", add, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
            }
            py += 42;
        }
        if (!g_discordName.empty())
            Label(dc, L"Discord : " + g_discordName, RECT{ g_side.left + 22, g_lobbyButtons[0].top - 32, g_side.right - 20, g_lobbyButtons[0].top - 10 });
        const wchar_t* labels[3] = { T(L"PLAY", L"JOUER"), T(L"SETTINGS", L"PARAMÈTRES"), T(L"LEAVE", L"QUITTER") };
        for (int b = 0; b < 3; ++b)
        {
            const Anim& a = g_lobbyAnim[b];
            const int grow = static_cast<int>(a.hover * 2.0f - a.press * 2.0f);
            const RECT r{ g_lobbyButtons[b].left - grow, g_lobbyButtons[b].top - grow, g_lobbyButtons[b].right + grow, g_lobbyButtons[b].bottom + grow };
            Button(dc, r, labels[b], b == 0 ? g_font.play : g_font.bold, b == 0, a.hover, a.press);
        }
    }

    void PaintBench(HDC dc)
    {
        Panel(dc, g_benchPanel);
        Label(dc, L"VIEngine Benchmark", RECT{ g_benchPanel.left + 24, g_benchPanel.top + 16, g_benchPanel.right, g_benchPanel.top + 36 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        SelectObject(dc, g_font.big);
        PlainText(dc, g_benchOk ? T(L"RESULTS", L"RÉSULTATS") : T(L"NO RESULTS", L"PAS DE RÉSULTATS"),
                  RECT{ g_benchPanel.left + 24, g_benchPanel.top + 36, g_benchPanel.right - 24, g_benchPanel.top + 66 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kWhite);
        Rule(dc, g_benchPanel.left + 24, g_benchPanel.right - 24, g_benchPanel.top + 76, 22);
        SelectObject(dc, g_font.tiny);
        // The report scrolls (mouse wheel, pad up/down, or the bar on the right).
        const RECT view{ g_benchPanel.left + 24, g_benchPanel.top + 88, g_benchPanel.right - 40, g_benchPanel.bottom - 16 };
        RECT measure{ view.left, 0, view.right, 0 };
        DrawTextW(dc, g_benchReport.c_str(), -1, &measure, DT_LEFT | DT_WORDBREAK | DT_EXPANDTABS | DT_CALCRECT);
        g_benchView = view;
        g_benchMax = std::max(0, static_cast<int>(measure.bottom - measure.top) - static_cast<int>(view.bottom - view.top));
        g_benchScroll = std::clamp(g_benchScroll, 0, g_benchMax);
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, view.left, view.top, view.right, view.bottom);
        RECT body{ view.left, view.top - g_benchScroll, view.right, view.top - g_benchScroll + (measure.bottom - measure.top) + 4 };
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(214, 206, 228));
        DrawTextW(dc, g_benchReport.c_str(), -1, &body, DT_LEFT | DT_WORDBREAK | DT_EXPANDTABS);
        RestoreDC(dc, saved);
        if (g_benchMax > 0)
        {
            const RECT track{ view.right + 10, view.top, view.right + 16, view.bottom };
            const int th = track.bottom - track.top;
            const int h = std::max(30, th * th / (th + g_benchMax));
            const int y = track.top + (th - h) * g_benchScroll / g_benchMax;
            FillBox(dc, track, 0, kWhite, 22);
            BoxShape(dc, RECT{ track.left, y, track.right, y + h }, 0, kPink, kPurple, 240, 240, true);
        }
        Panel(dc, g_benchSide);
        Label(dc, T(L"Saved in", L"Enregistré dans"), RECT{ g_benchSide.left + 20, g_benchSide.top + 16, g_benchSide.right - 20, g_benchSide.top + 36 });
        SelectObject(dc, g_font.normal);
        PlainText(dc, L"Content\\data\\benchmark", RECT{ g_benchSide.left + 20, g_benchSide.top + 38, g_benchSide.right - 20, g_benchSide.top + 64 },
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
        const wchar_t* labels[3] = { T(L"COPY FOR DISCORD", L"COPIER POUR DISCORD"), T(L"OPEN THE FOLDER", L"OUVRIR LE DOSSIER"), T(L"CLOSE", L"FERMER") };
        for (int b = 0; b < 3; ++b)
        {
            if (b == 0 && !g_benchOk)
                continue;
            const Anim& a = g_benchAnim[b];
            const int grow = static_cast<int>(a.hover * 2.0f - a.press * 2.0f);
            const RECT r{ g_benchButtons[b].left - grow, g_benchButtons[b].top - grow, g_benchButtons[b].right + grow, g_benchButtons[b].bottom + grow };
            Button(dc, r, labels[b], b == 0 ? g_font.big : g_font.bold, b == 0, a.hover, a.press);
        }
        if (g_benchCopied)
            Label(dc, T(L"Copied! Paste it in Discord", L"Copié ! Collez-le dans Discord"),
                  RECT{ g_benchSide.left + 20, g_benchButtons[2].bottom + 16, g_benchSide.right - 20, g_benchButtons[2].bottom + 40 },
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, RGB(80, 220, 130));
    }

    void ShowScreen(HWND hwnd, Screen s);

    void BenchButton(HWND hwnd, int b)
    {
        if (b == 0 && g_benchOk)
        {
            CopyText(hwnd, L"```\r\n" + g_benchReport + L"```");
            g_benchCopied = true;
        }
        else if (b == 1)
            ShellExecuteW(hwnd, L"open", BenchDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        else if (b == 2)
        {
            g_benchActive = false;
            ShowScreen(hwnd, Screen::Settings);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void AfterLaunch(HWND hwnd);

    void LobbyButton(HWND hwnd, int b)
    {
        if (b == 0)
        {
            AllowSetForegroundWindow(ASFW_ANY);
            if (Launch())
            {
#if defined(VI_MP) && defined(VIMP_SOCIAL_SDK)
                social::Presence(g_lobbyName, static_cast<int>(g_lobbyPlayers.size()), JoinedSlots());   // "VIMP | server | (players of slots)" on Discord
#endif
                AfterLaunch(hwnd);   // VIMP stays (hidden) with the connection while the game runs
            }
        }
        else if (b == 1)
            ShowScreen(hwnd, Screen::Settings);   // still connected; Back comes back to the lobby
        else
        {
            NetLeave();
            g_screen = Screen::Browser;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // The whole window drawn into target (the window's DC, or a bitmap for --snapshot).
    void Render(HWND hwnd, HDC target, const RECT& window)
    {
        HDC dc = CreateCompatibleDC(target);
        HBITMAP frame = CreateCompatibleBitmap(target, window.right, window.bottom);
        HGDIOBJ oldFrame = SelectObject(dc, frame);
        RECT client = window;
        if (Scaled())
        {
            // VIMP: the menus drawn at the screen's scale over their layout area.
            FillRect(dc, &window, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            const View v = ViewOf(hwnd);
            SetGraphicsMode(dc, GM_ADVANCED);
            const XFORM x{ v.scale, 0, 0, v.scale, static_cast<float>(v.x), static_cast<float>(v.y) };
            SetWorldTransform(dc, &x);
            SetStretchBltMode(dc, HALFTONE);
            client = LogicalRect(hwnd);
        }
        if (g_introStart)
        {
            // In its own colours, decoded at the width it takes on screen (as PalmMark).
            const int introW=std::min(client.right*2/3,client.bottom*2);
            POINT span[2]={{0,0},{introW,0}};
            LPtoDP(dc,span,2);
            const int devW=std::clamp(static_cast<int>(std::abs(span[1].x-span[0].x)),32,4096);
            static Image intro;
            static int decodedW=0;
            if (decodedW!=devW)
            {
                if (intro)
                    DeleteObject(intro.bmp);
                intro=LogoResource(73,static_cast<UINT>(devW));
                decodedW=devW;
            }
            const auto elapsed=GetTickCount64()-g_introStart;
            const float edge=std::min(float(elapsed),float(kIntroMs)-float(elapsed));
            const float t=std::clamp(edge/800.f,0.f,1.f);
            FillRect(dc,&client,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            BrandImage(dc,intro,client.right/2,client.bottom/2,introW,BYTE(255*t*t*(3-2*t)));
        }
        else
        {
        DrawBackground(dc, client, g_screen != Screen::Menu);
        SetBkMode(dc, TRANSPARENT);
        if (IsMp() && g_screen != Screen::Init)
        {
            // VIMP: the side bar on the left (its logo), the page's name over the content.
            PaintNav(dc, client);
            PaintPageHeader(dc, client);
        }
        if (client.right >= 1030 || !IsMp() || g_screen == Screen::Init)
            PalmMark(dc, client.right / 2);
        switch (g_screen)
        {
        case Screen::Menu:
            PaintMenu(dc);
            DrawUpdateBanner(dc, client);
            DrawHints(dc, client, T(L"Select", L"Choisir"), T(L"Quit", L"Quitter"));
            break;
        case Screen::Settings:
            PaintSettings(dc, client);
            DrawHints(dc, client, nullptr, T(L"Back", L"Retour"));
            break;
        case Screen::Updates:
            PaintUpdates(dc);
            DrawHints(dc, client, nullptr, T(L"Back", L"Retour"));
            break;
        case Screen::Browser:
            PaintBrowser(dc);
            DrawHints(dc, client, T(L"Select", L"Choisir"), T(L"Back", L"Retour"));
            break;
        case Screen::Lobby:
            PaintLobby(dc);
            DrawHints(dc, client, T(L"Send", L"Envoyer"), T(L"Leave", L"Quitter"));
            break;
        case Screen::Profile:
            PaintProfile(dc);
            DrawHints(dc, client, T(L"Select", L"Choisir"), T(L"Quit", L"Quitter"));
            break;
        case Screen::Friends:
            PaintFriends(dc);
            DrawHints(dc, client, T(L"Select", L"Choisir"), T(L"Back", L"Retour"));
            break;
        case Screen::Account:
            PaintAccount(dc);
            DrawHints(dc, client, T(L"Select", L"Choisir"), T(L"Back", L"Retour"));
            break;
        case Screen::Init:
            PaintInit(dc, client);
            DrawHints(dc, client, nullptr, T(L"Quit", L"Quitter"));
            break;
        case Screen::Bench:
            PaintBench(dc);
            DrawHints(dc, client, T(L"Select", L"Choisir"), T(L"Close", L"Fermer"));
            break;
        }
        if (IsMp() && g_screen != Screen::Init)
            PaintMusicMenu(dc);   // over everything
        }
        ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
        BitBlt(target, 0, 0, window.right, window.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, oldFrame);
        DeleteObject(frame);
        DeleteDC(dc);
    }

    void Paint(HWND hwnd)
    {
        PAINTSTRUCT ps;
        HDC target = BeginPaint(hwnd, &ps);
        RECT window;
        GetClientRect(hwnd, &window);
        LARGE_INTEGER t0{}, t1{}, freq{};
        QueryPerformanceCounter(&t0);
        Render(hwnd, target, window);
        QueryPerformanceCounter(&t1);
        EndPaint(hwnd, &ps);
        // A screen that takes long to draw is written in the log (once per screen and size), to find what slows
        // the launcher (user 2026-12-18: not smooth). 25 ms: more than one frame and a half at 60 Hz.
        QueryPerformanceFrequency(&freq);
        const double ms = freq.QuadPart ? (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart : 0;
        if (ms > 25)
        {
            static std::vector<std::wstring> told;
            const std::wstring key = std::to_wstring(static_cast<int>(g_screen)) + L" " + std::to_wstring(window.right) + L"x" + std::to_wstring(window.bottom);
            if (told.size() < 64 && std::find(told.begin(), told.end(), key) == told.end())
            {
                told.push_back(key);
                LayerLog(L"launcher: screen " + key + L" took " + std::to_wstring(static_cast<int>(ms)) + L" ms to draw");
            }
        }
    }

    // --snapshot <folder>: each screen drawn to <folder>\<name>.png, then the program ends (no window
    // shown). For checking the look without clicking through the menus (DEV-INSTALL.bat runs it).
#include "../common/save_preview.inc"

    void Snap(HWND hwnd, const fs::path& dir, const wchar_t* name)
    {
        RECT window{};
        GetClientRect(hwnd, &window);
        Layout(LogicalRect(hwnd));
        HDC screen = GetDC(nullptr);
        HDC mem = CreateCompatibleDC(screen);
        HBITMAP bmp = CreateCompatibleBitmap(screen, window.right, window.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        Render(hwnd, mem, window);
        SelectObject(mem, old);
        SavePng(bmp, window.right, window.bottom, dir / (std::wstring(name) + L".png"));
        DeleteObject(bmp);
        DeleteDC(mem);
        ReleaseDC(nullptr, screen);
    }

    void ShowScreen(HWND hwnd, Screen s);

    void Snapshots(HWND hwnd, const fs::path& dir)
    {
        std::error_code ec;
        fs::create_directories(dir, ec);
        g_introStart=GetTickCount64()-1300;
        Snap(hwnd,dir,L"intro");
        g_introStart=0;
        auto settle = [](Anim* a, int n, int hot) {
            for (int i = 0; i < n; ++i)
            {
                a[i] = Anim{};
                a[i].hover = i == hot ? 1.0f : 0.0f;
            }
        };
        if (!IsMp())
        {
            g_screen = Screen::Menu;
            for (int focus : { 0, 2 })
            {
                g_tileFocus = focus;
                settle(g_tileAnim, 4, focus);
                Snap(hwnd, dir, focus == 0 ? L"menu" : L"menu-vimp");
            }
            g_newVersion = L"v1.2.0";
            Snap(hwnd, dir, L"menu-update");
            g_newVersion.clear();
        }
        else
        {
            // A made-up server list and lobby.
            g_servers.clear();
            const wchar_t* names[3][3] = { { L"BozakVI Freeroam", L"Free roam", L"127.0.0.1:30120" },
                                           { L"Vice City Life RP", L"Roleplay", L"vicelife.example:30120" },
                                           { L"Leonida Drift", L"Drift", L"drift.example:30121" } };
            for (int i = 0; i < 3; ++i)
            {
                ServerRow r;
                r.name = names[i][0];
                r.mode = names[i][1];
                r.address = names[i][2];
                r.players = i == 0 ? 2 : 14 + 9 * i;
                r.maxPlayers = 32;
                r.ping = i == 0 ? 3 : 45 + 70 * i;
                g_servers.push_back(r);
            }
            for (ServerRow& r : g_servers)
                r.live = true;
            g_servers[0].country = L"FR";
            g_servers[1].country = L"RO";
            g_servers[2].country = L"US";
            g_servers[0].resources = {L"VIMPChat", L"VIMPSpawn", L"VIMPVehicle", L"VIMPMaps"};
            g_servers[1].locked = true;
            g_discordName = L"VI Team";
            g_screen = Screen::Profile;
            g_cardFocus = 0;
            settle(g_cardAnim, 2, 0);
            settle(g_navAnim, kNavItems, -1);
            Snap(hwnd, dir, L"profile");
            g_screen = Screen::Browser;
            g_mpFocus = 0;
            g_selected = 0;
            settle(g_serverAnim, 10, 0);
            settle(g_buttonAnim, 5, -1);
            Snap(hwnd, dir, L"browser");
            g_screen = Screen::Lobby;
            g_lobbyName = L"BozakVI Freeroam";
            g_lobbyMotd = L"Welcome! Type /help for the commands.";
            g_lobbyPlayers = { g_playerName, L"VI", L"Nina" };
            g_chat = { L"\x2022 VI joined.", L"Server : Welcome VI! Type /help for the commands.", L"VI : salut !",
                       L"\x2022 " + g_playerName + L" joined.", L"Players : 3: " + g_playerName + L" [1], VI [2] (in game), Nina [3]" };
            settle(g_lobbyAnim, 3, 0);
            g_profiles[L"VI"] = { "123456789012345678", "" };
            Snap(hwnd, dir, L"lobby");
            // Friends: one online (on the first server), one not.
            g_friends = { { "123456789012345678", L"VI", "" }, { "223456789012345678", L"Nina", "" } };
            g_seen["123456789012345678"] = { L"BozakVI Freeroam", L"127.0.0.1:30120", GetTickCount64() };
            g_screen = Screen::Friends;
            g_friendFocus = 0;
            Snap(hwnd, dir, L"friends");
            // Initialisation (waiting for Discord, then failed).
            g_screen = Screen::Init;
            g_initState = InitState::Shaders;
            Snap(hwnd, dir, L"shaders");
            const int langBefore = g_lang;
            g_lang = 1;
            Snap(hwnd, dir, L"shaders-fr");
            g_lang = langBefore;
            g_initState = InitState::Choose;
            Snap(hwnd, dir, L"login");
            g_initState = InitState::Browser;
            Snap(hwnd, dir, L"init");
            g_initState = InitState::Failed;
            g_initError = L"Discord est injoignable : vérifiez votre connexion Internet.";
            g_initFocus = 0;
            settle(g_initAnim, 2, 0);
            Snap(hwnd, dir, L"init-failed");
            g_initState = InitState::Done;
        }
        ShowScreen(hwnd, Screen::Settings);
        if (g_rows.size() > 3)
        {
            g_rowFocus = 2;
            for (std::size_t i = 0; i < g_rowAnim.size(); ++i)
                g_rowAnim[i].hover = static_cast<int>(i) == g_rowFocus ? 1.0f : 0.0f;
        }
        Snap(hwnd, dir, L"settings");
        if (!IsMp())
        {
            ShowScreen(hwnd, Screen::Updates);
            Snap(hwnd, dir, L"updates");
            // The benchmark's results screen, with made-up figures.
            g_benchOk = true;
            g_benchReport = L"VIEngine Benchmark  2026-12-10 10:58  (4 min, Quality, 60 FPS cap)\n\n"
                            L"FPS          average 58.7   min 41.2   max 60.0\n"
                            L"Lows         1 % 44.9   0.1 % 38.3\n"
                            L"Frame time   average 17.0 ms   99th 22.3 ms\n"
                            L"Stutters     3 (> 50 ms)\n\n"
                            L"GPU          NVIDIA GeForce RTX 4070  (driver 581.15)   use 92 %   VRAM 9.8 / 12.0 GB\n"
                            L"CPU          AMD Ryzen 7 7800X3D   use 38 %\n"
                            L"RAM          21.4 / 32.0 GB\n"
                            L"Windows      11 Pro 24H2 (26100)";
            g_benchFocus = 0;
            g_benchCopied = true;
            for (int b = 0; b < 3; ++b)
                g_benchAnim[b].hover = b == 0 ? 1.0f : 0.0f;
            ShowScreen(hwnd, Screen::Bench);
            Snap(hwnd, dir, L"benchmark");
        }
    }

    // --- Actions ---------------------------------------------------------------------------
    // Settings > Advanced: Content\mods in the Explorer (made when missing).
    void OpenModsFolder(HWND hwnd)
    {
        const fs::path dir = g_content / L"mods";
        std::error_code ec;
        fs::create_directories(dir, ec);
        ShellExecuteW(hwnd, L"explore", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    // Installed by the older solo-only setup: multiplayer is greyed out and nothing opens it (menu, --vimp, vimp:// links).
    bool SoloOnly()
    {
        static const bool solo = [] {
            std::ifstream in(g_content / L"config" / L"install-mode.txt");
            std::string mode;
            return (in >> mode) && mode == "solo";
        }();
        return solo;
    }

    bool MultiplayerOnly()
    {
        std::ifstream in(g_content / L"config" / L"install-mode.txt");
        std::string mode;
        return (in >> mode) && mode == "vimp";
    }

    // The external build is the player's own program for the offline tile (any .exe they pick). Online sessions
    // always use our own engine and never send a session ticket to a third-party program.
    bool IsExternalBuild(const fs::path& path)
    {
        const auto exe = path.filename().wstring();
        std::error_code ec;
        if (!path.is_absolute() || path.root_name().wstring().size() != 2 || _wcsicmp(path.extension().c_str(), L".exe") != 0)
            return false;
        for (const auto* ours : { L"VIEngine.exe", L"VI Launcher.exe", L"Launch Server.exe", L"VIMP.exe", L"VI-Uninstall.exe" })
            if (!_wcsicmp(exe.c_str(), ours)) return false;
        return fs::is_regular_file(path, ec);
    }

    bool ChooseOfflineBuild(HWND hwnd, bool launch, bool change = false)
    {
        const auto pref = g_content / L"data" / L"offline-build.txt";
        std::ifstream input(pref, std::ios::binary);
        std::string saved;
        std::getline(input, saved);
        input.close();
        fs::path path = Widen(saved);
        if (change || !IsExternalBuild(path))
        {
            HMENU menu = CreatePopupMenu();
            if (!menu) return false;
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"VIEngine  ·  Build hors ligne");
            AppendMenuW(menu, MF_STRING, 1000, L"Parcourir…  votre build (.exe)");
            AppendMenuW(menu, MF_STRING, 1001, L"Plus tard");
            RECT rect{};
            GetWindowRect(hwnd, &rect);
            const int id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_CENTERALIGN | TPM_VCENTERALIGN,
                (rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2, 0, hwnd, nullptr);
            DestroyMenu(menu);
            if (id == 1000)
            {
                wchar_t file[MAX_PATH]{};
                OPENFILENAMEW dialog{};
                dialog.lStructSize = sizeof(dialog);
                dialog.hwndOwner = hwnd;
                dialog.lpstrFilter = L"Build (.exe)\0*.exe\0";
                dialog.lpstrFile = file;
                dialog.nMaxFile = MAX_PATH;
                dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
                if (!GetOpenFileNameW(&dialog)) return false;
                path = file;
            }
            else return false;
            if (!IsExternalBuild(path)) return false;
            std::error_code ec;
            fs::create_directories(pref.parent_path(), ec);
            std::ofstream out(pref, std::ios::binary | std::ios::trunc);
            if (!(out << Narrow(path.wstring())).flush())
            {
                MessageBoxW(hwnd, L"Choix non enregistré.", L"VIEngine", MB_ICONWARNING);
                return false;
            }
        }
        g_offlineBuildLabel = path.parent_path().filename().wstring() + L" / " + path.filename().wstring();
        InvalidateRect(hwnd, nullptr, FALSE);
        if (!launch) return true;
        const auto title = GameTitle();
        if (title.empty()) return false;
        if (MessageBoxW(hwnd, (L"Lancer hors ligne ?\n" + path.wstring()).c_str(),
                        L"VIEngine", MB_YESNO | MB_ICONQUESTION) != IDYES) return false;
        std::wstring cmd = L"\"" + path.wstring() + L"\" run \"" + title.wstring() + L"\" --execute";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        LegacyGameGuard instance;
        if (!instance.acquire())
        {
            MessageBoxW(hwnd, L"Un jeu est déjà lancé.", L"VIEngine", MB_ICONERROR);
            return false;
        }
        // Only the game lock can be inherited by a third-party executable.
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        std::vector<BYTE> storage(bytes);
        STARTUPINFOEXW external{};
        external.StartupInfo = si;
        external.StartupInfo.cb = sizeof(external);
        external.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!bytes || !InitializeProcThreadAttributeList(external.lpAttributeList, 1, 0, &bytes)) return false;
        const BOOL started = UpdateProcThreadAttribute(external.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            &instance.handle, sizeof(HANDLE), nullptr, nullptr) &&
            CreateProcessW(path.c_str(), cmd.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT, nullptr,
                           path.parent_path().c_str(), &external.StartupInfo, &pi);
        DeleteProcThreadAttributeList(external.lpAttributeList);
        if (!started)
        {
            MessageBoxW(hwnd, L"Impossible de lancer cette build.", L"VIEngine", MB_ICONERROR);
            return false;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }

    // After a launch: VIEngine shows its own loading screen in the game's window, so the launcher
    // just goes (VIMP stays, hidden, for the multiplayer layer, until the game ends). An older
    // runner (IVGame) still gets the launcher's full-screen cover.
    void AfterLaunch(HWND hwnd)
    {
        ShowWindow(hwnd, SW_HIDE);
        if (!IsViSp(RunnerPath()))
        {
            ShowSplash();
            return;
        }
        // The loading screen's music, played here (hidden) while VIEngine compiles its shaders:
        // Solo Play stops only the launcher stream before the title plays Bink.
        // Multiplayer keeps the server music until the loading cover goes away.
        static HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, L"Local\\VIEngine.MusicStop");
        if (stop)
            ResetEvent(stop);
        const bool mp = IsMp();
        if (HANDLE t = CreateThread(nullptr, 0, [](LPVOID mpFlag) -> DWORD
            {
                const fs::path music = mpFlag ? ServerMusicFile() : ExtractMusic();   // VIMP: only the server's music, else none
                const bool playing = g_music > 0 && !music.empty() &&
                    mciSendStringW((L"open \"" + music.wstring() + L"\" type mpegvideo alias vimusic").c_str(), nullptr, 0, nullptr) == 0;
                if (playing)
                {
                    mciSendStringW((L"setaudio vimusic volume to " + std::to_wstring(g_music * 10)).c_str(), nullptr, 0, nullptr);
                    mciSendStringW(L"play vimusic repeat", nullptr, 0, nullptr);
                    HANDLE waits[2]{};
                    DWORD n = 0;
                    for (HANDLE h : { stop, g_runner })
                        if (h)
                            waits[n++] = h;
                    if (n)
                        WaitForMultipleObjects(n, waits, FALSE, 60 * 60 * 1000);
                    for (int v = mpFlag ? g_music : 0; v > 0; v -= 5)
                    {
                        mciSendStringW((L"setaudio vimusic volume to " + std::to_wstring(v * 10)).c_str(), nullptr, 0, nullptr);
                        Sleep(25);
                    }
                    mciSendStringW(L"close vimusic", nullptr, 0, nullptr);
                }
                // Debug mode (solo): the launcher stays, hidden, until the game ends: its log window
                // (debug_overlay.inc) belongs to this process and went away with it once the game loaded.
                if (!mpFlag && !g_benchActive && g_debug && g_runner)
                    WaitForSingleObject(g_runner, INFINITE);
                if (!mpFlag && !g_benchActive)
                    PostMessageW(g_main, kGameEnded, 0, 0);   // solo: the launcher's work is done (a benchmark shows its results)
                return 0;
            }, mp ? reinterpret_cast<LPVOID>(1) : nullptr, 0, nullptr))
            CloseHandle(t);
        else if (!mp && !g_debug)
            DestroyWindow(hwnd);
        if (!g_benchName.empty() && g_runner)
        {
            // Benchmark: the results once the game has closed.
            CreateThread(nullptr, 0, [](LPVOID) -> DWORD
            {
                WaitForSingleObject(g_runner, INFINITE);
                PostMessageW(g_main, kBenchDone, 0, 0);
                return 0;
            }, nullptr, 0, nullptr);
        }
        if (mp && g_runner)
        {
            CreateThread(nullptr, 0, [](LPVOID) -> DWORD
            {
                WaitForSingleObject(g_runner, INFINITE);
                PostMessageW(g_main, kGameEnded, 0, 0);
                return 0;
            }, nullptr, 0, nullptr);
        }
    }

    void Play(HWND hwnd)
    {
        if (g_iniDirty)
            SaveSettingsIni();
        AllowSetForegroundWindow(ASFW_ANY);
        if (Launch())
        {
            AfterLaunch(hwnd);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // VIMP, and solo since 2026-12-18 (user: the launcher follows its Display setting): full screen (a
    // borderless window over its monitor) or the usual window.
    void ApplyMpDisplay(HWND hwnd)
    {
        // VIMP: 0 full screen, 1 borderless, 2 window. Solo (Display): 0 full screen, 1 windowed, 2 borderless.
        const int mode = IsMp() ? g_mpDisplay : g_launcherDisplay == 1 ? 2 : g_launcherDisplay == 2 ? 1 : 0;
        g_full = mode != 2;
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(mon, &mi);
        if (g_full)
        {
            SetWindowLongPtrW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
            const RECT m = mi.rcMonitor;
            // Solo is never on top: its game's window must come over it.
            SetWindowPos(hwnd, mode == 0 && IsMp() ? HWND_TOPMOST : HWND_NOTOPMOST, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        }
        else
        {
            // A window the launcher's size at this screen's scale (DPI).
            const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
            SetWindowLongPtrW(hwnd, GWL_STYLE, style | WS_VISIBLE);
            // (Solo: the launcher's own size, as it opens: its window is not drawn at the screen's scale.)
            const UINT dpi = IsMp() ? GetDpiForWindow(hwnd) : 96;
            RECT r{ 0, 0, MulDiv(kWidth, dpi, 96), MulDiv(kHeight, dpi, 96) };
            if (IsMp())
                AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
            else
                AdjustWindowRect(&r, style, FALSE);
            const RECT w = mi.rcWork;
            const int ww = r.right - r.left, wh = r.bottom - r.top;
            SetWindowPos(hwnd, HWND_NOTOPMOST, std::max<int>(w.left, w.left + (w.right - w.left - ww) / 2), std::max<int>(w.top, w.top + (w.bottom - w.top - wh) / 2), ww, wh,
                         SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        }
        Layout(LogicalRect(hwnd));
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // Settings > Benchmark: explained first, then the game with VIEngine's measure on.
    // The frame generation a benchmark turned off, put back (its value; empty: nothing to put back).
    std::wstring g_benchFrameGen;
    void RestoreBenchFrameGen()
    {
        if (g_benchFrameGen.empty())
            return;
        for (Option& o : g_options)
            if (o.key == L"frame_generation")
                o.value = g_benchFrameGen;
        g_benchFrameGen.clear();
        SaveSettingsIni();
        LayerLog(L"benchmark: frame generation turned back on");
    }

    void StartBenchmark(HWND hwnd)
    {
        const wchar_t* about = T(
            L"The benchmark launches the game.\n\n"
            L"1. Wait for the loading screen and the intro: nothing is measured there.\n"
            L"2. Play normally (drive, walk around the city) for the time chosen in Benchmark length: the measure starts by itself once you are in the game world.\n"
            L"3. The game closes by itself at the end, and the results are shown: average, minimum and maximum FPS, 1% and 0.1% low, frame time (ms), stutters, GPU, VRAM, CPU and RAM use, your settings and your PC.\n\n"
            L"The results are saved in Content\\data\\benchmark (text and frame times in CSV). Closing the game earlier cancels the benchmark.\n\nStart?",
            L"Le benchmark lance le jeu.\n\n"
            L"1. Attendez l'écran de chargement et l'intro : rien n'est mesuré pendant ce temps.\n"
            L"2. Jouez normalement (roulez, baladez-vous en ville) pendant la durée choisie dans Durée du benchmark : la mesure démarre toute seule une fois dans le monde du jeu.\n"
            L"3. Le jeu se ferme tout seul à la fin et les résultats s'affichent : FPS moyens, minimum et maximum, 1 % et 0,1 % low, temps par image (ms), saccades, utilisation GPU, VRAM, CPU et RAM, vos réglages et votre PC.\n\n"
            L"Les résultats sont enregistrés dans Content\\data\\benchmark (texte et temps par image en CSV). Fermer le jeu avant annule le benchmark.\n\nLancer ?");
        // Frame generation is off while it measures (generated frames are not the game's real ones), and put
        // back as it was when the results show (2026-12-13, the user's call).
        const std::wstring text = std::wstring(T(L"Frame generation is turned off during the benchmark (only the game's real frames are measured), then turned back on.",
                                                 L"La génération d'images est désactivée pendant le benchmark (seules les vraies images du jeu sont mesurées), puis réactivée.")) +
                                  L"\n\n" + about;
        if (MessageBoxW(hwnd, text.c_str(), L"VIEngine Benchmark", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK)
            return;
        g_benchFrameGen.clear();
        for (Option& o : g_options)
        {
            if (o.key != L"frame_generation")
                continue;
            // its "off" value as the settings file lists it (0, off, false, disabled), else its first one
            std::wstring off = o.values.empty() ? std::wstring(L"0") : o.values.front();
            for (const std::wstring& v : o.values)
                if (_wcsicmp(v.c_str(), L"0") == 0 || _wcsicmp(v.c_str(), L"off") == 0 || _wcsicmp(v.c_str(), L"false") == 0 || _wcsicmp(v.c_str(), L"disabled") == 0)
                    off = v;
            if (_wcsicmp(o.value.c_str(), off.c_str()) != 0)
            {
                g_benchFrameGen = o.value;
                o.value = off;
                g_iniDirty = true;
                LayerLog(L"benchmark: frame generation turned off (was " + g_benchFrameGen + L")");
            }
        }
        g_benchName = L"benchmark-" + BenchNow(true);
        g_benchActive = true;
        if (g_iniDirty)
            SaveSettingsIni();
        AllowSetForegroundWindow(ASFW_ANY);
        if (Launch())
            AfterLaunch(hwnd);
        else
        {
            g_benchName.clear();
            g_benchActive = false;
            RestoreBenchFrameGen();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void ShowScreen(HWND hwnd, Screen s)
    {
        g_screen = s;
#ifdef VI_MP
        g_picBubble = false;
#endif
        g_status.clear();
        if (s == Screen::Settings)
        {
            ReadPrefs();   // shared with VI Launcher / VIMP: what the other one changed shows here
            LoadSettingsIni();
            BuildRows();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void InitButton(HWND hwnd, int b);
    RECT g_launcherRect{};
    void EnterVimp(HWND hwnd)
    {
        if (SoloOnly()) return;
        if (!IsMp()) {
            GetWindowRect(hwnd,&g_launcherRect);
            g_mpMode = true;
            LoadMyPicture();
            LoadFriends();
            if (!g_mpBanner) g_mpBanner = LoadImageResource(25,960);
            if (!g_worldMap) g_worldMap = LoadImageResource(26,1600);
            g_bgSize[1] = {};
            g_status.clear();
        }
        SetWindowTextW(hwnd,L"VIEngine");
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(LoadIconW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(2))));
        if (!wcsstr(GetCommandLineW(),L"--test-full=")) ApplyMpDisplay(hwnd);
        Layout(LogicalRect(hwnd));
        g_screen = Screen::Init;
        g_shadersReady = HasPreparedShaders();
        g_initFocus = 0;
        if (g_shadersReady)
        {
            if (!LoadDiscordToken().empty()) StartInit(hwnd);
            else { g_initState = InitState::Choose; InitButton(hwnd,1); }
            MenuMusicApply();
        }
        else
        {
            g_initState = InitState::Shaders;
            BeginBrandIntro(hwnd);
        }

        InvalidateRect(hwnd,nullptr,FALSE);
    }

    void ActivateTile(HWND hwnd, int i)
    {
        switch (i)
        {
        case 0: BeginBrandIntro(hwnd); break;
        case 1: ShellExecuteW(hwnd, L"open", kDiscordUrl, nullptr, nullptr, SW_SHOWNORMAL); break;   // the community: news and updates
        case 2:
        {
            EnterVimp(hwnd);
            break;
        }
        default: ShowScreen(hwnd, Screen::Settings); break;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void MpButton(HWND hwnd, int b)
    {
        switch (b)
        {
        case 0:   // Join: the server, then its lobby (players, chat); the game from the lobby's Play
            if (g_address.empty())
                g_status = T(L"Choose a server or type an address.", L"Choisissez un serveur ou saisissez une adresse.");
            else if (g_net == INVALID_SOCKET && !g_passwordPrompt)
            {
                const auto address = g_address;
                std::wstring password;
                const auto found = std::find_if(g_servers.begin(), g_servers.end(), [&](const ServerRow& s) { return s.address == address; });
                if (found != g_servers.end() && found->locked)
                {
                    const auto name = found->name;
                    password = AskPassword(hwnd, name);
                    if (password.empty() || g_net != INVALID_SOCKET) break;
                }
                g_netStatus = T(L"Connecting...", L"Connexion...");
                g_status = g_netStatus;
                NetConnect(password.empty() ? address : password + L"@" + address);
            }
            break;
        case 1:   // Host: Launch Server in its own window (its console: commands, players, bans), then join it
        {
            const fs::path server = g_content / L"Server" / L"Launch Server.exe";
            if (fs::exists(server))
                StatHost();   // achievements: a server hosted
            if (!fs::exists(server))
            {
                g_status = T(L"Server\\Launch Server.exe not found in the game folder.", L"Server\\Launch Server.exe introuvable dans le dossier du jeu.");
                break;
            }
            if (!ServerRunning())
            {
                // Its own console window, as when started from the folder; it keeps running after VIMP closes.
                std::wstring cmd = L"\"" + server.wstring() + L"\" --no-setup";
                STARTUPINFOW si{ sizeof(si) };
                PROCESS_INFORMATION pi{};
                if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, server.parent_path().c_str(), &si, &pi))
                {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                }
            }
            // Joined as soon as it listens (a first start can take a few seconds: resources, server list).
            for (int tries = 0; tries < 25; ++tries)
            {
                SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                sockaddr_in a{};
                a.sin_family = AF_INET;
                a.sin_port = htons(static_cast<u_short>(kDefaultPort));
                a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                const bool up = probe != INVALID_SOCKET && connect(probe, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
                if (probe != INVALID_SOCKET)
                    closesocket(probe);
                if (up)
                    break;
                Sleep(200);
            }
            g_address = L"127.0.0.1:" + std::to_wstring(kDefaultPort);
            g_netStatus = T(L"Starting your server...", L"Démarrage de votre serveur...");
            g_status = g_netStatus;
            NetConnect(g_address);
            break;
        }
        case 2:
            RefreshPings();
            break;
        case 3:
            ShowScreen(hwnd, Screen::Settings);
            break;
        default:
            NetLeave();
            if (MultiplayerOnly()) { DestroyWindow(hwnd); break; }
            MenuMusicStop();
            g_mpMode = false;
            g_full = false;
            g_bgSize[1] = {};
            g_webJoin.clear();
            g_pendingJoin.clear();
            SetWindowTextW(hwnd,kAppTitle);
            SendMessageW(hwnd,WM_SETICON,ICON_BIG,reinterpret_cast<LPARAM>(LoadIconW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(1))));
            SetWindowLongPtrW(hwnd,GWL_STYLE,WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_VISIBLE);
            const auto& rect = g_launcherRect;
            SetWindowPos(hwnd,HWND_NOTOPMOST,rect.left,rect.top,rect.right-rect.left,rect.bottom-rect.top,SWP_FRAMECHANGED|SWP_SHOWWINDOW);
            if (g_launcherDisplay != 1) ApplyMpDisplay(hwnd);   // solo full screen (Settings > Launcher window)
            ShowScreen(hwnd,Screen::Menu);
            Layout(LogicalRect(hwnd));
            break;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // VIMP's side bar: an item chosen (0 Profile, 1 Servers, 2 Friends, 3 Settings, 4 Quit).
    void NavGo(HWND hwnd, int i)
    {
        if (i < 0 || i >= kNavItems || !NavEnabled(i) || (i == NavIndex() && g_screen != Screen::Account))
            return;
        if (g_screen == Screen::Settings && g_iniDirty)
            SaveSettingsIni();
        switch (i)
        {
        case 0: ShowScreen(hwnd, Screen::Profile); break;
        case 1:
            ShowScreen(hwnd, Screen::Account);
            g_accFocus = 0;
            break;
        case 2: ShowScreen(hwnd, Screen::Browser); break;
        case 3:
            ShowScreen(hwnd, Screen::Friends);
            RefreshFriends();   // where they are now
            break;
        case kNavSettings: ShowScreen(hwnd, Screen::Settings); break;
        default: MpButton(hwnd, 4); return;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // The previous / next item of the side bar (keys Page up / Page down, the pad's LB / RB).
    void NavStep(HWND hwnd, int dir)
    {
        const int at = std::max(0, NavIndex());
        for (int k = 1; k < kNavItems - 1; ++k)
        {
            const int i = (at + dir * k + 4 * (kNavItems - 1)) % (kNavItems - 1);   // Quit is left out
            if (NavEnabled(i))
            {
                NavGo(hwnd, i);
                return;
            }
        }
    }

    // Home's Play online: opens the server list (the player picks the server; nothing joins on its own).
    void QuickJoin(HWND hwnd)
    {
        ShowScreen(hwnd, Screen::Browser);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // Home's two buttons: 0 Play online, 1 Rejoin the last session (no session yet: the server list).
    void ProfileCard(HWND hwnd, int i)
    {
        if (i == 0)
            QuickJoin(hwnd);
        else if (const ServerRow* last = LastSession())
        {
            g_address = last->address;
            ShowScreen(hwnd, Screen::Browser);
            MpButton(hwnd, 0);
        }
        else
            ShowScreen(hwnd, Screen::Browser);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // Home's main menu (row i -> kHomeIds[i]): 0 Play online, 2 Solo (VI Launcher), 3 Server browser,
    // 4 Profile and friends, 5 Settings, 6 Quit. No Host row: a server is hosted with the dedicated server.
    void HomeMenu(HWND hwnd, int i)
    {
        switch (kHomeIds[std::clamp(i, 0, kHomeItems - 1)])
        {
        case 0: ProfileCard(hwnd, 0); return;
        case 2:
            if (!MultiplayerOnly()) MpButton(hwnd, 4);
            else if (ChooseOfflineBuild(hwnd, true)) { NetLeave(); DestroyWindow(hwnd); }
            return;
        case 3: ShowScreen(hwnd, Screen::Browser); break;
        case 4:
            ShowScreen(hwnd, Screen::Friends);
            RefreshFriends();
            break;
        case 5: ShowScreen(hwnd, Screen::Settings); break;
        default:
            NetLeave();
            DestroyWindow(hwnd);
            return;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // Profile: 0 choose a picture (copied next to VIMP.ini), 1 back to Discord's picture.
    void AccountButton(HWND hwnd, int b)
    {
        std::error_code ec;
        if (b == 1)
            fs::remove(MyPictureFile(), ec);
        else
        {
            wchar_t file[MAX_PATH] = L"";
            OPENFILENAMEW of{};
            of.lStructSize = sizeof(of);
            of.hwndOwner = hwnd;
            of.lpstrFilter = L"Images (PNG, JPEG, BMP, GIF)\0*.png;*.jpg;*.jpeg;*.bmp;*.gif\0";
            of.lpstrFile = file;
            of.nMaxFile = MAX_PATH;
            of.lpstrTitle = T(L"Your profile picture", L"Votre image de profil");
            of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&of))
                return;
            fs::copy_file(file, MyPictureFile(), fs::copy_options::overwrite_existing, ec);
        }
        LoadMyPicture();
        if (b == 0 && !g_myPicture)
        {
            fs::remove(MyPictureFile(), ec);
            MessageBoxW(hwnd, T(L"This picture could not be read.", L"Cette image n'a pas pu être lue."), L"VIEngine", MB_OK | MB_ICONWARNING);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // The server list's two lists: 0 public (master list), 1 recent.
    void ShowList(HWND hwnd, int tab)
    {
        if (tab == g_listTab)
            return;
        g_listTab = tab;
        g_selected = -1;
        g_mpFocus = 0;
        RefreshPings();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // Friends: the row shown at k (online first) -> its index in g_friends.
    int FriendAt(int k)
    {
        std::vector<int> order(g_friends.size());
        for (std::size_t i = 0; i < order.size(); ++i)
            order[i] = static_cast<int>(i);
        // The same order as the list (on a server, online, offline), from the first one shown.
        const auto rank = [](const Friend& f) { return FriendSeen(f.id) ? 2 : f.online ? 1 : 0; };
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return rank(g_friends[a]) > rank(g_friends[b]); });
        k += g_friendScroll;
        return k >= 0 && k < static_cast<int>(order.size()) ? order[k] : -1;
    }

    void JoinFriend(HWND hwnd, int i)
    {
        if (i < 0 || i >= static_cast<int>(g_friends.size()))
            return;
        const Seen* seen = FriendSeen(g_friends[i].id);
        const std::wstring address = seen && !seen->address.empty() ? seen->address : g_friends[i].server;
        if (!address.empty() && address != L"local")
        {
            g_address = address;
            ShowScreen(hwnd, Screen::Browser);
            MpButton(hwnd, 0);
        }
    }

    // Friends' side: 0 add the typed Discord id, 1 refresh where they are.
    void FriendButton(HWND hwnd, int b)
    {
        if (b == 0)
        {
            if (g_friendInput.size() >= 15 && g_friendInput.find_first_not_of(L"0123456789") == std::wstring::npos)
            {
                AddFriend(Narrow(g_friendInput), L"", "");
                g_friendInput.clear();
                g_status.clear();
                RefreshFriends();
            }
            else
                g_status = T(L"A Discord id is a number of 17 to 20 digits (Discord: Settings > Advanced > Developer mode, then right click > Copy User ID).",
                             L"Un ID Discord est un nombre de 17 à 20 chiffres (Discord : Paramètres > Avancés > Mode développeur, puis clic droit > Copier l'identifiant).");
        }
        else if (b == 2)
        {
            // Copy my Discord id: what a friend types to add this player.
            const std::wstring id = Widen(g_discordId);
            bool copied = false;
            if (!id.empty() && OpenClipboard(hwnd))
            {
                EmptyClipboard();
                if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (id.size() + 1) * sizeof(wchar_t)))
                {
                    if (void* p = GlobalLock(mem))
                    {
                        memcpy(p, id.c_str(), (id.size() + 1) * sizeof(wchar_t));
                        GlobalUnlock(mem);
                        copied = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
                    }
                    if (!copied)
                        GlobalFree(mem);
                }
                CloseClipboard();
            }
            g_status = copied ? T(L"Your Discord id is copied: send it to a friend so they can add you.", L"Votre ID Discord est copié : envoyez-le à un ami pour qu'il vous ajoute.")
                              : T(L"No Discord id yet: link Discord first.", L"Pas encore d'ID Discord : liez d'abord Discord.");
        }
        else
            RefreshFriends();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // Initialisation's buttons: browser state 0 = open Discord's page again; failed 0 = try again, 1 = quit.
    void InitButton(HWND hwnd, int b)
    {
        if (g_initState == InitState::Shaders)
        {
            if (b != 0) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return; }
            g_initState = InitState::Preparing;
            MenuMusicStop();      // the loading music instead of the menus' (PrepareMusic)
            PrepareMusic(true);
            g_initError.clear();
            g_status.clear();
            if (!Launch(true))
            {
                PrepareMusic(false);
                MenuMusicApply();
                g_initState = InitState::Shaders;
                g_initError = g_status.empty() ? T(L"Check the game folder and retry.",L"Vérifiez le dossier du jeu et réessayez.") : g_status;
            }
            else ShowWindow(hwnd,SW_HIDE);
            InvalidateRect(hwnd,nullptr,FALSE);
            return;
        }
        if (g_initState == InitState::Choose && b == 0)
            StartInit(hwnd);
        else if (g_initState == InitState::Choose && b == 1)
        {
            g_pcLogin.store(true);
            g_discordId.clear();
            g_discordToken.clear();
            g_discordName.clear();
            g_discordAvatar.clear();
            g_initState = InitState::Done;
            g_listTab = 0;
            ShowScreen(hwnd, Screen::Profile);
            RefreshPings();
        }
        else if (g_initState == InitState::Browser && b == 0)
            ShellExecuteW(nullptr, L"open", DiscordAuthUrl().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        else if (g_initState == InitState::Failed && b == 0)
            StartInit(hwnd);
        else if (g_initState == InitState::Failed && b == 1)
        {
            g_initState = InitState::Choose;
            g_initFocus = 0;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // A line from the server.
    void OnNetLine(HWND hwnd, const std::wstring& line, bool fromServer)
    {
        const std::vector<std::wstring> f = Fields(line);
        const std::wstring& cmd = f[0];
        // The launcher's own events: only the launcher posts them, a server's line with one of these
        // names is dropped (security review, finding 7).
        if (fromServer)
        {
            static const wchar_t* const kOwn[] = { L"DISCORDTOKEN", L"DISCORDOK", L"DISCORDBAD", L"DISCORDFAIL", L"SERVERADDR", L"FAILED", L"CLOSED" };
            for (const wchar_t* own : kOwn)
                if (cmd == own)
                    return;
        }
        if ((cmd == L"DISCORDTOKEN" || cmd == L"DISCORDFAIL") && IsIconic(hwnd))
        {
            ShowWindow(hwnd, SW_RESTORE);   // back from the browser
            SetForegroundWindow(hwnd);
        }
        // VIMP's Discord sign-in (Initialisation).
        if (cmd == L"DISCORDTOKEN" && f.size() >= 2)
        {
            g_discordToken = Narrow(f[1]);
            SaveDiscordToken(g_discordToken);
            g_initState = InitState::Checking;
            CheckDiscord(g_discordToken);
        }
        else if (cmd == L"DISCORDOK" && f.size() >= 3)
        {
            // Back from the browser's Discord page: VIMP in front again.
            if (IsIconic(hwnd))
            {
                ShowWindow(hwnd, SW_RESTORE);
                ApplyMpDisplay(hwnd);
                SetForegroundWindow(hwnd);
            }
#if defined(VI_MP) && defined(VIMP_SOCIAL_SDK)
            social::Start();   // friends, Rich Presence and the global chat (linked once on this PC)
#endif
            g_discordId = Narrow(f[1]);
            g_discordName = f[2];
            g_discordAvatar = f.size() >= 4 ? Narrow(f[3]) : std::string();
            g_initState = InitState::Done;
            FetchAvatar(g_discordId, g_discordAvatar);
            // The first time, the in-game name is the Discord name.
            if (g_playerName == L"Username" || g_playerName.empty())
            {
                std::wstring name;
                for (const wchar_t ch : g_discordName)
                    if ((iswalnum(ch) || ch == L'_' || ch == L'-' || (ch == L' ' && !name.empty() && name.back() != L' ')) && name.size() < 20)
                        name += ch;
                if (!name.empty())
                {
                    g_playerName = name;
                    WritePrefs();
                }
            }
            if (g_screen == Screen::Init)
                ShowScreen(hwnd, Screen::Profile);
            if (!g_webJoin.empty()) g_listTab = 0;
            RefreshPings();
            RefreshFriends();
            for (const Friend& fr : g_friends)
                FetchAvatar(fr.id, fr.avatar);
        }
        else if (cmd == L"DISCORDBAD")
        {
            // The kept token is no longer good: Discord's page again.
            ForgetDiscordToken();
            g_discordToken.clear();
            g_initState = InitState::Browser;
            DiscordBrowserLogin();
        }
        else if (cmd == L"DISCORDFAIL")
        {
            const std::wstring why = f.size() >= 2 ? f[1] : L"";
            g_initState = InitState::Failed;
            g_initError = why == L"net" ? T(L"Discord cannot be reached: check your Internet connection.", L"Discord est injoignable : vérifiez votre connexion Internet.")
                        : why == L"port" ? T(L"Discord sign-in: port 53134 is busy (another VIEngine?).", L"Connexion Discord : le port 53134 est occupé (un autre VIEngine ?).")
                        : why == L"timeout" ? T(L"Discord sign-in took too long.", L"La connexion Discord a pris trop de temps.")
                                            : T(L"Discord sign-in cancelled: VIEngine needs it.", L"Connexion Discord annulée : VIEngine en a besoin.");
        }
        // Joining a server: it asks who we are.
        else if (cmd == L"NEEDPC")
        {
            if (g_pcLogin.load() && f.size() >= 2 && !f[1].empty())
                NetSend(HwidLine(Narrow(f[1])));
            else
                NetLeave();
        }
        else if (cmd == L"NEEDDISCORD")
        {
            if (g_pcLogin.load() || g_discordToken.empty())
            {
                NetLeave();
                if (MessageBoxW(hwnd, T(L"This server requires Discord. Sign in now?", L"Ce serveur exige Discord. Se connecter maintenant ?"),
                    L"VIEngine", MB_YESNO | MB_ICONINFORMATION) == IDYES)
                    StartInit(hwnd);
            }
            else
            {
                NetSend(HwidLine(f.size() >= 2 ? Narrow(f[1]) : std::string()));   // this PC, for the server's bans
                NetSend(L"DISCORD\t" + Widen(g_discordToken));
            }
        }
        else if (cmd == L"NEEDAUTH")
        {
            g_status = T(L"This server is too old for this VIEngine.", L"Ce serveur est trop ancien pour ce VIEngine.");
            NetLeave();
        }
        else if (cmd == L"PROFILES")
        {
            // name|discord id|avatar per player: their pictures, and the + to add them as friends.
            // At most 128 players and 32-letter names (security review, finding 12).
            for (std::size_t i = 1; i < f.size() && i <= 128; ++i)
            {
                const auto a1 = f[i].find(L'|'), a2 = a1 == std::wstring::npos ? a1 : f[i].find(L'|', a1 + 1);
                if (a2 == std::wstring::npos || a1 == 0 || a1 > 32 || a2 - a1 - 1 > 20 || f[i].size() - a2 - 1 > 64)
                    continue;
                const std::wstring name = f[i].substr(0, a1);
                const std::string id = Narrow(f[i].substr(a1 + 1, a2 - a1 - 1)), avatar = Narrow(f[i].substr(a2 + 1));
                g_profiles[name] = { id, avatar };
                FetchAvatar(id, avatar);
                // A friend's name and picture follow their Discord profile.
                for (Friend& fr : g_friends)
                    if (fr.id == id && (fr.name != name || fr.avatar != avatar))
                    {
                        fr.name = name;
                        fr.avatar = avatar;
                        SaveFriends();
                    }
            }
        }
        else if (cmd == L"AUTHOK" && f.size() >= 2)
            g_discordName = f[1];
        else if (cmd == L"KICK" && f.size() >= 2 && f[1].rfind(L"Wrong or missing password", 0) == 0 && g_address.find(L'@') == std::wstring::npos)
        {
            // A server with a password, joined without it: asked, then joined again with it.
            const std::wstring server = g_address;
            const std::wstring password = AskPassword(hwnd, server);
            if (password.empty())
                g_status = T(L"This server has a password.", L"Ce serveur a un mot de passe.");
            else
            {
                NetLeave();
                g_netStatus = T(L"Connecting...", L"Connexion...");
                g_status = g_netStatus;
                NetConnect(password + L"@" + server);
            }
        }
        else if (cmd == L"KICK" && f.size() >= 2 && f[1].find(L"Version mismatch") != std::wstring::npos)
        {
            // Not the server's VI-Engine version: said in a box, in the player's language (English / French).
            const std::wstring& text = f[1];
            const auto cut = text.find(L"  /  ");
            const std::wstring said = cut == std::wstring::npos ? text : g_lang == 1 ? text.substr(cut + 5) : text.substr(0, cut);
            g_status = said;
            MessageBoxW(hwnd, said.c_str(), L"VIEngine", MB_OK | MB_ICONWARNING);
        }
        else if (cmd == L"AUTHFAIL" || cmd == L"KICK")
            g_status = f.size() >= 2 ? f[1] : cmd;
        else if (cmd == L"WELCOME")
        {
            g_lobbyName = f.size() >= 2 ? f[1] : L"";
            g_lobbyMotd = f.size() >= 3 ? f[2] : L"";
            g_serverId.clear();
            if (f.size() >= 4)
                for (const wchar_t ch : f[3])
                    if (g_serverId.size() < 32 && iswxdigit(ch))
                        g_serverId += ch;
            g_chat.clear();
            // No lobby: the page stays (Servers), saying the server is joined; the game starts once ready.
            g_status = T(L"Joining ", L"Connexion à ") + g_lobbyName + L"...";
            RememberServer(g_mpServer, g_lobbyName);   // the list keeps the servers joined
            g_srvLoading = {};
            g_autoPlay = true;                         // no lobby: the game starts once ready
        }
        else if (cmd == L"SERVERADDR" && f.size() >= 2)
            g_mpServer = f[1];
        else if (cmd == L"SESSION" && f.size() >= 2)
        {
            g_mpSession = f[1];
            MaybeAutoPlay(hwnd);
        }
        else if (cmd == L"LOADING")
        {
            OnServerLoading(f);
            MaybeAutoPlay(hwnd);
        }
        else if (cmd == L"FILES" || cmd == L"FILE" || cmd == L"FILESEND" || cmd == L"FDATA" || cmd == L"FEND")
        {
            OnServerFiles(cmd, f);
            if (cmd == L"FILESEND" || cmd == L"FEND")
                MaybeAutoPlay(hwnd);
        }
        else if (cmd == L"ASSETDATA" || cmd == L"ASSETEND")
        {
            OnServerAsset(f, cmd == L"ASSETEND");
            if (cmd == L"ASSETEND")
                MaybeAutoPlay(hwnd);
        }
        else if (cmd == L"PLAYERS")
        {
            g_lobbyPlayers.assign(f.begin() + 1, f.end());
#if defined(VI_MP) && defined(VIMP_SOCIAL_SDK)
            if (!g_lobbyName.empty())
                social::Presence(g_lobbyName, static_cast<int>(g_lobbyPlayers.size()), JoinedSlots());   // Discord: the players now
#endif
        }
        else if (cmd == L"CHAT" && f.size() >= 3)
            AddChat(f[1] == L"*" ? L"\x2022 " + f[2] : f[1] + L" : " + f[2]);
        else if (cmd == L"FAILED")
            g_status = f.size() >= 2 && !f[1].empty() ? f[1] : std::wstring(T(L"Could not reach the server.", L"Impossible de joindre le serveur."));
        else if (cmd == L"CLOSED")
        {
            if (g_screen == Screen::Lobby)
                g_screen = Screen::Browser;
            if (g_status.empty())
                g_status = T(L"Disconnected from the server.", L"Déconnecté du serveur.");
            g_lobbyPlayers.clear();
            g_mpSession.clear();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }


    void OnAct(HWND hwnd, Act act)
    {
        if (act == Act::None)
            return;
        // VIMP: Page up / down (LB / RB) go through the side bar; Left / Right too where they do nothing else.
        if (g_screen == Screen::Init)
        {
            // Initialisation: Try again / Quit (Back quits).
            const int count = (g_initState == InitState::Shaders || g_initState == InitState::Choose || g_initState == InitState::Failed) ? 2 : g_initState == InitState::Browser ? 1 : 0;
            if ((act == Act::Left || act == Act::Right) && count == 2)
                g_initFocus = 1 - g_initFocus;
            else if (act == Act::Ok && count)
                InitButton(hwnd, std::min(g_initFocus, count - 1));
            else if (act == Act::Back)
                MpButton(hwnd, 4);
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        // The server list: Left / Right go from one list to the other (public, recent).
        if (IsMp() && g_screen == Screen::Browser && (act == Act::Left || act == Act::Right))
        {
            ShowList(hwnd, std::clamp(g_listTab + (act == Act::Left ? -1 : 1), 0, 2));
            return;
        }
        // Settings: LB / RB (PgUp / PgDn) go from one section's tab to the next.
        if (!IsMp() && g_screen == Screen::Settings && (act == Act::PrevTab || act == Act::NextTab))   // VIMP: LB/RB are its pages
        {
            JumpSection(act == Act::PrevTab ? -1 : 1);
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        if (act == Act::PrevTab || act == Act::NextTab ||
            (IsMp() && (act == Act::Left || act == Act::Right) && (g_screen == Screen::Lobby || g_screen == Screen::Friends)))
        {
            if (IsMp())
                NavStep(hwnd, act == Act::PrevTab || act == Act::Left ? -1 : 1);
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        switch (g_screen)
        {
        case Screen::Init:
            break;
        case Screen::Account:
            if (act == Act::Up || act == Act::Left)
                g_accFocus = (g_accFocus + 2) % 3;
            else if (act == Act::Down || act == Act::Right)
                g_accFocus = (g_accFocus + 1) % 3;
            else if (act == Act::Ok && g_accFocus > 0)
                AccountButton(hwnd, g_accFocus - 1);
            else if (act == Act::Back)
                ShowScreen(hwnd, Screen::Profile);
            break;
        case Screen::Friends:
        {
            const int n = std::min(static_cast<int>(g_friends.size()), VisibleFriends()), total = n + 4;   // friends, the id field, Add, Refresh, Copy my id
            const int more = static_cast<int>(g_friends.size()) - VisibleFriends();
            if (act == Act::Up && g_friendFocus == 0 && g_friendScroll > 0)
                --g_friendScroll;   // past the top: the list moves
            else if (act == Act::Down && g_friendFocus == n - 1 && g_friendScroll < more)
                ++g_friendScroll;
            else if (act == Act::Up || act == Act::Down)
                g_friendFocus = (g_friendFocus + (act == Act::Up ? total - 1 : 1)) % total;
            else if (act == Act::Ok)
            {
                if (g_friendFocus < n)
                    JoinFriend(hwnd, FriendAt(g_friendFocus));
                else if (g_friendFocus == n)
                    FriendButton(hwnd, 0);
                else
                    FriendButton(hwnd, g_friendFocus - n - 1);
            }
            else if (act == Act::Back)
                ShowScreen(hwnd, Screen::Profile);
            break;
        }
        case Screen::Profile:
            // Home: Up / Down the main menu, Left / Right the mode Play online looks for.
            if (act == Act::Up || act == Act::Down)
                g_cardFocus = (g_cardFocus + (act == Act::Up ? kHomeItems - 1 : 1)) % kHomeItems;
            else if (act == Act::Left || act == Act::Right)
            {
                const int n = static_cast<int>(g_homeModeNames.size());
                if (n)
                    g_homeMode = (g_homeMode + 1 + (act == Act::Left ? n : 1)) % (n + 1) - 1;
            }
            else if (act == Act::Ok)
            {
                HomeMenu(hwnd, g_cardFocus);
                return;
            }
            else if (act == Act::Back)
                MpButton(hwnd, 4);
            break;
        case Screen::Menu:
            if (act == Act::Left && g_tileFocus != 0)
                g_tileFocus = 0;
            else if (act == Act::Right && g_tileFocus == 0)
                g_tileFocus = g_rightFocus;
            else if ((act == Act::Up || act == Act::Down) && g_tileFocus != 0)
                g_tileFocus = g_rightFocus = std::clamp(g_tileFocus + (act == Act::Up ? -1 : 1), 1, 3);
            else if (act == Act::Ok)
                ActivateTile(hwnd, g_tileFocus);
            else if (act == Act::Back)
                DestroyWindow(hwnd);
            break;
        case Screen::Settings:
            if (act == Act::Up || act == Act::Down)
                MoveRowFocus(act == Act::Up ? -1 : 1);
            else if ((act == Act::Left || act == Act::Right) && RowHasValue(g_rows[g_rowFocus]))
                ChangeRow(hwnd, g_rows[g_rowFocus], act == Act::Left ? -1 : 1);
            else if (act == Act::Ok && g_rows[g_rowFocus].kind == RowKind::Back)
                act = Act::Back;
            else if (act == Act::Ok && g_rows[g_rowFocus].kind == RowKind::Bench)
                StartBenchmark(hwnd);
            else if (act == Act::Ok && g_rows[g_rowFocus].kind == RowKind::OfflineBuild)
                ChooseOfflineBuild(hwnd, false, true);
            else if (act == Act::Ok && g_rows[g_rowFocus].kind == RowKind::ModsFolder)
                OpenModsFolder(hwnd);
            else if (act == Act::Ok && g_rows[g_rowFocus].kind == RowKind::Bind)
                g_capture = static_cast<int>(g_rows[g_rowFocus].option);
            else if (act == Act::Ok && g_rows[g_rowFocus].kind == RowKind::VoiceKey)
                g_capture = kVoiceCapture;
            else if (act == Act::Ok && g_rows[g_rowFocus].kind == RowKind::KeysReset)
                ResetKeys();
            else if (act == Act::Ok && (g_rows[g_rowFocus].kind == RowKind::SettingsReset || g_rows[g_rowFocus].kind == RowKind::ShaderRebuild))
                ConfirmRow(hwnd, g_rows[g_rowFocus].kind);
            else if (act == Act::Ok && RowHasValue(g_rows[g_rowFocus]))
                ChangeRow(hwnd, g_rows[g_rowFocus], 1);
            else if (act == Act::Ok && g_rows[g_rowFocus].kind == RowKind::Name)
                MoveRowFocus(1);
            if (act == Act::Back)
            {
                if (g_iniDirty)
                    SaveSettingsIni();
                // VIMP: back to the server list (no lobby).
                g_screen = !IsMp() ? Screen::Menu : Screen::Browser;
                g_tileFocus = 3;
            }
            break;
        case Screen::Updates:
            if (act == Act::Back || act == Act::Ok)
            {
                g_screen = Screen::Menu;
                g_tileFocus = 1;
            }
            break;
        case Screen::Browser:
        {
            const int n = ServerCount(), total = n + 1 + kMpButtons;   // servers, address, the buttons
            if (act == Act::Up || act == Act::Down)
            {
                g_mpFocus = (g_mpFocus + (act == Act::Up ? total - 1 : 1)) % total;
                if (g_mpFocus<n)
                    g_listOffset = std::clamp(g_listOffset,std::max(0,g_mpFocus-BrowserRows()+1),g_mpFocus);
            }
            else if (act == Act::Left || act == Act::Right)
                g_detailOffset = std::clamp(g_detailOffset+(act == Act::Left ? -50 : 50),0,g_detailMax);
            else if (act == Act::Ok)
            {
                if (g_mpFocus < n)
                {
                    g_selected = g_mpFocus;
                    g_address = Shown(g_mpFocus).address;
                    g_mpFocus = n + 1;   // to Join
                }
                else if (g_mpFocus == n)
                    MpButton(hwnd, 0);   // Enter in the address: join it (it only moved to Join before)
                else
                    MpButton(hwnd, g_mpFocus - n - 1);
            }
            else if (act == Act::Back)
                ShowScreen(hwnd, Screen::Profile);
            break;
        }
        case Screen::Bench:
        {
            const int first = g_benchOk ? 0 : 1;
            if (act == Act::Up || act == Act::Down)
                g_benchFocus = std::clamp(g_benchFocus + (act == Act::Up ? -1 : 1), first, 2);
            else if (act == Act::PrevTab || act == Act::NextTab)   // PgUp/PgDn, LB/RB: the report scrolls
                g_benchScroll = std::clamp(g_benchScroll + (act == Act::PrevTab ? -240 : 240), 0, g_benchMax);
            else if (act == Act::Ok)
                BenchButton(hwnd, std::max(g_benchFocus, first));
            else if (act == Act::Back)
                BenchButton(hwnd, 2);
            break;
        }
        case Screen::Lobby:
            if (act == Act::Up || act == Act::Down)
                g_lobbyFocus = (g_lobbyFocus + (act == Act::Up ? 2 : 1)) % 3;
            else if (act == Act::Ok && !g_chatInput.empty())
            {
                NetSend(L"CHAT	" + g_chatInput);
                g_chatInput.clear();
            }
            else if (act == Act::Ok)
                LobbyButton(hwnd, g_lobbyFocus);
            else if (act == Act::Back)
                LobbyButton(hwnd, 2);
            break;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // Mouse: what is under the point, as a focus.
    void HoverAt(POINT pt)
    {
        switch (g_screen)
        {
        case Screen::Init:
            for (int b = 0; b < 2; ++b)
                if (PtInRect(&g_initButtons[b], pt))
                    g_initFocus = b;
            break;
        case Screen::Friends:
        {
            const int n = std::min(static_cast<int>(g_friends.size()), VisibleFriends());
            for (int k = 0; k < n; ++k)
            {
                const RECT r = FriendRect(k);
                if (PtInRect(&r, pt))
                    g_friendFocus = k;
            }
            if (PtInRect(&g_friendField, pt))
                g_friendFocus = n;
            for (int b = 0; b < 3; ++b)
                if (PtInRect(&g_friendButtons[b], pt))
                    g_friendFocus = n + 1 + b;
            break;
        }
        case Screen::Profile:
            for (int i = 0; i < kHomeItems; ++i)
                if (PtInRect(&g_homeMenu[i], pt))
                    g_cardFocus = i;
            break;
        case Screen::Account:
            if (PtInRect(&g_accField, pt))
                g_accFocus = 0;
            for (int b = 0; b < 2; ++b)
                if (PtInRect(&g_accButtons[b], pt))
                    g_accFocus = b + 1;
            break;
        case Screen::Menu:
            for (int i = 0; i < 4; ++i)
                if (PtInRect(&g_tiles[i], pt))
                {
                    g_tileFocus = i;
                    if (i)
                        g_rightFocus = i;
                }
            break;
        case Screen::Settings:
            if (const int i = RowAt(pt); i >= 0)
                g_rowFocus = i;
            break;
        case Screen::Browser:
        {
            const int n = ServerCount();
            for (int i = 0; i < n; ++i)
            {
                const RECT r = ServerRect(i);
                if (PtInRect(&r, pt))
                    g_mpFocus = i;
            }
            if (PtInRect(&g_addressGo, pt))
                break;   // CONNECT (mouse up): the field keeps the focus
            g_searchFocus = PtInRect(&g_searchBox, pt) != 0;
            if (PtInRect(&g_addressBox, pt))
                g_mpFocus = n;
            for (int b = 0; b < kMpButtons; ++b)
                if (PtInRect(&g_buttons[b], pt))
                    g_mpFocus = n + 1 + b;
            break;
        }
        case Screen::Lobby:
            for (int b = 0; b < 3; ++b)
                if (PtInRect(&g_lobbyButtons[b], pt))
                    g_lobbyFocus = b;
            break;
        case Screen::Bench:
            for (int b = g_benchOk ? 0 : 1; b < 3; ++b)
                if (PtInRect(&g_benchButtons[b], pt))
                    g_benchFocus = b;
            break;
        default:
            break;
        }
    }

    bool OverSomething(POINT pt)
    {
        if (PtInRect(&g_hint[0], pt) || PtInRect(&g_hint[1], pt) || (g_screen == Screen::Menu && (PtInRect(&g_updateButton[0], pt) || PtInRect(&g_updateButton[1], pt))))
            return true;
        if (IsMp() && g_screen != Screen::Init)
            for (int i = 0; i < kNavItems; ++i)
                if (PtInRect(&g_nav[i], pt) && NavEnabled(i))
                    return true;
        switch (g_screen)
        {
        case Screen::Init:
            return PtInRect(&g_initButtons[0], pt) || PtInRect(&g_initButtons[1], pt);
        case Screen::Friends:
        {
            for (const RECT& r : g_friendJoin)
                if (PtInRect(&r, pt))
                    return true;
            for (const RECT& r : g_friendRemove)
                if (PtInRect(&r, pt))
                    return true;
            return PtInRect(&g_friendField, pt) || PtInRect(&g_friendButtons[0], pt) || PtInRect(&g_friendButtons[1], pt) || PtInRect(&g_friendButtons[2], pt) ||
                   PtInRect(&g_homeLinks[1], pt) || PtInRect(&g_profilePic, pt) || PtInRect(&g_picBubbleRows[0], pt) || PtInRect(&g_picBubbleRows[1], pt);
        }
        case Screen::Profile:
        {
            if (PtInRect(&g_cards[0], pt) || PtInRect(&g_cards[1], pt) || PtInRect(&g_homeLinks[0], pt) || PtInRect(&g_homeMe, pt) ||
                PtInRect(&g_recPage, pt) || PtInRect(&g_newsMore, pt))
                return true;
            for (int k = 0; k < 3; ++k)
                if (PtInRect(&g_recJoin[k], pt) || PtInRect(&g_recStar[k], pt) || PtInRect(&g_recPills[k], pt))
                    return true;
            for (const RECT& r : g_homeMenu)
                if (PtInRect(&r, pt))
                    return true;
            for (const RECT& r : g_homeModes)
                if (PtInRect(&r, pt))
                    return true;
            for (const RECT& r : g_friendJoin)
                if (PtInRect(&r, pt))
                    return true;
            return false;
        }
        case Screen::Account:
            return PtInRect(&g_accField, pt) || PtInRect(&g_accSave, pt) || PtInRect(&g_accButtons[0], pt) || PtInRect(&g_accButtons[1], pt) || PtInRect(&g_homeLinks[0], pt);
        case Screen::Menu:
            for (const RECT& r : g_tiles)
                if (PtInRect(&r, pt))
                    return true;
            return false;
        case Screen::Settings:
            for (const auto& [header, r] : g_tabRects)
                if (PtInRect(&r, pt))
                    return true;
            return RowAt(pt) >= 0 || PtInRect(&g_track, pt);
        case Screen::Browser:
        {
            for (int i = 0; i < ServerCount(); ++i)
            {
                const RECT r = ServerRect(i);
                if (PtInRect(&r, pt))
                    return true;
            }
            for (int b = 0; b < kMpButtons; ++b)
                if (PtInRect(&g_buttons[b], pt))
                    return true;
            for (const RECT& c : g_filterChips)
                if (PtInRect(&c, pt))
                    return true;
            for (const RECT& st : g_starRects)
                if (PtInRect(&st, pt))
                    return true;
            return PtInRect(&g_addressBox, pt) || PtInRect(&g_addressGo, pt) || PtInRect(&g_searchBox, pt) || PtInRect(&g_listTabs[0], pt) || PtInRect(&g_listTabs[1], pt) || PtInRect(&g_listTabs[2], pt);
        }
        case Screen::Lobby:
            return PtInRect(&g_lobbyButtons[0], pt) || PtInRect(&g_lobbyButtons[1], pt) || PtInRect(&g_lobbyButtons[2], pt);
        case Screen::Bench:
            return (g_benchOk && PtInRect(&g_benchButtons[0], pt)) || PtInRect(&g_benchButtons[1], pt) || PtInRect(&g_benchButtons[2], pt);
        default:
            return false;
        }
    }

    void ScrollTo(int y)
    {
        const RECT thumb = ThumbRect();
        const int span = (g_track.bottom - g_track.top) - (thumb.bottom - thumb.top);
        if (span > 0)
            g_scroll = std::clamp(static_cast<int>((y - g_track.top - (thumb.bottom - thumb.top) / 2) * MaxScroll() / span), 0, MaxScroll());
    }

#include "debug_overlay.inc"


    constexpr ULONG_PTR kWebJoin = 0x56494D50;
    std::wstring WebAddress(const std::wstring& uri)
    {
        if (uri.rfind(L"vimp://join/", 0) != 0 || uri.size() > 33) return {};
        const auto addr = uri.substr(12);
        if (addr.find_first_not_of(L"0123456789.:") != std::wstring::npos) return {};
        unsigned a, b, c, d, port;
        if (swscanf_s(addr.c_str(), L"%3u.%3u.%3u.%3u:%5u", &a,&b,&c,&d,&port) != 5 ||
            a > 255 || b > 255 || c > 255 || d > 255 || !port || port > 65535) return {};
        const auto canonical = std::to_wstring(a) + L"." + std::to_wstring(b) + L"." +
            std::to_wstring(c) + L"." + std::to_wstring(d) + L":" + std::to_wstring(port);
        return addr == canonical && IsPublicAddress(addr) ? addr : std::wstring();
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (g_introStart)
        {
            if (msg==WM_TIMER && wp==kAnimTimer)
            {
                if (GetTickCount64()-g_introStart>=kIntroMs)
                {
                    g_introStart=0;
                    if (!IsMp()) Play(hwnd);
                }
                InvalidateRect(hwnd,nullptr,FALSE);
                return 0;
            }
            if ((msg>=WM_MOUSEFIRST && msg<=WM_MOUSELAST) || msg==WM_KEYDOWN || msg==WM_CHAR)
                return 0;
        }
        switch (msg)
        {
        case WM_COPYDATA:
        {
            const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lp);
            if (SoloOnly() || (!IsMp() && g_screen != Screen::Menu) || !data || data->dwData != kWebJoin || !data->lpData ||
                data->cbData > 66 || data->cbData % sizeof(wchar_t) || g_net != INVALID_SOCKET ||
                !g_webJoin.empty() || FindGamePid()) return FALSE;
            g_webJoin = WebAddress(std::wstring(static_cast<const wchar_t*>(data->lpData), data->cbData / sizeof(wchar_t)));
            if (g_webJoin.empty()) return FALSE;
            if (!IsMp()) { EnterVimp(hwnd); return TRUE; }
            g_listTab = 0;
            if (g_initState == InitState::Done) RefreshPings();
            return TRUE;
        }
        case WM_DPICHANGED:
            if (IsMp() || g_full)
            {
                ApplyMpDisplay(hwnd);   // another screen scale: the window and the menus follow
                return 0;
            }
            break;
        case WM_INPUT:
        {
            UINT size = 0;
            GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
            std::vector<BYTE> buffer(size);
            if (size && GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, buffer.data(), &size, sizeof(RAWINPUTHEADER)) == size)
            {
                const auto* raw = reinterpret_cast<const RAWINPUT*>(buffer.data());
                static HANDLE lastDevice = nullptr;   // reports come ~250 a second: the device looked up once
                static bool lastSony = false;
                static DWORD lastProduct = 0;
                if (raw->header.dwType == RIM_TYPEHID && raw->header.hDevice != lastDevice)
                {
                    lastDevice = raw->header.hDevice;
                    lastSony = IsSony(lastDevice);
                    lastProduct = HidProduct(lastDevice);
                }
                if (raw->header.dwType == RIM_TYPEHID && raw->data.hid.dwCount && lastSony)
                {
                    ReadSonyReport(raw->data.hid.bRawData, raw->data.hid.dwSizeHid, lastProduct);
                    if (g_pad != Pad::PlayStation)
                    {
                        g_pad = Pad::PlayStation;
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                }
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_CREATE:
        {
            g_main = hwnd;
            WatchSonyPad(hwnd);
            Layout(LogicalRect(hwnd));
            SetTimer(hwnd, kAnimTimer, 16, nullptr);
            SetTimer(hwnd, debugview::kTimer, 250, nullptr);   // debug mode: the log window over the game
            if (!wcsstr(GetCommandLineW(),L"--snapshot "))
            {
                if (HANDLE t = CreateThread(nullptr, 0, CheckUpdate, hwnd, 0, nullptr))
                    CloseHandle(t);
            }
            return 0;
        }
        case WM_SETCURSOR:
        {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            pt = ToLayout(hwnd, pt);
            if (LOWORD(lp) == HTCLIENT && OverSomething(pt))
            {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        }
        case WM_MOUSEMOVE:
        {
            const POINT pt = ToLayout(hwnd, { static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)) });
            g_mouse = pt;
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            if (g_dragThumb)
                ScrollTo(pt.y);
            else if (g_musicDrag)
                MusicDragTo(pt.x);
            else if (!(g_musicOpen && PtInRect(&g_musicMenu, pt)))   // nothing lights up under the music's menu
                HoverAt(pt);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEWHEEL:
            if (g_musicOpen && PtInRect(&g_musicMenu, g_mouse))
            {
                MusicSetVolume(g_menuMusicVol + (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 5 : -5));
                WritePrefs();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            else if (g_screen == Screen::Browser)
            {
                const int delta = GET_WHEEL_DELTA_WPARAM(wp);
                if (PtInRect(&g_side,g_mouse))
                    g_detailOffset = std::clamp(g_detailOffset-delta*50/WHEEL_DELTA,0,g_detailMax);
                else if (PtInRect(&g_serverList,g_mouse))
                    g_listOffset = std::clamp(g_listOffset-(delta>0 ? 1 : -1),0,std::max(0,ServerCount()-BrowserRows()));
                InvalidateRect(hwnd,nullptr,FALSE);
            }
            else if (g_screen == Screen::Settings)
            {
                g_scroll = std::clamp(g_scroll - GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * 3, 0, MaxScroll());
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            else if ((g_screen == Screen::Account || g_screen == Screen::Friends) && PtInRect(&g_dashAch,g_mouse))
            {
                g_achScroll = std::clamp(g_achScroll - GET_WHEEL_DELTA_WPARAM(wp) * 44 / WHEEL_DELTA, 0, g_achMax);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            else if ((g_screen == Screen::Friends || g_screen == Screen::Account) && PtInRect(&g_friendList,g_mouse))
            {
                g_friendScroll = std::clamp(g_friendScroll - GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA,
                                            0, std::max(0, static_cast<int>(g_friends.size()) - VisibleFriends()));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            else if (g_screen == Screen::Bench)
            {
                g_benchScroll = std::clamp(g_benchScroll - GET_WHEEL_DELTA_WPARAM(wp) * 60 / WHEEL_DELTA, 0, g_benchMax);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN:
        {
            if (!g_kbmInput) { g_kbmInput = true; InvalidateRect(hwnd, nullptr, FALSE); }
            const POINT pt = ToLayout(hwnd, { static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)) });
            SetCapture(hwnd);
            g_capture = -1;   // a Keyboard row waiting for a key: a left click cancels (on a Keyboard row, it waits again)
            g_musicTook = false;
            if (IsMp() && g_screen != Screen::Init && MusicClick(pt))   // first: its menu is over the page
            {
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (g_screen == Screen::Settings && PtInRect(&g_track, pt))
            {
                g_dragThumb = true;
                ScrollTo(pt.y);
                return 0;
            }
            if (IsMp() && PtInRect(&g_downloadCancel, pt))
            {
                CancelDownload();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            HoverAt(pt);
            if (IsMp() && g_screen != Screen::Init)
                for (int i = 0; i < kNavItems; ++i)
                    g_navAnim[i].down = PtInRect(&g_nav[i], pt) && NavEnabled(i);
            if (g_screen == Screen::Init)
                for (int b = 0; b < 2; ++b)
                    g_initAnim[b].down = PtInRect(&g_initButtons[b], pt) != 0;
            if (g_screen == Screen::Friends)
                for (int b = 0; b < 3; ++b)
                    g_friendAnim[b].down = PtInRect(&g_friendButtons[b], pt) != 0;
            if (g_screen == Screen::Profile)
                for (int i = 0; i < 2; ++i)
                    g_cardAnim[i].down = PtInRect(&g_cards[i], pt) != 0;
            if (g_screen == Screen::Account)
                for (int b = 0; b < 2; ++b)
                    g_accAnim[b].down = PtInRect(&g_accButtons[b], pt) != 0;
            if (g_screen == Screen::Menu)
                for (int i = 0; i < 4; ++i)
                    g_tileAnim[i].down = PtInRect(&g_tiles[i], pt) != 0;
            if (g_screen == Screen::Browser)
                for (int b = 0; b < kMpButtons; ++b)
                    g_buttonAnim[b].down = PtInRect(&g_buttons[b], pt) != 0;
            if (g_screen == Screen::Lobby)
                for (int b = 0; b < 3; ++b)
                    g_lobbyAnim[b].down = PtInRect(&g_lobbyButtons[b], pt) != 0;
            if (g_screen == Screen::Bench)
                for (int b = 0; b < 3; ++b)
                    g_benchAnim[b].down = PtInRect(&g_benchButtons[b], pt) != 0;
            return 0;
        }
        case WM_LBUTTONUP:
        {
            const POINT pt = ToLayout(hwnd, { static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)) });
            ReleaseCapture();
            if (g_musicTook)
            {
                if (g_musicDrag)
                    WritePrefs();
                g_musicTook = g_musicDrag = false;
                return 0;
            }
            if (g_dragThumb)
            {
                g_dragThumb = false;
                return 0;
            }
            // Only the official HTTPS origin and a validated numeric version form the URL.
            if (g_screen == Screen::Menu && (PtInRect(&g_updateButton[0], pt) || PtInRect(&g_updateButton[1], pt)))
            {
                if (PtInRect(&g_updateButton[1], pt))
                {
                    g_newVersion.clear();
                    g_updateButton[0] = g_updateButton[1] = RECT{};
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                OpenUpdate(hwnd);
                return 0;
            }
            // The hint pills: Back / Select.
            if (PtInRect(&g_hint[0], pt) || PtInRect(&g_hint[1], pt))
            {
                for (Anim& a : g_tileAnim)
                    a.down = false;
                for (Anim& a : g_buttonAnim)
                    a.down = false;
                OnAct(hwnd, PtInRect(&g_hint[0], pt) ? Act::Back : Act::Ok);
                return 0;
            }
            // VIMP's side bar.
            if (IsMp())
                for (int i = 0; i < kNavItems; ++i)
                    if (g_navAnim[i].down)
                    {
                        g_navAnim[i].down = false;
                        if (PtInRect(&g_nav[i], pt))
                        {
                            NavGo(hwnd, i);
                            return 0;
                        }
                    }
            switch (g_screen)
            {
            case Screen::Init:
                for (int b = 0; b < 2; ++b)
                    if (g_initAnim[b].down)
                    {
                        g_initAnim[b].down = false;
                        if (PtInRect(&g_initButtons[b], pt))
                            InitButton(hwnd, b);
                    }
                break;
            case Screen::Friends:
            {
                // The picture's bubble: a row does its action; any other click closes it.
                if (g_picBubble)
                {
                    g_picBubble = false;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    for (int b = 0; b < 2; ++b)
                        if (PtInRect(&g_picBubbleRows[b], pt))
                            AccountButton(hwnd, b);
                    break;
                }
                if (PtInRect(&g_profilePic, pt))
                {
                    g_picBubble = true;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    break;
                }
                if (PtInRect(&g_homeLinks[1], pt))
                {
                    ShowScreen(hwnd, Screen::Account);   // Edit profile
                    g_accFocus = 0;
                    break;
                }
                for (int b = 0; b < 3; ++b)
                    if (g_friendAnim[b].down)
                    {
                        g_friendAnim[b].down = false;
                        if (PtInRect(&g_friendButtons[b], pt))
                            FriendButton(hwnd, b);
                    }
                for (std::size_t i = 0; i < g_friendJoin.size(); ++i)
                    if (PtInRect(&g_friendJoin[i], pt))
                    {
                        JoinFriend(hwnd, static_cast<int>(i));
                        break;
                    }
                for (std::size_t i = 0; i < g_friendRemove.size() && i < g_friends.size(); ++i)
                    if (PtInRect(&g_friendRemove[i], pt))
                    {
                        RemoveFriend(g_friends[i].id);
                        break;
                    }
                break;
            }
            case Screen::Account:
                if (PtInRect(&g_accSave, pt))
                {
                    SaveName(hwnd);
                    return 0;
                }
                for (int b = 0; b < 2; ++b)
                    if (g_accAnim[b].down)
                    {
                        g_accAnim[b].down = false;
                        if (PtInRect(&g_accButtons[b], pt))
                            AccountButton(hwnd, b);
                    }
                if (PtInRect(&g_homeLinks[0], pt))
                    ShowScreen(hwnd, Screen::Friends);
                break;
            case Screen::Profile:
                for (int i = 0; i < 2; ++i)
                    if (g_cardAnim[i].down)
                    {
                        g_cardAnim[i].down = false;
                        if (PtInRect(&g_cards[i], pt))
                            ProfileCard(hwnd, i);
                    }
                // Home: the main menu, the modes, Join on a friend, "See all" (Friends page).
                for (int i = 0; i < kHomeItems; ++i)
                    if (PtInRect(&g_homeMenu[i], pt))
                    {
                        HomeMenu(hwnd, i);
                        return 0;
                    }
                for (int k = 0; k < 3; ++k)
                    if (PtInRect(&g_homeModes[k], pt))
                        g_homeMode = g_homeMode == k ? -1 : k;
                for (std::size_t i = 0; i < g_friendJoin.size(); ++i)
                    if (PtInRect(&g_friendJoin[i], pt))
                    {
                        JoinFriend(hwnd, static_cast<int>(i));
                        break;
                    }
                if (PtInRect(&g_homeLinks[0], pt) || PtInRect(&g_homeMe, pt))
                {
                    ShowScreen(hwnd, Screen::Friends);
                    RefreshFriends();
                }
                // Recommended & favorite servers: Join, the star, the filters, the page.
                for (int k = 0; k < 3; ++k)
                {
                    if (PtInRect(&g_recJoin[k], pt) && !g_recAddress[k].empty())
                    {
                        g_address = g_recAddress[k];
                        ShowScreen(hwnd, Screen::Browser);
                        MpButton(hwnd, 0);
                        return 0;
                    }
                    if (PtInRect(&g_recStar[k], pt) && !g_recAddress[k].empty())
                    {
                        ServerRow row;
                        row.address = g_recAddress[k];
                        for (const ServerRow& sv : g_servers)
                            if (sv.address == row.address)
                                row = sv;
                        for (const auto& [address, name] : ReadFavorites())
                            if (address == row.address && row.name.empty())
                                row.name = name;
                        ToggleFavorite(row);
                    }
                    if (PtInRect(&g_recPills[k], pt))
                    {
                        g_recFilter = k;
                        g_recPageNo = 0;
                    }
                }
                if (PtInRect(&g_recPage, pt))
                    g_recPageNo = (g_recPageNo + 1) % std::max(1, g_recPages);
                if (PtInRect(&g_newsMore, pt))
                    ShellExecuteW(hwnd, L"open", L"https://github.com/elaaabozak/VIMP/releases", nullptr, nullptr, SW_SHOWNORMAL);
                InvalidateRect(hwnd, nullptr, FALSE);
                break;
            case Screen::Menu:
                for (int i = 0; i < 4; ++i)
                    if (g_tileAnim[i].down)
                    {
                        g_tileAnim[i].down = false;
                        if (PtInRect(&g_tiles[i], pt))
                            ActivateTile(hwnd, i);
                    }
                break;
            case Screen::Settings:
                for (const auto& [header, r] : g_tabRects)
                    if (PtInRect(&r, pt))
                    {
                        GoToSection(header);
                        break;
                    }
                if (const int i = RowAt(pt); i >= 0)
                {
                    g_rowFocus = i;
                    const Row& row = g_rows[i];
                    const RECT v = ValueRect(RowRect(i));
                    if (row.kind == RowKind::Back)
                        OnAct(hwnd, Act::Back);
                    else if (row.kind == RowKind::Bench)
                        StartBenchmark(hwnd);
                    else if (row.kind == RowKind::OfflineBuild)
                        ChooseOfflineBuild(hwnd, false, true);
                    else if (row.kind == RowKind::ModsFolder)
                        OpenModsFolder(hwnd);
                    else if (row.kind == RowKind::Bind)
                        g_capture = static_cast<int>(row.option);
                    else if (row.kind == RowKind::VoiceKey)
                        g_capture = kVoiceCapture;
                    else if (row.kind == RowKind::KeysReset)
                        ResetKeys();
                    else if (row.kind == RowKind::SettingsReset || row.kind == RowKind::ShaderRebuild)
                        ConfirmRow(hwnd, row.kind);
                    else if (IsSlider(row) && SliderClick(row, v, pt.x))
                        InvalidateRect(hwnd, nullptr, FALSE);
                    else if (RowHasValue(row))
                        // The < arrow goes back; the > arrow, and anywhere else on the row, forward.
                        ChangeRow(hwnd, row, !IsToggle(row) && !IsSlider(row) && PtInRect(&v, pt) && pt.x >= ValueArrows(v) && pt.x < ValueArrows(v) + 31 ? -1 : 1);
                }
                break;
            case Screen::Updates:
                OnAct(hwnd, Act::Back);
                break;
            case Screen::Browser:
            {
                if (PtInRect(&g_addressGo, pt))
                {
                    MpButton(hwnd, 0);   // CONNECT: the typed address
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                for (int t = 0; t < 3; ++t)
                    if (PtInRect(&g_listTabs[t], pt))
                        ShowList(hwnd, t);
                bool starred = false;
                for (std::size_t k = 0; k < g_starRects.size() && static_cast<int>(k) < ServerCount(); ++k)
                    if (PtInRect(&g_starRects[k], pt))
                    {
                        ToggleFavorite(Shown(static_cast<int>(k)));
                        if (g_listTab == 2)
                            RefreshPings();
                        starred = true;
                        break;
                    }
                if (starred)
                {
                    InvalidateRect(hwnd, nullptr, FALSE);
                    break;
                }
                for (int c = 0; c < kFilterChips; ++c)
                    if (PtInRect(&g_filterChips[c], pt))
                        ChipClick(c);
                // Two clicks on the same server: Join (it asks the password when there is one).
                static std::wstring lastRow;
                static DWORD lastClick = 0;
                const DWORD clickTime = static_cast<DWORD>(GetMessageTime());
                std::wstring clicked;
                const int n = std::min(ServerCount(), kMaxServers);
                for (int i = 0; i < n; ++i)
                {
                    const RECT r = ServerRect(i);
                    if (PtInRect(&r, pt))
                    {
                        g_selected = i;
                        clicked = g_address = Shown(i).address;
                    }
                }
                const bool twice = !clicked.empty() && clicked == lastRow && clickTime - lastClick <= GetDoubleClickTime();
                lastRow = twice ? std::wstring() : clicked;
                lastClick = clickTime;
                if (twice)
                {
                    MpButton(hwnd, 0);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                for (int b = 0; b < kMpButtons; ++b)
                    if (g_buttonAnim[b].down)
                    {
                        g_buttonAnim[b].down = false;
                        if (PtInRect(&g_buttons[b], pt))
                            MpButton(hwnd, b);
                    }
                break;
            }
            case Screen::Bench:
                for (int b = 0; b < 3; ++b)
                    if (g_benchAnim[b].down)
                    {
                        g_benchAnim[b].down = false;
                        if (PtInRect(&g_benchButtons[b], pt) && (b > 0 || g_benchOk))
                            BenchButton(hwnd, b);
                    }
                break;
            case Screen::Lobby:
                for (const auto& [r, name] : g_lobbyAdd)
                    if (PtInRect(&r, pt))
                    {
                        const auto& prof = g_profiles[name];
                        if (IsFriend(prof.first))
                            RemoveFriend(prof.first);
                        else
                            AddFriend(prof.first, name, prof.second);
                    }
                for (int b = 0; b < 3; ++b)
                    if (g_lobbyAnim[b].down)
                    {
                        g_lobbyAnim[b].down = false;
                        if (PtInRect(&g_lobbyButtons[b], pt))
                            LobbyButton(hwnd, b);
                    }
                break;
            default:
                break;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN:
            if (g_capture >= 0)
            {
                // A Keyboard row waits: this mouse button is its new key.
                const UINT vk = msg == WM_RBUTTONDOWN ? VK_RBUTTON : msg == WM_MBUTTONDOWN ? VK_MBUTTON
                                : GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
                TakeKey(g_capture, vk);
                g_capture = -1;
                g_swallowUp = true;   // its button-up is not Back
                InvalidateRect(hwnd, nullptr, FALSE);
                return msg == WM_XBUTTONDOWN ? TRUE : 0;
            }
            break;
        case WM_RBUTTONUP:   // right click: back (not on the main menu, where back quits)
            if (g_swallowUp)
            {
                g_swallowUp = false;
                return 0;
            }
            if (IsMp() && (g_screen == Screen::Profile || g_screen == Screen::Init))
            {
                if (g_passwordPrompt) OnAct(hwnd, Act::Back);
                else { g_picBubble = false; InvalidateRect(hwnd,nullptr,FALSE); }
                return 0;
            }
            if (g_screen != Screen::Menu)
                OnAct(hwnd, Act::Back);
            return 0;
        case WM_XBUTTONUP:   // the mouse's back button
            if (g_swallowUp)
            {
                g_swallowUp = false;
                return TRUE;
            }
            if (GET_XBUTTON_WPARAM(wp) == XBUTTON1 && g_screen != Screen::Menu)
                OnAct(hwnd, Act::Back);
            return TRUE;
        case WM_MOUSELEAVE:
            g_mouse = { -1, -1 };
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_SYSKEYDOWN:   // Alt, and F10: only while a Keyboard row waits for a key
            if (g_capture < 0)
                break;
            [[fallthrough]];
        case WM_KEYDOWN:
            if (!g_kbmInput) { g_kbmInput = true; InvalidateRect(hwnd, nullptr, FALSE); }
            if (g_musicOpen)
            {
                g_musicOpen = false;   // any key closes the music's menu; Esc does only that
                InvalidateRect(hwnd, nullptr, FALSE);
                if (wp == VK_ESCAPE)
                    return 0;
            }
            if (g_screen == Screen::Browser && g_searchFocus && (wp == VK_ESCAPE || wp == VK_RETURN))
            {
                g_searchFocus = false;   // the search typed: Enter / Esc leave the box (the filter stays)
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if ((g_screen == Screen::Settings && !g_rows.empty() && g_rows[g_rowFocus].kind == RowKind::Name) || (g_screen == Screen::Account && g_accFocus == 0))
            {
                // The name being typed: the arrows, Home / End move the caret, Delete removes the letter after
                // it, Enter saves (Account page) - so a space can go anywhere in it (2026-12-16).
                const std::size_t c = NameCaret();
                bool used = true;
                if (wp == VK_LEFT && !(g_screen == Screen::Settings && c == 0)) g_nameCaret = c ? c - 1 : 0;
                else if (wp == VK_RIGHT && !(g_screen == Screen::Settings && c >= g_playerName.size())) g_nameCaret = std::min(c + 1, g_playerName.size());
                else if (wp == VK_HOME) g_nameCaret = 0;
                else if (wp == VK_END) g_nameCaret = std::wstring::npos;
                else if (wp == VK_DELETE) { if (c < g_playerName.size()) { g_playerName.erase(c, 1); WritePrefs(); } }
                else if (wp == VK_RETURN && g_screen == Screen::Account) SaveName(hwnd);
                else used = false;
                if (used)
                {
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
            if (g_capture >= 0)
            {
                // A Keyboard row waits: this key is its new one (Esc: none taken).
                const int b = g_capture;
                g_capture = -1;
                if (wp != VK_ESCAPE)
                    TakeKey(b, static_cast<UINT>(wp));
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_TAB)
                wp = (GetKeyState(VK_SHIFT) & 0x8000) ? VK_UP : VK_DOWN;
            OnAct(hwnd, KeyAct(wp));
            return 0;
        case WM_CHAR:
        {
            const wchar_t ch = static_cast<wchar_t>(wp);
            std::wstring* field = nullptr;
            if (g_screen == Screen::Browser && g_searchFocus)
            {
                if (ch == 8 && !g_search.empty())
                    g_search.pop_back();
                else if (ch >= 32 && ch != 127 && g_search.size() < 40)
                    g_search += ch;
                g_listOffset = 0;
                g_selected = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if ((g_screen == Screen::Settings && g_rows[g_rowFocus].kind == RowKind::Name) || (g_screen == Screen::Account && g_accFocus == 0))
                field = &g_playerName;
            else if (g_screen == Screen::Browser && g_mpFocus == ServerCount())
                field = &g_address;
            else if (g_screen == Screen::Friends && g_friendFocus == std::min(static_cast<int>(g_friends.size()), VisibleFriends()))
            {
                // A Discord id: digits only.
                if (ch == 8 && !g_friendInput.empty())
                    g_friendInput.pop_back();
                else if (ch >= L'0' && ch <= L'9' && g_friendInput.size() < 20)
                    g_friendInput += ch;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            else if (g_screen == Screen::Lobby)
            {
                // The chat line: any printable character (Enter sends, from WM_KEYDOWN).
                if (ch == 8 && !g_chatInput.empty())
                    g_chatInput.pop_back();
                else if (ch >= 32 && g_chatInput.size() < 200)
                    g_chatInput += ch;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (!field)
                return 0;
            if (field == &g_playerName)
            {
                // At the caret (a space anywhere, not two in a row, not first).
                const std::size_t c = NameCaret();
                if (ch == 8)
                {
                    if (c > 0)
                    {
                        g_playerName.erase(c - 1, 1);
                        g_nameCaret = c - 1;
                    }
                }
                else if (g_playerName.size() < 20 && (iswalnum(ch) || ch == L'_' || ch == L'-' ||
                         (ch == L' ' && c > 0 && g_playerName[c - 1] != L' ' && (c >= g_playerName.size() || g_playerName[c] != L' '))))
                {
                    g_playerName.insert(c, 1, ch);
                    g_nameCaret = c + 1;
                }
            }
            else if (ch == 8)
            {
                if (!field->empty())
                    field->pop_back();
            }
            else if (field == &g_address && field->size() < 64 && ch > 32 && ch < 127)
                *field += ch;
            if (field == &g_playerName && !g_playerName.empty())
                WritePrefs();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kNetLine:
        {
            auto* line = reinterpret_cast<std::wstring*>(lp);
            const bool piece = wp == 0 && (line->rfind(L"ASSETDATA", 0) == 0 || line->rfind(L"FDATA", 0) == 0);
            OnNetLine(hwnd, *line, wp == 0);   // wParam 1: the launcher's own event (PostLine), 0: a server's line
            delete line;
            if (piece && g_assetQueued > 0)
                --g_assetQueued;
            // A download repaints a few times a second, not for every piece.
            static std::uint64_t lastPiecePaint = 0;
            if (!piece || GetTickCount64() - lastPiecePaint > 120)
            {
                lastPiecePaint = GetTickCount64();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case kAvatarDone:
        {
            auto* done = reinterpret_cast<std::pair<std::string, Image>*>(lp);
            if (done->second)
            {
                if (auto old = g_avatars.find(done->first); old != g_avatars.end() && old->second.bmp)
                    DeleteObject(old->second.bmp);
                g_avatars[done->first] = done->second;
            }
            else
                g_avatarAsked.erase(done->first);   // asked again later
            delete done;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kMasterList:
        {
            auto* rows = reinterpret_cast<std::vector<ServerRow>*>(lp);
            ApplyMasterList(LOWORD(wp), HIWORD(wp) != 0, rows);
            if (!g_webJoin.empty() && g_initState == InitState::Done && (g_serverGen & 0x7FFF) == LOWORD(wp))
            {
                const auto target = g_webJoin;
                g_webJoin.clear();
                if (HIWORD(wp) == 2 && g_net == INVALID_SOCKET && !FindGamePid() &&
                    std::any_of(rows->begin(), rows->end(), [&](const ServerRow& row){ return row.address == target; }))
                    g_pendingJoin = target;
                else
                    MessageBoxW(hwnd, L"Connexion impossible. Vérifiez la liste publique et votre session en cours.", L"VIEngine", MB_ICONWARNING);
            }
            delete rows;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kServerInfo:
        {
            auto* info = reinterpret_cast<ServerInfo*>(lp);
            ApplyServerInfo(*info);
            delete info;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kBannerDone:
        {
            auto* job = reinterpret_cast<BannerJob*>(lp);
            if (job->image)
                g_banners[job->address] = job->image;   // the old one stays in memory: DrawCover's cache knows pictures by handle
            else
                LayerLog(L"server banner not downloaded: " + Widen(job->url));
            delete job;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kPingDone:
            if (wp < g_servers.size())
                g_servers[wp].ping = static_cast<int>(lp);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case kUpdateFound:
        {
            auto* v = reinterpret_cast<std::wstring*>(lp);
            g_newVersion = *v;
            delete v;
            if (IsMp() && !g_passwordPrompt && g_pendingJoin.empty() && g_net == INVALID_SOCKET && !FindGamePid()
                && MessageBoxW(hwnd, T(L"Download the available update?", L"T\u00e9l\u00e9charger la mise \u00e0 jour disponible ?"),
                    L"VIEngine", MB_YESNO | MB_ICONINFORMATION) == IDYES)
                OpenUpdate(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kBenchDone:
            // The results on their own screen; the launcher stays open (Close goes back to the settings).
            LayerLog(L"benchmark: game ended");
            BuildBenchResults();
            RestoreBenchFrameGen();
            g_benchFocus = 0;
            g_benchCopied = false;
            ShowScreen(hwnd, Screen::Bench);
            ShowWindow(hwnd, SW_SHOW);
            if (IsIconic(hwnd))
                ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
            return 0;
        case kBackToBrowser:
            if (IsMp())
            {
                g_backToBrowser = true;
                LayerLog(L"the game disconnects: back to the server browser once it has closed");
            }
            return 0;
        case kGameEnded:
        {
            std::wstring joinNext;
            if (IsMp())
                RemoveMpSaves();
            if (g_benchActive)
                return 0;   // a benchmark: its results screen stays
            if (IsMp() && g_runner)
            {
                // Left from the pause menu: to the server list, or to a friend's server.
                constexpr DWORD kToBrowser = 0x5642, kToFriend = 0x5646;
                DWORD result = 0;
                if (GetExitCodeProcess(g_runner,&result) && (result == kToBrowser || result == kToFriend))
                {
                    g_backToBrowser = true;
                    g_autoPlay = false;
                    g_pendingJoin.clear();
                    g_webJoin.clear();
                    fs::path file = LiveFriendsFile();
                    file.replace_extension(L".join");
                    if (std::ifstream in(file, std::ios::binary); in && result == kToFriend)
                    {
                        std::string address;
                        std::getline(in, address);
                        const bool good = !address.empty() && address.size() <= 128 &&
                            std::all_of(address.begin(), address.end(), [](unsigned char c) { return std::isalnum(c) || std::strchr(".:-_[]", c); });
                        if (good)
                            joinNext = Widen(address);
                    }
                    std::error_code ec;
                    fs::remove(file, ec);
                }
                else if (result != STILL_ACTIVE && result != 0)
                {
                    LayerLog(L"VIEngine exit code " + std::to_wstring(result));
                    g_backToBrowser = true;
                    g_autoPlay = false;
                    g_pendingJoin.clear();
                    g_webJoin.clear();
                    MessageBoxW(hwnd,result == 0x564A ?
                        T(L"Connection timed out.",L"Délai de connexion dépassé.") :
                        T(L"VIEngine stopped during the session.",L"VIEngine s’est arrêté pendant la session."),
                        L"VIEngine",MB_ICONWARNING);
                }
            }
            if (IsMp() && g_backToBrowser)
            {
                // "Disconnect" in the game: leave the server, VIMP comes back on its server browser.
                g_backToBrowser = false;
                LayerLog(L"game ended (disconnect): server browser");
                NetLeave();
                ShowScreen(hwnd, Screen::Browser);
                ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
                SetForegroundWindow(hwnd);
                MenuMusicApply();
                g_pendingJoin = joinNext;   // a friend's server, joined by the timer like one asked from Discord
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            LayerLog(L"game ended");
            if (g_listen != INVALID_SOCKET)
                closesocket(g_listen);
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_TIMER:
            if (wp == kAnimTimer)
            {
#if defined(VI_MP) && defined(VIMP_SOCIAL_SDK)
                social::Tick();   // the Social SDK's callbacks, also while the game runs (VIMP hidden)
#endif
#ifdef VI_MP
                WriteLiveFriends();
                MenuMusicTick();
                if (g_initState == InitState::Preparing && g_runner && WaitForSingleObject(g_runner,0)==WAIT_OBJECT_0)
                {
                    g_shaderMusic = false;
                    PrepareMusic(false);
                    g_shadersReady = FinishPreparation();
                    g_initFocus = 0;
                    g_initState = g_shadersReady ? InitState::Choose : InitState::Shaders;
                    if (g_shadersReady)
                    {
                        MenuMusicApply();
                    }
                    else g_initError = PreparationError();
                    ShowWindow(hwnd,SW_RESTORE);
                    SetForegroundWindow(hwnd);
                    InvalidateRect(hwnd,nullptr,FALSE);
                }
                if (g_shadersReady && g_initState == InitState::Done && !g_pendingJoin.empty() && !g_passwordPrompt && g_net == INVALID_SOCKET && !FindGamePid())
                {
                    g_address = g_pendingJoin;
                    g_pendingJoin.clear();
                    if (IsIconic(hwnd))
                        ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                    ShowScreen(hwnd, Screen::Browser);
                    MpButton(hwnd, 0);
                }
#endif
                if (IsWindowVisible(hwnd))
                {
                    if (!g_passwordPrompt)
                    {
                        const Act act = PollPad();
                        if (act != Act::None && g_kbmInput)
                        {
                            g_kbmInput = false;   // the pad is used: its buttons in the prompts and tabs
                            InvalidateRect(hwnd, nullptr, FALSE);
                        }
                        OnAct(hwnd, act);
                    }
                    static std::uint64_t lastDetect = 0;
                    if (GetTickCount64() - lastDetect > 2000)
                    {
                        lastDetect = GetTickCount64();
                        if (!g_splash.hwnd || !IsWindow(g_splash.hwnd))
                            WatchSonyPad(hwnd);   // back from the loading cover, which took the pads' raw input
                        StartPadWatch();
                        const Pad p = static_cast<Pad>(g_padFound.load());
                        if (p != g_pad)
                        {
                            g_pad = p;
                            InvalidateRect(hwnd, nullptr, FALSE);
                        }
                    }
                }
                bool moved = false;
                for (int i = 0; i < 4; ++i)
                {
                    g_tileAnim[i].hot = g_screen == Screen::Menu && g_tileFocus == i;
                    moved = StepAnim(g_tileAnim[i], 0.016f) || moved;
                }
                for (std::size_t i = 0; i < g_rowAnim.size(); ++i)
                {
                    g_rowAnim[i].hot = g_screen == Screen::Settings && g_rowFocus == static_cast<int>(i);
                    moved = StepAnim(g_rowAnim[i], 0.016f) || moved;
                }
                for (int i = 0; i < kMaxServers; ++i)
                {
                    g_serverAnim[i].hot = g_screen == Screen::Browser && g_mpFocus == i && i < ServerCount();
                    moved = StepAnim(g_serverAnim[i], 0.016f) || moved;
                }
                for (int i = 0; i < kNavItems; ++i)
                {
                    g_navAnim[i].hot = IsMp() && NavEnabled(i) && PtInRect(&g_nav[i], g_mouse);
                    moved = StepAnim(g_navAnim[i], 0.016f) || moved;
                }
                for (int i = 0; i < 2; ++i)
                {
                    g_cardAnim[i].hot = g_screen == Screen::Profile && PtInRect(&g_cards[i], g_mouse);
                    moved = StepAnim(g_cardAnim[i], 0.016f) || moved;
                    g_accAnim[i].hot = g_screen == Screen::Account && g_accFocus == i + 1;
                    moved = StepAnim(g_accAnim[i], 0.016f) || moved;
                    g_initAnim[i].hot = g_screen == Screen::Init && g_initFocus == i;
                    moved = StepAnim(g_initAnim[i], 0.016f) || moved;
                    const int n = std::min(static_cast<int>(g_friends.size()), VisibleFriends());
                    g_friendAnim[i].hot = g_screen == Screen::Friends && g_friendFocus == n + 1 + i;
                    moved = StepAnim(g_friendAnim[i], 0.016f) || moved;
                }
                {
                    const int n = std::min(static_cast<int>(g_friends.size()), VisibleFriends());
                    g_friendAnim[2].hot = g_screen == Screen::Friends && g_friendFocus == n + 3;
                    moved = StepAnim(g_friendAnim[2], 0.016f) || moved;
                }
                // Initialisation: the waiting squares move.
                static std::uint64_t lastSpin = 0;
                if (g_screen == Screen::Init && g_initState != InitState::Failed && GetTickCount64() / 140 != lastSpin)
                {
                    lastSpin = GetTickCount64() / 140;
                    moved = true;
                }
                for (int b = 0; b < 5; ++b)
                {
                    g_buttonAnim[b].hot = g_screen == Screen::Browser && g_mpFocus == ServerCount() + 1 + b;
                    moved = StepAnim(g_buttonAnim[b], 0.016f) || moved;
                }
                for (int b = 0; b < 3; ++b)
                {
                    g_lobbyAnim[b].hot = g_screen == Screen::Lobby && g_lobbyFocus == b;
                    moved = StepAnim(g_lobbyAnim[b], 0.016f) || moved;
                    g_benchAnim[b].hot = g_screen == Screen::Bench && g_benchFocus == b;
                    moved = StepAnim(g_benchAnim[b], 0.016f) || moved;
                }
                const bool typing = (g_screen == Screen::Settings && !g_rows.empty() && g_rows[g_rowFocus].kind == RowKind::Name) ||
                                    (g_screen == Screen::Browser && (g_mpFocus == ServerCount() || g_searchFocus)) || g_screen == Screen::Lobby ||
                                    (g_screen == Screen::Account && g_accFocus == 0) ||
                                    (g_screen == Screen::Friends && g_friendFocus == std::min(static_cast<int>(g_friends.size()), VisibleFriends()));
                static std::uint64_t lastBlink = 0;
                if (typing && GetTickCount64() / 500 != lastBlink)
                {
                    lastBlink = GetTickCount64() / 500;
                    moved = true;
                }
                if (moved)
                    InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == debugview::kTimer)
            {
                // Achievements: a minute counted for each minute VIMP's game runs.
                static ULONGLONG playedSince = 0;
                if (IsMp() && FindGamePid())
                {
                    const ULONGLONG now = GetTickCount64();
                    if (!playedSince)
                        playedSince = now;
                    else if (now - playedSince >= 60000)
                    {
                        playedSince += 60000;
                        StatMinute();
                    }
                }
                else
                    playedSince = 0;
                debugview::Tick();
                return 0;
            }
            if (wp == kSaveTimer)
            {
                KillTimer(hwnd, kSaveTimer);
                if (g_iniDirty)
                    g_status = SaveSettingsIni() ? T(L"Saved automatically.", L"Enregistré automatiquement.")
                                                 : T(L"Could not save settings.ini.", L"Impossible d'enregistrer settings.ini.");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_PAINT:
            Paint(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_DESTROY:
            MenuMusicStop();
            if (g_iniDirty)
                SaveSettingsIni();
            if (!g_splash.hwnd || !IsWindow(g_splash.hwnd))
                PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
    std::wstring webUri;
    g_content = ExeDirectory() / L"Content";
    {
        int count = 0;
        auto args = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!args) return 1;
        g_mpMode = MultiplayerOnly() || (!SoloOnly() && count >= 2 && (wcscmp(args[1],L"--vimp")==0 || wcscmp(args[1],L"--web-join")==0));
        g_screen = IsMp() ? Screen::Init : Screen::Menu;
        if (!SoloOnly() && count >= 2 && wcscmp(args[1], L"--web-join") == 0)
        {
            if (count == 3) webUri = args[2];
            g_webJoin = WebAddress(webUri);
            if (g_webJoin.empty()) { LocalFree(args); return 1; }
        }
        LocalFree(args);
    }
    // --snapshot <folder>: the screens drawn to PNG files, no window shown (any number of copies).
    // Only for DEV-INSTALL (it sets VI_DEV_SNAPSHOT=1) and never in public builds (security review,
    // finding 20): a shortcut with this switch cannot make folders or run a second copy.
    std::wstring snapshotDir;
#ifndef VI_PUBLIC_BUILD
    wchar_t devSnap[4] = L"";
    if (const wchar_t* t = wcsstr(GetCommandLineW(), L"--snapshot ");
        t && GetEnvironmentVariableW(L"VI_DEV_SNAPSHOT", devSnap, 4) && wcscmp(devSnap, L"1") == 0)
#else
    if (const wchar_t* t = nullptr)
#endif
    {
        snapshotDir = Trim(t + 11);
        if (!snapshotDir.empty() && snapshotDir.front() == L'"')
            snapshotDir = snapshotDir.substr(1, snapshotDir.find(L'"', 1) - 1);
    }
    // One instance: a second start brings the first one's window forward.
    HANDLE mutex = snapshotDir.empty() ? CreateMutexW(nullptr, TRUE, kMutexName) : nullptr;
    if (snapshotDir.empty() && !mutex)
        return 1;
    if (snapshotDir.empty() && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        HWND other = FindWindowW(kClassName, nullptr);
        for (int attempt = 0; !webUri.empty() && !other && attempt < 30; ++attempt)
        {
            Sleep(100);
            other = FindWindowW(kClassName, nullptr);
        }
        if (!webUri.empty() && (!other || !IsWindowVisible(other)))
            MessageBoxW(nullptr, L"VIEngine est déjà en cours de lancement ou en jeu.", L"VIEngine", MB_ICONINFORMATION);
        if (other && IsWindowVisible(other))
        {
            if (IsIconic(other))
                ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
            if (!webUri.empty())
            {
                COPYDATASTRUCT data{ kWebJoin, static_cast<DWORD>(webUri.size()*sizeof(wchar_t)), webUri.data() };
                DWORD_PTR accepted = 0;
                if (!SendMessageTimeoutW(other, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
                        SMTO_ABORTIFHUNG, 3000, &accepted) || !accepted)
                    MessageBoxW(nullptr, L"VIEngine est occupé. Terminez votre session avant de rejoindre.", L"VIEngine", MB_ICONWARNING);
            }
        }
        return 0;
    }
    HANDLE setup = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\VIEngine.Setup");
    if (setup || GetLastError() != ERROR_FILE_NOT_FOUND)
    {
        if (setup) CloseHandle(setup);
        MessageBoxW(nullptr, L"Fermez l’installation ou la mise à jour avant de lancer VIEngine.", L"VIEngine", MB_ICONERROR);
        return 1;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#ifdef VI_MP
#ifdef VIMP_SOCIAL_SDK
    auto sdk = BinDir() / L"discord_partner_sdk.dll";
    if (!fs::exists(sdk)) sdk = ExeDirectory() / L"discord_partner_sdk.dll";
    if (!LoadLibraryExW(sdk.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        MessageBoxW(nullptr,L"Discord SDK missing from Content/App.",kAppTitle,MB_ICONERROR);
        return 1;
    }
#endif
    if (IsMp()) LoadMyPicture();   // the profile's picture, when one was chosen
#endif
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    g_content = ExeDirectory() / L"Content";
    ReadPrefs();
    if (snapshotDir.empty())
        TidyCache();
    ReadOptions();
    WriteOptions();   // options.ini: the two lines, nothing else
    g_hasSave = HasSave();
    g_pad = DetectPad();
    g_background = LoadImageResource(4, 1920);
    g_loading = LoadImageResource(3, 2560);
    for (int i = 0; i < 4; ++i)
        g_tileImage[i] = LoadImageResource(10 + i, 1280);
    for (int i = 0; i < 2; ++i)
        g_mpCard[i] = LoadImageResource(20 + i, 1300);
    if (IsMp())
    {
        g_mpBanner = LoadImageResource(25, 960);
        g_worldMap = LoadImageResource(26, 1600);
    }
    g_font.tiny = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    g_font.normal = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    g_font.bold = CreateFontW(-17, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    g_font.glyph = CreateFontW(-14, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    g_font.big = CreateFontW(-22, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    g_font.tile = CreateFontW(-60, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift SemiBold Condensed");
    g_font.play = CreateFontW(-40, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift SemiBold Condensed");
    g_font.row = CreateFontW(-19, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    g_font.head = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift SemiBold Condensed");
    g_font.tab = CreateFontW(-25, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift SemiBold Condensed");
    g_font.title = CreateFontW(-96, 0, 0, 0, FW_BLACK, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift Bold Condensed");
    g_font.logo = CreateFontW(-66, 0, 0, 0, FW_BLACK, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift Bold Condensed");
    g_font.icon = CreateFontW(-20, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe MDL2 Assets");
    g_font.iconBig = CreateFontW(-26, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe MDL2 Assets");
    g_font.light = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    g_font.compact = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    g_font.iconCompact = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe MDL2 Assets");
    // Only the launcher and validated web invitations can start the browser.
    if (IsMp())
        LoadFriends();   // the lists are asked for once signed in (DISCORDOK)

    const wchar_t* previewProgress = wcsstr(GetCommandLineW(), L"--preview-progress=");
    if (wcsstr(GetCommandLineW(), L"--preview-ready") || previewProgress)
    {
        ShowSplash(true);   // test: the "Play" cover alone (Enter / A / Cross closes it)
        if (previewProgress)
        {
            // test: the loading cover with its progress bar at a given share (0..1)
            g_splash.ready = false;
            g_splash.progress = g_splash.shownProgress = std::clamp(_wtof(previewProgress + 19), 0.0, 1.0);
        }
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return 0;
    }

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO screen{ sizeof(screen) };
    if (!GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &screen)) return 1;
    const RECT work = screen.rcWork;
    RECT r{ 0, 0, kWidth, kHeight };
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    const int w = r.right - r.left, h = r.bottom - r.top;
    HWND hwnd = CreateWindowW(kClassName, kAppTitle, style, work.left + (work.right - work.left - w) / 2,
                              work.top + (work.bottom - work.top - h) / 2, w, h,
                              nullptr, nullptr, inst, nullptr);
    if (!hwnd)
        return 1;
    const wchar_t* cmd = GetCommandLineW();
    if (const wchar_t* t = wcsstr(cmd, L"--preview-update="))
        g_newVersion = std::wstring(t + 17).substr(0, std::wstring(t + 17).find(L' '));
    else if (wcsstr(cmd, L"--preview-update"))
        g_newVersion = L"v9.9.9";   // test: the update banner
    if (!snapshotDir.empty())
    {
        // The launcher at its own size; VIMP as in a 1600 x 900 window.
        if (IsMp())
        {
            RECT want{ 0, 0, 1344, 756 };
            AdjustWindowRect(&want, style, FALSE);
            SetWindowPos(hwnd, nullptr, 0, 0, want.right - want.left, want.bottom - want.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
        }
        Snapshots(hwnd, snapshotDir);
        DestroyWindow(hwnd);
        WSACleanup();
        CoUninitialize();
        return 0;
    }
    if (MultiplayerOnly() && !wcsstr(cmd, L"--test-full="))
    {
        ShowWindow(hwnd, show);
        ChooseOfflineBuild(hwnd, false);
    }
    GetWindowRect(hwnd,&g_launcherRect);
    if (IsMp()) EnterVimp(hwnd);
    else MenuMusicApply();
    // Solo: the launcher opens as Settings > Launcher window says (a window by default; full screen and borderless:
    // over its monitor).
    if (!IsMp() && snapshotDir.empty() && g_launcherDisplay != 1 && !wcsstr(cmd, L"--test-full="))
        ApplyMpDisplay(hwnd);
    if (const wchar_t* t = wcsstr(cmd, L"--test-full="))
    {
        // test: full-screen drawing at a given size, behind the other windows (for a capture).
        g_full = true;
        SetWindowLongPtrW(hwnd, GWL_STYLE, WS_POPUP);
        int tw = 1920, th = 1080;
        swscanf_s(t + 12, L"%dx%d", &tw, &th);
        SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, tw, th, SWP_FRAMECHANGED | SWP_NOACTIVATE);
        Layout(LogicalRect(hwnd));
    }
    if (!IsMp() && wcsstr(cmd, L"--screen settings"))
        ShowScreen(hwnd, Screen::Settings);
    else if (!IsMp() && wcsstr(cmd, L"--screen updates"))
        ShowScreen(hwnd, Screen::Updates);
    ShowWindow(hwnd, wcsstr(cmd, L"--test-full=") ? SW_SHOWNOACTIVATE : show);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (mutex)
        CloseHandle(mutex);
    WSACleanup();
    CoUninitialize();
    return 0;
}
