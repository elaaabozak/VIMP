-- VIMP staff tools in the game: F1 menu (SELF, PLAYERS, SPAWN, SERVER) and F2 console.
-- The server decides who is staff (server.cfg admins = / moderators =) and does the actions: see
-- server/admin.lua. Arrows, mouse or wheel to move, Enter to choose, left / right to change a value,
-- Q / E for the tabs, Escape goes back then closes, F1 closes.

local TABS = { 'SELF', 'PLAYERS', 'SPAWN', 'SERVER' }
local W, ROW, PAGE = 273, 28.2, 12
local open, tab, row, top, staff, players = false, 1, 1, 1, 0, {}
local sub                                  -- the page open over the tab: { title, rows = function, back = row }
local god, invisible, speed, place, hour, sky = false, false, 2, false, 5, 1
local SPEEDS = { 10, 25, 50, 100 }
local HOURS = { 0, 3, 6, 9, 12, 15, 18, 21 }
-- The weathers this game knows by name (rain, thunder); Clouds and Clear are keys its own cycle was seen on, named by looking (user, 2026-12-18).
local SKIES = {
    { 'Shared', 'shared' }, { 'Rain', 'rain' }, { 'Thunder', 'thunder' },
    { 'Clear', '0x03b6a39b' }, { 'Clouds', '0x5c46ef51' },
}
local lines, shownUntil, typing = {}, 0, false

local function send(cmd, ...) TriggerServerEvent('VIMPAdmin:do', cmd, ...) end
local function say(title, text) ShowNotification(title, text) end
local function page(title, rows) sub = { title = title, rows = rows, back = row, under = sub } row, top = 1, 1 end

local vehicleCache, weaponCache
local function vehicleRows()
    if vehicleCache then return vehicleCache end
    local out = {}
    for _, v in ipairs(GetVehicleList and GetVehicleList() or {}) do
        out[#out + 1] = { label = v.label, run = function()
            if not SpawnVehicle(v.spec) then say('Vehicle', 'Could not make ' .. v.label) end
        end }
    end
    if #out > 0 then vehicleCache = out end
    if #out == 0 then out[1] = { label = 'No vehicle list on this game version' } end
    return out
end
local function weaponRows()
    if weaponCache then return weaponCache end
    local out = {}
    for _, w in ipairs(GetWeaponList and GetWeaponList() or {}) do
        out[#out + 1] = { label = w.label, run = function()
            local ok, why = GiveWeapon(w.spec)
            if not ok then say('Weapon', why or 'refused') end
        end }
    end
    if #out > 0 then weaponCache = out end
    if #out == 0 then out[1] = { label = 'No weapon list on this game version' } end
    return out
end
local function copy()
    local text = CopyOwnPosition and CopyOwnPosition()
    say('Position', text and (text .. '\nCopied.') or 'It could not be copied.')
end
local function playerRows(p)
    return function()
        local out = {
            { label = 'Go to', run = function() send('tp', p.id) end },
            { label = 'Bring here', run = function() send('bring', p.id) end },
        }
        if staff >= 2 then
            for _, a in ipairs({ { 'Heal', 'heal' }, { 'Revive', 'revive' }, { 'Kill', 'kill' }, { 'Freeze', 'freeze' },
                { 'Unfreeze', 'unfreeze' }, { 'Kick', 'kick' }, { 'Ban', 'ban' } }) do
                out[#out + 1] = { label = a[1], run = function() send(a[2], p.id) end }
            end
        end
        return out
    end
end
local function toolRows()
    return {
        { label = 'Show my position', on = function() return place end, run = function() place = not place end },
        { label = 'Copy my position', run = copy },
        { label = 'Revive', run = function() send('revive') end },
        { label = 'Console', more = true, run = function() ExecuteCommand('vimpadmin') ExecuteCommand('vimpconsole') end },
    }
end

-- The rows of what is open: label, run (Enter), on (a switch), value + n + of + turn (left / right), more (opens a page).
local function rows()
    if sub then return sub.rows() end
    local t, out = TABS[tab], {}
    local function add(r) out[#out + 1] = r end
    if t == 'SELF' then
        if staff >= 2 then
            add { label = 'God mode', on = function() return god end, run = function() god = not god send(god and 'god' or 'ungod') end }
            add { label = 'Invisible', on = function() return invisible end, run = function()
                invisible = not invisible
                send(invisible and 'invisible' or 'visible')
            end }
            add { label = 'Heal', run = function() send('heal') end }
            add { label = 'Kill yourself', run = function() send('kill') end }
            if CanFly and CanFly() then
                add { label = 'Fly mode', on = IsFlying, run = function()
                    if not ToggleFlight() then say('Fly mode', 'Stay on foot, then try again.') end
                end }
                add { label = 'Fly speed', value = SPEEDS[speed] .. ' m/s', n = speed, of = #SPEEDS, turn = function(d)
                    speed = (speed - 1 + d) % #SPEEDS + 1
                    SetFlightSpeed(SPEEDS[speed])
                end }
            end
        end
        add { label = 'Copy my position', run = copy }
        if staff >= 2 then add { label = 'Developer tools', more = true, run = function() page('DEVELOPER TOOLS', toolRows) end } end
    elseif t == 'PLAYERS' then
        for _, p in ipairs(players) do
            add { label = ('%s  [%d]'):format(p.name, p.id), note = (p.staff or 0) > 0 and 'Staff' or not p.inGame and 'Lobby' or nil, more = true,
                run = function() page(p.name, playerRows(p)) end }
        end
        if #out == 0 then add { label = 'Nobody' } end
    elseif t == 'SPAWN' then
        add { label = 'Vehicles', more = true, run = function() page('VEHICLES', vehicleRows) end }
        add { label = 'Weapons', more = true, run = function() page('WEAPONS', weaponRows) end }
        add { label = 'Delete my vehicle', run = function()
            local car = GetOwnVehicle and GetOwnVehicle() or 0
            if car ~= 0 and DeleteVehicle then DeleteVehicle(car) else say('Vehicle', 'You are not in a vehicle.') end
        end }
    elseif staff >= 2 then
        add { label = 'Time', value = ('%02d:00'):format(HOURS[hour]), n = hour, of = #HOURS, turn = function(d)
            hour = (hour - 1 + d) % #HOURS + 1
            send('time', HOURS[hour])
        end }
        add { label = 'Weather', value = SKIES[sky][1], n = sky, of = #SKIES, turn = function(d)
            sky = (sky - 1 + d) % #SKIES + 1
            send('weather', SKIES[sky][2])
        end }
        add { label = 'Announcement', more = true, run = function()
            OpenTextInput({ prompt = 'Announcement: ', maxLength = 200 }, function(text)
                if text and text ~= '' then send('say', text) end
            end)
        end }
    else
        add { label = 'For the admins of this server' }
    end
    return out
end

local function drawRow(i, n, r, y)
    local id = 'row' .. i
    local x, right = 16, W - 18
    local mid = y + ROW / 2
    local focus = i == row
    if focus then UI.focus(id, 8, y + 1, W - 16, ROW - 2, id) else UI.rect(id, 8, y + 1, W - 16, ROW - 2, { c = UI.DARK, a = 0, layer = 1, click = id }) end
    UI.text(id .. 'l', r.label, x, y, 170, ROW, { size = 12.8, click = id })
    if r.on then
        local on = r.on() and true or false
        local colour = on and UI.PINK or { 132, 206, 232 }
        UI.rect(id .. 'b', right - 28, mid - 7.5, 28, 15, { c = on and { 110, 30, 92 } or { 34, 52, 78 }, a = 235, r = 3, layer = 2, click = id })
        UI.rect(id .. 'o', right - 28, mid - 7.5, 28, 15, { c = colour, a = on and 255 or 150, r = 3, line = 1, layer = 3, click = id })
        UI.text(id .. 's', on and 'ON' or 'OFF', right - 28, mid - 7.5, 28, 15, { size = 10.5, align = 'center', font = 'title', c = on and UI.WHITE or colour, click = id })
        UI.text(id .. 'w', on and 'On' or 'Off', right - 74, y, 39, ROW, { size = 12.3, align = 'right', c = UI.DIM, click = id })
    elseif r.turn then
        UI.text(id .. 'r', '›', right - 11, y - 1.5, 13, ROW, { size = 20, align = 'center', c = UI.CYAN, layer = 5, click = 'right' .. i })
        UI.text(id .. 'a', '‹', right - 30, y - 1.5, 13, ROW, { size = 20, align = 'center', c = UI.CYAN, layer = 5, click = 'left' .. i })
        UI.text(id .. 'n', ('%d / %d'):format(r.n, r.of), right - 74, y, 39, ROW, { size = 12.3, align = 'right', c = UI.DIM, click = id })
        UI.text(id .. 'v', r.value, right - 154, y, 78, ROW, { size = 12.8, align = 'right', click = id })
    else
        if r.note then UI.text(id .. 'n', r.note, right - 80, y, 60, ROW, { size = 12, align = 'right', c = UI.DIM, click = id }) end
        if focus or r.more then UI.text(id .. 'm', '›', right - 11, y - 1.5, 13, ROW, { size = 20, align = 'center', c = UI.WHITE, click = id }) end
    end
    if n then UI.line('line' .. i, x, y + ROW - 0.5, W - 32) end
end

local function render()
    if open then
        local list = rows()
        row = math.max(1, math.min(row, #list))
        top = math.max(1, math.min(top, math.max(1, #list - PAGE + 1)))
        if row < top then top = row elseif row >= top + PAGE then top = row - PAGE + 1 end
        local k = UI.keys()
        UI.begin(34, 36)
        UI.text('title', 'ADMIN MENU', 0, -3, 170, 32, { size = 25.5, font = 'title', c = UI.WHITE })
        UI.picture('logo', ICONS.vi, UI.width('ADMIN MENU', 25.5, 'title') + 4, -6, 35)
        UI.badge('badge', staff >= 2 and 'STAFF - ADMIN' or 'STAFF - MODERATOR', W, 1)
        -- the tabs, between the two keys that turn them
        local widths, all = {}, 0
        for i, name in ipairs(TABS) do widths[i] = UI.width(name, 11.5, 'title') + 17 all = all + widths[i] end
        local x, gap = 23, (W - 46 - all) / (#TABS - 1)
        for side, key in ipairs({ k.prev, k.next }) do
            local at = side == 1 and 0 or W - 16
            UI.rect('cap' .. side, at, 38, 16, 15, { c = { 214, 216, 232 }, r = 3, layer = 2, click = side == 1 and 'prev' or 'next' })
            UI.text('capt' .. side, key, at, 38, 16, 15, { size = 10.5, font = 'title', align = 'center', c = UI.DARK, click = side == 1 and 'prev' or 'next' })
        end
        for i, name in ipairs(TABS) do
            local id, w = 'tab' .. i, widths[i]
            if i == tab then
                UI.rect(id .. 'glow', x - 7, 28, w + 14, 35, { c = UI.PINK, a = 120, r = 11, soft = 8, layer = 0, click = id })
                UI.rect(id, x, 35, w, 21, { c = { 196, 46, 146 }, c2 = { 160, 44, 136 }, down = true, a = 250, r = 4, layer = 1, click = id })
                UI.rect(id .. 'o', x, 35, w, 21, { c = { 255, 150, 220 }, r = 4, line = 1.2, layer = 2, click = id })
            else
                UI.rect(id, x, 35, w, 21, { c = { 34, 35, 50 }, a = 215, r = 4, layer = 1, click = id })
                UI.rect(id .. 'o', x, 35, w, 21, { c = { 130, 132, 158 }, a = 90, r = 4, line = 1, layer = 2, click = id })
            end
            UI.text(id .. 't', name, x, 35, w, 21, { size = 11.5, font = 'title', align = 'center', c = UI.WHITE, click = id })
            x = x + w + gap
        end
        -- the card
        local shown = math.min(PAGE, #list)
        local head = sub and 26 or 6
        UI.begin(34, 36 + 69)
        local H = head + shown * ROW + 34
        UI.card(W, H)
        if sub then UI.text('sub', '‹  ' .. sub.title, 16, 4, W - 32, 22, { size = 12.5, font = 'title', c = UI.CYAN, click = 'back' }) end
        for i = top, top + shown - 1 do drawRow(i, true, list[i], head + (i - top) * ROW) end
        if #list > PAGE then
            local track = shown * ROW - 6
            local h = math.max(16, track * shown / #list)
            UI.rect('sbt', W - 6, head + 3, 2.5, track, { c = UI.WHITE, a = 28, r = 1.2, layer = 2 })
            UI.rect('sb', W - 6, head + 3 + (track - h) * (top - 1) / (#list - shown), 2.5, h, { c = UI.CYAN, c2 = UI.PINK, down = true, r = 1.2, layer = 3 })
        end
        UI.text('count', ('%d / %d'):format(row, #list), 14, H - 25, 70, 16, { size = 12, c = { 110, 200, 232 } })
        local word = sub and 'BACK' or 'CLOSE'
        local function wide(key) return math.max(15, UI.width(key, 9.5, 'title') + 9) + 5.5 end
        local at = W - 16 - UI.width(word, 10.5, 'title') - wide(k.back[1])
        UI.key('back', k.back, word, at, H - 25, true, 'back')
        UI.key('ok', k.ok, 'OK', at - 15 - UI.width('OK', 10.5, 'title') - wide(k.ok[1]), H - 25, false, 'ok')
    end
    if place then
        local p = GetEntityCoords(PlayerPedId())
        UI.begin(0, 0)
        UI.layer = 6
        local text = p and ('X %.2f   Y %.2f   Z %.2f   H %.2f'):format(p.x, p.y, p.z, GetEntityHeading(PlayerPedId()) or 0) or 'No position yet'
        local w = UI.width(text, 13) + 20
        UI.rect('place', (UI.wide() - w) / 2, 10, w, 22, { c = { 22, 24, 50 }, a = 215, r = 5 })
        UI.text('placet', text, (UI.wide() - w) / 2, 10, w, 22, { size = 13, align = 'center' })
        UI.layer = 10
    end
    UI.flush()
end

local function close()
    if not open then return end
    open, sub = false, nil
    SetKeyboardCapture(false)
    render()
end

local function back()
    if not sub then return close() end
    row, top, sub = sub.back, 1, sub.under
end

RegisterNetEvent('VIMPAdmin:opened', function(r, list)
    staff, players = tonumber(r) or 0, type(list) == 'table' and list or {}
    if staff <= 0 then
        open = false
        return say('Admin', 'Not staff on this server.')
    end
    if not open then
        if IsTextInputOpen() or (IsPauseMenuOpen and IsPauseMenuOpen()) then return end
        if not SetKeyboardCapture(true) then return end
        open, row, top, sub = true, 1, 1, nil
        if SetFlightSpeed then SetFlightSpeed(SPEEDS[speed]) end
    end
    render()
end)

RegisterCommand('vimpadmin', function()
    if open then return close() end
    TriggerServerEvent('VIMPAdmin:open')
end)
RegisterKeyMapping('vimpadmin', 'Staff menu', 'keyboard', 'F1')

local function turnTab(to)
    tab, row, top, sub = (to - 1) % #TABS + 1, 1, 1, nil
    if TABS[tab] == 'PLAYERS' then TriggerServerEvent('VIMPAdmin:open') end   -- who is here now
end
local function choose(list)
    local r = list[row]
    if not r then return end
    if r.run then r.run() elseif r.turn then r.turn(1) end
end

AddEventHandler('onKeyDown', function(key)
    if not open then return end
    if key == 'WHEELUP' or key == 'WHEELDOWN' then
        local count, delta = #rows(), key == 'WHEELUP' and -3 or 3
        row = math.max(1, math.min(count, row + delta))
        top = math.max(1, math.min(count - PAGE + 1, top + delta))
        return render()
    end
    local list = rows()
    if key == 'UP' then row = row > 1 and row - 1 or #list
    elseif key == 'DOWN' then row = row < #list and row + 1 or 1
    elseif key == 'PAGEUP' then row = math.max(1, row - PAGE)
    elseif key == 'PAGEDOWN' then row = math.min(#list, row + PAGE)
    elseif key == 'Q' then turnTab(tab - 1)
    elseif key == 'E' then turnTab(tab + 1)
    elseif key == 'LEFT' or key == 'RIGHT' then
        local r = list[row]
        if r and r.turn then r.turn(key == 'LEFT' and -1 or 1)
        elseif not sub then turnTab(tab + (key == 'LEFT' and -1 or 1)) end
    elseif key == 'RETURN' then choose(list)
    elseif key == 'ESCAPE' then back()
    elseif key == 'BACK' then if sub then back() end
    elseif key == 'LOST' or key == 'F1' then return close()
    elseif key == 'F2' then close() ExecuteCommand('vimpconsole') return
    end
    render()
end)

AddEventHandler('onOverlayClick', function(id)
    if not open then return end
    local t, n = tonumber(id:match('^tab(%d+)$') or ''), tonumber(id:match('^row(%d+)$') or '')
    local side, at = id:match('^(%a+)(%d+)$')
    local list = rows()
    if t then turnTab(t)
    elseif id == 'prev' then turnTab(tab - 1)
    elseif id == 'next' then turnTab(tab + 1)
    elseif id == 'back' then back()
    elseif id == 'ok' then choose(list)
    elseif n and list[n] then row = n choose(list)
    elseif (side == 'left' or side == 'right') and list[tonumber(at)] then
        row = tonumber(at)
        list[row].turn(side == 'left' and -1 or 1)
    end
    render()
end)
AddEventHandler('onOverlayHover', function(id)
    local n = open and id and tonumber(id:match('^row(%d+)$') or id:match('^left(%d+)$') or id:match('^right(%d+)$') or '')
    if n and n ~= row then row = n render() end
end)

-- What changes by itself: the position, and whether the flight still goes on.
CreateThread(function()
    while true do
        Wait(250)
        if place or open and not sub and TABS[tab] == 'SELF' then render() end
    end
end)

-- The members of the staff who made themselves invisible, for this game to hide them. Again every second:
-- a character that comes near is made anew.
local unseen = {}
RegisterNetEvent('VIMPAdmin:unseen', function(list)
    local now, before = {}, unseen
    for _, id in ipairs(type(list) == 'table' and list or {}) do now[id] = true end
    unseen = now
    for id in pairs(before) do
        if not now[id] then SetEntityVisible(GetPlayerPed(id), true) end
    end
    if before[PlayerId()] and not now[PlayerId()] then invisible = false end
    TriggerEvent('VIMPMaps:hiddenPlayers', list)
end)
CreateThread(function()
    TriggerServerEvent('VIMPAdmin:unseen')
    while true do
        Wait(1000)
        for id in pairs(unseen) do
            local ped = GetPlayerPed(id)
            if ped ~= 0 then SetEntityVisible(ped, false) end
        end
    end
end)

-- The single lower console. Command replies remain local, history comes from the admin-only feed.
local audit, draft, offset = {}, '', 0
-- Network debug (VI Launcher, Settings > Advanced): its lines and the replies share one list, newest last.
local net = GetNetworkDebug and GetNetworkDebug()
local seen = {}   -- the server's lines already in it
local function addLine(text, keep)
    local list = net or lines
    list[#list + 1] = text
    while #list > (net and 400 or keep) do table.remove(list, 1) end
end
local function showConsole()
    local lines = net or lines
    local visible = typing or GetGameTimer() < shownUntil
    local text = {}
    if visible then
        local count = #audit + #lines
        offset = math.min(offset, math.max(0, count - 10))
        for i = math.max(1, count - offset - 9), count - offset do
            text[#text+1] = audit[i] or lines[i - #audit]
        end
        if typing then text[#text+1] = '> ' .. draft .. '|' end
    end
    for i = 1, 11 do
        local id = 'console' .. i
        if text[i] then
            SetOverlayText(id, text[i], .025, .952 - (#text-i+1)*.025, {
                width=.61, height=.025, size=.016, layer=44, background=192,
                backgroundColor={10,13,24}, color=i==#text and typing and {94,235,255} or {225,230,242}
            })
        else RemoveOverlayText(id) end
    end
end
RegisterNetEvent('VIMPAdmin:history', function(history)
    if type(history) ~= 'table' then return end
    if net then
        -- One list with the network's lines, in the order they come; each of the server's once.
        local now, before = {}, seen
        for _, text in ipairs(history) do
            now[text] = true
            if not before[text] then addLine('[server] ' .. text) end
        end
        seen = now
    else audit = history end
    showConsole()
end)
local historySession = 0
local function refreshHistory(session)
    if not typing or session ~= historySession then return end
    TriggerServerEvent('VIMPAdmin:audit')
    SetTimeout(2500, function() refreshHistory(session) end)
end
RegisterNetEvent('VIMPAdmin:line', function(text)
    for part in tostring(text):gmatch('[^\n]+') do
        addLine(part, 4)
    end
    -- The console shows only once F2 was pressed (user 2026-12-18): what the F1 menu did is told in a message.
    if not typing and GetGameTimer() >= shownUntil then return say('Staff', tostring(text)) end
    offset = 0
    shownUntil = GetGameTimer() + 12000
    showConsole()
    SetTimeout(12100, showConsole)
end)

if net then
    CreateThread(function()
        while true do
            Wait(250)
            local new = GetNetworkDebug() or {}
            for _, text in ipairs(new) do addLine(text) end
            if #new > 0 and typing then
                -- Scrolled up: what is being read stays in place.
                if offset > 0 then offset = offset + #new end
                showConsole()
            end
        end
    end)
end

RegisterCommand('vimpconsole', function()
    if typing or open or IsTextInputOpen() then return end
    typing, offset = true, 0
    local started = OpenTextInput({ maxLength = 300,
        draw = function(value) draft = value showConsole() end,
        key = function(key, value)
            if key == 'UP' then offset = offset + 5 elseif key == 'DOWN' then offset = math.max(0, offset - 5) end
            return value
        end
    }, function(line)
        typing = false
        while #lines > 3 do table.remove(lines, 1) end
        if line and line:match('%S') then
            local cmd = line:match('^%s*/?(%S+)')
            if cmd == 'clear' then
                lines, audit = {}, {}
                if net then net = {} end
            elseif cmd == 'fly' and ToggleFlight then
                if not ToggleFlight() then addLine('Fly mode: admins only, on foot.', 4) end
            else
                addLine('> ' .. line, 4)
                TriggerServerEvent('VIMPAdmin:console', line)
            end
            shownUntil = GetGameTimer() + 12000
            SetTimeout(12100, showConsole)
        end
        showConsole()
    end)
    historySession = historySession + 1
    if started then refreshHistory(historySession) else typing = false showConsole() end
end)
RegisterKeyMapping('vimpconsole', 'Staff console', 'keyboard', 'F2')
