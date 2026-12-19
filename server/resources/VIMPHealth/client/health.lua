local Config = Config.Health
if not Config.Enabled then return end

-- VIMP health, in each player's game: the bars at the bottom left (under the server's minimap when VIMPMaps
-- runs), full health at each spawn, and this player's death told to the server (with who hurt them last:
-- GetLastAttacker). Nothing shows before the player is in the world (loading screen).
-- The health is VIMP's 0..100 (GetOwnHealth) when the server keeps it, else the game's. The armour and the
-- stamina are always the game's own, read from the character: what the bars show is what the game uses.
local ready = false
local stNone, arNone = 0, 0                 -- reads in a row with no value
local lastHp, lastArmour, lastStamina      -- 0..100; nil: the game did not say, and the bar is not shown
local limited = Config.Stamina ~= false

local function maxOf(ped, hp)
    local m = GetEntityMaxHealth and GetEntityMaxHealth(ped) or 0
    if m <= 0 then m = 200 end
    return math.max(m, hp)
end

local mapOn, mapSeen = false, 0
local T = 745 / (Config.Scale or 1)         -- the screen's height in the units below
local W, MAP = 168, 107                      -- the width of it all, the minimap's height
local shown = {}

local function draw(force)
    if not Config.Bar or not ready then return end
    local key = ('%s %s %s'):format(lastHp, lastArmour, lastStamina)
    if key == shown.key and not force then return end
    local sw, sh = GetActiveScreenResolution()
    if not sw or sw <= 0 or not sh or sh <= 0 then sw, sh = 1920, 1080 end
    local ratio = sw / sh
    local function fx(v) return v / T / ratio end
    local function fy(v) return v / T end
    local left, top = Config.X, Config.Bottom - fy(MAP + 42)
    local used = {}
    local function rect(id, x, y, w, h, o)
        used[id] = true
        SetOverlayRect(id, left + fx(x), top + fy(y), fx(w), fy(h), { backgroundColor = o.c, backgroundColor2 = o.c2, background = o.a or 255,
            background2 = o.a or 255, radius = fy(o.r or 0), line = o.line and fy(o.line), soft = o.soft and fy(o.soft), shape = o.shape, layer = o.layer })
    end
    if mapOn then
        -- (The engine's minimap is under the pages and has its own shade: this one would darken it.)
        if not SetEngineMinimap then rect('mapshade', -6, -4, W + 12, MAP + 12, { c = { 0, 0, 8 }, a = 120, r = 13, soft = 10, layer = 1 }) end
        rect('mapedge', -1, -1, W + 2, MAP + 2, { c = { 214, 220, 240 }, c2 = { 170, 176, 206 }, a = 170, r = 9, line = 2, layer = 9 })
        TriggerEvent('VIMP:minimapArea', left, top, fx(W), fy(MAP))
    end
    -- A bar: its light, its dark inside, what is left of it, its edge.
    local function bar(id, x, y, w, value, c1, c2, edge)
        rect(id .. 'glow', x - 6, y - 6, w + 12, 21, { c = c1, c2 = c2, a = 85, r = 10, soft = 7, layer = 2 })
        rect(id .. 'in', x, y, w, 9, { c = { 24, 26, 44 }, a = 225, r = 3.6, layer = 3 })
        if value > 0 then
            rect(id, x + 1, y + 1, math.max(4, (w - 2) * math.min(100, value) / 100), 7, { c = c1, c2 = c2, r = 2.8, layer = 4 })
        end
        rect(id .. 'edge', x, y, w, 9, { c = edge, r = 3.6, line = 1.1, layer = 5 })
    end
    local hp = lastHp or 100
    local low = hp <= 25
    local y1, y2 = MAP + 10, MAP + 28
    rect('hpglow', -5, y1 - 7, 24, 24, { c = { 255, 60, 160 }, a = 90, r = 12, soft = 11, layer = 2 })
    rect('hpicon', 0, y1 - 1.5, 14, 12, { c = { 255, 110, 196 }, shape = 'heart', layer = 4 })
    bar('hp', 21, y1, W - 21, hp, low and { 255, 70, 60 } or { 240, 46, 146 }, low and { 255, 140, 90 } or { 255, 140, 208 }, { 255, 170, 222 })
    if lastArmour then
        rect('arglow', -5, y2 - 8, 24, 26, { c = { 40, 160, 220 }, a = 80, r = 12, soft = 11, layer = 2 })
        rect('aricon', 1, y2 - 2.5, 12, 14, { c = { 120, 226, 255 }, shape = 'shield', layer = 4 })
        rect('aricon2', 2.4, y2 - 0.9, 9.2, 10.800, { c = { 18, 50, 78 }, shape = 'shield', layer = 5 })
        rect('aricon3', 4, y2 + 0.9, 6, 6, { c = { 120, 226, 255 }, shape = 'heart', layer = 6 })
        bar('ar', 21, y2, 60, lastArmour, { 40, 150, 200 }, { 86, 200, 238 }, { 130, 224, 250 })
    end
    if lastStamina then
        local x = lastArmour and 90 or 0
        rect('stglow', x - 5, y2 - 8, 22, 26, { c = { 230, 180, 30 }, a = 80, r = 11, soft = 11, layer = 2 })
        rect('sticon', x, y2 - 2.5, 12, 14, { c = { 255, 222, 74 }, shape = 'bolt', layer = 4 })
        local at = lastArmour and 106 or 21
        bar('st', at, y2, W - at, lastStamina, { 224, 186, 42 }, { 250, 216, 74 }, { 255, 232, 120 })
    end
    for id in pairs(shown) do if id ~= 'key' and not used[id] then RemoveOverlayText(id) end end
    shown = used
    shown.key = key
end

-- VIMPMaps draws its minimap in this card while it runs (it says so every few seconds).
AddEventHandler('VIMPMaps:minimap', function(on)
    on = on and Config.Minimap ~= false
    mapSeen = GetGameTimer()
    if on ~= mapOn then
        mapOn = on
        draw(true)
    end
end)
AddEventHandler('VIMPHealth:area', function() if mapOn then draw(true) end end)
CreateThread(function()
    while true do
        Wait(2000)
        if mapOn and GetGameTimer() - mapSeen > 10000 then   -- VIMPMaps stopped
            mapOn = false
            draw(true)
        elseif mapOn then
            draw(true)                               -- the area again (a new screen size)
        end
    end
end)

-- VIMP's health, or nil when the game's own is used.
local function own()
    return GetOwnHealth and GetOwnHealth() or nil
end

-- A hit from another player: the bar at once.
AddEventHandler('VIMP:hurt', function(attacker, damage, left)
    if type(left) == 'number' then lastHp = math.floor(left) draw() end
end)

-- The server (an admin, /heal) sets this player's health, 0..100.
RegisterNetEvent('VIMPHealth:set', function(hp)
    if type(hp) ~= 'number' then return end
    if SetOwnHealth and own() then SetOwnHealth(hp)
    else
        local ped = PlayerPedId()
        SetEntityHealth(ped, math.floor(maxOf(ped, 0) * hp / 100))
    end
end)

-- /kill: this player dies (VIMP's death: respawn and kill feed).
RegisterNetEvent('VIMPHealth:kill', function()
    if KillOwnPlayer then KillOwnPlayer() else SetEntityHealth(PlayerPedId(), 0) end
end)

-- The stamina setting of VIMPServer (when it runs).
RegisterNetEvent('VIMPServer:stamina', function(cfg)
    if type(cfg) == 'table' and cfg.on ~= nil then limited = cfg.on and true or false end
end)

-- The game's armour and stamina, four times a second.
CreateThread(function()
    while not IsWorldReady or not IsWorldReady() do Wait(500) end
    TriggerServerEvent('VIMPServer:stamina')
    local said, refilled = '', 0
    while true do
        Wait(250)
        local ped = PlayerPedId()
        if ped and ped ~= 0 then
            -- The engine's reads (every 100 ms, without waiting for the game: each wait held every
            -- resource's thread for a game frame, the minimap and the menus with it), else the game's.
            -- With GetOwnVitals there, nothing is asked of the game here, even while the engine has no reading
            -- (the game's pause): asking then held every resource's thread (VIMP's menu, the map).
            local v = GetOwnVitals and GetOwnVitals()
            local stamina, most, one
            if v then stamina, most, one = v[1], v[2], v[3]
            elseif not GetOwnVitals then stamina, most, one = GetPedStamina and GetPedStamina(ped), GetPedMaxStamina and GetPedMaxStamina(ped), GetPedArmour and GetPedArmour(ped) end
            -- No answer at all (the engine served no call in time, as in the game's focus: user test
            -- 2026-12-18 11:30, the bars went away): the bars stay as they were, nothing is changed.
            local answered = most ~= nil or one ~= nil
            local st = stamina and most and most > 0 and math.floor(math.max(0, math.min(1, stamina / most)) * 100 + 0.5) or nil
            -- The armour worn, place by place (the vest, the helmet), else the game's one number.
            local worn, full = 0, 0
            for place = 0, 1 do
                local m, a
                if v then m, a = v[5 + 2 * place], v[4 + 2 * place]
                elseif not GetOwnVitals then
                    m = GetPedMaxArmourInSlot and GetPedMaxArmourInSlot(ped, place)
                    a = m and m > 0 and GetPedArmourInSlot(ped, place)
                end
                m = m or 0
                if m > 0 then worn, full = worn + (a or 0), full + m end
            end
            if full <= 0 and one then worn, full = one, math.max(100, one) end
            local ar = full > 0 and math.floor(math.max(0, math.min(1, worn / full)) * 100 + 0.5) or nil
            -- The game answers nothing now and then: a bar goes away only after 2 s without a value
            -- (it blinked, and the stamina bar jumped sideways with the armour's).
            if answered then
                stNone = st and 0 or (stNone or 0) + 1
                arNone = ar and 0 or (arNone or 0) + 1
                if st or stNone >= 8 then lastStamina = st end
                if ar or arNone >= 8 then lastArmour = ar end
                draw()
            end
            if not limited and (v or not GetOwnVitals) and ResetPedStamina and GetGameTimer() - refilled > 1000 then
                refilled = GetGameTimer()
                ResetPedStamina(ped)
            end
            -- In the log when the armour changes, to check it against the game.
            local now = ('armour %s, by place %s of %s, stamina of %s'):format(one, worn, full, most)
            if answered and now ~= said then said = now print('VIMPHealth: ' .. now) end
        end
    end
end)

CreateThread(function()
    while not IsWorldReady or not IsWorldReady() do Wait(500) end
    ready = true
    if not GetEntityHealth and not own() then return end
    local dead, first = false, true
    local lastReport = 0
    -- A new character (the join, a character change, a respawn) reads 0 health for a moment, also
    -- after IsChangingCharacter() is over: no death in the 8 s after one (the kill feed said
    -- "died" at each spawn, user test 2026-12-18).
    local changedAt, lastPed = GetGameTimer(), nil
    while true do
        Wait(200)
        local ped = PlayerPedId()
        if ped ~= lastPed or (IsChangingCharacter and IsChangingCharacter()) then changedAt = GetGameTimer() end
        lastPed = ped
        local settling = GetGameTimer() - changedAt < 8000
        local hp, max = own(), 100
        if not hp then   -- (VIMP's health is back to 100 after each respawn by VIMP itself)
            hp = GetEntityHealth(ped)
            -- No answer (as in the game's focus, user test 2026-12-18 11:30): not a health of 0, the
            -- bar stays and nobody dies of it.
            if hp == nil then goto again end
            max = maxOf(ped, hp)
        end
        if not own() and hp > 0 and (first or dead) and Config.FullHealthOnSpawn then
            -- a spawn: full health
            SetEntityHealth(ped, max)
            hp = max
        end
        first = false
        lastHp = math.floor(math.max(0, math.min(1, hp / max)) * 100 + 0.5)
        draw()
        if hp <= 0 and not dead and settling then
            -- a character change through the menu swaps the ped: not a death (no kill feed line)
            dead = true
        elseif hp <= 0 and not dead then
            dead = true
            local killer, ago = 0, -1
            if GetLastAttacker then killer, ago = GetLastAttacker() end
            if ago < 0 or ago > Config.KillWindow * 1000 then killer = 0 end
            TriggerServerEvent('VIMPHealth:died', killer)
        elseif hp > 0 then
            dead = false
        end
        -- The server keeps everyone's health (for the kill feed's "x% health left").
        if GetGameTimer() - lastReport > 2000 then
            lastReport = GetGameTimer()
            TriggerServerEvent('VIMPHealth:health', hp, max)
        end
        ::again::
    end
end)
