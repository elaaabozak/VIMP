// VIMP server resources: Lua 5.4 scripts (see scripting.hpp and resources/README.md).
// Part of VIMP (GPL-3.0-or-later). Lua: lua/ (MIT, Lua.org, PUC-Rio).
#include "scripting.hpp"
#include "replication.hpp"

extern "C"
{
#include "lua/lauxlib.h"
#include "lua/lua.h"
#include "lua/lualib.h"
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>   // LoadResourceImage: pictures decoded here, so the players' games never decode files
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#include <winhttp.h>    // PerformHttpRequest
#pragma comment(lib, "winhttp.lib")
#endif

namespace fs = std::filesystem;

namespace vimp::script
{
    namespace
    {
        // --- Values passed between resources (each has its own Lua state) and to JSON -------------------
        struct Value
        {
            enum Kind { Nil, Bool, Int, Num, Str, Tab } kind = Nil;
            bool b = false;
            long long i = 0;
            double n = 0;
            std::string s;
            std::vector<std::pair<Value, Value>> tab;

            static Value Of(const std::string& text) { Value v; v.kind = Str; v.s = text; return v; }
            static Value Of(long long x) { Value v; v.kind = Int; v.i = x; return v; }
        };

        Value ToValue(lua_State* L, int idx, int depth = 0)
        {
            Value v;
            // A player's event can hold many or nested tables: room on the Lua stack is checked first
            // (lua_next needs two slots per level), so a deep table is cut instead of writing past the stack.
            if (!lua_checkstack(L, 4))
                return v;
            idx = lua_absindex(L, idx);
            switch (lua_type(L, idx))
            {
            case LUA_TBOOLEAN: v.kind = Value::Bool; v.b = lua_toboolean(L, idx) != 0; break;
            case LUA_TNUMBER:
                if (lua_isinteger(L, idx)) { v.kind = Value::Int; v.i = lua_tointeger(L, idx); }
                else { v.kind = Value::Num; v.n = lua_tonumber(L, idx); }
                break;
            case LUA_TSTRING: { size_t len = 0; const char* p = lua_tolstring(L, idx, &len); v.kind = Value::Str; v.s.assign(p, len); break; }
            case LUA_TTABLE:
                v.kind = Value::Tab;
                if (depth > 16)
                    break;
                lua_pushnil(L);
                while (lua_next(L, idx))
                {
                    const int kt = lua_type(L, -2);
                    if (kt == LUA_TNUMBER || kt == LUA_TSTRING || kt == LUA_TBOOLEAN)
                    {
                        Value val = ToValue(L, -1, depth + 1);
                        if (val.kind != Value::Nil)
                            v.tab.emplace_back(ToValue(L, -2, depth + 1), std::move(val));
                    }
                    lua_pop(L, 1);
                }
                break;
            default: break;   // functions, userdata, threads: not passed on
            }
            return v;
        }

        // Pushes exactly one value, or nothing (false) when the Lua stack has no room left. Room is checked
        // before every push and the nesting is bounded, so values from a player (an event, a state bag,
        // JSON up to 64 levels) can never write past the stack. A table too deep is cut at that level.
        bool Push(lua_State* L, const Value& v, int depth = 0)
        {
            if (!lua_checkstack(L, 3))
                return false;
            switch (v.kind)
            {
            case Value::Nil: lua_pushnil(L); break;
            case Value::Bool: lua_pushboolean(L, v.b); break;
            case Value::Int: lua_pushinteger(L, v.i); break;
            case Value::Num: lua_pushnumber(L, v.n); break;
            case Value::Str: lua_pushlstring(L, v.s.data(), v.s.size()); break;
            case Value::Tab:
                lua_createtable(L, 0, static_cast<int>(std::min<size_t>(v.tab.size(), 1 << 16)));
                if (depth >= 32)
                    break;
                for (const auto& [k, val] : v.tab)
                {
                    if (k.kind == Value::Nil || k.kind == Value::Tab || (k.kind == Value::Num && std::isnan(k.n)))
                        continue;   // not a valid Lua key: lua_settable would raise an error outside any pcall
                    if (!Push(L, k, depth + 1))
                        break;
                    if (!Push(L, val, depth + 1))
                    {
                        lua_pop(L, 1);
                        break;
                    }
                    lua_settable(L, -3);
                }
                break;
            }
            return true;
        }

        // Pushes the values in order and returns how many were pushed (fewer when the stack is full).
        int PushAll(lua_State* L, const std::vector<Value>& values)
        {
            int n = 0;
            for (const Value& v : values)
            {
                if (!Push(L, v))
                    break;
                ++n;
            }
            return n;
        }

        // A table whose keys are exactly 1..n: a JSON array.
        bool IsArray(const Value& v)
        {
            std::vector<bool> seen(v.tab.size() + 1, false);
            for (const auto& [k, val] : v.tab)
            {
                if (k.kind != Value::Int || k.i < 1 || k.i > static_cast<long long>(v.tab.size()) || seen[static_cast<size_t>(k.i)])
                    return false;
                seen[static_cast<size_t>(k.i)] = true;
            }
            return true;
        }

        void JsonString(std::string& out, const std::string& s)
        {
            out += '"';
            for (const unsigned char c : s)
            {
                switch (c)
                {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
                    else out += static_cast<char>(c);
                }
            }
            out += '"';
        }

        std::string KeyText(const Value& k)
        {
            if (k.kind == Value::Str) return k.s;
            if (k.kind == Value::Int) return std::to_string(k.i);
            if (k.kind == Value::Bool) return k.b ? "true" : "false";
            char b[32];
            std::snprintf(b, sizeof(b), "%.17g", k.n);
            return b;
        }

        void ToJson(std::string& out, const Value& v)
        {
            switch (v.kind)
            {
            case Value::Nil: out += "null"; break;
            case Value::Bool: out += v.b ? "true" : "false"; break;
            case Value::Int: out += std::to_string(v.i); break;
            case Value::Num:
                if (!std::isfinite(v.n)) out += "null";
                else { char b[32]; std::snprintf(b, sizeof(b), "%.17g", v.n); out += b; }
                break;
            case Value::Str: JsonString(out, v.s); break;
            case Value::Tab:
                if (IsArray(v))
                {
                    std::vector<const Value*> items(v.tab.size());
                    for (const auto& [k, val] : v.tab)
                        items[static_cast<size_t>(k.i - 1)] = &val;
                    out += '[';
                    for (size_t i = 0; i < items.size(); ++i)
                    {
                        if (i) out += ',';
                        ToJson(out, *items[i]);
                    }
                    out += ']';
                }
                else
                {
                    out += '{';
                    bool first = true;
                    for (const auto& [k, val] : v.tab)
                    {
                        if (!first) out += ',';
                        first = false;
                        JsonString(out, KeyText(k));
                        out += ':';
                        ToJson(out, val);
                    }
                    out += '}';
                }
                break;
            }
        }

        struct JsonReader
        {
            const std::string& t;
            size_t p = 0;
            int depth = 0;
            void Ws() { while (p < t.size() && (t[p] == ' ' || t[p] == '\t' || t[p] == '\n' || t[p] == '\r')) ++p; }
            static void Utf8(std::string& out, unsigned cp)
            {
                if (cp < 0x80) out += static_cast<char>(cp);
                else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                else { out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
            }
            bool Hex4(unsigned& cp)
            {
                if (p + 4 > t.size()) return false;
                cp = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char c = t[p++];
                    cp <<= 4;
                    if (c >= '0' && c <= '9') cp |= c - '0';
                    else if (c >= 'a' && c <= 'f') cp |= c - 'a' + 10;
                    else if (c >= 'A' && c <= 'F') cp |= c - 'A' + 10;
                    else return false;
                }
                return true;
            }
            bool Str(std::string& out)
            {
                if (p >= t.size() || t[p] != '"') return false;
                ++p;
                while (p < t.size() && t[p] != '"')
                {
                    char c = t[p++];
                    if (c != '\\') { out += c; continue; }
                    if (p >= t.size()) return false;
                    c = t[p++];
                    switch (c)
                    {
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'u':
                    {
                        unsigned cp = 0;
                        if (!Hex4(cp)) return false;
                        if (cp >= 0xD800 && cp < 0xDC00 && p + 6 <= t.size() && t[p] == '\\' && t[p + 1] == 'u')
                        {
                            p += 2;
                            unsigned lo = 0;
                            if (!Hex4(lo)) return false;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                        Utf8(out, cp);
                        break;
                    }
                    default: out += c;
                    }
                }
                if (p >= t.size()) return false;
                ++p;
                return true;
            }
            bool Read(Value& v)
            {
                if (++depth > 64) return false;
                Ws();
                if (p >= t.size()) return false;
                const char c = t[p];
                bool ok = true;
                if (c == '{')
                {
                    v.kind = Value::Tab;
                    ++p;
                    Ws();
                    if (p < t.size() && t[p] == '}') ++p;
                    else
                        for (;;)
                        {
                            Ws();
                            std::string key;
                            if (!Str(key)) { ok = false; break; }
                            Ws();
                            if (p >= t.size() || t[p++] != ':') { ok = false; break; }
                            Value val;
                            if (!Read(val)) { ok = false; break; }
                            if (val.kind != Value::Nil) v.tab.emplace_back(Value::Of(key), std::move(val));
                            Ws();
                            if (p < t.size() && t[p] == ',') { ++p; continue; }
                            if (p < t.size() && t[p] == '}') { ++p; break; }
                            ok = false;
                            break;
                        }
                }
                else if (c == '[')
                {
                    v.kind = Value::Tab;
                    ++p;
                    Ws();
                    long long n = 0;
                    if (p < t.size() && t[p] == ']') ++p;
                    else
                        for (;;)
                        {
                            Value val;
                            if (!Read(val)) { ok = false; break; }
                            ++n;
                            if (val.kind != Value::Nil) v.tab.emplace_back(Value::Of(n), std::move(val));
                            Ws();
                            if (p < t.size() && t[p] == ',') { ++p; continue; }
                            if (p < t.size() && t[p] == ']') { ++p; break; }
                            ok = false;
                            break;
                        }
                }
                else if (c == '"') { v.kind = Value::Str; ok = Str(v.s); }
                else if (t.compare(p, 4, "true") == 0) { v.kind = Value::Bool; v.b = true; p += 4; }
                else if (t.compare(p, 5, "false") == 0) { v.kind = Value::Bool; v.b = false; p += 5; }
                else if (t.compare(p, 4, "null") == 0) { v.kind = Value::Nil; p += 4; }
                else
                {
                    const size_t start = p;
                    bool real = false;
                    while (p < t.size() && (std::isdigit(static_cast<unsigned char>(t[p])) || t[p] == '-' || t[p] == '+' || t[p] == '.' || t[p] == 'e' || t[p] == 'E'))
                    {
                        if (t[p] == '.' || t[p] == 'e' || t[p] == 'E') real = true;
                        ++p;
                    }
                    if (p == start) ok = false;
                    else
                    {
                        const std::string num = t.substr(start, p - start);
                        char* end = nullptr;
                        if (!real)
                        {
                            errno = 0;
                            const long long x = std::strtoll(num.c_str(), &end, 10);
                            if (errno == 0 && end && !*end) { v.kind = Value::Int; v.i = x; }
                            else real = true;
                        }
                        if (real)
                        {
                            v.kind = Value::Num;
                            v.n = std::strtod(num.c_str(), &end);
                            ok = end && !*end;
                        }
                    }
                }
                --depth;
                return ok;
            }
        };

        // --- Resources ------------------------------------------------------------------------------------
        struct Resource
        {
            std::string name;
            fs::path dir;
            lua_State* L = nullptr;
            bool stopping = false;
            long long serial = 0;   // each start's own number
            std::vector<std::pair<std::string, std::string>> clientFiles;   // client + shared scripts: (file, code)
            std::map<std::string, DataFile> dataFiles;                      // the manifest's "files", by file
            std::map<std::string, std::vector<std::string>> metadata;       // the whole manifest
        };

        struct Command
        {
            Resource* res;
            int ref;
            bool restricted;
            std::string name;
        };

        struct Sleeper
        {
            Resource* res;
            int threadRef;      // the coroutine (registry of res->L)
            long long wake;     // ms (Now())
            int source;         // the global "source" when it went to sleep
        };

        std::recursive_mutex g_mx;
        Host* g_host = nullptr;
        fs::path g_dir;
        std::map<std::string, std::unique_ptr<Resource>> g_res;   // running, by name
        std::map<std::string, Command> g_cmds;                     // by lower-case name
        std::vector<Sleeper> g_sleepers;
        std::vector<char> g_cancel;            // one flag per event being dispatched (nested)
        std::vector<long long> g_hitDamage;    // the damage of each VIMP:playerHit being dispatched (SetHitDamage)
        std::vector<std::string> g_toStop;     // StopResource from a script: done at the next Tick
        std::map<int, std::string> g_kicks;    // playerConnecting's setKickReason targets, by token
        std::set<std::string> g_netEvents;     // events a player's game may raise (RegisterNetEvent)
        int g_nextKick = 0;
        int g_calls = 0;                       // exports called inside one another
        long long g_nextSerial = 0;
        const auto g_t0 = std::chrono::steady_clock::now();

        long long Now()
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_t0).count();
        }

        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        void Log(const std::string& line)
        {
            if (g_host)
                g_host->Log(line);
        }

        Resource* Self(lua_State* L)
        {
            lua_getfield(L, LUA_REGISTRYINDEX, "vimp.res");
            auto* r = static_cast<Resource*>(lua_touserdata(L, -1));
            lua_pop(L, 1);
            return r;
        }

        int ToPlayer(lua_State* L, int idx)
        {
            if (lua_type(L, idx) == LUA_TSTRING)
                return std::atoi(lua_tostring(L, idx));
            return static_cast<int>(luaL_optinteger(L, idx, 0));
        }

        void SetSource(lua_State* L, int source)
        {
            lua_pushinteger(L, source);
            lua_setglobal(L, "source");
        }

        int GetSource(lua_State* L)
        {
            lua_getglobal(L, "source");
            const int s = static_cast<int>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            return s;
        }

        // Runs (or goes on with) a coroutine of res whose thread object is on top of res->L; it is popped.
        // A yield is Wait(ms): the coroutine is kept and woken later.
        void Resume(Resource* res, lua_State* co, int nargs, int source)
        {
            lua_State* L = res->L;
            SetSource(L, source);
            int nres = 0;
            const int st = lua_resume(co, L, nargs, &nres);
            if (st == LUA_YIELD)
            {
                long long ms = nres > 0 && lua_isnumber(co, -1) ? static_cast<long long>(lua_tonumber(co, -1)) : 0;
                lua_pop(co, nres);
                ms = std::max(0LL, ms);
                const int ref = luaL_ref(L, LUA_REGISTRYINDEX);   // pops the thread object
                g_sleepers.push_back({ res, ref, Now() + ms, source });
                return;
            }
            if (st != LUA_OK)
            {
                const char* msg = lua_tostring(co, -1);
                luaL_traceback(L, co, msg ? msg : "(error object is not a string)", 0);
                Log("[" + res->name + "] SCRIPT ERROR: " + std::string(lua_tostring(L, -1)));
                lua_pop(L, 1);
            }
            lua_pop(L, 1);   // the thread
        }

        // Starts fn (on top of 'from', a thread of res's state, popped there) in a new coroutine, with the
        // values and the extra pushed args. 'from' is the running coroutine when a script asks for it.
        using PushExtra = int (*)(lua_State* co, void* ctx);
        void Run(Resource* res, lua_State* from, const std::vector<Value>& args, int source, PushExtra extra = nullptr, void* ctx = nullptr)
        {
            lua_State* L = res->L;
            lua_State* co = lua_newthread(L);   // L top: the thread
            if (from == L)
                lua_insert(L, -2);               // [thread, fn]
            lua_xmove(from, co, 1);              // fn moved from 'from' to co; L top: the thread
            int n = PushAll(co, args);
            if (extra)
                n += extra(co, ctx);
            Resume(res, co, n, source);
        }

        std::vector<Resource*> RunningList()
        {
            std::vector<Resource*> v;
            for (auto& [n, r] : g_res)
                if (!r->stopping)
                    v.push_back(r.get());
            return v;
        }

        // An event to every running resource's handlers. False when one called CancelEvent().
        bool Dispatch(const std::string& name, const std::vector<Value>& args, int source, PushExtra extra = nullptr, void* ctx = nullptr)
        {
            g_cancel.push_back(0);
            for (Resource* r : RunningList())
            {
                lua_State* L = r->L;
                lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
                if (lua_getfield(L, -1, name.c_str()) != LUA_TTABLE)
                {
                    lua_pop(L, 2);
                    continue;
                }
                // The handlers in the order they were added (their ids).
                std::vector<lua_Integer> ids;
                lua_pushnil(L);
                while (lua_next(L, -2))
                {
                    if (lua_isinteger(L, -2))
                        ids.push_back(lua_tointeger(L, -2));
                    lua_pop(L, 1);
                }
                std::sort(ids.begin(), ids.end());
                for (const lua_Integer id : ids)
                {
                    if (lua_rawgeti(L, -1, id) != LUA_TFUNCTION)
                    {
                        lua_pop(L, 1);
                        continue;
                    }
                    Run(r, L, args, source, extra, ctx);
                }
                lua_pop(L, 2);
            }
            const bool canceled = g_cancel.back() != 0;
            g_cancel.pop_back();
            return !canceled;
        }

        std::vector<Value> ArgsFrom(lua_State* L, int first)
        {
            std::vector<Value> v;
            for (int i = first; i <= lua_gettop(L); ++i)
                v.push_back(ToValue(L, i));
            return v;
        }

        // --- The functions resources get --------------------------------------------------------------
        int L_print(lua_State* L)
        {
            std::string line;
            for (int i = 1; i <= lua_gettop(L); ++i)
            {
                if (i > 1) line += '\t';
                line += luaL_tolstring(L, i, nullptr);
                lua_pop(L, 1);
            }
            Log("[" + Self(L)->name + "] " + line);
            return 0;
        }

        int L_AddEventHandler(lua_State* L)
        {
            const char* name = luaL_checkstring(L, 1);
            luaL_checktype(L, 2, LUA_TFUNCTION);
            lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
            if (lua_getfield(L, -1, name) != LUA_TTABLE)
            {
                lua_pop(L, 1);
                lua_newtable(L);
                lua_pushvalue(L, -1);
                lua_setfield(L, -3, name);
            }
            lua_getfield(L, LUA_REGISTRYINDEX, "vimp.nextHandler");
            const lua_Integer id = lua_tointeger(L, -1) + 1;
            lua_pop(L, 1);
            lua_pushinteger(L, id);
            lua_setfield(L, LUA_REGISTRYINDEX, "vimp.nextHandler");
            lua_pushvalue(L, 2);
            lua_rawseti(L, -2, id);
            lua_pop(L, 2);
            // The event data: { key = name, id = id }, for RemoveEventHandler.
            lua_createtable(L, 0, 2);
            lua_pushstring(L, name);
            lua_setfield(L, -2, "key");
            lua_pushinteger(L, id);
            lua_setfield(L, -2, "id");
            return 1;
        }

        int L_RemoveEventHandler(lua_State* L)
        {
            luaL_checktype(L, 1, LUA_TTABLE);
            lua_getfield(L, 1, "key");
            lua_getfield(L, 1, "id");
            const char* name = lua_tostring(L, -2);
            const lua_Integer id = lua_tointeger(L, -1);
            if (name)
            {
                lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
                if (lua_getfield(L, -1, name) == LUA_TTABLE)
                {
                    lua_pushnil(L);
                    lua_rawseti(L, -2, id);
                }
            }
            return 0;
        }

        int L_RegisterNetEvent(lua_State* L)
        {
            // Players' games may raise it (TriggerServerEvent); with a function it is also a handler.
            g_netEvents.insert(luaL_checkstring(L, 1));
            if (lua_isfunction(L, 2))
                return L_AddEventHandler(L);
            return 0;
        }

        int L_TriggerEvent(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            Dispatch(name, ArgsFrom(L, 2), GetSource(L));
            return 0;
        }

        int L_CancelEvent(lua_State*)
        {
            if (!g_cancel.empty())
                g_cancel.back() = 1;
            return 0;
        }

        // SetHitDamage(n): in a 'VIMP:playerHit' handler, the damage this hit does (0: none).
        int L_SetHitDamage(lua_State* L)
        {
            const lua_Number n = luaL_checknumber(L, 1);
            if (!g_hitDamage.empty())
                g_hitDamage.back() = n <= 0 ? 0 : n >= 100000 ? 100000 : static_cast<long long>(n + 0.5);
            return 0;
        }

        int L_WasEventCanceled(lua_State* L)
        {
            lua_pushboolean(L, !g_cancel.empty() && g_cancel.back());
            return 1;
        }

        // The text of a chat line from chat:addMessage's argument ({ args = { author, text } } or a string).
        bool ChatFromArgs(const std::vector<Value>& a, std::string& author, std::string& text)
        {
            if (a.empty())
                return false;
            if (a[0].kind == Value::Str)
            {
                author = "*";
                text = a[0].s;
                return true;
            }
            if (a[0].kind != Value::Tab)
                return false;
            for (const auto& [k, v] : a[0].tab)
                if (k.kind == Value::Str && k.s == "args" && v.kind == Value::Tab)
                {
                    std::vector<std::string> parts;
                    for (long long i = 1;; ++i)
                    {
                        const auto it = std::find_if(v.tab.begin(), v.tab.end(), [&](auto& kv) { return kv.first.kind == Value::Int && kv.first.i == i; });
                        if (it == v.tab.end())
                            break;
                        std::string s = it->second.kind == Value::Str ? it->second.s : KeyText(it->second);
                        parts.push_back(s);
                    }
                    if (parts.empty())
                        return false;
                    if (parts.size() == 1)
                    {
                        author = "*";
                        text = parts[0];
                    }
                    else
                    {
                        author = parts[0];
                        for (size_t i = 1; i < parts.size(); ++i)
                            text += (i > 1 ? " " : "") + parts[i];
                    }
                    return true;
                }
            return false;
        }

        int L_TriggerClientEvent(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            const int target = ToPlayer(L, 2);
            const std::vector<Value> args = ArgsFrom(L, 3);
            Value arr;
            arr.kind = Value::Tab;
            for (size_t i = 0; i < args.size(); ++i)
                arr.tab.emplace_back(Value::Of(static_cast<long long>(i + 1)), args[i]);
            std::string json;
            ToJson(json, arr);
            g_host->ClientEvent(target, name, json);
            // Our clients show chat lines: the chat resource's two events become them.
            std::string author, text;
            if (name == "chat:addMessage" && ChatFromArgs(args, author, text))
                g_host->Chat(target, author, text);
            else if (name == "chatMessage" && args.size() >= 3 && args[0].kind == Value::Str && args[2].kind == Value::Str)
                g_host->Chat(target, args[0].s.empty() ? "*" : args[0].s, args[2].s);
            return 0;
        }

        int L_RegisterCommand(lua_State* L)
        {
            const std::string name = Lower(luaL_checkstring(L, 1));
            luaL_checktype(L, 2, LUA_TFUNCTION);
            const bool restricted = lua_toboolean(L, 3) != 0;
            Resource* r = Self(L);
            if (const auto it = g_cmds.find(name); it != g_cmds.end())
            {
                if (it->second.res == r)
                    luaL_unref(L, LUA_REGISTRYINDEX, it->second.ref);
                else
                    Log("[" + r->name + "] command /" + name + " replaces the one of " + it->second.res->name);
            }
            lua_pushvalue(L, 2);
            g_cmds[name] = { r, luaL_ref(L, LUA_REGISTRYINDEX), restricted, name };
            return 0;
        }

        int L_ExecuteCommand(lua_State* L)
        {
            g_host->Console(luaL_checkstring(L, 1));
            return 0;
        }

        int L_GetPlayers(lua_State* L)
        {
            const std::vector<int> ids = g_host->Players();
            lua_createtable(L, static_cast<int>(ids.size()), 0);
            for (size_t i = 0; i < ids.size(); ++i)
            {
                lua_pushstring(L, std::to_string(ids[i]).c_str());   // the ids are given as strings
                lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
            }
            return 1;
        }

        int L_GetNumPlayerIndices(lua_State* L)
        {
            lua_pushinteger(L, static_cast<lua_Integer>(g_host->Players().size()));
            return 1;
        }

        int L_GetPlayerFromIndex(lua_State* L)
        {
            const std::vector<int> ids = g_host->Players();
            const lua_Integer i = luaL_checkinteger(L, 1);
            if (i < 0 || i >= static_cast<lua_Integer>(ids.size()))
                return 0;
            lua_pushstring(L, std::to_string(ids[static_cast<size_t>(i)]).c_str());
            return 1;
        }

        int L_GetPlayerName(lua_State* L)
        {
            const std::string n = g_host->PlayerName(ToPlayer(L, 1));
            if (n.empty())
                return 0;
            lua_pushstring(L, n.c_str());
            return 1;
        }

        int L_GetPlayerIdentifiers(lua_State* L)
        {
            const std::vector<std::string> ids = g_host->PlayerIdentifiers(ToPlayer(L, 1));
            lua_createtable(L, static_cast<int>(ids.size()), 0);
            for (size_t i = 0; i < ids.size(); ++i)
            {
                lua_pushstring(L, ids[i].c_str());
                lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
            }
            return 1;
        }

        int L_GetNumPlayerIdentifiers(lua_State* L)
        {
            lua_pushinteger(L, static_cast<lua_Integer>(g_host->PlayerIdentifiers(ToPlayer(L, 1)).size()));
            return 1;
        }

        int L_GetPlayerIdentifier(lua_State* L)   // (player, index from 0)
        {
            const std::vector<std::string> ids = g_host->PlayerIdentifiers(ToPlayer(L, 1));
            const lua_Integer i = luaL_optinteger(L, 2, 0);
            if (i < 0 || i >= static_cast<lua_Integer>(ids.size()))
                return 0;
            lua_pushstring(L, ids[static_cast<size_t>(i)].c_str());
            return 1;
        }

        int L_GetPlayerIdentifierByType(lua_State* L)   // (player, "discord")
        {
            const std::string kind = std::string(luaL_checkstring(L, 2)) + ":";
            for (const std::string& id : g_host->PlayerIdentifiers(ToPlayer(L, 1)))
                if (id.rfind(kind, 0) == 0)
                {
                    lua_pushstring(L, id.c_str());
                    return 1;
                }
            return 0;
        }

        int L_GetPlayerEndpoint(lua_State* L)
        {
            const std::string e = g_host->PlayerEndpoint(ToPlayer(L, 1));
            if (e.empty())
                return 0;
            lua_pushstring(L, e.c_str());
            return 1;
        }

        int L_GetPlayerPing(lua_State* L)
        {
            lua_pushinteger(L, 0);   // not measured yet
            return 1;
        }

        // IsPlayerStaff(id): 2 admin, 1 moderator (server.cfg admins= / moderators=), false for a player.
        // IsPlayerAceAllowed(id, anything): true for the staff (VIMP has no ACL: staff or not).
        int L_IsPlayerStaff(lua_State* L)
        {
            const int role = g_host->PlayerRole(ToPlayer(L, 1));
            if (role > 0)
                lua_pushinteger(L, role);
            else
                lua_pushboolean(L, 0);
            return 1;
        }

        int L_IsPlayerAceAllowed(lua_State* L)
        {
            lua_pushboolean(L, g_host->PlayerRole(ToPlayer(L, 1)) > 0);
            return 1;
        }

        // GetRegisteredCommands(): { { name = 'kill', restricted = false, resource = 'VIMPHealth' }, ... }
        // (the chat's suggestions).
        int L_GetRegisteredCommands(lua_State* L)
        {
            lua_createtable(L, static_cast<int>(g_cmds.size()), 0);
            lua_Integer i = 0;
            for (auto& [n, c] : g_cmds)
            {
                lua_createtable(L, 0, 3);
                lua_pushstring(L, n.c_str());
                lua_setfield(L, -2, "name");
                lua_pushboolean(L, c.restricted);
                lua_setfield(L, -2, "restricted");
                lua_pushstring(L, c.res ? c.res->name.c_str() : "");
                lua_setfield(L, -2, "resource");
                lua_rawseti(L, -2, ++i);
            }
            return 1;
        }

        int L_GetPlayerPosition(lua_State* L)   // VIMP: x, y, z of the player in game, or nothing
        {
            float x = 0, y = 0, z = 0;
            if (!g_host->PlayerPosition(ToPlayer(L, 1), x, y, z))
                return 0;
            lua_pushnumber(L, x);
            lua_pushnumber(L, y);
            lua_pushnumber(L, z);
            return 3;
        }

        int L_DropPlayer(lua_State* L)
        {
            g_host->DropPlayer(ToPlayer(L, 1), luaL_optstring(L, 2, "Dropped by the server."));
            return 0;
        }

        // Threads: a coroutine; Wait yields its delay.
        int L_CreateThread(lua_State* L)
        {
            luaL_checktype(L, 1, LUA_TFUNCTION);
            lua_pushvalue(L, 1);
            Run(Self(L), L, {}, GetSource(L));
            return 0;
        }

        int L_Wait(lua_State* L)
        {
            if (!lua_isyieldable(L))
                return luaL_error(L, "Wait can only be called in a thread (CreateThread) or an event handler");
            lua_settop(L, 1);
            if (!lua_isnumber(L, 1))
            {
                lua_pop(L, 1);
                lua_pushinteger(L, 0);
            }
            return lua_yield(L, 1);
        }

        int L_SetTimeout(lua_State* L)
        {
            const lua_Integer ms = luaL_checkinteger(L, 1);
            luaL_checktype(L, 2, LUA_TFUNCTION);
            Resource* r = Self(L);
            // A coroutine not started yet, asleep until then: waking it starts the function.
            lua_State* co = lua_newthread(L);
            lua_pushvalue(L, 2);
            lua_xmove(L, co, 1);
            const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
            g_sleepers.push_back({ r, ref, Now() + std::max<lua_Integer>(0, ms), GetSource(L) });
            return 0;
        }

        int L_GetGameTimer(lua_State* L)
        {
            lua_pushinteger(L, Now());
            return 1;
        }

        int L_GetConvar(lua_State* L)
        {
            lua_pushstring(L, g_host->Convar(luaL_checkstring(L, 1), luaL_optstring(L, 2, "")).c_str());
            return 1;
        }

        int L_GetConvarInt(lua_State* L)
        {
            const std::string v = g_host->Convar(luaL_checkstring(L, 1), "");
            lua_pushinteger(L, v.empty() ? luaL_optinteger(L, 2, 0) : std::atoll(v.c_str()));
            return 1;
        }

        int L_GetCurrentResourceName(lua_State* L)
        {
            lua_pushstring(L, Self(L)->name.c_str());
            return 1;
        }

        fs::path ResourceDir(const std::string& name)
        {
            return g_dir / fs::path(std::u8string(name.begin(), name.end()));
        }

        std::string Utf8(const fs::path& p)
        {
            const std::u8string s = p.u8string();
            return std::string(s.begin(), s.end());
        }

        int L_GetResourcePath(lua_State* L)
        {
            lua_pushstring(L, Utf8(ResourceDir(luaL_checkstring(L, 1))).c_str());
            return 1;
        }

        bool HasManifest(const fs::path& dir)
        {
            std::error_code ec;
            return fs::is_regular_file(dir / "fxmanifest.lua", ec) || fs::is_regular_file(dir / "__resource.lua", ec);
        }

        int L_GetResourceState(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            const auto it = g_res.find(name);
            lua_pushstring(L, it != g_res.end() ? (it->second->stopping ? "stopping" : "started") : HasManifest(ResourceDir(name)) ? "stopped" : "missing");
            return 1;
        }

        // A file inside a resource's folder (no way out of it). The resource must be a real one: a plain name
        // (no path, not "." or "..") whose folder has a manifest, so "..", "server.cfg" cannot reach the server's
        // own settings or its salt file.
        bool ResourceFile(const std::string& res, const std::string& file, fs::path& out)
        {
            if (res.empty() || res.size() > 64 || res.find_first_of("/\\:") != std::string::npos || res == "." || res == ".." ||
                !HasManifest(ResourceDir(res)))
                return false;
            const fs::path rel = fs::path(std::u8string(file.begin(), file.end())).lexically_normal();
            if (rel.empty() || rel.is_absolute() || rel.has_root_name() || *rel.begin() == "..")
                return false;
            out = ResourceDir(res) / rel;
            return true;
        }

        int L_LoadResourceFile(lua_State* L)
        {
            fs::path p;
            if (!ResourceFile(luaL_checkstring(L, 1), luaL_checkstring(L, 2), p))
                return 0;
            std::ifstream in(p, std::ios::binary);
            if (!in)
                return 0;
            const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            lua_pushlstring(L, data.data(), data.size());
            return 1;
        }

        std::string Base64(const unsigned char* p, size_t n)
        {
            static const char* const k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            out.reserve((n + 2) / 3 * 4);
            for (size_t i = 0; i < n; i += 3)
            {
                const unsigned v = (p[i] << 16) | ((i + 1 < n ? p[i + 1] : 0) << 8) | (i + 2 < n ? p[i + 2] : 0);
                out += k[(v >> 18) & 63];
                out += k[(v >> 12) & 63];
                out += i + 1 < n ? k[(v >> 6) & 63] : '=';
                out += i + 2 < n ? k[v & 63] : '=';
            }
            return out;
        }

        // LoadResourceImage(resource, file[, maxHeight]) -> pixels (base64 of premultiplied BGRA), width, height:
        // a .png / .jpg of the resource, made at most maxHeight (default 128, up to 1024) pixels high and 1024 wide, for the
        // games' SetOverlayImage. nil and why when it cannot be read.
        int L_LoadResourceImage(lua_State* L)
        {
            fs::path p;
            if (!ResourceFile(luaL_checkstring(L, 1), luaL_checkstring(L, 2), p))
            {
                lua_pushnil(L);
                lua_pushstring(L, "no such file in the resource");
                return 2;
            }
            const UINT maxH = static_cast<UINT>(std::max<lua_Integer>(8, std::min<lua_Integer>(1024, luaL_optinteger(L, 3, 128))));
#ifdef _WIN32
            const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            std::string error = "the picture could not be read (a .png or .jpg?)";
            std::vector<unsigned char> px;
            UINT w = 0, h = 0;
            IWICImagingFactory* f = nullptr;
            IWICBitmapDecoder* dec = nullptr;
            IWICBitmapFrameDecode* frame = nullptr;
            IWICBitmapScaler* scaler = nullptr;
            IWICFormatConverter* conv = nullptr;
            if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
                SUCCEEDED(f->CreateDecoderFromFilename(p.wstring().c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
                SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w && h)
            {
                IWICBitmapSource* src = frame;
                if (h > maxH || w > 1024)   // the games take 1024 x 1024 at most
                {
                    const double k = std::min(static_cast<double>(maxH) / h, 1024.0 / w);
                    const UINT nw = std::max<UINT>(1, static_cast<UINT>(w * k)), nh = std::max<UINT>(1, static_cast<UINT>(h * k));
                    if (SUCCEEDED(f->CreateBitmapScaler(&scaler)) && SUCCEEDED(scaler->Initialize(frame, nw, nh, WICBitmapInterpolationModeFant)))
                    {
                        src = scaler;
                        w = nw;
                        h = nh;
                    }
                }
                if (w <= 1024 && SUCCEEDED(f->CreateFormatConverter(&conv)) &&
                    SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                {
                    px.resize(static_cast<size_t>(w) * h * 4);
                    if (FAILED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(px.size()), px.data())))
                        px.clear();
                }
                else if (w > 1024)
                    error = "the picture is too wide";
            }
            for (IUnknown* u : std::initializer_list<IUnknown*>{ conv, scaler, frame, dec, f })
                if (u)
                    u->Release();
            if (SUCCEEDED(init))
                CoUninitialize();
            if (px.empty())
            {
                lua_pushnil(L);
                lua_pushstring(L, error.c_str());
                return 2;
            }
            const std::string b64 = Base64(px.data(), px.size());
            lua_pushlstring(L, b64.data(), b64.size());
            lua_pushinteger(L, w);
            lua_pushinteger(L, h);
            return 3;
#else
            (void)maxH;
            lua_pushnil(L);
            lua_pushstring(L, "pictures are read on Windows only");
            return 2;
#endif
        }

        // LoadResourceFileBase64(resource, file) -> the file's bytes as base64 (nil when it cannot be read): a .jpg / .png
        // for the games' SetOverlayPicture (the map's tiles), much smaller on the wire than LoadResourceImage's pixels.
        int L_LoadResourceFileBase64(lua_State* L)
        {
            fs::path p;
            if (!ResourceFile(luaL_checkstring(L, 1), luaL_checkstring(L, 2), p))
                return 0;
            std::ifstream in(p, std::ios::binary);
            if (!in)
                return 0;
            const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (data.size() > 8 * 1024 * 1024)
                return 0;
            const std::string b64 = Base64(reinterpret_cast<const unsigned char*>(data.data()), data.size());
            lua_pushlstring(L, b64.data(), b64.size());
            return 1;
        }

        int L_SaveResourceFile(lua_State* L)
        {
            fs::path p;
            size_t len = 0;
            const char* data = luaL_checklstring(L, 3, &len);
            const lua_Integer n = luaL_optinteger(L, 4, -1);
            if (n >= 0 && static_cast<size_t>(n) < len)
                len = static_cast<size_t>(n);
            bool ok = false;
            if (ResourceFile(luaL_checkstring(L, 1), luaL_checkstring(L, 2), p))
            {
                std::error_code ec;
                fs::create_directories(p.parent_path(), ec);
                std::ofstream out(p, std::ios::binary | std::ios::trunc);
                ok = static_cast<bool>(out.write(data, static_cast<std::streamsize>(len)));
            }
            lua_pushboolean(L, ok);
            return 1;
        }

        // --- Key-value store (the usual SetResourceKvp family) -------------------------------------------
        // Each resource gets its own file <server>/data/kvp/<resource>.kvp, beside the resources folder (so
        // updating a resource never wipes what it saved). One line per key: "<type>\t<key>\t<value>", with
        // \\, \t and \n escaped; type s (string), i (integer) or f (float). Loaded on first use, written
        // at once (temporary file + rename) on every change, so a crash never loses a saved key.
        struct KvpValue
        {
            char type = 's';
            std::string text;
        };
        std::map<std::string, std::map<std::string, KvpValue>> g_kvp;

        fs::path KvpFile(const std::string& res)
        {
            return g_dir.parent_path() / "data" / "kvp" / fs::path(std::u8string(res.begin(), res.end()) + u8".kvp");
        }

        std::string KvpEscape(const std::string& s)
        {
            std::string out;
            out.reserve(s.size());
            for (const char c : s)
            {
                if (c == '\\')
                    out += "\\\\";
                else if (c == '\t')
                    out += "\\t";
                else if (c == '\n')
                    out += "\\n";
                else if (c == '\r')
                    out += "\\r";
                else
                    out += c;
            }
            return out;
        }

        std::string KvpUnescape(const std::string& s)
        {
            std::string out;
            out.reserve(s.size());
            for (size_t i = 0; i < s.size(); ++i)
            {
                if (s[i] != '\\' || i + 1 >= s.size())
                {
                    out += s[i];
                    continue;
                }
                const char c = s[++i];
                out += c == 't' ? '\t' : c == 'n' ? '\n' : c == 'r' ? '\r' : c;
            }
            return out;
        }

        std::map<std::string, KvpValue>& Kvp(const std::string& res)
        {
            auto it = g_kvp.find(res);
            if (it != g_kvp.end())
                return it->second;
            auto& m = g_kvp[res];
            std::ifstream in(KvpFile(res), std::ios::binary);
            std::string line;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                const size_t a = line.find('\t');
                const size_t b = a == std::string::npos ? a : line.find('\t', a + 1);
                if (a != 1 || b == std::string::npos)
                    continue;
                m[KvpUnescape(line.substr(a + 1, b - a - 1))] = KvpValue{ line[0], KvpUnescape(line.substr(b + 1)) };
            }
            return m;
        }

        bool KvpSave(const std::string& res)
        {
            const fs::path p = KvpFile(res);
            std::error_code ec;
            fs::create_directories(p.parent_path(), ec);
            fs::path tmp = p;
            tmp += ".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out)
                    return false;
                for (const auto& [key, v] : Kvp(res))
                    out << v.type << '\t' << KvpEscape(key) << '\t' << KvpEscape(v.text) << '\n';
                if (!out.flush())
                    return false;
            }
            fs::rename(tmp, p, ec);
            if (ec)
            {
                Log("[" + res + "] could not save its key-value store: " + ec.message());
                return false;
            }
            return true;
        }

        int KvpSet(lua_State* L, char type)
        {
            const std::string res = Self(L)->name;
            const std::string key = luaL_checkstring(L, 1);
            KvpValue v{ type, {} };
            if (type == 'i')
                v.text = std::to_string(static_cast<long long>(luaL_checkinteger(L, 2)));
            else if (type == 'f')
            {
                char buf[64];
                std::snprintf(buf, sizeof buf, "%.17g", static_cast<double>(luaL_checknumber(L, 2)));
                v.text = buf;
            }
            else
            {
                size_t n = 0;
                const char* s = luaL_checklstring(L, 2, &n);
                v.text.assign(s, n);
            }
            Kvp(res)[key] = std::move(v);
            lua_pushboolean(L, KvpSave(res));
            return 1;
        }

        int L_SetResourceKvp(lua_State* L) { return KvpSet(L, 's'); }
        int L_SetResourceKvpInt(lua_State* L) { return KvpSet(L, 'i'); }
        int L_SetResourceKvpFloat(lua_State* L) { return KvpSet(L, 'f'); }

        const KvpValue* KvpGet(lua_State* L)
        {
            auto& m = Kvp(Self(L)->name);
            const auto it = m.find(luaL_checkstring(L, 1));
            return it == m.end() ? nullptr : &it->second;
        }

        // GetResourceKvpString(key) -> string or nil
        int L_GetResourceKvpString(lua_State* L)
        {
            const KvpValue* v = KvpGet(L);
            if (!v)
                return 0;
            lua_pushlstring(L, v->text.data(), v->text.size());
            return 1;
        }

        // GetResourceKvpInt(key) -> integer (0 when missing)
        int L_GetResourceKvpInt(lua_State* L)
        {
            const KvpValue* v = KvpGet(L);
            lua_pushinteger(L, v ? static_cast<lua_Integer>(std::strtoll(v->text.c_str(), nullptr, 10)) : 0);
            return 1;
        }

        // GetResourceKvpFloat(key) -> number (0.0 when missing)
        int L_GetResourceKvpFloat(lua_State* L)
        {
            const KvpValue* v = KvpGet(L);
            lua_pushnumber(L, v ? static_cast<lua_Number>(std::strtod(v->text.c_str(), nullptr)) : 0.0);
            return 1;
        }

        int L_DeleteResourceKvp(lua_State* L)
        {
            const std::string res = Self(L)->name;
            const bool had = Kvp(res).erase(luaL_checkstring(L, 1)) != 0;
            lua_pushboolean(L, had ? KvpSave(res) : true);
            return 1;
        }

        // GetResourceKvpKeys([prefix]) -> sorted array of the keys starting with prefix (all keys without one).
        // Stands in for the usual StartFindKvp / FindKvp / EndFindKvp loop, which it also provides below.
        int L_GetResourceKvpKeys(lua_State* L)
        {
            const std::string prefix = luaL_optstring(L, 1, "");
            lua_newtable(L);
            lua_Integer i = 0;
            for (const auto& kv : Kvp(Self(L)->name))
                if (kv.first.compare(0, prefix.size(), prefix) == 0)
                {
                    lua_pushlstring(L, kv.first.data(), kv.first.size());
                    lua_rawseti(L, -2, ++i);
                }
            return 1;
        }

        // StartFindKvp(prefix) -> handle; FindKvp(handle) -> next key or nil; EndFindKvp(handle).
        std::map<lua_Integer, std::vector<std::string>> g_kvpFind;
        lua_Integer g_kvpFindNext = 1;

        int L_StartFindKvp(lua_State* L)
        {
            const std::string prefix = luaL_optstring(L, 1, "");
            std::vector<std::string> keys;
            for (const auto& kv : Kvp(Self(L)->name))
                if (kv.first.compare(0, prefix.size(), prefix) == 0)
                    keys.push_back(kv.first);
            std::reverse(keys.begin(), keys.end());   // popped from the back, so in order
            if (g_kvpFind.size() > 256)
                g_kvpFind.erase(g_kvpFind.begin());     // a script that never calls EndFindKvp
            const lua_Integer h = g_kvpFindNext++;
            g_kvpFind[h] = std::move(keys);
            lua_pushinteger(L, h);
            return 1;
        }

        int L_FindKvp(lua_State* L)
        {
            const auto it = g_kvpFind.find(luaL_checkinteger(L, 1));
            if (it == g_kvpFind.end() || it->second.empty())
                return 0;
            const std::string key = std::move(it->second.back());
            it->second.pop_back();
            lua_pushlstring(L, key.data(), key.size());
            return 1;
        }

        int L_EndFindKvp(lua_State* L)
        {
            g_kvpFind.erase(luaL_checkinteger(L, 1));
            return 0;
        }

        int L_StartResource(lua_State* L)
        {
            lua_pushboolean(L, Start(luaL_checkstring(L, 1)));
            return 1;
        }

        int L_StopResource(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            const bool running = g_res.count(name) != 0;
            if (running)
                g_toStop.push_back(name);   // never in the middle of its own code: at the next tick
            lua_pushboolean(L, running);
            return 1;
        }

        int L_json_encode(lua_State* L)
        {
            std::string out;
            ToJson(out, ToValue(L, 1));
            lua_pushlstring(L, out.data(), out.size());
            return 1;
        }

        int L_json_decode(lua_State* L)
        {
            const std::string text = luaL_checkstring(L, 1);
            JsonReader r{ text };
            Value v;
            if (!r.Read(v))
                return 0;
            r.Ws();
            if (r.p != text.size())
                return 0;
            return Push(L, v) ? 1 : 0;
        }

        // --- State bags, exports, the players' games, HTTP ------------------------------------------------
        // What lua_shared.inc and lua_server.inc build the scripts' functions on (names in "__").
        struct Shared { std::string json; bool server = true; };
        std::map<std::string, std::map<std::string, Shared>> g_state;   // by bag, by key
        constexpr size_t kStateKeys = 256, kPlayerStateKeys = 64, kStateBytes = 64 * 1024;

        bool PlainName(const std::string& s)
        {
            return !s.empty() && s.size() <= 64 && std::all_of(s.begin(), s.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '_' || c == ':' || c == '.' || c == '-'; });
        }
        std::string StateJson(const std::string& bag, const std::string& key, const std::string& json)
        {
            return "[\"" + bag + "\",\"" + key + "\"," + json + "]";
        }
        // Kept, told to every game and to the resources. A value the server set is the server's only.
        // Each side has its own number of keys: a player never takes the server's room.
        bool SetState(const std::string& bag, const std::string& key, const Value& v, bool server)
        {
            std::string json;
            ToJson(json, v);
            auto& keys = g_state[bag];
            const auto old = keys.find(key);
            const bool more = old == keys.end() || old->second.server != server;
            const auto held = std::count_if(keys.begin(), keys.end(), [server](const auto& k) { return k.second.server == server; });
            if (!PlainName(bag) || !PlainName(key) || json.size() > kStateBytes ||
                (more && static_cast<size_t>(held) >= (server ? kStateKeys : kPlayerStateKeys)) ||
                (!server && (json.size() > 4096 || (old != keys.end() && old->second.server))))
                return false;
            if (old != keys.end() && old->second.json == json && old->second.server == server)
                return true;
            if (v.kind == Value::Nil)
                keys.erase(key);
            else
                keys[key] = { json, server };
            g_host->ClientEvent(-1, "__state", StateJson(bag, key, json));
            Dispatch("__state", { Value::Of(bag), Value::Of(key), v }, 0);
            return true;
        }
        int L_stateGet(lua_State* L)
        {
            const auto bag = g_state.find(luaL_checkstring(L, 1));
            if (bag == g_state.end())
                return 0;
            const auto it = bag->second.find(luaL_checkstring(L, 2));
            if (it == bag->second.end())
                return 0;
            JsonReader r{ it->second.json };
            Value v;
            r.Read(v);
            return Push(L, v) ? 1 : 0;
        }
        int L_stateSet(lua_State* L)
        {
            lua_pushboolean(L, SetState(luaL_checkstring(L, 1), luaL_checkstring(L, 2), ToValue(L, 3), true));
            return 1;
        }

        // __call(resource, name, ...): a function another resource gave with exports(name, f).
        int L_call(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            const auto it = g_res.find(name);
            if (it == g_res.end() || it->second->stopping)
                return luaL_error(L, "exports.%s: this resource is not running", name.c_str());
            if (g_calls > 32)
                return luaL_error(L, "exports.%s: too many calls inside calls", name.c_str());
            std::string failed;
            std::vector<Value> got;
            {
                const std::vector<Value> args = ArgsFrom(L, 2);
                lua_State* M = it->second->L;
                lua_State* co = lua_newthread(M);   // its own stack: that resource may be in the middle of a call
                lua_getglobal(co, "__export");
                const int nargs = PushAll(co, args);
                ++g_calls;
                const int st = lua_pcall(co, nargs, LUA_MULTRET, 0);
                --g_calls;
                if (st == LUA_OK)
                    got = ArgsFrom(co, 1);
                else
                    failed = lua_tostring(co, -1) ? lua_tostring(co, -1) : "error";
                for (int i = lua_gettop(M); i > 0; --i)   // the thread, wherever the call left it
                    if (lua_tothread(M, i) == co)
                    {
                        lua_remove(M, i);
                        break;
                    }
            }
            if (!failed.empty())
            {
                lua_pushlstring(L, failed.data(), failed.size());
                failed = std::string();
                return lua_error(L);
            }
            luaL_checkstack(L, static_cast<int>(got.size()), "exports");
            return PushAll(L, got);
        }

        // A model key is an unsigned 64-bit number: the same bits as a Lua integer.
        void PushModel(lua_State* L, const std::string& decimal)
        {
            lua_pushinteger(L, static_cast<lua_Integer>(std::strtoull(decimal.c_str(), nullptr, 10)));
        }
        // __player(id): what its game last said, as a table; nothing when not in game.
        int L_player(lua_State* L)
        {
            Host::GameState g;
            if (!g_host->PlayerState(ToPlayer(L, 1), g))
                return 0;
            std::vector<std::string> f;
            for (size_t at = 0; at <= g.pos.size();)
            {
                const size_t t = std::min(g.pos.find('\t', at), g.pos.size());
                f.push_back(g.pos.substr(at, t - at));
                at = t + 1;
            }
            lua_newtable(L);
            const auto number = [&](const char* name, size_t i) {
                if (i < f.size() && !f[i].empty())
                {
                    lua_pushnumber(L, std::strtod(f[i].c_str(), nullptr));
                    lua_setfield(L, -2, name);
                }
            };
            const auto text = [&](const char* name, const std::string& v) {
                if (!v.empty())
                {
                    lua_pushlstring(L, v.data(), v.size());
                    lua_setfield(L, -2, name);
                }
            };
            number("x", 0), number("y", 1), number("z", 2), number("heading", 3), number("speed", 4);
            if (f.size() >= 14)
            {
                PushModel(L, f[5]);
                lua_setfield(L, -2, "vehicle");
                number("health", 6), number("owner", 7), number("vx", 9), number("vy", 10), number("vz", 11);
                number("rx", 12), number("ry", 13), number("rz", 14), number("flags", 15), number("weapon", 16);
                number("yaw", 17), number("pitch", 18), number("shots", 19);
            }
            text("outfit", g.outfit), text("look", g.look), text("damage", g.damage), text("character", g.character);
            lua_pushinteger(L, g.bucket);
            lua_setfield(L, -2, "bucket");
            return 1;
        }
        int L_setBucket(lua_State* L)
        {
            g_host->SetBucket(ToPlayer(L, 1), static_cast<int>(luaL_checkinteger(L, 2)));
            return 0;
        }
        int L_vehicles(lua_State* L)
        {
            const std::vector<Host::Vehicle> all = g_host->Vehicles();
            lua_createtable(L, static_cast<int>(all.size()), 0);
            for (size_t i = 0; i < all.size(); ++i)
            {
                const Host::Vehicle& v = all[i];
                lua_createtable(L, 0, 8);
                const auto number = [&](const char* name, double n) { lua_pushnumber(L, n); lua_setfield(L, -2, name); };
                const auto whole = [&](const char* name, int n) { lua_pushinteger(L, n); lua_setfield(L, -2, name); };
                whole("key", v.key), whole("owner", v.owner), whole("driver", v.driver);
                number("x", v.x), number("y", v.y), number("z", v.z), number("heading", v.heading);
                PushModel(L, v.model);
                lua_setfield(L, -2, "model");
                lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
            }
            return 1;
        }
        int L_createVehicle(lua_State* L)   // model key, x, y, z, heading
        {
            Host::Vehicle v;
            const auto model = static_cast<unsigned long long>(luaL_checkinteger(L, 1));
            v.x = static_cast<float>(luaL_checknumber(L, 2)), v.y = static_cast<float>(luaL_checknumber(L, 3));
            v.z = static_cast<float>(luaL_checknumber(L, 4)), v.heading = static_cast<float>(luaL_optnumber(L, 5, 0));
            for (const float n : { v.x, v.y, v.z, v.heading })
                if (!std::isfinite(n) || std::fabs(n) >= 100000.0f)
                    return luaL_error(L, "CreateVehicle: not a place in the world");
            if (model)
                v.model = std::to_string(model);
            lua_pushinteger(L, model ? g_host->CreateVehicle(v) : 0);
            return 1;
        }
        int L_deleteVehicle(lua_State* L)
        {
            lua_pushboolean(L, g_host->DeleteVehicle(static_cast<int>(luaL_checkinteger(L, 1))));
            return 1;
        }
        // __modelKey(name): a model's key from its name, as the game keys them (MurmurHash3 x64 128, low half).
        int L_modelKey(lua_State* L)
        {
            using U = unsigned long long;
            const std::string d = Lower(luaL_checkstring(L, 1));
            const auto rotl = [](U x, int n) { return (x << n) | (x >> (64 - n)); };
            const auto mix = [](U k) {
                k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ull;
                return k ^ (k >> 33);
            };
            constexpr U c1 = 0x87c37b91114253d5ull, c2 = 0x4cf5ad432745937full;
            const auto word = [&](size_t at, size_t len) {
                U v = 0;
                for (size_t i = 0; i < len; ++i)
                    v |= static_cast<U>(static_cast<unsigned char>(d[at + i])) << (8 * i);
                return v;
            };
            const auto one = [&](U k) { return rotl(k * c1, 31) * c2; };
            const auto two = [&](U k) { return rotl(k * c2, 33) * c1; };
            U a = 0, b = 0;
            const size_t n = d.size(), tail = n / 16 * 16, rest = n - tail;
            for (size_t i = 0; i < tail; i += 16)
            {
                a = (rotl(a ^ one(word(i, 8)), 27) + b) * 5 + 0x52dce729;
                b = (rotl(b ^ two(word(i + 8, 8)), 31) + a) * 5 + 0x38495ab5;
            }
            if (rest > 8)
                b ^= two(word(tail + 8, rest - 8));
            if (rest)
                a ^= one(word(tail, std::min<size_t>(rest, 8)));
            a ^= n, b ^= n;
            a += b, b += a;
            lua_pushinteger(L, static_cast<lua_Integer>(mix(a) + mix(b)));
            return 1;
        }
        int L_clock(lua_State* L)   // () -> minutes after midnight, ms a minute; (minutes, ms) sets them
        {
            int ms = 0;
            if (!lua_isnoneornil(L, 1))
            {
                g_host->Clock(ms);
                const double minutes = luaL_checknumber(L, 1);
                if (!std::isfinite(minutes))
                    return luaL_argerror(L, 1, "a time");
                g_host->SetClock(std::fmod(std::fmod(minutes, 1440.0) + 1440.0, 1440.0),
                                 static_cast<int>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, ms), 0, 3600000)));
            }
            lua_pushnumber(L, g_host->Clock(ms));
            lua_pushinteger(L, ms);
            return 2;
        }
        int L_weather(lua_State* L)   // () -> the weather; (value) sets it first
        {
            if (!lua_isnoneornil(L, 1))
            {
                size_t n = 0;
                const char* value = luaL_checklstring(L, 1, &n);
                if (n > 64)
                    return luaL_argerror(L, 1, "a weather's name or key");
                g_host->SetServerWeather(std::string(value, n));
            }
            const std::string weather = g_host->Weather();
            lua_pushlstring(L, weather.data(), weather.size());
            return 1;
        }
        int L_SetConvar(lua_State* L)
        {
            g_host->SetConvar(luaL_checkstring(L, 1), luaL_tolstring(L, 2, nullptr));
            return 0;
        }
        int L_GetNumResources(lua_State* L)
        {
            lua_pushinteger(L, static_cast<lua_Integer>(Available().size()));
            return 1;
        }
        int L_GetResourceByFindIndex(lua_State* L)
        {
            const std::vector<std::string> all = Available();
            const lua_Integer i = luaL_checkinteger(L, 1);
            if (i < 0 || i >= static_cast<lua_Integer>(all.size()))
                return 0;
            lua_pushstring(L, all[static_cast<size_t>(i)].c_str());
            return 1;
        }
        // The manifest's entries ("version 'x'", "author 'y'", "client_scripts {...}"), of a running resource.
        const std::vector<std::string>* Metadata(lua_State* L)
        {
            const auto it = g_res.find(luaL_checkstring(L, 1));
            if (it == g_res.end())
                return nullptr;
            const auto m = it->second->metadata.find(luaL_checkstring(L, 2));
            return m == it->second->metadata.end() ? nullptr : &m->second;
        }
        int L_GetNumResourceMetadata(lua_State* L)
        {
            const auto* list = Metadata(L);
            lua_pushinteger(L, list ? static_cast<lua_Integer>(list->size()) : 0);
            return 1;
        }
        int L_GetResourceMetadata(lua_State* L)
        {
            const auto* list = Metadata(L);
            const lua_Integer i = luaL_optinteger(L, 3, 0);
            if (!list || i < 0 || i >= static_cast<lua_Integer>(list->size()))
                return 0;
            lua_pushstring(L, (*list)[static_cast<size_t>(i)].c_str());
            return 1;
        }

        // __http(url, method, body, headers, callback): asked on a thread of its own, the answer given at a tick.
        struct HttpAnswer { std::string resource; int ref = 0; long long state = 0; int status = 0; std::string body; Value headers; };
        std::mutex g_httpLock;
        std::vector<HttpAnswer> g_httpDone;   // under g_httpLock
        std::atomic<int> g_httpRunning{ 0 };
        constexpr size_t kHttpBytes = 16u << 20;

        std::wstring WideText(const std::string& s)
        {
            const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            std::wstring w(static_cast<size_t>(std::max(n, 0)), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
            return w;
        }
        std::string NarrowText(const wchar_t* w)
        {
            const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
            std::string s(static_cast<size_t>(std::max(n - 1, 0)), '\0');
            if (n > 1)
                WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
            return s;
        }
        void HttpRun(const std::wstring& url, const std::wstring& method, const std::string& body, const std::wstring& headers, HttpAnswer& out)
        {
            out.headers.kind = Value::Tab;
            wchar_t host[256] = {}, path[4096] = {};
            URL_COMPONENTS u{};
            u.dwStructSize = sizeof(u);
            u.lpszHostName = host, u.dwHostNameLength = 256;
            u.lpszUrlPath = path, u.dwUrlPathLength = 4096;   // with what follows "?"
            if (!WinHttpCrackUrl(url.c_str(), 0, 0, &u))
                return;
            HINTERNET session = WinHttpOpen(L"VIMP-Server", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (!session)
                return;
            WinHttpSetTimeouts(session, 10000, 10000, 20000, 30000);
            if (HINTERNET conn = WinHttpConnect(session, host, u.nPort, 0))
            {
                if (HINTERNET req = WinHttpOpenRequest(conn, method.c_str(), *path ? path : L"/", nullptr, WINHTTP_NO_REFERER,
                        WINHTTP_DEFAULT_ACCEPT_TYPES, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0))
                {
                    if (WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), headers.empty() ? 0 : static_cast<DWORD>(-1),
                            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                            static_cast<DWORD>(body.size()), 0) && WinHttpReceiveResponse(req, nullptr))
                    {
                        DWORD status = 0, size = sizeof(status);
                        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
                        size = 0;
                        WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, WINHTTP_NO_HEADER_INDEX);
                        if (size && size < (1u << 20))
                        {
                            std::wstring raw(size / sizeof(wchar_t) + 1, L'\0');
                            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &size, WINHTTP_NO_HEADER_INDEX))
                            {
                                std::istringstream lines(NarrowText(raw.c_str()));
                                for (std::string line; std::getline(lines, line);)
                                    if (const auto c = line.find(": "); c != std::string::npos)
                                    {
                                        while (!line.empty() && line.back() == '\r')
                                            line.pop_back();
                                        out.headers.tab.emplace_back(Value::Of(line.substr(0, c)), Value::Of(line.substr(c + 2)));
                                    }
                            }
                        }
                        char buf[16384];
                        bool whole = true;
                        for (DWORD got = 0; WinHttpReadData(req, buf, sizeof(buf), &got) && got;)
                        {
                            if (out.body.size() + got > kHttpBytes)
                            {
                                whole = false;
                                break;
                            }
                            out.body.append(buf, got);
                        }
                        out.status = whole ? static_cast<int>(status) : 0;
                    }
                    WinHttpCloseHandle(req);
                }
                WinHttpCloseHandle(conn);
            }
            WinHttpCloseHandle(session);
        }
        int L_http(lua_State* L)
        {
            const std::wstring url = WideText(luaL_checkstring(L, 1)), method = WideText(luaL_checkstring(L, 2));
            size_t len = 0;
            const char* data = luaL_optlstring(L, 3, "", &len);
            const std::string body(data, len);
            const std::wstring headers = WideText(luaL_optstring(L, 4, ""));
            luaL_checktype(L, 5, LUA_TFUNCTION);
            if (++g_httpRunning > 32)
            {
                --g_httpRunning;
                return 0;
            }
            HttpAnswer out;
            out.resource = Self(L)->name;
            out.state = Self(L)->serial;
            lua_pushvalue(L, 5);
            out.ref = luaL_ref(L, LUA_REGISTRYINDEX);
            std::thread([url, method, body, headers, out]() mutable {
                HttpRun(url, method, body, headers, out);
                {
                    std::lock_guard<std::mutex> l(g_httpLock);
                    g_httpDone.push_back(std::move(out));
                }
                --g_httpRunning;
            }).detach();
            lua_pushboolean(L, 1);
            return 1;
        }
        void HttpAnswers()
        {
            std::vector<HttpAnswer> done;
            {
                std::lock_guard<std::mutex> l(g_httpLock);
                done.swap(g_httpDone);
            }
            for (HttpAnswer& a : done)
            {
                const auto it = g_res.find(a.resource);
                if (it == g_res.end() || it->second->stopping || it->second->serial != a.state)
                    continue;   // stopped, or started again, since
                Resource* r = it->second.get();
                lua_rawgeti(r->L, LUA_REGISTRYINDEX, a.ref);
                luaL_unref(r->L, LUA_REGISTRYINDEX, a.ref);
                Run(r, r->L, { Value::Of(static_cast<long long>(a.status)), Value::Of(a.body), a.headers }, 0);
            }
        }

        // --- What the players do, told as events ---------------------------------------------------------
        struct Watched { bool alive = true; std::string vehicle = "0"; std::string weapon = "0"; int owner = 0; };
        std::map<int, Watched> g_watched;
        long long g_watchAt = 0;
        void WatchPlayers()
        {
            if (Now() - g_watchAt < 100)
                return;
            g_watchAt = Now();
            std::set<int> here;
            for (const int id : g_host->Players())
            {
                Host::GameState g;
                if (!g_host->PlayerState(id, g))
                    continue;
                std::vector<std::string> f;
                std::istringstream in(g.pos);
                for (std::string one; std::getline(in, one, '\t');)
                    f.push_back(one);
                if (f.size() < 20)
                    continue;
                here.insert(id);
                const auto [it, fresh] = g_watched.try_emplace(id);
                Watched& w = it->second;
                const unsigned flags = static_cast<unsigned>(std::strtoul(f[15].c_str(), nullptr, 10));
                const int owner = std::atoi(f[7].c_str());
                Watched is;
                is.alive = std::strtod(f[6].c_str(), nullptr) > 0;
                is.vehicle = flags & 1 ? f[5] : "0";
                is.owner = flags & 1 ? owner : 0;
                is.weapon = f[16];
                const Watched was = w;
                w = is;
                const auto model = [](const std::string& m) { return Value::Of(static_cast<long long>(std::strtoull(m.c_str(), nullptr, 10))); };
                if (fresh)
                    Dispatch("VIMP:playerSpawned", {}, id);
                if (was.alive && !is.alive)
                    Dispatch("VIMP:playerDied", {}, id);
                if (!was.alive && is.alive)
                    Dispatch("VIMP:playerRespawned", {}, id);
                const bool sat = was.vehicle != "0" || was.owner, sits = is.vehicle != "0" || is.owner;
                if (sat && (!sits || was.vehicle != is.vehicle || was.owner != is.owner))
                    Dispatch("VIMP:leftVehicle", { model(was.vehicle), Value::Of(static_cast<long long>(was.owner)) }, id);
                if (sits && (!sat || was.vehicle != is.vehicle || was.owner != is.owner))
                    Dispatch("VIMP:enteredVehicle", { model(is.vehicle), Value::Of(static_cast<long long>(is.owner)) }, id);
                if (was.weapon != is.weapon)
                    Dispatch("VIMP:weaponChanged", { model(is.weapon), model(was.weapon) }, id);
            }
            std::erase_if(g_watched, [&](const auto& kv) { return !here.count(kv.first); });
        }

        const char kShared[] =
#include "lua_shared.inc"
            ;
        const char kServer[] =
#include "lua_server.inc"
            ;

        // playerConnecting's setKickReason(reason) and deferrals.done(reason).
        int L_setKickReason(lua_State* L)
        {
            const int token = static_cast<int>(lua_tointeger(L, lua_upvalueindex(1)));
            if (const auto it = g_kicks.find(token); it != g_kicks.end())
                it->second = luaL_optstring(L, 1, "");
            return 0;
        }

        int L_noop(lua_State*) { return 0; }

        int PushConnecting(lua_State* co, void* ctx)
        {
            const int token = *static_cast<int*>(ctx);
            lua_pushinteger(co, token);
            lua_pushcclosure(co, L_setKickReason, 1);
            // deferrals: VIMP does not hold players back; done(reason) still refuses them.
            lua_createtable(co, 0, 4);
            lua_pushcfunction(co, L_noop);
            lua_setfield(co, -2, "defer");
            lua_pushcfunction(co, L_noop);
            lua_setfield(co, -2, "update");
            lua_pushcfunction(co, L_noop);
            lua_setfield(co, -2, "presentCard");
            lua_pushinteger(co, token);
            lua_pushcclosure(co, L_setKickReason, 1);
            lua_setfield(co, -2, "done");
            return 2;
        }

        template<bool update>
        int ReplicationOption(lua_State* L)
        {
            const unsigned bit = replication::channel(luaL_checkstring(L, 1));
            if (!bit) return luaL_argerror(L, 1, "unknown replication channel");
            if (update) luaL_checktype(L, 2, LUA_TBOOLEAN);
            const int index = update ? 3 : 2;
            const auto player = lua_isnoneornil(L, index) ? 0 : luaL_checkinteger(L, index);
            if (player < 0 || player > 2147483647 || (!player && !lua_isnoneornil(L,index)))
                return luaL_argerror(L, index, "expected positive player id");
            const int result = replication::configure(bit, static_cast<int>(player), update ? lua_toboolean(L,2) : -1);
            if (result < 0) lua_pushnil(L);
            else lua_pushboolean(L,result);
            return 1;
        }

        template<bool update>
        int ServerRule(lua_State* L)
        {
            const unsigned bit = replication::rule(luaL_checkstring(L, 1));
            if (!bit) return luaL_argerror(L, 1, "unknown rule");
            if (update) luaL_checktype(L, 2, LUA_TBOOLEAN);
            const int index = update ? 3 : 2;
            const auto player = lua_isnoneornil(L, index) ? 0 : luaL_checkinteger(L, index);
            if (player < 0 || player > 2147483647 || (!player && !lua_isnoneornil(L,index)))
                return luaL_argerror(L, index, "expected positive player id");
            const int result = replication::setRule(bit, static_cast<int>(player), update ? lua_toboolean(L,2) : -1);
            if (result < 0) lua_pushnil(L);
            else lua_pushboolean(L,result);
            return 1;
        }

        void Register(lua_State* L)
        {
            static const luaL_Reg fns[] = {
                { "SetReplicationEnabled", ReplicationOption<true> },
                { "IsReplicationEnabled", ReplicationOption<false> },
                { "SetServerRule", ServerRule<true> },
                { "IsServerRuleEnabled", ServerRule<false> },
                { "print", L_print },
                { "AddEventHandler", L_AddEventHandler },
                { "RemoveEventHandler", L_RemoveEventHandler },
                { "RegisterNetEvent", L_RegisterNetEvent },
                { "RegisterServerEvent", L_RegisterNetEvent },
                { "TriggerEvent", L_TriggerEvent },
                { "CancelEvent", L_CancelEvent },
                { "WasEventCanceled", L_WasEventCanceled },
                { "SetHitDamage", L_SetHitDamage },
                { "TriggerClientEvent", L_TriggerClientEvent },
                { "TriggerLatentClientEvent", L_TriggerClientEvent },
                { "RegisterCommand", L_RegisterCommand },
                { "ExecuteCommand", L_ExecuteCommand },
                { "GetPlayers", L_GetPlayers },
                { "GetNumPlayerIndices", L_GetNumPlayerIndices },
                { "GetPlayerFromIndex", L_GetPlayerFromIndex },
                { "GetPlayerName", L_GetPlayerName },
                { "GetPlayerIdentifiers", L_GetPlayerIdentifiers },
                { "GetNumPlayerIdentifiers", L_GetNumPlayerIdentifiers },
                { "GetPlayerIdentifier", L_GetPlayerIdentifier },
                { "GetPlayerIdentifierByType", L_GetPlayerIdentifierByType },
                { "GetPlayerEndpoint", L_GetPlayerEndpoint },
                { "GetPlayerPing", L_GetPlayerPing },
                { "GetPlayerPosition", L_GetPlayerPosition },
                { "IsPlayerStaff", L_IsPlayerStaff },
                { "IsPlayerAceAllowed", L_IsPlayerAceAllowed },
                { "GetRegisteredCommands", L_GetRegisteredCommands },
                { "DropPlayer", L_DropPlayer },
                { "CreateThread", L_CreateThread },
                { "Wait", L_Wait },
                { "SetTimeout", L_SetTimeout },
                { "GetGameTimer", L_GetGameTimer },
                { "GetConvar", L_GetConvar },
                { "GetConvarInt", L_GetConvarInt },
                { "GetCurrentResourceName", L_GetCurrentResourceName },
                { "GetResourcePath", L_GetResourcePath },
                { "GetResourceState", L_GetResourceState },
                { "LoadResourceFile", L_LoadResourceFile },
                { "LoadResourceImage", L_LoadResourceImage },
                { "LoadResourceFileBase64", L_LoadResourceFileBase64 },
                { "SaveResourceFile", L_SaveResourceFile },
                { "SetResourceKvp", L_SetResourceKvp },
                { "SetResourceKvpNoSync", L_SetResourceKvp },
                { "SetResourceKvpInt", L_SetResourceKvpInt },
                { "SetResourceKvpFloat", L_SetResourceKvpFloat },
                { "GetResourceKvpString", L_GetResourceKvpString },
                { "GetResourceKvpInt", L_GetResourceKvpInt },
                { "GetResourceKvpFloat", L_GetResourceKvpFloat },
                { "DeleteResourceKvp", L_DeleteResourceKvp },
                { "GetResourceKvpKeys", L_GetResourceKvpKeys },
                { "StartFindKvp", L_StartFindKvp },
                { "FindKvp", L_FindKvp },
                { "EndFindKvp", L_EndFindKvp },
                { "StartResource", L_StartResource },
                { "StopResource", L_StopResource },
                { "SetConvar", L_SetConvar },
                { "GetNumResources", L_GetNumResources },
                { "GetResourceByFindIndex", L_GetResourceByFindIndex },
                { "GetNumResourceMetadata", L_GetNumResourceMetadata },
                { "GetResourceMetadata", L_GetResourceMetadata },
                { "__stateGet", L_stateGet },
                { "__stateSet", L_stateSet },
                { "__call", L_call },
                { "__player", L_player },
                { "__setBucket", L_setBucket },
                { "__vehicles", L_vehicles },
                { "__createVehicle", L_createVehicle },
                { "__deleteVehicle", L_deleteVehicle },
                { "__modelKey", L_modelKey },
                { "__clock", L_clock },
                { "__weather", L_weather },
                { "__http", L_http },
                { nullptr, nullptr },
            };
            lua_pushglobaltable(L);
            luaL_setfuncs(L, fns, 0);
            lua_pop(L, 1);
            // Citizen.CreateThread / Wait / SetTimeout / Trace, as scripts often write them.
            lua_createtable(L, 0, 4);
            lua_pushcfunction(L, L_CreateThread);
            lua_setfield(L, -2, "CreateThread");
            lua_pushcfunction(L, L_Wait);
            lua_setfield(L, -2, "Wait");
            lua_pushcfunction(L, L_SetTimeout);
            lua_setfield(L, -2, "SetTimeout");
            lua_pushcfunction(L, L_print);
            lua_setfield(L, -2, "Trace");
            lua_setglobal(L, "Citizen");
            lua_createtable(L, 0, 2);
            lua_pushcfunction(L, L_json_encode);
            lua_setfield(L, -2, "encode");
            lua_pushcfunction(L, L_json_decode);
            lua_setfield(L, -2, "decode");
            lua_setglobal(L, "json");
            SetSource(L, 0);
            for (const auto& [name, code] : { std::pair{ "=server", std::string_view(kServer) }, std::pair{ "=shared", std::string_view(kShared) } })
                if (luaL_loadbuffer(L, code.data(), code.size(), name) != LUA_OK || lua_pcall(L, 0, 0, 0) != LUA_OK)
                {
                    Log(std::string("the server's own Lua functions: ") + lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
            if (lua_getglobal(L, "__after") != LUA_TFUNCTION || lua_pcall(L, 0, 0, 0) != LUA_OK)
            {
                Log(std::string("the server's own Lua functions: ") + (lua_tostring(L, -1) ? lua_tostring(L, -1) : "not loaded"));
                lua_pop(L, 1);
            }
        }

        // --- fxmanifest.lua ----------------------------------------------------------------------------
        struct Manifest
        {
            std::map<std::string, std::vector<std::string>> lists;   // "server_script" -> files ...
        };

        int L_manifestEntry(lua_State* L)
        {
            auto* m = static_cast<Manifest*>(lua_touserdata(L, lua_upvalueindex(1)));
            std::string key = lua_tostring(L, lua_upvalueindex(2));
            // server_scripts { ... } and server_script '...' are the same list.
            if (key.size() > 1 && key.back() == 's' && key != "files" && key != "lua54" && key != "games" && key != "dependencies")
                key.pop_back();
            if (key == "dependencie")
                key = "dependency";
            auto& list = m->lists[key];
            for (int i = 1; i <= lua_gettop(L); ++i)
            {
                if (lua_type(L, i) == LUA_TSTRING)
                    list.push_back(lua_tostring(L, i));
                else if (lua_istable(L, i))
                    for (lua_Integer j = 1; lua_rawgeti(L, i, j) == LUA_TSTRING; ++j)
                    {
                        list.push_back(lua_tostring(L, -1));
                        lua_pop(L, 1);
                    }
                lua_settop(L, std::max(lua_gettop(L), i));
            }
            // Returns itself, so "key 'a' 'b'" chains also work.
            lua_pushvalue(L, lua_upvalueindex(3));
            return 1;
        }

        int L_manifestIndex(lua_State* L)   // _G's __index in the manifest: any name is an entry
        {
            auto* m = lua_touserdata(L, lua_upvalueindex(1));
            const char* key = lua_tostring(L, 2);
            if (!key)
                return 0;
            lua_pushlightuserdata(L, m);
            lua_pushstring(L, key);
            lua_pushnil(L);   // placeholder for itself
            lua_pushcclosure(L, L_manifestEntry, 3);
            lua_pushvalue(L, -1);
            lua_setupvalue(L, -2, 3);
            return 1;
        }

        bool ReadFile(const fs::path& p, std::string& data)
        {
            std::ifstream in(p, std::ios::binary);
            if (!in)
                return false;
            data.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            return true;
        }

        bool ReadManifest(const fs::path& dir, Manifest& m, std::string& err)
        {
            fs::path file = dir / "fxmanifest.lua";
            std::error_code ec;
            if (!fs::is_regular_file(file, ec))
                file = dir / "__resource.lua";
            std::string code;
            if (!ReadFile(file, code))
            {
                err = "no fxmanifest.lua";
                return false;
            }
            lua_State* L = luaL_newstate();
            luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
            luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
            lua_settop(L, 0);
            lua_pushglobaltable(L);
            lua_createtable(L, 0, 1);
            lua_pushlightuserdata(L, &m);
            lua_pushcclosure(L, L_manifestIndex, 1);
            lua_setfield(L, -2, "__index");
            lua_setmetatable(L, -2);
            lua_pop(L, 1);
            const bool ok = luaL_loadbuffer(L, code.data(), code.size(), "@fxmanifest.lua") == LUA_OK && lua_pcall(L, 0, 0, 0) == LUA_OK;
            if (!ok)
                err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "error";
            lua_close(L);
            return ok;
        }

        // 'server/*.lua': the files of that folder that match (only '*' patterns, in the file name).
        bool Matches(const std::string& pat, const std::string& name)
        {
            size_t p = 0, n = 0, star = std::string::npos, mark = 0;
            while (n < name.size())
            {
                if (p < pat.size() && (pat[p] == '?' || std::tolower(static_cast<unsigned char>(pat[p])) == std::tolower(static_cast<unsigned char>(name[n]))))
                    ++p, ++n;
                else if (p < pat.size() && pat[p] == '*')
                    star = p++, mark = n;
                else if (star != std::string::npos)
                    p = star + 1, n = ++mark;
                else
                    return false;
            }
            while (p < pat.size() && pat[p] == '*')
                ++p;
            return p == pat.size();
        }

        std::vector<fs::path> Expand(const fs::path& dir, const std::string& entry)
        {
            std::vector<fs::path> out;
            if (entry.find('*') == std::string::npos && entry.find('?') == std::string::npos)
            {
                out.push_back(dir / fs::path(std::u8string(entry.begin(), entry.end())));
                return out;
            }
            const fs::path rel(std::u8string(entry.begin(), entry.end()));
            const fs::path folder = dir / rel.parent_path();
            const std::string pat = Utf8(rel.filename());
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(folder, ec))
                if (e.is_regular_file(ec) && Matches(pat, Utf8(e.path().filename())))
                    out.push_back(e.path());
            std::sort(out.begin(), out.end());
            return out;
        }

        void Close(Resource* r)
        {
            g_sleepers.erase(std::remove_if(g_sleepers.begin(), g_sleepers.end(), [&](const Sleeper& s) { return s.res == r; }), g_sleepers.end());
            for (auto it = g_cmds.begin(); it != g_cmds.end();)
                it = it->second.res == r ? g_cmds.erase(it) : std::next(it);
            if (r->L)
                lua_close(r->L);
            r->L = nullptr;
        }

        void StopNow(const std::string& name)
        {
            const auto it = g_res.find(name);
            if (it == g_res.end() || it->second->stopping)
                return;
            Dispatch("onResourceStop", { Value::Of(name) }, 0);
            Dispatch("onServerResourceStop", { Value::Of(name) }, 0);
            if (!it->second->clientFiles.empty() && g_host)
                g_host->ClientResource(name, false);
            it->second->stopping = true;
            Close(it->second.get());
            g_res.erase(name);
            Log("stopped resource " + name);
        }
    }

    // --- Public ------------------------------------------------------------------------------------------
    void Init(Host* host, const fs::path& resourcesDir)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        g_host = host;
        g_dir = resourcesDir;
    }

    void Shutdown()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> names;
        for (auto& [n, r] : g_res)
            names.push_back(n);
        for (auto it = names.rbegin(); it != names.rend(); ++it)
            StopNow(*it);
    }

    std::vector<std::string> Available()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(g_dir, ec))
            if (e.is_directory(ec) && HasManifest(e.path()))
                out.push_back(Utf8(e.path().filename()));
        std::sort(out.begin(), out.end());
        return out;
    }

    std::vector<std::string> Running()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> out;
        for (auto& [n, r] : g_res)
            out.push_back(n);
        return out;
    }

    bool Start(const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        if (g_res.count(name))
            return true;
        if (name.empty() || name.find_first_of("/\\:") != std::string::npos || name == "." || name == "..")
        {
            Log("cannot start resource \"" + name + "\": not a folder name");
            return false;
        }
        const fs::path dir = ResourceDir(name);
        Manifest m;
        std::string err;
        if (!HasManifest(dir))
        {
            Log("cannot start resource " + name + ": no folder resources\\" + name + " with an fxmanifest.lua");
            return false;
        }
        if (!ReadManifest(dir, m, err))
        {
            Log("cannot start resource " + name + ": fxmanifest.lua: " + err);
            return false;
        }
        for (const std::string& dep : m.lists["dependency"])
            if (dep != name && !Start(dep))
            {
                Log("cannot start resource " + name + ": its dependency " + dep + " did not start");
                return false;
            }
        auto r = std::make_unique<Resource>();
        r->name = name;
        r->dir = dir;
        r->serial = ++g_nextSerial;
        r->metadata = m.lists;
        r->L = luaL_newstate();
        lua_State* L = r->L;
        luaL_openlibs(L);
        lua_pushlightuserdata(L, r.get());
        lua_setfield(L, LUA_REGISTRYINDEX, "vimp.res");
        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
        Register(L);
        // require() finds modules in the resource's folder.
        lua_getglobal(L, "package");
        const std::string root = Utf8(dir);
        lua_pushstring(L, (root + "/?.lua;" + root + "/?/init.lua").c_str());
        lua_setfield(L, -2, "path");
        lua_pop(L, 1);
        Resource* res = r.get();
        g_res[name] = std::move(r);
        std::vector<std::string> files = m.lists["shared_script"];
        for (const std::string& f : m.lists["server_script"])
            files.push_back(f);
        int loaded = 0, failed = 0;
        for (const std::string& entry : files)
            for (const fs::path& p : Expand(dir, entry))
            {
                std::string code;
                if (!ReadFile(p, code))
                {
                    Log("[" + name + "] cannot read " + Utf8(p.lexically_relative(dir)));
                    ++failed;
                    continue;
                }
                const std::string chunk = "@" + name + "/" + Utf8(p.lexically_relative(dir).generic_u8string());
                if (luaL_loadbuffer(L, code.data(), code.size(), chunk.c_str()) != LUA_OK)
                {
                    Log("[" + name + "] SCRIPT ERROR: " + std::string(lua_tostring(L, -1)));
                    lua_pop(L, 1);
                    ++failed;
                    continue;
                }
                Run(res, L, {}, 0);   // the file's code runs as a thread (it may Wait)
                ++loaded;
            }
        // Its client scripts (shared ones first), sent to the players' games.
        std::vector<std::string> clientEntries = m.lists["shared_script"];
        for (const std::string& f : m.lists["client_script"])
            clientEntries.push_back(f);
        if (!m.lists["client_script"].empty())
            for (const std::string& entry : clientEntries)
                for (const fs::path& p : Expand(dir, entry))
                {
                    std::string code;
                    if (ReadFile(p, code))
                        res->clientFiles.emplace_back(Utf8(p.lexically_relative(dir).generic_u8string()), code);
                    else
                        Log("[" + name + "] cannot read client script " + Utf8(p.lexically_relative(dir)));
                }
        // Its "files" (files { ... }): hashed once here, downloaded by the players before they play.
        unsigned long long dataBytes = 0;
        for (const std::string& entry : m.lists["files"])
            for (const fs::path& p : Expand(dir, entry))
            {
                std::ifstream in(p, std::ios::binary);
                if (!in)
                {
                    Log("[" + name + "] cannot read file " + Utf8(p.lexically_relative(dir)));
                    continue;
                }
                DataFile d;
                d.resource = name;
                d.file = Utf8(p.lexically_relative(dir).generic_u8string());
                d.path = p;
                unsigned long long h = 1469598103934665603ull;
                std::vector<char> buf(1 << 20);
                while (in)
                {
                    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
                    const std::streamsize got = in.gcount();
                    for (std::streamsize i = 0; i < got; ++i)
                        h = (h ^ static_cast<unsigned char>(buf[static_cast<size_t>(i)])) * 1099511628211ull;
                    d.size += static_cast<unsigned long long>(got);
                }
                char hex[17];
                snprintf(hex, sizeof(hex), "%016llx", h);
                d.hash = hex;
                if (d.file.find('\t') != std::string::npos || d.file.find("..") != std::string::npos)
                    continue;
                dataBytes += d.size;
                res->dataFiles[d.file] = std::move(d);
            }
        if (!res->dataFiles.empty())
            Log("[" + name + "] " + std::to_string(res->dataFiles.size()) + " files for the players to download (" +
                std::to_string(dataBytes / 1048576) + " MB)");
        Log("started resource " + name + " (" + std::to_string(loaded) + " script" + (loaded == 1 ? "" : "s") +
            (failed ? ", " + std::to_string(failed) + " not loaded" : "") +
            (res->clientFiles.empty() ? "" : ", " + std::to_string(res->clientFiles.size()) + " for the game") + ")");
        if (!res->clientFiles.empty())
            g_host->ClientResource(name, true);
        Dispatch("onResourceStart", { Value::Of(name) }, 0);
        Dispatch("onServerResourceStart", { Value::Of(name) }, 0);
        return true;
    }

    bool Stop(const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        if (!g_res.count(name))
            return false;
        StopNow(name);
        return true;
    }

    bool Restart(const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        Stop(name);
        return Start(name);
    }

    std::vector<ClientFile> ClientFiles(const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<ClientFile> out;
        for (auto& [n, r] : g_res)
            if ((name.empty() || n == name) && !r->stopping)
                for (const auto& [file, code] : r->clientFiles)
                    out.push_back({ n, file, code });
        return out;
    }

    std::vector<DataFile> DataFiles()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<DataFile> out;
        for (auto& [n, r] : g_res)
            if (!r->stopping)
                for (const auto& [file, d] : r->dataFiles)
                    out.push_back(d);
        return out;
    }

    bool FindDataFile(const std::string& resource, const std::string& file, DataFile& out)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        const auto r = g_res.find(resource);
        if (r == g_res.end() || r->second->stopping)
            return false;
        const auto f = r->second->dataFiles.find(file);
        if (f == r->second->dataFiles.end())
            return false;
        out = f->second;
        return true;
    }

    bool NetEvent(int source, const std::string& name, const std::string& argsJson)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        const bool state = name == "__state";
        if (!state && !g_netEvents.count(name))
            return false;
        JsonReader r{ argsJson };
        Value v;
        std::vector<Value> args;
        if (r.Read(v) && v.kind == Value::Tab)
        {
            long long last = 0;   // nulls are left out of the table: the highest index tells how many
            for (const auto& kv : v.tab)
                if (kv.first.kind == Value::Int && kv.first.i > last && kv.first.i <= 64)
                    last = kv.first.i;
            args.resize(static_cast<size_t>(last));
            for (const auto& kv : v.tab)
                if (kv.first.kind == Value::Int && kv.first.i >= 1 && kv.first.i <= last)
                    args[static_cast<size_t>(kv.first.i - 1)] = kv.second;
        }
        if (state)   // [key, value]: one of this player's own values
        {
            if (!args.empty() && args[0].kind == Value::Str)
                SetState("player:" + std::to_string(source), args[0].s, args.size() > 1 ? args[1] : Value{}, false);
            return true;
        }
        Dispatch(name, args, source);
        return true;
    }

    std::vector<std::string> StateLines()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> out;
        for (const auto& [bag, keys] : g_state)
            for (const auto& [key, v] : keys)
                out.push_back("CEVENT\t__state\t" + StateJson(bag, key, v.json));
        return out;
    }

    bool PlayerConnecting(int id, const std::string& name, std::string& kick)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        int token = ++g_nextKick;
        g_kicks[token] = "";
        const bool ok = Dispatch("playerConnecting", { Value::Of(name) }, id, PushConnecting, &token);
        kick = g_kicks[token];
        g_kicks.erase(token);
        if (!ok && kick.empty())
            kick = "Refused by the server.";
        return ok && kick.empty();
    }

    void PlayerJoining(int id)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        Dispatch("playerJoining", { Value::Of(std::to_string(id)) }, id);
    }

    void PlayerDropped(int id, const std::string& reason)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        Dispatch("playerDropped", { Value::Of(reason) }, id);
        g_state.erase("player:" + std::to_string(id));
    }

    bool ChatMessage(int id, const std::string& name, const std::string& text)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        return Dispatch("chatMessage", { Value::Of(static_cast<long long>(id)), Value::Of(name), Value::Of(text) }, id);
    }

    int PlayerHit(int attacker, int victim, unsigned weapon, int damage)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        char spec[16];
        snprintf(spec, sizeof spec, "%08X", weapon);
        g_hitDamage.push_back(damage);
        const bool ok = Dispatch("VIMP:playerHit", { Value::Of(static_cast<long long>(victim)), Value::Of(std::string(spec)),
                                                     Value::Of(static_cast<long long>(damage)) }, attacker);
        const long long out = g_hitDamage.back();
        g_hitDamage.pop_back();
        return ok ? static_cast<int>(out) : 0;
    }

    bool Command(int source, const std::string& line)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::istringstream in(line);
        std::string name;
        in >> name;
        const auto it = g_cmds.find(Lower(name));
        if (name.empty() || it == g_cmds.end())
            return false;
        if (it->second.restricted && source != 0)
        {
            const std::string denied = "Access denied for command " + name + ".";
            g_host->Chat(source, "*", denied);
            std::string json;
            ToJson(json, Value::Of(denied));
            g_host->ClientEvent(source, "chat:addMessage", "[{\"args\":[" + json + "]}]");   // the in-game chat
            return true;
        }
        Value args;
        args.kind = Value::Tab;
        long long n = 0;
        for (std::string a; in >> a;)
            args.tab.emplace_back(Value::Of(++n), Value::Of(a));
        Resource* r = it->second.res;
        lua_rawgeti(r->L, LUA_REGISTRYINDEX, it->second.ref);
        Run(r, r->L, { Value::Of(static_cast<long long>(source)), args, Value::Of(line) }, source);
        return true;
    }

    std::vector<std::string> Commands()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> out;
        for (auto& [n, c] : g_cmds)
            out.push_back(c.restricted ? n + " (console)" : n);
        return out;
    }

    void Tick()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> stops;
        stops.swap(g_toStop);
        for (const std::string& n : stops)
            StopNow(n);
        HttpAnswers();
        WatchPlayers();
        const long long now = Now();
        std::vector<Sleeper> due;
        for (auto it = g_sleepers.begin(); it != g_sleepers.end();)
            if (it->wake <= now)
            {
                due.push_back(*it);
                it = g_sleepers.erase(it);
            }
            else
                ++it;
        std::sort(due.begin(), due.end(), [](const Sleeper& a, const Sleeper& b) { return a.wake < b.wake; });
        for (const Sleeper& s : due)
        {
            // Its resource may have stopped meanwhile (an earlier one in this list stopped it).
            const bool alive = std::any_of(g_res.begin(), g_res.end(), [&](auto& kv) { return kv.second.get() == s.res && !kv.second->stopping; });
            if (!alive)
                continue;
            lua_State* L = s.res->L;
            lua_rawgeti(L, LUA_REGISTRYINDEX, s.threadRef);
            luaL_unref(L, LUA_REGISTRYINDEX, s.threadRef);
            lua_State* co = lua_tothread(L, -1);
            Resume(s.res, co, 0, s.source);
        }
    }
}
