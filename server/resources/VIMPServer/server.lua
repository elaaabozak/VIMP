-- VIMP example resource (server side). The functions: see resources\README.md.

local function say(target, author, text)
    TriggerClientEvent('chat:addMessage', target, { args = { author, text } })
end

AddEventHandler('playerJoining', function()
    local src = source
    if Config.Welcome ~= '' then
        say(src, 'Server', (Config.Welcome:gsub('{name}', GetPlayerName(src) or '?')))
    end
end)

AddEventHandler('playerDropped', function(reason)
    print(('%s left (%s)'):format(GetPlayerName(source) or source, reason))
end)

AddEventHandler('chatMessage', function(src, name, message)
    local lower = message:lower()
    for _, word in ipairs(Config.BlockedWords) do
        if lower:find(word:lower(), 1, true) then
            CancelEvent()
            say(src, 'Server', 'Message not sent: it contains a blocked word.')
            return
        end
    end
end)

-- /players: who is on the server, and who is in the game.
RegisterCommand('players', function(src)
    local list = {}
    for _, id in ipairs(GetPlayers()) do
        local x = GetPlayerPosition(id)
        list[#list + 1] = ('%s [%s]%s'):format(GetPlayerName(id), id, x and ' (in game)' or '')
    end
    say(src, 'Players', #list .. ': ' .. table.concat(list, ', '))
end)

-- /me <action>: "* Name waves".
RegisterCommand('me', function(src, args)
    if #args == 0 then return say(src, 'Server', 'Usage: /me <action>') end
    say(-1, '* ' .. GetPlayerName(src), table.concat(args, ' '))
end)

-- /roll [sides]: a die for everyone to see.
RegisterCommand('roll', function(src, args)
    local sides = math.max(2, math.min(1000, tonumber(args[1]) or 6))
    say(-1, GetPlayerName(src), ('rolls %d (1-%d)'):format(math.random(1, sides), sides))
end)

-- /pos: where you are in the game (VIMP's GetPlayerPosition).
RegisterCommand('pos', function(src)
    local x, y, z = GetPlayerPosition(src)
    if not x then return say(src, 'Server', 'You are not in the game yet.') end
    say(src, 'Server', ('x %.1f  y %.1f  z %.1f'):format(x, y, z))
end)

-- The stamina settings, for VIMPHealth in each game (asked once the player is in the world).
RegisterNetEvent('VIMPServer:stamina', function()
    TriggerClientEvent('VIMPServer:stamina', source, {
        on = Config.Stamina,
    })
end)

-- From the server console only: announce <text>.
RegisterCommand('announce', function(src, args)
    say(-1, 'Announcement', table.concat(args, ' '))
end, true)

if Config.AnnounceEveryMinutes > 0 then
    CreateThread(function()
        while true do
            Wait(Config.AnnounceEveryMinutes * 60000)
            say(-1, 'Server', Config.Announce)
        end
    end)
end

-- The server's name and how many players are on it, for VIMP's pause menu (top right and SESSION tab).
-- What the pause menu shows: name, players, max, the description (sv_projectDesc) and the Discord ids of the
-- players here (comma separated, the FRIENDS tab marks the friends who are on this server).
local function serverInfo(target)
    local ids = {}
    for _, p in ipairs(GetPlayers()) do
        local d = GetPlayerIdentifierByType and GetPlayerIdentifierByType(p, 'discord')
        if d and d ~= '' then ids[#ids + 1] = (d:gsub('^discord:', '')) end
    end
    TriggerClientEvent('VIMP:serverInfo', target, GetConvar('sv_hostname', 'VIMP server'), #GetPlayers(), GetConvarInt('sv_maxclients', 0),
        GetConvar('sv_projectDesc', ''), table.concat(ids, ','))
end
AddEventHandler('playerJoining', function() serverInfo(-1) end)
AddEventHandler('playerDropped', function() SetTimeout(500, function() serverInfo(-1) end) end)
CreateThread(function()
    while true do
        Wait(10000)
        serverInfo(-1)
    end
end)

math.randomseed(os.time())
print('VIMPServer resource started on ' .. GetConvar('sv_hostname', 'VIMP server'))
