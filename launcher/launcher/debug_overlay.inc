// Debug mode (Settings > Advanced): a small log window over the bottom left corner of the game while it
// runs and is in front. It follows the game's logs as they are written:
//   Content\logs\VIEngine.log / VIMP.log        the game's own output (the runner, the loading, errors)
//   Content\logs\vi-mp-game.log               the multiplayer layer's start (VIMP)
//   ...\ScriptHookVI\ScriptHookVI.log         VIMP's mod (players joining and leaving, sync, bots,
//                                             network) or the solo script mods
// Each line gets the time it was read and a level (ERROR, WARN, INFO, DEBUG), in its colour; the
// newest lines at the bottom (it scrolls by itself). The window is see-through, never takes the
// mouse or the keyboard, and is painted 4 times a second at most (GDI, a few lines): no cost to
// the game worth naming. Included by launcher.cpp (inside its namespace).

namespace debugview
{
    constexpr UINT_PTR kTimer = 9;
    constexpr int kWidth = 760, kHeight = 330, kKeep = 300;

    enum class Level { Debug, Info, Warn, Error };
    struct Line
    {
        std::wstring time, text;
        Level level = Level::Info;
    };
    struct Followed
    {
        fs::path path;
        std::uintmax_t read = 0;
        bool started = false;
        std::string partial;
    };

    HWND g_window = nullptr;
    std::deque<Line> g_lines;
    std::vector<Followed> g_files;
    bool g_dirty = false;
    HFONT g_mono = nullptr, g_head = nullptr;

    Level LevelOf(const std::string& s)
    {
        std::string l = s;
        for (char& c : l)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (l.find("error") != std::string::npos || l.find("panic") != std::string::npos || l.find("failed") != std::string::npos ||
            l.find("crash") != std::string::npos || l.find("exception") != std::string::npos || l.find("refused") != std::string::npos)
            return Level::Error;
        if (l.find("warn") != std::string::npos || l.find("not loaded") != std::string::npos || l.find("missing") != std::string::npos ||
            l.find("timeout") != std::string::npos || l.find("kick") != std::string::npos || l.find("lost") != std::string::npos)
            return Level::Warn;
        if (l.find("debug") != std::string::npos || l.find("trace") != std::string::npos)
            return Level::Debug;
        return Level::Info;
    }

    // The files to follow, for this run (the solo game or VIMP's).
    void Follow()
    {
        g_files.clear();
        const fs::path logs = g_content / L"logs";
        g_files.push_back({ logs / RunLogName() });
        if (IsMp())
        {
            g_files.push_back({ logs / L"vi-mp-game.log" });
            g_files.push_back({ BinDir() / L"mp" / L"mods" / L"ScriptHookVI" / L"ScriptHookVI.log" });
        }
        else
            g_files.push_back({ g_content / L"mods" / L"ScriptHookVI" / L"ScriptHookVI.log" });
    }

    void Add(const std::string& raw, const std::wstring& source)
    {
        std::string s = raw;
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' '))
            s.pop_back();
        if (s.empty())
            return;
        // ANSI colour codes from the runner's console output.
        for (std::size_t at; (at = s.find('\x1b')) != std::string::npos;)
        {
            const std::size_t end = s.find('m', at);
            s.erase(at, end == std::string::npos ? std::string::npos : end - at + 1);
        }
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t time[16];
        swprintf(time, 16, L"%02d:%02d:%02d", t.wHour, t.wMinute, t.wSecond);
        Line line{ time, L"[" + source + L"] " + Widen(s), LevelOf(s) };
        g_lines.push_back(std::move(line));
        while (g_lines.size() > static_cast<std::size_t>(kKeep))
            g_lines.pop_front();
        g_dirty = true;
    }

    // New bytes of each file (a file started again from the start is read from its start).
    void ReadNew()
    {
        for (Followed& f : g_files)
        {
            std::error_code ec;
            const std::uintmax_t size = fs::file_size(f.path, ec);
            if (ec)
                continue;
            if (!f.started)
            {
                // Lines written before the game started (an older run) are skipped, but for the last few.
                f.started = true;
                f.read = size > 4096 ? size - 4096 : 0;
            }
            if (size < f.read)
                f.read = 0;
            if (size == f.read)
                continue;
            HANDLE h = CreateFileW(f.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                continue;
            LARGE_INTEGER at{};
            at.QuadPart = static_cast<LONGLONG>(f.read);
            SetFilePointerEx(h, at, nullptr, FILE_BEGIN);
            const DWORD want = static_cast<DWORD>(std::min<std::uintmax_t>(size - f.read, 256 * 1024));
            std::string buf(want, '\0');
            DWORD got = 0;
            ReadFile(h, buf.data(), want, &got, nullptr);
            CloseHandle(h);
            buf.resize(got);
            f.read += got;
            f.partial += buf;
            const std::wstring source = f.path.filename() == L"ScriptHookVI.log" ? std::wstring(IsMp() ? L"VIMP" : L"MOD") :
                                        f.path.filename() == L"vi-mp-game.log" ? std::wstring(L"MP") : std::wstring(L"GAME");
            for (std::size_t nl; (nl = f.partial.find('\n')) != std::string::npos;)
            {
                Add(f.partial.substr(0, nl), source);
                f.partial.erase(0, nl + 1);
            }
        }
    }

    // The game's main window (the visible top window of its process), or none.
    HWND GameWindow(DWORD pid)
    {
        struct Find { DWORD pid; HWND found; } find{ pid, nullptr };
        EnumWindows([](HWND h, LPARAM p) -> BOOL
        {
            auto* f = reinterpret_cast<Find*>(p);
            DWORD owner = 0;
            GetWindowThreadProcessId(h, &owner);
            if (owner == f->pid && IsWindowVisible(h) && !GetWindow(h, GW_OWNER))
            {
                f->found = h;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&find));
        return find.found;
    }

    void Paint(const POINT& at)
    {
        HDC screen = GetDC(nullptr);
        HDC dc = CreateCompatibleDC(screen);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = kWidth;
        bi.bmiHeader.biHeight = -kHeight;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp)
        {
            DeleteDC(dc);
            ReleaseDC(nullptr, screen);
            return;
        }
        HGDIOBJ old = SelectObject(dc, bmp);
        RECT all{ 0, 0, kWidth, kHeight };
        HBRUSH back = CreateSolidBrush(RGB(14, 8, 22));
        FillRect(dc, &all, back);
        DeleteObject(back);
        HBRUSH pink = CreateSolidBrush(RGB(240, 110, 170));
        RECT bar{ 0, 0, 4, kHeight };
        FillRect(dc, &bar, pink);
        DeleteObject(pink);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, g_head);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT head{ 14, 4, kWidth - 10, 26 };
        int counts[4] = {};
        for (const Line& l : g_lines)
            ++counts[static_cast<int>(l.level)];
        const std::wstring title = L"VI DEBUG  \x2022  " + std::to_wstring(counts[3]) + L" errors, " + std::to_wstring(counts[2]) + L" warnings  \x2022  F9: performance panel";
        DrawTextW(dc, title.c_str(), -1, &head, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, g_mono);
        const int lineH = 16, top = 30, rows = (kHeight - top - 4) / lineH;
        const int first = std::max(0, static_cast<int>(g_lines.size()) - rows);
        for (int i = first, y = top; i < static_cast<int>(g_lines.size()); ++i, y += lineH)
        {
            const Line& l = g_lines[i];
            static const wchar_t* tags[] = { L"DEBUG", L"INFO ", L"WARN ", L"ERROR" };
            static const COLORREF colours[] = { RGB(140, 130, 160), RGB(120, 200, 255), RGB(255, 200, 80), RGB(255, 90, 100) };
            const int lv = static_cast<int>(l.level);
            SetTextColor(dc, RGB(160, 150, 175));
            RECT t{ 14, y, 80, y + lineH };
            DrawTextW(dc, l.time.c_str(), -1, &t, DT_LEFT | DT_SINGLELINE);
            SetTextColor(dc, colours[lv]);
            RECT g{ 82, y, 132, y + lineH };
            DrawTextW(dc, tags[lv], -1, &g, DT_LEFT | DT_SINGLELINE);
            SetTextColor(dc, l.level == Level::Info ? RGB(235, 230, 240) : colours[lv]);
            RECT x{ 136, y, kWidth - 8, y + lineH };
            DrawTextW(dc, l.text.c_str(), -1, &x, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        GdiFlush();
        // See-through: the whole picture at 82 % (premultiplied for UpdateLayeredWindow).
        auto* px = static_cast<BYTE*>(bits);
        constexpr BYTE kAlpha = 210;
        for (int i = 0; i < kWidth * kHeight; ++i)
        {
            px[i * 4 + 0] = static_cast<BYTE>(px[i * 4 + 0] * kAlpha / 255);
            px[i * 4 + 1] = static_cast<BYTE>(px[i * 4 + 1] * kAlpha / 255);
            px[i * 4 + 2] = static_cast<BYTE>(px[i * 4 + 2] * kAlpha / 255);
            px[i * 4 + 3] = kAlpha;
        }
        POINT from{ 0, 0 };
        SIZE size{ kWidth, kHeight };
        BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        POINT to = at;
        UpdateLayeredWindow(g_window, screen, &to, &size, dc, &from, 0, &blend, ULW_ALPHA);
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
    }

    void Hide()
    {
        if (g_window && IsWindowVisible(g_window))
            ShowWindow(g_window, SW_HIDE);
    }

    // Every 250 ms (kTimer): the game running, debug mode on, and the game in front: shown at its top left.
    void Tick()
    {
        // The log panel is the engine's now (VI_DEBUG_PANEL): painted in the game's own frames, it stays
        // whichever window has the focus. This window no longer shows.
        constexpr bool kNative = true;
        const DWORD pid = (g_debug && !kNative) ? FindGamePid() : 0;
        if (!pid)
        {
            Hide();
            g_files.clear();
            return;
        }
        if (g_files.empty())
        {
            Follow();
            g_lines.clear();
            Add("Debug mode on: following the game's logs", L"VI");
        }
        ReadNew();
        HWND game = GameWindow(pid);
        HWND front = GetForegroundWindow();
        DWORD frontPid = 0;
        GetWindowThreadProcessId(front, &frontPid);
        // (The launcher's own loading cover over the game counts as the game: in solo it is in front
        // while the game loads, and the log window went away.)
        if (!game || IsIconic(game) || (frontPid != pid && front != g_window && frontPid != GetCurrentProcessId()))
        {
            Hide();
            return;
        }
        // One window at a time: while the VIMP admin menu (F1) is open, the log window steps aside.
        HWND admin = FindWindowW(L"VIMP admin", nullptr);
        if (admin && IsWindowVisible(admin))
        {
            Hide();
            return;
        }
        if (!g_window)
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"VI-DebugView";
            RegisterClassW(&wc);
            g_window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"VI Debug",
                                       WS_POPUP, 0, 0, kWidth, kHeight, nullptr, nullptr, wc.hInstance, nullptr);
            g_mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
            g_head = CreateFontW(-15, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            g_dirty = true;
        }
        if (!g_window)
            return;
        // Bottom left of the game's picture (the admin menu and the game's own panels use the top).
        RECT client{};
        GetClientRect(game, &client);
        POINT at{ 12, std::max<LONG>(12, client.bottom - kHeight - 12) };
        ClientToScreen(game, &at);
        static POINT last{ -1, -1 };
        if (g_dirty || at.x != last.x || at.y != last.y || !IsWindowVisible(g_window))
        {
            Paint(at);
            last = at;
            g_dirty = false;
        }
        if (!IsWindowVisible(g_window))
            ShowWindow(g_window, SW_SHOWNOACTIVATE);
        SetWindowPos(g_window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}
