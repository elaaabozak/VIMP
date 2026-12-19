-- VIMP chat, on the server. What players type in the game reaches the server like the lobby's chat:
-- "/..." runs a RegisterCommand, the rest raises chatMessage (CancelEvent() stops it) and goes to everyone.
-- To show a line: TriggerClientEvent('chat:addMessage', target, { args = { 'Author', 'text' } }) (-1: all).

-- clearchat (server console): empties everyone's chat.
RegisterCommand('clearchat', function()
    TriggerClientEvent('chat:clear', -1)
end, true)

-- The commands players may type, for the chat's suggestions (/ki -> /kill): the ones every player can run,
-- and for the staff the ones they may (IsPlayerStaff). Help texts: Config.CommandHelp.
RegisterNetEvent('VIMPChat:commands', function()
    local src = source
    local list = {}
    for _, c in ipairs(GetRegisteredCommands and GetRegisteredCommands() or {}) do
        if not c.restricted then
            list[#list + 1] = { name = '/' .. c.name, help = Config.CommandHelp and Config.CommandHelp[c.name] or '' }
        end
    end
    TriggerClientEvent('VIMPChat:commands', src, list)
end)

print('chat resource started: players press ' .. Config.OpenKey .. ' in the game to talk')
