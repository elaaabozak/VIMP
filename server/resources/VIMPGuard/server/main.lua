-- VIMP guard, on the server: forbidden weapons and vehicles (config.lua, none by default) and a few
-- anti-cheat checks (hit distance and damage, speed, chat spam, the guard stopped in a game). What happens
-- is Config.Action: 'kick', 'ban' or 'log'. The staff are never punished (Config.StaffExempt).

-- The game's name hash (joaat), as the weapon spec hashes are made ("%08X").
local function joaat(s)
    local h = 0
    s = s:lower()
    for i = 1, #s do
        h = (h + s:byte(i)) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h = h ~ (h >> 6)
    end
    h = (h + (h << 3)) & 0xFFFFFFFF
    h = h ~ (h >> 11)
    h = (h + (h << 15)) & 0xFFFFFFFF
    return ('%08X'):format(h)
end

local forbiddenWeapon = {}    -- hash -> name
for _, n in ipairs(Config.ForbiddenWeapons or {}) do forbiddenWeapon[joaat(n)] = n:lower() end
local forbiddenKind = {}
for _, k in ipairs(Config.ForbiddenWeaponKinds or {}) do forbiddenKind[k:lower()] = true end
local forbiddenVehicle = {}
for _, m in ipairs(Config.ForbiddenVehicles or {}) do forbiddenVehicle[m:upper()] = true end

-- The game's weapon specs, so a kind can be checked from a hash.
local known = {
    'autorifle_assault_default', 'autorifle_assault_short', 'autorifle_battle_default', 'autorifle_bullpup_default',
    'autorifle_carbine_default', 'autorifle_special_default', 'heavy_combatmg_default', 'heavy_gpmg_default',
    'launched_compactgl_default', 'launched_grenade_default', 'launched_rpg_default', 'launched_rpg_homing',
    'launched_speargun_default', 'melee_bat_default', 'melee_bat_metal', 'melee_baton_default', 'melee_crowbar_01a',
    'melee_golfclub_default', 'melee_hammer_default', 'melee_knife_default', 'melee_knife_diver', 'melee_knife_edc',
    'melee_knife_fixed', 'melee_knuckle_default', 'melee_machete_default', 'melee_pipewrench_default',
    'melee_poolcue_default', 'melee_shovel_01a', 'melee_shovel_02a', 'melee_sledgehammer_01a', 'melee_spade_01a',
    'melee_spade_02a', 'melee_switchblade_default', 'pistol_civilian_default', 'pistol_fiftycal_default',
    'pistol_military_burst', 'pistol_military_default', 'pistol_polymer_auto', 'pistol_polymer_default',
    'pistol_service_default', 'pistol_tactical_default', 'proximity_mine_default', 'revolver_civilian_default',
    'revolver_compact_default', 'revolver_heavy_default', 'revolver_long_default', 'revolver_magnum_default',
    'shotgun_assault_default', 'shotgun_auto_default', 'shotgun_combat_default', 'shotgun_double_default',
    'shotgun_double_short', 'shotgun_pumpaction_default', 'shotgun_pumpaction_short', 'shotgun_sbs_default',
    'shotgun_sbs_short', 'shotgun_semiauto_default', 'shotgun_semiauto_short', 'smg_assault_default',
    'smg_combatpdw_default', 'smg_compact_default', 'smg_compact_short', 'smg_heavy_default', 'smg_machine_default',
    'smg_micro_default', 'smg_tactical_default', 'sniper_country_default', 'sniper_heavy_default',
    'sniper_hunter_adv', 'sniper_hunter_default', 'sniper_service_default', 'special_flaregun_default',
    'special_stungun_default',
}
local nameOf = {}
for _, n in ipairs(known) do nameOf[joaat('weaponspec_' .. n)] = 'weaponspec_' .. n end
for h, n in pairs(forbiddenWeapon) do nameOf[h] = n end

local function weaponForbidden(hash)
    if not hash or hash == '00000000' then return nil end
    if forbiddenWeapon[hash] then return forbiddenWeapon[hash] end
    local name = nameOf[hash]
    local kind = name and name:match('^weaponspec_([%a]+)_')
    if kind and forbiddenKind[kind] then return name end
    return nil
end

local function staff(id)
    return IsPlayerStaff and IsPlayerStaff(id) or false
end

local function tellStaff(text)
    if not Config.NotifyStaff then return end
    for _, id in ipairs(GetPlayers()) do
        if staff(id) then TriggerClientEvent('VIMP:notify', id, text, 'VIMP GUARD') end
    end
end

-- A rule broken: logged, told to the staff, then Config.Action (punish = false: only logged).
local punished = {}
local function act(id, what, punish)
    local name = GetPlayerName(id) or ('#' .. tostring(id))
    local line = ('%s [%s]: %s'):format(name, id, what)
    print('VIMPGuard: ' .. line)
    tellStaff(line)
    if not punish or (Config.StaffExempt and staff(id)) or punished[id] then return end
    local reason = Config.Reason:format(what)
    if Config.Action == 'ban' then
        punished[id] = true
        ExecuteCommand(('ban %s %s'):format(id, reason))
        DropPlayer(id, reason)
    elseif Config.Action == 'kick' then
        punished[id] = true
        DropPlayer(id, reason)
    end
end

-- Strikes: Config.Action once a player has Config.Strikes of them within Config.StrikeMinutes.
local strikes = {}
local function strike(id, what)
    local now = GetGameTimer()
    local list = strikes[id] or {}
    local keep = {}
    for _, t in ipairs(list) do if now - t < Config.StrikeMinutes * 60000 then keep[#keep + 1] = t end end
    keep[#keep + 1] = now
    strikes[id] = keep
    act(id, ('%s (strike %d / %d)'):format(what, #keep, Config.Strikes), #keep >= Config.Strikes)
end

-- The state each game sends: weapon in hand and vehicle.
local seen = {}   -- id -> last state time
RegisterNetEvent('VIMPGuard:state', function(weapon, vehicle)
    local id = source
    seen[id] = GetGameTimer()
    local w = weaponForbidden(tostring(weapon or ''):upper())
    if w then
        act(id, 'forbidden weapon ' .. w, Config.PunishForbidden)
        if not Config.PunishForbidden or (Config.StaffExempt and staff(id)) then
            TriggerClientEvent('VIMPGuard:warn', id, 'This weapon is forbidden on this server: ' .. w)
        end
    end
    vehicle = tostring(vehicle or ''):upper()
    if vehicle ~= '' and forbiddenVehicle[vehicle] then
        act(id, 'forbidden vehicle ' .. vehicle, Config.PunishForbidden)
    end
end)

-- Hits: a forbidden weapon, too far, too strong.
local function dist(a, b)
    local ax, ay, az = GetPlayerPosition(a)
    local bx, by, bz = GetPlayerPosition(b)
    if not ax or not bx then return nil end
    return math.sqrt((ax - bx) ^ 2 + (ay - by) ^ 2 + (az - bz) ^ 2)
end

AddEventHandler('VIMP:playerHit', function(victim, spec, damage)
    local shooter = source
    if not shooter or shooter == 0 then return end   -- the world (falls, crashes)
    local w = weaponForbidden(tostring(spec or ''):upper())
    if w then
        CancelEvent()
        act(shooter, 'hit with the forbidden weapon ' .. w, Config.PunishForbidden)
        return
    end
    if Config.MaxHitDistance > 0 then
        local d = dist(shooter, victim)
        if d and d > Config.MaxHitDistance then
            CancelEvent()
            strike(shooter, ('hit from %d m'):format(math.floor(d)))
            return
        end
    end
    if Config.MaxHitDamage > 0 and (tonumber(damage) or 0) > Config.MaxHitDamage then
        CancelEvent()
        strike(shooter, ('hit of %s damage'):format(tostring(damage)))
    end
end)

-- Speed: from the positions the server gets (each second). One fast second alone is a teleport (staff,
-- respawn, arrival point, the game putting a fallen player back): not counted. Only a player who stays too
-- fast for 3 seconds in a row counts a strike (a speed cheat moves all the time).
local lastPos = {}
CreateThread(function()
    while true do
        Wait(1000)
        local now = GetGameTimer()
        for _, id in ipairs(GetPlayers()) do
            local x, y, z = GetPlayerPosition(id)
            local p = lastPos[id]
            if x and p then
                local dt = (now - p.t) / 1000
                local d = math.sqrt((x - p.x) ^ 2 + (y - p.y) ^ 2 + (z - p.z) ^ 2)
                local fast = Config.MaxSpeed > 0 and dt > 0.5 and d / dt > Config.MaxSpeed
                p.run = fast and (p.run or 0) + 1 or 0
                if fast and p.run >= 3 then
                    p.run = 0
                    strike(id, ('moving at %d m/s for 3 s'):format(math.floor(d / dt)))
                end
            end
            lastPos[id] = x and { x = x, y = y, z = z, t = now, run = p and p.run or 0 } or nil
            -- the guard stopped in that game
            if Config.HeartbeatSeconds > 0 and x and seen[id] and now - seen[id] > Config.HeartbeatSeconds * 1000 then
                seen[id] = now
                strike(id, 'no state from the guard in the game')
            end
        end
    end
end)

-- Chat spam.
local said = {}
AddEventHandler('chatMessage', function(src, name, message)
    if Config.ChatPerTenSeconds <= 0 then return end
    local now = GetGameTimer()
    local keep = {}
    for _, t in ipairs(said[src] or {}) do if now - t < 10000 then keep[#keep + 1] = t end end
    keep[#keep + 1] = now
    said[src] = keep
    if #keep > Config.ChatPerTenSeconds then
        CancelEvent()
        TriggerClientEvent('chat:addMessage', src, { args = { 'Server', 'Slow down: too many messages.' } })
        if #keep == Config.ChatPerTenSeconds + 1 then strike(src, 'chat spam') end
    end
end)

AddEventHandler('playerDropped', function()
    local id = source
    seen[id], lastPos[id], strikes[id], said[id], punished[id] = nil, nil, nil, nil, nil
end)

local n = 0
for _ in pairs(forbiddenWeapon) do n = n + 1 end
local v = 0
for _ in pairs(forbiddenVehicle) do v = v + 1 end
print(('VIMPGuard: on (action %s; %d forbidden weapons, %d weapon kinds, %d vehicles)'):format(Config.Action, n, #(Config.ForbiddenWeaponKinds or {}), v))
