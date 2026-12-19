-- VIMP staff tools, on the server: the F1 menu and the F2 console of each game ask here, and only the staff
-- (server.cfg admins = / moderators =) are answered. Moderators: go to and bring only. Everything is logged.

local function role(src) return IsPlayerStaff and IsPlayerStaff(src) or false end   -- 2 admin, 1 moderator

local function reply(src, text) TriggerClientEvent('VIMPAdmin:line', src, text) end

local function name(id) return GetPlayerName(id) or ('#' .. tostring(id)) end

-- A player by id or by (part of) a name; nil when none or more than one.
local function find(what)
    if not what or what == '' then return nil end
    local n = tonumber(what)
    if n and GetPlayerName(n) then return n end
    local found
    for _, id in ipairs(GetPlayers()) do
        if (GetPlayerName(id) or ''):lower():find(what:lower(), 1, true) then
            if found then return nil end
            found = tonumber(id)
        end
    end
    return found
end

local function coords(id)
    local c = GetPlayerCoords(id)
    if c and c.x then return c.x, c.y, c.z end
    return GetPlayerPosition(id)
end

local function list()
    local out = {}
    for _, id in ipairs(GetPlayers()) do
        out[#out + 1] = { id = tonumber(id), name = GetPlayerName(id) or '?', staff = role(id) or 0, inGame = coords(id) ~= nil }
    end
    table.sort(out, function(a, b) return a.id < b.id end)
    return out
end

local HELP = '/players  /tp <id|name>  /bring <id|name>  /heal [id]  /revive [id]  /kill <id>  /freeze <id>  /unfreeze <id>  ' ..
    '/car <model>  /pos  /fly  /god  /invisible  /visible  /time <hour>  /weather <name|shared>  /say <text>  /kick <id> [why]  /ban <id> [why]  /bans  /unban <Discord id|IP>  /clear'

-- The staff who are invisible: each game hides them (client/admin.lua).
local unseen = {}
local function tellUnseen(target)
    local ids = {}
    for id in pairs(unseen) do ids[#ids + 1] = id end
    TriggerClientEvent('VIMPAdmin:unseen', target, ids)
end
RegisterNetEvent('VIMPAdmin:unseen', function() tellUnseen(source) end)
AddEventHandler('playerDropped', function()
    local id = tonumber(source)
    if id and unseen[id] then unseen[id] = nil tellUnseen(-1) end
end)

-- What a staff member asked: from the menu (action, target, value) or the console (a line).
local function run(src, cmd, args)
    local r = role(src)
    if not r then return reply(src, 'Not staff on this server.') end
    local target = args[1] and find(args[1])
    local rest = table.concat(args, ' ', 2)
    if cmd == 'help' then return reply(src, HELP) end
    if cmd == 'players' then
        local all = list()
        local parts = {}
        for _, p in ipairs(all) do parts[#parts + 1] = ('[%d] %s%s'):format(p.id, p.name, p.inGame and '' or ' (lobby)') end
        return reply(src, #all .. ' players: ' .. table.concat(parts, ', '))
    end
    if cmd == 'pos' then
        local x, y, z = coords(src)
        return reply(src, x and ('x %.2f  y %.2f  z %.2f'):format(x, y, z) or 'You are not in the game yet.')
    end
    if cmd == 'tp' or cmd == 'goto' or cmd == 'bring' then
        if not target then return reply(src, 'No such player (or more than one): ' .. tostring(args[1])) end
        local from, to = target, src
        if cmd ~= 'bring' then from, to = src, target end
        local x, y, z = coords(to)
        if not x then return reply(src, name(to) .. ' is not in the game.') end
        SetPlayerCoords(from, x + 1.5, y, z)
        print(('%s (staff): %s %s'):format(name(src), cmd, name(target)))
        return reply(src, (cmd == 'bring' and 'Brought ' or 'Teleported to ') .. name(target))
    end
    if r < 2 then return reply(src, cmd .. ' is for admins on this server (moderators: tp and bring).') end
    print(('%s (admin): %s %s'):format(name(src), cmd, table.concat(args, ' ')))
    local who = target or (args[1] == nil and src) or nil
    if cmd == 'heal' or cmd == 'revive' or cmd == 'kill' or cmd == 'freeze' or cmd == 'unfreeze' or cmd == 'god' or cmd == 'ungod' then
        if not who then return reply(src, 'No such player: ' .. tostring(args[1])) end
        if cmd == 'heal' then SetPlayerHealth(who, 200)
        elseif cmd == 'revive' then RevivePlayer(who)
        elseif cmd == 'kill' then KillPlayer(who)
        elseif cmd == 'freeze' or cmd == 'unfreeze' then FreezePlayer(who, cmd == 'freeze')
        else SetPlayerInvincible(who, cmd == 'god') end
        return reply(src, ('%s: %s'):format(cmd, name(who)))
    end
    if cmd == 'invisible' or cmd == 'visible' then
        unseen[tonumber(src)] = cmd == 'invisible' or nil
        tellUnseen(-1)
        return reply(src, cmd == 'invisible' and 'You are invisible.' or 'You are visible.')
    end
    if cmd == 'car' then
        if not args[1] then return reply(src, 'Usage: /car <model>') end
        local x, y, z = coords(src)
        if not x then return reply(src, 'You are not in the game yet.') end
        local car = CreateVehicle(args[1], x + 4.0, y, z + 0.5, 0.0)
        return reply(src, car ~= 0 and ('Vehicle made: ' .. args[1]) or ('Unknown vehicle: ' .. args[1]))
    end
    if cmd == 'time' then
        local h, m = (args[1] or ''):match('^(%d+):?(%d*)$')
        if not h then return reply(src, 'Usage: /time <hour>[:minutes]') end
        SetServerTime(tonumber(h) % 24, tonumber(m) or 0)
        return reply(src, ('Time: %02d:%02d'):format(tonumber(h) % 24, tonumber(m) or 0))
    end
    if cmd == 'weather' then
        if not args[1] then return reply(src, 'Weather: ' .. tostring(GetServerWeather and GetServerWeather())) end
        SetServerWeather(args[1])
        return reply(src, 'Weather: ' .. args[1])
    end
    if cmd == 'say' or cmd == 'announce' then
        local text = table.concat(args, ' ')
        if text == '' then return end
        NotifyPlayer(-1, 'Announcement', text)
        return reply(src, 'Announced.')
    end
    if cmd == 'kick' or cmd == 'ban' then
        if not target then return reply(src, 'No such player (or more than one): ' .. tostring(args[1])) end
        if target == src then return reply(src, 'Not yourself.') end
        ExecuteCommand(('%s %d %s'):format(cmd, target, rest))
        return reply(src, ('%s: %s %s'):format(cmd == 'ban' and 'Banned' or 'Kicked', name(target), rest))
    end
    if cmd == 'unban' then
        if not args[1] then return reply(src, 'Usage: /unban <Discord id or IP>') end
        ExecuteCommand('unban ' .. args[1])
        return reply(src, 'Unbanned (if listed): ' .. args[1])
    end
    if cmd == 'bans' then
        ExecuteCommand('bans')
        return reply(src, 'The ban list is in the server console.')
    end
    reply(src, 'Unknown command: /' .. cmd .. '  (/help)')
end

-- The console: one line, "/cmd args".
RegisterNetEvent('VIMPAdmin:console', function(line)
    if type(line) ~= 'string' or #line > 300 then return end
    local words = {}
    for w in line:gmatch('%S+') do words[#words + 1] = w end
    local cmd = table.remove(words, 1)
    if not cmd then return end
    run(source, cmd:gsub('^/', ''):lower(), words)
end)

-- The menu: an action and its arguments.
RegisterNetEvent('VIMPAdmin:do', function(cmd, ...)
    if type(cmd) ~= 'string' or #cmd > 20 then return end
    local args = {}
    for i, v in ipairs({ ... }) do args[i] = tostring(v):sub(1, 200) end
    run(source, cmd, args)
end)

-- Who the game is (0 not staff, 1 moderator, 2 admin), and the players, for the menu.
RegisterNetEvent('VIMPAdmin:open', function()
    local src = source
    TriggerClientEvent('VIMPAdmin:opened', src, role(src) or 0, role(src) and list() or {})
end)
