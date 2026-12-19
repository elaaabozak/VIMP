/* VIEngine: the Lua 5.4 of server/lua, run inside the engine for the resources a
 * server sends. One state per resource, with a memory limit and a deadline for each
 * entry. Lua's errors are longjmps: they stay in this file, and no Rust frame is ever
 * between a raise and its protected call. */
#include <stdlib.h>
#include <string.h>
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

/* Answers `op` for a script: the length written to `out`, or -1 for nil. */
typedef int (*vi_host)(void *ctx, const char *op, const char *arg, size_t len, char *out, size_t cap);
typedef int (*vi_expired)(void *ctx);

typedef struct {
    lua_State *L;
    void *ctx;
    vi_host host;
    vi_expired expired;
    size_t used, limit;
    char *out;
} vi_lua;

#define OUT_CAP (256 * 1024)

/* All the states of one thread together: a server may send many resources. */
#define ALL_LIMIT ((size_t)1 << 30)
#if defined(_MSC_VER)
static __declspec(thread) size_t all_used;
#else
static __thread size_t all_used;
#endif

static void *alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
    vi_lua *v = (vi_lua *)ud;
    void *p;
    if (!ptr) osize = 0; /* then it is a type tag */
    if (nsize == 0) {
        free(ptr);
        v->used -= osize;
        all_used -= osize;
        return NULL;
    }
    if (nsize > osize && (v->used + (nsize - osize) > v->limit || all_used + (nsize - osize) > ALL_LIMIT)) return NULL;
    p = realloc(ptr, nsize);
    if (p) {
        v->used = v->used - osize + nsize;
        all_used = all_used - osize + nsize;
    }
    return p;
}

static vi_lua *self(lua_State *L) {
    void *ud;
    lua_getallocf(L, &ud);
    return (vi_lua *)ud;
}

/* Raises once the entry's time is over. Nothing a script does may hold that error back. */
static void check_time(lua_State *L) {
    vi_lua *v = self(L);
    if (v->expired(v->ctx)) luaL_error(L, "script stopped: it ran too long without Wait");
}

static void hook(lua_State *L, lua_Debug *ar) {
    (void)ar;
    check_time(L);
}

/* pcall and xpcall, as Lua's own (a script may Wait inside): they let the time's end through. */
static int after_call(lua_State *L, int status, lua_KContext extra) {
    check_time(L);
    if (status != LUA_OK && status != LUA_YIELD) {
        lua_pushboolean(L, 0);
        lua_pushvalue(L, -2);
        return 2;
    }
    return lua_gettop(L) - (int)extra;
}

static int l_pcall(lua_State *L) {
    luaL_checkany(L, 1);
    lua_pushboolean(L, 1);
    lua_insert(L, 1);
    return after_call(L, lua_pcallk(L, lua_gettop(L) - 2, LUA_MULTRET, 0, 0, after_call), 0);
}

static int l_xpcall(lua_State *L) {
    int n = lua_gettop(L);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushboolean(L, 1);
    lua_pushvalue(L, 1);
    lua_rotate(L, 3, 2);
    return after_call(L, lua_pcallk(L, n - 2, LUA_MULTRET, 2, 2, after_call), 2);
}

/* coroutine.resume: an error comes back as a value there too. */
static int l_resume(lua_State *L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    check_time(L);
    return lua_gettop(L);
}

/* setmetatable without finalizers: those run where no deadline reaches them. */
static int l_setmetatable(lua_State *L) {
    if (lua_type(L, 2) == LUA_TTABLE) {
        lua_pushliteral(L, "__gc");
        if (lua_rawget(L, 2) != LUA_TNIL) return luaL_error(L, "__gc is not available");
        lua_pop(L, 1);
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

static int l_host(lua_State *L) {
    vi_lua *v = self(L);
    size_t len = 0;
    const char *op = luaL_checkstring(L, 1);
    const char *arg = luaL_optlstring(L, 2, "", &len);
    int n = v->host(v->ctx, op, arg, len, v->out, OUT_CAP);
    if (n < 0) lua_pushnil(L);
    else lua_pushlstring(L, v->out, (size_t)n);
    return 1;
}

/* load(text): source text only. Bytecode can crash the interpreter. */
static int l_load(lua_State *L) {
    size_t len;
    const char *s = luaL_checklstring(L, 1, &len);
    const char *name = luaL_optstring(L, 2, "=(load)");
    int env = !lua_isnoneornil(L, 4) ? 4 : 0;
    if (luaL_loadbufferx(L, s, len, name, "t") != LUA_OK) {
        lua_pushnil(L);
        lua_insert(L, -2);
        return 2;
    }
    if (env) {
        lua_pushvalue(L, env);
        if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
    }
    return 1;
}

static int setup(lua_State *L) {
    static const luaL_Reg libs[] = {
        { LUA_GNAME, luaopen_base },       { LUA_COLIBNAME, luaopen_coroutine }, { LUA_TABLIBNAME, luaopen_table },
        { LUA_STRLIBNAME, luaopen_string }, { LUA_MATHLIBNAME, luaopen_math },    { LUA_UTF8LIBNAME, luaopen_utf8 },
        { NULL, NULL },
    };
    static const char *const gone[] = { "dofile", "loadfile", "collectgarbage", NULL };
    const luaL_Reg *l;
    const char *const *g;
    for (l = libs; l->func; l++) {
        luaL_requiref(L, l->name, l->func, 1);
        lua_pop(L, 1);
    }
    for (g = gone; *g; g++) {
        lua_pushnil(L);
        lua_setglobal(L, *g);
    }
    lua_getglobal(L, "string");
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
    lua_pop(L, 1);
    lua_pushcfunction(L, l_pcall);
    lua_setglobal(L, "pcall");
    lua_pushcfunction(L, l_xpcall);
    lua_setglobal(L, "xpcall");
    lua_getglobal(L, "setmetatable");
    lua_pushcclosure(L, l_setmetatable, 1);
    lua_setglobal(L, "setmetatable");
    lua_getglobal(L, "coroutine");
    lua_getfield(L, -1, "resume");
    lua_pushcclosure(L, l_resume, 1);
    lua_setfield(L, -2, "resume");
    lua_pop(L, 1);
    lua_pushcfunction(L, l_load);
    lua_setglobal(L, "load");
    lua_pushcfunction(L, l_host);
    lua_setglobal(L, "__host");
    return 0;
}

static int message(lua_State *L) {
    const char *m = lua_tostring(L, 1);
    luaL_traceback(L, L, m ? m : "error without a message", 1);
    return 1;
}

typedef struct {
    const char *name, *text, *arg;
    size_t text_len, arg_len;
} entry;

/* Loads and runs a file, or calls the global `name` with one string. */
static int enter(lua_State *L) {
    const entry *e = (const entry *)lua_touserdata(L, 1);
    if (e->text) {
        if (luaL_loadbufferx(L, e->text, e->text_len, e->name, "t") != LUA_OK) return lua_error(L);
        lua_call(L, 0, 0);
        return 0;
    }
    lua_getglobal(L, e->name);
    lua_pushlstring(L, e->arg, e->arg_len);
    lua_call(L, 1, 0);
    return 0;
}

static int run(vi_lua *v, const entry *e, char *err, size_t cap) {
    lua_State *L = v->L;
    int r;
    lua_settop(L, 0);
    lua_pushcfunction(L, message);
    lua_pushcfunction(L, enter);
    lua_pushlightuserdata(L, (void *)e);
    r = lua_pcall(L, 1, 0, 1);
    if (r != LUA_OK && cap) {
        const char *m = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "out of memory";
        strncpy(err, m, cap - 1);
        err[cap - 1] = 0;
    }
    lua_settop(L, 0);
    return r == LUA_OK;
}

void vi_lua_close(vi_lua *v) {
    if (!v) return;
    if (v->L) lua_close(v->L);
    free(v->out);
    free(v);
}

vi_lua *vi_lua_new(void *ctx, vi_host host, vi_expired expired, size_t limit) {
    vi_lua *v = (vi_lua *)calloc(1, sizeof *v);
    if (!v) return NULL;
    v->ctx = ctx;
    v->host = host;
    v->expired = expired;
    v->limit = limit;
    v->out = (char *)malloc(OUT_CAP);
    v->L = v->out ? lua_newstate(alloc, v) : NULL;
    if (v->L) {
        lua_pushcfunction(v->L, setup);
        if (lua_pcall(v->L, 0, 0, 0) == LUA_OK) {
            /* Coroutines made later take the hook over from the state that makes them. */
            lua_sethook(v->L, hook, LUA_MASKCOUNT, 10000);
            return v;
        }
    }
    vi_lua_close(v);
    return NULL;
}

int vi_lua_run(vi_lua *v, const char *name, const char *text, size_t len, char *err, size_t cap) {
    entry e = { name, text, NULL, len, 0 };
    return run(v, &e, err, cap);
}

int vi_lua_call(vi_lua *v, const char *function, const char *arg, size_t len, char *err, size_t cap) {
    entry e = { function, NULL, arg, 0, len };
    return run(v, &e, err, cap);
}
