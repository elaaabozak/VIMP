R"LUA(
-- The functions client and server scripts have in common. The server includes this file, the
-- engine reads it too: one text for both. Run once in each resource's state, after its own
-- functions; __side holds what differs.
local side = __side
__side = nil
local floor, sqrt = math.floor, math.sqrt

-- vectors ----------------------------------------------------------------------------------
local V = {}
local function is(v) return getmetatable(v) == V end
local AXES = { 'x', 'y', 'z', 'w' }
local function make(...)
    local v = {}
    for i = 1, select('#', ...) do v[AXES[i]] = (tonumber((select(i, ...))) or 0) + 0.0 end
    return setmetatable(v, V)
end
local function from(n, ...)
    local a = ...
    if type(a) == 'table' then
        local t = {}
        for i = 1, n do t[i] = a[AXES[i]] or a[i] or 0 end
        return make(table.unpack(t, 1, n))
    end
    local t = { ... }
    for i = 1, n do t[i] = t[i] or 0 end
    return make(table.unpack(t, 1, n))
end
function vector2(...) return from(2, ...) end
function vector3(...) return from(3, ...) end
function vector4(...) return from(4, ...) end
vec2, vec3, vec4 = vector2, vector3, vector4
local function each(f)
    return function(a, b)
        local out = {}
        for _, k in ipairs(AXES) do
            local x = type(a) == 'number' and (b[k] and a) or type(a) == 'table' and a[k]
            local y = type(b) == 'number' and b or type(b) == 'table' and b[k]
            if x and y then out[k] = f(x, y) end
        end
        return setmetatable(out, V)
    end
end
V.__add = each(function(a, b) return a + b end)
V.__sub = each(function(a, b) return a - b end)
V.__mul = each(function(a, b) return a * b end)
V.__div = each(function(a, b) return a / b end)
V.__unm = function(a) return a * -1 end
V.__len = function(a)
    local s = 0.0
    for _, k in ipairs(AXES) do s = s + (rawget(a, k) or 0) ^ 2 end
    return sqrt(s)
end
V.__eq = function(a, b) return a.x == b.x and a.y == b.y and a.z == b.z and a.w == b.w end
V.__tostring = function(a)
    local out = {}
    for _, k in ipairs(AXES) do if rawget(a, k) then out[#out + 1] = ('%.6g'):format(a[k]) end end
    return 'vector' .. #out .. '(' .. table.concat(out, ', ') .. ')'
end
local METHODS = {
    unpack = function(a) return a.x, a.y, a.z, rawget(a, 'w') end,
    dot = function(a, b) return a.x * b.x + a.y * b.y + (a.z or 0) * (b.z or 0) end,
    length = function(a) return #a end,
    normalize = function(a) local l = #a return l > 0 and a / l or a end,
}
V.__index = function(v, k)
    if k == 'xy' then return make(v.x, v.y) end
    if k == 'xyz' then return make(v.x, v.y, v.z) end
    if k == 'h' then return rawget(v, 'w') end
    return METHODS[k]
end
function norm(v) return v:normalize() end
function dot(a, b) return a:dot(b) end
function cross(a, b) return make(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x) end
function GetDistanceBetweenCoords(x1, y1, z1, x2, y2, z2, useZ)
    if type(x1) == 'table' then
        local a, b = vector3(x1), vector3(y1)
        return z1 == false and #(a.xy - b.xy) or #(a - b)
    end
    local dz = useZ and z1 - z2 or 0
    return sqrt((x1 - x2) ^ 2 + (y1 - y2) ^ 2 + dz * dz)
end
Vdist = function(a, b, c, d, e, f) return GetDistanceBetweenCoords(a, b, c, d, e, f, true) end
-- Degrees, 0 to the north, counted to the left: what the functions with a heading expect is radians.
function GetHeadingFromVector_2d(dx, dy) return math.deg(math.atan(-dx, dy)) % 360 end

-- small tools ------------------------------------------------------------------------------
function GetHashKey(name)
    if type(name) == 'number' then return floor(name) & 0xFFFFFFFF end
    local h = 0
    for i = 1, #name do
        h = (h + name:sub(i, i):lower():byte()) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h = h ~ (h >> 6)
    end
    h = (h + (h << 3)) & 0xFFFFFFFF
    h = h ~ (h >> 11)
    return (h + (h << 15)) & 0xFFFFFFFF
end
joaat = GetHashKey
function GetRandomIntInRange(from, to) return to > from and math.random(floor(from), floor(to) - 1) or floor(from) end
function GetRandomFloatInRange(from, to) return from + math.random() * (to - from) end
function table.clone(t)
    local out = {}
    for k, v in pairs(t) do out[k] = v end
    return setmetatable(out, getmetatable(t))
end
function table.contains(t, wanted)
    for k, v in pairs(t) do if v == wanted then return true, k end end
    return false
end
function table.count(t)
    local n = 0
    for _ in pairs(t) do n = n + 1 end
    return n
end
function math.clamp(v, low, high) return math.max(low, math.min(high, v)) end
function math.round(v, digits)
    local m = 10 ^ (digits or 0)
    local r = floor(v * m + 0.5) / m
    return digits and digits > 0 and r or floor(r)
end
function string.split(s, by)
    local out = {}
    by = by or ' '
    local at = 1
    while true do
        local a, b = s:find(by, at, true)
        out[#out + 1] = s:sub(at, (a or 0) - 1)
        if not a then return out end
        at = b + 1
    end
end
function string.trim(s) return (s:match('^%s*(.-)%s*$')) end

-- timers -----------------------------------------------------------------------------------
local timers, timer = {}, 0
function SetTimeout(ms, f)
    timer = timer + 1
    local id = timer
    timers[id] = true
    CreateThread(function()
        Wait(ms)
        if timers[id] then timers[id] = nil f() end
    end)
    return id
end
function ClearTimeout(id) timers[id or 0] = nil end
function SetInterval(f, ms)
    timer = timer + 1
    local id = timer
    timers[id] = true
    CreateThread(function()
        while timers[id] do
            Wait(math.max(0, ms or 0))
            if timers[id] then f() end
        end
    end)
    return id
end
ClearInterval = ClearTimeout
Citizen.SetTimeout, Citizen.CreateThreadNow, CreateThreadNow = SetTimeout, CreateThread, CreateThread

-- promises ---------------------------------------------------------------------------------
promise = {}
local P = { __index = {} }
function promise.new() return setmetatable({ state = 0, waiting = {} }, P) end
local function settle(p, state, value)
    if p.state ~= 0 then return end
    p.state, p.value = state, value
    for _, f in ipairs(p.waiting) do f(value, state) end
    p.waiting = {}
end
function P.__index:resolve(value) settle(self, 1, value) end
function P.__index:reject(value) settle(self, 2, value) end
function P.__index:next(done, failed)
    local out = promise.new()
    local function run(value, state)
        local f = state == 1 and done or state == 2 and failed
        if not f then return settle(out, state, value) end
        local ok, result = pcall(f, value)
        settle(out, ok and 1 or 2, result)
    end
    if self.state ~= 0 then run(self.value, self.state) else self.waiting[#self.waiting + 1] = run end
    return out
end
-- The value once it is there; inside a thread only. A refusal is an error.
function Citizen.Await(p, timeout)
    local started = GetGameTimer()
    while p.state == 0 do
        if timeout and GetGameTimer() - started > timeout then error('Await: no answer in ' .. timeout .. ' ms', 2) end
        Wait(0)
    end
    if p.state == 2 then error(p.value, 2) end
    return p.value
end
Await = Citizen.Await

-- exports: functions other resources call -----------------------------------------------------
local shared = {}
function __export(name, ...)
    local f = shared[name]
    if not f then error('no export ' .. tostring(name) .. ' in ' .. GetCurrentResourceName(), 0) end
    return f(...)
end
exports = setmetatable({}, {
    __call = function(_, name, f) shared[name] = f end,
    __index = function(_, resource)
        return setmetatable({}, { __index = function(_, name)
            return function(_, ...)
                if resource == GetCurrentResourceName() then return __export(name, ...) end
                return side.call(resource, name, ...)
            end
        end })
    end,
})

-- state bags: values the server and the games share ---------------------------------------------
local B = {}
B.__index = function(bag, key)
    if key == 'set' then return function(_, k, value, replicated) side.set(bag, k, value, replicated ~= false) end end
    return side.get(rawget(bag, 1), key)
end
B.__newindex = function(bag, key, value) side.set(bag, key, value, true) end
local function bag(name) return setmetatable({ name }, B) end
function __bag(b) return rawget(b, 1) end
GlobalState = bag('global')
function Player(id) return { state = bag('player:' .. floor(tonumber(id) or 0)) } end
function Entity(entity) return { state = bag(side.entity(entity)) } end
local watching, watch = {}, 0
-- f(bag name, key, value, 0, true); '' or nil: every key, every bag.
function AddStateBagChangeHandler(key, only, f)
    watch = watch + 1
    watching[watch] = { key = key ~= '' and key or nil, bag = only ~= '' and only or nil, f = f }
    return watch
end
function RemoveStateBagChangeHandler(id) watching[id] = nil end
side.listen(function(name, key, value)
    for _, w in pairs(watching) do
        if (not w.key or w.key == key) and (not w.bag or w.bag == name) then w.f(name, key, value, 0, true) end
    end
end)

-- questions with an answer, between a game and the server ------------------------------------------
local asked, ticket, TIMEOUT = {}, 0, 15000
-- Each event carries the answer's way back: the asking resource and a number. Only `who` may answer,
-- the player asked; nil for the server.
function __ask(send, name, done, who, ...)
    ticket = ticket + 1
    local mine = ticket
    asked[mine] = { done = done, who = who }
    send('__ask:' .. name, GetCurrentResourceName(), mine, ...)
    SetTimeout(TIMEOUT, function() asked[mine] = nil end)
end
RegisterNetEvent('__answer:' .. GetCurrentResourceName(), function(mine, ...)
    local question = asked[mine]
    if not question or (question.who and question.who ~= source) then return end
    asked[mine] = nil
    question.done(...)
end)
function __answer(name, f, send)
    RegisterNetEvent('__ask:' .. name, function(resource, mine, ...)
        local who = source
        if type(resource) == 'string' then send(who, '__answer:' .. resource, mine, f(who, ...)) end
    end)
end
)LUA"
