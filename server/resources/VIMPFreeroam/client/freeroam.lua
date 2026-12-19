local Config = Config.Freeroam
if not Config.Enabled then return end

-- VIMP free roam, in each player's game: the spawn menu (character, vehicle, weapon, spawn point) and the
-- players' map icons. A small card in the middle of the screen (drawn with client/ui.lua); keyboard, mouse and
-- controller (Xbox or PlayStation). "None" (no car, no weapon) is the default.

local LIST_ROWS = 10

local vehicles, weapons, characters, spawns = {}, {}, {}, {}
local choice = { character = 1, vehicle = 1, weapon = 1, spawn = 1 }   -- kept between respawns (vehicle 1: none)
local spawnChosen = false
local dead, picked = false, false   -- this player died; they chose where to come back
local openAgainAt = 0
local function waiting() return dead and not picked end
local open = false
local screen = 'main'          -- 'main', or 'vehicle' / 'weapon' / 'spawn' (a list)
local row, listRow, listTop = 1, 1, 1
local lastVehicle = 0
local granted, current = {}, 0
local function rememberWeapon(spec)
    for i, item in ipairs(granted) do
        if item == spec then current = i return end
    end
    granted[#granted + 1] = spec
    current = #granted
end
local function switchWeapon(step)
    if open or IsPauseMenuOpen() or IsTextInputOpen() then return end
    if #granted == 0 then print('free roam: weapon key, but no weapon was given from the menu') return end
    local nextIndex = step == 0 and 0 or ((current == 0 and step < 0 and 0 or current - 1) + step) % #granted + 1
    local ok = SetCurrentPedWeapon(PlayerPedId(), granted[nextIndex] or 'unarmed')
    if ok then current = nextIndex end
    print(('free roam: weapon key %d -> %s equipped=%s'):format(step, tostring(granted[nextIndex] or 'unarmed'), tostring(ok)))
end
for _, binding in ipairs({
    {'frholster', 'Holster weapon', '1', 0},
    {'frprevious', 'Previous Freeroam weapon', '2', -1},
    {'frnext', 'Next Freeroam weapon', '3', 1}
}) do
    RegisterCommand(binding[1], function() switchWeapon(binding[4]) end, false)
    RegisterKeyMapping(binding[1], binding[2], 'keyboard', binding[3])
end

local function fromConfig(all, wanted, none)
    local out = { { spec = nil, label = none } }
    if #wanted == 0 then
        for _, v in ipairs(all) do out[#out + 1] = v end
    else
        local byspec = {}
        for _, v in ipairs(all) do byspec[v.spec:lower()] = v end
        for _, spec in ipairs(wanted) do out[#out + 1] = byspec[spec:lower()] or { spec = spec, label = spec } end
    end
    return out
end

local function say(text)
    if ShowNotification then ShowNotification('FREE ROAM', text) else TriggerEvent('chat:addMessage', { args = { text } }) end
end

local function mainRows()
    local rows = {}
    if #characters > 0 then rows[#rows + 1] = 'character' end
    if (waiting() or not spawnChosen) and #spawns > 1 then rows[#rows + 1] = 'spawn' end
    if #vehicles>1 then rows[#rows+1]='vehicle' end
    if #weapons>1 then rows[#rows+1]='weapon' end
    rows[#rows + 1] = 'play'
    return rows
end

local LABELS = { character = 'Player', spawn = 'Location', vehicle = 'Car', weapon = 'Weapons' }
local ICON = { character = 'user', spawn = 'pin', vehicle = 'car', weapon = 'gun' }
local TITLES = { vehicle = 'CAR', weapon = 'WEAPONS', spawn = 'LOCATION' }
local W, PAD = 313, 17          -- the card's width and its margin, in units (client/ui.lua)

local function listOf(key)
    return key == 'vehicle' and vehicles or key == 'weapon' and weapons or key == 'spawn' and spawns or characters
end

local function header(title, height)
    UI.card(W, height)
    UI.text('title', title, PAD, 13, 130, 30, { size = 25, font = 'title', c = UI.WHITE })
    UI.picture('logo', ICONS.vi, PAD + UI.width(title, 25, 'title') + 5, 9, 37)
    UI.badge('badge', 'FREE ROAM', W - PAD, 18)
end

local function keyWidth(k) return math.max(15, UI.width(k, 9.5, 'title') + 9) + 5.5 end

-- One choice: its picture, its name, its value in a box (a click opens its list).
local function drawRow(i, key, y, focus)
    local id = 'row' .. i
    local list = listOf(key)
    local item = list[choice[key]] or list[1]
    if focus then UI.focus(id, PAD - 8, y + 1, W - 2 * PAD + 16, 35, id)
    else UI.rect(id, PAD - 8, y + 1, W - 2 * PAD + 16, 35, { c = UI.DARK, a = 0, click = id }) end
    UI.picture(id .. 'i', ICONS[ICON[key]], PAD, y + 10, 18)
    UI.text(id .. 'l', LABELS[key], PAD + 26, y + 1, 110, 35, { size = 14, click = id })
    local value = item and item.label or '-'
    local w = math.min(170, UI.width(value, 13.5) + 34)
    local x = W - PAD - w
    UI.rect(id .. 'b', x, y + 6, w, 25, { c = { 46, 46, 78 }, c2 = { 38, 38, 66 }, down = true, a = 240, r = 5, layer = 2, click = id })
    UI.rect(id .. 'o', x, y + 6, w, 25, { c = focus and UI.CYAN or { 128, 130, 178 }, c2 = focus and UI.PINK or nil, a = focus and 235 or 120,
        r = 5, line = 1, layer = 3, click = id })
    UI.text(id .. 'v', value, x + 9, y + 6, w - 30, 25, { size = 13.5, align = 'right', click = id })
    UI.rect(id .. 'c', W - PAD - 16, y + 16.5, 8, 5, { c = { 214, 220, 240 }, shape = 'caret', layer = 4, click = id })
end

local function mainHeight() return 53 + 38 * (#mainRows() - 1) + 8 + 39 + 45 end
local function renderMain()
    local rows = mainRows()
    local H = mainHeight()
    header(waiting() and 'YOU DIED' or 'FREE ROAM', H)
    local y = 53
    for i, key in ipairs(rows) do
        local focus = i == row
        if key == 'play' then
            y = y + 8
            UI.rect('playglow', PAD - 9, y - 8, W - 2 * PAD + 18, 54, { c = { 255, 60, 170 }, c2 = UI.CYAN, a = focus and 150 or 70, r = 15, soft = 12,
                layer = 0, click = 'play' })
            UI.rect('play', PAD, y, W - 2 * PAD, 38, { c = { 255, 74, 178 }, c2 = { 166, 138, 228 }, a = focus and 255 or 205, r = 7, layer = 2, click = 'play' })
            UI.rect('playline', PAD, y, W - 2 * PAD, 38, { c = { 255, 150, 214 }, c2 = UI.CYAN, r = 7, line = 1.8, layer = 3, click = 'play' })
            UI.text('playt', waiting() and 'RESPAWN' or spawnChosen and 'CONFIRM' or 'PLAY', PAD, y, W - 2 * PAD, 38, { size = 18, bold = true, align = 'center', c = UI.WHITE, click = 'play' })
        else
            drawRow(i, key, y, focus)
            if rows[i + 1] ~= 'play' then UI.line('line' .. i, PAD, y + 37.5, W - 2 * PAD) end
            y = y + 38
        end
    end
    local k = UI.keys()
    local other = not IsUsingController() and 'X' or GetControllerStyle() == 'playstation' and '□' or 'X'
    UI.key('ok', k.ok, 'SELECT', PAD, H - 29, false, 'ok')
    UI.key('change', { k.change[1], k.change[2], 'or', other }, 'CHANGE', PAD + 93, H - 29, false, 'next')
    local leave = waiting() and 'PAUSE' or 'CLOSE'
    UI.key('back', k.back, leave, W - PAD - UI.width(leave, 10.5, 'title') - keyWidth(k.back[1]), H - 29, true, 'back')
end

local LIST_H = 27
local function listHeight() return 53 + LIST_H * math.min(LIST_ROWS, #listOf(screen)) + 42 end
local function renderList()
    local list = listOf(screen)
    if listRow < listTop then listTop = listRow end
    if listRow >= listTop + LIST_ROWS then listTop = listRow - LIST_ROWS + 1 end
    local shown = math.min(LIST_ROWS, #list)
    local H = listHeight()
    header(TITLES[screen], H)
    for n = 0, shown - 1 do
        local i = listTop + n
        local y, id = 53 + n * LIST_H, 'list' .. i
        if i == listRow then UI.focus('r' .. n, PAD - 8, y + 1, W - 2 * PAD + 10, LIST_H - 2, id)
        else UI.rect('r' .. n, PAD - 8, y + 1, W - 2 * PAD + 10, LIST_H - 2, { c = UI.DARK, a = 0, layer = 1, click = id }) end
        UI.text('rt' .. n, list[i].label, PAD, y, W - 2 * PAD - 24, LIST_H, { size = 13.5, click = id })
        if i == choice[screen] then UI.text('rc' .. n, '✓', W - PAD - 24, y, 16, LIST_H, { size = 13, align = 'center', c = UI.CYAN, click = id }) end
        if n < shown - 1 then UI.line('rl' .. n, PAD, y + LIST_H - 0.5, W - 2 * PAD - 6) end
    end
    if #list > LIST_ROWS then
        local track = LIST_ROWS * LIST_H
        local h = math.max(16, track * LIST_ROWS / #list)
        UI.rect('sbt', W - PAD + 5, 53, 2.5, track, { c = UI.WHITE, a = 28, r = 1.2, layer = 2 })
        UI.rect('sb', W - PAD + 5, 53 + (track - h) * (listTop - 1) / math.max(1, #list - LIST_ROWS), 2.5, h,
            { c = UI.CYAN, c2 = UI.PINK, down = true, r = 1.2, layer = 3 })
    end
    local k = UI.keys()
    UI.text('count', ('%d / %d'):format(listRow, #list), PAD, H - 29, 70, 16, { size = 12, c = UI.CYAN })
    UI.key('ok', k.ok, 'SELECT', PAD + 130, H - 29, false, 'ok')
    UI.key('back', k.back, 'BACK', W - PAD - UI.width('BACK', 10.5, 'title') - keyWidth(k.back[1]), H - 29, true, 'back')
end

local function render()
    if open then
        UI.begin()
        local H = screen == 'main' and mainHeight() or listHeight()
        UI.ox = Config.X and Config.X * UI.wide() or (UI.wide() - W) / 2
        UI.oy = Config.Y and Config.Y * UI.T or (UI.T - H) / 2
        -- The world is not shown to a player who has not come back.
        if waiting() then UI.rect('night', -UI.ox, -UI.oy, UI.wide(), UI.T, { c = { 8, 8, 20 }, a = 235, layer = -5 }) end
        if screen == 'main' then renderMain() else renderList() end
    end
    UI.flush()
end

local function close()
    open = false
    SetKeyboardCapture(false)
    render()
end

local selectedModel
local playedAt = 0
-- How long the car and the weapon wait for a character change (PLAY) before they come anyway: they waited
-- up to 10 s, 13 s in all while the game refused the character (user test 2026-12-18 16:16).
local CHARACTER_WAIT_TRIES = 6   -- x 500 ms   -- when PLAY was pressed: the character change that follows is no death

-- Escape in the menu of a death: the pause menu (to leave the server), then this menu again.
local function leaveMenu()
    close()
    if waiting() then
        openAgainAt = GetGameTimer() + 1500
        if OpenPauseMenu then OpenPauseMenu('session') end
    end
end

-- The character, the weapon and the vehicle chosen; `s` when the player was just moved to a spawn point.
local function equip(s)
    local c = characters[choice.character]
    local v, w = vehicles[choice.vehicle], weapons[choice.weapon]
    print(('free roam: play character=%s vehicle=%s weapon=%s'):format(c and tostring(c.kind) or '-', v and tostring(v.spec) or '-', w and tostring(w.spec) or '-'))
    local switching = c and SetPlayerCharacter and selectedModel ~= c.kind
    if switching then
        playedAt = GetGameTimer()
        local before = GetPlayerCharacter and GetPlayerCharacter()
        if SetPlayerCharacter(c.kind) then
            selectedModel = c.kind
            -- The engine gives a change up after 10 s (never in the middle of the game). Then: asked again at
            -- the next PLAY, and a weapon given meanwhile is given again to a character made late.
            CreateThread(function()
                local t = GetGameTimer()
                Wait(500)
                while IsChangingCharacter and IsChangingCharacter() and GetGameTimer() - t < 15000 do Wait(250) end
                if not GetPlayerCharacter or GetPlayerCharacter() == before then
                    if selectedModel == c.kind then selectedModel = nil end
                    print('free roam: the game kept the character, asked again at the next PLAY')
                    say('The game kept your character. Press PLAY again to retry.')
                elseif w and w.spec and GetGameTimer() - t > 3000 then
                    local ok = GiveWeapon(w.spec, true)
                    print(('free roam: weapon %s given again to the new character=%s'):format(w.spec, tostring(ok)))
                end
            end)
        else print('free roam: the character change was refused') end
    end
    if w and w.spec then
        -- after the character change and the spawn move: a new character model starts with empty hands, so a
        -- weapon given before it was lost (the weapon did not show)
        local tries = 0
        local function give()
            tries = tries + 1
            if tries < CHARACTER_WAIT_TRIES and IsChangingCharacter and IsChangingCharacter() then SetTimeout(500, give) return end
            local ok, why = GiveWeapon(w.spec, true)
            if ok then rememberWeapon(w.spec) end
            -- the new character may not be there yet: tried again for a few seconds
            if not ok and tries < 20 then SetTimeout(500, give) return end
            print(('free roam: weapon %s given=%s'):format(w.spec, tostring(ok)))
            if not ok then say('Weapon: ' .. (why or 'refused')) end
        end
        SetTimeout(s and #spawns > 1 and 1800 or 1200, give)
    end
    if v and v.spec then   -- choice 1 is "None": nothing made
        local wait = Config.VehicleCooldown * 1000 - (GetGameTimer() - lastVehicle)
        if lastVehicle > 0 and wait > 0 then
            say(('Next vehicle in %d s.'):format(math.ceil(wait / 1000)))
        else
            -- after the spawn point's move, so the vehicle is made where the player is
            -- and after the character change: while the character is being made the game has no place for
            -- the player, and the vehicle was not made (one PLAY out of two, user test 2026-12-18)
            local tries = 0
            local function make()
                tries = tries + 1
                if tries < CHARACTER_WAIT_TRIES and IsChangingCharacter and IsChangingCharacter() then SetTimeout(500, make) return end
                local accepted
                if RequestVehicleSpawn then accepted = RequestVehicleSpawn(v.spec) else accepted = SpawnVehicle(v.spec) end
                if accepted then
                    lastVehicle = GetGameTimer()
                    print('free roam: vehicle ' .. v.spec .. ' asked for')
                elseif tries < 20 then
                    SetTimeout(500, make)
                else
                    print('free roam: vehicle ' .. v.spec .. ' could not be made')
                    say('The vehicle could not be made.')
                end
            end
            if s and #spawns > 1 then SetTimeout(1500, make)
            elseif switching then SetTimeout(500, make)
            else make() end
        end
    end
end

local function play()
    local back = waiting()
    local s = (back or not spawnChosen) and spawns[choice.spawn] or nil
    if back then picked = true end
    close()
    spawnChosen = true
    if not back then
        if s and #spawns > 1 then TriggerEvent('VIMPSpawn:go', s.index) end
        return equip(s)
    end
    if s then TriggerEvent('VIMPSpawn:respawn', s.index) end
    HoldRespawn(false)
    print('free roam: respawn at ' .. (s and s.label or 'the server\'s point'))
    -- The rest once the player is back.
    CreateThread(function()
        while dead do Wait(250) end
        equip(s)
    end)
end

local function openMenu()
    if open or (dead and picked) then return end
    if IsTextInputOpen() then print('free roam menu: not opened, a text input is open') return end
    if IsPauseMenuOpen and IsPauseMenuOpen() then return end
    if not SetKeyboardCapture(true) then print('free roam menu: not opened, the keyboard is taken') return end
    open, screen = true, 'main'
    row = #mainRows()   -- on PLAY
    if waiting() then
        for i, key in ipairs(mainRows()) do if key == 'spawn' then row = i end end
    end
    render()
end

local function step(key, d)
    local list = listOf(key)
    if #list == 0 then return end
    choice[key] = (choice[key] - 1 + d) % #list + 1
end

AddEventHandler('onKeyDown', function(key)
    if not open then return end
    if screen ~= 'main' then
        if key == 'WHEELUP' or key == 'WHEELDOWN' then
            local count, delta = #listOf(screen), key == 'WHEELUP' and -3 or 3
            listRow = math.max(1, math.min(count, listRow + delta))
            listTop = math.max(1, math.min(count - LIST_ROWS + 1, listTop + delta))
            return render()
        end
    end
    if key == 'WHEELUP' then key = 'UP' elseif key == 'WHEELDOWN' then key = 'DOWN' end
    if screen == 'main' then
        local rows = mainRows()
        local r = rows[row]
        if key == 'UP' then row = row > 1 and row - 1 or #rows
        elseif key == 'DOWN' then row = row < #rows and row + 1 or 1
        elseif (key == 'LEFT' or key == 'RIGHT' or key == 'X') and r ~= 'play' then step(r, key == 'LEFT' and -1 or 1)
        elseif key == 'RETURN' then
            if r == 'play' then return play() end
            if r == 'character' then step('character', 1)
            else screen, listRow, listTop = r, choice[r], 1 end
        elseif key == 'LOST' then openAgainAt = GetGameTimer() + 1000 return close()
        elseif key == 'ESCAPE' then return leaveMenu()
        elseif key == Config.MenuKey and not waiting() then return close()
        end
    else
        local list = listOf(screen)
        if key == 'UP' then listRow = listRow > 1 and listRow - 1 or #list
        elseif key == 'DOWN' then listRow = listRow < #list and listRow + 1 or 1
        elseif key == 'PAGEUP' then listRow = math.max(1, listRow - LIST_ROWS)
        elseif key == 'PAGEDOWN' then listRow = math.min(#list, listRow + LIST_ROWS)
        elseif key == 'HOME' then listRow = 1
        elseif key == 'END' then listRow = #list
        elseif key == 'RETURN' then choice[screen] = listRow screen = 'main'
        elseif key == 'BACK' or key == 'ESCAPE' then screen = 'main'
        elseif key == 'LOST' then openAgainAt = GetGameTimer() + 1000 return close()
        end
    end
    render()
end)

-- The mouse: a row opens its list (the character changes at once), PLAY plays.
AddEventHandler('onOverlayClick', function(id)
    if not open then return end
    if screen == 'main' then
        local rows = mainRows()
        local n = tonumber(id:match('^row(%d+)$') or '')
        if id == 'play' then return play()
        elseif id == 'back' then return leaveMenu()
        elseif id == 'next' then
            if rows[row] ~= 'play' then step(rows[row], 1) end
        elseif id == 'ok' then
            if rows[row] == 'play' then return play() end
            if rows[row] == 'character' then step('character', 1) else screen, listRow, listTop = rows[row], choice[rows[row]], 1 end
        elseif n and rows[n] then
            row = n
            if rows[n] ~= 'character' then screen, listRow, listTop = rows[n], choice[rows[n]], 1
            else step('character', 1) end
        end
    else
        local i = tonumber(id:match('^list(%d+)$') or '')
        if i then
            choice[screen] = i
            screen = 'main'
        elseif id == 'ok' then
            choice[screen] = listRow
            screen = 'main'
        elseif id == 'back' then
            screen = 'main'
        end
    end
    render()
end)

AddEventHandler('onOverlayHover', function(id)
    if not open or not id then return end
    if screen == 'main' then
        local n = tonumber(id:match('^row(%d+)$') or '')
        if id == 'play' then n = #mainRows() end
        if n and n ~= row then row = n render() end
    else
        local i = tonumber(id:match('^list(%d+)$') or '')
        if i and i ~= listRow then listRow = i render() end
    end
end)

-- Other resources can open it.
AddEventHandler('VIMPFreeroam:open', function() openMenu() end)

RegisterCommand('freeroam', openMenu)
RegisterKeyMapping('freeroam', 'Free roam menu', 'keyboard', Config.MenuKey)

-- VIMPSpawn's points (when that resource runs): { { index, label }, ... }.
AddEventHandler('VIMPSpawn:list', function(list)
    spawns = {}
    for _, s in ipairs(list or {}) do spawns[#spawns + 1] = { index = s.index, label = s.label } end
    if choice.spawn > #spawns then choice.spawn = 1 end
end)

-- The server's loading screen stays until the menu shows, not over the world before it (user, 2026-12-18).
-- In the world already when this starts: the connection was lost and came back, or the resource was restarted. The
-- menu does not open by itself then (it did while driving, user test 2026-12-19 02:56); its key still opens it.
local already = IsWorldReady and IsWorldReady() or false
local holding = Config.ShowOnSpawn and not already and SetLoadingScreenHeld and SetLoadingScreenHeld(true) or false
local function letGo()
    if holding then holding = false ShutdownLoadingScreen() end
end

-- The menu once in the world (after the loading screen) and after each death: the engine holds the respawn
-- until a spawn point is chosen.
CreateThread(function()
    if GetVehicleList and SpawnVehicle then vehicles = fromConfig(GetVehicleList(), Config.Vehicles, 'None') end
    if GetWeaponList and GiveWeapon then weapons = fromConfig(GetWeaponList(), Config.Weapons, 'None') end
    if SetPlayerCharacter then characters = Config.Characters end
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    TriggerEvent('VIMPSpawn:request')
    -- The game shows the player and the world around a moment after the loading screen: the menu waits
    -- for the player's spawn (VIMP's WaitForPlayerSpawn), or for the ground around the player.
    if WaitForPlayerSpawn then
        WaitForPlayerSpawn()
    elseif HasCollisionLoadedAroundEntity then
        for _ = 1, 40 do
            if HasCollisionLoadedAroundEntity(PlayerPedId()) then break end
            Wait(500)
        end
    end
    Wait(1000)
    letGo()
    if Config.ShowOnSpawn and not already then openMenu() end
    if not GetEntityHealth and not GetOwnHealth then return end
    local zeroSince
    while true do
        Wait(250)
        local hp
        if GetOwnHealth then hp = GetOwnHealth() else hp = GetEntityHealth(PlayerPedId()) end
        local now = GetGameTimer()
        local changing = IsChangingCharacter and IsChangingCharacter()
        if changing then playedAt = now end
        if not hp then   -- no answer: not a death
        elseif hp > 0 then
            zeroSince = nil
            if dead then   -- back (or revived by the staff)
                if open then close() end
                dead, picked = false, false
            end
        elseif not dead and not changing then
            zeroSince = zeroSince or now
            -- A new character's health reads 0 for a moment: no death.
            if now - playedAt >= 8000 or now - zeroSince >= 3000 then
                dead, picked = true, not (Config.MenuOnDeath and HoldRespawn and HoldRespawn(true))
                if open then close() end
                openAgainAt = now + 2000   -- the fall is seen first
            end
        end
        if waiting() and not open and now >= openAgainAt and not IsTextInputOpen() and not (IsPauseMenuOpen and IsPauseMenuOpen()) then
            openAgainAt = now + 1000
            openMenu()
        end
    end
end)

-- The other players on the map: an icon that follows each one's character.
local blips = {}   -- server id -> { ped = entity, handle = blip }
local blipFailed = false

CreateThread(function()
    if not Config.PlayerBlips or not Citizen.InvokeNative then return end
    while true do
        Wait(2000)
        local seen = {}
        local me = GetPlayerServerId(PlayerId())
        for _, id in ipairs(GetActivePlayers()) do
            local sid = GetPlayerServerId(id)
            if sid ~= me then
                seen[sid] = true
                local ped = GetPlayerPed(id)
                local b = blips[sid]
                if b and (not DoesEntityExist(b.ped) or b.ped ~= ped) then
                    RemoveBlip(b.handle)
                    blips[sid], b = nil, nil
                end
                if not b and not blipFailed and ped ~= 0 and DoesEntityExist(ped) then
                    local ok, handle = pcall(Citizen.InvokeNative, Config.BlipNative, Config.BlipStyle, ped, Config.BlipArg3, Config.BlipArg4,
                        vector3(0.0, 0.0, 0.0), false, Citizen.ResultAsLong())
                    if ok and handle and handle ~= 0 then
                        blips[sid] = { ped = ped, handle = handle }
                        print(('map icon for player %d: %x'):format(sid, handle))
                    else
                        blipFailed = true
                        print('map icons: the game did not make one (' .. tostring(handle) .. '); see Config.Blip* in config.lua')
                    end
                end
            end
        end
        for sid, b in pairs(blips) do
            if not seen[sid] then
                RemoveBlip(b.handle)
                blips[sid] = nil
            end
        end
    end
end)

AddEventHandler('onClientResourceStop', function(res)
    if res ~= GetCurrentResourceName() then return end
    letGo()
    if HoldRespawn and waiting() then HoldRespawn(false) end
    if open then SetKeyboardCapture(false) end
    for _, b in pairs(blips) do RemoveBlip(b.handle) end
end)
