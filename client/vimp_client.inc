// VIMP client: server browser, lobby, networking with Launch Server, Discord login.
// Included by VI Launcher's launcher.cpp inside its anonymous namespace (it uses its
// drawing, input and settings helpers). Part of VIMP (GPL-3.0-or-later).

    // --- VIMP: server browser ----------------------------------------------------------
    struct ServerRow
    {
        std::wstring name, address, mode, desc, country;   // desc: its line under the name; country: 2 letters (FR...)
        std::wstring version;                              // the VIMP version it runs ("0.1.1"); empty: older than 0.1.1
        std::vector<std::wstring> resources;               // the server's resources (INFO), shown as tags
        int players = 0, maxPlayers = 0;
        std::atomic<int> ping{ -2 };   // -2 not measured yet, -1 unreachable, else ms
        bool live = false, locked = false;   // live: the server answered INFO (name, players, mode are its own)
        std::string ids;                      // its players' Discord ids (INFO), for friends
        std::string banner;                   // its own banner's https address (INFO, server.cfg banner_url)
        ServerRow() = default;
        ServerRow(const ServerRow& o) : name(o.name), address(o.address), mode(o.mode), desc(o.desc), country(o.country), players(o.players), maxPlayers(o.maxPlayers), ping(o.ping.load()),
                                        live(o.live), locked(o.locked), ids(o.ids), resources(o.resources), version(o.version), banner(o.banner) {}
        ServerRow& operator=(const ServerRow& o)
        {
            name = o.name;
            address = o.address;
            mode = o.mode;
            desc = o.desc;
            country = o.country;
            players = o.players;
            maxPlayers = o.maxPlayers;
            ping = o.ping.load();
            live = o.live;
            locked = o.locked;
            ids = o.ids;
            resources = o.resources;
            version = o.version;
            banner = o.banner;
            return *this;
        }
    };
    std::vector<ServerRow> g_servers;  // the list shown: the public servers (master list) or the recent ones (servers.json)
    int g_listTab = 0;                 // 0 public, 1 recent, 2 favorites
    int g_masterState = 0;             // public list: 0 loading, 1 received, 2 the master list did not answer
    constexpr UINT kMasterList = WM_APP + 8;
    int g_serverGen = 0;               // bumped by LoadServers: late answers for an older list are dropped
    // A server's answer to INFO (posted by RefreshPings' threads as kServerInfo).
    struct ServerInfo
    {
        int gen = 0;                   // -1: only for the friends (where they are)
        std::size_t index = 0;
        int ping = -1, players = 0, maxPlayers = 0;
        bool live = false, locked = false;
        std::wstring name, mode, address, desc, country, version;
        std::vector<std::wstring> resources;
        std::string ids, banner;
    };
    constexpr UINT kServerInfo = WM_APP + 5;
    std::wstring g_address;            // Direct connect
    RECT g_serverList{}, g_side{}, g_addressBox{}, g_buttons[5]{}, g_lobbyButtons[3]{}, g_chatBox{};
    Anim g_lobbyAnim[3];
    int g_lobbyFocus = 0;              // 0 Play, 1 Settings, 2 Leave
    Anim g_serverAnim[10], g_buttonAnim[5];
    constexpr int kMpButtons = 3;      // Join, Host, Refresh (Settings and Quit are in the side bar)
    // "Key : value": a space on both sides of the colon (the user's format, 2026-12-16).
    std::wstring Spaced(std::wstring s)
    {
        for (std::size_t at = s.find(L": "); at != std::wstring::npos; at = s.find(L": ", at + 2))
            if (at > 0 && s[at - 1] != L' ' && s[at - 1] != L'\x00A0')
            {
                s.insert(at, 1, L'\x00A0');   // no break between the word and its colon
                ++at;
            }
        return s;
    }
    int g_mpFocus = 0;                 // 0..n-1 servers, n address, n+1.. buttons
    int g_selected = -1;
    constexpr int kServerRowH = 54, kMaxServers = 10;
    RECT g_listTabs[3]{};
    std::vector<RECT> g_starRects;     // each shown row's favorite star
    SOCKET g_listen = INVALID_SOCKET;

    fs::path ServersJson() { return ConfigFile(L"servers.json"); }

    std::string JsonField(const std::string& obj, const char* key)
    {
        const std::string k = std::string("\"") + key + "\"";
        auto at = obj.find(k);
        if (at == std::string::npos)
            return {};
        at = obj.find(':', at + k.size());
        if (at == std::string::npos)
            return {};
        ++at;
        while (at < obj.size() && (obj[at] == ' ' || obj[at] == '\t'))
            ++at;
        if (at < obj.size() && obj[at] == '"')
        {
            const auto end = obj.find('"', at + 1);
            return end == std::string::npos ? std::string() : obj.substr(at + 1, end - at - 1);
        }
        auto end = at;
        while (end < obj.size() && (std::isdigit(static_cast<unsigned char>(obj[end])) || obj[end] == '-'))
            ++end;
        return obj.substr(at, end - at);
    }

    std::vector<ServerRow> ReadRecents()
    {
        std::vector<ServerRow> rows;
        if (!fs::exists(ServersJson()))
        {
            std::ofstream out(ServersJson(), std::ios::trunc);
            out << "{\n  \"_comment\": \"Your servers. Add one per line: { \\\"name\\\": \\\"My server\\\", \\\"address\\\": \\\"host:port\\\", \\\"mode\\\": \\\"Free roam\\\", \\\"players\\\": 0, \\\"max_players\\\": 32 }\",\n"
                   "  \"servers\": [\n"
                   "  ]\n}\n";
        }
        std::ifstream in(ServersJson(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto list = text.find("\"servers\"");
        for (auto at = text.find('{', list == std::string::npos ? 0 : list); at != std::string::npos && rows.size() < kMaxServers; at = text.find('{', at + 1))
        {
            const auto end = text.find('}', at);
            if (end == std::string::npos)
                break;
            const std::string obj = text.substr(at, end - at + 1);
            ServerRow row;
            row.name = Widen(JsonField(obj, "name"));
            row.address = Widen(JsonField(obj, "address"));
            row.mode = Widen(JsonField(obj, "mode"));
            row.players = std::atoi(JsonField(obj, "players").c_str());
            row.maxPlayers = std::atoi(JsonField(obj, "max_players").c_str());
            // The placeholder row older versions wrote ("Local server (example)") is not shown.
            if (!row.address.empty() && row.name.find(L"(example)") == std::wstring::npos)
                rows.push_back(row);
            at = end;
        }
        return rows;
    }

    // Favorites: Content\config\favorites.txt, one "address<TAB>name" a line (the star of a row).
    std::vector<std::pair<std::wstring, std::wstring>> ReadFavorites()
    {
        std::vector<std::pair<std::wstring, std::wstring>> out;
        std::ifstream in(ConfigFile(L"favorites.txt"), std::ios::binary);
        for (std::string line; std::getline(in, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const auto tab = line.find('\t');
            const std::wstring address = Widen(line.substr(0, tab));
            if (!address.empty())
                out.push_back({ address, tab == std::string::npos ? address : Widen(line.substr(tab + 1)) });
        }
        return out;
    }
    bool IsFavorite(const std::wstring& address)
    {
        for (const auto& f : ReadFavorites())
            if (_wcsicmp(f.first.c_str(), address.c_str()) == 0)
                return true;
        return false;
    }
    void ToggleFavorite(const ServerRow& row)
    {
        auto list = ReadFavorites();
        const auto it = std::find_if(list.begin(), list.end(), [&](const auto& f) { return _wcsicmp(f.first.c_str(), row.address.c_str()) == 0; });
        if (it != list.end())
            list.erase(it);
        else
            list.push_back({ row.address, row.name });
        std::ofstream out(ConfigFile(L"favorites.txt"), std::ios::binary | std::ios::trunc);
        for (const auto& [address, name] : list)
            out << Narrow(address) << '\t' << Narrow(name) << "\n";
    }

    int JoinedSlots()
    {
        for (const ServerRow& r : g_servers)
            if (_wcsicmp(r.address.c_str(), g_mpServer.c_str()) == 0 && r.maxPlayers > 0)
                return r.maxPlayers;
        for (const ServerRow& r : ReadRecents())
            if (_wcsicmp(r.address.c_str(), g_mpServer.c_str()) == 0 && r.maxPlayers > 0)
                return r.maxPlayers;
        return 0;
    }

    void LoadServers()
    {
        ++g_serverGen;
        if (g_listTab == 2)
        {
            g_servers.clear();
            for (const auto& [address, name] : ReadFavorites())
            {
                ServerRow row;
                row.address = address;
                row.name = name;
                g_servers.push_back(row);
            }
            return;
        }
        g_servers = ReadRecents();
    }

    // --- HTTP (WinHTTP): an answer's status and body ---------------------------------------
    struct HttpReply { int status = 0; std::string body; };

    HttpReply HttpCall(const wchar_t* method, const std::string& url, const std::string& body = {}, const std::wstring& headers = {})
    {
        HttpReply reply;
        const std::wstring wurl = Widen(url);
        URL_COMPONENTS u{ sizeof(u) };
        wchar_t host[256] = {}, path[2048] = {};
        u.lpszHostName = host;
        u.dwHostNameLength = 256;
        u.lpszUrlPath = path;
        u.dwUrlPathLength = 2048;
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &u))
            return reply;
        // The query string is part of the path to send.
        std::wstring full = path;
        if (const auto q = wurl.find(L'?'); q != std::wstring::npos && full.find(L'?') == std::wstring::npos)
            full += wurl.substr(q);
        HINTERNET session = WinHttpOpen(L"VIMP", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return reply;
        WinHttpSetTimeouts(session, 8000, 8000, 10000, 15000);
        if (HINTERNET conn = WinHttpConnect(session, host, u.nPort, 0))
        {
            if (HINTERNET req = WinHttpOpenRequest(conn, method, full.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                   u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0))
            {
                if (WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), headers.empty() ? 0 : static_cast<DWORD>(-1),
                                       body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                                       static_cast<DWORD>(body.size()), 0) &&
                    WinHttpReceiveResponse(req, nullptr))
                {
                    DWORD status = 0, size = sizeof(status);
                    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
                    reply.status = static_cast<int>(status);
                    char buf[8192];
                    DWORD read = 0;
                    while (reply.body.size() < 4 * 1024 * 1024 && WinHttpReadData(req, buf, sizeof(buf), &read) && read)
                        reply.body.append(buf, read);
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
        WinHttpCloseHandle(session);
        return reply;
    }

    // A JSON string's \uXXXX and \" escapes (names from Discord).
    std::string JsonUnescape(const std::string& in)
    {
        std::wstring w;
        const std::wstring s = Widen(in);
        for (std::size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == L'\\' && i + 1 < s.size())
            {
                const wchar_t n = s[++i];
                if (n == L'u' && i + 4 < s.size())
                {
                    w += static_cast<wchar_t>(std::wcstoul(s.substr(i + 1, 4).c_str(), nullptr, 16));
                    i += 4;
                }
                else
                    w += n == L'n' ? L' ' : n;
            }
            else
                w += s[i];
        }
        return Narrow(w);
    }

    struct Seen { std::wstring server; std::wstring address; std::uint64_t when = 0; };
    std::map<std::string, Seen> g_seen;          // a Discord id -> the server whose INFO listed it last

    // One server of the list asked for its card: connect (the time it takes is the ping), "INFO",
    // and its answer "INFO <players> <max> <name> <mode> <open|password>" (a hidden server closes
    // without answering: then only the ping, and the name and mode of servers.json stay).
    ServerInfo QueryServer(const std::wstring& address)
    {
        ServerInfo info;
        std::wstring host = address, port = std::to_wstring(30120);
        if (const auto at = host.rfind(L'@'); at != std::wstring::npos)
            host = host.substr(at + 1);
        if (const auto colon = host.rfind(L':'); colon != std::wstring::npos)
        {
            port = host.substr(colon + 1);
            host = host.substr(0, colon);
        }
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(Narrow(host).c_str(), Narrow(port).c_str(), &hints, &res) != 0 || !res)
            return info;
        SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (s != INVALID_SOCKET)
        {
            u_long nb = 1;
            ioctlsocket(s, FIONBIO, &nb);
            const auto t0 = GetTickCount64();
            connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
            fd_set w, e;
            FD_ZERO(&w);
            FD_ZERO(&e);
            FD_SET(s, &w);
            FD_SET(s, &e);
            timeval tv{ 1, 500000 };
            if (select(0, nullptr, &w, &e, &tv) > 0 && FD_ISSET(s, &w))
            {
                info.ping = static_cast<int>(GetTickCount64() - t0);
                const char ask[] = "INFO\n";
                send(s, ask, sizeof(ask) - 1, 0);
                std::string line;
                const auto until = GetTickCount64() + 1500;
                while (line.find('\n') == std::string::npos && GetTickCount64() < until && line.size() < 1024)
                {
                    fd_set r;
                    FD_ZERO(&r);
                    FD_SET(s, &r);
                    timeval wait{ 0, 200000 };
                    if (select(0, &r, nullptr, nullptr, &wait) <= 0)
                        continue;
                    char chunk[512];
                    const int n = recv(s, chunk, sizeof(chunk), 0);
                    if (n <= 0)
                        break;
                    line.append(chunk, n);
                }
                if (const auto nl = line.find('\n'); nl != std::string::npos)
                    line.erase(nl);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                std::vector<std::string> f;
                for (std::size_t at = 0;;)
                {
                    const auto tab = line.find('\t', at);
                    f.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
                    if (tab == std::string::npos)
                        break;
                    at = tab + 1;
                }
                if (f.size() >= 5 && f[0] == "INFO")
                {
                    info.ids = f.size() >= 7 ? f[6] : std::string();
                    info.live = true;
                    info.players = std::atoi(f[1].c_str());
                    info.maxPlayers = std::atoi(f[2].c_str());
                    info.name = Widen(f[3]);
                    info.mode = Widen(f[4]);
                    info.locked = f.size() >= 6 && f[5] == "password";
                    info.desc = f.size() >= 8 ? Widen(f[7]) : std::wstring();
                    info.country = f.size() >= 9 ? Widen(f[8]) : std::wstring();
                    if (f.size() >= 10)   // its resources, comma separated
                    {
                        std::string one;
                        for (const char ch : f[9] + ",")
                            if (ch == ',')
                            {
                                if (!one.empty() && info.resources.size() < 24)
                                    info.resources.push_back(Widen(one.substr(0, 24)));
                                one.clear();
                            }
                            else
                                one += ch;
                    }
                    info.banner = f.size() >= 15 && f[14].size() <= 512 ? f[14] : std::string();
                    info.version = f.size() >= 11 ? Widen(f[10].substr(0, 32)) : std::wstring();   // VIMP 0.1.1 and later
                }
            }
            closesocket(s);
        }
        freeaddrinfo(res);
        return info;
    }

    // Asks one server (a thread); its answer comes back as kServerInfo.
    void QueryAsync(int gen, std::size_t index, const std::wstring& address)
    {
        auto* job = new ServerInfo;
        job->gen = gen;
        job->index = index;
        job->address = address;
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            auto* job = static_cast<ServerInfo*>(p);
            ServerInfo info = QueryServer(job->address);
            info.gen = job->gen;
            info.index = job->index;
            info.address = job->address;
            *job = info;
            if (!PostMessageW(g_main, kServerInfo, 0, reinterpret_cast<LPARAM>(job)))
                delete job;
            return 0;
        }, job, 0, nullptr);
    }

    // A list row may only point at a public address: no loopback, private, link-local or local name,
    // so a list cannot send a player to a device of their own network (security review, finding 5).
    bool IsPublicAddress(const std::wstring& address)
    {
        std::wstring host = address;
        if (!host.empty() && host[0] == L'[')
            return false;   // IPv6 literals: not used by VIMP's list
        if (const auto colon = host.rfind(L':'); colon != std::wstring::npos)
            host = host.substr(0, colon);
        if (host.empty() || host.size() > 253)
            return false;
        std::wstring low = host;
        for (wchar_t& ch : low)
            ch = static_cast<wchar_t>(std::towlower(ch));
        if (low == L"localhost" || (low.size() > 10 && low.compare(low.size() - 10, 10, L".localhost") == 0) ||
            (low.size() > 6 && low.compare(low.size() - 6, 6, L".local") == 0) || (low.size() > 4 && low.compare(low.size() - 4, 4, L".lan") == 0))
            return false;
        unsigned a = 0, b = 0, c = 0, d = 0;
        wchar_t extra = 0;
        if (swscanf_s(host.c_str(), L"%u.%u.%u.%u%c", &a, &b, &c, &d, &extra, 1) == 4)
        {
            if (a > 255 || b > 255 || c > 255 || d > 255)
                return false;
            if (a == 0 || a == 10 || a == 127 || a >= 224 || (a == 169 && b == 254) || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) ||
                (a == 100 && b >= 64 && b <= 127))
                return false;
            return true;
        }
        if (low.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789.-") != std::wstring::npos || low.find(L'.') == std::wstring::npos)
            return false;   // a host name: letters, digits, dots and dashes, with a dot (no bare local name)
        return true;
    }

    // Security review, finding 1: the identity key of each server joined (and of the master list), kept the
    // first time it is seen (known_servers.txt: "<address or master url><TAB><key>"); a server that shows
    // another key later is refused, unless the signed master list says it changed. g_listKeys: the keys the
    // signed master list gives.
    std::mutex g_keyLock;
    std::map<std::string, std::string> g_listKeys;
    // g_mpServerKeyW (launcher.cpp): the joined server's key, for the game (VI_MP_SERVERKEY).
    fs::path KnownServersFile() { return ConfigFile(L"known_servers.txt"); }
    std::string KnownKey(const std::string& where)
    {
        std::lock_guard<std::mutex> l(g_keyLock);
        std::ifstream in(KnownServersFile());
        for (std::string line; std::getline(in, line);)
        {
            const auto t = line.find('\t');
            const std::string key = t == std::string::npos ? std::string() : line.substr(t + 1, 128);
            if (t != std::string::npos && line.substr(0, t) == where && vimp_sec::IsKeyHex(key))
                return key;
        }
        return {};
    }
    void PinKey(const std::string& where, const std::string& key)
    {
        std::lock_guard<std::mutex> l(g_keyLock);
        std::vector<std::string> lines;
        {
            std::ifstream in(KnownServersFile());
            for (std::string line; std::getline(in, line) && lines.size() < 4096;)
                if (line.substr(0, line.find('\t')) != where)
                    lines.push_back(line);
        }
        lines.push_back(where + "\t" + key);
        std::ofstream out(KnownServersFile(), std::ios::trunc);
        for (const auto& line : lines)
            out << line << "\n";
    }
    std::string ListKey(const std::string& where)
    {
        std::lock_guard<std::mutex> l(g_keyLock);
        const auto it = g_listKeys.find(where);
        return it == g_listKeys.end() ? std::string() : it->second;
    }

    // The master list's servers: "S <address> <name> <mode> <players> <max> <access> <version> <key>" lines, then
    // "SIG <the list's key> <signature>" (security review, findings 1 and 5): a list whose signature is wrong, or
    // missing once the list's key is known, is refused; the servers' keys are used only from a signed list.
    std::vector<ServerRow> ParseMasterList(const std::string& body, bool* verified = nullptr)
    {
        std::vector<ServerRow> rows;
        bool signedOk = false;
        {
            const auto at = body.rfind("\nSIG\t");
            const std::string pinned = KnownKey("master " + g_masterUrl);
            if (at != std::string::npos)
            {
                std::string sigLine = body.substr(at + 1);
                sigLine = sigLine.substr(0, sigLine.find_first_of("\r\n"));
                const auto f = vimp_sec::Split(sigLine);
                signedOk = f.size() >= 3 && (pinned.empty() || vimp_sec::Same(pinned, f[1])) &&
                           vimp_sec::Verify(f[1], vimp_sec::Hash({}, { body.substr(0, at + 1) }), f[2]);
                if (signedOk && pinned.empty())
                    PinKey("master " + g_masterUrl, f[1]);
            }
            if (!signedOk && !pinned.empty())
                return rows;   // not the list VIMP knows: shown as not available
        }
        if (verified) *verified = signedOk;
        std::map<std::string, std::string> keys;
        std::size_t at = 0;
        while (at < body.size())
        {
            auto nl = body.find('\n', at);
            if (nl == std::string::npos)
                nl = body.size();
            std::string line = body.substr(at, nl - at);
            at = nl + 1;
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const std::vector<std::wstring> f = [&] {
                std::vector<std::wstring> out;
                const std::wstring w = Widen(line);
                for (std::size_t from = 0;;)
                {
                    const auto t = w.find(L'\t', from);
                    out.push_back(w.substr(from, t == std::wstring::npos ? std::wstring::npos : t - from));
                    if (t == std::wstring::npos)
                        break;
                    from = t + 1;
                }
                return out;
            }();
            if (f.size() < 7 || f[0] != L"S")
                continue;
            if (!IsPublicAddress(f[1]))
                continue;
            ServerRow r;
            r.address = f[1];
            r.name = f[2];
            r.mode = f[3];
            r.players = _wtoi(f[4].c_str());
            r.maxPlayers = _wtoi(f[5].c_str());
            r.locked = f[6] == L"password";
            r.version = f.size() >= 8 ? f[7].substr(0, 32) : std::wstring();
            if (signedOk && f.size() >= 9 && vimp_sec::IsKeyHex(Narrow(f[8])))
                keys[Narrow(f[1])] = Narrow(f[8]);
            rows.push_back(r);
        }
        {
            std::lock_guard<std::mutex> l(g_keyLock);
            for (auto& [where, key] : keys)
                g_listKeys[where] = key;
        }
        std::stable_sort(rows.begin(), rows.end(), [](const ServerRow& a, const ServerRow& b) { return a.players > b.players; });
        if (rows.size() > static_cast<std::size_t>(kMaxServers))
            rows.resize(kMaxServers);
        return rows;
    }

    // The list shown, again: the recent servers from servers.json, or the public ones from the
    // master list; then each server is asked for its card (INFO: live name, players, ping).
    void RefreshPings()
    {
        if (g_listTab == 1 || g_listTab == 2)
        {
            LoadServers();
            for (std::size_t i = 0; i < g_servers.size(); ++i)
                QueryAsync(g_serverGen, i, g_servers[i].address);
            return;
        }
        ++g_serverGen;
        g_servers.clear();
        g_masterState = 0;
        auto* job = new std::pair<int, std::string>(g_serverGen, g_masterUrl);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            auto* job = static_cast<std::pair<int, std::string>*>(p);
            const HttpReply r = HttpCall(L"GET", job->second + "/list");
            bool verified = false;
            auto* rows = new std::vector<ServerRow>(ParseMasterList(r.body, &verified));
            const bool ok = r.status == 200 && r.body.rfind("OK", 0) == 0;
            if (!PostMessageW(g_main, kMasterList, MAKEWPARAM(job->first & 0x7FFF, ok ? (verified ? 2 : 1) : 0), reinterpret_cast<LPARAM>(rows)))
                delete rows;
            delete job;
            return 0;
        }, job, 0, nullptr);
    }

    // The master list's answer (kMasterList).
    void ApplyMasterList(int gen, bool ok, std::vector<ServerRow>* rows)
    {
        if ((g_serverGen & 0x7FFF) != gen || g_listTab != 0)
            return;
        g_masterState = ok ? 1 : 2;
        g_servers = *rows;
        if (g_selected >= static_cast<int>(g_servers.size()))
            g_selected = -1;
        for (std::size_t i = 0; i < g_servers.size(); ++i)
            QueryAsync(g_serverGen, i, g_servers[i].address);
    }

    // Friends: every known server (recent and public) asked who is on it (only g_seen changes).
    void RefreshFriends()
    {
        for (const ServerRow& r : ReadRecents())
            QueryAsync(-1, 0, r.address);
        auto* url = new std::string(g_masterUrl);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            const std::string url = *static_cast<std::string*>(p);
            delete static_cast<std::string*>(p);
            for (const ServerRow& r : ParseMasterList(HttpCall(L"GET", url + "/list").body))
                QueryAsync(-1, 0, r.address);
            return 0;
        }, url, 0, nullptr);
    }

    // A server's answer, into its row (kServerInfo).
    void ApplyServerInfo(const ServerInfo& info)
    {
        // Friends: who is on this server.
        if (info.live && !info.ids.empty())
            for (std::size_t at = 0; at <= info.ids.size();)
            {
                auto comma = info.ids.find(',', at);
                if (comma == std::string::npos)
                    comma = info.ids.size();
                const std::string id = info.ids.substr(at, comma - at);
                if (!id.empty())
                    g_seen[id] = { info.name, info.address, GetTickCount64() };
                at = comma + 1;
            }
        if (info.gen != g_serverGen || info.index >= g_servers.size())
            return;
        ServerRow& row = g_servers[info.index];
        row.ping = info.ping;
        if (!info.live)
            return;
        row.live = true;
        row.locked = info.locked;
        row.ids = info.ids;
        row.players = info.players;
        row.maxPlayers = info.maxPlayers;
        if (!info.name.empty())
            row.name = info.name;
        if (!info.mode.empty())
            row.mode = info.mode;
        row.desc = info.desc;
        row.resources = info.resources;
        row.version = info.version;
        row.banner = info.banner;
        row.country.clear();
        for (const wchar_t ch : info.country)
            if (row.country.size() < 2 && std::iswalpha(ch))
                row.country += static_cast<wchar_t>(std::towupper(ch));
    }

    // servers.json written back (the servers joined by address are added to it: the list's history).
    std::string JsonText(const std::wstring& text)
    {
        std::string out;
        for (const char ch : Narrow(text))
            if (ch == '"' || ch == '\\')
                out += '\'';
            else if (static_cast<unsigned char>(ch) >= 32)
                out += ch;
        return out;
    }

    void SaveServers(const std::vector<ServerRow>& rows)
    {
        std::ofstream out(ServersJson(), std::ios::trunc | std::ios::binary);
        out << "{\n  \"_comment\": \"Your servers (the ones you join by address are added here). One per line: { \\\"name\\\": \\\"My server\\\", \\\"address\\\": \\\"host:port\\\", \\\"mode\\\": \\\"Free roam\\\", \\\"players\\\": 0, \\\"max_players\\\": 32 }\",\n"
               "  \"servers\": [\n";
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            const ServerRow& r = rows[i];
            out << "    { \"name\": \"" << JsonText(r.name) << "\", \"address\": \"" << JsonText(r.address) << "\", \"mode\": \"" << JsonText(r.mode)
                << "\", \"players\": " << r.players << ", \"max_players\": " << r.maxPlayers << " }" << (i + 1 < rows.size() ? "," : "") << "\n";
        }
        out << "  ]\n}\n";
    }

    // The server just joined (WELCOME), kept in the recent servers (servers.json): its row updated,
    // or a new one at the top.
    void RememberServer(const std::wstring& address, const std::wstring& name)
    {
        if (address.empty())
            return;
        std::vector<ServerRow> rows = ReadRecents();
        auto same = [&](const ServerRow& r) { return _wcsicmp(r.address.c_str(), address.c_str()) == 0; };
        const auto it = std::find_if(rows.begin(), rows.end(), same);
        ServerRow row = it != rows.end() ? *it : ServerRow{};
        if (it != rows.end())
            rows.erase(it);
        row.address = address;
        if (!name.empty())
            row.name = name;
        if (row.name.empty())
            row.name = address;
        if (row.maxPlayers <= 0)
            row.maxPlayers = 32;
        rows.insert(rows.begin(), row);   // the most recent first
        if (rows.size() > static_cast<std::size_t>(kMaxServers))
            rows.resize(kMaxServers);
        SaveServers(rows);
        if (g_listTab == 1)
            RefreshPings();
    }

    // The multiplayer layer (placeholder): a log, and for Host a TCP listener on 7777.
    void LayerLog(const std::wstring& text)
    {
        if (!g_logs && !g_debug) return;
        std::error_code ec;
        fs::create_directories(g_content / L"logs", ec);
        std::ofstream out(g_content / L"logs" / L"VI-Launcher.log", std::ios::app);
        SYSTEMTIME t;
        GetLocalTime(&t);
        char stamp[32];
        sprintf_s(stamp, "%02u:%02u:%02u ", t.wHour, t.wMinute, t.wSecond);
        out << stamp << Narrow(text) << "\n";
    }

    // --- VIMP networking: our dedicated server (Server\Launch Server.exe, src/server/server.cpp) ----
    // One TCP connection; lines "<COMMAND>\t<fields...>\n" both ways. The reading thread posts
    // each line to the window (kNetLine). Discord sign-in, when the server asks: the browser
    // opens Discord's authorize page, which sends the player back to 127.0.0.1:53134/callback;
    // the code goes with the server's nonce to the central auth service (which alone holds the
    // app's secret) for a ticket, and the ticket to the server, which checks it there.
    constexpr UINT kNetLine = WM_APP + 4;
    constexpr int kDefaultPort = 30120;
    std::atomic<bool> g_pcLogin{false};
    bool g_passwordPrompt = false;
    SOCKET g_net = INVALID_SOCKET;
    vimp_sec::Channel g_netSec;        // the lobby connection's encryption (security review, finding 1)
    HANDLE g_serverProc = nullptr;     // the server Host started
    std::wstring g_lobbyMotd, g_netStatus, g_chatInput, g_discordName;   // g_lobbyName: launcher.cpp
    std::wstring ShownDiscordName();
    std::vector<std::wstring> g_lobbyPlayers, g_chat;
    // g_mpServer / g_mpSession (launcher.cpp, read by Launch): the server's host:port and our
    // session token (SESSION), handed to the game as VI_MP_SERVER / VI_MP_SESSION for VIMP.asi.

    void NetSend(const std::wstring& line)
    {
        if (g_net == INVALID_SOCKET)
            return;
        g_netSec.Send(g_net, Narrow(line) + "\n");   // always encrypted (security review, finding 1)
    }

    // The launcher's own events (sign-in, connection state...) go to the window with wParam 1; a
    // server's lines with 0 (PostServerLine): OnNetLine ignores the launcher's own event names when
    // a server sends them (security review, finding 7).
    void PostLine(const std::string& line)
    {
        auto* copy = new std::wstring(Widen(line));
        if (!PostMessageW(g_main, kNetLine, 1, reinterpret_cast<LPARAM>(copy)))
            delete copy;
    }
    // Loading-screen file pieces (ASSETDATA) posted and not handled yet: the reader waits while there
    // are more than a few, so the window's own input and painting keep going during a download.
    std::atomic<int> g_assetQueued{ 0 };

    void PostServerLine(const std::string& line)
    {
        const bool piece = line.rfind("ASSETDATA", 0) == 0 || line.rfind("FDATA", 0) == 0;
        auto* copy = new std::wstring(Widen(line));
        if (!PostMessageW(g_main, kNetLine, 0, reinterpret_cast<LPARAM>(copy)))
        {
            delete copy;
            return;
        }
        if (piece)
        {
            ++g_assetQueued;
            for (int waited = 0; g_assetQueued > 4 && waited < 2000; waited += 2)
                Sleep(2);
        }
    }

    // --- A server's password: asked in a small window of its own (the text hidden), then joined with it.
    struct PasswordAsk { std::wstring server, answer; bool ok = false; };

    LRESULT CALLBACK PasswordProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        auto* ask = reinterpret_cast<PasswordAsk*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg)
        {
        case WM_CREATE:
        {
            ask = static_cast<PasswordAsk*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ask));
            HWND edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                                        36, 110, 388, 27, hwnd, reinterpret_cast<HMENU>(100), nullptr, nullptr);
            if (!edit) return -1;
            SendMessageW(edit, EM_SETLIMITTEXT, 127, 0);
            SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(g_font.row), TRUE);
            for (int i = 0; i < 2; ++i)
            {
                HWND button = CreateWindowExW(0,L"BUTTON", i == 0 ? T(L"Join", L"Rejoindre") : T(L"Cancel", L"Annuler"),
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, i == 0 ? 240 : 24, 166, 196, 44, hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(i == 0 ? IDOK : IDCANCEL)), nullptr, nullptr);
                if (!button) return -1;
            }
            SetFocus(edit);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_CTLCOLOREDIT:
        {
            const HDC dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, kWhite);
            SetBkColor(dc, RGB(26,23,44));
            SetDCBrushColor(dc, RGB(26,23,44));
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        case WM_PAINT:
        {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT area{};
            GetClientRect(hwnd, &area);
            FillBox(dc, area, 0, RGB(15,12,30), 255);
            BoxShape(dc, RECT{1,1,459,233}, 14, RGB(45,226,255), kPink, 255,255,false,2);
            SelectObject(dc, g_font.bold);
            PlainText(dc, T(L"VIEngine   /   SERVER PASSWORD",L"VIEngine   /   MOT DE PASSE"), RECT{24,18,436,48},
                DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(80,230,255));
            SelectObject(dc,g_font.row);
            if (ask) PlainText(dc,ask->server,RECT{24,51,436,86},DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,kWhite);
            FillBox(dc, RECT{24,98,436,148}, 10, RGB(26,23,44),255);
            BoxShape(dc, RECT{24,98,436,148},10,RGB(45,226,255),kPink,210,210,false,1);
            EndPaint(hwnd,&ps);
            return 0;
        }
        case WM_DRAWITEM:
        {
            const auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (!item || item->CtlType != ODT_BUTTON) break;
            wchar_t label[64]{};
            GetWindowTextW(item->hwndItem,label,64);
            FillBox(item->hDC,item->rcItem,0,RGB(15,12,30),255);
            Button(item->hDC,item->rcItem,label,g_font.bold,item->CtlID == IDOK,
                item->itemState & ODS_FOCUS ? 1.f : 0.f,item->itemState & ODS_SELECTED ? 1.f : 0.f);
            return TRUE;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
            {
                if (LOWORD(wp) == IDOK && ask)
                {
                    wchar_t text[128]{};
                    GetDlgItemTextW(hwnd, 100, text, 128);
                    if (!text[0] || wcspbrk(text,L"\t\r\n")) { MessageBeep(MB_ICONWARNING); return 0; }
                    ask->answer = text;
                    SecureZeroMemory(text, sizeof(text));
                    ask->ok = true;
                }
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    // Asks the password of `server` (modal over `owner`); empty when cancelled.
    std::wstring AskPassword(HWND owner, const std::wstring& server)
    {
        if (g_passwordPrompt) return {};
        struct PromptScope { ~PromptScope() { g_passwordPrompt = false; } } scope;
        g_passwordPrompt = true;
        static bool registered = false;
        if (!registered)
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = PasswordProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
            wc.lpszClassName = L"VIMP password";
            RegisterClassW(&wc);
            registered = true;
        }
        PasswordAsk ask;
        ask.server = server;
        RECT o{};
        GetWindowRect(owner, &o);
        const int w = 460, h = 234;
        HWND hwnd = CreateWindowExW(WS_EX_CONTROLPARENT, L"VIMP password", L"VIEngine", WS_POPUP | WS_CLIPCHILDREN,
                                    (o.left + o.right - w) / 2, (o.top + o.bottom - h) / 2, w, h, owner, nullptr, GetModuleHandleW(nullptr), &ask);
        if (!hwnd)
            return {};
        EnableWindow(owner, FALSE);
        ShowWindow(hwnd, SW_SHOW);
        SetFocus(GetDlgItem(hwnd, 100));
        MSG m;
        while (IsWindow(hwnd) && GetMessageW(&m, nullptr, 0, 0) > 0)
        {
            if (m.message == WM_KEYDOWN && (m.wParam == VK_ESCAPE || m.wParam == VK_RETURN))
            {
                const int id = m.wParam == VK_ESCAPE || GetFocus() == GetDlgItem(hwnd, IDCANCEL) ? IDCANCEL : IDOK;
                SendMessageW(hwnd, WM_COMMAND, id, 0);
                continue;
            }
            if (!IsDialogMessageW(hwnd, &m))
            {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
        return ask.ok ? ask.answer : std::wstring();
    }

    // Connects to host[:port] and reads lines until the server closes (then "CLOSED").
    void NetConnect(const std::wstring& address)
    {
        auto* job = new std::wstring(address);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            std::wstring address = *static_cast<std::wstring*>(p);
            delete static_cast<std::wstring*>(p);
            // password@host:port: a server with a password.
            std::wstring password;
            if (const auto at = address.rfind(L'@'); at != std::wstring::npos)
            {
                password = address.substr(0, at);
                address = address.substr(at + 1);
            }
            std::wstring host = address, port = std::to_wstring(kDefaultPort);
            if (const auto colon = address.rfind(L':'); colon != std::wstring::npos)
            {
                host = address.substr(0, colon);
                port = address.substr(colon + 1);
            }
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(Narrow(host).c_str(), Narrow(port).c_str(), &hints, &res) != 0 || !res)
            {
                PostLine("FAILED");
                return 0;
            }
            SOCKET s = INVALID_SOCKET;
            for (addrinfo* a = res; a && s == INVALID_SOCKET; a = a->ai_next)
            {
                s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
                if (s != INVALID_SOCKET && connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) != 0)
                {
                    closesocket(s);
                    s = INVALID_SOCKET;
                }
            }
            freeaddrinfo(res);
            if (s == INVALID_SOCKET)
            {
                PostLine("FAILED");
                return 0;
            }
            // Security review, finding 1: the key exchange first (vimp_secure.h). The server must show the key the
            // signed master list gives for it, or else the one it showed the first time; nothing (the password,
            // the Discord sign-in, the session) is sent before that.
            // A server on this PC (127.x, localhost: the one VIMP hosts, or a test build) is not pinned: nothing
            // is on the path, and a rebuilt test server makes a new key.
            const std::string where = Narrow(host) + ":" + Narrow(port);
            const bool loopback = host == L"localhost" || host.rfind(L"127.", 0) == 0 || host == L"::1" || host == L"[::1]";
            std::string expect = loopback ? std::string() : ListKey(where);
            if (expect.empty() && !loopback)
                expect = KnownKey(where);
            std::string serverKey, wire, error;
            if (!vimp_sec::ClientHandshake(s, g_netSec, expect, serverKey, wire, error))
            {
                closesocket(s);
                g_netSec.Reset();
                const std::wstring why =
                    error == "changed"
                        ? T(L"This server's identity key changed: it may be someone pretending to be it, so VIEngine did not join. If its owner says the server was reinstalled, remove its line from ",
                            L"La clé d'identité de ce serveur a changé : ce peut être quelqu'un qui se fait passer pour lui, VIEngine ne l'a donc pas rejoint. Si son propriétaire dit l'avoir réinstallé, retirez sa ligne de ") +
                              KnownServersFile().wstring() + L" (" + Widen(where) + L")."
                    : error == "nokey"
                        ? std::wstring(T(L"This server does not encrypt its connections (an older VIEngine server): it cannot be joined.",
                                         L"Ce serveur ne chiffre pas ses connexions (un ancien serveur VIEngine) : impossible de le rejoindre."))
                        : std::wstring(T(L"The server's answer to the encrypted connection is not valid.", L"La réponse du serveur à la connexion chiffrée n'est pas valide."));
                PostLine("FAILED\t" + Narrow(why));
                return 0;
            }
            if (!loopback && !vimp_sec::Same(serverKey, KnownKey(where)))
                PinKey(where, serverKey);
            g_mpServerKeyW = Widen(serverKey);
            g_net = s;
            PostLine("SERVERADDR\t" + Narrow(host) + ":" + Narrow(port));
            NetSend(L"HELLO\t1\t" + g_playerName + L"\t" + password + L"\t" + VI_VERSION_WSTR + L"-" + VI_SYNC_REV_W + (g_pcLogin.load() ? L"\tpc" : L"\tdiscord"));   // the server chooses the required credentials
            std::string buffer;
            std::vector<char> chunk(64 * 1024);   // big lines too: a server's loading screen files (ASSETDATA)
            bool frames = g_netSec.Open(wire, buffer);
            for (int n; frames && (n = recv(s, chunk.data(), static_cast<int>(chunk.size()), 0)) > 0;)
            {
                const std::size_t from = buffer.size();
                wire.append(chunk.data(), n);
                if (!g_netSec.Open(wire, buffer))
                    break;   // a frame changed, replayed or too big: the connection ends
                if (buffer.size() > (4u << 20))
                    break;   // 4 MB without a line end: not a server we keep (security review, finding 12)
                for (auto nl = buffer.find('\n', from); nl != std::string::npos; nl = buffer.find('\n'))
                {
                    std::string line = buffer.substr(0, nl);
                    buffer.erase(0, nl + 1);
                    if (!line.empty() && line.back() == '\r')
                        line.pop_back();
                    PostServerLine(line);
                }
            }
            if (g_net == s)
                g_net = INVALID_SOCKET;
            closesocket(s);
            g_netSec.Reset();
            PostLine("CLOSED");
            return 0;
        }, job, 0, nullptr);
    }

    void NetLeave()
    {
        if (g_net != INVALID_SOCKET)
        {
            NetSend(L"BYE");
            shutdown(g_net, SD_BOTH);
        }
        if (g_serverProc)
        {
            TerminateProcess(g_serverProc, 0);   // the server this VIMP started (by its handle)
            CloseHandle(g_serverProc);
            g_serverProc = nullptr;
        }
    }

    // --- A server's loading screen (LOADING, then ASSET for the files VIMP lacks) --------------
    // Joining goes straight into the game (no lobby): once the server's session and its loading
    // screen's files are here, the game starts by itself.
    std::string g_assetBuf[2];        // image, music: being received (ASSETDATA)
    bool g_assetWait[2] = {};
    std::size_t g_assetSize[2] = {};   // their sizes (LOADING), for the download's share
    bool g_autoPlay = false;          // set at WELCOME: start the game once ready

    std::string FromBase64(const std::wstring& text)
    {
        static int value[256];
        static bool made = false;
        if (!made)
        {
            for (int& v : value)
                v = -1;
            const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            for (int i = 0; i < 64; ++i)
                value[static_cast<unsigned char>(abc[i])] = i;
            made = true;
        }
        std::string out;
        out.reserve(text.size() * 3 / 4);
        unsigned acc = 0;
        int bits = 0;
        for (const wchar_t ch : text)
        {
            if (ch > 255 || value[ch] < 0)
                continue;
            acc = acc << 6 | static_cast<unsigned>(value[ch]);
            bits += 6;
            if (bits >= 8)
            {
                bits -= 8;
                out += static_cast<char>(acc >> bits & 0xFF);
            }
        }
        return out;
    }

    // The server's picture as a .bmp beside it (VIEngine's loading screen reads .bmp), and in memory
    // for VIMP's own cover.
    // A server's banner in the server browser: its loading picture, kept by address once it was joined
    // (Content\cache\VIMP\banners\<hash of the address>.img); none yet: VIMP's own (RCDATA 25).
    fs::path BannerFile(const std::wstring& address)
    {
        unsigned long long h = 1469598103934665603ull;
        for (const wchar_t ch : address)
            h = (h ^ static_cast<unsigned>(std::towlower(ch))) * 1099511628211ull;
        wchar_t hex[17];
        swprintf(hex, 17, L"%016llx", h);
        return g_content / L"cache" / L"VIMP" / L"banners" / (std::wstring(hex) + L".img");
    }
    std::map<std::wstring, Image> g_banners;   // by address (an empty image: none on this PC)
    // The server's own banner (server.cfg banner_url, in its INFO): downloaded once per start, only for a server
    // whose card is shown, and kept in place of its loading picture. https on a public host only, as for the list.
    constexpr UINT kBannerDone = WM_APP + 9;
    struct BannerJob { std::wstring address; std::string url; Image image; };
    std::map<std::wstring, std::string> g_bannerUrl;   // by address: the banner asked for
    void FetchBanner(const std::wstring& address, const std::string& url)
    {
        if (url.rfind("https://", 0) != 0 || !IsPublicAddress(Widen(url.substr(8, url.find_first_of("/?#", 8) - 8))))
            return;
        if (const auto it = g_bannerUrl.find(address); it != g_bannerUrl.end() && it->second == url)
            return;
        g_bannerUrl[address] = url;
        auto* job = new BannerJob{ address, url, {} };
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            auto* job = static_cast<BannerJob*>(p);
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const HttpReply r = HttpCall(L"GET", job->url);
            if (r.status == 200)
                job->image = DecodeImageBytes(r.body.data(), r.body.size(), 1280);
            if (job->image)
            {
                std::error_code ec;
                fs::create_directories(BannerFile(job->address).parent_path(), ec);
                std::ofstream(BannerFile(job->address), std::ios::binary | std::ios::trunc).write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
            }
            CoUninitialize();
            if (!PostMessageW(g_main, kBannerDone, 0, reinterpret_cast<LPARAM>(job)))
                delete job;
            return 0;
        }, job, 0, nullptr);
    }

    const Image& ServerBanner(const std::wstring& address, const std::string& url)
    {
        if (!url.empty())
            FetchBanner(address, url);
        auto it = g_banners.find(address);
        if (it == g_banners.end())
        {
            std::ifstream in(BannerFile(address), std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            it = g_banners.emplace(address, bytes.empty() ? Image{} : DecodeImageBytes(bytes.data(), bytes.size(), 960)).first;
        }
        return it->second ? it->second : g_mpBanner;
    }

    void UseServerPicture(const std::string& bytes)
    {
        g_serverCover = DecodeImageBytes(bytes.data(), bytes.size(), 1920);
        if (!g_serverCover)
            return;
        if (!g_mpServer.empty() && !g_bannerUrl.count(g_mpServer))
        {
            // Kept as this server's banner (one without a banner of its own) for the server browser.
            std::error_code ec;
            fs::create_directories(BannerFile(g_mpServer).parent_path(), ec);
            std::ofstream(BannerFile(g_mpServer), std::ios::binary | std::ios::trunc).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            g_banners.erase(g_mpServer);
        }
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = g_serverCover.w;
        bi.bmiHeader.biHeight = g_serverCover.h;   // bottom-up, as a .bmp file keeps it
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 24;
        bi.bmiHeader.biCompression = BI_RGB;
        const int stride = (g_serverCover.w * 3 + 3) & ~3;
        std::vector<BYTE> pixels(static_cast<std::size_t>(stride) * g_serverCover.h);
        HDC dc = GetDC(nullptr);
        const int rows = GetDIBits(dc, g_serverCover.bmp, 0, g_serverCover.h, pixels.data(), &bi, DIB_RGB_COLORS);
        ReleaseDC(nullptr, dc);
        if (rows != g_serverCover.h)
            return;
        BITMAPFILEHEADER fh{};
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        fh.bfSize = fh.bfOffBits + static_cast<DWORD>(pixels.size());
        bi.bmiHeader.biSizeImage = static_cast<DWORD>(pixels.size());
        std::ofstream out(ServerFile(g_srvLoading.image, L".bmp"), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
        out.write(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof(BITMAPINFOHEADER));
        out.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    }

    void ShowDownload();
    // --- The cache of a server's files, unreadable outside VIMP --------------------------------------
    // The resources' files a server sends (manifest "files") and their index are kept encrypted: ChaCha20
    // with a key of this PC's Windows user (32 random bytes in Content\cache\VIMP\files.key, protected by
    // Windows, DPAPI), a random nonce at the head of each file, and names hashed with the key. Opened in
    // Explorer or copied to another PC they are noise (user's demand 2026-12-18: a server's files must never
    // be opened from a client). The client has to read them, so this stops the curious, not someone who
    // takes the program apart. A file: 12 bytes of nonce, then the bytes. VIEngine's LoadResourceFile, when
    // it reads them, decrypts the same way (VI_MP_FILES).
#pragma comment(lib, "crypt32.lib")
    // ChaCha20 (RFC 8439, section 2.4): a counter from 1, 12 bytes of nonce. The same call encrypts and decrypts.
    namespace cachecrypt
    {
        inline std::uint32_t Rotl(std::uint32_t v, int c) { return (v << c) | (v >> (32 - c)); }
        inline std::uint32_t Le32(const unsigned char* p)
        {
            return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) |
                   (static_cast<std::uint32_t>(p[3]) << 24);
        }
        inline void Xor(const unsigned char key[32], const unsigned char nonce[12], unsigned char* data, std::size_t size)
        {
            std::uint32_t in[16] = { 0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u };
            for (int k = 0; k < 8; ++k)
                in[4 + k] = Le32(key + 4 * k);
            in[12] = 1;
            for (int k = 0; k < 3; ++k)
                in[13 + k] = Le32(nonce + 4 * k);
            for (std::size_t at = 0; at < size; at += 64, ++in[12])
            {
                std::uint32_t x[16];
                for (int k = 0; k < 16; ++k)
                    x[k] = in[k];
                auto quarter = [&x](int a, int b, int c, int d) {
                    x[a] += x[b]; x[d] = Rotl(x[d] ^ x[a], 16);
                    x[c] += x[d]; x[b] = Rotl(x[b] ^ x[c], 12);
                    x[a] += x[b]; x[d] = Rotl(x[d] ^ x[a], 8);
                    x[c] += x[d]; x[b] = Rotl(x[b] ^ x[c], 7);
                };
                for (int round = 0; round < 10; ++round)
                {
                    quarter(0, 4, 8, 12); quarter(1, 5, 9, 13); quarter(2, 6, 10, 14); quarter(3, 7, 11, 15);
                    quarter(0, 5, 10, 15); quarter(1, 6, 11, 12); quarter(2, 7, 8, 13); quarter(3, 4, 9, 14);
                }
                for (std::size_t k = 0; k < 64 && at + k < size; ++k)
                {
                    const std::uint32_t word = x[k / 4] + in[k / 4];
                    data[at + k] ^= static_cast<unsigned char>(word >> (8 * (k % 4)));
                }
            }
        }
    }

    std::string g_cacheKey;   // 32 bytes once read or made

    bool CacheRandom(unsigned char* out, DWORD size)
    {
        HCRYPTPROV prov = 0;
        if (!CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT))
            return false;
        const bool ok = CryptGenRandom(prov, size, out) != 0;
        CryptReleaseContext(prov, 0);
        return ok;
    }

    // The key, read from files.key (only this Windows user can unprotect it), or made once.
    bool CacheKey()
    {
        if (g_cacheKey.size() == 32)
            return true;
        const fs::path at = g_content / L"cache" / L"VIMP" / L"files.key";
        std::string sealed;
        {
            std::ifstream in(at, std::ios::binary);
            sealed.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }
        if (!sealed.empty())
        {
            DATA_BLOB in{ static_cast<DWORD>(sealed.size()), reinterpret_cast<BYTE*>(sealed.data()) }, out{};
            if (CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
            {
                if (out.cbData == 32)
                    g_cacheKey.assign(reinterpret_cast<const char*>(out.pbData), 32);
                SecureZeroMemory(out.pbData, out.cbData);
                LocalFree(out.pbData);
            }
            if (g_cacheKey.size() == 32)
                return true;
            // Not this user's, or damaged: a new key, and the files made with the old one are of no use.
            std::error_code ec;
            fs::remove_all(FilesDir(), ec);
        }
        unsigned char raw[32];
        if (!CacheRandom(raw, sizeof(raw)))
            return false;
        DATA_BLOB in{ static_cast<DWORD>(sizeof(raw)), raw }, out{};
        if (!CryptProtectData(&in, L"VIMP cache", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        {
            SecureZeroMemory(raw, sizeof(raw));
            return false;
        }
        std::error_code ec;
        fs::create_directories(at.parent_path(), ec);
        std::ofstream(at, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(out.pbData), static_cast<std::streamsize>(out.cbData));
        LocalFree(out.pbData);
        g_cacheKey.assign(reinterpret_cast<const char*>(raw), sizeof(raw));
        SecureZeroMemory(raw, sizeof(raw));
        return true;
    }

    // A cached file's name: "resource/file" hashed with the key (nothing of it shows on disk).
    fs::path CachePath(const std::wstring& name)
    {
        unsigned long long h = 1469598103934665603ull;
        for (const unsigned char ch : g_cacheKey + "\n" + Narrow(name))
            h = (h ^ ch) * 1099511628211ull;
        wchar_t hex[24];
        swprintf(hex, 24, L"%016llx.bin", h);
        return FilesDir() / hex;
    }

    bool CacheWrite(const fs::path& at, const std::string& plain)
    {
        if (!CacheKey())
            return false;
        std::string out(12 + plain.size(), '\0');
        if (!CacheRandom(reinterpret_cast<unsigned char*>(out.data()), 12))
            return false;
        std::memcpy(out.data() + 12, plain.data(), plain.size());
        cachecrypt::Xor(reinterpret_cast<const unsigned char*>(g_cacheKey.data()), reinterpret_cast<const unsigned char*>(out.data()),
                        reinterpret_cast<unsigned char*>(out.data()) + 12, plain.size());
        std::error_code ec;
        fs::create_directories(at.parent_path(), ec);
        std::ofstream file(at, std::ios::binary | std::ios::trunc);
        file.write(out.data(), static_cast<std::streamsize>(out.size()));
        return static_cast<bool>(file);
    }

    bool CacheRead(const fs::path& at, std::string& plain)
    {
        plain.clear();
        if (!CacheKey())
            return false;
        std::ifstream in(at, std::ios::binary);
        std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (raw.size() < 12)
            return false;
        plain.assign(raw, 12, std::string::npos);
        cachecrypt::Xor(reinterpret_cast<const unsigned char*>(g_cacheKey.data()), reinterpret_cast<const unsigned char*>(raw.data()),
                        reinterpret_cast<unsigned char*>(plain.data()), plain.size());
        return true;
    }

    // --- The resources' files (manifest "files") ------------------------------------------
    // After LOADING the server lists them (FILES, FILE..., FILESEND); the ones not on this PC yet (or
    // changed) are asked for, a few at a time (FGET), and kept encrypted in Content\cache\VIMP\<server>\files\
    // (CachePath, above), with index.bin (resource, file, hash; encrypted too). The game starts once they are
    // all here, and its scripts read them there (LoadResourceFile).
    struct ResFile { std::wstring resource, file; std::size_t size = 0; std::string hash; };
    std::vector<ResFile> g_fileList;            // announced by the server (FILE)
    std::deque<ResFile> g_fileQueue;            // still to ask for
    std::deque<ResFile> g_fileAsked;            // asked (FGET), in the order they come back
    std::map<std::wstring, std::string> g_fileIndex;   // "resource/file" -> hash, as on disk
    bool g_fileListing = false;                 // between FILES and FILESEND
    bool g_fileIndexDirty = false;
    std::string g_fileBuf;                      // the file arriving (FDATA)
    std::size_t g_fileTotal = 0, g_fileDone = 0;   // bytes to download, bytes already here
    ULONGLONG g_fileIndexSaved = 0;

    bool FilesBusy() { return g_fileListing || !g_fileQueue.empty() || !g_fileAsked.empty(); }

    void DownloadBytes(std::size_t& got, std::size_t& total)
    {
        for (int k = 0; k < 2; ++k)
            if (g_assetWait[k] || !g_assetBuf[k].empty())
            {
                got += g_assetBuf[k].size();
                total += std::max(g_assetSize[k], g_assetBuf[k].size());
            }
        if (g_fileTotal)
        {
            got += g_fileDone + g_fileBuf.size();
            total += std::max(g_fileTotal, g_fileDone + g_fileBuf.size());
        }
    }

    // A file name from the server, safe to keep under FilesDir(): relative, no "..", no drive, no odd characters.
    bool SafeFileName(const std::wstring& name)
    {
        if (name.empty() || name.size() > 200 || name.front() == L'/' || name.front() == L'\\')
            return false;
        if (name.find(L"..") != std::wstring::npos || name.find(L':') != std::wstring::npos)
            return false;
        for (const wchar_t ch : name)
            if (ch < 32 || ch == L'<' || ch == L'>' || ch == L'"' || ch == L'|' || ch == L'?' || ch == L'*')
                return false;
        return true;
    }

    void SaveFileIndex()
    {
        if (!g_fileIndexDirty)
            return;
        g_fileIndexDirty = false;
        g_fileIndexSaved = GetTickCount64();
        std::string text;
        for (const auto& [key, hash] : g_fileIndex)
            text += Narrow(key) + '\t' + hash + '\n';
        CacheWrite(FilesDir() / L"index.bin", text);
    }

    void LoadFileIndex()
    {
        g_fileIndex.clear();
        std::error_code ec;
        // Kept in the clear before 2026-12-18: all of it goes, and is downloaded again encrypted.
        if (fs::exists(FilesDir() / L"index.txt", ec))
            fs::remove_all(FilesDir(), ec);
        std::string text;
        CacheRead(FilesDir() / L"index.bin", text);
        for (std::size_t at = 0, end; at < text.size(); at = end + 1)
        {
            end = text.find('\n', at);
            if (end == std::string::npos)
                end = text.size();
            const std::string line = text.substr(at, end - at);
            const auto tab = line.rfind('\t');
            if (tab != std::string::npos)
                g_fileIndex[Widen(line.substr(0, tab))] = line.substr(tab + 1);
        }
    }

    void AskFiles()
    {
        while (g_fileAsked.size() < 6 && !g_fileQueue.empty())
        {
            const ResFile f = g_fileQueue.front();
            g_fileQueue.pop_front();
            NetSend(L"FGET\t" + f.resource + L"\t" + f.file);
            g_fileAsked.push_back(f);
        }
    }

    // FILES / FILE / FILESEND / FDATA / FEND.
    void OnServerFiles(const std::wstring& cmd, const std::vector<std::wstring>& f)
    {
        if (cmd == L"FILES")
        {
            g_fileList.clear();
            g_fileQueue.clear();
            g_fileAsked.clear();
            g_fileBuf.clear();
            g_fileTotal = g_fileDone = 0;
            g_fileListing = true;
            LoadFileIndex();
            return;
        }
        if (cmd == L"FILE" && g_fileListing && f.size() >= 5)
        {
            ResFile r{ f[1], f[2], static_cast<std::size_t>(_wtoi64(f[3].c_str())), Narrow(f[4]) };
            if (!SafeFileName(r.resource) || r.resource.find_first_of(L"/\\") != std::wstring::npos || !SafeFileName(r.file) ||
                r.hash.size() != 16 || r.size > (512u << 20) || g_fileList.size() >= 100000)
                return;
            g_fileList.push_back(r);
            std::error_code ec;
            const fs::path at = CachePath(r.resource + L"/" + r.file);
            const auto it = g_fileIndex.find(r.resource + L"/" + r.file);
            if (it != g_fileIndex.end() && it->second == r.hash && fs::exists(at, ec) && fs::file_size(at, ec) == r.size + 12)
                return;   // already on this PC
            g_fileQueue.push_back(r);
            g_fileTotal += r.size;
            return;
        }
        if (cmd == L"FILESEND")
        {
            g_fileListing = false;
            if (!g_fileQueue.empty())
            {
                if (g_downloadShare < 0.0f)
                    g_downloadShare = 0.0f;
                LayerLog(L"server files: " + std::to_wstring(g_fileQueue.size()) + L" of " + std::to_wstring(g_fileList.size()) +
                         L" to download (" + std::to_wstring(g_fileTotal / 1048576) + L" MB)");
                AskFiles();
                ShowDownload();
            }
            return;
        }
        if (g_fileAsked.empty())
            return;
        if (cmd == L"FDATA" && f.size() >= 2)
        {
            if (g_fileBuf.size() < (512u << 20))
                g_fileBuf += FromBase64(f[1]);
            ShowDownload();
            return;
        }
        if (cmd != L"FEND")
            return;
        const ResFile r = g_fileAsked.front();
        g_fileAsked.pop_front();
        unsigned long long h = 1469598103934665603ull;
        for (const unsigned char ch : g_fileBuf)
            h = (h ^ ch) * 1099511628211ull;
        char hex[17];
        snprintf(hex, sizeof(hex), "%016llx", h);
        if (hex == r.hash && g_fileBuf.size() == r.size)
        {
            if (CacheWrite(CachePath(r.resource + L"/" + r.file), g_fileBuf))
            {
                g_fileIndex[r.resource + L"/" + r.file] = r.hash;
                g_fileIndexDirty = true;
            }
            else
                LayerLog(L"server files: " + r.resource + L"/" + r.file + L" could not be kept (cache key)");
        }
        else
            LayerLog(L"server files: " + r.resource + L"/" + r.file + L" arrived damaged or missing, skipped");
        g_fileDone += r.size;
        g_fileBuf.clear();
        if (GetTickCount64() - g_fileIndexSaved > 2000)
            SaveFileIndex();
        AskFiles();
        if (!FilesBusy())
        {
            SaveFileIndex();
            g_fileTotal = g_fileDone = 0;
            g_fileBuf.shrink_to_fit();
        }
        ShowDownload();
        if (!g_assetWait[0] && !g_assetWait[1] && !FilesBusy())
            g_status = T(L"Server's files downloaded.", L"Fichiers du serveur téléchargés.");
    }

    // LOADING <picture hash> <music hash> <line> <Discord>.
    void OnServerLoading(const std::vector<std::wstring>& f)
    {
        g_srvLoading = {};
        g_srvLoading.known = true;
        g_srvLoading.image = f.size() >= 2 ? Narrow(f[1]) : std::string();
        g_srvLoading.music = f.size() >= 3 ? Narrow(f[2]) : std::string();
        g_srvLoading.text = f.size() >= 4 ? f[3] : std::wstring();
        g_srvLoading.discord = f.size() >= 5 ? f[4] : std::wstring();
        for (int k = 0; k < 2; ++k)
            g_assetSize[k] = f.size() >= static_cast<std::size_t>(6 + k) ? static_cast<std::size_t>(_wtoi64(f[5 + k].c_str())) : 0;
        for (std::string* h : { &g_srvLoading.image, &g_srvLoading.music })
            if (h->find_first_not_of("0123456789abcdef") != std::string::npos || h->size() > 32)
                h->clear();   // only a hash names a file here
        g_serverCover = {};
        g_fileListing = true;   // the server's file list (FILES) comes right after: the game waits for it
        std::error_code ec;
        fs::create_directories(ServerCacheDir(), ec);
        g_assetWait[0] = !g_srvLoading.image.empty() && !fs::exists(ServerFile(g_srvLoading.image, L".img"), ec);
        g_assetWait[1] = !g_srvLoading.music.empty() && !fs::exists(ServerFile(g_srvLoading.music, L".mp3"), ec);
        if (!g_srvLoading.image.empty() && !g_assetWait[0])
        {
            std::ifstream in(ServerFile(g_srvLoading.image, L".img"), std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            UseServerPicture(bytes);
        }
        for (int k = 0; k < 2; ++k)
            if (g_assetWait[k])
            {
                g_assetBuf[k].clear();
                NetSend(k == 0 ? L"ASSET\timage" : L"ASSET\tmusic");
            }
        if (g_assetWait[0] || g_assetWait[1])
        {
            g_downloadShare = 0.0f;
            g_status = T(L"Downloading the server's files...", L"Téléchargement des fichiers du serveur...");
        }
    }

    // The download's share and its line ("Downloading the server's files: 42 % (3.1 / 7.4 MB)").
    void ShowDownload()
    {
        std::size_t got = 0, total = 0;
        DownloadBytes(got, total);
        if (!total || (!g_assetWait[0] && !g_assetWait[1] && !FilesBusy()))
        {
            g_downloadShare = -1.0f;
            return;
        }
        g_downloadShare = std::min(1.0f, static_cast<float>(got) / static_cast<float>(total));
        wchar_t line[160];
        swprintf(line, 160, T(L"Downloading the server's files: %d %% (%.1f / %.1f MB)", L"Téléchargement des fichiers du serveur : %d %% (%.1f / %.1f Mo)"),
                 static_cast<int>(g_downloadShare * 100.0f), got / 1048576.0, total / 1048576.0);
        g_status = line;
    }

    // ASSETDATA / ASSETEND: a file of the loading screen arriving.
    void OnServerAsset(const std::vector<std::wstring>& f, bool end)
    {
        if (f.size() < 3)
            return;
        const int k = f[1] == L"image" ? 0 : f[1] == L"music" ? 1 : -1;
        if (k < 0 || !g_assetWait[k])
            return;
        if (!end)
        {
            if (g_assetBuf[k].size() < (40u << 20))
                g_assetBuf[k] += FromBase64(f[2]);
            ShowDownload();
            return;
        }
        g_assetWait[k] = false;
        const std::string& hash = k == 0 ? g_srvLoading.image : g_srvLoading.music;
        // The bytes must match the hash announced in LOADING (the server's own FNV-1a 64), not only
        // the name it sends at the end (security review, finding 12).
        const auto fnv = [](const std::string& data) {
            unsigned long long h = 1469598103934665603ull;
            for (const unsigned char ch : data)
                h = (h ^ ch) * 1099511628211ull;
            char out[17];
            snprintf(out, sizeof(out), "%016llx", h);
            return std::string(out);
        };
        if (Narrow(f[2]) == hash && !g_assetBuf[k].empty() && fnv(g_assetBuf[k]) == hash)
        {
            std::ofstream(ServerFile(hash, k == 0 ? L".img" : L".mp3"), std::ios::binary | std::ios::trunc)
                .write(g_assetBuf[k].data(), static_cast<std::streamsize>(g_assetBuf[k].size()));
            if (k == 0)
                UseServerPicture(g_assetBuf[k]);
        }
        g_assetBuf[k].clear();
        g_assetBuf[k].shrink_to_fit();
        ShowDownload();
        if (!g_assetWait[0] && !g_assetWait[1] && !FilesBusy())
            g_status = T(L"Server's files downloaded.", L"Fichiers du serveur téléchargés.");
    }

    // Cancel on the download card: the files stop, the server is left.
    RECT g_downloadCancel{};
    void CancelDownload()
    {
        for (int k = 0; k < 2; ++k)
        {
            g_assetWait[k] = false;
            g_assetBuf[k].clear();
            g_assetBuf[k].shrink_to_fit();
        }
        SaveFileIndex();
        g_fileListing = false;
        g_fileQueue.clear();
        g_fileAsked.clear();
        g_fileBuf.clear();
        g_fileBuf.shrink_to_fit();
        g_fileTotal = g_fileDone = 0;
        g_downloadShare = -1.0f;
        g_downloadCancel = {};
        NetLeave();
        g_status = T(L"Download cancelled: you left the server.", L"Téléchargement annulé : vous avez quitté le serveur.");
    }

    // The download's card at the top right, under the status badge (the launcher stays usable): what
    // arrives, its bar, the megabytes and Cancel.
    void PaintDownload(HDC dc)
    {
        g_downloadCancel = {};
        if (g_downloadShare < 0.0f)
            return;
        std::size_t got = 0, total = 0;
        DownloadBytes(got, total);
        const RECT card{ g_side.right - 440, 60, g_side.right, 126 };
        FillBox(dc, card, 6, RGB(26, 10, 34), 235);
        BoxOutline(dc, card, 6, kWhite, 40, 1);
        std::wstring cancel = T(L"Cancel", L"Annuler");
        const int cw = PillWidth(dc, cancel);
        g_downloadCancel = RECT{ card.right - 14 - cw, card.top + 19, card.right - 14, card.top + 47 };
        Pill(dc, g_downloadCancel, cancel, false, PtInRect(&g_downloadCancel, g_mouse) != 0);
        const int right = g_downloadCancel.left - 14;
        std::wstring title = T(L"Downloading the server's files", L"Téléchargement des fichiers du serveur");
        CharUpperBuffW(title.data(), static_cast<DWORD>(title.size()));
        SelectObject(dc, g_font.head);
        PlainText(dc, title, RECT{ card.left + 14, card.top + 8, right - 50, card.top + 30 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        PlainText(dc, std::to_wstring(static_cast<int>(g_downloadShare * 100.0f)) + L" %", RECT{ right - 50, card.top + 8, right, card.top + 30 },
                  DT_RIGHT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        const RECT bar{ card.left + 14, card.top + 36, right, card.top + 42 };
        FillBox(dc, bar, 3, kWhite, 40);
        const int fill = static_cast<int>((bar.right - bar.left) * g_downloadShare);
        if (fill > 6)
            BoxShape(dc, RECT{ bar.left, bar.top, bar.left + fill, bar.bottom }, 3, kPink, kPurple, 255, 255, true);
        wchar_t mb[64];
        swprintf(mb, 64, L"%.1f / %.1f MB", got / 1048576.0, total / 1048576.0);
        SelectObject(dc, g_font.tiny);
        PlainText(dc, mb, RECT{ card.left + 14, card.top + 46, right, card.bottom - 4 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);
    }

    void LobbyButton(HWND hwnd, int b);

    // Joined, session and loading screen here: the game starts (no lobby to wait in).
    void MaybeAutoPlay(HWND hwnd)
    {
        if (!g_autoPlay || g_mpSession.empty() || !g_srvLoading.known || g_assetWait[0] || g_assetWait[1] || FilesBusy())
            return;
        g_autoPlay = false;
        g_status = T(L"Joining ", L"Connexion à ") + g_lobbyName + L"...";
        LobbyButton(hwnd, 0);
    }

    // The six PCM tracks live in VIMP's module for the lifetime of the voices.
    RECT g_musicToggle{};
    ComPtr<IXAudio2> g_audio;
    IXAudio2MasteringVoice* g_masterVoice = nullptr;
    IXAudio2SourceVoice* g_trackVoice = nullptr;
    UINT64 g_trackSamples = 0;
    DWORD g_sampleRate = 0;
    bool g_menuMusicPlaying = false;
    void MenuMusicStop()
    {
        if (g_trackVoice) g_trackVoice->DestroyVoice();
        g_trackVoice = nullptr;
        if (g_masterVoice) g_masterVoice->DestroyVoice();
        g_masterVoice = nullptr;
        g_audio.Reset();
        g_menuMusicPlaying = false;
    }
    void MenuMusicVolume(float fade = 1.f)
    {
        // Squared, as the ear hears it: the bar is useful over its whole length (14 % is the former fixed 2 %).
        const float v = g_menuMusicVol / 100.f;
        if (g_trackVoice) g_trackVoice->SetVolume(fade * v * v);
    }
    bool PlayEmbedded(int track)
    {
        auto res = FindResourceW(nullptr,MAKEINTRESOURCEW(100+track),RT_RCDATA);
        if (!res) return false;
        const DWORD size = SizeofResource(nullptr,res);
        const auto* bytes = static_cast<const BYTE*>(LockResource(LoadResource(nullptr,res)));
        if (!bytes || size<44 || memcmp(bytes,"RIFF",4) || memcmp(bytes+8,"WAVE",4)) return false;
        WAVEFORMATEX fmt{};
        XAUDIO2_BUFFER buf{};
        for (size_t pos=12; pos+8<=size;)
        {
            DWORD n;
            memcpy(&n,bytes+pos+4,4);
            if (n>size-pos-8) return false;
            if (!memcmp(bytes+pos,"fmt ",4) && n>=16) memcpy(&fmt,bytes+pos+8,16);
            if (!memcmp(bytes+pos,"data",4)) { buf.AudioBytes=n; buf.pAudioData=bytes+pos+8; }
            pos+=8+n+(n&1);
        }
        if (!buf.AudioBytes || fmt.wFormatTag!=WAVE_FORMAT_PCM || !fmt.nBlockAlign || !fmt.nSamplesPerSec) return false;
        if (!g_audio && FAILED(XAudio2Create(g_audio.GetAddressOf()))) return false;
        if (!g_masterVoice && FAILED(g_audio->CreateMasteringVoice(&g_masterVoice))) return false;
        if (FAILED(g_audio->CreateSourceVoice(&g_trackVoice,&fmt))) return false;
        buf.Flags=XAUDIO2_END_OF_STREAM;
        g_trackSamples=buf.AudioBytes/fmt.nBlockAlign;
        g_sampleRate=fmt.nSamplesPerSec;
        MenuMusicVolume();
        if (FAILED(g_trackVoice->SubmitSourceBuffer(&buf)) || FAILED(g_trackVoice->Start()))
        {
            MenuMusicStop();
            return false;
        }
        g_menuMusicPlaying=true;
        return true;
    }
    void MenuMusicApply()
    {
        if (!IsMp() || !g_menuMusicOn || g_menuMusicVol<=0 || (!g_shaderMusic && FindGamePid())) { MenuMusicStop(); return; }
        if (g_trackVoice) { MenuMusicVolume(); return; }
        static std::mt19937 rng(static_cast<unsigned>(GetTickCount64()) ^ GetCurrentProcessId());
        static std::vector<int> tracks;
        static int previous=g_lastMenuTrack;
        static bool first=true;
        if (tracks.empty())
        {
            tracks={1,2,3,4,5,6};
            do { std::shuffle(tracks.begin(),tracks.end(),rng); } while (tracks.back()==previous);
        }
        while (!tracks.empty())
        {
            const int track=tracks.back();
            tracks.pop_back();
            if (!PlayEmbedded(track)) continue;
            previous=track;
            if (first) { first=false; g_lastMenuTrack=track; WritePrefs(); }
            return;
        }
        MenuMusicStop();
    }
    void MenuMusicTick()
    {
        if (!g_trackVoice) return;
        XAUDIO2_VOICE_STATE state{};
        g_trackVoice->GetState(&state);
        if (!state.BuffersQueued) { MenuMusicStop(); MenuMusicApply(); return; }
        const auto left=g_trackSamples-std::min(g_trackSamples,state.SamplesPlayed);
        if (left<3ULL*g_sampleRate) MenuMusicVolume(static_cast<float>(left)/(3.f*g_sampleRate));
    }

    // The speaker in the status badge (28 x 28; left: its left end, top: its top). A click opens its
    // small menu under it: next track, mute, and the volume's bar (2026-12-16).
    RECT g_musicMenu{}, g_musicNext{}, g_musicMute{}, g_musicBar{};
    bool g_musicOpen = false, g_musicDrag = false, g_musicTook = false;   // took: the press was ours, so is its release
    void PaintMusicControl(HDC dc, int left, int top)
    {
        const int h = 28;
        g_musicToggle = { left, top, left + h, top + h };
        if (g_musicOpen || PtInRect(&g_musicToggle, g_mouse))
            FillBox(dc, RECT{ g_musicToggle.left + 1, top + 1, g_musicToggle.right - 1, top + h - 1 }, 4, kWhite, 34);
        const bool on = g_menuMusicOn && g_menuMusicVol > 0;
        SelectObject(dc, g_font.icon);
        PlainText(dc, on ? L"\xE767" : L"\xE74F", g_musicToggle, DT_CENTER | DT_VCENTER | DT_SINGLELINE, on ? kSoftPink : kMuted);
    }

    // The open menu, drawn over the page (Render).
    void PaintMusicMenu(HDC dc)
    {
        if (!g_musicOpen)
            return;
        const int right = g_side.right, top = g_musicToggle.bottom + 10;
        g_musicMenu = { right - 250, top, right, top + 144 };
        g_musicNext = { g_musicMenu.left + 6, top + 6, right - 6, top + 46 };
        g_musicMute = { g_musicMenu.left + 6, top + 48, right - 6, top + 88 };
        g_musicBar = { g_musicMenu.left + 54, top + 98, right - 68, top + 134 };   // its whole height takes the click
        FillBox(dc, g_musicMenu, 8, RGB(26, 10, 34), 255);
        BoxOutline(dc, g_musicMenu, 8, kSoftPink, 130, 1);
        const auto row = [&](const RECT& r, const wchar_t* icon, const wchar_t* label)
        {
            const bool hot = PtInRect(&r, g_mouse) != 0;
            if (hot)
                FillBox(dc, r, 5, kWhite, 28);
            SelectObject(dc, g_font.icon);
            PlainText(dc, icon, RECT{ r.left + 8, r.top, r.left + 36, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, hot ? kSoftPink : kWhite);
            SelectObject(dc, g_font.normal);
            PlainText(dc, label, RECT{ r.left + 48, r.top, r.right - 8, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        };
        row(g_musicNext, L"\xE893", T(L"Next track", L"Piste suivante"));
        row(g_musicMute, g_menuMusicOn ? L"\xE74F" : L"\xE767", g_menuMusicOn ? T(L"Mute", L"Couper le son") : T(L"Unmute", L"Remettre le son"));
        BlendRect(dc, RECT{ g_musicMenu.left + 14, top + 92, right - 14, top + 93 }, kWhite, 34);
        SelectObject(dc, g_font.icon);
        PlainText(dc, L"\xE767", RECT{ g_musicMenu.left + 14, g_musicBar.top, g_musicMenu.left + 42, g_musicBar.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kMuted);
        const int cy = (g_musicBar.top + g_musicBar.bottom) / 2, x = g_musicBar.left + (g_musicBar.right - g_musicBar.left) * g_menuMusicVol / 100;
        FillBox(dc, RECT{ g_musicBar.left, cy - 2, g_musicBar.right, cy + 2 }, 2, kWhite, 50);
        if (x - g_musicBar.left >= 4)
            FillBox(dc, RECT{ g_musicBar.left, cy - 2, x, cy + 2 }, 2, g_menuMusicOn ? kSoftPink : kMuted, 255);
        FillBox(dc, RECT{ x - 7, cy - 7, x + 7, cy + 7 }, 7, g_menuMusicOn ? kWhite : kMuted, 255);
        SelectObject(dc, g_font.normal);
        PlainText(dc, std::to_wstring(g_menuMusicVol) + L" %", RECT{ g_musicBar.right + 8, g_musicBar.top, right - 12, g_musicBar.bottom }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, kWhite);
    }

    // The volume set (the bar, the wheel): heard at once, a muted music comes back.
    void MusicSetVolume(int volume)
    {
        g_menuMusicVol = std::clamp(volume, 0, 100);
        g_menuMusicOn = true;
        MenuMusicApply();
    }
    void MusicDragTo(int x)
    {
        MusicSetVolume((x - g_musicBar.left) * 100 / std::max(1, static_cast<int>(g_musicBar.right - g_musicBar.left)));
    }

    // A press of the mouse: true when the speaker or its menu took it. A press elsewhere closes the menu.
    bool MusicClick(POINT pt)
    {
        if (PtInRect(&g_musicToggle, pt))
            g_musicOpen = !g_musicOpen;
        else if (!g_musicOpen)
            return false;
        else if (PtInRect(&g_musicNext, pt))
        {
            g_menuMusicOn = true;
            if (g_menuMusicVol <= 0)
                g_menuMusicVol = kMenuMusicVol;
            MenuMusicStop();
            MenuMusicApply();   // the next one of the shuffled list
        }
        else if (PtInRect(&g_musicMute, pt))
        {
            g_menuMusicOn = !g_menuMusicOn;
            if (g_menuMusicOn && g_menuMusicVol <= 0)
                g_menuMusicVol = kMenuMusicVol;
            MenuMusicApply();
        }
        else if (pt.x >= g_musicBar.left - 8 && pt.x <= g_musicBar.right + 8 && pt.y >= g_musicBar.top && pt.y < g_musicBar.bottom)
        {
            g_musicDrag = true;
            MusicDragTo(pt.x);
        }
        else if (!PtInRect(&g_musicMenu, pt))
            g_musicOpen = false;
        WritePrefs();
        g_musicTook = true;
        return true;
    }

    // --- Discord: who uses VIMP (asked at start, "Initialisation") -------------------------
    // No secret anywhere: Discord's implicit grant (response_type=token) for VIMP's app gives the
    // access token straight to us (browser -> 127.0.0.1:53134). We read who it is (/users/@me),
    // keep it (encrypted for this Windows user, about 7 days) and give it to the servers we join
    // (DISCORD <token>), which ask Discord themselves. Lines posted to the window (OnNetLine):
    // DISCORDTOKEN <token>, DISCORDOK <id> <name> <avatar>, DISCORDBAD, DISCORDFAIL <why>.
    constexpr const char* kDiscordClientId = "1580396550281240709";
    std::string g_discordToken, g_discordId, g_discordAvatar;
    enum class InitState { Shaders, Preparing, Choose, Checking, Browser, Failed, Done };
    InitState g_initState = InitState::Checking;
    std::wstring g_initError;
    RECT g_initButtons[2]{};
    Anim g_initAnim[2];
    int g_initFocus = 0;

    fs::path DiscordFile() { return g_content / L"data" / L"vimp-discord.bin"; }

    void SaveDiscordToken(const std::string& token)
    {
        DATA_BLOB in{ static_cast<DWORD>(token.size()), reinterpret_cast<BYTE*>(const_cast<char*>(token.data())) }, out{};
        if (!CryptProtectData(&in, L"VIMP", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
            return;
        std::error_code ec;
        fs::create_directories(DiscordFile().parent_path(), ec);
        std::ofstream(DiscordFile(), std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(out.pbData), out.cbData);
        LocalFree(out.pbData);
    }

    std::string LoadDiscordToken()
    {
        std::ifstream f(DiscordFile(), std::ios::binary);
        const std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (data.empty())
            return {};
        DATA_BLOB in{ static_cast<DWORD>(data.size()), reinterpret_cast<BYTE*>(const_cast<char*>(data.data())) }, out{};
        if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
            return {};
        std::string token(reinterpret_cast<const char*>(out.pbData), out.cbData);
        LocalFree(out.pbData);
        return token;
    }

    void ForgetDiscordToken()
    {
        std::error_code ec;
        fs::remove(DiscordFile(), ec);
    }

    // Whose token it is (a thread; the answer as a line).
    void CheckDiscord(const std::string& token)
    {
        auto* job = new std::string(token);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            const std::string token = *static_cast<std::string*>(p);
            delete static_cast<std::string*>(p);
            const HttpReply r = HttpCall(L"GET", "https://discord.com/api/users/@me", {}, L"Authorization: Bearer " + Widen(token) + L"\r\n");
            const std::string id = JsonField(r.body, "id");
            if (r.status == 200 && !id.empty())
            {
                std::string name = JsonUnescape(JsonField(r.body, "global_name"));
                if (name.empty())
                    name = JsonUnescape(JsonField(r.body, "username"));
                std::replace(name.begin(), name.end(), '\t', ' ');
                PostLine("DISCORDOK\t" + id + "\t" + name + "\t" + JsonField(r.body, "avatar"));
            }
            else if (r.status == 401 || r.status == 403)
                PostLine("DISCORDBAD");
            else
                PostLine("DISCORDFAIL\tnet");
            return 0;
        }, job, 0, nullptr);
    }

    // A random state for each browser sign-in: /token only takes the answer that carries it (security
    // review, finding 11), so no other page or program can hand VIMP a token of its own.
    std::string g_discordState;
    std::string RandomHex(int bytes)
    {
        std::vector<BYTE> raw(static_cast<std::size_t>(bytes));
        HCRYPTPROV prov = 0;
        bool ok = false;
        if (CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT))
        {
            ok = CryptGenRandom(prov, static_cast<DWORD>(raw.size()), raw.data()) != 0;
            CryptReleaseContext(prov, 0);
        }
        if (!ok)
            return std::string();
        std::string out;
        static const char* hex = "0123456789abcdef";
        for (const BYTE b : raw)
        {
            out += hex[b >> 4];
            out += hex[b & 15];
        }
        return out;
    }

    std::wstring DiscordAuthUrl()
    {
        return L"https://discord.com/oauth2/authorize?client_id=" + Widen(kDiscordClientId) +
               L"&response_type=token&scope=identify&redirect_uri=http%3A%2F%2F127.0.0.1%3A53134%2Fcallback&state=" + Widen(g_discordState);
    }

    // Discord's page in the browser; the token comes back to 127.0.0.1:53134 (its fragment, which
    // a browser never sends, is handed over by a small page: /callback -> /token?access_token=...).
    void DiscordBrowserLogin()
    {
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(53134);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(listener, 4) != 0)
        {
            if (listener != INVALID_SOCKET)
                closesocket(listener);
            PostLine("DISCORDFAIL\tport");
            return;
        }
        g_discordState = RandomHex(16);
        if (g_discordState.empty())
        {
            closesocket(listener);
            PostLine("DISCORDFAIL\tnet");
            return;
        }
        const std::wstring url = DiscordAuthUrl();
        if (g_full)
            ShowWindow(g_main, SW_MINIMIZE);   // full screen: VIMP steps aside for the browser
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        static SOCKET s_listener;
        s_listener = listener;
        CreateThread(nullptr, 0, [](LPVOID) -> DWORD
        {
            const SOCKET l = s_listener;
            const auto until = GetTickCount64() + 300000;
            std::string token, error;
            auto answer = [](SOCKET c, const char* type, const std::string& page) {
                const std::string reply = std::string("HTTP/1.1 200 OK\r\nContent-Type: ") + type + "; charset=utf-8\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
                                          std::to_string(page.size()) + "\r\n\r\n" + page;
                send(c, reply.data(), static_cast<int>(reply.size()), 0);
            };
            auto param = [](const std::string& query, const std::string& key) {
                const std::string k = key + "=";
                for (std::size_t at = 0; at < query.size();)
                {
                    std::size_t end = query.find('&', at);
                    if (end == std::string::npos)
                        end = query.size();
                    if (query.compare(at, k.size(), k) == 0)
                        return query.substr(at + k.size(), end - at - k.size());
                    at = end + 1;
                }
                return std::string();
            };
            while (token.empty() && error.empty() && GetTickCount64() < until)
            {
                fd_set set;
                FD_ZERO(&set);
                FD_SET(l, &set);
                timeval tv{ 1, 0 };
                if (select(0, &set, nullptr, nullptr, &tv) <= 0)
                    continue;
                SOCKET c = accept(l, nullptr, nullptr);
                if (c == INVALID_SOCKET)
                    continue;
                DWORD timeout = 5000;
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                char buf[8192] = {};
                const int n = recv(c, buf, sizeof(buf) - 1, 0);
                const std::string req(buf, n > 0 ? n : 0);
                const auto sp1 = req.find(' '), sp2 = sp1 == std::string::npos ? sp1 : req.find(' ', sp1 + 1);
                const std::string target = sp2 == std::string::npos ? std::string() : req.substr(sp1 + 1, sp2 - sp1 - 1);
                const std::string path = target.substr(0, target.find('?'));
                const std::string query = target.find('?') == std::string::npos ? std::string() : target.substr(target.find('?') + 1);
                if (path == "/callback")
                    answer(c, "text/html",
                           "<!doctype html><meta charset=utf-8><title>VIEngine</title><body style='background:#120a1e;color:#fff;font-family:Segoe UI'>"
                           "<script>var q=location.hash.length>1?location.hash.substring(1):location.search.substring(1);location.replace('/token?'+q);</script>"
                           "VIEngine...</body>");
                else if (path == "/token" && param(query, "state") != g_discordState)
                {
                    static const char kForbidden[] = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    send(c, kForbidden, static_cast<int>(sizeof(kForbidden) - 1), 0);
                }
                else if (path == "/token")
                {
                    token = param(query, "access_token");
                    error = token.empty() ? (param(query, "error").empty() ? std::string("cancel") : param(query, "error")) : std::string();
                    answer(c, "text/html",
                           std::string("<!doctype html><meta charset=utf-8><title>VIEngine</title><body style='background:#120a1e;color:#fff;font-family:Segoe UI;"
                                       "display:flex;align-items:center;justify-content:center;height:90vh;font-size:22px'>") +
                               (token.empty() ? "Connexion annul&eacute;e. / Sign-in cancelled."
                                              : "Connexion &agrave; VIEngine r&eacute;ussie. Vous pouvez fermer cet onglet. / You are signed in, you can close this tab.") +
                               "</body>");
                }
                else
                {
                    static const char kNotFound[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    send(c, kNotFound, static_cast<int>(sizeof(kNotFound) - 1), 0);
                }
                closesocket(c);
            }
            closesocket(l);
            PostLine(!token.empty() ? "DISCORDTOKEN\t" + token : "DISCORDFAIL\t" + (error.empty() ? std::string("timeout") : std::string("cancel")));
            return 0;
        }, nullptr, 0, nullptr);
    }

    // --- This PC, for servers' bans (HWID): two hashes, mixed with the server's own salt ---------
    std::string Sha256Hex(const std::string& data)
    {
        std::string out;
        HCRYPTPROV prov = 0;
        HCRYPTHASH hash = 0;
        if (CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT))
        {
            if (CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash))
            {
                BYTE digest[32] = {};
                DWORD size = sizeof(digest);
                if (CryptHashData(hash, reinterpret_cast<const BYTE*>(data.data()), static_cast<DWORD>(data.size()), 0) &&
                    CryptGetHashParam(hash, HP_HASHVAL, digest, &size, 0))
                {
                    char hex[3];
                    for (DWORD i = 0; i < size; ++i)
                    {
                        sprintf_s(hex, "%02x", digest[i]);
                        out += hex;
                    }
                }
                CryptDestroyHash(hash);
            }
            CryptReleaseContext(prov, 0);
        }
        return out;
    }

    // The motherboard's id (SMBIOS system UUID): the same after Windows is installed again.
    std::string BoardId()
    {
        const UINT size = GetSystemFirmwareTable(0x52534D42 /* 'RSMB' */, 0, nullptr, 0);
        if (size < 8)
            return {};
        std::vector<BYTE> raw(size);
        if (GetSystemFirmwareTable(0x52534D42 /* 'RSMB' */, 0, raw.data(), size) != size)
            return {};
        // RawSMBIOSData: 8 bytes of header, then the structures (type, length, handle, ... strings, 0 0).
        std::size_t at = 8;
        while (at + 4 <= raw.size())
        {
            const BYTE type = raw[at], length = raw[at + 1];
            if (length < 4 || at + length > raw.size())
                break;
            if (type == 1 && length >= 0x18)
            {
                std::string id;
                char hex[3];
                bool blank = true;
                for (int i = 0; i < 16; ++i)
                {
                    const BYTE b = raw[at + 8 + i];
                    blank = blank && (b == 0 || b == 0xFF);
                    sprintf_s(hex, "%02x", b);
                    id += hex;
                }
                return blank ? std::string() : id;
            }
            std::size_t next = at + length;
            while (next + 1 < raw.size() && (raw[next] || raw[next + 1]))
                ++next;
            at = next + 2;
            if (type == 127)
                break;
        }
        return {};
    }

    // Windows' install id (MachineGuid).
    std::string WindowsId()
    {
        wchar_t value[128] = {};
        DWORD size = sizeof(value);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, value, &size) != ERROR_SUCCESS)
            return {};
        return Narrow(value);
    }

    // "HWID <pc 1> <pc 2>" for a server (its salt: the same PC gives other hashes elsewhere).
    std::wstring HwidLine(const std::string& salt)
    {
        const std::string board = BoardId(), windows = WindowsId();
        return L"HWID\t" + Widen(board.empty() ? std::string() : Sha256Hex("vimp-board|" + salt + "|" + board)) + L"\t" +
               Widen(windows.empty() ? std::string() : Sha256Hex("vimp-windows|" + salt + "|" + windows));
    }

    // VIMP's start: the kept token checked, else Discord's page.
    void StartInit(HWND hwnd)
    {
        g_screen = Screen::Init;
        g_initError.clear();
        g_pcLogin.store(false);
        g_discordToken = LoadDiscordToken();
        if (g_discordToken.empty())
        {
            g_initState = InitState::Browser;
            DiscordBrowserLogin();
        }
        else
        {
            g_initState = InitState::Checking;
            CheckDiscord(g_discordToken);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // --- Pictures: Discord avatars (ours, the lobby's players, friends) -----------------------
    constexpr UINT kAvatarDone = WM_APP + 7;
    std::map<std::string, Image> g_avatars;      // by Discord id
    std::set<std::string> g_avatarAsked;
    std::map<std::wstring, std::pair<std::string, std::string>> g_profiles;   // a lobby player's name -> Discord id, avatar

    void FetchAvatar(const std::string& id, const std::string& hash)
    {
        // A Discord id is 17 to 20 digits (longer ones made the default picture's conversion throw).
        if (id.size() < 17 || id.size() > 20 || id.find_first_not_of("0123456789") != std::string::npos || !g_avatarAsked.insert(id).second)
            return;
        auto* job = new std::pair<std::string, std::string>(id, hash);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            auto* job = static_cast<std::pair<std::string, std::string>*>(p);
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            // No picture of their own: Discord's default one (by id).
            unsigned long long idValue = 0;
            try
            {
                idValue = std::stoull(job->first);
            }
            catch (...)
            {
            }
            const std::string url = !job->second.empty() && job->second.size() <= 64 &&
                                            job->second.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz_") == std::string::npos
                                        ? "https://cdn.discordapp.com/avatars/" + job->first + "/" + job->second + ".png?size=128"
                                        : "https://cdn.discordapp.com/embed/avatars/" + std::to_string((idValue >> 22) % 6) + ".png";
            const HttpReply r = HttpCall(L"GET", url);
            auto* done = new std::pair<std::string, Image>(job->first, r.status == 200 ? DecodeImageBytes(r.body.data(), r.body.size(), 128) : Image{});
            delete job;
            CoUninitialize();
            if (!PostMessageW(g_main, kAvatarDone, 0, reinterpret_cast<LPARAM>(done)))
                delete done;
            return 0;
        }, job, 0, nullptr);
    }

    // --- Friends: kept on this PC (friends.json), by Discord id --------------------------------
    struct Friend
    {
        std::string id;
        std::wstring name;
        std::string avatar;
        bool discord = false;     // a Discord friend (Social SDK): not saved, not removed here
        bool online = false;      // Discord says online (Social SDK)
        std::wstring status;      // Discord's status and game, if the Social SDK is linked
        std::wstring server;      // the VIMP server they play on (their Discord activity's party), else empty
    };
    std::vector<Friend> g_friends;
    std::wstring g_pendingJoin;
    // The joined server's slots (its INFO, from the lists), 0 when unknown.
    int JoinedSlots();   // a server to join, asked from Discord ("Join" on a friend's activity)

    fs::path FriendsJson() { return ConfigFile(L"friends.json"); }

    void SaveFriends()
    {
        std::ofstream out(FriendsJson(), std::ios::trunc | std::ios::binary);
        out << "{\n  \"friends\": [\n";
        std::vector<const Friend*> mine;
        for (const Friend& f : g_friends)
            if (!f.discord)
                mine.push_back(&f);
        for (std::size_t i = 0; i < mine.size(); ++i)
        {
            const Friend& f = *mine[i];
            std::string name = Narrow(f.name);
            for (char& ch : name)
                if (ch == '"' || ch == '\\')
                    ch = '\'';
            out << "    { \"id\": \"" << f.id << "\", \"name\": \"" << name << "\", \"avatar\": \"" << f.avatar << "\" }"
                << (i + 1 < mine.size() ? "," : "") << "\n";
        }
        out << "  ]\n}\n";
    }

    void LoadFriends()
    {
        g_friends.clear();
        std::ifstream in(FriendsJson(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        for (auto at = text.find('{', text.find('[') == std::string::npos ? text.size() : text.find('[')); at != std::string::npos && g_friends.size() < 200;
             at = text.find('{', at + 1))
        {
            const auto end = text.find('}', at);
            if (end == std::string::npos)
                break;
            const std::string obj = text.substr(at, end - at + 1);
            Friend f{ JsonField(obj, "id"), Widen(JsonField(obj, "name")), JsonField(obj, "avatar") };
            if (!f.id.empty() && f.id.find_first_not_of("0123456789") == std::string::npos)
                g_friends.push_back(f);
            at = end;
        }
    }

    bool IsFriend(const std::string& id)
    {
        return std::any_of(g_friends.begin(), g_friends.end(), [&](const Friend& f) { return f.id == id; });
    }

    void AddFriend(const std::string& id, const std::wstring& name, const std::string& avatar)
    {
        if (id.empty() || id == g_discordId || id.find_first_not_of("0123456789") != std::string::npos)
            return;
        for (Friend& f : g_friends)
            if (f.id == id)
            {
                if (f.discord)
                {
                    f.discord = false;   // a Discord friend kept here too
                    SaveFriends();
                }
                return;
            }
        g_friends.push_back({ id, name.empty() ? Widen(id) : name, avatar });
        SaveFriends();
        FetchAvatar(id, avatar);
    }

    void RemoveFriend(const std::string& id)
    {
        g_friends.erase(std::remove_if(g_friends.begin(), g_friends.end(), [&](const Friend& f) { return f.id == id; }), g_friends.end());
        SaveFriends();
    }

    // Where a friend was seen in the last 3 minutes (empty: not on a server we know).
    const Seen* FriendSeen(const std::string& id)
    {
        const auto it = g_seen.find(id);
        return it != g_seen.end() && GetTickCount64() - it->second.when < 180000 ? &it->second : nullptr;
    }

    std::vector<std::wstring> Fields(const std::wstring& line)
    {
        std::vector<std::wstring> f;
        std::size_t at = 0;
        for (auto tab = line.find(L'\t'); ; tab = line.find(L'\t', at))
        {
            f.push_back(line.substr(at, tab == std::wstring::npos ? std::wstring::npos : tab - at));
            if (tab == std::wstring::npos)
                break;
            at = tab + 1;
        }
        return f;
    }

    void AddChat(const std::wstring& text)
    {
        g_chat.push_back(text);
        if (g_chat.size() > 60)
            g_chat.erase(g_chat.begin());
    }

    // --- The server list's filters: hide full / empty / with a password, one country, the order -----
    struct ServerFilter
    {
        bool notFull = false, notEmpty = false, open = false;
        std::wstring country;   // empty: every country
        int sort = 0;           // 0 players, 1 ping, 2 name
    } g_filter;
    std::vector<int> g_view;   // the rows shown: indexes into g_servers, filtered and sorted
    std::wstring g_search;     // the search box left of the filters: name, mode, description or address
    bool g_searchFocus = false;
    RECT g_searchBox{}, g_addressGo{};
    bool HasText(const std::wstring& where, const std::wstring& what)
    {
        if (what.empty())
            return true;
        std::wstring a = where, b = what;
        CharLowerBuffW(a.data(), static_cast<DWORD>(a.size()));
        CharLowerBuffW(b.data(), static_cast<DWORD>(b.size()));
        return a.find(b) != std::wstring::npos;
    }
    constexpr int kFilterChips = 5;
    RECT g_filterChips[kFilterChips]{};

    void RebuildView()
    {
        g_view.clear();
        for (int i = 0; i < static_cast<int>(g_servers.size()); ++i)
        {
            const ServerRow& s = g_servers[i];
            if (g_filter.notFull && s.maxPlayers > 0 && s.players >= s.maxPlayers)
                continue;
            if (g_filter.notEmpty && s.players == 0)
                continue;
            if (g_filter.open && s.locked)
                continue;
            if (!g_filter.country.empty() && _wcsicmp(s.country.c_str(), g_filter.country.c_str()) != 0)
                continue;
            if (!g_search.empty() && !HasText(s.name, g_search) && !HasText(s.mode, g_search) && !HasText(s.desc, g_search) && !HasText(s.address, g_search))
                continue;
            g_view.push_back(i);
        }
        std::stable_sort(g_view.begin(), g_view.end(), [](int a, int b)
        {
            const ServerRow &x = g_servers[a], &y = g_servers[b];
            switch (g_filter.sort)
            {
            case 1:
            {
                const int px = x.ping.load(), py = y.ping.load();
                return (px < 0 ? INT_MAX : px) < (py < 0 ? INT_MAX : py);
            }
            case 2: return _wcsicmp(x.name.c_str(), y.name.c_str()) < 0;
            default: return x.players > y.players;
            }
        });
    }
    // The rows shown (the filters applied); Shown(i): the i-th of them.
    int ServerCount()
    {
        RebuildView();
        return static_cast<int>(g_view.size());
    }
    ServerRow& Shown(int i) { return g_servers[g_view[i]]; }

    // The countries of the servers in the list, for the country filter (in the order met).
    std::vector<std::wstring> ListedCountries()
    {
        std::vector<std::wstring> out;
        for (const ServerRow& s : g_servers)
            if (!s.country.empty() && std::find(out.begin(), out.end(), s.country) == out.end())
                out.push_back(s.country);
        std::sort(out.begin(), out.end());
        return out;
    }

    std::wstring ChipText(int c)
    {
        switch (c)
        {
        case 0: return T(L"Not full", L"Non pleins");
        case 1: return T(L"Not empty", L"Non vides");
        case 2: return T(L"No password", L"Sans mot de passe");
        case 3: return Spaced(T(L"Country: ", L"Pays : ")) + (g_filter.country.empty() ? std::wstring(T(L"all", L"tous")) : g_filter.country);
        default: return Spaced(T(L"Sort: ", L"Tri : ")) + std::wstring(g_filter.sort == 1 ? L"ping" : g_filter.sort == 2 ? T(L"name", L"nom") : T(L"players", L"joueurs"));
        }
    }
    bool ChipOn(int c)
    {
        return c == 0 ? g_filter.notFull : c == 1 ? g_filter.notEmpty : c == 2 ? g_filter.open : c == 3 ? !g_filter.country.empty() : g_filter.sort != 0;
    }
    void ChipClick(int c)
    {
        if (c == 0)
            g_filter.notFull = !g_filter.notFull;
        else if (c == 1)
            g_filter.notEmpty = !g_filter.notEmpty;
        else if (c == 2)
            g_filter.open = !g_filter.open;
        else if (c == 3)
        {
            const std::vector<std::wstring> all = ListedCountries();
            auto it = std::find(all.begin(), all.end(), g_filter.country);
            g_filter.country = g_filter.country.empty() ? (all.empty() ? std::wstring() : all.front())
                             : (it == all.end() || it + 1 == all.end()) ? std::wstring() : *(it + 1);
        }
        else
            g_filter.sort = (g_filter.sort + 1) % 3;
        g_selected = -1;
    }

    // A country's flag, drawn (GDI shows no flag emoji): the common ones in their colours, else its code.
    void DrawFlag(HDC dc, const RECT& r, const std::wstring& code)
    {
        struct Flag { const wchar_t* code; bool vertical; COLORREF c[3]; int n; };
        static const Flag flags[] = {
            { L"FR", true, { RGB(0, 85, 164), RGB(255, 255, 255), RGB(239, 65, 53) }, 3 },
            { L"BE", true, { RGB(0, 0, 0), RGB(253, 218, 36), RGB(239, 51, 64) }, 3 },
            { L"IT", true, { RGB(0, 146, 70), RGB(255, 255, 255), RGB(206, 43, 55) }, 3 },
            { L"IE", true, { RGB(22, 155, 98), RGB(255, 255, 255), RGB(255, 136, 62) }, 3 },
            { L"RO", true, { RGB(0, 43, 127), RGB(252, 209, 22), RGB(206, 17, 38) }, 3 },
            { L"MX", true, { RGB(0, 104, 71), RGB(255, 255, 255), RGB(206, 17, 38) }, 3 },
            { L"CI", true, { RGB(247, 127, 0), RGB(255, 255, 255), RGB(0, 158, 96) }, 3 },
            { L"ML", true, { RGB(20, 181, 58), RGB(252, 209, 22), RGB(206, 17, 38) }, 3 },
            { L"SN", true, { RGB(0, 133, 63), RGB(253, 239, 66), RGB(227, 27, 35) }, 3 },
            { L"DE", false, { RGB(0, 0, 0), RGB(221, 0, 0), RGB(255, 206, 0) }, 3 },
            { L"NL", false, { RGB(174, 28, 40), RGB(255, 255, 255), RGB(33, 70, 139) }, 3 },
            { L"LU", false, { RGB(237, 41, 57), RGB(255, 255, 255), RGB(0, 161, 222) }, 3 },
            { L"RU", false, { RGB(255, 255, 255), RGB(0, 57, 166), RGB(213, 43, 30) }, 3 },
            { L"AT", false, { RGB(237, 41, 57), RGB(255, 255, 255), RGB(237, 41, 57) }, 3 },
            { L"HU", false, { RGB(206, 41, 57), RGB(255, 255, 255), RGB(71, 112, 80) }, 3 },
            { L"BG", false, { RGB(255, 255, 255), RGB(0, 150, 110), RGB(214, 38, 18) }, 3 },
            { L"LT", false, { RGB(253, 185, 19), RGB(0, 106, 68), RGB(193, 39, 45) }, 3 },
            { L"EE", false, { RGB(0, 114, 206), RGB(0, 0, 0), RGB(255, 255, 255) }, 3 },
            { L"UA", false, { RGB(0, 87, 183), RGB(255, 215, 0), 0 }, 2 },
            { L"PL", false, { RGB(255, 255, 255), RGB(220, 20, 60), 0 }, 2 },
            { L"ES", false, { RGB(170, 21, 27), RGB(241, 191, 0), RGB(170, 21, 27) }, 3 },
            { L"CO", false, { RGB(252, 209, 22), RGB(0, 56, 147), RGB(206, 17, 38) }, 3 },
            { L"AR", false, { RGB(116, 172, 223), RGB(255, 255, 255), RGB(116, 172, 223) }, 3 },
        };
        BoxOutline(dc, r, 0, kWhite, 60, 1);
        const int w = r.right - r.left, h = r.bottom - r.top;
        if (code.empty())
        {
            // The server did not set its country: a white flag with a question mark.
            FillBox(dc, r, 0, RGB(245, 245, 245), 255);
            SelectObject(dc, g_font.tiny);
            PlainText(dc, L"?", r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(70, 40, 90));
            return;
        }
        for (const Flag& f : flags)
            if (code == f.code)
            {
                for (int k = 0; k < f.n; ++k)
                {
                    RECT part = f.vertical ? RECT{ r.left + w * k / f.n, r.top, r.left + w * (k + 1) / f.n, r.bottom }
                                           : RECT{ r.left, r.top + h * k / f.n, r.right, r.top + h * (k + 1) / f.n };
                    if (!f.vertical && f.n == 3 && (code == L"ES"))   // Spain: the middle band twice as tall
                        part = k == 0 ? RECT{ r.left, r.top, r.right, r.top + h / 4 } : k == 1 ? RECT{ r.left, r.top + h / 4, r.right, r.bottom - h / 4 } : RECT{ r.left, r.bottom - h / 4, r.right, r.bottom };
                    FillBox(dc, part, 0, f.c[k], 255);
                }
                return;
            }
        auto fill = [&](const RECT& x, COLORREF c) { FillBox(dc, x, 0, c, 255); };
        if (code == L"CH")
        {
            fill(r, RGB(218, 41, 28));
            fill(RECT{ r.left + w / 2 - 2, r.top + 3, r.left + w / 2 + 2, r.bottom - 3 }, RGB(255, 255, 255));
            fill(RECT{ r.left + w / 2 - 6, r.top + h / 2 - 2, r.left + w / 2 + 6, r.top + h / 2 + 2 }, RGB(255, 255, 255));
            return;
        }
        if (code == L"CA")
        {
            fill(r, RGB(255, 255, 255));
            fill(RECT{ r.left, r.top, r.left + w / 4, r.bottom }, RGB(216, 6, 33));
            fill(RECT{ r.right - w / 4, r.top, r.right, r.bottom }, RGB(216, 6, 33));
            fill(RECT{ r.left + w / 2 - 3, r.top + h / 2 - 3, r.left + w / 2 + 3, r.top + h / 2 + 3 }, RGB(216, 6, 33));
            return;
        }
        if (code == L"JP")
        {
            fill(r, RGB(255, 255, 255));
            fill(RECT{ r.left + w / 2 - 4, r.top + h / 2 - 4, r.left + w / 2 + 4, r.top + h / 2 + 4 }, RGB(188, 0, 45));
            return;
        }
        if (code == L"US" || code == L"GB" || code == L"UK")
        {
            const bool us = code == L"US";
            for (int k = 0; k < 7; ++k)
                fill(RECT{ r.left, r.top + h * k / 7, r.right, r.top + h * (k + 1) / 7 }, us ? (k % 2 ? RGB(255, 255, 255) : RGB(178, 34, 52)) : RGB(1, 33, 105));
            if (us)
                fill(RECT{ r.left, r.top, r.left + w * 2 / 5, r.top + h * 4 / 7 }, RGB(60, 59, 110));
            else
            {
                fill(RECT{ r.left, r.top + h / 2 - 3, r.right, r.top + h / 2 + 3 }, RGB(255, 255, 255));
                fill(RECT{ r.left + w / 2 - 3, r.top, r.left + w / 2 + 3, r.bottom }, RGB(255, 255, 255));
                fill(RECT{ r.left, r.top + h / 2 - 1, r.right, r.top + h / 2 + 1 }, RGB(200, 16, 46));
                fill(RECT{ r.left + w / 2 - 1, r.top, r.left + w / 2 + 1, r.bottom }, RGB(200, 16, 46));
            }
            return;
        }
        if (code == L"MA" || code == L"DZ" || code == L"TN" || code == L"TR" || code == L"PT" || code == L"BR")
        {
            const COLORREF base = code == L"BR" ? RGB(0, 156, 59) : code == L"DZ" ? RGB(255, 255, 255) : RGB(193, 39, 45);
            fill(r, base);
            if (code == L"DZ")
                fill(RECT{ r.left, r.top, r.left + w / 2, r.bottom }, RGB(0, 98, 51));
            if (code == L"PT")
                fill(RECT{ r.left, r.top, r.left + w * 2 / 5, r.bottom }, RGB(0, 102, 0));
            const COLORREF mark = code == L"MA" ? RGB(0, 98, 51) : code == L"BR" ? RGB(255, 223, 0) : code == L"PT" ? RGB(255, 204, 0) : code == L"DZ" ? RGB(210, 16, 52) : RGB(255, 255, 255);
            fill(RECT{ r.left + w / 2 - 3, r.top + h / 2 - 3, r.left + w / 2 + 3, r.top + h / 2 + 3 }, mark);
            return;
        }
        // Unknown: its code in a dark box.
        FillBox(dc, r, 0, RGB(40, 30, 55), 255);
        SelectObject(dc, g_font.tiny);
        PlainText(dc, code, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kText);
    }
    const wchar_t* ButtonText(int b)
    {
        switch (b)
        {
        case 0: return T(L"JOIN", L"REJOINDRE");
        case 1: return T(L"HOST", L"HÉBERGER");
        default: return T(L"REFRESH", L"ACTUALISER");
        }
    }

    int g_listOffset = 0, g_detailOffset = 0, g_detailMax = 0;
    std::wstring g_detailAddress;
    int BrowserRows()
    {
        return std::max(1,static_cast<int>(g_serverList.bottom-g_serverList.top-168)/kServerRowH);
    }
    void BrowserScrollBar(HDC dc,int x,int top,int bottom,int pos,int limit,int page)
    {
        if (limit<=0 || bottom-top<20) return;
        const int h=bottom-top, thumb=std::max(18,MulDiv(h,page,page+limit));
        const int y=top+MulDiv(h-thumb,pos,limit);
        FillBox(dc,RECT{x,top,x+5,bottom},2,kWhite,35);
        FillBox(dc,RECT{x,y,x+5,y+thumb},2,RGB(81,226,242),220);
    }
    RECT ServerRect(int i)
    {
        if (i<g_listOffset || i>=g_listOffset+BrowserRows()) return RECT{};
        const int y = g_serverList.top + 138 + (i-g_listOffset) * kServerRowH;   // under the title, the filters and the column names
        return RECT{ g_serverList.left, y, g_serverList.right, y + kServerRowH - 6 };
    }

    // A player's square: their Discord picture when we have it, else their initial on a colour of
    // their own (the same name, the same colour). id: their Discord id when known.
    // --- VIMP: our profile's picture (chosen on this PC, else Discord's) ------------------------
    Image g_myPicture;
    fs::path MyPictureFile() { return ConfigFile(L"VIMP-profile.img"); }
    void LoadMyPicture()
    {
        if (g_myPicture)
            DeleteObject(g_myPicture.bmp);
        g_myPicture = {};
        std::ifstream in(MyPictureFile(), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!bytes.empty())
            g_myPicture = DecodeImageBytes(bytes.data(), bytes.size(), 320);
    }

    void Avatar(HDC dc, const RECT& r, const std::wstring& name, std::string id = {})
    {
        if (g_myPicture && ((!id.empty() && id == g_discordId) || (id.empty() && name == g_playerName)))
        {
            DrawCover(dc, r, g_myPicture);
            BoxOutline(dc, r, 0, kWhite, 40, 1);
            return;
        }
        if (id.empty())
        {
            if (const auto p = g_profiles.find(name); p != g_profiles.end())
                id = p->second.first;
            else if (name == g_playerName)
                id = g_discordId;
        }
        if (const auto it = g_avatars.find(id); !id.empty() && it != g_avatars.end() && it->second)
        {
            DrawCover(dc, r, it->second);
            BoxOutline(dc, r, 0, kWhite, 40, 1);
            return;
        }
        if (name == g_playerName && (id.empty() || id == g_discordId))
        {
            // Ours without a picture: the VI palm on a dark disc (the 2026-12-16 mockups).
            static const Image palm = LogoResource(71, 144);
            BoxShape(dc, r, 0, RGB(40, 18, 58), RGB(18, 10, 30), 255, 255, true);
            if (palm)
                BrandImage(dc, palm, (r.left + r.right) / 2, (r.top + r.bottom) / 2, (r.right - r.left) * 8 / 10);
            return;
        }
        static const COLORREF colours[] = { RGB(233, 30, 140), RGB(120, 50, 200), RGB(40, 150, 220), RGB(30, 170, 120),
                                            RGB(240, 140, 40), RGB(200, 60, 60), RGB(90, 90, 210), RGB(20, 160, 170) };
        unsigned h = 2166136261u;
        for (const wchar_t ch : name)
            h = (h ^ static_cast<unsigned>(std::towlower(ch))) * 16777619u;
        BoxShape(dc, r, 0, colours[h % 8], Mix(colours[h % 8], RGB(0, 0, 0), 0.35f), 255, 255, true);
        SelectObject(dc, g_font.bold);
        PlainText(dc, name.empty() ? L"?" : std::wstring(1, static_cast<wchar_t>(std::towupper(name[0]))), r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
    }

    // A ping in words (the concept's "24 ms (Excellent)").
    std::wstring PingWord(int ping)
    {
        return ping < 0 ? std::wstring() : ping < 50 ? T(L"Excellent", L"Excellent") : ping < 100 ? T(L"Good", L"Bon") : ping < 160 ? T(L"Fair", L"Moyen") : T(L"Poor", L"Faible");
    }

    // A rounded clip (device units), for pictures inside rounded cards. Undo with RestoreDC(dc, saved).
    int ClipRounded(HDC dc, const RECT& r, int radius)
    {
        const int saved = SaveDC(dc);
        const DeviceBox b = ToDevice(dc, r);
        const int d = static_cast<int>(radius * 2 * b.s);
        HRGN rgn = radius > 1000 ? CreateEllipticRgn(b.x, b.y, b.x + b.w + 1, b.y + b.h + 1) : CreateRoundRectRgn(b.x, b.y, b.x + b.w + 1, b.y + b.h + 1, d, d);
        SelectClipRgn(dc, rgn);
        DeleteObject(rgn);
        return saved;
    }

    // A bullet line of a card: "•  Key : value".
    void BulletLine(HDC dc, int x, int y, int right, const std::wstring& key, const std::wstring& value, COLORREF valueColour = kText)
    {
        SelectObject(dc, g_font.normal);
        PlainText(dc, L"\x2022", RECT{ x, y, x + 14, y + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        const std::wstring head = key.empty() ? std::wstring() : key + L" : ";
        const int kw = head.empty() ? 0 : TextWidth(dc, g_font.normal, head);
        if (!head.empty())
            PlainText(dc, head, RECT{ x + 16, y, right, y + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);
        PlainText(dc, value, RECT{ x + 16 + kw, y, right, y + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, valueColour);
    }

    void PaintBrowser(HDC dc)
    {
        const int L = g_serverList.left, R = g_serverList.right, top = g_serverList.top;
        Panel(dc,RECT{L-17,top-19,R+21,g_side.bottom});
        Panel(dc,RECT{g_side.left,top-19,g_side.right,g_side.bottom});
        int live = 0;
        for (const ServerRow& s : g_servers)
            live += s.live ? 1 : 0;
        SectionTitle(dc, T(L"Server listing", L"Liste des serveurs"), RECT{ L, top, R, top + 20 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        {
            int x = R;
            for (int t = 2; t >= 0; --t)
            {
                const std::wstring name = t == 0 ? T(L"Public", L"Publics") : t == 1 ? T(L"Recent", L"Récents") : T(L"Favorites", L"Favoris");
                const int w = PillWidth(dc, name);
                g_listTabs[t] = RECT{ x - w, top - 8, x, top + 22 };
                x -= w + 8;
            }
            for (int t = 0; t < 3; ++t)
                CyanPill(dc, g_listTabs[t], t == 0 ? T(L"Public", L"Publics") : t == 1 ? T(L"Recent", L"Récents") : T(L"Favorites", L"Favoris"), t == g_listTab,
                     PtInRect(&g_listTabs[t], g_mouse) != 0);
        }
        {
            // The search box first (2026-12-16): a magnifier, the text typed or "Search".
            g_searchBox = RECT{ L, top + 44, L + 210, top + 76 };
            const bool sHot = PtInRect(&g_searchBox, g_mouse) != 0;
            FillBox(dc, g_searchBox, 5, RGB(10, 8, 18), 200);
            BoxOutline(dc, g_searchBox, 5, g_searchFocus ? RGB(64, 224, 255) : sHot ? kSoftPink : kWhite, static_cast<BYTE>(g_searchFocus ? 230 : sHot ? 200 : 70), 1.2f);
            SelectObject(dc, g_font.iconCompact);
            PlainText(dc, L"\xE721", RECT{ g_searchBox.left + 8, g_searchBox.top, g_searchBox.left + 30, g_searchBox.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kMuted);
            std::wstring st = g_search;
            if (g_searchFocus && (GetTickCount64() / 500) % 2 == 0)
                st += L"|";
            SelectObject(dc, g_font.light);
            PlainText(dc, st.empty() ? std::wstring(T(L"Search", L"Rechercher")) : st, RECT{ g_searchBox.left + 34, g_searchBox.top, g_searchBox.right - 8, g_searchBox.bottom },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, st.empty() ? kMuted : kWhite);
            int x = g_searchBox.right + 10;
            for (int c = 0; c < kFilterChips; ++c)
            {
                const std::wstring text = ChipText(c);
                const int w = PillWidth(dc, text);
                g_filterChips[c] = RECT{ x, top + 44, x + w, top + 76 };
                Pill(dc, g_filterChips[c], text, ChipOn(c), PtInRect(&g_filterChips[c], g_mouse) != 0);
                x += w + 10;
            }
        }
        // Columns, as in the concept: name, mode, players, ping (then the favorite star).
        const int cName = L + 14, cMode = R - 430, cPlayers = R - 270, cPing = R - 140;
        const int hy = top + 94;
        const auto head = [&](const std::wstring& text, int x0, int x1)
        {
            std::wstring up = text;
            CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
            SelectObject(dc, g_font.head);
            PlainText(dc, up, RECT{ x0, hy, x1, hy + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kSubTitle);
        };
        head(T(L"Server name", L"Nom du serveur"), cName, cMode - 10);
        head(L"Mode", cMode, cPlayers - 10);
        head(T(L"Players", L"Joueurs"), cPlayers, cPing - 10);
        head(L"Ping", cPing, R - 40);
        SelectObject(dc, g_font.icon);   // the favorites' column: an empty star over the stars (the mockup)
        PlainText(dc, L"\xE734", RECT{ R - 36, hy, R - 8, hy + 24 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kSubTitle);
        BlendGradient(dc, RECT{ L, hy + 30, R, hy + 32 }, RGB(240, 110, 170), RGB(170, 80, 220), 220, 40);
        const int shownCount = ServerCount();
        g_starRects.assign(std::min(shownCount, kMaxServers), RECT{});
        const auto favorites = ReadFavorites();
        const int limit = std::max(0,shownCount-BrowserRows());
        g_listOffset = std::clamp(g_listOffset,0,limit);
        BrowserScrollBar(dc,R+12,top+138,g_serverList.bottom-36,g_listOffset,limit,BrowserRows());
        int drawn = 0;
        for (int i = g_listOffset; i < shownCount && i < kMaxServers && i < g_listOffset+BrowserRows(); ++i)
        {
            const ServerRow& s = Shown(i);
            const RECT r = ServerRect(i);
            if (r.bottom > g_serverList.bottom - 36)
                break;
            ++drawn;
            const float a = g_serverAnim[i].hover;
            const bool chosen = i == g_selected;
            const COLORREF ink = kWhite, quiet = chosen ? RGB(218,231,247) : kText;
            if (chosen) SelectionGlass(dc,r);
            else if (a > 0.01f)
                FillBox(dc, r, 0, kWhite, static_cast<BYTE>(20 * a));
            if (!chosen)
                Rule(dc, r.left, r.right, r.bottom + 2, 30);
            // Its country's flag, a lock when it has a password, the name, its description under it.
            int nameLeft = cName;
            const int my = (r.top + r.bottom) / 2;
            if (s.live)
            {
                DrawFlag(dc, RECT{ cName, my - 8, cName + 24, my + 8 }, s.country);
                nameLeft += 32;
            }
            if (s.locked)
            {
                SelectObject(dc, g_font.icon);
                PlainText(dc, L"\xE72E", RECT{ nameLeft, r.top, nameLeft + 22, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, chosen ? ink : kSoftPink);
                nameLeft += 24;
            }
            SelectObject(dc, g_font.bold);
            const bool hasDesc = !s.desc.empty();
            PlainText(dc, s.name, RECT{ nameLeft, r.top + (hasDesc ? 4 : 0), cMode - 14, hasDesc ? my + 2 : r.bottom },
                      DT_LEFT | (hasDesc ? DT_BOTTOM : DT_VCENTER) | DT_SINGLELINE | DT_END_ELLIPSIS, ink);
            if (hasDesc)
            {
                SelectObject(dc, g_font.tiny);
                PlainText(dc, s.desc, RECT{ nameLeft, my + 3, cMode - 14, r.bottom - 2 }, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS, chosen ? quiet : kMuted);
            }
            SelectObject(dc, g_font.normal);
            PlainText(dc, s.mode.empty() ? L"\x2014" : s.mode, RECT{ cMode, r.top, cPlayers - 10, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, quiet);
            const std::wstring count = s.live || s.maxPlayers > 0 ? std::to_wstring(s.players) + L" / " + std::to_wstring(s.maxPlayers) : L"\x2014";
            PlainText(dc, count, RECT{ cPlayers, r.top, cPing - 10, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, ink);
            const int ping = s.ping.load();
            PlainText(dc, ping == -2 ? L"..." : (ping < 0 ? T(L"offline", L"hors ligne") : std::to_wstring(ping) + L" ms"), RECT{ cPing, r.top, r.right - 40, r.bottom },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, ping < 0 ? (chosen ? quiet : kMuted) : ink);
            // The favorite star (gold when it is one, like the concept).
            const bool fav = std::any_of(favorites.begin(), favorites.end(), [&](const auto& f) { return _wcsicmp(f.first.c_str(), s.address.c_str()) == 0; });
            const RECT star{ r.right - 36, my - 14, r.right - 8, my + 14 };
            g_starRects[i] = star;
            SelectObject(dc, g_font.icon);
            PlainText(dc, fav ? L"\xE735" : L"\xE734", star, DT_CENTER | DT_VCENTER | DT_SINGLELINE,
                      fav ? RGB(245, 196, 70) : PtInRect(&star, g_mouse) ? (chosen ? ink : kWhite) : (chosen ? quiet : kMuted));
        }
        // The count at the bottom left ("7 / 14": shown / all).
        {
            const int by = g_serverList.bottom - 30;
            const std::wstring first = std::to_wstring(drawn), second = L" / " + std::to_wstring(g_servers.size());
            SelectObject(dc, g_font.head);
            PlainText(dc, first, RECT{ L + 6, by, R, by + 26 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kWhite);
            const int fw = TextWidth(dc, g_font.head, first);
            PlainText(dc, second, RECT{ L + 6 + fw, by, R, by + 26 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);
            const int sw = TextWidth(dc, g_font.head, second);
            std::wstring online = std::to_wstring(live) + T(L" online", L" en ligne");
            CharUpperBuffW(online.data(), static_cast<DWORD>(online.size()));
            PlainText(dc, L"\x2022  " + online, RECT{ L + 6 + fw + sw + 14, by, R, by + 26 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(120, 225, 160));
        }
        if (g_servers.empty())
        {
            SelectObject(dc, g_font.normal);
            RECT body = ServerRect(0);
            body.bottom = body.top + 100;
            SetTextColor(dc, kMuted);
            const std::wstring text =
                g_listTab == 2 ? std::wstring(T(L"No favorite yet: click the star of a server to keep it here.", L"Aucun favori pour l'instant : cliquez sur l'étoile d'un serveur pour le garder ici."))
                : g_listTab == 1 ? std::wstring(T(L"No recent server yet: the servers you join are kept here.", L"Pas encore de serveur récent : les serveurs rejoints s'ajoutent ici."))
                : g_masterState == 0 ? std::wstring(T(L"Loading the server list...", L"Chargement de la liste des serveurs..."))
                : g_masterState == 2 ? std::wstring(T(L"The VIMP server list is not available right now: join a server by its IP with Direct connect.",
                                                    L"La liste des serveurs VIMP n'est pas disponible pour le moment : rejoignez un serveur par son IP avec Connexion directe."))
                                     : std::wstring(T(L"No public server online right now. Host starts yours.", L"Aucun serveur public en ligne pour l'instant. Héberger lance le vôtre."));
            DrawTextW(dc, text.c_str(), -1, &body, DT_LEFT | DT_WORDBREAK);
        }

        // Right: "Selected server" (its card: banner, name, status, details, resources), then the
        // direct connect card with Join / Host / Refresh at the bottom.
        const int SL = g_side.left, SR = g_side.right;
        SectionTitle(dc, T(L"Selected server details", L"Détails du serveur"), RECT{ SL+18, g_side.top, SR-18, g_side.top + 20 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        // The buttons' row (Layout); while the address is typed, its field sits just above that row.
        const bool addrFocus = g_mpFocus == ServerCount();
        const RECT direct{ SL, g_addressBox.top - 14 - (addrFocus ? 52 : 0), SR, g_side.bottom };
        // "Rules and info" (the concept's second card): the chosen server's description, when it has one.
        const bool chosenOk = g_selected >= 0 && g_selected < ServerCount();
        const RECT card{ SL, g_side.top + 40, SR, direct.top - 14 };
        const std::wstring address = chosenOk ? Shown(g_selected).address : L"";
        if (g_detailAddress != address) { g_detailOffset = 0; g_detailAddress = address; }
        g_detailMax = 0;
        if (card.bottom - card.top > 120)
        {
            if (g_selected >= 0 && g_selected < ServerCount())
            {
                const ServerRow& s = Shown(g_selected);
                // The banner: VIMP's picture on the right of the card's head, fading into the card.
                // Inside the panel, in line with the texts: at its full width the picture covered the neon edge.
                const RECT band{ card.left + 18, card.top + 2, card.right - 18, card.top + 93 };
                if (const Image& banner = ServerBanner(s.address, s.banner))
                {
                    // The picture fills the head; a dark veil over its left part fades out to the right (the
                    // concept), so the name stays readable and the picture shows on the right.
                    const int saved = ClipRounded(dc, band, 8);
                    const RECT pic = band;
                    DrawCover(dc, pic, banner, 0.5f, 0.5f);
                    BlendGradient(dc, band, RGB(13,14,30), RGB(13,14,30), 245, 0, 0.9f);
                    BlendGradient(dc, RECT{ band.left, band.bottom - 18, band.right, band.bottom }, RGB(36, 14, 48), RGB(36, 14, 48), 0, 150, 1.0f, true);
                    RestoreDC(dc, saved);
                    BoxOutline(dc, band, 8, kWhite, 46, 1);
                }
                SelectObject(dc, g_font.tab);
                std::wstring name = s.name;
                CharUpperBuffW(name.data(), static_cast<DWORD>(name.size()));
                ShadowText(dc, name, RECT{ band.left + 20, band.top + 12, band.right - 20, band.top + 46 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                // Status pills: online / offline, password.
                {
                    int x = band.left + 20;
                    const std::wstring state = s.live ? T(L"Online", L"En ligne") : T(L"Offline", L"Hors ligne");
                    const int w = PillWidth(dc, state);
                    const RECT p{ x, band.top + 54, x + w, band.top + 80 };
                    FillBox(dc, p, 5, RGB(20, 8, 28), 200);
                    BoxOutline(dc, p, 5, s.live ? RGB(120, 225, 160) : kMuted, 160, 1);
                    std::wstring up = state;
                    CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
                    SelectObject(dc, g_font.head);
                    PlainText(dc, up, p, DT_CENTER | DT_VCENTER | DT_SINGLELINE, s.live ? RGB(150, 235, 180) : kMuted);
                    x += w + 8;
                    if (s.locked)
                    {
                        const std::wstring pw = T(L"Password", L"Mot de passe");
                        const RECT q{ x, p.top, x + PillWidth(dc, pw), p.bottom };
                        Pill(dc, q, pw, false, false);
                    }
                }
                BlendGradient(dc, RECT{ card.left + 20, band.bottom + 9, card.right - 20, band.bottom + 10 }, RGB(240, 110, 170), RGB(170, 80, 220), 200, 30);
                // The details as bullets.
                const std::wstring version = !s.version.empty() ? s.version
                                           : s.live ? std::wstring(T(L"older than 0.1.1", L"antérieure à 0.1.1")) : std::wstring(L"\x2014");
                std::wstring players = L"\x2014";
                if (s.maxPlayers > 0)
                    players = std::to_wstring(s.players) + L" / " + std::to_wstring(s.maxPlayers);
                const int ping = s.ping.load();
                const std::wstring pingText = ping == -2 ? L"..." : ping < 0 ? std::wstring(T(L"offline", L"hors ligne")) : std::to_wstring(ping) + L" ms";
                const std::pair<std::wstring, std::wstring> lines[] = {
                    { L"Mode", s.mode.empty() ? L"\x2014" : s.mode },
                    { T(L"Players", L"Joueurs"), players },
                    { L"Ping", pingText },
                    { T(L"Address", L"Adresse"), s.address },
                    { T(L"Country", L"Pays"), s.country.empty() ? L"\x2014" : s.country },
                    { L"Version", version },
                    { T(L"Access", L"Accès"), !s.live ? L"\x2014" : s.locked ? T(L"Password", L"Mot de passe") : T(L"Open", L"Ouvert") } };
                // 2026-12-16 mockups: "Key: value" lines (no bullets), RESOURCES (n) in three columns (four rows at
                // most, then "+ n more"), RULES AND INFO with the server's description.
                const RECT view{card.left+18,band.bottom+17,card.right-24,card.bottom-4};
                const int resourceCount = static_cast<int>(s.resources.size());
                const int resCols = 3, resRowsMax = 4, lineH = 19;
                const int resShown = resourceCount > resCols * resRowsMax ? resCols * resRowsMax - 1 : resourceCount;
                const int resRows = (resShown + (resourceCount > resShown ? 1 : 0) + resCols - 1) / resCols;
                const std::wstring rules = s.desc.empty() ? std::wstring(T(L"No rules given by this server.", L"Aucune règle donnée par ce serveur.")) : s.desc;
                SelectObject(dc, g_font.normal);
                RECT description{view.left,0,view.right,0};
                DrawTextW(dc,rules.c_str(),-1,&description,DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
                const int height = static_cast<int>(std::size(lines))*lineH + (resourceCount ? 40 + resRows*lineH : 0) + 40 + description.bottom;
                g_detailMax = std::max(0,height-static_cast<int>(view.bottom-view.top));
                g_detailOffset = std::clamp(g_detailOffset,0,g_detailMax);
                const int saved = SaveDC(dc);
                IntersectClipRect(dc,view.left,view.top,view.right,view.bottom);
                int ly = view.top-g_detailOffset;
                for (const auto& [key,value] : lines)
                {
                    const std::wstring label = Spaced(key + L": ");
                    SelectObject(dc, g_font.normal);
                    const int kw = TextWidth(dc, g_font.normal, label);
                    PlainText(dc, label, RECT{ view.left, ly, view.right, ly + lineH }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);
                    PlainText(dc, value, RECT{ view.left + kw, ly, view.right, ly + lineH }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, kWhite);
                    ly += lineH;
                }
                const auto heading = [&](const std::wstring& text)
                {
                    Rule(dc,view.left,view.right,ly+8,40);
                    std::wstring up = text;
                    CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
                    SelectObject(dc,g_font.head);
                    PlainText(dc,up,RECT{view.left,ly+12,view.right,ly+36},DT_LEFT | DT_VCENTER | DT_SINGLELINE,kWhite);
                    ly += 40;
                };
                if (resourceCount)
                {
                    heading(std::wstring(T(L"Resources",L"Ressources"))+L" ("+std::to_wstring(resourceCount)+L")");
                    const int colW = (view.right - view.left) / resCols;
                    SelectObject(dc, g_font.tiny);
                    for (int k = 0; k <= resShown && k < resCols * resRowsMax; ++k)
                    {
                        const bool more = k == resShown;
                        if (more && resourceCount == resShown)
                            break;
                        const int col = k / resRows, row = k % resRows;
                        const int x = view.left + col * colW, y = ly + row * lineH;
                        const std::wstring text = more ? L"+ " + std::to_wstring(resourceCount - resShown) + T(L" more", L" de plus") : s.resources[k];
                        PlainText(dc, L"\x2022", RECT{ x, y, x + 12, y + lineH }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, more ? kMuted : kText);
                        PlainText(dc, text, RECT{ x + 14, y, x + colW - 6, y + lineH }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, more ? kMuted : kText);
                    }
                    ly += resRows * lineH;
                }
                heading(T(L"Rules and info", L"Règles et infos"));
                SelectObject(dc,g_font.normal);
                SetTextColor(dc,kText);
                OffsetRect(&description,0,ly);
                DrawTextW(dc,rules.c_str(),-1,&description,DT_WORDBREAK | DT_NOPREFIX);
                RestoreDC(dc,saved);
                BrowserScrollBar(dc,card.right-12,view.top,view.bottom,g_detailOffset,g_detailMax,view.bottom-view.top);
            }
            else
            {
                SelectObject(dc, g_font.normal);
                PlainText(dc, T(L"Click a server in the list.", L"Cliquez sur un serveur de la liste."), RECT{ card.left + 22, card.top + 20, card.right - 20, card.top + 46 },
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
            }
        }
        // The buttons' row (2026-12-16 mockups): DIRECT CONNECT, HOST, REFRESH (dark), JOIN (cyan). Direct
        // connect gives the address field (above the row) the focus; Enter or Join joins it.
        Rule(dc,SL+18,SR-18,g_addressBox.top - 10,45);
        g_addressGo = {};
        if (addrFocus)
        {
            // The field (shorter), then CONNECT on its right: joins the typed address (Enter does too).
            const RECT edit{ SL + 20, g_addressBox.top - 58, SR - 20 - 140, g_addressBox.top - 18 };
            g_addressGo = RECT{ edit.right + 10, edit.top, SR - 20, edit.bottom };
            Field(dc, edit, true);
            CyanPill(dc, g_addressGo, T(L"Connect", L"Connexion"), true, PtInRect(&g_addressGo, g_mouse) != 0);
            std::wstring addr = g_address;
            if ((GetTickCount64() / 500) % 2 == 0)
                addr += L"|";
            SelectObject(dc, g_font.normal);
            PlainText(dc, addr.empty() ? std::wstring(T(L"host:port", L"hôte:port")) : addr, RECT{ edit.left + 12, edit.top, edit.right - 8, edit.bottom },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, addr.empty() ? kMuted : kWhite);
        }
        Pill(dc, g_addressBox, T(L"Direct connect", L"Connexion directe"), false, addrFocus || PtInRect(&g_addressBox, g_mouse) != 0);
        for (int b = 1; b < kMpButtons; ++b)
            Pill(dc, g_buttons[b], ButtonText(b), false, PtInRect(&g_buttons[b], g_mouse) != 0 || g_mpFocus == ServerCount() + 1 + b);
        CyanPill(dc, g_buttons[0], ButtonText(0), true, PtInRect(&g_buttons[0], g_mouse) != 0 || g_mpFocus == ServerCount() + 1);
    }

    // --- VIMP: side bar, page header, profile -------------------------
    constexpr int kNavW = kMpNavW, kNavItems = 6;
    RECT g_navPanel{}, g_nav[kNavItems]{}, g_statTiles[4]{}, g_cards[2]{};
    Anim g_navAnim[kNavItems], g_cardAnim[2];
    int g_cardFocus = 0;

    bool InLobby() { return g_net != INVALID_SOCKET && !g_lobbyName.empty(); }
    // The side bar's items: 0 Home, 1 Profile, 2 Servers, 3 Friends, 4 Settings, 5 Quit. No lobby: joining a
    // server starts the game (kNavLobby is no item, kept for the old lobby screen's code).
    constexpr int kNavLobby = -100, kNavSettings = 4, kNavQuit = 5;
    int NavIndex()
    {
        switch (g_screen)
        {
        case Screen::Profile: return 0;
        case Screen::Account: return 3;   // Profile is part of Friends (the concepts)
        case Screen::Browser: return 2;
        case Screen::Friends: return 3;
        case Screen::Lobby: return 2;
        case Screen::Settings: return kNavSettings;
        default: return -1;
        }
    }
    bool NavEnabled(int i) { return i != 1; }   // no Profile tab (Friends shows it, Edit profile opens it)
    const wchar_t* NavIcon(int i)
    {
        static const wchar_t* icons[kNavItems] = { L"\xE80F", L"\xE77B", L"\xE774", L"\xE716", L"\xE713", L"\xE7E8" };
        return icons[i];
    }
    const wchar_t* NavText(int i)
    {
        switch (i)
        {
        case 0: return L"Home";
        case 1: return L"Social";
        case 2: return T(L"Servers", L"Serveurs");
        case 3: return L"Social";
        case kNavSettings: return T(L"Settings", L"Paramètres");
        default: return T(L"Quit", L"Quitter");
        }
    }

    // VIMP's pages as tabs on one line under the page's name, like the concepts: the shoulder keys
    // around them (PgUp / PgDn, the pad's LB / RB), the current one white. Profile has no tab of its own
    // (the concepts: the profile is part of Friends, "Player profile"). Quit: the Back key on Home.
    void PaintNav(HDC dc, const RECT& client)
    {
        const int top = 84, bottom = 114;
        int x = g_serverList.left;
        const auto pad = [&](const wchar_t* glyph)
        {
            x += KeyCap(dc, g_font.glyph, x, (top + bottom) / 2, bottom - top - 4, glyph) + 8;
        };
        pad(ShoulderLabel(false));
        const int active = NavIndex();
        for (int i = 0; i < kNavItems; ++i)
        {
            if (i == kNavQuit || !NavEnabled(i))
            {
                g_nav[i] = {};
                continue;
            }
            std::wstring name = NavText(i);
            CharUpperBuffW(name.data(), static_cast<DWORD>(name.size()));
            const int w = TextWidth(dc, g_font.head, name) + 28;
            const RECT r{ x, top, x + w, bottom };
            g_nav[i] = r;
            const bool on = i == active;
            const float h = g_navAnim[i].hover;
            if (on) Halo(dc,r,7,10,106);
            BoxShape(dc,r,7,on?ice:RGB(51,57,76),on?rose:RGB(47,44,61),on?255:205,on?255:205);
            BoxOutline(dc,r,7,kWhite,static_cast<BYTE>(on?150:70+90*h),1.2f);
            SelectObject(dc, g_font.head);
            PlainText(dc, name, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, on ? kTabOnText : kTabText);
            if (i == 3 && !g_friends.empty())
            {
                int online = 0;
                for (const Friend& f : g_friends)
                    online += FriendSeen(f.id) || f.online ? 1 : 0;
                if (online)
                {
                    const RECT dot{ r.right - 10, r.top + 4, r.right - 4, r.top + 10 };
                    FillBox(dc, dot, 3, RGB(80, 220, 130), 255);
                }
            }
            x += w + 6;
        }
        x += 2;
        pad(ShoulderLabel(true));
        (void)client;
    }

    // The page's name at the top (condensed capitals), its line under it, the status badge on the right
    // (the concepts' "SERVERS ONLINE | 1 248 PLAYERS"), and the footer's line with the music on the left.
    void PaintPageHeader(HDC dc, const RECT& client)
    {
        const int left = g_serverList.left;
        std::wstring title, sub;
        switch (g_screen)
        {
        case Screen::Profile:
            title = L"VIMP-BROWSER";
            break;
        case Screen::Account:
        case Screen::Friends:
            title = L"SOCIAL";
            sub = T(L"Friends, Discord and achievements", L"Amis, Discord et succès");
            break;
        case Screen::Browser:
            title = T(L"SERVER BROWSER", L"NAVIGATEUR DE SERVEURS");
            sub = T(L"Choose a server, or type its address", L"Choisissez un serveur ou saisissez son adresse");
            break;
        case Screen::Lobby:
            title = T(L"LOBBY", L"SALON");
            sub = g_lobbyName;
            break;
        default:
            title = T(L"SETTINGS", L"PARAMÈTRES");
            sub = T(L"VIMP and the game", L"VIMP et le jeu");
            break;
        }
        SelectObject(dc, g_font.play);
        ShadowText(dc, title, RECT{ left, 8, client.right - 300, 56 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        const int tw = TextWidth(dc, g_font.play, title);
        if (g_screen == Screen::Profile)
        {
            // The version beside the name, in a small dark box (the concept's "V2.4.1").
            const std::wstring v = std::wstring(L"v") + VI_MP_VERSION_WSTR;
            const int vw = TextWidth(dc, g_font.head, v) + 18;
            const RECT chip{ left + tw + 14, 22, left + tw + 14 + vw, 46 };
            FillBox(dc, chip, 4, RGB(26, 10, 34), 210);
            BoxOutline(dc, chip, 4, kWhite, 60, 1);
            SelectObject(dc, g_font.head);
            PlainText(dc, v, chip, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kSubTitle);
        }
        if (!sub.empty())
        {
            CharUpperBuffW(sub.data(), static_cast<DWORD>(sub.size()));
            SelectObject(dc, g_font.head);
            PlainText(dc, sub, RECT{ left, 54, client.right - 420, 76 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kSubTitle);
        }
        // The status badge: on a server, the server and its players; else the server list's state, the
        // players on the public servers and VIMP's version.
        {
            std::vector<std::pair<std::wstring, COLORREF>> parts;
            COLORREF dot = 0;
            if (InLobby())
            {
                parts.push_back({ T(L"SERVER", L"SERVEUR"), kWhite });
                parts.push_back({ g_lobbyName, kWhite });
            }
            else
            {
                int live = 0, players = 0;
                for (const ServerRow& s : g_servers)
                    if (s.live)
                    {
                        ++live;
                        players += s.players;
                    }
                if (g_masterState == 1)
                {
                    dot = RGB(80, 220, 130);
                    parts.push_back({ std::to_wstring(live) + T(L" SERVERS ONLINE", L" SERVEURS EN LIGNE"), RGB(120, 230, 160) });
                }
                else if (g_masterState == 0)
                    parts.push_back({ T(L"LOADING SERVERS", L"CHARGEMENT DES SERVEURS"), kMuted });
                else
                {
                    dot = kSoftPink;
                    parts.push_back({ T(L"SERVER LIST OFFLINE", L"LISTE DES SERVEURS INDISPONIBLE"), kSoftPink });
                }
                parts.push_back({ std::to_wstring(players) + T(L" PLAYERS", L" JOUEURS"), kWhite });
                parts.push_back({ std::wstring(L"VIMP ") + VI_MP_VERSION_WSTR, kWhite });
            }
            for (auto& p : parts)
                CharUpperBuffW(p.first.data(), static_cast<DWORD>(p.first.size()));
            const int sep = 26;
            int w = 28 + (dot ? 16 : 0);
            for (std::size_t k = 0; k < parts.size(); ++k)
                w += std::min(TextWidth(dc, g_font.head, parts[k].first), 320) + (k ? sep : 0);
            // The menu music: its speaker, in the badge after the version; a click opens its menu.
            constexpr int kMusicW = 34;
            w += sep + kMusicW - 14;
            const RECT badge{ g_side.right - w, 20, g_side.right, 52 };
            FillBox(dc, badge, 4, RGB(26, 10, 34), 215);
            BoxOutline(dc, badge, 4, kWhite, 40, 1);
            int x = badge.left + 14;
            const int cy = (badge.top + badge.bottom) / 2;
            if (dot)
            {
                FillBox(dc, RECT{ x, cy - 4, x + 8, cy + 4 }, 4, dot, 255);
                x += 16;
            }
            SelectObject(dc, g_font.head);
            for (std::size_t k = 0; k < parts.size(); ++k)
            {
                if (k)
                {
                    PlainText(dc, L"|", RECT{ x, badge.top, x + sep, badge.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kMuted);
                    x += sep;
                }
                const int pw = std::min(TextWidth(dc, g_font.head, parts[k].first), 320);
                PlainText(dc, parts[k].first, RECT{ x, badge.top, x + pw, badge.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, parts[k].second);
                x += pw;
            }
            PlainText(dc, L"|", RECT{ x, badge.top, x + sep, badge.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kMuted);
            x += sep;
            PaintMusicControl(dc, x, badge.top + 2);
        }
        // The footer's line (the concept's "BUILD CLIENT : STABLE"), then the menu music.
        {
            std::wstring line = L"Release Alpha Test  \x2022  Engine " VI_VERSION_WSTR L"  \x2022  MP " VI_MP_VERSION_WSTR;
            CharUpperBuffW(line.data(), static_cast<DWORD>(line.size()));
            const int cy = client.bottom - 22 - 20;
            SelectObject(dc, g_font.tiny);
            const int lw = TextWidth(dc, g_font.tiny, line);
            PlainText(dc, line, RECT{ left, cy - 12, left + lw + 4, cy + 12 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);
            PaintDownload(dc);
        }
    }

    // A small statistic: a square of the accent with its icon, then its name and value.
    // The Discord name as shown: hidden in streamer mode (Settings).
    std::wstring ShownDiscordName() { return g_streamer ? std::wstring(T(L"Hidden (streamer mode)", L"Masqué (mode streamer)")) : g_discordName; }

    // A statistic's square (its icon or picture), inside the tile's line so a picture never goes past it.
    RECT StatSquare(const RECT& r) { return RECT{ r.left + 1, r.top + 1, r.left + (r.bottom - r.top) - 1, r.bottom - 1 }; }

    void StatTile(HDC dc, const RECT& r, const wchar_t* icon, const std::wstring& label, const std::wstring& value, COLORREF valueColour = kWhite)
    {
        // See-through: only a faint veil and a thin line; the square (icon or picture) is the only solid part.
        FillBox(dc, r, 0, kPanel, 40);
        BoxOutline(dc, r, 0, kWhite, 40, 1);
        const RECT sq = StatSquare(r);
        BoxShape(dc, sq, 0, kPink, kPurple, 240, 240, true);
        SelectObject(dc, g_font.icon);
        PlainText(dc, icon, sq, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
        Label(dc, label, RECT{ sq.right + 14, r.top + 8, r.right - 12, r.top + 28 });
        SelectObject(dc, g_font.bold);
        PlainText(dc, value, RECT{ sq.right + 14, r.top + 28, r.right - 12, r.bottom - 6 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, valueColour);
    }

    // --- VIMP: profile (the in-game name, the picture) -----------------------------------------
    int g_accFocus = 0;   // 0 the name, 1 choose a picture, 2 Discord's picture
    RECT g_accPicture{}, g_accField{}, g_accButtons[2]{}, g_accSave{};
    Anim g_accAnim[2];

    // --- VIMP: achievements (this PC: Content\config\vimp_stats.txt) -------------------------
    // Generic ones, unlocked by playing: servers joined, time in VIMP, hosting, friends.
    struct Stats { int joins = 0, hosted = 0; double minutes = 0; std::set<std::string> servers; bool loaded = false; } g_stats;

    void LoadStats()
    {
        if (g_stats.loaded)
            return;
        g_stats.loaded = true;
        std::ifstream in(ConfigFile(L"vimp_stats.txt"), std::ios::binary);
        for (std::string line; std::getline(in, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.rfind("joins=", 0) == 0) g_stats.joins = atoi(line.c_str() + 6);
            else if (line.rfind("hosted=", 0) == 0) g_stats.hosted = atoi(line.c_str() + 7);
            else if (line.rfind("minutes=", 0) == 0) g_stats.minutes = atof(line.c_str() + 8);
            else if (line.rfind("server=", 0) == 0) g_stats.servers.insert(line.substr(7));
        }
    }

    void SaveStats()
    {
        std::ofstream out(ConfigFile(L"vimp_stats.txt"), std::ios::binary | std::ios::trunc);
        out << "joins=" << g_stats.joins << "\nhosted=" << g_stats.hosted << "\nminutes=" << static_cast<long long>(g_stats.minutes) << "\n";
        for (const std::string& sv : g_stats.servers)
            out << "server=" << sv << "\n";
    }

    void StatJoin(const std::wstring& address)
    {
        LoadStats();
        ++g_stats.joins;
        g_stats.servers.insert(Narrow(address));
        SaveStats();
    }
    void StatHost()
    {
        LoadStats();
        ++g_stats.hosted;
        SaveStats();
    }
    // A minute in the game (VIMP's game running), from the launcher's timer.
    void StatMinute()
    {
        LoadStats();
        g_stats.minutes += 1;
        SaveStats();
    }

    struct Achievement { const wchar_t* en; const wchar_t* fr; const wchar_t* aboutEn; const wchar_t* aboutFr; double have, need; const wchar_t* icon = L"\xE735"; };

    std::vector<Achievement> Achievements()
    {
        LoadStats();
        const double servers = static_cast<double>(g_stats.servers.size()), hours = g_stats.minutes / 60.0, friends = static_cast<double>(g_friends.size());
        return {
            // Each with its own small icon (Segoe MDL2), no stars everywhere; no "Host" any more (servers are
            // hosted with the dedicated server, not from VIMP).
            { L"First steps", L"Premiers pas", L"Join a server", L"Rejoindre un serveur", servers, 1, L"\xE768" },
            { L"Explorer", L"Explorateur", L"Join 10 different servers", L"Rejoindre 10 serveurs différents", servers, 10, L"\xE909" },
            { L"Globetrotter", L"Globe-trotteur", L"Join 25 different servers", L"Rejoindre 25 serveurs différents", servers, 25, L"\xE707" },
            { L"Regular", L"Habitué", L"Join servers 50 times", L"Rejoindre des serveurs 50 fois", static_cast<double>(g_stats.joins), 50, L"\xE8EE" },
            { L"Getting started", L"Mise en route", L"Play 1 hour", L"Jouer 1 heure", hours, 1, L"\xE916" },
            { L"Veteran", L"Vétéran", L"Play 10 hours", L"Jouer 10 heures", hours, 10, L"\xE823" },
            { L"Legend", L"Légende", L"Play 100 hours", L"Jouer 100 heures", hours, 100, L"\xE945" },
            { L"Linked up", L"Connecté", L"Link your Discord account", L"Lier son compte Discord", g_discordName.empty() ? 0.0 : 1.0, 1, L"\xE71B" },
            { L"Social", L"Sociable", L"Have 5 friends", L"Avoir 5 amis", friends, 5, L"\xE8FA" },
            { L"Popular", L"Populaire", L"Have 20 friends", L"Avoir 20 amis", friends, 20, L"\xE716" },
        };
    }

    // Under the profile: the achievements as tiles, unlocked ones in colour, the others with their progress.
    // More than fits (a small window): they scroll (wheel), with a scroll bar.
    int g_achScroll = 0, g_achMax = 0;
    RECT g_achArea{};
    void PaintAchievements(HDC dc, int top)
    {
        const std::vector<Achievement> list = Achievements();
        int unlocked = 0;
        for (const Achievement& a : list)
            unlocked += a.have >= a.need ? 1 : 0;
        Rule(dc, g_serverList.left + 10, g_serverList.right - 10, top, 26);
        Label(dc, T(L"Achievements", L"Succès"), RECT{ g_serverList.left + 24, top + 12, g_serverList.right - 24, top + 32 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        Label(dc, std::to_wstring(unlocked) + L" / " + std::to_wstring(list.size()), RECT{ g_serverList.left + 24, top + 12, g_serverList.right - 24, top + 32 },
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        const int cols = 3, gap = 12, left = g_serverList.left + 20, width = g_serverList.right - 34 - left;
        const int w = (width - gap * (cols - 1)) / cols, h = 56;
        g_achArea = RECT{ g_serverList.left + 10, top + 40, g_serverList.right - 10, g_serverList.bottom - 10 };
        const int rowsTotal = (static_cast<int>(list.size()) + cols - 1) / cols;
        g_achMax = std::max(0, rowsTotal * (h + gap) - gap - static_cast<int>(g_achArea.bottom - g_achArea.top - 4));
        g_achScroll = std::clamp(g_achScroll, 0, g_achMax);
        if (g_achMax > 0)
        {
            const RECT track{ g_serverList.right - 18, g_achArea.top, g_serverList.right - 14, g_achArea.bottom };
            FillBox(dc, track, 0, kWhite, 22);
            const int th = track.bottom - track.top, view = g_achArea.bottom - g_achArea.top;
            const int hh = std::max(30, th * view / (view + g_achMax)), y = track.top + (th - hh) * g_achScroll / g_achMax;
            FillBox(dc, RECT{ track.left, y, track.right, y + hh }, 0, kWhite, 120);
        }
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, g_achArea.left, g_achArea.top, g_achArea.right, g_achArea.bottom);
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            const Achievement& a = list[i];
            const int x = left + static_cast<int>(i % cols) * (w + gap), y = top + 44 - g_achScroll + static_cast<int>(i / cols) * (h + gap);
            if (y > g_achArea.bottom || y + h < g_achArea.top)
                continue;
            const RECT r{ x, y, x + w, y + h };
            const bool done = a.have >= a.need;
            if (done)
                BoxShape(dc, r, 0, kPink, kPurple, 200, 200);
            else
                FillBox(dc, r, 0, kWhite, 14);
            BoxOutline(dc, r, 0, kWhite, static_cast<BYTE>(done ? 90 : 30), 1);
            SelectObject(dc, g_font.icon);
            PlainText(dc, done ? L"\xE735" : L"\xE72E", RECT{ r.left + 10, r.top, r.left + 40, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, done ? kWhite : kMuted);
            SelectObject(dc, g_font.bold);
            PlainText(dc, T(a.en, a.fr), RECT{ r.left + 48, r.top + 10, r.right - 10, r.top + 32 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, done ? kWhite : kText);
            SelectObject(dc, g_font.normal);
            std::wstring sub = T(a.aboutEn, a.aboutFr);
            if (!done)
            {
                wchar_t p[48];
                swprintf_s(p, L"  (%d / %d)", static_cast<int>(a.have), static_cast<int>(a.need));
                sub += p;
            }
            PlainText(dc, sub, RECT{ r.left + 48, r.top + 32, r.right - 10, r.bottom - 8 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, done ? kWhite : kMuted);
        }
        RestoreDC(dc, saved);
    }

    // --- VIMP: friends ----------------------------------------------------------------------
    std::wstring g_friendInput;        // a Discord id to add
    int g_friendFocus = 0;             // 0..n-1 friends, n the id field, n+1 Add, n+2 Refresh, n+3 Copy my id
    int g_friendScroll = 0;            // the first friend shown (more friends than rows: a scroll bar)
    RECT g_friendField{}, g_friendButtons[3]{};
    Anim g_friendAnim[3];
    std::vector<RECT> g_friendJoin, g_friendRemove;   // per friend (empty rect: none)
    std::vector<std::pair<RECT, std::wstring>> g_lobbyAdd;   // the lobby's "+ friend" squares, by player

    // --- VIMP: Home (1.3.0, the concept): four cards, profile, statistics, friends, play ----------
    RECT g_homeCards[4]{}, g_homeLinks[2]{};   // links: 0 Add friend (Friends page), 1 Edit profile (Profile page)

    // A player's picture in a circle (the concept's round avatars), a thin ring around it.
    void RoundAvatar(HDC dc, const RECT& r, const std::wstring& name, const std::string& id = {})
    {
        const int saved = ClipRounded(dc, r, 100000);
        Avatar(dc, r, name, id);
        RestoreDC(dc, saved);
        BoxOutline(dc, r, (r.right - r.left) / 2.0f, kWhite, 80, 1);
    }

    // A status dot on the lower right of a round picture: green on a server, blue on Discord, grey.
    void StatusDot(HDC dc, const RECT& pic, COLORREF colour)
    {
        const int d = std::max(10, static_cast<int>(pic.right - pic.left) / 4);
        const RECT dot{ pic.right - d, pic.bottom - d, pic.right, pic.bottom };
        FillBox(dc, RECT{ dot.left - 2, dot.top - 2, dot.right + 2, dot.bottom + 2 }, (d + 4) / 2.0f, RGB(30, 12, 40), 255);
        FillBox(dc, dot, d / 2.0f, colour, 255);
    }

    // A card of Home: the card and its title (condensed capitals over the pink line). Returns its inside.
    RECT HomeCard(HDC dc, const RECT& r, const std::wstring& title)
    {
        Panel(dc, r);
        SectionTitle(dc, title, RECT{ r.left + 22, r.top + 20, r.right - 22, r.top + 40 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        return RECT{ r.left + 22, r.top + 62, r.right - 22, r.bottom - 20 };
    }

    // A small outlined link button in a card ("+ ADD FRIEND", "EDIT PROFILE").
    void HomeLink(HDC dc, const RECT& r, const std::wstring& text)
    {
        const bool hot = PtInRect(&r, g_mouse) != 0;
        std::wstring up = text;
        CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
        FillBox(dc, r, 5, hot ? RGB(255, 255, 255) : kTabOff, static_cast<BYTE>(hot ? 245 : 170));
        BoxOutline(dc, r, 5, kWhite, static_cast<BYTE>(hot ? 0 : 110), 1);
        SelectObject(dc, g_font.head);
        PlainText(dc, up, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, hot ? kTabOnText : kWhite);
    }

    int FriendsOnline()
    {
        int online = 0;
        for (const Friend& f : g_friends)
            online += FriendSeen(f.id) || f.online ? 1 : 0;
        return online;
    }

    // Shared by Home, Profile and Friends (1.3.0, the concept "Player profile / Profile & friends").
    std::wstring PlaytimeText()
    {
        LoadStats();
        const long long m = static_cast<long long>(g_stats.minutes);
        return std::to_wstring(m / 60) + L"h " + (m % 60 < 10 ? L"0" : L"") + std::to_wstring(m % 60) + L"m";
    }
    int AchievementsUnlocked(const std::vector<Achievement>& ach, std::wstring* rank = nullptr)
    {
        int unlocked = 0;
        for (const Achievement& a : ach)
            if (a.have >= a.need)
            {
                ++unlocked;
                if (rank)
                    *rank = T(a.en, a.fr);
            }
        return unlocked;
    }
    bool PlayerOnline() { return InLobby() || (!g_discordName.empty() && g_masterState == 1); }

    // A line with a plain white icon before it (the concept's Discord card).
    void IconLine(HDC dc, int x, int y, int right, const wchar_t* icon, const std::wstring& text, COLORREF colour = kText, HFONT font = nullptr)
    {
        SelectObject(dc, g_font.icon);
        PlainText(dc, icon, RECT{ x, y, x + 24, y + 26 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
        SelectObject(dc, font ? font : g_font.normal);
        PlainText(dc, text, RECT{ x + 34, y, right, y + 26 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, colour);
    }

    std::vector<int> FriendOrder();

    // The profile picture's bubble (Social page): a click on the picture opens it right there, like a
    // social network's: choose a picture, or use the Discord one (was two buttons at the bottom right).
    RECT g_profilePic{}, g_picBubbleRows[2]{};
    bool g_picBubble = false;
    void PaintPicBubble(HDC dc)
    {
        g_picBubbleRows[0] = g_picBubbleRows[1] = {};
        if (!g_picBubble || g_profilePic.right <= g_profilePic.left)
            return;
        const int w = 270, rowH = 40;
        const RECT box{ g_profilePic.left, g_profilePic.bottom + 12, g_profilePic.left + w, g_profilePic.bottom + 12 + 2 * rowH + 12 };
        // The little point toward the picture, then the bubble.
        const int cx = (g_profilePic.left + g_profilePic.right) / 2;
        for (int k = 0; k < 8; ++k)
            FillBox(dc, RECT{ cx - k, box.top - 8 + k, cx + k + 1, box.top - 7 + k }, 0, RGB(44, 16, 54), 250);
        FillBox(dc, box, 10, RGB(44, 16, 54), 250);
        BoxOutline(dc, box, 10, kWhite, 50, 1);
        const wchar_t* icons[2] = { L"\xEB9F", L"\xE7FC" };
        const wchar_t* labels[2] = { T(L"Choose a picture", L"Choisir une image"), T(L"Use my Discord picture", L"Utiliser ma photo Discord") };
        for (int k = 0; k < 2; ++k)
        {
            const RECT r{ box.left + 6, box.top + 6 + k * rowH, box.right - 6, box.top + 6 + (k + 1) * rowH };
            g_picBubbleRows[k] = r;
            const bool hot = PtInRect(&r, g_mouse) != 0;
            if (hot)
                FillBox(dc, r, 7, RGB(255, 255, 255), 245);
            SelectObject(dc, g_font.icon);
            PlainText(dc, icons[k], RECT{ r.left + 8, r.top, r.left + 36, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, hot ? kTabOnText : kWhite);
            SelectObject(dc, g_font.normal);
            PlainText(dc, labels[k], RECT{ r.left + 44, r.top, r.right - 8, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, hot ? kTabOnText : kWhite);
        }
    }

    // Player profile (the concept): the round picture with its status dot, the name, rank and playtime,
    // then the achievements as the concept's XP bar (its count right-aligned above it).
    // edit (Profile page): the name is the field (g_accField).
    void CardProfile(HDC dc, const RECT& card, bool edit)
    {
        const RECT b = HomeCard(dc, card, T(L"Player profile", L"Profil du joueur"));
        const std::vector<Achievement> ach = Achievements();
        std::wstring rank = T(L"Newcomer", L"Nouveau");
        const int unlocked = AchievementsUnlocked(ach, &rank);
        const int barY = static_cast<int>(card.bottom) - 16;
        const int size = std::clamp(barY - 30 - static_cast<int>(b.top) + 4, 48, 80);
        const RECT pic{ b.left, b.top - 4, b.left + size, b.top - 4 + size };
        g_profilePic = pic;
        RoundAvatar(dc, pic, g_playerName, g_discordId);
        if (PtInRect(&pic, g_mouse) || g_picBubble)
        {
            // Hover / bubble open: a pencil on the picture (click it to change it).
            const RECT pen{ pic.right - 26, pic.top, pic.right, pic.top + 26 };
            FillBox(dc, pen, 13, RGB(30, 12, 40), 235);
            SelectObject(dc, g_font.icon);
            PlainText(dc, L"\xE70F", pen, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
        }
        StatusDot(dc, pic, PlayerOnline() ? RGB(80, 220, 130) : RGB(110, 100, 125));
        const int x = pic.right + 20;
        g_accSave = {};
        if (edit)
        {
            g_accField = RECT{ x - 8, b.top - 4, std::min<int>(b.right, x + 360), b.top + 26 };
            const bool focus = g_accFocus == 0;
            if (focus)
                Field(dc, g_accField, true);
            else if (PtInRect(&g_accField, g_mouse))
                FillBox(dc, g_accField, 4, kWhite, 22);
            // The check at the field's right end: saves the name (Enter too), back to Social (2026-12-16).
            g_accSave = RECT{ g_accField.right + 8, g_accField.top, g_accField.right + 8 + 34, g_accField.bottom };
            const bool sh = PtInRect(&g_accSave, g_mouse) != 0;
            FillBox(dc, g_accSave, 6, sh ? RGB(64, 224, 255) : RGB(14, 22, 36), 240);
            BoxOutline(dc, g_accSave, 6, RGB(64, 224, 255), 220, 1.2f);
            SelectObject(dc, g_font.iconCompact);
            PlainText(dc, L"\xE73E", g_accSave, DT_CENTER | DT_VCENTER | DT_SINGLELINE, sh ? RGB(8, 24, 40) : RGB(150, 238, 255));
        }
        const std::wstring name = edit && g_accFocus == 0 ? NameWithCaret((GetTickCount64() / 500) % 2 == 0) : g_playerName;
        SelectObject(dc, g_font.big);
        PlainText(dc, name, RECT{ x, b.top - 4, edit ? g_accField.right - 8 : b.right - 150, b.top + 26 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, kWhite);
        if (edit && g_accFocus != 0)
        {
            const int nw = std::min(TextWidth(dc, g_font.big, name), static_cast<int>(b.right - 150 - x));
            SelectObject(dc, g_font.icon);
            PlainText(dc, L"\xE70F", RECT{ x + nw + 10, b.top - 4, x + nw + 34, b.top + 26 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);   // pencil
        }
        SelectObject(dc, g_font.normal);
        PlainText(dc, Spaced(T(L"Rank: ", L"Rang : ")) + rank + L"  \x2022  " + (g_discordName.empty() ? std::wstring(T(L"Discord not linked", L"Discord non lié")) : ShownDiscordName()),
                  RECT{ x, b.top + 26, b.right, b.top + 48 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
        PlainText(dc, Spaced(T(L"Playtime: ", L"Temps de jeu : ")) + PlaytimeText(), RECT{ x, b.top + 48, b.right, b.top + 70 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
        // The bar: its count right-aligned over its right end, then the bar itself, full width.
        std::wstring count = std::wstring(T(L"Achievements ", L"Succès ")) + std::to_wstring(unlocked) + L" / " + std::to_wstring(ach.size());
        SelectObject(dc, g_font.normal);
        PlainText(dc, count, RECT{ b.left, barY - 26, b.right, barY - 4 }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, kMuted);
        const RECT bar{ b.left, barY, b.right, barY + 10 };
        FillBox(dc, bar, 5, kWhite, 40);
        const int fill = ach.empty() ? 0 : static_cast<int>((bar.right - bar.left) * unlocked / static_cast<int>(ach.size()));
        if (fill > 10)   // the mockup's bar: cyan into hot pink
            BoxShape(dc, RECT{ bar.left, bar.top, bar.left + fill, bar.bottom }, 5, RGB(90, 210, 255), RGB(255, 70, 160), 250, 250);
    }

    // Player stats (the concept): three lines, two columns: a white icon, then "Name: value" in white.
    void CardStats(HDC dc, const RECT& card)
    {
        const RECT b = HomeCard(dc, card, T(L"Player stats", L"Statistiques de jeu"));
        LoadStats();
        int live = 0;
        for (const ServerRow& s : g_servers)
            live += s.live ? 1 : 0;
        const std::vector<Achievement> ach = Achievements();
        const int unlocked = AchievementsUnlocked(ach);
        const std::pair<const wchar_t*, std::pair<std::wstring, std::wstring>> stats[6] = {
            { L"\xE774", { Spaced(T(L"Servers online: ", L"Serveurs en ligne : ")), std::to_wstring(live) + L" / " + std::to_wstring(g_servers.size()) } },
            { L"\xE768", { Spaced(T(L"Servers joined: ", L"Serveurs rejoints : ")), std::to_wstring(g_stats.servers.size()) } },
            { L"\xE916", { Spaced(T(L"Playtime: ", L"Temps de jeu : ")), PlaytimeText() } },
            { L"\xE8EE", { Spaced(T(L"Times joined: ", L"Connexions : ")), std::to_wstring(g_stats.joins) } },
            { L"\xE716", { Spaced(T(L"Friends online: ", L"Amis en ligne : ")), std::to_wstring(FriendsOnline()) + L" / " + std::to_wstring(g_friends.size()) } },
            { L"\xE735", { Spaced(T(L"Achievements: ", L"Succès débloqués : ")), std::to_wstring(unlocked) + L" / " + std::to_wstring(ach.size()) +
                                                                      (ach.empty() ? std::wstring() : L" (" + std::to_wstring(100 * unlocked / static_cast<int>(ach.size())) + L"%)") } },
        };
        // Three compact lines (the 2026-12-16 mockup: every stat visible, no cut third line).
        const int colW = (b.right - b.left - 20) / 2, rowH = std::clamp(static_cast<int>(card.bottom - 10 - (b.top - 14)) / 3, 22, 34);
        for (int k = 0; k < 6; ++k)
        {
            const int x = b.left + (k % 2) * (colW + 20), y = b.top - 14 + (k / 2) * rowH;
            if (y + 22 > card.bottom - 6)
                break;
            SelectObject(dc, g_font.iconCompact);
            PlainText(dc, stats[k].first, RECT{ x, y, x + 22, y + rowH }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kText);
            SelectObject(dc, g_font.light);
            PlainText(dc, stats[k].second.first + stats[k].second.second, RECT{ x + 30, y, x + colW, y + rowH }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        }
    }

    // Discord integration (the concept): the account, what the player does, the friends online with
    // their pictures, the link's state. The caller places its two buttons at the bottom.
    void CardDiscord(HDC dc, const RECT& card)
    {
        const RECT b = HomeCard(dc, card, T(L"Discord integration", L"Intégration Discord"));
        // Discord's mark at the right of the title: a blurple square with a pad, then the name.
        {
            // The mockup: one blurple pill, the pad then "Discord" in white.
            const COLORREF blurple = RGB(88, 101, 242);
            const int nw = TextWidth(dc, g_font.light, L"Discord");
            const RECT pill{ card.right - 22 - nw - 42, card.top + 16, card.right - 22, card.top + 40 };
            FillBox(dc, pill, 5, blurple, 255);
            SelectObject(dc, g_font.iconCompact);
            PlainText(dc, L"\xE7FC", RECT{ pill.left + 8, pill.top, pill.left + 30, pill.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
            SelectObject(dc, g_font.light);
            PlainText(dc, L"Discord", RECT{ pill.left + 32, pill.top, pill.right - 8, pill.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kWhite);
        }
        const bool linked = !g_discordName.empty();
        const int last = static_cast<int>(card.bottom) - 50;
        int y = b.top - 16;   // compact lines (the mockup shows all five above the buttons)
        // Lower when the card has room: all five lines take 144, what is left is shared above and below.
        y += std::clamp((last - y - 144) / 2, 0, 14);
        const auto room = [&](int h) { return y + h <= last; };
        // The account, a green dot when linked.
        {
            SelectObject(dc, g_font.iconCompact);
            PlainText(dc, L"\xE77B", RECT{ b.left, y, b.left + 22, y + 22 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kText);
            const std::wstring who = linked ? ShownDiscordName() : std::wstring(T(L"Not linked", L"Non lié"));
            SelectObject(dc, g_font.light);
            PlainText(dc, who, RECT{ b.left + 30, y, b.right - 20, y + 22 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
            if (linked)
            {
                const int w = std::min(TextWidth(dc, g_font.light, who), static_cast<int>(b.right - b.left) - 70);
                FillBox(dc, RECT{ b.left + 30 + w + 8, y + 7, b.left + 30 + w + 16, y + 15 }, 4, RGB(80, 220, 130), 255);
            }
            y += 30;
        }
        const auto line = [&](const wchar_t* icon, const std::wstring& text, COLORREF colour)
        {
            SelectObject(dc, g_font.iconCompact);
            PlainText(dc, icon, RECT{ b.left, y, b.left + 22, y + 22 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kText);
            SelectObject(dc, g_font.light);
            PlainText(dc, text, RECT{ b.left + 30, y, b.right, y + 22 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, colour);
            y += 30;
        };
        if (room(22))
            line(L"\xE7FC", InLobby() ? T(L"Playing on ", L"Joue sur ") + g_lobbyName : std::wstring(T(L"In VIMP-Browser (menus)", L"Dans VIMP-Browser (menus)")), kWhite);
        if (room(22))
            line(L"\xE716", Spaced(T(L"Friends online: ", L"Amis en ligne : ")) + std::to_wstring(FriendsOnline()) + L" / " + std::to_wstring(g_friends.size()), kWhite);
        // The online friends' pictures in a row (the concept's voice channel).
        {
            int x = b.left + 34, shown = 0;
            for (const int i : FriendOrder())
            {
                const Friend& f = g_friends[i];
                if (!(FriendSeen(f.id) || f.online) || x + 26 > b.right || !room(30))
                    break;
                RoundAvatar(dc, RECT{ x, y, x + 26, y + 26 }, f.name, f.id);
                x += 32;
                ++shown;
            }
            if (shown)
                y += 32;
        }
        if (room(22))
            line(L"\xE946", linked ? T(L"Status: Connected  \x2022  Friends and servers synced", L"Statut : connecté  \x2022  amis et serveurs synchronisés")
                                   : T(L"Status: Not connected", L"Statut : non connecté"),
                 linked ? kWhite : kMuted);
    }

    // A friend's row (the concept): round picture with its status dot, name, where they are; the
    // focused one white fading out, with Join as an icon; remove (x) on the row under the mouse.
    void FriendRow(HDC dc, const RECT& r, const Friend& f, int index, bool focus, bool interactive)
    {
        const Seen* seen = FriendSeen(f.id);
        const bool hot = PtInRect(&r, g_mouse) != 0;
        const bool lit = focus || (!interactive && hot);
        if (lit)
        {
            // One fade over the whole row (two halves left a visible seam in the middle).
            FillBox(dc, r, 0, RGB(255, 255, 255), 245);
            BlendGradient(dc, RECT{ (r.left + r.right) / 2, r.top, r.right, r.bottom }, RGB(214, 190, 228), RGB(214, 190, 228), 0, 200);
        }
        else
            BlendRect(dc, RECT{ r.left + 16, r.bottom, r.right - 16, r.bottom + 1 }, kWhite, 34);
        // Compact two-line rows (the 2026-12-16 mockup: eleven friends in the card).
        const int cy = (r.top + r.bottom) / 2;
        const RECT pic{ r.left + 14, cy - 15, r.left + 44, cy + 15 };
        RoundAvatar(dc, pic, f.name, f.id);
        StatusDot(dc, pic, seen ? RGB(80, 220, 130) : f.online ? RGB(90, 160, 240) : RGB(110, 100, 125));
        SelectObject(dc, g_font.light);
        SelectObject(dc, g_font.normal);
        PlainText(dc, f.name, RECT{ pic.right + 12, r.top + 1, r.right - 110, cy + 1 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, lit ? kTabOnText : kWhite);
        const std::wstring where = seen ? T(L"In game - ", L"En jeu - ") + seen->server
                                 : f.online ? L"Discord: " + (!f.status.empty() ? f.status : std::wstring(T(L"Online", L"En ligne")))
                                            : std::wstring(T(L"Offline", L"Hors ligne"));
        SelectObject(dc, g_font.light);
        PlainText(dc, where, RECT{ pic.right + 12, cy, r.right - 110, r.bottom - 1 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, lit ? RGB(95, 80, 105) : kMuted);
        if (!interactive)
            return;
        // Join: the sign-in arrow at the right end (when they are on a server we know).
        if ((seen && !seen->address.empty()) || !f.server.empty())
        {
            const RECT join{ r.right - 50, cy - 13, r.right - 20, cy + 13 };
            g_friendJoin[index] = join;
            const bool jh = PtInRect(&join, g_mouse) != 0;
            if (jh)
                FillBox(dc, join, 6, lit ? RGB(30, 18, 40) : kWhite, 40);
            SelectObject(dc, g_font.icon);
            PlainText(dc, L"\xE8AD", join, DT_CENTER | DT_VCENTER | DT_SINGLELINE, lit ? kTabOnText : kWhite);
        }
        if (!f.discord && (hot || focus))   // Discord's own friends are removed on Discord
        {
            const RECT rm{ r.right - 88, cy - 12, r.right - 62, cy + 12 };
            g_friendRemove[index] = rm;
            const bool rh = PtInRect(&rm, g_mouse) != 0;
            FillBox(dc, rm, 6, rh ? RGB(200, 60, 90) : (lit ? RGB(30, 18, 40) : kWhite), static_cast<BYTE>(rh ? 220 : 30));
            SelectObject(dc, g_font.iconCompact);
            PlainText(dc, L"\xE711", rm, DT_CENTER | DT_VCENTER | DT_SINGLELINE, rh ? kWhite : lit ? kTabOnText : kMuted);
        }
    }

    std::vector<int> FriendOrder()
    {
        std::vector<int> order(g_friends.size());
        for (std::size_t i = 0; i < order.size(); ++i)
            order[i] = static_cast<int>(i);
        const auto rank = [](const Friend& f) { return FriendSeen(f.id) ? 2 : f.online ? 1 : 0; };
        std::stable_sort(order.begin(), order.end(), [&](int a, int c) { return rank(g_friends[a]) > rank(g_friends[c]); });
        return order;
    }

    // The friends list's rows (Profile and Friends pages): set in Layout.
    RECT g_friendList{};
    constexpr int kFriendRowH = 40;
    RECT FriendRect(int i)
    {
        const int y = g_friendList.top + i * kFriendRowH;
        return RECT{ g_friendList.left, y, g_friendList.right, y + kFriendRowH };
    }
    int VisibleFriends() { return std::max(0, static_cast<int>(g_friendList.bottom - g_friendList.top) / kFriendRowH); }

    // The achievements as a card (Social page, under Discord integration): two columns, each a small
    // icon in a rounded square (pink when unlocked), the name, and its progress or "Unlocked".
    RECT g_dashAch{};
    void CardAchievements(HDC dc, const RECT& card)
    {
        if (card.bottom - card.top < 90)
            return;
        const std::vector<Achievement> list = Achievements();
        const int unlocked = AchievementsUnlocked(list);
        const RECT b = HomeCard(dc, card, T(L"Achievements", L"Succès"));
        SelectObject(dc, g_font.normal);
        PlainText(dc, std::to_wstring(unlocked) + L" / " + std::to_wstring(list.size()), RECT{ card.left + 22, card.top + 18, card.right - 22, card.top + 42 },
                  DT_RIGHT | DT_VCENTER | DT_SINGLELINE, kMuted);
        // Rows as tall as the card allows (the icons grow with them, 2026-12-16), all ten shown.
        const int rows = (static_cast<int>(list.size()) + 1) / 2;
        const int gap = 14, colW = (b.right - b.left - gap) / 2;
        const int rowH = std::clamp(static_cast<int>(card.bottom - 8 - (b.top - 14)) / std::max(1, rows), 32, 60);
        const int iconS = std::clamp(rowH - 12, 24, 44);
        g_achArea = RECT{b.left, b.top-14, b.right, card.bottom-8};
        const int view = g_achArea.bottom-g_achArea.top;
        g_achMax = std::max(0,rows*rowH-view);
        g_achScroll = std::clamp(g_achScroll,0,g_achMax);
        BrowserScrollBar(dc,card.right-14,g_achArea.top,g_achArea.bottom,g_achScroll,g_achMax,view);
        const int clip = SaveDC(dc);
        IntersectClipRect(dc,g_achArea.left,g_achArea.top,g_achArea.right,g_achArea.bottom);
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            const int col = static_cast<int>(i) / rows, row = static_cast<int>(i) % rows;
            if (col > 1)
                break;
            const Achievement& a = list[i];
            const bool done = a.have >= a.need;
            const int x = b.left + col * (colW + gap), y = b.top - 14 + row * rowH - g_achScroll;
            const RECT icon{ x, y + (rowH - iconS) / 2, x + iconS, y + (rowH - iconS) / 2 + iconS };
            if (done)
                BoxShape(dc, icon, 8, kPink, kPurple, 230, 230);
            else
            {
                FillBox(dc, icon, 8, kWhite, 14);
                BoxOutline(dc, icon, 8, kWhite, 40, 1);
            }
            SelectObject(dc, iconS >= 34 ? g_font.iconBig : iconS >= 28 ? g_font.icon : g_font.iconCompact);
            PlainText(dc, a.icon, icon, DT_CENTER | DT_VCENTER | DT_SINGLELINE, done ? kWhite : kMuted);
            const int my = y + rowH / 2;
            SelectObject(dc, g_font.normal);
            PlainText(dc, T(a.en, a.fr), RECT{ icon.right + 10, my - 19, x + colW, my }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, done ? kWhite : kText);
            std::wstring sub = T(a.aboutEn, a.aboutFr);
            if (done)
                sub = T(L"Unlocked", L"Débloqué");
            else
            {
                wchar_t p[48];
                swprintf_s(p, L"  %d / %d", static_cast<int>(std::min(a.have, a.need)), static_cast<int>(a.need));
                sub += p;
            }
            SelectObject(dc, g_font.light);
            PlainText(dc, sub, RECT{ icon.right + 10, my, x + colW, my + 18 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
        }
        RestoreDC(dc,clip);
    }

    // The Profile / Friends page (the concept "Player profile"): profile and friends on the left, stats
    // and Discord on the right. friendsPage: the list, "+ Add friend" (the list's last row, where the
    // Discord id is typed), Refresh and Copy my id work here, Edit profile opens the Profile page; on the
    // Profile page the name and the picture buttons work instead.
    RECT g_dashCards[4]{};   // 0 profile, 1 friends, 2 stats, 3 Discord (Layout)
    void PaintDashboard(HDC dc, bool friendsPage)
    {
        CardProfile(dc, g_dashCards[0], !friendsPage);
        g_homeLinks[1] = {};
        if (friendsPage)
        {
            const std::wstring edit = T(L"Edit profile", L"Modifier le profil");
            const int ew = PillWidth(dc, edit);
            g_homeLinks[1] = RECT{ g_dashCards[0].right - 22 - ew, g_dashCards[0].top + 14, g_dashCards[0].right - 22, g_dashCards[0].top + 42 };
            HomeLink(dc, g_homeLinks[1], edit);
        }
        CardStats(dc, g_dashCards[2]);
        CardDiscord(dc, g_dashCards[3]);
        CardAchievements(dc, g_dashAch);
        // Friends list: its rows, then "+ Add friend" as the last row.
        const RECT& fc = g_dashCards[1];
        const int online = FriendsOnline();
        HomeCard(dc, fc, T(L"Friends list", L"Liste d'amis") + std::wstring(L" (") + std::to_wstring(online) + T(L" online)", L" en ligne)"));
        const std::vector<int> order = FriendOrder();
        g_friendJoin.assign(g_friends.size(), RECT{});
        g_friendRemove.assign(g_friends.size(), RECT{});
        const int vis = std::max(1, VisibleFriends());
        g_friendScroll = std::clamp(g_friendScroll, 0, std::max(0, static_cast<int>(order.size()) - VisibleFriends()));
        const int shown = std::min(static_cast<int>(order.size()) - g_friendScroll, VisibleFriends());
        for (int k = 0; k < shown; ++k)
            FriendRow(dc, FriendRect(k), g_friends[order[k + g_friendScroll]], order[k + g_friendScroll], friendsPage && g_friendFocus == k, friendsPage);
        if (static_cast<int>(order.size()) > VisibleFriends())
        {
            const RECT track{ fc.right - 8, g_friendList.top + 4, fc.right - 4, g_friendList.bottom - 4 };
            FillBox(dc, track, 2, kWhite, 22);
            const int th = track.bottom - track.top, total = static_cast<int>(order.size());
            const int h = std::max(30, th * vis / total), y = track.top + (th - h) * g_friendScroll / std::max(1, total - vis);
            FillBox(dc, RECT{ track.left, y, track.right, y + h }, 2, kWhite, 120);
        }
        if (g_friends.empty())
        {
            RECT body{ g_friendList.left + 22, g_friendList.top + 6, g_friendList.right - 22, g_friendList.bottom };
            SelectObject(dc, g_font.normal);
            SetTextColor(dc, kMuted);
            DrawTextW(dc, T(L"No friend yet: add one with their Discord id, or your Discord friends appear here.",
                            L"Aucun ami pour l'instant : ajoutez-en un avec son ID Discord, ou vos amis Discord apparaissent ici."),
                      -1, &body, DT_LEFT | DT_WORDBREAK);
        }
        // "+ Add friend": a hairline over it, the + then the words in condensed capitals; on the Friends page
        // the row is the Discord id's field (typing shows the id, ADD at its right end).
        // (No page number: the list scrolls.)
        const RECT row = friendsPage ? g_friendField : RECT{ fc.left + 1, fc.bottom - 44, fc.right - 1, fc.bottom - 1 };
        BlendRect(dc, RECT{ row.left, row.top, row.right, row.top + 1 }, kWhite, 34);
        const bool fieldFocus = friendsPage && g_friendFocus == std::min(static_cast<int>(g_friends.size()), VisibleFriends());
        const bool rowHot = PtInRect(&row, g_mouse) != 0;
        if (fieldFocus)
            FillBox(dc, RECT{ row.left, row.top + 1, row.right, row.bottom }, 0, RGB(20, 8, 28), 150);
        else if (rowHot)
            FillBox(dc, RECT{ row.left, row.top + 1, row.right, row.bottom }, 0, kWhite, 18);
        SelectObject(dc, g_font.icon);
        PlainText(dc, L"\xE710", RECT{ row.left + 16, row.top, row.left + 42, row.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
        if (friendsPage && (fieldFocus || !g_friendInput.empty()))
        {
            std::wstring text = g_friendInput.empty() ? std::wstring(T(L"Their Discord id (17 to 20 digits), then Enter", L"Son ID Discord (17 à 20 chiffres), puis Entrée")) : g_friendInput;
            if (fieldFocus && (GetTickCount64() / 500) % 2 == 0)
                text += L"|";
            const std::wstring add = T(L"Add", L"Ajouter");
            const int aw = PillWidth(dc, add);
            g_friendButtons[0] = RECT{ row.right - 16 - aw, row.top + 8, row.right - 16, row.bottom - 8 };
            Pill(dc, g_friendButtons[0], add, true, PtInRect(&g_friendButtons[0], g_mouse) != 0 || g_friendFocus == std::min(static_cast<int>(g_friends.size()), VisibleFriends()) + 1);
            SelectObject(dc, g_font.normal);
            PlainText(dc, text, RECT{ row.left + 52, row.top, g_friendButtons[0].left - 12, row.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                      g_friendInput.empty() ? kMuted : kWhite);
        }
        else
        {
            if (friendsPage)
                g_friendButtons[0] = {};
            std::wstring add = T(L"Add a friend", L"Ajouter un ami");
            CharUpperBuffW(add.data(), static_cast<DWORD>(add.size()));
            SelectObject(dc, g_font.head);
            PlainText(dc, add, RECT{ row.left + 52, row.top, row.right - 18, row.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kWhite);
        }
        if (friendsPage)
        {
            Button(dc, g_friendButtons[1], T(L"Refresh friends", L"Actualiser les amis"), g_font.head, false, g_friendAnim[1].hover, g_friendAnim[1].press);
            Button(dc, g_friendButtons[2], T(L"Copy my Discord id", L"Copier mon ID Discord"), g_font.head, false, g_friendAnim[2].hover, g_friendAnim[2].press);
        }
        else
        {
            // Profile page: the add row opens the Friends page; the picture's two buttons in the Discord card.
            g_homeLinks[0] = row;
            const wchar_t* labels[2] = { T(L"Choose a picture", L"Choisir une image"), T(L"Use Discord's picture", L"Photo Discord") };
            for (int b = 0; b < 2; ++b)
                Button(dc, g_accButtons[b], labels[b], g_font.head, false, std::max(g_accAnim[b].hover, g_accFocus == b + 1 ? 1.0f : 0.0f), g_accAnim[b].press);
        }
    }

    void PaintFriends(HDC dc)
    {
        PaintDashboard(dc, true);
        PaintPicBubble(dc);   // last: over the friends list
    }

    // --- VIMP Home (1.3.0, the concept "Vice City Launcher") ----------------------------------------
    // The main menu on the left, "quick connect" in the middle (a world map with a light where players
    // are, the modes found, Play online), the last session and the friends online on the right.
#include "vimp_worldmap.inc"

    // The main menu's rows (Host a game is not there: a server is hosted with the dedicated server).
    constexpr int kHomeItems = 6;
    constexpr int kHomeIds[kHomeItems] = { 0, 2, 3, 4, 5, 6 };   // row -> HomeMenuText / HomeMenu id
    RECT g_homeMenu[kHomeItems]{}, g_homeModes[3]{}, g_homeMap{};
    int g_homeMode = -1;                        // the mode Play online looks for (-1 any)
    std::vector<std::wstring> g_homeModeNames;  // the modes shown (the most played first)

    const wchar_t* HomeMenuText(int i)
    {
        switch (kHomeIds[std::clamp(i, 0, kHomeItems - 1)])
        {
        case 0: return T(L"Play online", L"Jouer en ligne");
        case 2: return T(L"Solo / offline mode", L"Mode solo / hors ligne");
        case 3: return T(L"Server browser", L"Navigateur de serveurs");
        case 4: return L"Social";
        case 5: return T(L"Settings", L"Paramètres");
        default: return T(L"Quit VIMP-Browser", L"Quitter VIMP-Browser");
        }
    }
    const wchar_t* HomeMenuIcon(int i)
    {
        static const wchar_t* icons[7] = { L"\xF5B0", L"\xE968", L"\xE768", L"\xE774", L"\xE716", L"\xE713", L"\xE7E8" };
        return icons[kHomeIds[std::clamp(i, 0, kHomeItems - 1)]];
    }

    // The modes of the servers online, the most played first (three at most).
    std::vector<std::wstring> HomeModes()
    {
        std::vector<std::pair<std::wstring, int>> modes;
        for (const ServerRow& s : g_servers)
        {
            if (!s.live || s.mode.empty())
                continue;
            auto it = std::find_if(modes.begin(), modes.end(), [&](const auto& m) { return m.first == s.mode; });
            if (it == modes.end())
                modes.push_back({ s.mode, s.players });
            else
                it->second += s.players;
        }
        std::stable_sort(modes.begin(), modes.end(), [](const auto& a, const auto& c) { return a.second > c.second; });
        std::vector<std::wstring> out;
        for (std::size_t k = 0; k < modes.size() && k < 3; ++k)
            out.push_back(modes[k].first);
        return out;
    }

    // Where the players are: one light per country (its servers online added up). A server without a
    // country is put in this PC's.
    struct MapLight { float lat = 0, lon = 0; int players = 0, servers = 0; };
    std::vector<MapLight> MapLights(int& countries)
    {
        std::vector<std::pair<std::wstring, MapLight>> by;
        const std::wstring here = LocaleCountry();
        for (const ServerRow& s : g_servers)
        {
            if (!s.live)
                continue;
            std::wstring code = s.country.empty() ? here : s.country;
            if (code == L"UK")
                code = L"GB";
            float lat = 0, lon = 0;
            if (!CountryLatLon(code, lat, lon))
                continue;
            auto it = std::find_if(by.begin(), by.end(), [&](const auto& p) { return p.first == code; });
            if (it == by.end())
            {
                by.push_back({ code, MapLight{ lat, lon, 0, 0 } });
                it = by.end() - 1;
            }
            it->second.players += s.players;
            ++it->second.servers;
        }
        countries = static_cast<int>(by.size());
        std::vector<MapLight> out;
        for (const auto& p : by)
            out.push_back(p.second);
        return out;
    }

    // The land as dots (one picture made once for a size, then blended). map: where the world was drawn.
    struct WorldDots { HBITMAP bmp = nullptr; int w = 0, h = 0; } g_worldDots;
    void DrawWorld(HDC dc, const RECT& area, RECT& map)
    {
        const int aw = area.right - area.left, ah = area.bottom - area.top;
        const float cell = std::min(aw / static_cast<float>(kWorldW), ah / static_cast<float>(kWorldH));
        const int w = static_cast<int>(cell * kWorldW), h = static_cast<int>(cell * kWorldH);
        map = {};
        if (w < 60 || h < 30)
            return;
        map = RECT{ area.left + (aw - w) / 2, area.top + (ah - h) / 2, area.left + (aw - w) / 2 + w, area.top + (ah - h) / 2 + h };
        if (!g_worldDots.bmp || g_worldDots.w != w || g_worldDots.h != h)
        {
            if (g_worldDots.bmp)
                DeleteObject(g_worldDots.bmp);
            g_worldDots = {};
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            void* bits = nullptr;
            HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!bmp)
                return;
            g_worldDots = { bmp, w, h };
            auto* px = static_cast<std::uint32_t*>(bits);
            std::fill(px, px + static_cast<std::size_t>(w) * h, 0u);
            const float r = std::max(1.0f, cell * 0.36f);
            for (int row = 0; row < kWorldH; ++row)
                for (int col = 0; col < kWorldW; ++col)
                {
                    if (!WorldLand(col, row))
                        continue;
                    const float cx = (col + 0.5f) * cell, cy = (row + 0.5f) * cell;
                    for (int y = std::max(0, static_cast<int>(cy - r - 1)); y <= std::min(h - 1, static_cast<int>(cy + r + 1)); ++y)
                        for (int x = std::max(0, static_cast<int>(cx - r - 1)); x <= std::min(w - 1, static_cast<int>(cx + r + 1)); ++x)
                        {
                            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
                            const float a = std::clamp(r + 0.5f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f) * 0.8f;
                            if (a <= 0.0f)
                                continue;
                            px[static_cast<std::size_t>(y) * w + x] = (static_cast<std::uint32_t>(a * 255.0f) << 24) | (static_cast<std::uint32_t>(196 * a) << 16) |
                                                                     (static_cast<std::uint32_t>(122 * a) << 8) | static_cast<std::uint32_t>(204 * a);
                        }
                }
        }
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, g_worldDots.bmp);
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        AlphaBlend(dc, map.left, map.top, w, h, mem, 0, 0, w, h, bf);
        SelectObject(mem, old);
        DeleteDC(mem);
    }

    // A light on the map (the concept: lights only, no numbers): a pink glow, bigger with more players,
    // a thin cyan ring and a white core.
    void MapLightAt(HDC dc, const RECT& map, const MapLight& l)
    {
        const int cx = map.left + static_cast<int>((l.lon + 180.0f) / 360.0f * (map.right - map.left));
        const int cy = map.top + static_cast<int>((kWorldLat0 - l.lat) / (kWorldLat0 - kWorldLat1) * (map.bottom - map.top));
        const int glow = std::clamp(9 + static_cast<int>(std::sqrt(static_cast<float>(std::max(1, l.players))) * 3.0f), 10, 34);
        for (int k = 5; k >= 1; --k)
        {
            const int rr = glow * k / 5;
            FillBox(dc, RECT{ cx - rr, cy - rr, cx + rr, cy + rr }, static_cast<float>(rr), RGB(255, 110, 196), static_cast<BYTE>(30 + (5 - k) * 16));
        }
        BoxOutline(dc, RECT{ cx - 9, cy - 9, cx + 9, cy + 9 }, 9.0f, RGB(120, 240, 255), 150, 1);
        FillBox(dc, RECT{ cx - 4, cy - 4, cx + 4, cy + 4 }, 4.0f, RGB(255, 244, 252), 255);
    }

    // A small dark chip with its text (the concept's "PLAYERS: 1 248", "PING: 22MS"); right: its right
    // end. Returns its left.
    int HomeChip(HDC dc, int right, int top, const std::wstring& text, COLORREF colour, COLORREF edge)
    {
        std::wstring up = Spaced(text);
        CharUpperBuffW(up.data(), static_cast<DWORD>(up.size()));
        const int w = TextWidth(dc, g_font.head, up) + 20;
        const RECT r{ right - w, top, right, top + 26 };
        FillBox(dc, r, 4, RGB(26, 10, 34), 215);
        BoxOutline(dc, r, 4, edge, 90, 1);
        SelectObject(dc, g_font.head);
        PlainText(dc, up, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, colour);
        return r.left;
    }

    // The last server joined (servers.json's first), read again every few seconds.
    const ServerRow* LastSession()
    {
        static std::vector<ServerRow> recents;
        static std::uint64_t readAt = 0;
        if (!readAt || GetTickCount64() - readAt > 3000)
        {
            recents = ReadRecents();
            readAt = GetTickCount64();
        }
        return recents.empty() ? nullptr : &recents.front();
    }

    // --- Home's other cards (2026-12-13, the user's concept) ---------------------------------------
    RECT g_homeMaster{}, g_homeMe{}, g_homeRec{}, g_homeNews{};
    RECT g_recJoin[3]{}, g_recStar[3]{}, g_recPills[3]{}, g_recPage{}, g_newsMore{};
    std::wstring g_recAddress[3];
    int g_recFilter = 0, g_recPageNo = 0, g_recPages = 1;   // 0 favorites, 1 popular, 2 lowest ping

    // The servers of the chosen filter: favorites (those of the list first, then the saved ones), the
    // most players, or the lowest ping.
    std::vector<ServerRow> RecommendedServers()
    {
        std::vector<ServerRow> out;
        if (g_recFilter == 0)
        {
            for (const auto& [address, name] : ReadFavorites())
            {
                ServerRow row;
                row.address = address;
                row.name = name;
                for (const ServerRow& s : g_servers)
                    if (s.address == address)
                        row = s;
                out.push_back(row);
            }
            return out;
        }
        for (const ServerRow& s : g_servers)
            if (s.live)
                out.push_back(s);
        if (g_recFilter == 1)
            std::stable_sort(out.begin(), out.end(), [](const ServerRow& a, const ServerRow& b) { return a.players > b.players; });
        else
            std::stable_sort(out.begin(), out.end(), [](const ServerRow& a, const ServerRow& b) {
                const int pa = a.ping.load(), pb = b.ping.load();
                return (pa < 0 ? 100000 : pa) < (pb < 0 ? 100000 : pb);
            });
        return out;
    }

    void PaintHomeRec(HDC dc, const RECT& c)
    {
        for (int k = 0; k < 3; ++k)
        {
            g_recJoin[k] = g_recStar[k] = g_recPills[k] = {};
            g_recAddress[k].clear();
        }
        g_recPage = {};
        if (c.bottom - c.top < 120)
            return;
        Panel(dc, c);
        SelectObject(dc, g_font.tab);
        std::wstring title = T(L"Recommended & favorite servers", L"Serveurs recommandés & favoris");
        CharUpperBuffW(title.data(), static_cast<DWORD>(title.size()));
        PlainText(dc, title, RECT{ c.left + 16, c.top + 10, c.right - 16, c.top + 40 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, kWhite);
        // The column names, in a thin dark strip.
        const RECT head{ c.left + 14, c.top + 46, c.right - 14, c.top + 70 };
        FillBox(dc, head, 4, RGB(20, 8, 30), 150);
        // Players and ping in fixed columns left of the Join pill (the players' text ran into the ping before).
        const int joinW = PillWidth(dc, T(L"Join", L"Rejoindre")) + 16;
        const int colPing = head.right - joinW - 64, colPlayers = colPing - 84;
        SelectObject(dc, g_font.tiny);
        std::wstring h1 = T(L"Server", L"Serveur"), h2 = T(L"Players", L"Joueurs");
        std::wstring h3 = L"Ping";
        for (std::wstring* t : { &h1, &h2, &h3 })
            CharUpperBuffW(t->data(), static_cast<DWORD>(t->size()));
        PlainText(dc, h1, RECT{ head.left + 10, head.top, colPlayers, head.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);
        PlainText(dc, h2, RECT{ colPlayers, head.top, colPing, head.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);
        PlainText(dc, h3, RECT{ colPing, head.top, head.right, head.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kMuted);
        // The rows (as many as fit, three at most), then the page and the filters.
        const std::vector<ServerRow> list = RecommendedServers();
        const int footTop = static_cast<int>(c.bottom) - 40, rowH = 36;
        const int per = std::clamp(static_cast<int>(footTop - 6 - (head.bottom + 6)) / rowH, 1, 3);
        const int pages = std::max(1, (static_cast<int>(list.size()) + per - 1) / per);
        g_recPages = pages;
        if (g_recPageNo >= pages)
            g_recPageNo = 0;   // the page counter's click goes round
        for (int k = 0; k < per; ++k)
        {
            const int i = g_recPageNo * per + k;
            if (i >= static_cast<int>(list.size()))
                break;
            const ServerRow& sv = list[i];
            const RECT r{ head.left, head.bottom + 6 + k * rowH, head.right, head.bottom + 6 + k * rowH + rowH - 6 };
            const bool hot = PtInRect(&r, g_mouse) != 0;
            FillBox(dc, r, 5, kWhite, static_cast<BYTE>(hot ? 30 : 14));
            BoxOutline(dc, r, 5, kWhite, static_cast<BYTE>(hot ? 90 : 40), 1);
            g_recAddress[k] = sv.address;
            g_recStar[k] = RECT{ r.left + 6, r.top, r.left + 30, r.bottom };
            const bool fav = IsFavorite(sv.address);
            SelectObject(dc, g_font.icon);
            PlainText(dc, fav ? L"\xE735" : L"\xE734", g_recStar[k], DT_CENTER | DT_VCENTER | DT_SINGLELINE, fav ? RGB(250, 190, 70) : kMuted);
            std::wstring name = sv.name.empty() ? sv.address : sv.name;
            if (!sv.mode.empty())
                name += L"  \x2022  " + sv.mode;
            SelectObject(dc, g_font.bold);
            PlainText(dc, name, RECT{ r.left + 36, r.top, colPlayers - 8, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, kWhite);
            SelectObject(dc, g_font.normal);
            const std::wstring players = sv.live ? std::to_wstring(sv.players) + L" / " + std::to_wstring(sv.maxPlayers) : std::wstring(L"\x2014");
            PlainText(dc, players, RECT{ colPlayers, r.top, colPing, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
            const int ping = sv.ping.load();
            PlainText(dc, ping >= 0 ? std::to_wstring(ping) + L" ms" : std::wstring(L"\x2014"), RECT{ colPing, r.top, colPing + 60, r.bottom },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, ping >= 0 ? kText : kMuted);
            const std::wstring join = T(L"Join", L"Rejoindre");
            const int jw = PillWidth(dc, join);
            g_recJoin[k] = RECT{ r.right - 8 - jw, r.top + 4, r.right - 8, r.bottom - 4 };
            CyanPill(dc, g_recJoin[k], join, false, PtInRect(&g_recJoin[k], g_mouse) != 0);
        }
        if (list.empty())
        {
            SelectObject(dc, g_font.normal);
            PlainText(dc, g_recFilter == 0 ? std::wstring(T(L"No favorite yet: the star of a server adds it.", L"Aucun favori : l'étoile d'un serveur l'ajoute."))
                                           : std::wstring(T(L"No server online right now", L"Aucun serveur en ligne pour l'instant")),
                      RECT{ head.left + 10, head.bottom + 8, head.right - 10, head.bottom + 40 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
        }
        SelectObject(dc, g_font.normal);
        g_recPage = RECT{ c.left + 16, footTop + 6, c.left + 80, c.bottom - 8 };
        PlainText(dc, std::to_wstring(g_recPageNo + 1) + L" / " + std::to_wstring(pages), g_recPage, DT_LEFT | DT_VCENTER | DT_SINGLELINE,
                  PtInRect(&g_recPage, g_mouse) ? kSoftPink : kText);
        const wchar_t* names[3] = { T(L"Favorites", L"Favoris"), T(L"Popular", L"Populaires"), T(L"Lowest ping", L"Ping minimum") };
        int x = c.right - 16;
        for (int k = 2; k >= 0; --k)
        {
            const int w = PillWidth(dc, names[k]);
            g_recPills[k] = RECT{ x - w, footTop + 8, x, c.bottom - 10 };
            Pill(dc, g_recPills[k], names[k], g_recFilter == k, PtInRect(&g_recPills[k], g_mouse) != 0);
            x -= w + 6;
        }
    }

    // Master server status (left): the list's state, the servers it gives, VIMP's version.
    void PaintHomeMaster(HDC dc, const RECT& c)
    {
        if (c.bottom - c.top < 60)
            return;
        // Inside the main menu's card (the mockup): a soft box, not a card of its own.
        FillBox(dc, c, 8, kWhite, 12);
        BoxOutline(dc, c, 8, kWhite, 46, 1);
        SelectObject(dc, g_font.tiny);
        std::wstring title = T(L"VIMP network status", L"État du réseau VIMP");
        CharUpperBuffW(title.data(), static_cast<DWORD>(title.size()));
        PlainText(dc, title, RECT{ c.left + 14, c.top + 10, c.right - 14, c.top + 28 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSubTitle);
        const COLORREF state = g_masterState == 1 ? RGB(120, 230, 160) : g_masterState == 0 ? kMuted : kSoftPink;
        const std::wstring word = g_masterState == 1 ? T(L"OPERATIONAL", L"OPÉRATIONNEL") : g_masterState == 0 ? T(L"CONNECTING", L"CONNEXION") : T(L"UNAVAILABLE", L"INDISPONIBLE");
        FillBox(dc, RECT{ c.left + 14, c.top + 37, c.left + 21, c.top + 44 }, 3.5f, state, 255);
        SelectObject(dc, g_font.normal);
        const std::wstring lead = Spaced(T(L"Network: ", L"Réseau : "));
        const int lw = TextWidth(dc, g_font.normal, lead);
        PlainText(dc, lead, RECT{ c.left + 28, c.top + 30, c.right - 14, c.top + 50 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kText);
        SelectObject(dc, g_font.bold);
        PlainText(dc, word, RECT{ c.left + 28 + lw, c.top + 30, c.right - 14, c.top + 50 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, state);
        int live = 0;
        for (const ServerRow& s : g_servers)
            live += s.live ? 1 : 0;
        SelectObject(dc, g_font.normal);
        PlainText(dc, Spaced(T(L"Servers listed: ", L"Serveurs listés : ")) + std::to_wstring(live) + L" / " + std::to_wstring(g_servers.size()),
                  RECT{ c.left + 14, c.top + 50, c.right - 14, c.top + 70 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kText);
        PlainText(dc, Spaced(std::wstring(L"Version: VIMP ")) + VI_MP_VERSION_WSTR, RECT{ c.left + 14, c.top + 70, c.right - 14, c.top + 90 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kText);
    }

    // The player (left, under the master): picture, name, rank, playtime. A click opens Social.
    void PaintHomeMe(HDC dc, const RECT& c)
    {
        if (c.bottom - c.top < 50)
            return;
        // Inside the main menu's card (the mockup): a soft box, not a card of its own.
        FillBox(dc, c, 8, kWhite, PtInRect(&c, g_mouse) ? 26 : 12);
        BoxOutline(dc, c, 8, kWhite, 46, 1);
        const int cy = (c.top + c.bottom) / 2;
        const RECT pic{ c.left + 14, cy - 22, c.left + 58, cy + 22 };
        RoundAvatar(dc, pic, g_playerName, g_discordId);
        StatusDot(dc, pic, PlayerOnline() ? RGB(80, 220, 130) : RGB(110, 100, 125));
        std::wstring rank = T(L"Newcomer", L"Nouveau");
        AchievementsUnlocked(Achievements(), &rank);
        SelectObject(dc, g_font.bold);
        PlainText(dc, g_playerName, RECT{ pic.right + 12, cy - 24, c.right - 12, cy - 6 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        SelectObject(dc, g_font.light);
        PlainText(dc, Spaced(T(L"Rank: ", L"Rang : ")) + rank, RECT{ pic.right + 12, cy - 6, c.right - 12, cy + 9 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
        PlainText(dc, Spaced(T(L"Playtime: ", L"Temps de jeu : ")) + PlaytimeText(), RECT{ pic.right + 12, cy + 9, c.right - 12, cy + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
    }

    // News and patch notes (right, under the friends): this version's headline, VIMP's picture, three
    // points, "Read more" (the releases page).
    void PaintHomeNews(HDC dc, const RECT& c)
    {
        g_newsMore = {};
        if (c.bottom - c.top < 110)
            return;
        Panel(dc, c);
        SelectObject(dc, g_font.tab);
        std::wstring title = std::wstring(T(L"News & patch notes", L"Actualités & notes de mise à jour")) + L" (v" + VI_MP_VERSION_WSTR + L")";
        CharUpperBuffW(title.data(), static_cast<DWORD>(title.size()));
        PlainText(dc, title, RECT{ c.left + 14, c.top + 10, c.right - 14, c.top + 38 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, kWhite);
        SelectObject(dc, g_font.bold);
        PlainText(dc, std::wstring(T(L"Update v", L"Mise à jour v")) + VI_MP_VERSION_WSTR + T(L" is out!", L" disponible !"),
                  RECT{ c.left + 14, c.top + 40, c.right - 14, c.top + 62 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, kWhite);
        // The picture as a wide band under the headline, like the selected server's banner: it fills the band
        // on the right and a dark veil on its left fades out (2026-12-13, the user's call).
        const RECT band{ c.left + 14, c.top + 68, c.right - 14, c.top + 68 + std::clamp(static_cast<int>(c.bottom - c.top) / 3, 60, 110) };
        if (g_mpBanner)
        {
            const int saved = ClipRounded(dc, band, 6);
            DrawCover(dc,band,g_mpBanner);
            static const Image badge=LogoResource(72,144);
            BrandImage(dc,badge,(band.left+band.right)/2,(band.top+band.bottom)/2,band.bottom-band.top);
            RestoreDC(dc, saved);
            BoxOutline(dc, band, 6, kWhite, 40, 1);
        }
        const wchar_t* points[3] = { T(L"Encrypted connections and a signed server list", L"Connexions chiffrées et liste des serveurs signée"),
                                     T(L"Smoother vehicles and players online", L"Véhicules et joueurs plus fluides en ligne"),
                                     T(L"New Social page with achievements", L"Nouvelle page Social avec les succès") };
        int y = band.bottom + 10;
        SelectObject(dc, g_font.tiny);
        for (const wchar_t* p : points)
        {
            if (y + 18 > c.bottom - 30)
                break;
            PlainText(dc, std::wstring(L"\x2022  ") + p, RECT{ c.left + 14, y, c.right - 14, y + 18 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, kText);
            y += 20;
        }
        g_newsMore = RECT{ c.right - 14 - 140, c.bottom - 28, c.right - 14, c.bottom - 8 };
        SelectObject(dc, g_font.normal);
        PlainText(dc, std::wstring(T(L"Read more", L"En savoir plus")) + L" \x2192", g_newsMore, DT_RIGHT | DT_VCENTER | DT_SINGLELINE,
                  PtInRect(&g_newsMore, g_mouse) ? kSoftPink : kText);
    }

    void PaintProfile(HDC dc)
    {
        const auto upper = [](std::wstring s)
        {
            CharUpperBuffW(s.data(), static_cast<DWORD>(s.size()));
            return s;
        };
        const RECT& menu = g_homeCards[0];
        const RECT& mc = g_homeCards[1];
        SelectObject(dc, g_font.tab);
        Panel(dc, menu);
        PlainText(dc, upper(T(L"Main menu", L"Menu principal")), RECT{menu.left+16,menu.top+6,menu.right-12,menu.top+38},DT_LEFT|DT_VCENTER|DT_SINGLELINE,kWhite);
        g_cardFocus = std::clamp(g_cardFocus, 0, kHomeItems - 1);
        for (int i = 0; i < kHomeItems; ++i)
        {
            const RECT& r = g_homeMenu[i];
            const bool on = g_cardFocus == i, hot = PtInRect(&r, g_mouse) != 0;
            if (on)
            {
                FillBox(dc, RECT{ r.left - 3, r.top - 3, r.right + 3, r.bottom + 3 }, 6, RGB(255, 120, 200), 40);
                Halo(dc,r,8,9,65,RGB(255,170,107),rose);
                BoxShape(dc,r,8,RGB(255,182,117),RGB(255,75,151),255,255);
                BoxOutline(dc,r,8,kWhite,130,1.4f);
            }
            else
            {
                FillBox(dc,r,8,kWhite,hot ? 40 : 18);
                BoxOutline(dc,r,8,kWhite,hot ? 110 : 46,1);
            }
            SelectObject(dc, g_font.normal);
            PlainText(dc, upper(HomeMenuText(i)), RECT{ r.left + 18, r.top, r.right - 50, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, on ? kTabOnText : kText);
            SelectObject(dc, g_font.icon);
            PlainText(dc, HomeMenuIcon(i), RECT{ r.right - 44, r.top, r.right - 16, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, on ? kTabOnText : kMuted);
        }
        // (No "1 / 6" counter or "Navigate" hint under the menu any more: the user found them useless.)

        // Quick connect: the title and its line, the players and the best ping, the map, the modes, Play online.
        Panel(dc, mc);
        int countries = 0, players = 0, live = 0, best = -1;
        const std::vector<MapLight> lights = MapLights(countries);
        for (const ServerRow& s : g_servers)
            if (s.live)
            {
                ++live;
                players += s.players;
                const int p = s.ping.load();
                if (p >= 0 && (best < 0 || p < best))
                    best = p;
            }
        int chipLeft = mc.right - 22;
        if (best >= 0)
            chipLeft = HomeChip(dc, chipLeft, mc.top + 18, Spaced(T(L"Ping: ", L"Ping : ")) + std::to_wstring(best) + L" ms", kWhite, kWhite) - 8;
        chipLeft = HomeChip(dc, chipLeft, mc.top + 18, Spaced(T(L"Players: ", L"Joueurs : ")) + std::to_wstring(players), kWhite, kWhite) - 12;
        SelectObject(dc, g_font.tab);
        PlainText(dc, upper(T(L"World map", L"Carte du monde")) + L" \x2014 VIMP ONLINE", RECT{ mc.left + 22, mc.top + 14, chipLeft, mc.top + 46 },
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);

        {
            const RECT& area = g_homeMap;
            FillBox(dc, area, 4, RGB(20, 8, 30), 180);
            BoxOutline(dc, area, 4, kWhite, 26, 1);
            const int saved = ClipRounded(dc, area, 4);
            RECT map{};
            if (g_worldMap)
            {
                map = area;
                DrawCover(dc,map,g_worldMap,0.5f,0.5f,0.01f);
            }
            else
                DrawWorld(dc, RECT{ area.left + 12, area.top + 12, area.right - 12, area.bottom - 12 }, map);
            if (map.right > map.left)
                for (const MapLight& l : lights)
                    MapLightAt(dc, map, l);
            RestoreDC(dc, saved);
            if (lights.empty())
            {
                SelectObject(dc, g_font.normal);
                PlainText(dc, g_masterState == 0 ? std::wstring(T(L"Looking for servers...", L"Recherche des serveurs..."))
                                                 : std::wstring(T(L"No server online right now", L"Aucun serveur en ligne pour l'instant")),
                          RECT{ area.left, area.bottom - 44, area.right, area.bottom - 14 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kMuted);
            }
        }
        // No mode tags (Roleplay, Freeroam...) on the map card any more (the user's call): Play online opens
        // the whole server list.
        g_homeModeNames.clear();
        g_homeMode = -1;
        for (RECT& m : g_homeModes)
            m = {};
        // (No Play online button under the map any more: the user's call, 2026-12-16; the main menu has it.)
        PaintHomeRec(dc, g_homeRec);
        PaintHomeMaster(dc, g_homeMaster);
        PaintHomeMe(dc, g_homeMe);
        PaintHomeNews(dc, g_homeNews);

        // Last session: its banner on the right, the server, its mode and players, the time played, Rejoin.
        {
            const RECT& lc = g_homeCards[2];
            Panel(dc, lc);
            const RECT b{ lc.left + 16, lc.top + 14, lc.right - 16, lc.bottom - 14 };
            const ServerRow* last = LastSession();
            int textRight = b.right;
            if (last)
            {
                const RECT pic{ b.right - 96, b.top, b.right, b.top + 76 };
                if (const Image& banner = ServerBanner(last->address, last->banner))
                {
                    const int saved = ClipRounded(dc, pic, 4);
                    DrawCover(dc, pic, banner, 0.5f, 0.5f);
                    RestoreDC(dc, saved);
                    BoxOutline(dc, pic, 4, kWhite, 60, 1);
                    textRight = pic.left - 10;
                }
            }
            SelectObject(dc, g_font.tiny);
            PlainText(dc, upper(T(L"Last session", L"Dernière session")), RECT{ b.left, b.top, textRight, b.top + 16 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSubTitle);
            SelectObject(dc, g_font.tab);
            PlainText(dc, last ? upper(last->name.empty() ? last->address : last->name) : upper(T(L"No session yet", L"Aucune session")),
                      RECT{ b.left, b.top + 16, textRight, b.top + 44 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
            std::wstring line = T(L"Join a server: it shows here.", L"Rejoignez un serveur : il s'affiche ici.");
            if (last)
            {
                int p = last->players, m = last->maxPlayers;
                for (const ServerRow& s : g_servers)
                    if (s.address == last->address && s.live)
                    {
                        p = s.players;
                        m = s.maxPlayers;
                    }
                line = (last->mode.empty() ? std::wstring(L"VIMP") : last->mode) + L"  \x2022  " + std::to_wstring(p) + L"/" + std::to_wstring(m) + T(L" players", L" joueurs");
            }
            SelectObject(dc, g_font.normal);
            PlainText(dc, line, RECT{ b.left, b.top + 44, textRight, b.top + 64 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
            SelectObject(dc, g_font.normal);
            PlainText(dc, Spaced(T(L"Total time: ", L"Temps total : ")) + PlaytimeText(), RECT{ b.left, b.top + 64, textRight, b.top + 84 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kText);
            Button(dc, g_cards[1], upper(last ? T(L"Rejoin the last session", L"Rejoindre la dernière session") : T(L"Browse the servers", L"Voir les serveurs")) + L"  \x2192",
                   g_font.head, false, g_cardAnim[1].hover, g_cardAnim[1].press);
        }

        // Friends online: the online ones first, Join on those on a server; your name and "See all".
        {
            const RECT& fc = g_homeCards[3];
            Panel(dc, fc);
            const int online = FriendsOnline();
            SelectObject(dc, g_font.tab);
            PlainText(dc, upper(T(L"Friends online", L"Amis en ligne")) + L" (" + std::to_wstring(online) + L")", RECT{ fc.left + 16, fc.top + 12, fc.right - 80, fc.top + 42 },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
            if (online)
            {
                SelectObject(dc, g_font.tiny);
                PlainText(dc, L"\x25CF " + std::wstring(T(L"Active", L"Actifs")), RECT{ fc.right - 90, fc.top + 12, fc.right - 16, fc.top + 42 }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE,
                          RGB(120, 230, 160));
            }
            g_friendJoin.assign(g_friends.size(), RECT{});
            g_friendRemove.assign(g_friends.size(), RECT{});
            const int foot = fc.bottom - 40;
            g_homeLinks[0] = RECT{ fc.right - 16 - 110, foot + 6, fc.right - 16, fc.bottom - 8 };
            g_homeLinks[1] = {};
            int y = fc.top + 50;
            for (const int i : FriendOrder())
            {
                if (y + 46 > foot - 4)
                    break;
                const Friend& f = g_friends[i];
                const Seen* seen = FriendSeen(f.id);
                const RECT pic{ fc.left + 16, y + 7, fc.left + 54, y + 45 };
                RoundAvatar(dc, pic, f.name, f.id);
                StatusDot(dc, pic, seen ? RGB(80, 220, 130) : f.online ? RGB(240, 190, 60) : RGB(110, 100, 125));
                const bool joinable = (seen && !seen->address.empty()) || !f.server.empty();
                const std::wstring join = T(L"Join", L"Rejoindre");
                const int jw = joinable ? PillWidth(dc, join) : 0;
                SelectObject(dc, g_font.bold);
                PlainText(dc, f.name, RECT{ pic.right + 12, y + 6, fc.right - 22 - jw, y + 26 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
                const std::wstring where = seen ? T(L"In game (", L"En jeu (") + seen->server + L")"
                                         : f.online ? (f.status.empty() ? std::wstring(T(L"Online", L"En ligne")) : f.status)
                                                    : std::wstring(T(L"Offline", L"Hors ligne"));
                SelectObject(dc, g_font.tiny);
                PlainText(dc, where, RECT{ pic.right + 12, y + 26, fc.right - 22 - jw, y + 44 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                          seen ? RGB(120, 230, 160) : f.online ? kText : kMuted);
                if (joinable)
                {
                    g_friendJoin[i] = RECT{ fc.right - 16 - jw, y + 13, fc.right - 16, y + 39 };
                    Pill(dc, g_friendJoin[i], join, false, PtInRect(&g_friendJoin[i], g_mouse) != 0);
                }
                y += 48;
            }
            if (g_friends.empty())
            {
                RECT body{ fc.left + 16, fc.top + 52, fc.right - 16, foot - 6 };
                SelectObject(dc, g_font.normal);
                SetTextColor(dc, kMuted);
                DrawTextW(dc, T(L"No friend yet: add them in Profile and friends.", L"Aucun ami pour l'instant : ajoutez-en dans Profil et amis."), -1, &body, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            }
            BlendRect(dc, RECT{ fc.left + 16, foot, fc.right - 16, foot + 1 }, kWhite, 30);
            SelectObject(dc, g_font.tiny);
            PlainText(dc, Spaced(T(L"Your name: ", L"Votre nom : ")) + g_playerName, RECT{ fc.left + 16, foot + 6, g_homeLinks[0].left - 8, fc.bottom - 8 },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
            const bool hot = PtInRect(&g_homeLinks[0], g_mouse) != 0;
            PlainText(dc, std::wstring(T(L"See all", L"Voir tout")) + L" \x2192", g_homeLinks[0], DT_RIGHT | DT_VCENTER | DT_SINGLELINE, hot ? kSoftPink : kText);
        }
    }

    void PaintAccount(HDC dc) { PaintDashboard(dc, false); }

    // --- VIMP: "Initialisation" (Discord sign-in before the menus) ---------------------------
    void PaintInit(HDC dc, const RECT& client)
    {
        const int cx = client.right / 2, cy = client.bottom / 2;
        const bool choose = g_initState == InitState::Choose;
        const int half = std::min(425, cx-24);
        const RECT box{cx-half,cy-198,cx+half,cy+200};
        const bool shaders = g_initState == InitState::Shaders || g_initState == InitState::Preparing;
        if (shaders)
        {
            RECT glow = box;
            InflateRect(&glow,6,6);
            BoxShape(dc,glow,26,RGB(45,226,255),kPink,80,80,false,9,12);
        }
        FillBox(dc, box, 20, RGB(15,12,30), 240);
        NeonEdge(dc,box,20,true);
        SelectObject(dc, g_font.play);
        PlainText(dc,L"VIEngine",RECT{box.left,cy-174,box.right,cy-128},DT_CENTER | DT_VCENTER | DT_SINGLELINE,RGB(45,226,255));
        ShadowText(dc, shaders ? T(L"SHADER COMPILATION",L"COMPILATION DES SHADERS") : choose ? T(L"CHOOSE HOW TO CONNECT", L"CHOISIR LA CONNEXION") : T(L"DISCORD SIGN-IN",L"CONNEXION DISCORD"),
            RECT{ box.left, cy-116,box.right,cy-72 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        BoxShape(dc,RECT{cx-84,cy-60,cx+84,cy-57},0,RGB(45,226,255),kPink,255,255);
        if (shaders)
        {
            const bool busy = g_initState == InitState::Preparing;
            SelectObject(dc,g_font.row);
            PlainText(dc,T(L"Shader compilation is required for multiplayer.",L"La compilation des shaders est obligatoire pour le multijoueur."),
                RECT{box.left+20,cy-40,box.right-20,cy+16},DT_CENTER|DT_WORDBREAK,kWhite);
            SelectObject(dc,g_font.normal);
            PlainText(dc,busy ? T(L"Preparing shaders…",L"Préparation des shaders en cours…") :
                g_initError.empty() ? T(L"Start compilation now?",L"Lancer la compilation maintenant ?") : g_initError.c_str(),
                RECT{box.left+20,cy+18,box.right-20,cy+94},DT_CENTER|DT_WORDBREAK,g_initError.empty()?kMuted:kPink);
            g_initButtons[0] = g_initButtons[1] = RECT{};
            if (!busy)
            {
                g_initButtons[0] = RECT{box.left+24,cy+100,cx-8,cy+162};
                g_initButtons[1] = RECT{cx+8,cy+100,box.right-24,cy+162};
                Button(dc,g_initButtons[0],g_initError.empty()?T(L"START",L"LANCER"):T(L"RETRY",L"RÉESSAYER"),g_font.bold,g_initFocus==0,g_initAnim[0].hover,g_initAnim[0].press);
                Button(dc,g_initButtons[1],T(L"QUIT",L"QUITTER"),g_font.bold,g_initFocus==1,g_initAnim[1].hover,g_initAnim[1].press);
            }
            return;
        }
        std::wstring line;
        switch (g_initState)
        {
        case InitState::Choose: line = T(L"Some servers require a Discord account.",L"Certains serveurs exigent un compte Discord."); break;
        case InitState::Checking: line = T(L"Checking your Discord account...", L"Vérification de votre compte Discord..."); break;
        case InitState::Browser: line = T(L"Sign in with Discord in your browser (Authorize), then come back here.", L"Connectez-vous avec Discord dans votre navigateur (Autoriser), puis revenez ici."); break;
        case InitState::Failed: line = g_initError; break;
        default: line = T(L"Signed in as ", L"Connecté en tant que ") + ShownDiscordName(); break;
        }
        SelectObject(dc, g_font.row);
        PlainText(dc,line,RECT{box.left+24,cy-42,box.right-24,cy+17},DT_CENTER | DT_WORDBREAK,
            g_initState == InitState::Failed ? RGB(255,170,190) : kWhite);
        SelectObject(dc,g_font.normal);
        PlainText(dc,T(L"The server sees your IP and PC hashes specific to that server. Discord sign-in also verifies your Discord identity.",
            L"Le serveur voit votre IP et des empreintes du PC propres à ce serveur. Avec Discord, il vérifie aussi votre identité Discord."),
            RECT{box.left+28,cy+20,box.right-28,cy+80},DT_CENTER | DT_WORDBREAK,kMuted);
        if (choose)
        {
            g_initButtons[0] = RECT{box.left+24,cy+100,cx-8,cy+162};
            g_initButtons[1] = RECT{cx+8,cy+100,box.right-24,cy+162};
            Button(dc,g_initButtons[0],T(L"SIGN IN WITH DISCORD", L"CONNEXION DISCORD"),g_font.bold,g_initFocus==0,g_initAnim[0].hover,g_initAnim[0].press);
            Button(dc,g_initButtons[1],T(L"PLAY VIA IP + PC",L"JOUER VIA IP + PC"),g_font.bold,g_initFocus==1,g_initAnim[1].hover,g_initAnim[1].press);
            return;
        }
        // Waiting: five squares lighting in turn. Failed: Try again / Quit.
        if (g_initState != InitState::Failed)
        {
            const int step = static_cast<int>((GetTickCount64() / 140) % 5);
            for (int i = 0; i < 5; ++i)
            {
                const RECT sq{ cx - 70 + i * 30, cy + 84, cx - 70 + i * 30 + 18, cy + 102 };
                if (i == step)
                    BoxShape(dc, sq, 0, kPink, kPurple, 255, 255);
                else
                    FillBox(dc, sq, 0, kWhite, 40);
            }
            g_initButtons[0] = g_initButtons[1] = RECT{};
            if (g_initState == InitState::Browser)
            {
                g_initButtons[0] = RECT{ cx - 150, cy + 130, cx + 150, cy + 172 };   // open the page again
                Button(dc, g_initButtons[0], T(L"OPEN DISCORD AGAIN", L"ROUVRIR DISCORD"), g_font.bold, false, g_initAnim[0].hover, g_initAnim[0].press);
            }
        }
        else
        {
            g_initButtons[0] = RECT{ cx - 230, cy + 84, cx - 10, cy + 144 };
            g_initButtons[1] = RECT{ cx + 10, cy + 84, cx + 230, cy + 144 };
            Button(dc, g_initButtons[0], T(L"TRY AGAIN", L"RÉESSAYER"), g_font.play, true, g_initAnim[0].hover, g_initAnim[0].press);
            Button(dc, g_initButtons[1], T(L"BACK", L"RETOUR"), g_font.play, false, g_initAnim[1].hover, g_initAnim[1].press);
        }
    }

