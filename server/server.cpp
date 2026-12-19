// VIMP dedicated server (Server\Launch Server.exe): players connect over TCP, sign in with Discord when
// the server asks for it, see each other in the player list and chat.
//
// Protocol: UTF-8 text lines ending with "\n", fields separated by a tab.
//   client -> server   HELLO <protocol> <name>      first line
//                      INFO                          a server-list query (answered, then closed)
//                      HWID <hash> <hash>            this PC (for bans): two hashes made with NEEDDISCORD's salt
//                      DISCORD <access token>        the player's Discord sign-in (after NEEDDISCORD)
//                      CHAT <text>                   PING                         BYE
//   server -> client   WELCOME <server name> <motd>  NEEDDISCORD <salt>
//                      AUTHOK <discord name>         AUTHFAIL <reason>
//                      PLAYERS <name> <name> ...     PROFILES <name>|<discord id>|<avatar> ...
//                      CHAT <from> <text>            KICK <reason>                PONG
//                      INFO <players> <max> <name> <mode> <open|password> <discord ids, comma separated> <description> <country>
//                           <resources, comma separated> <VIMP version (VI_MP_VERSION_STR), since 0.1.1>
//                      SESSION <token> <id>          (after WELCOME: the token the game shows with GAME)
// In game (VIMP.asi, its own connection, ~20 lines a second):
//   game -> server     GAME <token>                  first line, the lobby's session token
//                      POS <x> <y> <z> <heading> <speed> [<more fields>]
//   server -> game     GAMEOK <id>                   GAMEFAIL <reason>
//                      POS <id> <name> <x> <y> <z> <heading> <speed> [...]   another player's state
//                      GONE <id>                     that player has left the game
//                      VEH <owner> <model> <x> <y> <z> <heading>   a world vehicle (made, or parked where it was left)
//                      VEHCLEAR <x> <y> <z> <radius>  the parked vehicles there are gone (staff /clear)
//                      PROP <model> <ox> <oy> <oz> <x> <y> <z> <rx> <ry> <rz> <broken>  a map prop moved or broken
// Config: server.cfg beside the exe (key = value, "ensure <resource>" lines, # comments). On the
// first start in a console it is made by a few setup questions (name, max players, port,
// password, server list, resources); after that it is read as it is.
//
// Discord (to know who plays, for bans): VIMP signs the player in with Discord on its own (no
// secret anywhere: Discord's implicit grant) and gives this server the player's access token; this
// server asks Discord whose it is (GET /api/oauth2/@me, for VIMP's Discord app only). No central
// service, nothing to set up: every server checks its players itself. bans.txt beside the exe
// keeps the banned players (console: ban, unban, bans): their Discord id, IP address and PC (two
// hashes VIMP makes from the motherboard's id and Windows' install id, mixed with this server's
// own salt in server.id: the same PC gives other hashes on other servers). Any one matching: refused.
// Server list: a public server tells the master list it is there every minute
// (POST <master_list>/heartbeat); the list checks that it answers before showing it. The master
// list is any Launch Server with "master = 1" (no secret either; HTTP GET /list on master_port).
// Resources: Lua scripts in resources\<name>\ with an fxmanifest.lua, started by
// "ensure <name>" in server.cfg (scripting.hpp, resources\README.md). Chat lines starting with "/" are
// commands; the console takes commands too (help, status, start / stop / restart <resource>, ...).
// "set <name> <value>" lines in server.cfg are convars (GetConvar).
// Built as "Launch Server.exe". Part of VIMP (GPL-3.0-or-later).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include "../common/vimp_secure.h"   // the encrypted channel (security review, finding 1)

#include "scripting.hpp"
#include "config_english.hpp"
#include "replication.hpp"
#include "validation.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

#if __has_include("../../src/common/version.h")
#include "../../src/common/version.h"   // VI-Engine's version: players must have the same one
#else
#define VI_VERSION_STR "0.0.0"
#endif
#ifndef VI_MP_VERSION_STR
#define VI_MP_VERSION_STR "0.1.0"
#endif
#ifndef VI_SYNC_REV
#define VI_SYNC_REV "s0"
#endif

namespace
{
    constexpr int kProtocol = 1;

    std::atomic<unsigned> syncMask{replication::All};
    std::atomic<unsigned> ruleMask{replication::DefaultRules};
    struct Config
    {
        std::string name = "VIMP Server";
        std::string motd = "Welcome!";
        std::string mode = "Free roam";
        std::string description = "This is a VIMP Custom Server";
        // Where players arrive (x y z heading in radians; empty: where the game puts them) and the
        // model every player is drawn with (a model's name or its key in hex; empty: the default).
        std::string spawn = "-2286.18 -675.50 10.08 3.96";   // the default arrival point (since 0.1.1)
        bool ambient = false;        // the game's own passers-by and traffic
        bool story = false;          // the story: missions, their map icons, random events, police
        // The parts of the game's own world one by one: traffic (moving and parked), police, trains, boats.
        // -1 follows ambient_peds (which is then the pedestrians alone), 0 off, 1 on.
        std::array<int, 4> ambientParts{ -1, -1, -1, -1 };
        std::string blockScripts;    // more game scripts every player stops (names, comma separated)
        int timeStart = 12 * 60;     // the game's time of day when the server starts (minutes after midnight)
        int timeMinuteMs = 2000;     // real milliseconds per game minute (the game's own pace); 0: the time stays still
        int voiceRange = 30;          // metres a player's voice carries (rule voice); 0: no voice on this server
        int windDirection = 0;
        std::string weather = "shared";   // shared: one player's game gives its weather to all; game: each its own; or a weather's name
        std::string playerModel = "0x6F4A92E77592F563";   // the line under the name in the server list
        std::string country;       // two letters (FR, BE, US...): its flag in the list (empty: a white flag, not set)
        int port = 30120;
        int maxPlayers = 1024;
        std::string password;          // empty: anyone may join
        bool listed = true;            // answers server-list queries (INFO)
        bool infoDiscordIds = false;   // info_discord_ids=1: INFO lists the players' Discord ids (friends "playing on"); off: nobody outside learns who plays
        std::vector<std::string> resources;   // "ensure <name>" lines: folders in resources\ beside the exe
        bool discordRequired = true;
        std::string bannerUrl;
        std::string discordClientId = "1580396550281240709";   // VIMP's Discord app (tokens of other apps are refused)
        std::string masterUrl = "http://127.0.0.1:30110";      // the master server list public servers tell they are there
        bool master = false;         // this server is the master list too
        int masterPort = 30110;      // where it answers as the master list
        // What players see while their game loads (VIMP's loading screen): a picture and a music of
        // this server's (files beside Launch Server.exe), a line and the server's Discord invite.
        std::string loadingImage, loadingMusic, loadingText, discordLink;
        // Staff by Discord id: admins get the whole admin menu in game (teleport, vehicles);
        // moderators teleport only (kick and ban: the console, for now).
        std::vector<std::string> admins, moderators;
    } g_cfg;

    std::vector<std::string> IdList(const std::string& v)
    {
        std::vector<std::string> out;
        std::string cur;
        for (const char ch : v + ",")
            if (ch >= '0' && ch <= '9')
                cur += ch;
            else if (!cur.empty())
            {
                out.push_back(cur);
                cur.clear();
            }
        return out;
    }

    // The loading screen's files, read once at start; sent to players who do not have them yet.
    struct Asset { std::string bytes, hash; };
    Asset g_loadingImage, g_loadingMusic;

    struct Client
    {
        SOCKET socket = INVALID_SOCKET;
        std::string name, discordId, discordName, discordAvatar, address;
        std::string hw1, hw2;          // this PC (HWID): the motherboard, the Windows install
        bool joined = false;
        // In game: the lobby connection gets a session token (SESSION); the game's own connection
        // (VIMP.asi) shows it (GAME <token>) and then sends the player's state (POS).
        std::string session;
        int id = 0;
        ULONGLONG auditReadAt = 0; // only the connection reader touches this
        std::atomic<unsigned> receiveMask{replication::All};
        std::atomic<unsigned> ownRules{0}, ownRulesOn{0};   // the rules server Lua chose for this player, and their values
        unsigned Rules() const
        {
            const unsigned own = ownRules.load();
            const unsigned all = (ruleMask.load() & ~own) | (ownRulesOn.load() & own);
            // The game's phone starts missions and menus of the story: in co-op (story = on) only, and for the host
            // only. Neither server.cfg nor server Lua gives it to anyone else.
            return g_cfg.story && host.load() ? all : all & ~static_cast<unsigned>(replication::Phone);
        }
        std::atomic<bool> host{false};   // its game runs on the server's own PC
        ULONGLONG jackAt = 0;          // JACK flood guard
        bool game = false;
        ULONGLONG hitWindow = 0;       // HIT flood guard
        int hits = 0;
        ULONGLONG vehWindow = 0;       // VEH flood guard
        int vehs = 0;
        ULONGLONG eventWindow = 0;     // SEVENT flood guard
        int events = 0;
        std::size_t eventBytes = 0;    // SEVENT bytes this second (security review 2026-12-17, item 5)
        // Security review 2026-12-17, item 4: flood guards for the game's state lines (see Allowed).
        ULONGLONG rateWindow[10] = {};
        int rateCount[10] = {};
        ULONGLONG propWindow = 0;      // PROP flood guard
        int props = 0;
        std::string lastPos;           // a game connection's last POS fields (sent to games that join later)
        std::string outfit;            // its player's clothes (OUTFIT item list), for games that join later; under g_lock
        std::string look;              // its player's car look (LOOK preset<TAB>items), likewise
        std::string damage;            // its player's car damage (DMG, 12 hex digits), likewise
        std::string character;         // its player's chosen character model (CHAR, 16 hex digits; empty: the server's), likewise
        validation::Combat combat;
        ULONGLONG positionAt = 0;
        validation::Point position() const { return {px, py, pz}; }
        bool recent() const { return placed && !dead && GetTickCount64() - positionAt <= 3000; }
        bool driving() const { return recent() && (rideId || driveKey); }
        float px = 0, py = 0, pz = 0;          // its last position (x, y), for who hears its moves
        bool placed = false;
        int bucket = 0;                // only players of the same one see it (SetPlayerRoutingBucket); also kept on the lobby connection for reconnections; under g_lock
        int passengerKey = 0, passengerSeat = -1;
        unsigned rideId = 0;          // Compact POS driver session, independent of legacy world model keys.
        int driveKey = 0;              // the world vehicle this game's player drives now (WorldVehicle::key), 0 none
        std::map<int, unsigned long long> farSent;   // per other player: when their far move was last sent (ms)
        std::string dropReason;        // why the server closed it (kicked by a resource or the console); under g_lock
        ULONGLONG chatWindow = 0;      // lobby CHAT flood guard
        int chats = 0;
        ULONGLONG sendWindow = 0;      // bytes sent this second (under sendLock), see Send
        std::size_t sentBytes = 0;
        bool saidOverBudget = false;
        std::atomic<bool> dead{ false };   // a send failed or timed out: nothing more is sent, its reader ends it
        std::mutex sendLock;
        // Security review 2026-12-17, item 3: Send only puts the (encrypted) line in this bounded queue; the
        // connection's own writer thread (WriteLoop) sends it. A slow or stalled client never holds the thread
        // that sends to everyone else. Under sendLock.
        std::deque<std::string> outQueue;
        std::size_t outBytes = 0;      // bytes queued or being sent
        std::atomic<bool> closing{ false };   // kicked: what is queued (the reason) goes out, then the socket is shut
        ULONGLONG closingAt = 0;
        std::string endWhy;            // why the connection ended, the first reason kept, for the log; under sendLock
        std::condition_variable outReady;
        std::thread writer;
        vimp_sec::Channel sec;         // finding 1: set up by the client's VIC1 line; every line after it is encrypted
        // Security review, finding 18: the socket is closed by the last owner of the client, never while
        // another thread may still send to it (a closed handle can be given to a new connection by Windows).
        ~Client()
        {
            if (writer.joinable())
            {
                {
                    std::lock_guard<std::mutex> l(sendLock);
                    dead = true;
                }
                outReady.notify_all();
                if (socket != INVALID_SOCKET)
                    shutdown(socket, SD_BOTH);
                writer.join();
            }
            if (socket != INVALID_SOCKET)
                closesocket(socket);
        }
    };
    std::atomic<int> g_nextId{ 0 };
    vimp_sec::Identity g_identity;   // this server's identity key (server.key), see vimp_secure.h

    std::mutex g_lock;
    // PROP lines (a map prop moved or broken by a player): passed on, and kept (512 at most, oldest dropped) for
    // the games that join later. Under g_lock.
    std::deque<std::pair<int, std::string>> g_props;
    std::vector<std::shared_ptr<Client>> g_clients;
    // The vehicles of the world (made by a player, or driven by one): where each one is now, so a game that
    // joins (or comes back) makes them where they were left, not where they were first made. A vehicle being
    // driven is not sent to joiners (its driver's copy brings it). The last 64, under g_lock.
    struct WorldVehicle
    {
        int bucket = 0;
        int key = 0;          // this server's own number for it
        int owner = 0;        // the player who made it (or first drove it)
        std::string model;    // decimal, as the games send it
        float x = 0, y = 0, z = 0, heading = 0;
        int driver = 0;       // the player driving it now, 0 parked
        std::string damage, look; // key and payload retained when parked
        int heldFor = 0;      // the player whose connection was lost at its wheel: theirs again wherever they are
        ULONGLONG heldUntil = 0;
        bool HeldFor(int id) const { return heldFor == id && GetTickCount64() < heldUntil; }
    };
    constexpr ULONGLONG kHoldLostMs = 30000;   // a game waits 15 s for its server
    std::deque<WorldVehicle> g_worldVehicles;
    int g_nextVehicleKey = 0;
    std::map<std::string, std::string> g_convars;   // "set <name> <value>" lines of server.cfg
    std::atomic<bool> g_running{ true };

    fs::path ExeDir()
    {
        wchar_t p[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, p, MAX_PATH);
        return fs::path(p).parent_path();
    }

    std::string Trim(const std::string& s)
    {
        const auto b = s.find_first_not_of(" \t\r\n");
        const auto e = s.find_last_not_of(" \t\r\n");
        return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
    }

    void Log(const std::string& text)
    {
        static std::mutex m;
        std::lock_guard<std::mutex> l(m);
        char stamp[32];
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
        localtime_s(&tm, &t);
        std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);
        std::printf("%s %s\n", stamp, text.c_str());
        std::fflush(stdout);
        // Security review, finding 16: the log (names, Discord ids, addresses) does not grow for ever: past 8 MB it
        // becomes server.log.old (the one before is dropped).
        static int writes = 0;
        if (++writes % 256 == 1)
        {
            std::error_code ec;
            if (fs::file_size(ExeDir() / "server.log", ec) > (8u << 20) && !ec)
                fs::rename(ExeDir() / "server.log", ExeDir() / "server.log.old", ec);
        }
        std::ofstream(ExeDir() / "server.log", std::ios::app) << stamp << ' ' << text << '\n';
    }

    std::string Clean(std::string s, std::size_t max);

    // The resource folders in resources\ beside the exe (one mod or script each).
    std::vector<std::string> ResourceFolders()
    {
        std::vector<std::string> found;
        std::error_code ec;
        const fs::path dir = ExeDir() / "resources";
        fs::create_directories(dir, ec);
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_directory(ec))
                { const auto u8 = e.path().filename().u8string(); found.emplace_back(u8.begin(), u8.end()); }
        std::sort(found.begin(), found.end());
        return found;
    }

    // Writes server.cfg from g_cfg, every line explained.
    void WriteConfig(const fs::path& cfg)
    {
        std::ofstream out(cfg);
        out << R"cfg(# VIMP public listing: restart the server after a change.
# public = 1 lists the server. public = 0 hides it from the list.
# name and mode give the server name and the game type (e.g. Roleplay).
# description shows under the name. When empty, the site gets motd.
# The site shortens long texts. Hovering shows the full text.
# country takes two letters (FR, RO...). Leave empty if unknown.
# banner_url takes a direct HTTPS link to your picture, without spaces.
# Example: https://vimp.fr/banners/my-server.jpg (3:1 recommended).
# story = on turns on the story missions and events. off turns them off.
# ambient_peds = on turns on local traffic and passers-by.
# This option does not sync NPCs between players.
# discord_required = 1 requires Discord. 0 also allows joining by IP and PC.
# Free slots depend on max_players and the players connected.
# The relay measures the ping. The resources listed are the server's.
# Put no private data in public texts.
)cfg" << "\n";
        out << "# ==========================================================================\n"
               "#  VIMP dedicated server - server.cfg\n"
               "#  Read at every start of \"Launch Server.exe\". Edit it with any text editor,\n"
               "#  then restart the server. Lines starting with # are comments.\n"
               "#  Delete this file to run the setup questions again.\n"
               "# ==========================================================================\n\n"
               "# The name shown in the server list and to players who join.\n"
               "name = " << g_cfg.name << "\n\n"
               "# The message shown to players when they join.\n"
               "motd = " << g_cfg.motd << "\n\n"
               "# The game mode shown in the server list.\n"
               "mode = " << g_cfg.mode << "\n\n"
               "# Where players arrive: x y z heading (radians). Empty: where the game puts them.\n"
               "spawn = " << g_cfg.spawn << "\n\n"
               "# The model every player is drawn with: a model's name or its key in hex. Keys known to work:\n"
               "#   0x6F4A92E77592F563  0x1DAA0FB76A94FC2C  0xCB497456903293DE  0x3B629271B16A085E  0xB50ECC15B661FDE5\n"
               "#   0xCDE2077F65E4A194  0x66EC502F0BDDFF4B  0x9A3A5AAAEE35D3E4  0x09BA59DF13C72376  0xDA38B803052ADE88\n"
               "#   0x0FFFDD3E009C810B  0x8C3E134C5C6799EE  0x630E88BC4361AEE4  0x1004A37EAECC10A3\n"
               "# Empty: each player gets one of these, picked from their id.\n"
               "player_model = " << g_cfg.playerModel << "\n\n"
               "# The game's time of day, the same for every player: where it starts (HH:MM) and how many real\n"
               "# milliseconds a game minute lasts (2000 is the game's own pace; 0 keeps the time still).\n"
               "time_start = " << (g_cfg.timeStart / 60 < 10 ? "0" : "") << g_cfg.timeStart / 60 << ":" << (g_cfg.timeStart % 60 < 10 ? "0" : "") << g_cfg.timeStart % 60 << "\n"
               "time_minute_ms = " << g_cfg.timeMinuteMs << "\n\n"
               "# The weather, the same for every player. shared: the game of one player (the first one in) goes on\n"
               "# with its own weather cycle and every other game is given it; game: each player keeps their own;\n"
               "# or a weather's name (clear, clouds, rain, thunder, foggy...) or key in hex: that one for everyone.\n"
               "# Shared also sends available rain intensity and wind speed every 5 seconds. wind_direction in degrees (0-359), or game for local wind.\n"
               "wind_direction = " << (g_cfg.windDirection < 0 ? "game" : std::to_string(g_cfg.windDirection)) << "\n"
               "weather = " << g_cfg.weather << "\n\n"
               "# VIMP's own proximity voice (hold N to talk): how many metres a voice carries; 0 turns voice off.\n"
               "# The rule voice (below) mutes everyone, and SetServerRule(\"voice\", false, id) one player.\n"
               "voice_range = " << g_cfg.voiceRange << "\n\n"
               "# The game's own passers-by and traffic (off: only the players and their vehicles,\n"
               "# everything the same for everyone).\n"
               "ambient_peds = " << (g_cfg.ambient ? "on" : "off") << "\n\n"
               "# Each part of the game's own world on its own (on/off; empty: as ambient_peds, which is then\n"
               "# the pedestrians alone). Traffic covers moving and parked vehicles.\n"
               "ambient_traffic = \nambient_police = \nambient_trains = \nambient_boats = \n\n"
               "# The story: missions, their icons on the map, random events and the police (off for multiplayer).\n"
               "story = " << (g_cfg.story ? "on" : "off") << "\n\n"
               "# More game scripts to stop on every player's game, by name, comma separated (see vi-mp-game.log\n"
               "# for the names running).\n"
               "block_scripts = " << g_cfg.blockScripts << "\n\n"
               "# The line under the name in the server list (empty: the motd).\n"
               "description = " << g_cfg.description << "\n\n"
               "# The server's country, two letters (FR, BE, CH, CA, US...): its flag in the list\n"
               "# (empty: a white flag, the country is not set).\n"
               "country = " << g_cfg.country << "\n"
               "# Public HTTPS image for the VIMP server list (optional, 3:1)\n"
               "banner_url = " << g_cfg.bannerUrl << "\n\n"
               "# Outgoing replication per channel (on/off)\n";
        for (auto option : replication::options)
            out << "# " << option.help << "\nsync_" << option.name << " = on\n";
        out << "# The TCP port players connect to (default 30120). Open/forward it in your\n"
               "# router and firewall so friends can join over the Internet.\n"
               "port = " << g_cfg.port << "\n\n"
               "# How many players may be connected at once (1 to 1024).\n"
               "max_players = " << g_cfg.maxPlayers << "\n\n"
               "# A password players must give to join (address written password@ip:port).\n"
               "# Leave empty for no password.\n"
               "password = " << g_cfg.password << "\n\n"
               "# 1: the server answers server-list queries (it shows in the list).\n"
               "# 0: hidden; players join only by typing its address.\n"
               "public = " << (g_cfg.listed ? 1 : 0) << "\n\n"
               "# Resources (mods, scripts) to load, one \"ensure <folder>\" per line.\n"
               "# Each is a folder in the resources folder beside Launch Server.exe.\n";
        for (const auto& r : g_cfg.resources)
            out << "ensure " << r << "\n";
        out << "\n"
               "# What players may do here, on or off. Server Lua can change these too (SetServerRule).\n";
        for (const auto& r : replication::rules)
            out << "# " << r.help << "\n" << r.name << " = " << (ruleMask.load() & r.bit ? "on" : "off") << "\n";
        out << "\n"
               "# discord_required = 1 requires Discord. 0 also allows IP and server-specific PC hashes.\n"
               "discord_required = " << (g_cfg.discordRequired ? 1 : 0) << "\n\n"
               "# The server list: a public server tells this list it is there.\n"
               "master_list = " << g_cfg.masterUrl << "\n\n"
               "# 1: this server is the master list too (for everyone's servers), on this port.\n"
               "master = " << (g_cfg.master ? 1 : 0) << "\n"
               "master_port = " << g_cfg.masterPort << "\n\n"
               "# The loading screen players see while their game starts. A picture (.jpg or\n"
               "# .png, at most 8 MB) and a music (.mp3, at most 30 MB): files beside\n"
               "# Launch Server.exe (or full paths). VIMP downloads them once. Empty picture or music: none.\n"
               "loading_image = " << g_cfg.loadingImage << "\n"
               "loading_music = " << g_cfg.loadingMusic << "\n"
               "# A line under the server's name, and the server's Discord invite.\n"
               "loading_text = " << g_cfg.loadingText << "\n"
               "discord_link = " << g_cfg.discordLink << "\n\n"
               "# Staff, by Discord id (comma between ids). Admins: the admin menu in game\n"
               "# (F5 teleport to a player, F6 a vehicle). Moderators: teleport only.\n"
               "admins = \n"
               "moderators = \n";
    }

    // Asks one question in the console; Enter keeps `fallback`.
    std::string Ask(const char* question, const std::string& fallback)
    {
        std::printf("%s [%s]: ", question, fallback.c_str());
        std::fflush(stdout);
        std::string answer;
        if (!std::getline(std::cin, answer))
            return fallback;
        answer = Trim(answer);
        return answer.empty() ? fallback : answer;
    }

    bool Yes(const std::string& s) { return !s.empty() && (s[0] == 'y' || s[0] == 'Y' || s[0] == 'o' || s[0] == 'O' || s[0] == '1'); }

    // First launch: the setup questions, then server.cfg is written.
    void Wizard()
    {
        std::printf("\n  ===== VIMP server: first setup / premiere configuration =====\n"
                    "  Press Enter to keep the value in [brackets].\n"
                    "  Appuie sur Entree pour garder la valeur entre [crochets].\n\n");
        g_cfg.name = Clean(Ask("Server name / Nom du serveur", g_cfg.name), 64);
        g_cfg.maxPlayers = std::clamp(std::atoi(Ask("Max players / Joueurs max", std::to_string(g_cfg.maxPlayers)).c_str()), 1, 1024);
        const int port = std::atoi(Ask("Port (TCP)", std::to_string(g_cfg.port)).c_str());
        g_cfg.port = port > 0 && port < 65536 ? port : 30120;
        const std::string pass = Ask("Password, empty = none / Mot de passe, vide = aucun", "");
        g_cfg.password = Clean(pass, 64);
        g_cfg.listed = Yes(Ask("Show in the server list? / Visible dans la liste ? (y/n)", "y"));
        const auto folders = ResourceFolders();
        if (folders.empty())
            std::printf("  No resources yet (put mods in the \"resources\" folder, then add \"ensure <name>\" in server.cfg).\n"
                        "  Aucune ressource (mets les mods dans le dossier \"resources\", puis \"ensure <nom>\" dans server.cfg).\n");
        else
        {
            std::printf("  Resources found / Ressources trouvees:\n");
            for (std::size_t i = 0; i < folders.size(); ++i)
                std::printf("    %zu. %s\n", i + 1, folders[i].c_str());
            const std::string pick = Ask("Load which? all / none / numbers 1,3 / Lesquelles ?", "all");
            if (pick == "all" || pick == "tout")
                g_cfg.resources = folders;
            else if (pick != "none" && pick != "aucune")
            {
                std::string number;
                for (const char ch : pick + ",")
                    if (ch >= '0' && ch <= '9')
                        number += ch;
                    else if (!number.empty())
                    {
                        const std::size_t i = std::atoi(number.c_str());
                        if (i >= 1 && i <= folders.size())
                            g_cfg.resources.push_back(folders[i - 1]);
                        number.clear();
                    }
            }
        }
        std::printf("\n  server.cfg written / ecrit. Starting / Demarrage...\n\n");
    }

    void LoadConfig(bool wizard)
    {
        const fs::path cfg = ExeDir() / "server.cfg";
        if (!fs::exists(cfg))
        {
            if (wizard)
                Wizard();
            else
                g_cfg.resources = ResourceFolders();   // hosted by VIMP: every resource there (the examples)
            WriteConfig(cfg);
        }
        config_english::update(cfg);
        g_cfg.resources.clear();
        std::ifstream in(cfg);
        for (std::string line; std::getline(in, line);)
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#' || line[0] == ';')
                continue;
            if (line.rfind("set ", 0) == 0 || line.rfind("sets ", 0) == 0 || line.rfind("setr ", 0) == 0)
            {
                // set <name> <value> (convars; quotes around the value are taken off)
                std::string rest = Trim(line.substr(line.find(' ') + 1));
                const auto sp = rest.find_first_of(" \t");
                const std::string k = rest.substr(0, sp);
                std::string v = sp == std::string::npos ? std::string() : Trim(rest.substr(sp + 1));
                if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
                    v = v.substr(1, v.size() - 2);
                if (!k.empty())
                    g_convars[k] = v;
                continue;
            }
            if (line.rfind("ensure ", 0) == 0 || line.rfind("start ", 0) == 0)
            {
                const std::string r = Trim(line.substr(line.find(' ') + 1));
                if (!r.empty())
                    g_cfg.resources.push_back(r);
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
            if (const unsigned bit = replication::rule(k))
            {
                if (v == "off" || v == "0" || v == "false") ruleMask.fetch_and(~bit);
                else if (v == "on" || v == "1" || v == "true") ruleMask.fetch_or(bit);
                else Log("Expected on/off for " + k);
                continue;
            }
            if (k.rfind("sync_", 0) == 0)
            {
                const auto bit = replication::channel(k.substr(5));
                if (!bit) Log("Unknown replication setting: " + k);
                else if (v == "off" || v == "0" || v == "false") syncMask.fetch_and(~bit);
                else if (v == "on" || v == "1" || v == "true") syncMask.fetch_or(bit);
                else Log("Expected on/off for " + k);
                continue;
            }
            if (k == "name") g_cfg.name = v;
            else if (k == "motd") g_cfg.motd = v;
            else if (k == "description") g_cfg.description = v;
            else if (k == "spawn") g_cfg.spawn = v == "-6321.68 79.21 8.03 0" ? std::string("-2286.18 -675.50 10.08 3.96") : v;   // the old default: the new one
            else if (k == "player_model") g_cfg.playerModel = v;
            else if (k == "time_start")
            {
                int h = 12, m = 0;
                if (sscanf_s(v.c_str(), "%d:%d", &h, &m) >= 1 && h >= 0 && h < 24 && m >= 0 && m < 60)
                    g_cfg.timeStart = h * 60 + m;
            }
            else if (k == "time_minute_ms") g_cfg.timeMinuteMs = std::max(0, atoi(v.c_str()));
            else if (k == "voice_range") g_cfg.voiceRange = std::clamp(atoi(v.c_str()), 0, 1000);
            else if (k == "wind_direction") {
                int degrees;
                if (v == "game") g_cfg.windDirection = -1;
                else if (validation::number(v, degrees) && degrees >= 0 && degrees < 360) g_cfg.windDirection = degrees;
            }
            else if (k == "weather") g_cfg.weather = v.size() <= 64 ? v : std::string("shared");
            else if (k == "ambient_peds") g_cfg.ambient = v == "on" || v == "1" || v == "true";
            else if (k == "story") g_cfg.story = v == "on" || v == "1" || v == "true";
            else if (k == "ambient_traffic" || k == "ambient_police" || k == "ambient_trains" || k == "ambient_boats")
            {
                const int part = k == "ambient_traffic" ? 0 : k == "ambient_police" ? 1 : k == "ambient_trains" ? 2 : 3;
                g_cfg.ambientParts[part] = v.empty() ? -1 : (v == "on" || v == "1" || v == "true") ? 1 : 0;
            }
            else if (k == "block_scripts") g_cfg.blockScripts = v;
            else if (k == "country") g_cfg.country = v.substr(0, 2);
            else if (k == "banner_url")
                g_cfg.bannerUrl = v.size() <= 512 && v.rfind("https://", 0) == 0 &&
                    v.find_first_of(" \t\r\n") == std::string::npos ? v : std::string();
            else if (k == "mode") g_cfg.mode = v;
            else if (k == "port") g_cfg.port = std::atoi(v.c_str());
            else if (k == "max_players") g_cfg.maxPlayers = std::clamp(std::atoi(v.c_str()), 1, 1024);
            else if (k == "password") g_cfg.password = v;
            else if (k == "info_discord_ids") g_cfg.infoDiscordIds = v == "1" || v == "true" || v == "on" || v == "yes";
            else if (k == "public") g_cfg.listed = v == "1" || v == "true" || v == "on" || v == "yes";
            else if (k == "discord_required") g_cfg.discordRequired = !(v == "0" || v == "false" || v == "off" || v == "no");
            else if (k == "discord_client_id") g_cfg.discordClientId = v;
            else if (k == "master_list") g_cfg.masterUrl = v == "http://127.0.0.1:30110" ? std::string("http://127.0.0.1:30110") : v;   // the old default: the public list
            else if (k == "master") g_cfg.master = v == "1" || v == "true" || v == "on" || v == "yes";
            else if (k == "loading_image") g_cfg.loadingImage = v;
            else if (k == "loading_music") g_cfg.loadingMusic = v;
            else if (k == "loading_text") g_cfg.loadingText = v;
            else if (k == "discord_link") g_cfg.discordLink = v;
            else if (k == "admins") g_cfg.admins = IdList(v);
            else if (k == "moderators") g_cfg.moderators = IdList(v);
            else if (k == "master_port") g_cfg.masterPort = std::atoi(v.c_str());
            // Older keys (the central auth service, gone): ignored.
        }
    }

    // Security review, finding 21: control bytes, and the invisible or direction-changing characters (U+200B..U+200F,
    // U+2028..U+202E, U+2060..U+2069, U+FEFF) are taken out; a cut never splits a UTF-8 character.
    std::string Clean(std::string s, std::size_t max)
    {
        std::string out;
        out.reserve(s.size());
        for (std::size_t i = 0; i < s.size(); ++i)
        {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c < 32 || c == 127)
                continue;
            if (c == 0xE2 && i + 2 < s.size())
            {
                const unsigned char b = static_cast<unsigned char>(s[i + 1]), d = static_cast<unsigned char>(s[i + 2]);
                if ((b == 0x80 && ((d >= 0x8B && d <= 0x8F) || (d >= 0xA8 && d <= 0xAE))) || (b == 0x81 && d >= 0xA0 && d <= 0xA9))
                {
                    i += 2;
                    continue;
                }
            }
            if (c == 0xEF && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0xBB && static_cast<unsigned char>(s[i + 2]) == 0xBF)
            {
                i += 2;
                continue;
            }
            out += static_cast<char>(c);
        }
        if (out.size() > max)
        {
            std::size_t cut = max;
            while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80)
                --cut;   // not inside a UTF-8 character
            out.resize(cut);
        }
        return out;
    }

    // A player name the server's own lines use ("*" server notices, "Console", "Server"): refused for players.
    bool ReservedName(const std::string& n)
    {
        return n == "*" || _stricmp(n.c_str(), "console") == 0 || _stricmp(n.c_str(), "server") == 0 || _stricmp(n.c_str(), "admin") == 0;
    }

    // Security review 2026-12-17, item 2: a player's name, chat line or state value with invalid UTF-8 made every
    // game that received it end its session. Every line sent is valid UTF-8: a bad byte becomes U+FFFD.
    bool ValidUtf8(const std::string& s)
    {
        const auto* p = reinterpret_cast<const unsigned char*>(s.data());
        const std::size_t n = s.size();
        for (std::size_t i = 0; i < n;)
        {
            const unsigned char c = p[i];
            if (c < 0x80)
            {
                ++i;
                continue;
            }
            std::size_t len = 0;
            unsigned cp = 0, least = 0;
            if (c >= 0xC2 && c <= 0xDF) len = 2, cp = c & 0x1F, least = 0x80;
            else if (c >= 0xE0 && c <= 0xEF) len = 3, cp = c & 0x0F, least = 0x800;
            else if (c >= 0xF0 && c <= 0xF4) len = 4, cp = c & 0x07, least = 0x10000;
            else return false;
            if (i + len > n)
                return false;
            for (std::size_t k = 1; k < len; ++k)
            {
                if ((p[i + k] & 0xC0) != 0x80)
                    return false;
                cp = (cp << 6) | (p[i + k] & 0x3F);
            }
            if (cp < least || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                return false;
            i += len;
        }
        return true;
    }
    std::string RepairUtf8(const std::string& s)
    {
        std::string out;
        out.reserve(s.size() + 8);
        for (std::size_t i = 0; i < s.size();)
        {
            // The longest valid sequence starting here (1 to 4 bytes), else one replacement character.
            std::size_t len = 0;
            for (std::size_t k = 1; k <= 4 && i + k <= s.size(); ++k)
                if (ValidUtf8(s.substr(i, k)))
                {
                    len = k;
                    break;
                }
            if (len)
            {
                out.append(s, i, len);
                i += len;
            }
            else
            {
                out += "\xEF\xBF\xBD";
                ++i;
            }
        }
        return out;
    }

    // Lines a connection has not read yet, at most: past it, the client is not keeping up and is dropped.
    constexpr std::size_t kSendQueueBytes = 8u << 20;

    // Under c.sendLock: nothing more goes to this connection; its writer stops and its reader ends it.
    void MarkDead(Client& c, const std::string& why)
    {
        if (c.endWhy.empty())
            c.endWhy = why;
        c.dead = true;
        c.outReady.notify_all();
        shutdown(c.socket, SD_BOTH);
    }

    // The connection's writer thread (item 3): sends the queued frames in order. A send still waits 3 s at most
    // (SO_SNDTIMEO, accept loop); a failed send marks the connection dead. Once the connection is closing (kicked
    // or ended), what is queued goes out for 2 s at most, then the socket is shut so its reader ends.
    void WriteLoop(Client* c)
    {
        std::unique_lock<std::mutex> l(c->sendLock);
        for (;;)
        {
            c->outReady.wait(l, [&] { return c->dead.load() || c->closing || !c->outQueue.empty(); });
            if (c->dead.load() || c->outQueue.empty() || (c->closing && GetTickCount64() - c->closingAt > 2000))
                break;
            std::string data = std::move(c->outQueue.front());
            c->outQueue.pop_front();
            l.unlock();
            bool ok = true;
            int error = 0;
            for (const char *at = data.data(), *end = at + data.size(); at < end;)
            {
                const int n = send(c->socket, at, static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(end - at), 1u << 20)), 0);
                if (n <= 0)
                {
                    error = WSAGetLastError();
                    ok = false;
                    break;
                }
                at += n;
            }
            l.lock();
            c->outBytes -= data.size();
            if (!ok)
            {
                if (c->endWhy.empty())
                    c->endWhy = "sending to it failed, Windows error " + std::to_string(error);
                c->dead = true;
            }
            c->outReady.notify_all();
        }
        c->dead = true;
        c->outQueue.clear();
        c->outBytes = 0;
        c->outReady.notify_all();
        l.unlock();
        shutdown(c->socket, SD_BOTH);
    }

    // A kicked connection: the lines already queued (its KICK reason) go out, then it is shut (WriteLoop).
    void CloseAfterSend(Client& c)
    {
        {
            std::lock_guard<std::mutex> l(c.sendLock);
            if (!c.closing)
            {
                c.closing = true;
                c.closingAt = GetTickCount64();
            }
        }
        c.outReady.notify_all();
    }

    // Security review, findings 2 and 10, and 2026-12-17 item 3. Send never touches the socket: the line is
    // filtered, checked, encrypted and queued, and the connection's writer thread sends it. A connection with
    // more than kSendQueueBytes not yet read is dropped; only its own reader waits for room, and only for the
    // loading files (ASSETDATA, FDATA). A budget of 24 MB a second per connection for everything but positions
    // and the loading files: past it, lines are dropped (logged once).
    // Bounded in-memory history. Never forward raw handshake, address or identity lines.
    std::mutex auditLock;
    std::deque<std::pair<unsigned long long, std::string>> auditRows;
    unsigned long long auditSequence = 0;
    void AdminAudit(const std::string& event)
    {
        SYSTEMTIME t{};
        GetLocalTime(&t);
        char stamp[24];
        snprintf(stamp, sizeof(stamp), "%02u:%02u:%02u  ", unsigned(t.wHour), unsigned(t.wMinute), unsigned(t.wSecond));
        std::lock_guard<std::mutex> guard(auditLock);
        auditRows.emplace_back(++auditSequence, stamp + Clean(event, 140));
        if (auditRows.size() > 100) auditRows.pop_front();
    }

    void Send(Client& c, const std::string& original)
    {
        if (c.dead.load())
            return;
        if (original.rfind("KICK\t", 0) == 0) AdminAudit("Access refused or session ended by server");
        std::unique_lock<std::mutex> l(c.sendLock);
        if (c.dead.load() || c.closing)
            return;
        // Resolve the current mask under sendLock so concurrent Lua changes
        // cannot send an older set of permissions after a newer one.
        const auto mask = replication::effective(syncMask.load() & c.receiveMask.load());
        std::string filtered;
        if (original == "SYNCFLAGS") filtered = "SYNCFLAGS\t1\t" + std::to_string(mask);
        else if (!replication::filter(mask, original, filtered)) return;
        std::string repaired;
        const std::string* picked = filtered.empty() ? &original : &filtered;
        if (!ValidUtf8(*picked))
        {
            repaired = RepairUtf8(*picked);
            picked = &repaired;
        }
        const std::string& line = *picked;
        // The loading files are sent by the player's own reader in a loop: it waits for room in the queue (the
        // client's own download speed), 10 s at most. The nonce order stays the queue order: sealed after the wait.
        if (line.rfind("ASSETDATA\t", 0) == 0 || line.rfind("FDATA\t", 0) == 0)
        {
            if (!c.outReady.wait_for(l, std::chrono::seconds(10), [&] { return c.dead.load() || c.closing || c.outBytes < kSendQueueBytes / 2; }))
            {
                MarkDead(c, "a file it asked for was not read for 10 s");
                return;
            }
            if (c.dead.load() || c.closing)
                return;
        }
        const ULONGLONG now = GetTickCount64();
        if (now - c.sendWindow > 1000)
            c.sendWindow = now, c.sentBytes = 0;
        if (original != "SYNCFLAGS" && line.rfind("POS\t", 0) != 0 && line.rfind("ASSETDATA\t", 0) != 0 && line.rfind("FDATA\t", 0) != 0 && c.sentBytes > (24u << 20))
        {
            if (!c.saidOverBudget)
            {
                c.saidOverBudget = true;
                Log(c.address + ": more than 24 MB a second asked for this connection: lines dropped");
            }
            return;
        }
        c.sentBytes += line.size() + 1;
        // Finding 1: once the client's key exchange is done, every line goes in an encrypted frame.
        std::string data = c.sec.Ready() ? c.sec.Seal(line + "\n") : line + "\n";
        if (data.empty())
        {
            MarkDead(c, "a line could not be encrypted");
            return;
        }
        if (c.outBytes + data.size() > kSendQueueBytes)
        {
            Log(c.address + ": more than " + std::to_string(kSendQueueBytes >> 20) + " MB not read by this connection: dropped");
            MarkDead(c, "it did not read what was sent to it");
            return;
        }
        c.outBytes += data.size();
        c.outQueue.push_back(std::move(data));
        c.outReady.notify_all();
    }

    // Finding 4: once a connection has joined (lobby) or attached (game), no receive timeout any more, and TCP
    // keep-alive so a dead peer is still found.
    void KeepAlive(SOCKET s)
    {
        DWORD none = 0;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&none), sizeof(none));
        BOOL on = TRUE;
        setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&on), sizeof(on));
    }

    void Broadcast(const std::string& line)
    {
        std::vector<std::shared_ptr<Client>> all;
        {
            std::lock_guard<std::mutex> l(g_lock);
            all = g_clients;
        }
        for (auto& c : all)
            if (c->joined)
                Send(*c, line);
    }

    void BroadcastGames(const std::string& line, int except);

    // This connection's Discord id is in the list (staff). Out of the connection loop: as a lambda there,
    // MSVC 14.38 hit an internal compiler error (C1001) once the loop grew.
    bool IsListed(const Client& c, const std::vector<std::string>& ids)
    {
        return !c.discordId.empty() && std::find(ids.begin(), ids.end(), c.discordId) != ids.end();
    }

    // CHAR: the character the player chose (a ped model key, 16 hex digits; 0: the server's own). Kept for
    // games that join later and passed on to the others, who draw the player with it.
    void SetCharacter(Client& c, const std::string& arg)
    {
        if (arg.size() != 16 || arg.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            return;
        {
            std::lock_guard<std::mutex> l(g_lock);
            c.character = arg == "0000000000000000" ? std::string() : arg;
        }
        BroadcastGames("CHAR\t" + std::to_string(c.id) + "\t" + arg, c.id);
    }

    // A line to every game connection but the player's own.
    void BroadcastGames(const std::string& line, int except)
    {
        std::vector<std::shared_ptr<Client>> all;
        {
            std::lock_guard<std::mutex> l(g_lock);
            all = g_clients;
            int bucket = -1;   // from a player's game: to those of its bucket
            for (auto& c : all)
                if (except > 0 && c->game && c->id == except)
                    bucket = c->bucket;
            if (bucket >= 0 && line.rfind("GONE\t", 0) != 0)
                std::erase_if(all, [&](auto& c) { return c->game && c->bucket != bucket; });
        }
        for (auto& c : all)
            if (c->game && c->id != except)
                Send(*c, line);
    }

    // The game's time of day, the same for everyone: from time_start at the server's start, at time_minute_ms
    // per game minute. "TIME <seconds after midnight> <time_minute_ms>", every 5 s to every game and to each one as it joins.
    ULONGLONG g_timeBase = 0;
    double g_timeMinutes = -1;   // at g_timeBase, when a resource set the clock
    std::mutex g_clockLock;   // a resource may set the clock (SetServerTime)
    // Under g_clockLock: minutes after midnight.
    double ClockMinutes()
    {
        if (!g_timeBase)
            g_timeBase = GetTickCount64();
        double minutes = g_timeMinutes >= 0 ? g_timeMinutes : g_cfg.timeStart;
        if (g_cfg.timeMinuteMs > 0)
            minutes += static_cast<double>(GetTickCount64() - g_timeBase) / g_cfg.timeMinuteMs;
        return std::fmod(minutes, 24.0 * 60.0);
    }
    std::string TimeLine()
    {
        std::lock_guard<std::mutex> l(g_clockLock);
        return "TIME\t" + std::to_string(static_cast<long long>(ClockMinutes() * 60.0)) + "\t" + std::to_string(g_cfg.timeMinuteMs);
    }

    // The weather, the same for every game (server.cfg weather, SetServerWeather). Mode 1 (shared): one player's
    // game tells its own weather (the game's own cycle goes on there) and the others are given it; when that
    // player leaves, another one's game takes over. Mode 0 (game): each keeps its own. Mode 2: g_weatherKey for all.
    // "WEATHER <key hex, 0: each its own> <1: this game tells its weather>", to each game as it joins and when it
    // changes. Not split by bucket: one sky for the whole server.
    std::mutex g_weatherLock;
    int g_weatherMode = 1;
    std::string g_climate;
    ULONGLONG g_climateAt = 0;
    unsigned g_weatherKey = 0;   // 0: not known yet
    int g_weatherLead = 0;       // the game telling its weather (mode 1), 0 none
    // The game's key of a weather: joaat of its lower-case name, or the key itself in hex (0x...).
    unsigned WeatherKeyOf(const std::string& name)
    {
        if (name.rfind("0x", 0) == 0 || name.rfind("0X", 0) == 0)
            return static_cast<unsigned>(std::strtoul(name.c_str() + 2, nullptr, 16));
        unsigned h = 0;
        for (const char ch : name)
        {
            h += static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(ch)));
            h += h << 10;
            h ^= h >> 6;
        }
        h += h << 3;
        h ^= h >> 11;
        h += h << 15;
        return h;
    }
    std::string WeatherLine(unsigned key, bool lead, bool shared)
    {
        char line[40];
        snprintf(line, sizeof(line), "WEATHER\t%08x\t%d", key, lead ? 1 : 0);
        return std::string(line) + (shared && g_cfg.windDirection >= 0 ? "\tW=" + std::to_string(g_cfg.windDirection) : "");
    }
    // Under no lock: the line for a game that joins; in mode 1 it leads when no game does.
    std::string WeatherFor(int id)
    {
        std::lock_guard<std::mutex> l(g_weatherLock);
        if (g_weatherMode == 1 && !g_weatherLead)
            g_weatherLead = id;
        const bool lead = g_weatherMode == 1 && g_weatherLead == id;
        return WeatherLine(g_weatherMode ? g_weatherKey : 0, lead, g_weatherMode == 1) +
            (!lead && g_weatherMode == 1 && GetTickCount64() - g_climateAt < 6000 ? g_climate : "");
    }
    // Under no lock: every game hears the weather again; in mode 1, a game that is there leads.
    void WeatherToAll()
    {
        std::vector<std::shared_ptr<Client>> games;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& c : g_clients)
                if (c->game && !c->dead)
                    games.push_back(c);
        }
        unsigned key = 0;
        int lead = 0;
        std::string climate;
        {
            std::lock_guard<std::mutex> l(g_weatherLock);
            if (g_weatherMode == 1 && std::none_of(games.begin(), games.end(), [](auto& c) { return c->id == g_weatherLead; }))
                g_weatherLead = games.empty() ? 0 : games.front()->id;
            key = g_weatherMode ? g_weatherKey : 0;
            lead = g_weatherMode == 1 ? g_weatherLead : 0;
            if (lead && GetTickCount64() - g_climateAt < 6000) climate = g_climate;
        }
        for (auto& c : games)
            Send(*c, WeatherLine(key, c->id == lead, lead != 0) + (c->id == lead ? "" : climate));
    }
    // server.cfg weather and SetServerWeather: shared, game, or a weather's name or key.
    void SetWeather(const std::string& value)
    {
        std::string v = Trim(value);
        std::transform(v.begin(), v.end(), v.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        {
            std::lock_guard<std::mutex> l(g_weatherLock);
            g_climate.clear();
            if (v.empty() || v == "shared")
            {
                if (g_weatherMode != 1)
                    g_weatherKey = 0, g_weatherLead = 0;
                g_weatherMode = 1;
            }
            else if (v == "game" || v == "off")
                g_weatherMode = 0, g_weatherKey = 0, g_weatherLead = 0;
            else
                g_weatherMode = 2, g_weatherKey = WeatherKeyOf(v), g_weatherLead = 0;
        }
        WeatherToAll();
    }
    std::string WeatherName()
    {
        std::lock_guard<std::mutex> l(g_weatherLock);
        if (g_weatherMode == 0)
            return "game";
        char key[16];
        snprintf(key, sizeof(key), "0x%08x", g_weatherKey);
        return g_weatherMode == 1 && !g_weatherKey ? "shared" : key;
    }

    // Text as a JSON string (for the events sent to the games' client scripts).
    std::string JsonText(const std::string& s)
    {
        std::string out = "\"";
        for (const char ch : s)
        {
            const unsigned char u = static_cast<unsigned char>(ch);
            if (ch == '"') out += "\\\"";
            else if (ch == '\\') out += "\\\\";
            else if (u < 0x20)
            {
                char e[8];
                sprintf_s(e, "\\u%04x", u);
                out += e;
            }
            else
                out += ch;
        }
        return out + "\"";
    }

    // A chat line to the players' games (the chat resource's chat:addMessage), to one player (id) or
    // all (-1). Author "*": a notice (no author shown).
    void ChatToGames(int target, const std::string& author, const std::string& text)
    {
        const std::string args = author == "*" ? JsonText(text) : JsonText(author) + "," + JsonText(text);
        const std::string line = "CEVENT\tchat:addMessage\t[{\"args\":[" + args + "]}]";
        std::vector<std::shared_ptr<Client>> all;
        {
            std::lock_guard<std::mutex> l(g_lock);
            all = g_clients;
        }
        for (auto& c : all)
            if (c->game && (target < 0 || c->id == target))
                Send(*c, line);
    }

    // A chat line to the lobbies and the games of everyone.
    void BroadcastChat(const std::string& author, const std::string& text)
    {
        Broadcast("CHAT\t" + author + "\t" + text);
        ChatToGames(-1, author, text);
    }

    void SendPlayers()
    {
        std::string line = "PLAYERS", profiles = "PROFILES";
        {
            std::lock_guard<std::mutex> l(g_lock);
            // Security review, finding 12 (the server's side): 128 profiles at most in the line, and no '|' in a
            // name (it separates the fields).
            int listed = 0;
            for (auto& c : g_clients)
                if (c->joined)
                {
                    line += "\t" + c->name;
                    if (++listed > 128)
                        continue;
                    std::string name = c->name;
                    std::replace(name.begin(), name.end(), '|', '/');
                    profiles += "\t" + name + "|" + c->discordId + "|" + c->discordAvatar;
                }
        }
        Broadcast(line);
        Broadcast(profiles);   // for VIMP's friends (add a player of the lobby) and their pictures
    }

    std::string RandomHex();

    // --- The loading screen's files -------------------------------------------------------------
    std::string Fnv64Hex(const std::string& data)
    {
        unsigned long long h = 1469598103934665603ull;
        for (const unsigned char ch : data)
            h = (h ^ ch) * 1099511628211ull;
        char out[17];
        sprintf_s(out, "%016llx", h);
        return out;
    }

    // A file beside the exe (or a full path), at most `limit` bytes.
    Asset ReadAsset(const std::string& name, std::size_t limit, const char* what)
    {
        Asset a;
        if (name.empty())
            return a;
        fs::path path = fs::path(std::u8string(name.begin(), name.end()));
        if (path.is_relative())
            path = ExeDir() / path;
        std::error_code ec;
        const auto size = fs::file_size(path, ec);
        if (ec || size == 0 || size > limit)
        {
            Log(std::string("loading ") + what + " \"" + name + "\" not used: " + (ec ? "not found" : "too big (at most " + std::to_string(limit / 1048576) + " MB)"));
            return a;
        }
        std::ifstream in(path, std::ios::binary);
        a.bytes.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        a.hash = Fnv64Hex(a.bytes);
        Log(std::string("loading ") + what + ": " + name + " (" + std::to_string(a.bytes.size() / 1024) + " KB)");
        return a;
    }

    void ReadLoadingAssets()
    {
        // Empty picture: none, the server makes its own. Empty music: none.
        const std::string image = g_cfg.loadingImage;
        const std::string music = g_cfg.loadingMusic;
        g_loadingImage = ReadAsset(image, 8u << 20, "picture");
        g_loadingMusic = ReadAsset(music, 30u << 20, "music");
    }

    std::string Base64(const char* data, std::size_t size)
    {
        static const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((size + 2) / 3 * 4);
        for (std::size_t i = 0; i < size; i += 3)
        {
            const unsigned v = static_cast<unsigned char>(data[i]) << 16 | (i + 1 < size ? static_cast<unsigned char>(data[i + 1]) << 8 : 0) |
                               (i + 2 < size ? static_cast<unsigned char>(data[i + 2]) : 0);
            out += abc[v >> 18 & 63];
            out += abc[v >> 12 & 63];
            out += i + 1 < size ? abc[v >> 6 & 63] : '=';
            out += i + 2 < size ? abc[v & 63] : '=';
        }
        return out;
    }

    // ASSET image|music: the file in lines of base64 (ASSETDATA), then ASSETEND with its hash.
    void SendAsset(Client& c, const std::string& kind)
    {
        const Asset& a = kind == "image" ? g_loadingImage : g_loadingMusic;
        if (a.bytes.empty())
            return;
        constexpr std::size_t kChunk = 48 * 1024;
        for (std::size_t at = 0; at < a.bytes.size(); at += kChunk)
            Send(c, "ASSETDATA\t" + kind + "\t" + Base64(a.bytes.data() + at, std::min(kChunk, a.bytes.size() - at)));
        Send(c, "ASSETEND\t" + kind + "\t" + a.hash);
    }

    // The resources' files (manifest "files"): FILES <count> <bytes>, one FILE <resource> <file>
    // <size> <hash> each, then FILESEND. VIMP keeps them on the PC and asks only for the ones it lacks (FGET).
    void SendFileList(Client& c)
    {
        const auto files = vimp::script::DataFiles();
        unsigned long long total = 0;
        for (const auto& d : files)
            total += d.size;
        Send(c, "FILES\t" + std::to_string(files.size()) + "\t" + std::to_string(total));
        for (const auto& d : files)
            Send(c, "FILE\t" + d.resource + "\t" + d.file + "\t" + std::to_string(d.size) + "\t" + d.hash);
        Send(c, "FILESEND");
    }

    // FGET <resource> <file>: the file in lines of base64 (FDATA), then FEND <resource> <file> <hash>.
    // Only a file of the list above; one at a time (the reader of this player waits while it goes out).
    void SendDataFile(Client& c, const std::string& arg)
    {
        const auto sep = arg.find('\t');
        vimp::script::DataFile d;
        if (sep == std::string::npos || !vimp::script::FindDataFile(arg.substr(0, sep), arg.substr(sep + 1), d))
        {
            Send(c, "FEND\t" + (sep == std::string::npos ? arg : arg.substr(0, sep) + "\t" + arg.substr(sep + 1)) + "\t-");
            return;
        }
        std::ifstream in(d.path, std::ios::binary);
        constexpr std::size_t kChunk = 48 * 1024;
        std::string buf(kChunk, '\0');
        while (in && !c.dead.load())
        {
            in.read(buf.data(), static_cast<std::streamsize>(kChunk));
            const auto got = static_cast<std::size_t>(in.gcount());
            if (!got)
                break;
            Send(c, "FDATA\t" + Base64(buf.data(), got));
        }
        Send(c, "FEND\t" + d.resource + "\t" + d.file + "\t" + d.hash);
    }

    // A lobby connection that has joined: its id and session token for its game (SESSION).
    std::string PublicId();
    std::string WorldLine();
    // The resources server.cfg starts ("ensure"), comma separated, for the server list's details.
    std::string ResourceList()
    {
        std::string out;
        for (const std::string& r : g_cfg.resources)
        {
            std::string clean;
            for (const char ch : r)
                if (ch != '\t' && ch != ',' && ch != '\r' && ch != '\n')
                    clean += ch;
            if (!clean.empty() && out.size() + clean.size() < 600)
                out += (out.empty() ? "" : ",") + clean;
        }
        return out;
    }
    void Joined(Client& c)
    {
        {
            std::lock_guard<std::mutex> l(g_lock);   // finding 18: read by AttachGame under the lock
            c.joined = true;
            if (!c.id)
                c.id = ++g_nextId;
            c.session = RandomHex();
        }
        AdminAudit("Joined #" + std::to_string(c.id) + "  " + c.name);
        KeepAlive(c.socket);   // finding 4: a joined lobby may stay quiet
        Send(c, "WELCOME\t" + g_cfg.name + "\t" + g_cfg.motd + "\t" + PublicId());
        Send(c, "SESSION\t" + c.session + "\t" + std::to_string(c.id));
        // LOADING <picture hash> <music hash> <line> <Discord> <picture bytes> <music bytes>: VIMP asks
        // for the files it lacks (ASSET), and shows how much of them has arrived.
        Send(c, "LOADING\t" + g_loadingImage.hash + "\t" + g_loadingMusic.hash + "\t" + g_cfg.loadingText + "\t" + g_cfg.discordLink + "\t" +
                    std::to_string(g_loadingImage.bytes.size()) + "\t" + std::to_string(g_loadingMusic.bytes.size()));
        SendFileList(c);
    }

    // The resources may refuse a player (playerConnecting); then KICK with their reason.
    bool Admit(Client& c)
    {
        if (!c.id)
            c.id = ++g_nextId;
        std::string kick;
        if (!vimp::script::PlayerConnecting(c.id, c.name, kick))
        {
            Send(c, "KICK\t" + (kick.empty() ? std::string("Refused by the server.") : kick));
            Log(c.name + " from " + c.address + ": refused by a resource (" + kick + ")");
            return false;
        }
        return true;
    }

    // GAME <token>: the game's own connection takes the identity of the lobby that owns the token.
    // The client scripts (VIMP.asi's Lua): CSCRIPT <resource> <file> <base64>, then CSTART <resource>.
    std::string Base64(const std::string& in)
    {
        static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((in.size() + 2) / 3 * 4);
        size_t i = 0;
        for (; i + 2 < in.size(); i += 3)
        {
            const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8) | static_cast<unsigned char>(in[i + 2]);
            out += k[(v >> 18) & 63];
            out += k[(v >> 12) & 63];
            out += k[(v >> 6) & 63];
            out += k[v & 63];
        }
        if (i + 1 == in.size())
        {
            const unsigned v = static_cast<unsigned char>(in[i]) << 16;
            out += k[(v >> 18) & 63];
            out += k[(v >> 12) & 63];
            out += "==";
        }
        else if (i + 2 == in.size())
        {
            const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8);
            out += k[(v >> 18) & 63];
            out += k[(v >> 12) & 63];
            out += k[(v >> 6) & 63];
            out += '=';
        }
        return out;
    }

    std::vector<std::string> ClientScriptLines(const std::string& resource)
    {
        std::vector<std::string> lines;
        std::string last;
        for (const auto& f : vimp::script::ClientFiles(resource))
        {
            if (!last.empty() && last != f.resource)
                lines.push_back("CSTART\t" + last);
            last = f.resource;
            lines.push_back("CSCRIPT\t" + f.resource + "\t" + f.file + "\t" + Base64(f.code));
        }
        if (!last.empty())
            lines.push_back("CSTART\t" + last);
        return lines;
    }

    // VEH <owner> <model> <x> <y> <z> <heading>: a world vehicle, as the games read it.
    // Security review, finding 3: a number of the world (a position, a heading): finite and within 100 km.
    bool WorldFloat(float v) { return std::isfinite(v) && std::fabs(v) < 100000.0f; }

    std::string VehicleLine(const WorldVehicle& v)
    {
        char pos[192];
        snprintf(pos, sizeof(pos), "%.3f\t%.3f\t%.3f\t%.3f", v.x, v.y, v.z, v.heading);
        return "VEH\t" + std::to_string(v.owner) + "\t" + v.model + "\t" + pos + "\t" + std::to_string(v.key);
    }

    // Under g_lock: one more world vehicle; past 64, the oldest parked one goes.
    WorldVehicle& AddWorldVehicle(WorldVehicle v)
    {
        if (g_nextVehicleKey == 2147483647) g_nextVehicleKey = 0;
        do { v.key = ++g_nextVehicleKey; } while (std::any_of(g_worldVehicles.begin(), g_worldVehicles.end(), [&](const WorldVehicle& w) { return w.key == v.key; }));
        g_worldVehicles.push_back(v);
        while (g_worldVehicles.size() > 64)
        {
            const auto old = std::find_if(g_worldVehicles.begin(), g_worldVehicles.end(), [&](const WorldVehicle& w) { return !w.driver && w.key != v.key; });
            if (old == g_worldVehicles.end())
                break;
            g_worldVehicles.erase(old);
        }
        return g_worldVehicles.back();
    }

    // Called under g_lock. Match the client's 3D election, excluding stale players and other instances.
    bool PopulationLeader(const Client& c)
    {
        if (!c.recent()) return false;
        for (const auto& other : g_clients)
            if (other->game && other->id < c.id && other->bucket == c.bucket && other->recent() &&
                c.position().nearTo(other->position(), 150)) return false;
        return true;
    }

    WorldVehicle* FindWorldVehicle(int key)
    {
        if (!key)
            return nullptr;
        for (WorldVehicle& v : g_worldVehicles)
            if (v.key == key)
                return &v;
        return nullptr;
    }

    bool AttachGame(Client& c, const std::string& token)
    {
        std::vector<std::shared_ptr<Client>> others;
        {
            std::lock_guard<std::mutex> l(g_lock);
            // Security review, finding 17: compared in constant time.
            const auto same = [&](const std::string& a) {
                if (a.size() != token.size() || a.empty())
                    return false;
                unsigned char diff = 0;
                for (std::size_t i = 0; i < a.size(); ++i)
                    diff |= static_cast<unsigned char>(a[i] ^ token[i]);
                return diff == 0;
            };
            const auto lobby = std::find_if(g_clients.begin(), g_clients.end(), [&](auto& o) { return o->joined && same(o->session); });
            if (lobby == g_clients.end())
                return false;
            // One game per player: an older game connection of the same player is dropped.
            for (auto& o : g_clients)
                if (o->game && o->id == (*lobby)->id)
                    shutdown(o->socket, SD_BOTH);
            c.id = (*lobby)->id;
            c.name = (*lobby)->name;
            c.discordId = (*lobby)->discordId;
            c.receiveMask.store((*lobby)->receiveMask.load());
            c.ownRules.store((*lobby)->ownRules.load());
            c.ownRulesOn.store((*lobby)->ownRulesOn.load());
            c.bucket = (*lobby)->bucket;   // item 6: the routing bucket survives a reconnection
            c.game = true;
            for (auto& o : g_clients)   // item 6: only the players of its own bucket are shown to it
                if (o->game && o->id != c.id && !o->lastPos.empty() && o->bucket == c.bucket)
                    others.push_back(o);
            // The older connection is not gone yet: what it drove is theirs again on this one.
            for (WorldVehicle& v : g_worldVehicles)
                if (v.driver == c.id)
                    v.driver = 0, v.heldFor = c.id, v.heldUntil = GetTickCount64() + kHoldLostMs;
        }
        BOOL noDelay = TRUE;   // small lines 20 times a second: no Nagle delay
        setsockopt(c.socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
        {
            // The host: both ends of the connection are this PC.
            sockaddr_storage near_{}, far_{};
            int nearSize = sizeof(near_), farSize = sizeof(far_);
            if (getsockname(c.socket, reinterpret_cast<sockaddr*>(&near_), &nearSize) == 0 &&
                getpeername(c.socket, reinterpret_cast<sockaddr*>(&far_), &farSize) == 0 && near_.ss_family == far_.ss_family)
            {
                if (near_.ss_family == AF_INET)
                    c.host = reinterpret_cast<sockaddr_in&>(near_).sin_addr.s_addr == reinterpret_cast<sockaddr_in&>(far_).sin_addr.s_addr;
                else if (near_.ss_family == AF_INET6)
                    c.host = std::memcmp(&reinterpret_cast<sockaddr_in6&>(near_).sin6_addr, &reinterpret_cast<sockaddr_in6&>(far_).sin6_addr, 16) == 0;
            }
        }
        Send(c, "GAMEOK\t" + std::to_string(c.id));
        Send(c, "SYNCFLAGS");
        Send(c, "RULES\t" + std::to_string(c.Rules()));
        // ROLE admin|moderator: the game's admin menu (F5 teleport, F6 vehicle) for this player.
        const auto in = [&](const std::vector<std::string>& ids) { return !c.discordId.empty() && std::find(ids.begin(), ids.end(), c.discordId) != ids.end(); };
        if (in(g_cfg.admins))
            Send(c, "ROLE\tadmin");
        else if (in(g_cfg.moderators))
            Send(c, "ROLE\tmoderator");

        std::vector<std::string> outfits;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& o : others)
                if (!o->dead && !o->lastPos.empty())
                    outfits.push_back("POS\t" + std::to_string(o->id) + "\t" + o->name + "\t" + o->lastPos);
            for (auto& o : others)
                if (!o->outfit.empty())
                    outfits.push_back("OUTFIT\t" + std::to_string(o->id) + "\t" + o->outfit);
            for (auto& o : others)
                if (!o->look.empty())
                    outfits.push_back("LOOK\t" + std::to_string(o->id) + "\t" + o->look);
            for (auto& o : others)
                if (!o->damage.empty())
                    outfits.push_back("DMG\t" + std::to_string(o->id) + "\t" + o->damage);
            for (auto& o : others)
                if (!o->character.empty())
                    outfits.push_back("CHAR\t" + std::to_string(o->id) + "\t" + o->character);
        }
        for (const std::string& line : outfits)
            Send(c, line);
        {
            std::vector<std::string> props;
            {
                std::lock_guard<std::mutex> l(g_lock);
                for (const auto& p : g_props) if (p.first == c.bucket) props.push_back(p.second);
            }
            for (const std::string& line : props)
                Send(c, line);
        }
        Send(c, TimeLine());
        Send(c, WeatherFor(c.id));
        Send(c, "VOICECFG\t" + std::to_string(g_cfg.voiceRange));
        std::vector<std::string> vehicles;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (const WorldVehicle& v : g_worldVehicles)
                if (!v.driver && v.bucket == c.bucket) {
                    if (!v.damage.empty()) vehicles.push_back("DMG\t0\t" + v.damage);
                    if (!v.look.empty()) vehicles.push_back("LOOK\t0\t" + v.look);
                    vehicles.push_back(VehicleLine(v));
                }
        }
        for (const std::string& line : vehicles)
            Send(c, line);
        for (const std::string& line : vimp::script::StateLines())
            Send(c, line);
        // Every running resource's client scripts, for this game's Lua.
        for (const std::string& line : ClientScriptLines(std::string()))
            Send(c, line);
        return true;
    }

    // Vehicles players made (the admin menu's /car): VEH <model> <x> <y> <z> <heading> from that game,
    // relayed to the others as VEH <id> <model> <x> <y> <z> <heading> so the vehicle is there for everyone
    // at once (before, the others saw it only once its owner drove it). The last 64 are kept and sent to
    // games that join later.
    void RelayVehicle(Client& c, const std::string& arg)
    {
        if (arg.empty() || arg.size() > 120)
            return;
        int fields = 1;
        for (const char ch : arg)
        {
            if (ch == '\t')
                ++fields;
            else if (!(std::isdigit(static_cast<unsigned char>(ch)) || ch == '-' || ch == '.' || ch == 'e' || ch == 'E' || ch == '+'))
                return;
        }
        if (fields != 5)
            return;
        const ULONGLONG now = GetTickCount64();
        if (now - c.vehWindow > 10000)
            c.vehWindow = now, c.vehs = 0;
        if (++c.vehs > 10)
            return;   // ten a player every 10 s at most
        std::string line;
        {
            WorldVehicle v;
            v.owner = c.id;
            std::array<validation::Text, 5> values;
            validation::Point center;
            uint64_t model;
            if (validation::split(arg, values) != 5 || !validation::number(values[0], model) || !model ||
                !validation::point(values.data()+1, center) || !validation::real(values[4], v.heading)) return;
            v.model = std::to_string(model);
            v.x = center.x; v.y = center.y; v.z = center.z;
            std::lock_guard<std::mutex> l(g_lock);
            if (!c.recent() || !center.nearTo(c.position(), 200)) return;
            v.bucket = c.bucket;
            line = VehicleLine(AddWorldVehicle(v));
        }
        BroadcastGames(line, c.id);
    }

    // Security review 2026-12-17, item 4: the game's state lines, at most so many a second per connection (far
    // above what VIMP sends: POS 20 to 30, DMG 2, LOOK and OUTFIT one every few seconds). Past it, dropped; the
    // game sends its state again now and then. Only the connection's own reader uses these counters.
    // VOICE: 50 frames a second while talking.
    // CROWD: the pedestrians of a zone, two lines a second. TRAFFIC: its vehicles, five a second.
    enum RateKind { kRatePos, kRateDmg, kRateLook, kRateOutfit, kRateChar, kRateVoice, kRateCrowd, kRateTraffic, kRateSignal, kRateWeather };
    bool Allowed(Client& c, RateKind kind)
    {
        static constexpr int kPerSecond[] = { 60, 4, 2, 2, 2, 60, 4, 8, 16, 1 };
        const ULONGLONG now = GetTickCount64();
        if (now - c.rateWindow[kind] > 1000)
            c.rateWindow[kind] = now, c.rateCount[kind] = 0;
        return ++c.rateCount[kind] <= kPerSecond[kind];
    }

    // Under g_lock: the world vehicle a player drives (POS: vehicle model, owner 0 = the driver), followed: taken
    // when they get in (the parked one of that model within 8 m, else a new one), moved with them, left where
    // they get out. What every other game shows already (their copies park where the driver left).
    void TrackDriving(Client& c, const std::string& arg, int requested)
    {
        std::vector<std::string> f;
        for (size_t from = 0;;)
        {
            const size_t t = arg.find('\t', from);
            f.push_back(arg.substr(from, t == std::string::npos ? std::string::npos : t - from));
            if (t == std::string::npos)
                break;
            from = t + 1;
        }
        const bool driving = f.size() >= 8 && !f[5].empty() && f[5] != "0" && atoi(f[7].c_str()) == 0;
        WorldVehicle* cur = FindWorldVehicle(c.driveKey);
        if (!driving)
        {
            if (cur && cur->driver == c.id)
                cur->driver = 0;
            c.driveKey = 0;
            return;
        }
        const float x = static_cast<float>(atof(f[0].c_str())), y = static_cast<float>(atof(f[1].c_str()));
        const float z = static_cast<float>(atof(f[2].c_str())), heading = static_cast<float>(atof(f[3].c_str()));
        if (!WorldFloat(x) || !WorldFloat(y) || !WorldFloat(z) || !WorldFloat(heading) || f[5].size() > 20 ||
            f[5].find_first_not_of("0123456789") != std::string::npos)
            return;   // finding 3: never stored
        if (cur && (cur->model != f[5] || (requested && requested != cur->key)))
        {
            if (cur->driver == c.id)
                cur->driver = 0;
            cur = nullptr;
        }
        if (!cur)
        {
            float best = 8.0f * 8.0f;
            for (WorldVehicle& v : g_worldVehicles)
            {
                if ((requested && requested != v.key) || v.bucket != c.bucket || v.model != f[5] || (v.driver && v.driver != c.id) || fabsf(v.z - z) > 6.0f)
                    continue;
                const float d = (v.x - x) * (v.x - x) + (v.y - y) * (v.y - y);
                if (d < best)
                    best = d, cur = &v;
            }
            // Back after a lost connection: they drove on meanwhile.
            if (WorldVehicle* held = requested ? FindWorldVehicle(requested) : nullptr;
                !cur && held && held->HeldFor(c.id) && !held->driver && held->bucket == c.bucket && held->model == f[5])
                cur = held;
            if (!cur)
            {
                if (requested) { c.driveKey = 0; return; }
                // Item 4: a new vehicle model in each POS made a new world vehicle each time. These count with
                // VEH: ten new vehicles a player every 10 s at most.
                const ULONGLONG now = GetTickCount64();
                if (now - c.vehWindow > 10000)
                    c.vehWindow = now, c.vehs = 0;
                if (++c.vehs > 10)
                {
                    c.driveKey = 0;
                    return;
                }
                WorldVehicle v;
                v.owner = c.id;
                v.bucket = c.bucket;
                v.model = f[5];
                cur = &AddWorldVehicle(v);
            }
        }
        cur->driver = c.id;
        cur->heldFor = 0;
        cur->x = x, cur->y = y, cur->z = z, cur->heading = heading;
        c.driveKey = cur->key;
    }

    // Under g_lock: a game left: the vehicle its player drove stays where they left it.
    void ReleaseDriving(Client& c)
    {
        c.passengerKey = 0;
        c.passengerSeat = -1;
        if (WorldVehicle* v = FindWorldVehicle(c.driveKey); v && v->driver == c.id)
            v->driver = 0, v->heldFor = c.id, v->heldUntil = GetTickCount64() + kHoldLostMs;
        c.driveKey = 0;
    }

    // VEHCLEAR <x> <y> <z> <radius> from a staff member's game (the admin menu's /clear): the parked world
    // vehicles there go for everyone, also for games that join later.
    void ClearVehicles(Client& c, const std::string& arg)
    {
        float x = 0, y = 0, z = 0, r = 0;
        if (sscanf_s(arg.c_str(), "%f\t%f\t%f\t%f", &x, &y, &z, &r) != 4 || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
            !(r > 0.0f && r <= 500.0f))
            return;
        const auto staff = [&](const std::vector<std::string>& ids) { return !c.discordId.empty() && std::find(ids.begin(), ids.end(), c.discordId) != ids.end(); };
        if (!staff(g_cfg.admins) && !staff(g_cfg.moderators))
            return;
        int n = 0;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto it = g_worldVehicles.begin(); it != g_worldVehicles.end();)
            {
                const bool near_ = it->bucket == c.bucket && !it->driver && (it->x - x) * (it->x - x) + (it->y - y) * (it->y - y) + (it->z - z) * (it->z - z) < r * r;
                n += near_ ? 1 : 0;
                it = near_ ? g_worldVehicles.erase(it) : it + 1;
            }
        }
        char line[160];
        sprintf_s(line, "VEHCLEAR\t%.2f\t%.2f\t%.2f\t%.1f", x, y, z, r);
        BroadcastGames(line, c.id);
        Log(c.name + ": cleared " + std::to_string(n) + " world vehicle(s)");
    }

    // VEHDEL <x> <y> <z>: a player's game removed a vehicle that player made or drove first.
    void DeleteOwnVehicle(Client& c, const std::string& arg)
    {
        float x = 0, y = 0, z = 0;
        if (sscanf_s(arg.c_str(), "%f\t%f\t%f", &x, &y, &z) != 3 || !WorldFloat(x) || !WorldFloat(y) || !WorldFloat(z))
            return;
        {
            std::lock_guard<std::mutex> l(g_lock);
            const auto near_ = std::find_if(g_worldVehicles.begin(), g_worldVehicles.end(), [&](const WorldVehicle& v) {
                return v.bucket == c.bucket && v.owner == c.id && (!v.driver || v.driver == c.id) &&
                       (v.x - x) * (v.x - x) + (v.y - y) * (v.y - y) + (v.z - z) * (v.z - z) < 25.0f; });
            if (near_ == g_worldVehicles.end())
                return;
            // Security review 2026-12-17, item 7: the others clear where the vehicle really is, not the place the
            // sender gave (up to 5 m away, which could take another vehicle there with it).
            x = near_->x, y = near_->y, z = near_->z;
            g_worldVehicles.erase(near_);
        }
        char line[160];
        snprintf(line, sizeof(line), "VEHCLEAR\t%.2f\t%.2f\t%.2f\t2.0", x, y, z);
        BroadcastGames(line, c.id);
    }

    // POS from a game: checked (numbers only, a few fields), kept, relayed to the other games.
    void RelayPos(Client& c, std::string arg)
    {
        if (arg.size() > 380) return;
        std::string flight;
        const auto launch = arg.find("\tFLIGHT\t");
        if (launch != std::string::npos) {
            if (!validation::flight(validation::Text(arg).substr(launch+8))) return;
            flight = arg.substr(launch);
            arg.resize(launch);
        }
        std::string spin;
        const auto marker = arg.find("\tSPIN\t");
        if (marker != std::string::npos) {
            if (!validation::spin(validation::Text(arg).substr(marker+6))) return;
            spin = arg.substr(marker);
            arg.resize(marker);
        }
        // A known vehicle key is only a request. Validate the original POS separately.
        int requested = 0;
        int preferred = -1;
        const auto tabs = std::count(arg.begin(), arg.end(), '\t');
        if (tabs == 21) {
            const auto end = arg.rfind('\t');
            if (!validation::number(validation::Text(arg).substr(end + 1), preferred) || preferred < 0 || preferred > 2) return;
            arg.resize(end);
        }
        if (tabs == 20 || tabs == 21) {
            const auto end = arg.rfind('\t');
            if (!validation::number(validation::Text(arg).substr(end + 1), requested) || requested <= 0) return;
            arg.resize(end);
        }
        std::string acknowledgement;
        validation::Point pos;
        const int fields = validation::position(arg, pos);
        if (!fields || ((!spin.empty() || !flight.empty()) && fields != 20)) return;
        const float x = pos.x, y = pos.y;
        // Interest areas (many players): a move goes at full rate (20 Hz) to the players within
        // kNear metres (a game shows the others within 424 m), and to the others only now and then
        // (their map still shows where everyone is): once a second, every 5 s past 64 players.
        constexpr float kNear = 450.0f;
        std::string line = "POS\t" + std::to_string(c.id) + "\t" + c.name + "\t";
        const auto role = arg.substr(arg.rfind('\t') + 1);
        const unsigned long long now = GetTickCount64();
        std::vector<std::shared_ptr<Client>> to;
        {
            std::lock_guard<std::mutex> l(g_lock);
            const auto priorRide = c.rideId;
            const int priorKey = c.driveKey;
            static unsigned nextRide = 0; // guarded by g_lock, zero means no driver
            if (fields == 6 && (role == "-1" || role == "-3")) {
                if (!c.rideId) {
                    if (++nextRide == 0) ++nextRide;
                    c.rideId = nextRide;
                }
            } else {
                c.rideId = 0;
            }
            int vehicle = 0, seat = -1;
            std::array<validation::Text, 20> f{};
            if (fields == 20) {
                validation::split(arg, f);
                unsigned flags = 0;
                int owner = 0;
                validation::number(f[15], flags);
                validation::number(f[7], owner);
                if (!spin.empty() && (!(flags & 256u) || owner || f[5] == "0")) return;
                const bool seated = (flags & 1u) != 0;
                if (!flight.empty() && (seated || f[16] == "0" || owner || f[5] != "0")) return;
                if (preferred >= 0 && !owner) return;
                if (seated != (owner != 0 || f[5] != "0") || (owner && f[5] != "0") || (requested && !seated)) return;
                if (owner) {
                    if (owner == c.id) return;
                    const auto driver = std::find_if(g_clients.begin(), g_clients.end(), [&](const auto& other) {
                        return other->game && other->id == owner && other->bucket == c.bucket && other->recent();
                    });
                    if (driver == g_clients.end() || !pos.nearTo((*driver)->position(), 12)) return;
                    const auto* car = FindWorldVehicle((*driver)->driveKey);
                    if (!car || car->driver != owner || car->bucket != c.bucket || (requested && requested != car->key)) return;
                    vehicle = car->key;
                    // Keep the reservation through subsequent updates, independent of packet order.
                    std::array<bool, 3> used{};
                    for (const auto& other : g_clients)
                        if (other.get() != &c && other->game && other->bucket == c.bucket &&
                            other->passengerKey == vehicle && other->recent() &&
                            other->passengerSeat >= 0 && other->passengerSeat < 3)
                            used[other->passengerSeat] = true;
                    if (c.passengerKey == vehicle && c.passengerSeat >= 0 && c.passengerSeat < 3 && !used[c.passengerSeat])
                        seat = c.passengerSeat;
                    else if (preferred >= 0 && !used[preferred]) seat = preferred;
                    else for (int i = 0; i < 3; ++i) if (!used[i]) { seat = i; break; }
                    if (seat < 0) return;
                } else if (requested) {
                    const auto* car = FindWorldVehicle(requested);
                    if (!car || car->bucket != c.bucket || car->model != f[5] || (car->driver && car->driver != c.id)) return;
                    if (requested != priorKey && !car->HeldFor(c.id) && !pos.nearTo({car->x, car->y, car->z}, 8)) return;
                }
            }
            TrackDriving(c, arg, requested);
            c.passengerKey = seat >= 0 ? vehicle : 0;
            c.passengerSeat = seat;
            if (c.driveKey) {
                vehicle = c.driveKey;
                if (priorKey != vehicle) {
                    acknowledgement = "VEHKEY\t" + std::to_string(vehicle) + "\t" + std::string(f[8]);
                }
            } else if (fields == 20 && seat < 0) {
                if (f[5] != "0") return;
            }
            c.lastPos = c.rideId ? arg + "\t" + std::to_string(c.rideId) : arg;
            if (vehicle) c.lastPos += "\tRID\t" + std::to_string(vehicle) + "\t" + std::to_string(seat) + spin;
            line += c.lastPos + flight;
            if (priorKey != c.driveKey || priorRide != c.rideId) {
                const auto* car = FindWorldVehicle(c.driveKey);
                c.look = car && car->driver == c.id ? car->look : std::string{};
                c.damage = car && car->driver == c.id ? car->damage : std::string{};
            }
            c.pz = pos.z;
            c.positionAt = now;
            c.combat.observe(arg, now);
            c.px = x;
            c.py = y;
            c.placed = true;
            const unsigned long long farEvery = g_clients.size() > 64 ? 5000 : 1000;
            for (auto& o : g_clients)
            {
                if (!o->game || o->id == c.id || o->bucket != c.bucket)
                    continue;
                const float dx = o->px - x, dy = o->py - y;
                const bool closeBy = !o->placed || dx * dx + dy * dy <= kNear * kNear;
                unsigned long long& last = o->farSent[c.id];
                if (closeBy || now - last >= farEvery)
                {
                    last = now;
                    to.push_back(o);
                }
            }
        }
        if (!acknowledgement.empty()) Send(c, acknowledgement);
        for (auto& o : to)
            Send(*o, line);
    }

    int JoinedCount()
    {
        std::lock_guard<std::mutex> l(g_lock);
        return static_cast<int>(std::count_if(g_clients.begin(), g_clients.end(), [](auto& c) { return c->joined; }));
    }

    // --- Discord: whose access token a player gave (no secret: Discord says it) ---------------
    std::wstring Wide(const std::string& s)
    {
        if (s.empty())
            return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }

    // An HTTPS request to discord.com; returns the body ("" on failure).
    std::string Https(const wchar_t* method, const std::wstring& path, const std::string& body, const std::wstring& headers)
    {
        std::string result;
        HINTERNET session = WinHttpOpen(L"VIMP-Server", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return result;
        WinHttpSetTimeouts(session, 8000, 8000, 8000, 8000);
        if (HINTERNET conn = WinHttpConnect(session, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0))
        {
            if (HINTERNET req = WinHttpOpenRequest(conn, method, path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE))
            {
                if (WinHttpSendRequest(req, headers.c_str(), static_cast<DWORD>(-1), const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                                       static_cast<DWORD>(body.size()), 0) &&
                    WinHttpReceiveResponse(req, nullptr))
                {
                    char buf[4096];
                    DWORD read = 0;
                    while (result.size() < 64 * 1024 && WinHttpReadData(req, buf, sizeof(buf), &read) && read)
                        result.append(buf, read);
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
        WinHttpCloseHandle(session);
        return result;
    }

    std::string JsonString(const std::string& json, const std::string& key)
    {
        const auto k = json.find("\"" + key + "\"");
        if (k == std::string::npos)
            return {};
        auto at = json.find(':', k);
        if (at == std::string::npos)
            return {};
        ++at;
        while (at < json.size() && (json[at] == ' ' || json[at] == '\t'))
            ++at;
        if (at >= json.size() || json[at] != '"')
            return {};   // null, a number: not a string
        const auto end = json.find('"', at + 1);
        return end == std::string::npos ? std::string() : json.substr(at + 1, end - at - 1);
    }

    struct DiscordUser { std::string id, name, avatar; };

    // The player's access token (VIMP's Discord app, scope identify) -> who they are; an empty id
    // when Discord refuses it or it was made for another app.
    DiscordUser DiscordMe(const std::string& token)
    {
        DiscordUser u;
        if (token.empty() || token.size() > 200 || token.find_first_of("\r\n\t ") != std::string::npos)
            return u;
        const std::string me = Https(L"GET", L"/api/oauth2/@me", "", L"Authorization: Bearer " + Wide(token) + L"\r\n");
        const auto app = me.find("\"application\"");
        const auto user = me.find("\"user\"");
        if (app == std::string::npos || user == std::string::npos)
            return u;
        if (JsonString(me.substr(app), "id") != g_cfg.discordClientId)
            return u;
        const std::string part = me.substr(user);
        u.id = JsonString(part, "id");
        u.name = JsonString(part, "global_name").empty() ? JsonString(part, "username") : JsonString(part, "global_name");
        u.avatar = JsonString(part, "avatar");
        return u;
    }

    // 16 random bytes as hex (the system's generator).
    std::string RandomHex()
    {
        unsigned char b[16] = {};
        BCryptGenRandom(nullptr, b, sizeof(b), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        std::string h;
        char x[3];
        for (unsigned char c : b)
        {
            sprintf_s(x, "%02x", c);
            h += x;
        }
        return h;
    }

    std::string FormValue(const std::string& form, const std::string& key)
    {
        const std::string k = key + "=";
        for (std::size_t at = 0; at < form.size();)
        {
            std::size_t end = form.find('&', at);
            if (end == std::string::npos)
                end = form.size();
            if (form.compare(at, k.size(), k) == 0)
            {
                std::string v = form.substr(at + k.size(), end - at - k.size()), out;
                for (std::size_t i = 0; i < v.size(); ++i)
                    if (v[i] == '%' && i + 2 < v.size())
                    {
                        out += static_cast<char>(std::strtol(v.substr(i + 1, 2).c_str(), nullptr, 16));
                        i += 2;
                    }
                    else
                        out += v[i] == '+' ? ' ' : v[i];
                return out;
            }
            at = end + 1;
        }
        return {};
    }

    // An http(s) request; returns the body ("" on failure).
    std::string HttpRequest(const wchar_t* method, const std::string& url, const std::string& form)
    {
        std::string result;
        std::wstring wurl = Wide(url);
        URL_COMPONENTS u{ sizeof(u) };
        wchar_t host[256] = {}, path[1024] = {};
        u.lpszHostName = host;
        u.dwHostNameLength = 256;
        u.lpszUrlPath = path;
        u.dwUrlPathLength = 1024;
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &u))
            return result;
        HINTERNET session = WinHttpOpen(L"VIMP-Server", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return result;
        WinHttpSetTimeouts(session, 8000, 8000, 8000, 8000);
        if (HINTERNET conn = WinHttpConnect(session, host, u.nPort, 0))
        {
            if (HINTERNET req = WinHttpOpenRequest(conn, method, path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                   u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0))
            {
                if (WinHttpSendRequest(req, L"Content-Type: application/x-www-form-urlencoded\r\n", static_cast<DWORD>(-1), const_cast<char*>(form.data()),
                                       static_cast<DWORD>(form.size()), static_cast<DWORD>(form.size()), 0) &&
                    WinHttpReceiveResponse(req, nullptr))
                {
                    char buf[4096];
                    DWORD read = 0;
                    while (result.size() < 256 * 1024 && WinHttpReadData(req, buf, sizeof(buf), &read) && read)
                        result.append(buf, read);
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
        WinHttpCloseHandle(session);
        return result;
    }

    // --- Bans: bans.txt beside the exe, "<discord id>\t<name>\t<reason>\t<ip>\t<pc 1>\t<pc 2>" per line
    std::mutex g_banLock;

    std::vector<std::vector<std::string>> ReadBans()
    {
        std::vector<std::vector<std::string>> out;
        std::ifstream in(ExeDir() / "bans.txt");
        for (std::string line; std::getline(in, line);)
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#')
                continue;
            std::vector<std::string> f;
            for (std::size_t from = 0;;)
            {
                const auto t = line.find('\t', from);
                f.push_back(Trim(line.substr(from, t == std::string::npos ? std::string::npos : t - from)));
                if (t == std::string::npos)
                    break;
                from = t + 1;
            }
            while (f.size() < 6)
                f.push_back({});
            out.push_back(f);
        }
        return out;
    }

    // Banned when any one of the Discord id, the IP address or the PC's hashes is in bans.txt.
    std::string BanReason(const std::string& discordId, const std::string& ip, const std::string& hw1, const std::string& hw2)
    {
        std::lock_guard<std::mutex> l(g_banLock);
        for (const auto& b : ReadBans())
        {
            const bool hit = (!discordId.empty() && b[0] == discordId) || (!ip.empty() && b[3] == ip) || (!hw1.empty() && (b[4] == hw1 || b[5] == hw1)) ||
                             (!hw2.empty() && (b[4] == hw2 || b[5] == hw2));
            if (hit)
                return b[2].empty() ? std::string("Banned from this server.") : "Banned from this server: " + b[2];
        }
        return {};
    }

    // This server's salt for the PC hashes (server.id beside the exe, made once).
    std::string g_salt;
    // WORLD <x> <y> <z> <heading> <model key hex>: the arrival point and the players' model, for the game.
    unsigned long long ModelKeyOf(const std::string& name)
    {
        // A model's key: MurmurHash3 x64 128 (seed 0) of its lower-case name, low half, as the game keys them.
        if (name.rfind("0x", 0) == 0 || name.rfind("0X", 0) == 0)
            return std::strtoull(name.c_str() + 2, nullptr, 16);
        std::string d;
        for (const char ch : name)
            d += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const auto rotl = [](unsigned long long x, int r) { return (x << r) | (x >> (64 - r)); };
        const auto fmix = [](unsigned long long k) {
            k ^= k >> 33;
            k *= 0xff51afd7ed558ccdull;
            k ^= k >> 33;
            k *= 0xc4ceb9fe1a85ec53ull;
            k ^= k >> 33;
            return k;
        };
        const unsigned long long c1 = 0x87c37b91114253d5ull, c2 = 0x4cf5ad432745937full;
        unsigned long long h1 = 0, h2 = 0;
        const std::size_t len = d.size(), blocks = len / 16;
        const auto* data = reinterpret_cast<const unsigned char*>(d.data());
        for (std::size_t i = 0; i < blocks; ++i)
        {
            unsigned long long k1, k2;
            memcpy(&k1, data + i * 16, 8);
            memcpy(&k2, data + i * 16 + 8, 8);
            k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1;
            h1 = rotl(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52dce729;
            k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2;
            h2 = rotl(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495ab5;
        }
        const unsigned char* tail = data + blocks * 16;
        unsigned long long k1 = 0, k2 = 0;
        switch (len & 15)
        {
        case 15: k2 ^= static_cast<unsigned long long>(tail[14]) << 48; [[fallthrough]];
        case 14: k2 ^= static_cast<unsigned long long>(tail[13]) << 40; [[fallthrough]];
        case 13: k2 ^= static_cast<unsigned long long>(tail[12]) << 32; [[fallthrough]];
        case 12: k2 ^= static_cast<unsigned long long>(tail[11]) << 24; [[fallthrough]];
        case 11: k2 ^= static_cast<unsigned long long>(tail[10]) << 16; [[fallthrough]];
        case 10: k2 ^= static_cast<unsigned long long>(tail[9]) << 8; [[fallthrough]];
        case 9: k2 ^= static_cast<unsigned long long>(tail[8]); k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2; [[fallthrough]];
        case 8: k1 ^= static_cast<unsigned long long>(tail[7]) << 56; [[fallthrough]];
        case 7: k1 ^= static_cast<unsigned long long>(tail[6]) << 48; [[fallthrough]];
        case 6: k1 ^= static_cast<unsigned long long>(tail[5]) << 40; [[fallthrough]];
        case 5: k1 ^= static_cast<unsigned long long>(tail[4]) << 32; [[fallthrough]];
        case 4: k1 ^= static_cast<unsigned long long>(tail[3]) << 24; [[fallthrough]];
        case 3: k1 ^= static_cast<unsigned long long>(tail[2]) << 16; [[fallthrough]];
        case 2: k1 ^= static_cast<unsigned long long>(tail[1]) << 8; [[fallthrough]];
        case 1: k1 ^= static_cast<unsigned long long>(tail[0]); k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1; break;
        default: break;
        }
        h1 ^= len; h2 ^= len;
        h1 += h2; h2 += h1;
        h1 = fmix(h1); h2 = fmix(h2);
        h1 += h2;
        return h1;
    }
    std::string WorldLine()
    {
        float x = 0, y = 0, z = 0, h = 0;
        std::istringstream(g_cfg.spawn) >> x >> y >> z >> h;
        char line[160];
        snprintf(line, sizeof(line), "WORLD\t%.2f\t%.2f\t%.2f\t%.3f\t%llx\t%d\t%d\t", x, y, z, h, g_cfg.playerModel.empty() ? 0ull : ModelKeyOf(Trim(g_cfg.playerModel)),
                 g_cfg.ambient ? 1 : 0, g_cfg.story ? 1 : 0);
        std::string scripts = g_cfg.blockScripts;
        for (char& ch : scripts)
            if (ch == '\t' || ch == '\r' || ch == '\n')
                ch = ' ';
        // Then the parts of the game's own world that are off, in hex: 1 traffic, 2 pedestrians, 4 police,
        // 8 trains, 16 boats (older games read only ambient_peds above).
        unsigned off = g_cfg.ambient ? 0u : 2u;
        const unsigned bits[4] = { 1u, 4u, 8u, 16u };
        for (int i = 0; i < 4; ++i)
            if (g_cfg.ambientParts[i] == 0 || (g_cfg.ambientParts[i] < 0 && !g_cfg.ambient))
                off |= bits[i];
        char parts[16];
        snprintf(parts, sizeof(parts), "\t%x", off);
        return line + scripts.substr(0, 1000) + parts;
    }

    // The server's public id (16 hex digits, from server.id but not revealing it): VIMP's cache folder for it.
    std::string PublicId()
    {
        unsigned long long h = 1469598103934665603ull;
        for (const char ch : "vimp-public-id:" + g_salt)
            h = (h ^ static_cast<unsigned char>(ch)) * 1099511628211ull;
        char out[17];
        snprintf(out, sizeof(out), "%016llx", h);
        return out;
    }
    void LoadSalt()
    {
        std::ifstream in(ExeDir() / "server.id");
        std::getline(in, g_salt);
        g_salt = Trim(g_salt);
        if (g_salt.size() < 16)
        {
            g_salt = RandomHex();
            std::ofstream(ExeDir() / "server.id", std::ios::trunc) << g_salt << "\n";
        }
    }

    void WriteBans(const std::vector<std::vector<std::string>>& bans)
    {
        std::ofstream out(ExeDir() / "bans.txt", std::ios::trunc);
        out << "# Banned players: <discord id> <tab> <name> <tab> <reason> <tab> <ip> <tab> <pc 1> <tab> <pc 2>. Console: ban, unban, bans.\n";
        for (const auto& b : bans)
            out << b[0] << '\t' << b[1] << '\t' << b[2] << '\t' << b[3] << '\t' << b[4] << '\t' << b[5] << '\n';
    }

    // --- The master server list (with "master = 1") ----------------------------------------------
    struct Listed { std::string address, name, mode, players, maxPlayers, access; std::time_t seen = 0; std::string version, key, details; };
    std::mutex g_listLock;
    std::map<std::string, Listed> g_listed;

    // Asks ip:port for its INFO line (the master checks a server answers before listing it).
    std::string ProbeInfo(const std::string& ip, int port, std::string& key)
    {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(ip.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
            return {};
        std::string line;
        // Security review, finding 1: first over the encrypted channel, so the list knows the server's identity key
        // for sure (signed by it) and hands it to the players with the address. A server older than 1.3.0 does
        // not answer that: it is asked again in clear text and listed without a key (players see its version).
        for (int attempt = 0; attempt < 2 && line.rfind("INFO\t", 0) != 0; ++attempt)
        {
            line.clear();
            key.clear();
            SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
            if (s == INVALID_SOCKET)
                break;
            DWORD timeout = 4000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            if (connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen)) == 0)
            {
                char chunk[1024];
                if (attempt == 0)
                {
                    vimp_sec::Channel ch;
                    std::string rest, error, plain;
                    if (vimp_sec::ClientHandshake(s, ch, {}, key, rest, error) && ch.Send(s, "INFO\n"))
                    {
                        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                        bool ok = ch.Open(rest, plain);
                        // Security review 2026-12-17, item 13: the decrypted text is bounded too (many small frames
                        // without a line end kept it growing while 'rest' stayed small).
                        for (int n; ok && plain.find('\n') == std::string::npos && rest.size() < 16384 && plain.size() < 16384 &&
                                    (n = recv(s, chunk, sizeof(chunk), 0)) > 0;)
                        {
                            rest.append(chunk, n);
                            ok = ch.Open(rest, plain);
                        }
                        if (ok)
                            line = plain;
                    }
                    if (line.rfind("INFO\t", 0) != 0)
                        key.clear();
                }
                else
                {
                    send(s, "INFO\n", 5, 0);
                    for (int n; line.find('\n') == std::string::npos && line.size() < 8192 && (n = recv(s, chunk, sizeof(chunk), 0)) > 0;)
                        line.append(chunk, n);
                }
            }
            closesocket(s);
            if (const auto nl = line.find('\n'); nl != std::string::npos)
                line.erase(nl);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
        }
        freeaddrinfo(res);
        return line.rfind("INFO\t", 0) == 0 ? line : std::string();
    }

    // The master list's bans: banned_servers.txt beside Launch Server.exe, one "ip" or "ip:port" a line
    // (# comments). Read at each heartbeat, so an edit applies at once; a banned server is never listed.
    bool MasterBanned(const std::string& ip, int port)
    {
        std::ifstream in(ExeDir() / "banned_servers.txt");
        const std::string full = ip + ":" + std::to_string(port);
        for (std::string line; std::getline(in, line);)
        {
            line = Trim(line.substr(0, line.find('#')));
            if (!line.empty() && (line == ip || line == full))
                return true;
        }
        return false;
    }

    // One HTTP request: POST /heartbeat (port) -> "OK" when the server answers INFO;
    // GET /list -> one line per server seen in the last 3 minutes:
    // "S\t<address>\t<name>\t<mode>\t<players>\t<max>\t<open|password>\t<version>\t<identity key>" (version: VIMP's,
    // empty before 0.1.1), then "SIG\t<the list's identity key>\t<signature of everything before this line>".
    void MasterRequest(SOCKET s, std::string peer)
    {
        DWORD timeout = 10000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        std::string req;
        char chunk[2048];
        std::size_t headEnd = std::string::npos, need = 0;
        for (;;)
        {
            const int n = recv(s, chunk, sizeof(chunk), 0);
            if (n <= 0)
                break;
            req.append(chunk, n);
            if (req.size() > 16 * 1024)
                break;
            if (headEnd == std::string::npos && (headEnd = req.find("\r\n\r\n")) != std::string::npos)
            {
                std::string lower = req.substr(0, headEnd);
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const auto cl = lower.find("content-length:");
                need = headEnd + 4 + (cl == std::string::npos ? 0 : static_cast<std::size_t>(std::atoi(lower.c_str() + cl + 15)));
            }
            if (headEnd != std::string::npos && req.size() >= need)
                break;
        }
        std::string answer = "FAIL\tbad request";
        if (headEnd != std::string::npos)
        {
            const std::string first = req.substr(0, req.find("\r\n"));
            const std::string body = req.substr(headEnd + 4);
            const std::time_t now = std::time(nullptr);
            if (first.rfind("POST /heartbeat ", 0) == 0)
            {
                const int port = std::atoi(FormValue(body, "port").c_str());
                std::string key;
                const std::string info = port > 0 && port < 65536 && !MasterBanned(peer, port) ? ProbeInfo(peer, port, key) : std::string();
                if (MasterBanned(peer, port))
                    answer = "FAIL\tthis server is banned from the VIMP server list (it does not respect the terms)";
                else if (info.empty())
                    answer = "FAIL\tyour server does not answer on " + peer + ":" + std::to_string(port) + " (open the port in your router and firewall)";
                else
                {
                    std::vector<std::string> f;
                    for (std::size_t from = 0;;)
                    {
                        const auto t = info.find('\t', from);
                        f.push_back(info.substr(from, t == std::string::npos ? std::string::npos : t - from));
                        if (t == std::string::npos)
                            break;
                        from = t + 1;
                    }
                    while (f.size() < 14)
                        f.push_back({});
                    Listed e{ peer + ":" + std::to_string(port), Clean(f[3], 64), Clean(f[4], 32), f[1], f[2], f[5] == "password" ? "password" : "open", now, Clean(f[10], 32), key, {} };
                    // Never forward INFO[6] (player identifiers).
                    e.details = "\t" + Clean(f[7], 256) + "\t" + Clean(f[8], 32) + "\t" + Clean(f[9], 600);
                    for (int i = 11; i <= 13; ++i)
                        e.details += "\t" + ((f[i] == "0" || f[i] == "1") ? f[i] : std::string());
                    if (f.size() > 14 && f[14].size() <= 512 && f[14].rfind("https://", 0) == 0)
                        e.details += "\t" + Clean(f[14], 512);
                    std::lock_guard<std::mutex> l(g_listLock);
                    if (!g_listed.count(e.address))
                        Log("master list: " + e.name + " (" + e.address + ") is listed");
                    g_listed[e.address] = e;
                    answer = "OK";
                }
            }
            else if (first.rfind("GET /list", 0) == 0 || first.rfind("POST /list", 0) == 0)
            {
                answer = "OK\n";
                std::lock_guard<std::mutex> l(g_listLock);
                for (auto it = g_listed.begin(); it != g_listed.end();)
                {
                    if (now - it->second.seen > 180)
                    {
                        it = g_listed.erase(it);
                        continue;
                    }
                    const Listed& e = it->second;
                    answer += "S\t" + e.address + "\t" + e.name + "\t" + e.mode + "\t" + e.players + "\t" + e.maxPlayers + "\t" + e.access + "\t" + e.version + "\t" +
                              e.key + (first.rfind("GET /list?details=1 ", 0) == 0 ? e.details : std::string()) + "\n";
                    ++it;
                }
                // Security review, findings 1 and 5: the list is signed with this server's identity key, so nobody on
                // the path can change an address or a server's key in it (VIMP keeps the list's key, like a server's).
                const std::string sig = vimp_sec::Sign(g_identity.key, vimp_sec::Hash({}, { answer }));
                if (!sig.empty())
                    answer += "SIG\t" + g_identity.publicHex + "\t" + vimp_sec::Hex(sig) + "\n";
            }
        }
        const std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\nContent-Length: " +
                                  std::to_string(answer.size()) + "\r\n\r\n" + answer;
        send(s, reply.data(), static_cast<int>(reply.size()), 0);
        closesocket(s);
    }

    void MasterService()
    {
        SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(static_cast<u_short>(g_cfg.masterPort));
        a.sin_addr.s_addr = INADDR_ANY;
        if (l == INVALID_SOCKET || bind(l, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(l, 32) != 0)
        {
            Log("master list: could not listen on TCP " + std::to_string(g_cfg.masterPort));
            return;
        }
        Log("master server list on TCP " + std::to_string(g_cfg.masterPort) + " (GET /list)");
        for (;;)
        {
            sockaddr_in from{};
            int len = sizeof(from);
            SOCKET s = accept(l, reinterpret_cast<sockaddr*>(&from), &len);
            if (s == INVALID_SOCKET)
                continue;
            char ip[64] = {};
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
            // Security review, finding 4: 64 requests at a time at most (each has its own 10 s timeout).
            static std::atomic<int> busy{ 0 };
            if (busy.load() >= 64)
            {
                closesocket(s);
                continue;
            }
            ++busy;
            std::thread([s, addr = std::string(ip)] {
                MasterRequest(s, addr);
                --busy;
            }).detach();
        }
    }

    // --- Resources: what the scripts may ask of the server --------------------------------
    std::shared_ptr<Client> FindPlayer(int id, bool game = false)
    {
        std::lock_guard<std::mutex> l(g_lock);
        for (auto& c : g_clients)
            if (c->id == id && c->game == game && (game || !c->name.empty()))
                return c;
        return nullptr;
    }

    // A player's id from "<id>" or their name (case ignored): 0 when none.
    int PlayerId(const std::string& who)
    {
        if (!who.empty() && who.find_first_not_of("0123456789") == std::string::npos && who.size() < 10)
            return std::atoi(who.c_str());
        std::string want = who;
        std::transform(want.begin(), want.end(), want.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        std::lock_guard<std::mutex> l(g_lock);
        for (auto& c : g_clients)
        {
            std::string name = c->name;
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (!c->game && c->joined && name == want)
                return c->id;
        }
        return 0;
    }

    std::string OneLine(std::string s)
    {
        for (char& ch : s)
            if (ch == '\t' || ch == '\n' || ch == '\r')
                ch = ' ';
        return s;
    }

    void ConsoleCommand(const std::string& line);

    struct ServerHost : vimp::script::Host
    {
        std::vector<int> Players() override
        {
            std::vector<int> ids;
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& c : g_clients)
                if (c->joined && !c->game)
                    ids.push_back(c->id);
            std::sort(ids.begin(), ids.end());
            return ids;
        }
        std::string PlayerName(int id) override
        {
            const auto c = FindPlayer(id);
            return c ? c->name : std::string();
        }
        std::vector<std::string> PlayerIdentifiers(int id) override
        {
            std::vector<std::string> out;
            if (const auto c = FindPlayer(id))
            {
                if (!c->discordId.empty())
                    out.push_back("discord:" + c->discordId);
                out.push_back("ip:" + c->address);
            }
            return out;
        }
        std::string PlayerEndpoint(int id) override
        {
            const auto c = FindPlayer(id);
            return c ? c->address : std::string();
        }
        bool PlayerPosition(int id, float& x, float& y, float& z) override
        {
            const auto g = FindPlayer(id, true);
            if (!g)
                return false;
            std::string pos;
            {
                std::lock_guard<std::mutex> l(g_lock);
                pos = g->lastPos;
            }
            return sscanf_s(pos.c_str(), "%f\t%f\t%f", &x, &y, &z) == 3;
        }
        void DropPlayer(int id, const std::string& reason) override
        {
            if (const auto c = FindPlayer(id))
            {
                const std::string why = OneLine(reason);
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    c->dropReason = why;
                }
                Send(*c, "KICK\t" + why);
                CloseAfterSend(*c);
            }
            // Its game too: VIMP.asi closes the game with the reason (no silent reconnect).
            if (const auto g = FindPlayer(id, true))
            {
                Send(*g, "KICK\t" + OneLine(reason));
                CloseAfterSend(*g);
            }
        }
        void ClientEvent(int target, const std::string& name, const std::string& argsJson) override
        {
            // Lobby clients ignore events they do not know (they show CHAT lines, sent by Chat()).
            const std::string line = "EVENT\t" + OneLine(name) + "\t" + OneLine(argsJson);
            if (target < 0)
                Broadcast(line);
            else if (const auto c = FindPlayer(target))
                Send(*c, line);
            // The same to the player's game, for its client scripts (VIMP.asi's Lua).
            const std::string game = "CEVENT\t" + OneLine(name) + "\t" + OneLine(argsJson);
            if (target < 0)
                BroadcastGames(game, -1);
            else if (const auto g = FindPlayer(target, true))
                Send(*g, game);
        }
        void ClientResource(const std::string& name, bool started) override
        {
            if (!started)
            {
                BroadcastGames("CSTOP\t" + name, -1);
                return;
            }
            for (const std::string& line : ClientScriptLines(name))
                BroadcastGames(line, -1);
        }
        void Chat(int target, const std::string& author, const std::string& text) override
        {
            const std::string line = "CHAT\t" + Clean(OneLine(author), 48) + "\t" + Clean(OneLine(text), 400);
            if (target < 0)
                Broadcast(line);
            else if (const auto c = FindPlayer(target))
                Send(*c, line);
            else if (target == 0)
                Log("[chat to console] " + author + ": " + text);
        }
        void Log(const std::string& line) override {
            if (line.rfind("[VIMPGuard] VIMPGuard: ", 0) == 0) AdminAudit(line);
            // The resources' errors, for the admins' F2 console. The same one again: once in 10 s, so that one script
            // failing in a loop does not push the rest out of the feed.
            const auto error = line.find("] SCRIPT ERROR: ");
            if (error != std::string::npos || line.rfind("cannot start resource ", 0) == 0)
            {
                static std::mutex lock;
                static std::map<std::string, ULONGLONG> said;
                const ULONGLONG now = GetTickCount64();
                bool tell = false;
                {
                    std::lock_guard<std::mutex> l(lock);
                    if (said.size() > 200)
                        said.clear();
                    auto& at = said[line];
                    tell = !at || now - at >= 10000;
                    if (tell)
                        at = now;
                }
                if (tell)
                    for (std::size_t from = 0; from < line.size() && from < 390; from += 130)
                        AdminAudit(line.substr(from, 130));
            }
            ::Log(line);
        }
        int PlayerRole(int id) override
        {
            // server.cfg admins= / moderators= (by Discord id): 2 admin, 1 moderator, 0 a player
            const auto c = FindPlayer(id);
            if (!c)
                return 0;
            return IsListed(*c, g_cfg.admins) ? 2 : IsListed(*c, g_cfg.moderators) ? 1 : 0;
        }
        std::string Convar(const std::string& name, const std::string& fallback) override
        {
            if (const auto it = g_convars.find(name); it != g_convars.end())
                return it->second;
            if (name == "sv_hostname") return g_cfg.name;
            if (name == "sv_maxclients" || name == "sv_maxClients") return std::to_string(g_cfg.maxPlayers);
            if (name == "sv_projectDesc") return g_cfg.motd;
            if (name == "gametype") return g_cfg.mode;
            return fallback;
        }
        void Console(const std::string& line) override { ConsoleCommand(line); }
        bool PlayerState(int id, GameState& out) override
        {
            const auto g = FindPlayer(id, true);
            if (!g)
                return false;
            std::lock_guard<std::mutex> l(g_lock);
            if (g->lastPos.empty())
                return false;
            out = { g->lastPos, g->character, g->outfit, g->look, g->damage, g->bucket };
            return true;
        }
        void SetBucket(int id, int bucket) override
        {
            // Security review 2026-12-17, item 6: also kept on the player's lobby connection, so a game that
            // connects again (AttachGame) is put back in the same bucket instead of 0.
            if (const auto lobby = FindPlayer(id))
            {
                std::lock_guard<std::mutex> l(g_lock);
                lobby->bucket = bucket;
            }
            const auto me = FindPlayer(id, true);
            if (!me)
                return;
            std::vector<std::pair<std::shared_ptr<Client>, std::string>> lines;
            {
                std::lock_guard<std::mutex> l(g_lock);
                if (me->bucket == bucket)
                    return;
                ReleaseDriving(*me);
                me->placed = false;
                me->rideId = 0;
                me->lastPos.clear(); me->look.clear(); me->damage.clear();
                const auto show = [&](const std::shared_ptr<Client>& to, const Client& who) {
                    const std::string n = std::to_string(who.id);
                    if (!who.lastPos.empty())
                        lines.emplace_back(to, "POS\t" + n + "\t" + who.name + "\t" + who.lastPos);
                    const auto add = [&](const char* tag, const std::string& value) {
                        if (!value.empty())
                            lines.emplace_back(to, tag + n + "\t" + value);
                    };
                    add("CHAR\t", who.character), add("OUTFIT\t", who.outfit), add("LOOK\t", who.look), add("DMG\t", who.damage);
                };
                for (auto& o : g_clients)
                    if (o->game && o->id != id)
                    {
                        if (o->bucket == me->bucket)
                        {
                            lines.emplace_back(o, "GONE\t" + std::to_string(id));
                            lines.emplace_back(me, "GONE\t" + std::to_string(o->id));
                        }
                        else if (o->bucket == bucket)
                        {
                            show(o, *me);
                            show(me, *o);
                        }
                    }
                me->bucket = bucket;
            }
            for (auto& [to, line] : lines)
                Send(*to, line);
        }
        std::vector<Vehicle> Vehicles() override
        {
            std::lock_guard<std::mutex> l(g_lock);
            std::vector<Vehicle> out;
            for (const WorldVehicle& v : g_worldVehicles)
                out.push_back({ v.key, v.owner, v.driver, v.model, v.x, v.y, v.z, v.heading });
            return out;
        }
        int CreateVehicle(const Vehicle& want) override
        {
            WorldVehicle v;
            v.model = want.model;
            v.x = want.x, v.y = want.y, v.z = want.z, v.heading = want.heading;
            {
                std::lock_guard<std::mutex> l(g_lock);
                v.key = AddWorldVehicle(v).key;
            }
            BroadcastGames(VehicleLine(v), -1);
            return v.key;
        }
        bool DeleteVehicle(int key) override
        {
            WorldVehicle v;
            {
                std::lock_guard<std::mutex> l(g_lock);
                const auto it = std::find_if(g_worldVehicles.begin(), g_worldVehicles.end(), [&](const WorldVehicle& w) { return w.key == key && !w.driver; });
                if (it == g_worldVehicles.end())
                    return false;
                v = *it;
                g_worldVehicles.erase(it);
            }
            char line[160];
            snprintf(line, sizeof(line), "VEHCLEAR\t%.2f\t%.2f\t%.2f\t2.0", v.x, v.y, v.z);
            BroadcastGames(line, -1);
            return true;
        }
        double Clock(int& minuteMs) override
        {
            std::lock_guard<std::mutex> l(g_clockLock);
            minuteMs = g_cfg.timeMinuteMs;
            return ClockMinutes();
        }
        void SetClock(double minutes, int minuteMs) override
        {
            {
                std::lock_guard<std::mutex> l(g_clockLock);
                g_timeMinutes = minutes;
                g_cfg.timeMinuteMs = minuteMs;
                g_timeBase = GetTickCount64();
            }
            BroadcastGames(TimeLine(), -1);
        }
        std::string Weather() override { return WeatherName(); }
        void SetServerWeather(const std::string& value) override { SetWeather(value); }
        void SetConvar(const std::string& name, const std::string& value) override { g_convars[name] = OneLine(value); }
    } g_host;

    // "/<command> ..." typed by a player in the chat.
    void PlayerCommand(Client& c, const std::string& line)
    {
        std::string name = line.substr(0, line.find(' '));
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        Log("[command] " + c.name + ": /" + line);
        if (vimp::script::Command(c.id, line))
            return;
        if (name == "help")
        {
            std::string list;
            for (const std::string& cmd : vimp::script::Commands())
                if (cmd.find(' ') == std::string::npos)
                    list += (list.empty() ? "/" : ", /") + cmd;
            const std::string text = list.empty() ? std::string("No commands on this server.") : "Commands: " + list;
            Send(c, "CHAT\t*\t" + text);
            ChatToGames(c.id, "*", text);
            return;
        }
        Send(c, "CHAT\t*\tUnknown command /" + name + " (type /help).");
        ChatToGames(c.id, "*", "Unknown command /" + name + " (type /help).");
    }

    // A chat line a player typed, in the lobby (CHAT) or in the game (the chat resource's
    // _chat:messageEntered): "/..." is a command, the rest goes to everyone unless a resource cancels it.
    void PlayerChat(Client& c, const std::string& typed)
    {
        const std::string text = Clean(typed, 200);
        if (text.size() > 1 && text[0] == '/')
            PlayerCommand(c, text.substr(1));
        else if (!text.empty() && vimp::script::ChatMessage(c.id, c.name, text))
        {
            Log("[chat] " + c.name + ": " + text);
            BroadcastChat(c.name, text);
        }
    }

    // The last string of a JSON array (_chat:messageEntered's message), unescaped; "" when none.
    std::string LastJsonString(const std::string& json)
    {
        std::string last, cur;
        int depth = 0;
        for (std::size_t i = 0; i < json.size(); ++i)
        {
            const char ch = json[i];
            if (ch == '[' || ch == '{')
                ++depth;
            else if (ch == ']' || ch == '}')
                --depth;
            else if (ch == '"')
            {
                cur.clear();
                for (++i; i < json.size() && json[i] != '"'; ++i)
                {
                    if (json[i] != '\\' || i + 1 >= json.size())
                    {
                        cur += json[i];
                        continue;
                    }
                    const char e = json[++i];
                    if (e == 'n' || e == 'r' || e == 't') cur += ' ';
                    else if (e == 'u' && i + 4 < json.size())
                    {
                        const unsigned v = static_cast<unsigned>(std::strtoul(json.substr(i + 1, 4).c_str(), nullptr, 16));
                        i += 4;
                        if (v < 0x80) cur += static_cast<char>(v);
                        else if (v < 0x800) { cur += static_cast<char>(0xC0 | (v >> 6)); cur += static_cast<char>(0x80 | (v & 0x3F)); }
                        else { cur += static_cast<char>(0xE0 | (v >> 12)); cur += static_cast<char>(0x80 | ((v >> 6) & 0x3F)); cur += static_cast<char>(0x80 | (v & 0x3F)); }
                    }
                    else cur += e;
                }
                if (depth == 1)
                    last = cur;
            }
        }
        return last;
    }

    // The server's console (and ExecuteCommand from a resource): its own commands, then the resources'.
    // --- Test bots (console "bot"): fake players beside a player in game, so one person can check that the
    // others are drawn and move. They exist only as POS lines to the games, in the same full form a real game
    // sends (its clock, velocity, flags: the smooth path), 20 a second.
    //   bot [name]          walks a 6 m circle          bot run [name]     runs a 12 m circle
    //   bot drive [name]    drives a 25 m circle in the vehicle model the player last drove (or any world vehicle)
    //   bot lag             the next bots' lines come in bursts (as on a bad connection)     bot clear
    struct Bot { int id; std::string name; double cx, cy, cz, angle, radius, speed; std::string model; bool lag; };
    std::mutex g_botLock;
    std::vector<Bot> g_bots;
    bool g_botLag = false;

    void BotThread()
    {
        constexpr double kStep = 0.05, kTwoPi = 2 * 3.14159265358979;
        for (unsigned tick = 0;; ++tick)
        {
            Sleep(50);
            std::vector<Bot> bots;
            {
                std::lock_guard<std::mutex> l(g_botLock);
                for (Bot& b : g_bots)
                    b.angle = std::fmod(b.angle + b.speed * kStep / b.radius, kTwoPi);
                bots = g_bots;
            }
            const unsigned long long clock = GetTickCount64();
            for (const Bot& b : bots)
            {
                if (b.lag && tick % 6 < 3)
                    continue;   // half the lines dropped in bursts of 150 ms: the copies must stay smooth anyway
                const double x = b.cx + b.radius * std::cos(b.angle), y = b.cy + b.radius * std::sin(b.angle);
                // Going round anticlockwise: velocity (-sin a, cos a) * speed; the game's heading for that
                // direction (facing -sin h, cos h, radians) is the angle itself.
                const double vx = -std::sin(b.angle) * b.speed, vy = std::cos(b.angle) * b.speed;
                const bool driving = !b.model.empty();
                // Security review, finding 19: the numbers in a fixed buffer, the names around it as strings.
                char nums[256];
                sprintf_s(nums, "%.3f\t%.3f\t%.3f\t%.3f\t%.3f", x, y, b.cz, b.angle, b.speed);
                char tail[160];
                sprintf_s(tail, "\t200\t0\t%llu\t%.3f\t%.3f\t0.000\t0.00\t0.00\t0.00\t%d", clock, vx, vy, driving ? 9 : 8);   // 8: height not known, keep to the ground
                BroadcastGames("POS\t" + std::to_string(b.id) + "\t" + b.name + "\t" + nums + "\t" + (driving ? b.model : std::string("0")) + tail, -1);
            }
        }
    }

    void BotCommand(const std::string& raw)
    {
        static std::once_flag started;
        std::string arg = Trim(raw), mode = "walk";
        const std::string first = arg.substr(0, arg.find(' '));
        if (first == "clear" || first == "remove")
        {
            std::vector<Bot> gone;
            {
                std::lock_guard<std::mutex> l(g_botLock);
                gone.swap(g_bots);
            }
            for (const Bot& b : gone)
                BroadcastGames("GONE\t" + std::to_string(b.id), -1);
            Log(std::to_string(gone.size()) + " test bot(s) removed");
            return;
        }
        if (first == "lag")
        {
            g_botLag = !g_botLag;
            Log(std::string("bot lag ") + (g_botLag ? "on: the next bots send in bursts" : "off"));
            return;
        }
        if (first == "walk" || first == "run" || first == "drive")
        {
            mode = first;
            arg = arg.size() > first.size() ? Trim(arg.substr(first.size())) : std::string();
        }
        std::string pos, nearName, model;
        int nearId = 0;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& c : g_clients)
                if (c->game && !c->lastPos.empty())
                {
                    pos = c->lastPos;
                    nearName = c->name;
                    nearId = c->id;
                    break;
                }
            // The vehicle to drive: the one this player made or drove last, else any world vehicle.
            for (auto it = g_worldVehicles.rbegin(); it != g_worldVehicles.rend() && model.empty(); ++it)
                if (it->owner == nearId)
                    model = it->model;
            if (model.empty() && !g_worldVehicles.empty())
                model = g_worldVehicles.back().model;
        }
        float x = 0, y = 0, z = 0;
        if (pos.empty() || sscanf_s(pos.c_str(), "%f\t%f\t%f", &x, &y, &z) != 3)
        {
            Log("bot: nobody is in the game yet (press Play in VIMP first)");
            return;
        }
        if (mode == "drive" && model.empty())
        {
            Log("bot drive: no vehicle known yet: make one (F1 > Vehicles, or /car) or drive one, then try again");
            return;
        }
        const double radius = mode == "drive" ? 25.0 : mode == "run" ? 12.0 : 6.0;
        const double speed = mode == "drive" ? 12.0 : mode == "run" ? 5.5 : 1.4;
        std::call_once(started, [] { std::thread(BotThread).detach(); });
        // The circle's centre beside the player: the bot starts at the player's side, never on them.
        // Each bot starts a little further round its circle: two drive bots no longer share the same place.
        static int botCount = 0;
        const double start = 3.14159265358979 + 1.1 * (botCount++ % 5);
        Bot b{ ++g_nextId, Clean(arg.empty() ? "Bot" : arg, 24), x + radius + 3.0, y, z, start, radius, speed,
               mode == "drive" ? model : std::string(), g_botLag };
        if (b.name.empty())
            b.name = "Bot";
        {
            std::lock_guard<std::mutex> l(g_botLock);
            b.name += " " + std::to_string(g_bots.size() + 1);
            g_bots.push_back(b);
        }
        Log("test bot \"" + b.name + "\" (id " + std::to_string(b.id) + ") " + (mode == "drive" ? "drives" : mode == "run" ? "runs" : "walks") +
            " a " + std::to_string(static_cast<int>(radius)) + " m circle beside " + nearName + (b.lag ? " (lag)" : "") +
            "; \"bot clear\" removes the bots");
    }

    void ConsoleCommand(const std::string& raw)
    {
        const std::string line = Trim(raw);
        if (line.empty())
            return;
        std::string cmd = line.substr(0, line.find(' '));
        std::transform(cmd.begin(), cmd.end(), cmd.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const std::string arg = line.size() > cmd.size() ? Trim(line.substr(cmd.size())) : std::string();
        if (cmd == "help")
        {
            Log("console: help, status, say <text>, kick <id> [reason], ban <id | discord id> [reason], unban <discord id | ip>, bans, bot [walk|run|drive] [name] | bot lag | bot clear (test players), start | stop | restart | ensure <resource>, resources, refresh, quit");
            std::string list;
            for (const std::string& c : vimp::script::Commands())
                list += (list.empty() ? "" : ", ") + c;
            if (!list.empty())
                Log("resource commands: " + list);
        }
        else if (cmd == "status")
        {
            const auto ids = g_host.Players();
            Log(std::to_string(ids.size()) + "/" + std::to_string(g_cfg.maxPlayers) + " players on \"" + g_cfg.name + "\" (TCP " + std::to_string(g_cfg.port) + ")");
            for (const int id : ids)
                Log("  [" + std::to_string(id) + "] " + g_host.PlayerName(id) + "  " + g_host.PlayerEndpoint(id) + (FindPlayer(id, true) ? "  in game" : "  in the lobby"));
        }
        else if (cmd == "ban" && !arg.empty())
        {
            // ban <player id | discord id> [reason]
            const std::string who = arg.substr(0, arg.find(' '));
            const std::string reason = arg.size() > who.size() ? Trim(arg.substr(who.size())) : std::string();
            std::string discordId = who, name, ip, hw1, hw2;
            const auto c = who.size() < 10 || who.find_first_not_of("0123456789") != std::string::npos ? FindPlayer(PlayerId(who)) : nullptr;
            if (c)
            {
                discordId = c->discordId;
                name = c->name;
                ip = c->address;
                hw1 = c->hw1;
                hw2 = c->hw2;
            }
            else if (who.find_first_not_of("0123456789") != std::string::npos)
                discordId.clear();
            if (discordId.empty() && ip.empty())
                Log("ban: " + who + " is not a player id (see status) or a Discord id");
            else
            {
                {
                    std::lock_guard<std::mutex> l(g_banLock);
                    auto bans = ReadBans();
                    if (!discordId.empty())
                        bans.erase(std::remove_if(bans.begin(), bans.end(), [&](auto& b) { return b[0] == discordId; }), bans.end());
                    bans.push_back({ discordId, name, OneLine(reason), ip, hw1, hw2 });
                    WriteBans(bans);
                }
                Log("banned " + (name.empty() ? discordId : name) + ": Discord " + (discordId.empty() ? "-" : discordId) + ", IP " + (ip.empty() ? "-" : ip) +
                    ", PC " + (hw1.empty() && hw2.empty() ? "-" : "yes"));
                std::vector<std::shared_ptr<Client>> hit;
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    for (auto& o : g_clients)
                        if (!o->game && ((!discordId.empty() && o->discordId == discordId) || (!ip.empty() && o->address == ip) ||
                                         (!hw1.empty() && o->hw1 == hw1) || (!hw2.empty() && o->hw2 == hw2)))
                            hit.push_back(o);
                }
                for (auto& o : hit)   // (and the same PC / IP under another account)
                    g_host.DropPlayer(o->id, reason.empty() ? "Banned from this server." : "Banned from this server: " + reason);
            }
        }
        else if (cmd == "unban" && !arg.empty())
        {
            std::lock_guard<std::mutex> l(g_banLock);
            auto bans = ReadBans();
            const auto before = bans.size();
            // unban <discord id | ip>: every line with it goes (its IP and PC with it).
            bans.erase(std::remove_if(bans.begin(), bans.end(), [&](auto& b) { return b[0] == arg || b[3] == arg; }), bans.end());
            WriteBans(bans);
            Log(bans.size() < before ? "unbanned " + arg : "unban: " + arg + " is not banned");
        }
        else if (cmd == "bans")
        {
            std::lock_guard<std::mutex> l(g_banLock);
            const auto bans = ReadBans();
            Log(std::to_string(bans.size()) + " banned");
            for (const auto& b : bans)
                Log("  " + (b[0].empty() ? std::string("-") : b[0]) + "  " + b[1] + "  IP " + (b[3].empty() ? std::string("-") : b[3]) + (b[2].empty() ? "" : "  (" + b[2] + ")"));
        }
        else if (cmd == "bot" || cmd == "bots")
            BotCommand(arg);
        else if (cmd == "say" && !arg.empty())
            BroadcastChat("Console", Clean(arg, 200));
        else if (cmd == "kick" && !arg.empty())
        {
            // kick <player id | name> [reason]
            const auto sp = arg.find(' ');
            const int id = PlayerId(arg.substr(0, sp));
            if (!FindPlayer(id))
                Log("kick: no player " + arg.substr(0, sp));
            else
                g_host.DropPlayer(id, sp == std::string::npos ? "Kicked by the server." : Trim(arg.substr(sp + 1)));
        }
        else if ((cmd == "start" || cmd == "ensure") && !arg.empty())
        {
            if (cmd == "ensure")
                vimp::script::Restart(arg);
            else
                vimp::script::Start(arg);
        }
        else if (cmd == "stop" && !arg.empty())
        {
            if (!vimp::script::Stop(arg))
                Log("stop: " + arg + " is not running");
        }
        else if (cmd == "restart" && !arg.empty())
            vimp::script::Restart(arg);
        else if (cmd == "resources" || cmd == "refresh")
        {
            std::string running, available;
            for (const auto& r : vimp::script::Running())
                running += (running.empty() ? "" : ", ") + r;
            for (const auto& r : vimp::script::Available())
                available += (available.empty() ? "" : ", ") + r;
            Log("resources running: " + (running.empty() ? std::string("none") : running));
            Log("resources in the folder: " + (available.empty() ? std::string("none") : available));
        }
        else if (cmd == "quit" || cmd == "exit")
        {
            Log("stopping the server");
            vimp::script::Shutdown();
            std::exit(0);
        }
        else if (!vimp::script::Command(0, line))
            Log("unknown command: " + cmd + " (type help)");
    }

    // --- One client ---------------------------------------------------------------------
    // Finding 17: wrong GAME sessions per address: past 5 in a minute, that address waits a minute.
    std::mutex g_attemptLock;
    std::map<std::string, std::pair<ULONGLONG, int>> g_gameAttempts;   // address -> (first failure, count)
    bool GameAttemptsBlocked(const std::string& address)
    {
        std::lock_guard<std::mutex> l(g_attemptLock);
        const auto it = g_gameAttempts.find(address);
        if (it == g_gameAttempts.end())
            return false;
        if (GetTickCount64() - it->second.first > 60000)
        {
            g_gameAttempts.erase(it);
            return false;
        }
        return it->second.second >= 5;
    }
    void GameAttemptFailed(const std::string& address)
    {
        std::lock_guard<std::mutex> l(g_attemptLock);
        if (g_gameAttempts.size() > 4096)
            g_gameAttempts.clear();
        auto& a = g_gameAttempts[address];
        if (!a.first || GetTickCount64() - a.first > 60000)
            a = { GetTickCount64(), 0 };
        if (++a.second == 5)
            Log("game sessions from " + address + ": 5 wrong ones in a minute, refused for a minute");
    }

    // How late the server itself runs, for a player's network debug (PING <n>): the worst of this second and the one
    // before. Two parts: its threads and the clients' lock, and one round of the resources' scripts.
    struct Lateness
    {
        std::mutex lock;
        ULONGLONG second = 0;
        unsigned now = 0, before = 0;
        void Add(unsigned ms)
        {
            std::lock_guard<std::mutex> l(lock);
            Turn();
            now = std::max(now, ms);
        }
        unsigned Worst()
        {
            std::lock_guard<std::mutex> l(lock);
            Turn();
            return std::max(now, before);
        }
    private:
        void Turn()
        {
            const ULONGLONG s = GetTickCount64() / 1000;
            if (s == second)
                return;
            before = s == second + 1 ? now : 0;
            now = 0;
            second = s;
        }
    };
    Lateness g_late, g_scriptsLate;
    std::atomic<ULONGLONG> g_scriptsSince{ 0 };   // the round of the scripts going on now began then, 0 none
    unsigned ScriptsLate()
    {
        const ULONGLONG since = g_scriptsSince.load();
        return std::max(g_scriptsLate.Worst(), since ? static_cast<unsigned>(GetTickCount64() - since) : 0u);
    }
    void WatchLateness()
    {
        for (;;)
        {
            const ULONGLONG from = GetTickCount64();
            Sleep(50);
            {
                std::lock_guard<std::mutex> l(g_lock);
            }
            const ULONGLONG took = GetTickCount64() - from;
            g_late.Add(took > 66 ? static_cast<unsigned>(took - 50) : 0u);   // 16 ms: the clock's own step
        }
    }

    void Serve(std::shared_ptr<Client> c)
    {
        std::string buffer, wire;   // wire: encrypted bytes not yet a whole frame (finding 1)
        char chunk[4096];
        bool helloed = false, guestRequested = false;
        // The first reason is the one that counts: what follows a failed send is only its consequence.
        const auto because = [&c](const std::string& why) {
            std::lock_guard<std::mutex> l(c->sendLock);
            if (c->endWhy.empty())
                c->endWhy = why;
        };
        for (;;)
        {
            const int n = recv(c->socket, chunk, sizeof(chunk), 0);
            if (n <= 0 || c->closing)
            {
                const int error = n < 0 ? WSAGetLastError() : 0;
                because(c->closing ? "closed by the server" : n == 0 ? "closed by the player's game"
                                                                     : "connection lost, Windows error " + std::to_string(error));
                break;
            }
            // Security review 2026-12-17, item 5: a line is 128 KB at most once the player is in (a client
            // script's event carries up to 64 KB, SEVENT), 16 KB before (HELLO, DISCORD, GAME, INFO). The encrypted
            // bytes waiting for the rest of a frame are bounded the same way (they could reach 16 MB before login).
            const std::size_t lineCap = c->joined || c->game ? 128 * 1024 : 16 * 1024;
            if (c->sec.Ready())
            {
                wire.append(chunk, n);
                if (wire.size() > lineCap + 8192 || !c->sec.Open(wire, buffer))
                {
                    because("an encrypted frame was too big or damaged");
                    break;   // a frame changed, replayed or too big: the connection ends
                }
            }
            else
                buffer.append(chunk, n);
            if (buffer.size() > lineCap)
            {
                because("a line was too long");
                break;   // a line that never ends
            }
            // The lines are read from 'at' and the buffer is cut once afterwards (one erase per line was quadratic).
            std::size_t at = 0;
            for (auto nl = buffer.find('\n'); nl != std::string::npos; nl = buffer.find('\n', at))
            {
                std::string line = buffer.substr(at, nl - at);
                at = nl + 1;
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                const auto tab = line.find('\t');
                const std::string cmd = line.substr(0, tab);
                const std::string arg = tab == std::string::npos ? std::string() : line.substr(tab + 1);
                // Security review, finding 1: the key exchange (vimp_secure.h). Whatever came after the client's
                // line is already encrypted.
                if (cmd == "VIC1" && !c->sec.Ready() && !helloed)
                {
                    if (!vimp_sec::ServerHandshake(c->socket, g_identity, line, c->sec))
                        goto done;
                    wire = buffer.substr(at);   // what came after the client's line is already encrypted
                    buffer.clear();
                    at = 0;
                    if (!c->sec.Open(wire, buffer))
                        goto done;
                    continue;
                }
                // Only the public card (INFO) in clear text: the password, the Discord sign-in, the session token
                // and the game never cross the network unencrypted.
                if (!c->sec.Ready() && cmd != "INFO")
                {
                    if (cmd == "HELLO" || cmd == "GAME")
                        vimp_sec::SendRaw(c->socket, std::string(cmd == "GAME" ? "GAMEFAIL" : "KICK") +
                                                         "\tThis server needs an encrypted connection: update VIMP (1.3.0 or newer).\n");
                    goto done;
                }
                if (cmd == "INFO")
                {
                    // A hidden server (public = 0) does not show in server lists.
                    if (g_cfg.listed)
                    {
                        std::string ids;
                        {
                            std::lock_guard<std::mutex> l(g_lock);
                            // Security review, findings 5 and 16: anyone may ask INFO (the list, every launcher), so
                            // the players' Discord ids are only in it when the server owner says so.
                            if (g_cfg.infoDiscordIds)
                                for (auto& o : g_clients)
                                    if (o->joined && !o->discordId.empty())
                                        ids += (ids.empty() ? "" : ",") + o->discordId;
                        }
                        Send(*c, "INFO\t" + std::to_string(JoinedCount()) + "\t" + std::to_string(g_cfg.maxPlayers) + "\t" + g_cfg.name + "\t" + g_cfg.mode +
                                     "\t" + (g_cfg.password.empty() ? "open" : "password") + "\t" + ids + "\t" +
                                     (g_cfg.description.empty() ? g_cfg.motd : g_cfg.description) + "\t" + g_cfg.country + "\t" + ResourceList() + "\t" +
                                     VI_MP_VERSION_STR + "\t" + (g_cfg.story ? "1" : "0") + "\t" +
                                     (g_cfg.ambient ? "1" : "0") + "\t" + (g_cfg.discordRequired ? "1" : "0") + "\t" + g_cfg.bannerUrl);
                    }
                    goto done;
                }
                if (cmd == "GAME" && !helloed && !c->game)
                {
                    helloed = true;
                    if (GameAttemptsBlocked(c->address))
                    {
                        Send(*c, "GAMEFAIL\tToo many wrong sessions from this address: wait a minute.");
                        goto done;
                    }
                    if (!AttachGame(*c, Trim(arg)))
                    {
                        GameAttemptFailed(c->address);
                        Send(*c, "GAMEFAIL\tUnknown session: join the server from VIMP first.");
                        goto done;
                    }
                    KeepAlive(c->socket);
                    Log(c->name + ": game connected from " + c->address);
                    Send(*c, WorldLine());
                    Send(*c, "SYNCED");   // everything was told: a game back from a lost connection drops what was not
                    continue;
                }
                if (cmd == "POS" && c->game)
                {
                    if (Allowed(*c, kRatePos))
                        RelayPos(*c, arg);
                    continue;
                }
                if (cmd == "SIGNAL" && c->game)
                {
                    std::array<validation::Text,5> fields;
                    int key = 0;
                    if (!Allowed(*c,kRateSignal) || !validation::signals(arg,fields,key)) continue;
                    std::vector<std::shared_ptr<Client>> targets;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        auto* car = FindWorldVehicle(key);
                        if (!c->driving() || !c->recent() || c->driveKey != key || !car ||
                            car->driver != c->id || car->bucket != c->bucket) continue;
                        for (auto& o : g_clients)
                            if (o->game && !o->dead && o->id != c->id && o->bucket == c->bucket &&
                                o->recent() && o->position().nearTo(c->position(), 450))
                                targets.push_back(o);
                    }
                    const auto prefix = "SIGNAL\t" + std::to_string(c->id) + "\t" + std::to_string(key) +
                        "\t" + std::string(fields[1]) + "\t" + std::string(fields[2]) + "\t";
                    const auto suffix = "\t" + std::string(fields[4]);
                    for (auto& o : targets) {
                        const bool radio = (c->Rules() & o->Rules() & replication::Radio) != 0;
                        Send(*o, prefix + (radio ? std::string(fields[3]) : "-") + suffix);
                    }
                    continue;
                }
                if ((cmd == "DMG" || cmd == "LOOK") && c->game)
                {
                    const bool damage = cmd == "DMG";
                    const auto keyEnd = arg.find('\t');
                    int key = 0;
                    if (!Allowed(*c, damage ? kRateDmg : kRateLook) || keyEnd == std::string::npos ||
                        !validation::number(validation::Text(arg).substr(0, keyEnd), key) || key <= 0) continue;
                    const auto value = validation::Text(arg).substr(keyEnd + 1);
                    if (damage) {
                        if (value.size() != 12 || value.find_first_not_of("0123456789abcdefABCDEF") != value.npos) continue;
                    } else if (value.size() > 2048 || !validation::appearance(value, false)) continue;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        auto* car = FindWorldVehicle(key);
                        if (!c->driving() || key != c->driveKey || !car || car->driver != c->id || car->bucket != c->bucket) continue;
                        if (damage) car->damage = c->damage = arg;
                        else car->look = c->look = arg;
                    }
                    BroadcastGames(std::string(cmd) + "\t" + std::to_string(c->id) + "\t" + arg, c->id);
                    continue;
                }
                if (cmd == "BLAST" && c->game)
                {
                    // An explosion this player's game saw: "<x> <y> <z> <kind>", made in the other games of its bucket.
                    // Every game near it sees it and tells it: one is passed on, others within 6 m and 2 s are dropped.
                    float x = 0, y = 0, z = 0;
                    int kind = -1;
                    std::array<validation::Text, 4> blast;
                    validation::Point center;
                    if (!Allowed(*c, kRateDmg) || validation::split(arg, blast) != 4 ||
                        !validation::point(blast.data(), center) || !validation::number(blast[3], kind) || kind < -1 || kind > 63)
                        continue;
                    x = center.x; y = center.y; z = center.z;
                    {
                        static std::mutex lock;
                        static std::deque<std::pair<std::array<float, 4>, ULONGLONG>> recent;   // x y z bucket, when
                        std::lock_guard<std::mutex> l(lock);
                        const ULONGLONG now = GetTickCount64();
                        while (!recent.empty() && now - recent.front().second > 2000)
                            recent.pop_front();
                        int bucket = 0;
                        {
                            std::lock_guard<std::mutex> g(g_lock);
                            if (!c->recent() || !center.nearTo(c->position(), 120)) continue;
                            bucket = c->bucket;
                        }
                        const bool known = std::any_of(recent.begin(), recent.end(), [&](const auto& r) {
                            const float dx = r.first[0] - x, dy = r.first[1] - y, dz = r.first[2] - z;
                            return r.first[3] == static_cast<float>(bucket) && dx * dx + dy * dy + dz * dz < 36.0f;
                        });
                        if (known || recent.size() >= 256)
                            continue;
                        recent.push_back({ { x, y, z, static_cast<float>(bucket) }, now });
                    }
                    char blastLine[128];
                    snprintf(blastLine, sizeof(blastLine), "BLAST\t%d\t%.2f\t%.2f\t%.2f\t%d", c->id, x, y, z, kind);
                    BroadcastGames(blastLine, c->id);
                    continue;
                }
                if (cmd == "CROWD" && c->game)
                {
                    // The pedestrians around this player, "<serial>,<model hex>,<x>,<y>,<z>,<heading>,<speed>;..." (at most
                    // 24): passed to the other games of its bucket within 300 m, which show copies of them. Nothing is kept.
                    const bool ok = !arg.empty() && arg.size() <= 2048 &&
                                    arg.find_first_not_of("0123456789abcdefABCDEF.,;-") == std::string::npos &&
                                    std::count(arg.begin(), arg.end(), ';') < 24;
                    if (!ok || !Allowed(*c, kRateCrowd))
                        continue;
                    std::vector<std::shared_ptr<Client>> see;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        if (PopulationLeader(*c) && validation::population(arg, c->position(), false))
                            for (auto& o : g_clients)
                                if (o->game && o->id != c->id && o->placed && o->bucket == c->bucket)
                                {
                                    const float dx = o->px - c->px, dy = o->py - c->py;
                                    if (dx * dx + dy * dy <= 300.0f * 300.0f)
                                        see.push_back(o);
                                }
                    }
                    const std::string crowdLine = "CROWD\t" + std::to_string(c->id) + "\t" + arg;
                    for (auto& o : see)
                        Send(*o, crowdLine);
                    continue;
                }
                if (cmd == "TRAFFIC" && c->game)
                {
                    // The vehicles around this player, "<serial>,<model hex>,<x>,<y>,<z>,<heading>,<vx>,<vy>,<vz>;..." (at most
                    // 16): passed to the other games of its bucket within 300 m, which show copies of them. Nothing is kept.
                    const bool ok = !arg.empty() && arg.size() <= 4096 &&
                                    arg.find_first_not_of("0123456789abcdefABCDEF.,;-") == std::string::npos &&
                                    std::count(arg.begin(), arg.end(), ';') < 16;
                    if (!ok || !Allowed(*c, kRateTraffic))
                        continue;
                    std::vector<std::shared_ptr<Client>> see;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        if (PopulationLeader(*c) && validation::population(arg, c->position(), true))
                            for (auto& o : g_clients)
                                if (o->game && o->id != c->id && o->placed && o->bucket == c->bucket)
                                {
                                    const float dx = o->px - c->px, dy = o->py - c->py;
                                    if (dx * dx + dy * dy <= 300.0f * 300.0f)
                                        see.push_back(o);
                                }
                    }
                    const std::string trafficLine = "TRAFFIC\t" + std::to_string(c->id) + "\t" + arg;
                    for (auto& o : see)
                        Send(*o, trafficLine);
                    continue;
                }
                if (cmd == "VOICE" && c->game)
                {
                    // 20 ms of this player's voice, "<sequence> 1 48000 <Opus packet in hex>": passed to the players of
                    // its bucket within voice_range who have voice (rule voice), never back to it. Nothing is kept.
                    std::vector<std::string> f;
                    for (size_t from = 0; f.size() < 5;)
                    {
                        const size_t t = arg.find('\t', from);
                        f.push_back(arg.substr(from, t == std::string::npos ? std::string::npos : t - from));
                        if (t == std::string::npos)
                            break;
                        from = t + 1;
                    }
                    const bool ok = f.size() == 4 && !f[0].empty() && f[0].size() <= 10 && f[0].find_first_not_of("0123456789") == std::string::npos &&
                                    f[1] == "1" && f[2] == "48000" && f[3].size() >= 2 && f[3].size() <= 2550 && f[3].size() % 2 == 0 &&
                                    f[3].find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
                    if (!ok || g_cfg.voiceRange <= 0 || !Allowed(*c, kRateVoice) || !(c->Rules() & replication::Voice))
                        continue;
                    std::vector<std::shared_ptr<Client>> hear;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        const float range = static_cast<float>(g_cfg.voiceRange);
                        if (c->placed)
                            for (auto& o : g_clients)
                                if (o->game && o->id != c->id && !o->dead && o->placed && o->bucket == c->bucket && (o->Rules() & replication::Voice))
                                {
                                    const float dx = o->px - c->px, dy = o->py - c->py;
                                    if (dx * dx + dy * dy <= range * range)
                                        hear.push_back(o);
                                }
                    }
                    const std::string voiceLine = "VOICE\t" + std::to_string(c->id) + "\t" + arg;
                    for (auto& o : hear)
                        Send(*o, voiceLine);
                    continue;
                }
                if (cmd == "WEATHER" && c->game)
                {
                    if (!Allowed(*c,kRateWeather) || arg.size() < 8 || arg.size() > 33 ||
                        arg.substr(0,8).find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) continue;
                    if (arg.size() > 8 && (arg[8] != '\t' || !validation::climate(validation::Text(arg).substr(9)))) continue;
                    const auto key = static_cast<unsigned>(std::strtoul(arg.c_str(),nullptr,16));
                    {
                        std::lock_guard<std::mutex> l(g_weatherLock);
                        if (!key || g_weatherMode != 1 || g_weatherLead != c->id) continue;
                        if (g_weatherKey == key && g_climate.empty() && arg.size() == 8) continue;
                        g_weatherKey = key;
                        g_climate = arg.substr(8);
                        g_climateAt = GetTickCount64();
                    }
                    WeatherToAll();
                    continue;
                }

                if (cmd == "CHAR" && c->game)
                {
                    if (Allowed(*c, kRateChar))
                        SetCharacter(*c, arg);
                    continue;
                }
                if (cmd == "OUTFIT" && c->game)
                {
                    // The player's clothes: "hash:variant,..." in hex, at most 96 items. Kept for games that join
                    // later and passed on to the others.
                    const bool ok = Allowed(*c, kRateOutfit) && !arg.empty() && arg.size() <= 2048 &&
                                    validation::appearance(arg, true);
                    if (ok)
                    {
                        {
                            std::lock_guard<std::mutex> l(g_lock);
                            c->outfit = arg;
                        }
                        BroadcastGames("OUTFIT\t" + std::to_string(c->id) + "\t" + arg, c->id);
                    }
                    continue;
                }
                if (cmd == "VEH" && c->game)
                {
                    RelayVehicle(*c, arg);
                    continue;
                }
                // VEHMOVE <key> <x> <y> <z> <pitch> <roll> <yaw>: a parked vehicle this player's game saw pushed, hit or
                // turned over. Its place is kept for the games that come later; the others of the bucket put it there.
                if (cmd == "VEHMOVE" && c->game)
                {
                    std::array<validation::Text, 7> f;
                    int key = 0;
                    validation::Point to;
                    float r[3] = {};
                    if (!Allowed(*c, kRateTraffic) || arg.size() > 128 || validation::split(arg, f) != 7 ||
                        !validation::number(f[0], key) || key <= 0 || !validation::point(f.data() + 1, to) ||
                        !validation::real(f[4], r[0], 400.f) || !validation::real(f[5], r[1], 400.f) || !validation::real(f[6], r[2], 400.f))
                        continue;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        auto* car = FindWorldVehicle(key);
                        // Parked (nobody drives it), in this player's bucket, by them, and moved a little: no teleport.
                        if (!car || car->driver || car->bucket != c->bucket || !c->recent() ||
                            !to.nearTo(c->position(), 60) ||
                            (!car->HeldFor(c->id) && !to.nearTo(validation::Point{ car->x, car->y, car->z }, 40)))
                            continue;
                        car->heldFor = 0;
                        car->x = to.x;
                        car->y = to.y;
                        car->z = to.z;
                        car->heading = r[2];
                    }
                    char moveLine[160];
                    snprintf(moveLine, sizeof(moveLine), "VEHMOVE\t%d\t%.2f\t%.2f\t%.2f\t%.1f\t%.1f\t%.1f", key, to.x, to.y, to.z, r[0], r[1], r[2]);
                    BroadcastGames(moveLine, c->id);
                    continue;
                }
                // VHIT <key> <body> <engine>: what this player's game took off another player's vehicle (out of 250),
                // told to its driver, whose game decides (as HIT does for players). Needs pvp.
                if (cmd == "VHIT" && c->game)
                {
                    std::array<validation::Text, 3> f;
                    int key = 0, body = 0, engine = 0;
                    if (!Allowed(*c, kRateDmg) || validation::split(arg, f) != 3 || !validation::number(f[0], key) ||
                        !validation::number(f[1], body) || !validation::number(f[2], engine) || key <= 0 ||
                        body < 0 || engine < 0 || body > 250 || engine > 250 || body + engine == 0)
                        continue;
                    std::shared_ptr<Client> driver;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        const auto* car = FindWorldVehicle(key);
                        if (!car || !car->driver || car->driver == c->id || car->bucket != c->bucket || !c->recent() ||
                            !c->position().nearTo(validation::Point{ car->x, car->y, car->z }, 300))
                            continue;
                        for (auto& v : g_clients)
                            if (v->game && v->id == car->driver && v->bucket == c->bucket && !v->dead &&
                                (v->Rules() & c->Rules() & replication::Pvp))
                                driver = v;
                    }
                    if (driver)
                        Send(*driver, "VHURT\t" + std::to_string(c->id) + "\t" + std::to_string(key) + "\t" +
                                      std::to_string(body) + "\t" + std::to_string(engine));
                    continue;
                }
                if (cmd == "VEHDEL" && c->game)
                {
                    DeleteOwnVehicle(*c, arg);
                    continue;
                }
                if (cmd == "VEHCLEAR" && c->game)
                {
                    ClearVehicles(*c, arg);
                    continue;
                }
                if (cmd == "PROP" && c->game)
                {
                    // A map prop this player moved or broke: 11 fields, hex model then numbers. Twenty a second at most.
                    const ULONGLONG nowMs = GetTickCount64();
                    if (nowMs - c->propWindow > 1000)
                    {
                        c->propWindow = nowMs;
                        c->props = 0;
                    }
                    const bool ok = ++c->props <= 20 && !arg.empty() && arg.size() <= 256 &&
                                    arg.find_first_not_of("0123456789abcdefABCDEF.-\t") == std::string::npos &&
                                    std::count(arg.begin(), arg.end(), '\t') == 10;
                    if (ok)
                    {
                        const std::string propLine = "PROP\t" + arg;
                        {
                            std::lock_guard<std::mutex> l(g_lock);
                            if (!c->recent() || !validation::prop(arg, c->position())) continue;
                            g_props.emplace_back(c->bucket, propLine);
                            while (g_props.size() > 512)
                                g_props.pop_front();
                        }
                        BroadcastGames(propLine, c->id);
                    }
                    continue;
                }
                // SEVENT <name> <json array>: a client script's TriggerServerEvent (run only if a resource
                // registered it with RegisterNetEvent). Two hundred a second at most.
                if (cmd == "SEVENT" && c->game)
                {
                    const ULONGLONG nowMs = GetTickCount64();
                    if (nowMs - c->eventWindow > 1000)
                    {
                        c->eventWindow = nowMs;
                        c->events = 0;
                        c->eventBytes = 0;
                    }
                    const auto tab2 = arg.find('\t');
                    // Item 5: also 256 KB of events a second at most (200 events of 64 KB each was 12 MB a second
                    // of JSON for the resources to read).
                    c->eventBytes += arg.size();
                    if (++c->events <= 200 && arg.size() <= 64 * 1024 && c->eventBytes <= 256 * 1024)
                    {
                        const std::string name = arg.substr(0, tab2);
                        const std::string json = tab2 == std::string::npos ? std::string("[]") : arg.substr(tab2 + 1);
                        // The chat resource's line typed in the game: the same as the lobby's CHAT.
                        if (name == "VIMPAdmin:audit")
                        {
                            const auto now = GetTickCount64();
                            if (c->id <= 0 || (c->auditReadAt && now - c->auditReadAt < 900)) continue;
                            c->auditReadAt = now;
                            if (g_host.PlayerRole(c->id) != 2) continue;
                            std::string batch;
                            {
                                std::lock_guard<std::mutex> guard(auditLock);
                                for (const auto& entry : auditRows) {
                                    if (!batch.empty()) batch += ",";
                                    batch += JsonText(entry.second);
                                }
                            }
                            Send(*c, "CEVENT\tVIMPAdmin:history\t[[" + batch + "]]");
                            continue;
                        }
                        if (name == "_chat:messageEntered")
                        {
                            if (const auto lobby = FindPlayer(c->id); lobby && lobby->joined && c->events <= 10)
                                PlayerChat(*lobby, LastJsonString(json));
                            continue;
                        }
                        if (!vimp::script::NetEvent(c->id, name, json) && c->events == 1)
                            Log(c->name + ": event " + name + " from the game is not registered by any resource (RegisterNetEvent)");
                    }
                    continue;
                }
                // HIT <victim id> <damage> [<weapon spec hash>]: this game hurt the victim's copy; the
                // resources may change the damage (VIMPWeapons: per weapon) or cancel it; the victim's
                // game takes it (HURT <attacker id> <damage>). Capped, a hundred hits a second at most.
                if (cmd == "HIT" && c->game)
                {
                    int victim = 0, damage = 0;
                    unsigned weapon = 0;
                    if (!validation::hit(arg, victim, damage, weapon)) continue;
                    const bool world = victim == c->id;
                    if (world && weapon) continue;
                    const auto now = GetTickCount64();
                    if (now - c->hitWindow > 1000) c->hitWindow = now, c->hits = 0;
                    if (++c->hits > 40) continue;
                    // Check under g_lock on both sides of Lua. Scripts may move or disconnect players.
                    const auto eligible = [&](const Client& v) {
                        return v.game && v.id == victim && !v.dead && !c->dead && (world ? &v == c.get() :
                            c->combat.matches(weapon, GetTickCount64()) &&
                            v.bucket == c->bucket && v.recent() && c->recent() &&
                            (v.Rules() & c->Rules() & replication::Pvp) && v.position().nearTo(c->position(), 300));
                    };
                    std::shared_ptr<Client> target;
                    {
                        std::lock_guard<std::mutex> guard(g_lock);
                        for (auto& v : g_clients) if (eligible(*v)) { target = v; break; }
                    }
                    if (!target) continue;
                    const int attacker = world ? 0 : c->id;
                    damage = vimp::script::PlayerHit(attacker, victim, weapon, std::min(damage, 100));
                    if (damage <= 0) continue;
                    {
                        std::lock_guard<std::mutex> guard(g_lock);
                        if (!eligible(*target) || std::find(g_clients.begin(), g_clients.end(), target) == g_clients.end()) continue;
                    }
                    Send(*target, "HURT\t" + std::to_string(attacker) + "\t" + std::to_string(std::min(damage, 500)));
                    continue;
                }
                // JACK <driver id>: this player pulls them out of their vehicle (server.cfg vehicle_theft). Their own
                // game lets go of it (EJECT <thief id>): the vehicle is then the thief's.
                if (cmd == "JACK" && c->game)
                {
                    int driver = 0;
                    if (!validation::number(arg, driver)) continue;
                    const ULONGLONG now = GetTickCount64();
                    if (driver <= 0 || driver == c->id || now - c->jackAt < 500 || !(c->Rules() & replication::VehicleTheft))
                        continue;
                    c->jackAt = now;
                    std::shared_ptr<Client> from;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        for (auto& v : g_clients)
                            if (v->game && v->id == driver && v->driving() && c->recent() && v->bucket == c->bucket && (v->Rules() & replication::VehicleTheft))
                            {
                                if (v->position().nearTo(c->position(), 12))
                                    from = v;
                            }
                    }
                    if (from)
                    {
                        Log(c->name + " takes the vehicle of " + from->name);
                        Send(*from, "EJECT\t" + std::to_string(c->id));
                    }
                    continue;
                }
                if (cmd == "ADMIN" && c->game)
                {
                    // The game's admin menu: kick / ban <id> [reason], for this server's staff only.
                    const std::string what = arg.substr(0, arg.find('\t')), rest = arg.find('\t') == std::string::npos ? std::string() : Trim(arg.substr(arg.find('\t') + 1));
                    // Security review, finding 13: moderators teleport only (as documented); the ban list, kick, ban,
                    // unban, kill, heal and notify are for admins.
                    const bool admin = IsListed(*c, g_cfg.admins);
                    if (!admin && !IsListed(*c, g_cfg.moderators))
                        Send(*c, "ADMINMSG\tNot staff on this server.");
                    else if (!admin && what != "bring")
                        Send(*c, "ADMINMSG\t" + (what.empty() ? std::string("That") : what) + " is for admins on this server (moderators: teleport only).");
                    else if (what == "bans")
                    {
                        // The ban list, back to the menu (Discord id, name, IP), the first 20.
                        std::vector<std::vector<std::string>> bans;
                        {
                            std::lock_guard<std::mutex> l(g_banLock);
                            bans = ReadBans();
                        }
                        Send(*c, "ADMINMSG\t" + std::to_string(bans.size()) + " banned (unban <Discord id or IP>)");
                        for (std::size_t i = 0; i < bans.size() && i < 20; ++i)
                            Send(*c, "ADMINMSG\t  " + (bans[i][0].empty() ? std::string("-") : bans[i][0]) + "  " + Clean(bans[i][1], 40) + "  IP " +
                                         (bans[i][3].empty() ? std::string("-") : bans[i][3]));
                    }
                    else if ((what == "kick" || what == "ban" || what == "unban") && !rest.empty())
                    {
                        Log(c->name + " (staff, Discord " + c->discordId + "): " + what + " " + rest);
                        ConsoleCommand(what + " " + rest);
                        Send(*c, "ADMINMSG\tDone: " + what + " " + rest);
                    }
                    else if ((what == "kill" || what == "heal" || what == "bring" || what == "notify") && !rest.empty())
                    {
                        // The admin menu's player actions: kill / heal <id>, bring <id> <x> <y> <z> (next to the
                        // admin), notify <id or 0: everyone> <text> (a notification at the top right).
                        const int target = atoi(rest.c_str());
                        const std::string tail = rest.find(' ') == std::string::npos ? std::string() : Trim(rest.substr(rest.find(' ') + 1));
                        const auto game = target > 0 ? FindPlayer(target, true) : nullptr;
                        Log(c->name + " (staff, Discord " + c->discordId + "): " + what + " " + rest);
                        if (what == "notify" && (target == 0 || game) && !tail.empty())
                        {
                            g_host.ClientEvent(target > 0 ? target : -1, "VIMP:notify", "[" + JsonText(Clean(OneLine(tail), 180)) + "," + JsonText("From " + c->name) + "]");
                            Send(*c, "ADMINMSG\tNotification sent.");
                        }
                        else if (!game)
                            Send(*c, "ADMINMSG\tNo player " + std::to_string(target) + " in the game.");
                        else if (what == "kill")
                            Send(*game, "HURT\t0\t1000");   // as the world: their own death, respawn and kill feed
                        else if (what == "heal")
                            g_host.ClientEvent(target, "VIMP:setHealth", "[100]");
                        else if (what == "bring")
                        {
                            float x = 0, y = 0, z = 0;
                            // Security review 2026-12-17, item 10: a huge number did not fit in 'json' and sprintf_s
                            // stopped the whole server. Only places in the world are accepted.
                            if (sscanf_s(tail.c_str(), "%f %f %f", &x, &y, &z) == 3 && WorldFloat(x) && WorldFloat(y) && WorldFloat(z))
                            {
                                char json[128];
                                snprintf(json, sizeof(json), "[%.2f,%.2f,%.2f]", x, y, z);
                                g_host.ClientEvent(target, "VIMP:teleport", json);
                            }
                        }
                        if (what != "notify" && game)
                            Send(*c, "ADMINMSG\tDone: " + what + " " + game->name);
                    }
                    else
                        Send(*c, "ADMINMSG\tUse: kick <id> [reason]  /  ban <id> [reason]  /  bans  /  unban <Discord id or IP>");
                    continue;
                }
                if (cmd == "HELLO" && !helloed)
                {
                    helloed = true;
                    // HELLO <protocol> <name> [<password>] [<VIMP's version>]
                    std::vector<std::string> f;
                    for (std::size_t from = 0;;)
                    {
                        const auto t = arg.find('\t', from);
                        f.push_back(arg.substr(from, t == std::string::npos ? std::string::npos : t - from));
                        if (t == std::string::npos)
                            break;
                        from = t + 1;
                    }
                    {
                        std::string name = Clean(f.size() > 1 ? f[1] : f[0], 24);
                        if (name.empty() || ReservedName(name))
                            name = "Player";
                        std::lock_guard<std::mutex> l(g_lock);   // finding 18: other threads read it under the lock
                        c->name = name;
                    }
                    // The same VI-Engine version on both sides, else refused, saying which side to update.
                    {
                        const std::string theirs = f.size() > 3 ? Trim(f[3]) : std::string();
                        const std::string ours = std::string(VI_VERSION_STR) + "-" + VI_SYNC_REV;
                        if (theirs != ours)
                        {
                            const bool clientOld = validation::syncVersion(theirs) < validation::syncVersion(ours);
                            Send(*c, std::string("KICK\tVersion mismatch: this server runs VI-Engine ") + ours + ", you have " + (theirs.empty() ? std::string("an older one") : theirs) +
                                         (clientOld ? ". Update VI-Engine to join." : ". The server must be updated: tell its owner.") +
                                         "  /  Versions différentes : ce serveur est en VI-Engine " + ours + ", vous avez " + (theirs.empty() ? std::string("une version plus ancienne") : theirs) +
                                         (clientOld ? ". Mettez VI-Engine à jour pour rejoindre." : ". Le serveur doit être mis à jour : prévenez son propriétaire."));
                            Log(c->name + " from " + c->address + ": refused, version " + (theirs.empty() ? "older" : theirs) + " (server " + ours + ")");
                            goto done;
                        }
                    }
                    // Security review, findings 1 and 17: the password comes encrypted, is compared in constant time,
                    // and 5 wrong ones in a minute from one address are refused for a minute (no guessing).
                    if (!g_cfg.password.empty() && GameAttemptsBlocked(c->address))
                    {
                        Send(*c, "KICK\tToo many wrong passwords from this address: wait a minute.");
                        goto done;
                    }
                    if (!g_cfg.password.empty() && (f.size() < 3 || !vimp_sec::Same(f[2], g_cfg.password)))
                    {
                        GameAttemptFailed(c->address);
                        Send(*c, "KICK\tWrong or missing password (address: password@ip:port).");
                        Log(c->name + " from " + c->address + ": wrong password");
                        goto done;
                    }
                    if (JoinedCount() >= g_cfg.maxPlayers)
                    {
                        Send(*c, "KICK\tThe server is full.");
                        goto done;
                    }
                    if (const std::string banned = BanReason("", c->address, "", ""); !banned.empty())
                    {
                        Send(*c, "KICK\t" + banned);
                        Log(c->name + " from " + c->address + ": banned (IP)");
                        goto done;
                    }
                    guestRequested = !g_cfg.discordRequired && f.size() > 4 && f[4] == "pc";
                    Send(*c, std::string(guestRequested ? "NEEDPC\t" : "NEEDDISCORD\t") + g_salt);
                }
                else if (cmd == "HWID" && helloed && !c->joined)
                {
                    const auto sep = arg.find('\t');
                    auto hex = [](std::string h) {
                        h = Trim(h);
                        return h.size() == 64 && h.find_first_not_of("0123456789abcdef") == std::string::npos ? h : std::string();
                    };
                    c->hw1 = hex(arg.substr(0, sep));
                    c->hw2 = sep == std::string::npos ? std::string() : hex(arg.substr(sep + 1));
                    if (guestRequested && !g_cfg.discordRequired)
                    {
                        if (c->hw1.empty() && c->hw2.empty())
                        {
                            Send(*c, "KICK\tMissing PC identifier.");
                            goto done;
                        }
                        if (const auto reason = BanReason("", c->address, c->hw1, c->hw2); !reason.empty())
                        {
                            Send(*c, "KICK\t" + reason);
                            goto done;
                        }
                        if (!Admit(*c)) goto done;
                        Joined(*c);
                        Log(c->name + " joined without Discord.");
                        BroadcastChat("*", c->name + " joined.");
                        SendPlayers();
                        vimp::script::PlayerJoining(c->id);
                    }
                }
                else if (cmd == "DISCORD" && helloed && !guestRequested && !c->joined && c->discordId.empty())
                {
                    // Discord says whose token it is (for VIMP's app only).
                    const DiscordUser u = DiscordMe(Trim(arg));
                    if (u.id.empty())
                    {
                        Send(*c, "KICK\tDiscord sign-in refused: restart VIMP to sign in again.");
                        Log(c->name + " from " + c->address + ": Discord token refused");
                        goto done;
                    }
                    if (const std::string banned = BanReason(u.id, c->address, c->hw1, c->hw2); !banned.empty())
                    {
                        Send(*c, "KICK\t" + banned);
                        Log(c->name + " from " + c->address + ": banned (Discord " + u.name + ", " + u.id + ")");
                        goto done;
                    }
                    {
                        std::lock_guard<std::mutex> l(g_lock);   // finding 18
                        c->discordId = u.id;
                        c->discordName = Clean(u.name, 48);
                        c->discordAvatar = Clean(u.avatar, 64);
                    }
                    Send(*c, "AUTHOK\t" + c->discordName);
                    if (!Admit(*c))
                        goto done;
                    Joined(*c);
                    Log(c->name + " joined from " + c->address + " (Discord " + c->discordName + ", " + c->discordId + ")");
                    BroadcastChat("*", c->name + " joined.");
                    SendPlayers();
                    vimp::script::PlayerJoining(c->id);
                }
                else if (cmd == "CHAT" && c->joined)
                {
                    // Security review, finding 10: like the game's chat, 10 lines every 10 s at most.
                    const ULONGLONG nowMs = GetTickCount64();
                    if (nowMs - c->chatWindow > 10000)
                        c->chatWindow = nowMs, c->chats = 0;
                    if (++c->chats <= 10)
                        PlayerChat(*c, arg);
                    else if (c->chats == 11)
                        Send(*c, "CHAT\t*\tToo many messages: wait a few seconds.");
                }
                else if (cmd == "PING" && c->game && !arg.empty() && arg.size() <= 10)
                {
                    // Network debug, once a second: its number back, how late this server runs, what waits for this player.
                    std::size_t waiting = 0;
                    {
                        std::lock_guard<std::mutex> l(c->sendLock);
                        waiting = c->outBytes;
                    }
                    Send(*c, "PONG\t" + Clean(arg, 10) + "\t" + std::to_string(g_late.Worst()) + "\t" + std::to_string(ScriptsLate()) + "\t" + std::to_string(waiting));
                }
                else if (cmd == "PING")
                    Send(*c, "PONG");
                else if (cmd == "ASSET" && c->joined && (arg == "image" || arg == "music"))
                    SendAsset(*c, arg);
                else if (cmd == "FGET" && c->joined)
                    SendDataFile(*c, arg);
                else if (cmd == "BYE")
                {
                    because("the player left");
                    goto done;
                }
                if (c->closing)
                    goto done;   // kicked: nothing more it sends is read
            }
            buffer.erase(0, at);
        }
    done:
        // Finding 18: shut (the reader and senders stop), taken out of the list below; the socket itself is closed
        // when the last thread lets go of this client (~Client). Item 3: what is still queued for it (a KICK or
        // GAMEFAIL reason, the INFO card) goes out first, 2 s at most; then its writer thread ends.
        {
            std::unique_lock<std::mutex> l(c->sendLock);
            if (!c->closing)
            {
                c->closing = true;
                c->closingAt = GetTickCount64();
            }
            c->outReady.notify_all();
            c->outReady.wait_for(l, std::chrono::seconds(2), [&] { return c->dead.load() || c->outBytes == 0; });
            c->dead = true;
            c->outReady.notify_all();
        }
        shutdown(c->socket, SD_BOTH);
        if (c->writer.joinable())
            c->writer.join();
        const bool was = c->joined;
        // The resources hear of it while the player is still known (GetPlayerName in playerDropped).
        std::string reason;
        {
            std::lock_guard<std::mutex> l(g_lock);
            reason = c->dropReason;
        }
        if (was)
            vimp::script::PlayerDropped(c->id, reason.empty() ? "Disconnected." : reason);
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_clients.erase(std::remove(g_clients.begin(), g_clients.end(), c), g_clients.end());
            // A player who leaves the lobby leaves the game too.
            if (was)
                for (auto& o : g_clients)
                    if (o->game && o->id == c->id)
                        shutdown(o->socket, SD_BOTH);
        }
        if (c->game)
        {
            // Unless a newer game connection of the same player is already there.
            bool replaced = false;
            {
                std::lock_guard<std::mutex> l(g_lock);
                replaced = std::any_of(g_clients.begin(), g_clients.end(), [&](auto& o) { return o->game && o->id == c->id; });
            }
            if (!replaced)
            {
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    ReleaseDriving(*c);   // their vehicle stays where they left it
                }
                std::string why;
                {
                    std::lock_guard<std::mutex> l(c->sendLock);
                    why = c->endWhy;
                }
                Log(c->name + ": game disconnected (" + (why.empty() ? "closed by the server" : why) + ")");
                BroadcastGames("GONE\t" + std::to_string(c->id), c->id);
                bool led = false;
                {
                    std::lock_guard<std::mutex> l(g_weatherLock);
                    if (g_weatherLead == c->id)
                        g_weatherLead = 0, g_climate.clear(), led = true;
                }
                if (led)
                    WeatherToAll();   // another player's game tells the weather now
            }
        }
        if (was)
        {
            AdminAudit("Left #" + std::to_string(c->id) + "  " + c->name);
            Log(c->name + " left" + (reason.empty() ? "" : " (" + reason + ")"));
            BroadcastChat("*", c->name + " left.");
            SendPlayers();
        }
    }
}

int replication::configure(unsigned bit, int player, int action)
{
    std::vector<std::shared_ptr<Client>> viewers;
    struct State { int first; std::string second; int bucket; };
    std::vector<State> states;
    int result = -1;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        const auto previous = syncMask.load();
        if (!player) {
            if (action >= 0) syncMask.store(action ? syncMask.load() | bit : syncMask.load() & ~bit);
            result = (effective(syncMask.load()) & bit) != 0;
        }
        for (auto& c : g_clients) {
            if (c->dead || (!c->game && !c->joined) || (player && c->id != player)) continue;
            const auto before = effective(previous & c->receiveMask.load());
            if (player) {
                if (action >= 0) c->receiveMask.store(action ? c->receiveMask.load() | bit : c->receiveMask.load() & ~bit);
                result = (effective(syncMask.load() & c->receiveMask.load()) & bit) != 0;
            }
            const auto after = effective(syncMask.load() & c->receiveMask.load());
            if (action >= 0 && c->game && before != after) viewers.push_back(c);
        }
        if (viewers.empty()) return result;
        for (auto& c : g_clients) {
            if (!c->game || c->dead || c->lastPos.empty()) continue;
            const auto id = std::to_string(c->id);
            if (bit == Players && !action) states.push_back({c->id, "GONE\t" + id, c->bucket});
            if (!action) continue;
            if (bit == Players) states.push_back({c->id, "POS\t" + id + "\t" + c->name + "\t" + c->lastPos, c->bucket});
            auto add = [&](unsigned group, const char* tag, const std::string& value) {
                if ((bit & (Players | group)) && !value.empty())
                    states.push_back({c->id, tag + id + "\t" + value, c->bucket});
            };
            add(Appearance, "CHAR\t", c->character);
            add(Appearance, "OUTFIT\t", c->outfit);
            add(Vehicles | VehicleLook, "LOOK\t", c->look);
            add(Vehicles | VehicleDamage, "DMG\t", c->damage);
        }
        if (action && (bit == Vehicles || bit == VehicleDamage || bit == VehicleLook || bit == Players))
            for (const auto& v : g_worldVehicles) if (!v.driver) {
                if (!v.damage.empty()) states.push_back({0, "DMG\t0\t" + v.damage, v.bucket});
                if (!v.look.empty()) states.push_back({0, "LOOK\t0\t" + v.look, v.bucket});
                if (bit == Vehicles) states.push_back({0, VehicleLine(v), v.bucket});
            }
        if (action && bit == Props)
            for (const auto& p : g_props) states.push_back({0, p.second, p.first});
    }
    if (bit == Players && !action) {
        std::lock_guard<std::mutex> guard(g_botLock);
        for (auto& bot : g_bots) states.push_back({bot.id, "GONE\t" + std::to_string(bot.id), -1});
    }
    for (auto& viewer : viewers) {
        Send(*viewer, "SYNCFLAGS");
        int bucket;
        { std::lock_guard<std::mutex> guard(g_lock); bucket = viewer->bucket; }
        for (auto& state : states)
            if (viewer->id != state.first && (state.bucket == bucket || state.bucket == -1)) Send(*viewer, state.second);
    }
    return result;
}

int replication::setRule(unsigned bit, int player, int action)
{
    std::vector<std::shared_ptr<Client>> changed;
    int result = -1;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        if (!player) {
            if (action >= 0) action ? ruleMask.fetch_or(bit) : ruleMask.fetch_and(~bit);
            result = (ruleMask.load() & bit) != 0 && (bit != replication::Phone || g_cfg.story);
        }
        for (auto& c : g_clients) {
            if (c->dead || (!c->game && !c->joined) || (player && c->id != player)) continue;
            if (player) {
                if (action >= 0) {
                    action ? c->ownRulesOn.fetch_or(bit) : c->ownRulesOn.fetch_and(~bit);
                    c->ownRules.fetch_or(bit);
                }
                result = (c->Rules() & bit) != 0;
            }
            if (action >= 0 && c->game) changed.push_back(c);
        }
    }
    for (auto& c : changed) Send(*c, "RULES\t" + std::to_string(c->Rules()));
    return result;
}

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"VIMP server");
    bool local = false;   // --local: this PC only (127.0.0.1), for tests
    // The setup questions only in a console someone types in (not when VIMP hosts it hidden).
    DWORD consoleMode = 0;
    bool wizard = GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &consoleMode) != 0;
    const bool typing = wizard;   // someone can type commands in this console
    int port = 0;
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--port" && i + 1 < argc)
            port = std::atoi(argv[++i]);
        else if (std::string(argv[i]) == "--local")
            local = true;
        else if (std::string(argv[i]) == "--no-setup")
            wizard = false;
        else if (std::string(argv[i]) == "--setup")
            wizard = true;   // the questions even without a console (answers from a pipe)
    LoadConfig(wizard);
    if (port > 0)
        g_cfg.port = port;
    std::string loaded;
    for (const auto& r : g_cfg.resources)
    {
        std::error_code ec;
        const bool there = fs::is_directory(ExeDir() / "resources" / fs::path(std::u8string(r.begin(), r.end())), ec);
        loaded += (loaded.empty() ? "" : ", ") + r + (there ? "" : " (missing)");
    }
    if (!g_cfg.resources.empty())
        Log("resources: " + loaded);
    // Resources (Lua): started in the order of the ensure lines, then their threads every 50 ms.
    vimp::script::Init(&g_host, ExeDir() / "resources");
    for (const auto& r : g_cfg.resources)
        vimp::script::Start(r);
    std::thread([] {
        for (;;)
        {
            const ULONGLONG from = GetTickCount64();
            g_scriptsSince = from;
            vimp::script::Tick();
            g_scriptsSince = 0;
            g_scriptsLate.Add(static_cast<unsigned>(GetTickCount64() - from));
            Sleep(50);
        }
    }).detach();
    std::thread(WatchLateness).detach();
    TimeLine();   // the clock starts with the server
    SetWeather(g_cfg.weather);
    std::thread([] {
        for (;;)
        {
            Sleep(5000);
            BroadcastGames(TimeLine(), -1);
        }
    }).detach();
    // Console commands (only when someone can type: not when VIMP hosts the server hidden).
    if (typing)
        std::thread([] {
            for (std::string line; std::getline(std::cin, line);)
                ConsoleCommand(line);
        }).detach();
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(g_cfg.port));
    a.sin_addr.s_addr = local ? htonl(INADDR_LOOPBACK) : INADDR_ANY;
    if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(listener, 16) != 0)
    {
        Log("could not listen on TCP " + std::to_string(g_cfg.port) + " (already in use?)");
        std::_Exit(1);   // threads are running: a plain return destroyed what they use (crash of 2026-12-19 03:08)
    }
    Log("VIMP server \"" + g_cfg.name + "\" listening on TCP " + std::to_string(g_cfg.port) + ", " + std::to_string(g_cfg.maxPlayers) +
        " players max, " + (g_cfg.password.empty() ? "no password" : "password set") + ", " + (g_cfg.listed ? "listed" : "hidden") +
        ", Discord sign-in " + (g_cfg.discordRequired ? "required" : "optional"));
    LoadSalt();
    // Security review, finding 1: the identity key players' VIMP checks at every join (made at the first start).
    if (!vimp_sec::LoadOrCreateIdentity((ExeDir() / "server.key").wstring(), g_identity))
    {
        Log("cannot make the server's identity key (server.key): no encrypted connections, the server stops");
        std::_Exit(1);
    }
    Log("identity key " + vimp_sec::Fingerprint(g_identity.publicHex) + " (server.key: keep it, never share it)");
    ReadLoadingAssets();
    if (g_cfg.master)
        std::thread(MasterService).detach();
    // In the server list: every minute, "I am here" to the master list (which checks we answer).
    if (g_cfg.listed && !local && !g_cfg.masterUrl.empty())
        std::thread([] {
            std::string last = "-";
            for (;;)
            {
                const std::string r = HttpRequest(L"POST", g_cfg.masterUrl + "/heartbeat", "port=" + std::to_string(g_cfg.port));
                const std::string state = r.rfind("OK", 0) == 0 ? "in the server list (" + g_cfg.masterUrl + ")"
                                        : r.empty() ? "master list " + g_cfg.masterUrl + " unreachable: not in the server list"
                                                    : "not in the server list: " + r.substr(r.find('\t') + 1);
                if (state != last)
                    Log(state);
                last = state;
                Sleep(60000);
            }
        }).detach();
    for (;;)
    {
        sockaddr_in from{};
        int len = sizeof(from);
        SOCKET s = accept(listener, reinterpret_cast<sockaddr*>(&from), &len);
        if (s == INVALID_SOCKET)
            continue;
        char ip[64] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        // Security review, finding 4: at most 2 connections per player slot (lobby + game) and 16 more, and
        // 8 from one address; anything past that is closed at once.
        bool full = false;
        {
            std::lock_guard<std::mutex> l(g_lock);
            const auto fromHere = std::count_if(g_clients.begin(), g_clients.end(), [&](auto& o) { return o->address == ip; });
            full = g_clients.size() >= static_cast<std::size_t>(2 * g_cfg.maxPlayers + 16) || fromHere >= 8;
        }
        if (full)
        {
            static ULONGLONG saidAt = 0;
            if (GetTickCount64() - saidAt > 10000)
            {
                saidAt = GetTickCount64();
                Log(std::string("connection from ") + ip + " refused: too many connections");
            }
            closesocket(s);
            continue;
        }
        // Finding 2: a send waits 3 s at most. Finding 4: 30 s to say HELLO, GAME or INFO (KeepAlive lifts it).
        DWORD sendTimeout = 3000, recvTimeout = 30000;
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeout), sizeof(sendTimeout));
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recvTimeout), sizeof(recvTimeout));
        auto c = std::make_shared<Client>();
        c->socket = s;
        c->address = ip;
        c->writer = std::thread(WriteLoop, c.get());   // joined when its reader ends (Serve) or in ~Client
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_clients.push_back(c);
        }
        std::thread(Serve, c).detach();
    }
}
