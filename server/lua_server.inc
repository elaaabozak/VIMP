R"LUA(
-- The server's functions written in Lua, over the few C++ ones named "__...". Run once in each
-- resource's state, before lua_shared.inc; __after() runs last.
local info, setBucket, vehicles, makeVehicle, dropVehicle = __player, __setBucket, __vehicles, __createVehicle, __deleteVehicle
local modelKey, clock, weather, http, stateGet, stateSet, call = __modelKey, __clock, __weather, __http, __stateGet, __stateSet, __call
__player, __setBucket, __vehicles, __createVehicle, __deleteVehicle = nil, nil, nil, nil, nil
__modelKey, __clock, __weather, __http, __stateGet, __stateSet, __call = nil, nil, nil, nil, nil, nil, nil
local floor = math.floor
Citizen.SetTimeout = SetTimeout

-- An entity is a number: a player's character from 65536, a vehicle of the world from 131072.
local PED, CAR = 0x10000, 0x20000
local function id(player) return floor(tonumber(player) or 0) end
local function playerOf(e) e = tonumber(e) return e and e > PED and e < CAR and floor(e - PED) end
local function carOf(e)
    e = tonumber(e)
    if not e or e <= CAR then return nil end
    for _, v in ipairs(vehicles()) do if v.key == e - CAR then return v end end
end
local function state(e)
    local player = playerOf(e)
    if player then return info(player) end
    return carOf(e)
end

-- players ---------------------------------------------------------------------------------------
function GetPlayerPed(player) return info(id(player)) and PED + id(player) or 0 end
function GetPlayerState(player) return info(id(player)) end
function IsPlayerInGame(player) return info(id(player)) ~= nil end
function DoesPlayerExist(player) return GetPlayerName(player) ~= nil and GetPlayerName(player) ~= '' end
function GetPlayerCoords(player) return GetEntityCoords(PED + id(player)) end
function GetPlayerHealth(player) return GetEntityHealth(PED + id(player)) end
function IsPlayerDead(player) return IsEntityDead(PED + id(player)) end
function GetPlayerRoutingBucket(player) return (info(id(player)) or {}).bucket or 0 end
function SetPlayerRoutingBucket(player, bucket) setBucket(id(player), floor(bucket)) end
GetEntityRoutingBucket = function(e) return (state(e) or {}).bucket or 0 end
function GetAllPeds()
    local out = {}
    for _, p in ipairs(GetPlayers()) do if info(id(p)) then out[#out + 1] = PED + id(p) end end
    return out
end
function GetPlayersInRadius(at, radius, bucket)
    local out = {}
    at = vector3(at)
    for _, p in ipairs(GetPlayers()) do
        local s = info(id(p))
        if s and (not bucket or s.bucket == bucket) and #(vector3(s.x, s.y, s.z) - at) <= radius then out[#out + 1] = id(p) end
    end
    return out
end
function GetClosestPlayer(to)                 -- to a player, or to a place: id, metres; nil when alone
    local own, at = type(to) ~= 'table' and id(to), nil
    if own then at = GetPlayerCoords(own) else at = vector3(to) end
    local best, far
    for _, p in ipairs(at and GetPlayers() or {}) do
        local c = id(p) ~= own and GetPlayerCoords(p)
        local d = c and #(c - at)
        if d and (not far or d < far) then best, far = id(p), d end
    end
    return best, far
end

-- entities --------------------------------------------------------------------------------------
function DoesEntityExist(e) return state(e) ~= nil end
function GetEntityCoords(e) local s = state(e) return s and vector3(s.x, s.y, s.z) end
function GetEntityHeading(e) local s = state(e) return s and s.heading end
function GetEntityVelocity(e) local s = state(e) return s and vector3(s.vx or 0, s.vy or 0, s.vz or 0) end
function GetEntityRotation(e) local s = state(e) return s and vector3(s.rx or 0, s.ry or 0, s.rz or 0) end
function GetEntitySpeed(e)
    local player = playerOf(e) or (carOf(e) or {}).driver
    local s = player and info(player)
    return s and s.speed or 0.0
end
function GetEntityHealth(e) local s = playerOf(e) and state(e) return s and floor(s.health or 0) end
function IsEntityDead(e) local h = GetEntityHealth(e) return h ~= nil and h <= 0 end
function GetEntityType(e) return playerOf(e) and state(e) and 1 or carOf(e) and 2 or 0 end
function GetEntityModel(e)
    if playerOf(e) then
        local s = state(e)
        return s and s.character and tonumber('0x' .. s.character) or 0
    end
    return (carOf(e) or {}).model or 0
end
function NetworkGetNetworkIdFromEntity(e) return e end
function NetworkGetEntityFromNetworkId(n) return n end
function NetworkGetEntityOwner(e)
    local v = not playerOf(e) and carOf(e)
    return playerOf(e) or v and (v.driver ~= 0 and v.driver or v.owner) or -1
end
NetworkGetFirstEntityOwner = function(e) return playerOf(e) or (carOf(e) or {}).owner or -1 end

-- what a character does
local FLAGS = { Seated = 1, Jumping = 2, Climbing = 16, Aiming = 32, Ducking = 64, Ragdoll = 128 }
local function flag(name)
    return function(e)
        local s = playerOf(e) and state(e)
        return s ~= nil and s ~= false and (floor(s.flags or 0) & FLAGS[name]) ~= 0
    end
end
IsPedInAnyVehicle, IsPedJumping, IsPedClimbing = flag('Seated'), flag('Jumping'), flag('Climbing')
IsPedAiming, IsPedDucking, IsPedRagdoll = flag('Aiming'), flag('Ducking'), flag('Ragdoll')
IsPedSittingInAnyVehicle = IsPedInAnyVehicle
function GetSelectedPedWeapon(e) local s = playerOf(e) and state(e) return s and floor(s.weapon or 0) or 0 end
function IsPedArmed(e) return GetSelectedPedWeapon(e) ~= 0 end
function GetPlayerCameraRotation(player)      -- pitch, 0, yaw in radians
    local s = info(id(player))
    return s and vector3(s.pitch or 0, 0, s.yaw or 0)
end
function GetPedOutfit(e) local s = playerOf(e) and state(e) return s and s.outfit end

-- vehicles ---------------------------------------------------------------------------------------
function GetAllVehicles()
    local out = {}
    for i, v in ipairs(vehicles()) do out[i] = CAR + v.key end
    return out
end
function GetGamePool(name) return name == 'CPed' and GetAllPeds() or name == 'CVehicle' and GetAllVehicles() or {} end
function GetVehiclePedIsIn(e)
    local player = playerOf(e)
    local s = player and info(player)
    if not s or floor(s.flags or 0) & 1 == 0 then return 0 end
    local driver = (s.owner or 0) ~= 0 and floor(s.owner) or player
    for _, v in ipairs(vehicles()) do if v.driver == driver then return CAR + v.key end end
    return 0
end
function GetPedInVehicleSeat(car, seat)
    local v = carOf(car)
    if not v or v.driver == 0 then return 0 end
    if (seat or -1) == -1 then return PED + v.driver end
    local n = -1
    for _, p in ipairs(GetPlayers()) do
        local s = info(id(p))
        if s and floor(s.owner or 0) == v.driver and floor(s.flags or 0) & 1 == 1 then
            n = n + 1
            if n == seat then return PED + id(p) end
        end
    end
    return 0
end
function IsVehicleSeatFree(car, seat) return GetPedInVehicleSeat(car, seat) == 0 end
function GetVehicleDriver(car) return (carOf(car) or {}).driver or 0 end
function GetClosestVehicle(at, radius, model)
    at = vector3(at)
    local best, far = 0, nil
    for _, v in ipairs(vehicles()) do
        local d = #(vector3(v.x, v.y, v.z) - at)
        if d <= (radius or 10) and (not far or d < far) and (not model or v.model == model) then best, far = CAR + v.key, d end
    end
    return best, far
end
-- A vehicle's model from its name ('sultan', or a list's 'sultan_base_spec') or its key.
function GetVehicleModel(name)
    if type(name) == 'number' then return floor(name) end
    return modelKey((name:gsub('_.*$', '')))
end
-- Parked at that place for everyone, and for those who join later. 64 at most: the oldest goes first.
function CreateVehicle(model, x, y, z, heading)
    if type(x) == 'table' then heading = y or x.w x, y, z = x.x, x.y, x.z end
    local key = makeVehicle(GetVehicleModel(model), x, y, z, heading or 0)
    return key ~= 0 and CAR + key or 0
end
CreateVehicleServerSetter = function(model, _, ...) return CreateVehicle(model, ...) end
-- One being driven stays.
function DeleteVehicle(car) return tonumber(car) ~= nil and car > CAR and dropVehicle(floor(car - CAR)) end
DeleteEntity = DeleteVehicle

-- what the server asks of a player's game ---------------------------------------------------------
local function word(v) return type(v) == 'number' and (math.type(v) == 'integer' and ('%d'):format(v) or ('%.9g'):format(v)) or v == true and '1' or v == false and '0' or (tostring(v):gsub('[|%c"\\]', '')) end
local function place(x, y, z)
    if type(x) == 'table' then x, y, z = x.x, x.y, x.z end
    return ('%.9g %.9g %.9g'):format(x, y, z)
end
local function order(player, op, ...)
    player = id(player)
    if not info(player) then return false end
    local args = { ... }
    for i, v in ipairs(args) do args[i] = word(v) end
    TriggerClientEvent('__game', player, op, table.concat(args, '|'))
    return true
end
local function own(player) return id(player) + 1 end   -- their character, as their own game names it
local function ofPed(f) return function(e, ...) local p = playerOf(e) return p and f(p, ...) or false end end
function SetPlayerCoords(player, x, y, z, heading)
    if type(x) == 'table' then heading = y or x.w x, y, z = x.x, x.y, x.z end
    local ok = order(player, 'place', own(player), place(x, y, z))
    if ok and type(heading) == 'number' then SetPlayerHeading(player, heading) end
    return ok
end
TeleportPlayer = SetPlayerCoords
function SetPlayerHeading(player, heading) return order(player, 'turn', own(player), heading) end
function SetPlayerHealth(player, health) return order(player, 'sethealth', own(player), floor(health)) end
function KillPlayer(player) return SetPlayerHealth(player, 0) end
function RevivePlayer(player, at, heading)
    local ok = order(player, 'revive')
    if ok and at then SetPlayerCoords(player, at, heading) end
    return ok
end
function SetPlayerInvincible(player, on) return order(player, 'SetEntityInvincible', own(player), not not on) end
function SetPlayerVisible(player, on) return order(player, 'SetEntityVisible', own(player), not not on) end
function FreezePlayer(player, on) return order(player, 'FreezeEntityPosition', own(player), not not on) end
function SetPlayerControl(player, on) return order(player, 'block', '*', not on) end
function SetPlayerControlBlocked(player, name, on) return order(player, 'block', name, on ~= false) end
function SetPlayerRespawnPoint(player, at, heading)
    if not at then return order(player, 'respawn') end
    return order(player, 'respawn', place(at), heading or at.w or 0)
end
function GivePlayerWeapon(player, weapon, equip) return order(player, 'give', weapon, equip ~= false) end
function SetPlayerWeapon(player, weapon) return order(player, 'SetCurrentPedWeapon', own(player), weapon) end
function SetPlayerCharacter(player, model) return order(player, 'character', model or '') end   -- nothing: the server's
function SetPlayerOutfit(player, outfit) return order(player, 'wear', outfit) end
function SetPlayerVelocity(player, v) return order(player, 'SetEntityVelocity', own(player), place(v)) end
function ClearPlayerTasks(player) return order(player, 'ClearPedTasksImmediately', own(player)) end
function SetPlayerMaxWantedLevel(player, level) return order(player, 'SetMaxWantedLevel', floor(level)) end
-- Any other function of the game's, by name, with its arguments: a character is the player's id + 1.
function InvokeOnPlayer(player, name, ...) return order(player, name, ...) end
SetEntityHealth, SetEntityVelocity = ofPed(SetPlayerHealth), ofPed(SetPlayerVelocity)
SetEntityHeading, SetPedOutfit = ofPed(SetPlayerHeading), ofPed(SetPlayerOutfit)
SetEntityCoords = ofPed(function(p, x, y, z) return SetPlayerCoords(p, type(x) == 'table' and vector3(x) or vector3(x, y, z)) end)
SetEntityCoordsNoOffset = SetEntityCoords
FreezeEntityPosition, SetEntityInvincible, SetEntityVisible = ofPed(FreezePlayer), ofPed(SetPlayerInvincible), ofPed(SetPlayerVisible)
GiveWeaponToPed, SetCurrentPedWeapon = ofPed(function(p, w) return GivePlayerWeapon(p, w) end), ofPed(SetPlayerWeapon)
ClearPedTasks, ClearPedTasksImmediately = ofPed(ClearPlayerTasks), ofPed(ClearPlayerTasks)

-- the world, the chat -----------------------------------------------------------------------------
function GetServerTime()                      -- hours, minutes, real ms per game minute
    local minutes, ms = clock()
    return floor(minutes / 60) % 24, floor(minutes % 60), ms
end
function SetServerTime(hours, minutes, ms) clock((hours or 0) * 60 + (minutes or 0), ms) end
function FreezeServerTime(on, ms)
    local minutes, was = clock()
    clock(minutes, on and 0 or ms or (was > 0 and was or 2000))
end
-- 'shared' (one player's game gives its weather to all), 'game' (each their own), a name ('rain') or a key
function GetServerWeather() return weather() end
function SetServerWeather(name) return weather(tostring(name or 'shared')) end
function SendChatMessage(player, author, text)
    TriggerClientEvent('chat:addMessage', player or -1, { args = text and { author, text } or { author } })
end
function NotifyPlayer(player, title, text) TriggerClientEvent('__notify', player or -1, title, text) end

-- the server ----------------------------------------------------------------------------------------
function GetConvarFloat(name, default) return (tonumber(GetConvar(name, '')) or default or 0) + 0.0 end
function GetConvarBool(name, default)
    local v = GetConvar(name, ''):lower()
    if v == '' then return not not default end
    return v == '1' or v == 'true' or v == 'on' or v == 'yes'
end
SetConvarReplicated = function(name, value) SetConvar(name, value) GlobalState['convar:' .. name] = tostring(value) end
function IsDuplicityVersion() return true end
function GetPlayerToken(player, i) return GetPlayerIdentifier(player, i or 0) end
function RestartResource(name)
    if name == GetCurrentResourceName() then return false end
    StopResource(name)
    SetTimeout(250, function() StartResource(name) end)
    return true
end
function GetResources()
    local out = {}
    for i = 0, GetNumResources() - 1 do out[#out + 1] = GetResourceByFindIndex(i) end
    return out
end
-- done(status, body, headers): status 0 when there was no answer. 16 MB at most.
function PerformHttpRequest(url, done, method, body, headers)
    local lines = {}
    for k, v in pairs(headers or {}) do lines[#lines + 1] = (k .. ': ' .. v):gsub('[\r\n]', '') end
    if not http(url, (method or 'GET'):upper(), body or '', table.concat(lines, '\r\n'), done) then done(0, '', {}) end
end
function PerformHttpRequestAwait(url, method, body, headers)
    local p = promise.new()
    PerformHttpRequest(url, function(...) p:resolve({ ... }) end, method, body, headers)
    return table.unpack(Citizen.Await(p), 1, 3)
end

__side = {
    get = stateGet,
    set = function(bag, key, value)
        if not stateSet(__bag(bag), tostring(key), value) then
            error('state: 64 letters, digits, _ : . - in a key, 256 keys and 64 KB each at most', 3)
        end
    end,
    entity = function(e)
        if playerOf(e) then return 'player:' .. playerOf(e) end
        return 'entity:' .. tostring(e)
    end,
    listen = function(f) AddEventHandler('__state', f) end,
    call = call,
}
function __after()
    __after = nil
    local ask, answer = __ask, __answer
    __ask, __answer = nil, nil
    local function reply(player, event, ...) TriggerClientEvent(event, player, ...) end
    -- f(player, ...): what it returns is the answer.
    function RegisterServerCallback(name, f) answer(name, f, reply) end
    function TriggerClientCallback(name, player, done, ...)
        ask(function(event, ...) TriggerClientEvent(event, player, ...) end, name, done, id(player), ...)
    end
    function AwaitClientCallback(name, player, ...)
        local p = promise.new()
        TriggerClientCallback(name, player, function(...) p:resolve(table.pack(...)) end, ...)
        local got = Citizen.Await(p, 15000)
        return table.unpack(got, 1, got.n)
    end
end
)LUA"
