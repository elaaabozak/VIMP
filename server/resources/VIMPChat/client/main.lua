-- VIMP chat, in each player's game. The server's chat:addMessage / chatMessage events and the players'
-- lines show here, in a card on the right of the screen (client/ui.lua draws it); T opens the input (Config.OpenKey).

local lines = {}         -- the last lines shown: { text = '...', color = { r, g, b } }
local lastActive = 0     -- when the last line came (GetGameTimer), for the fade
local typing = false

local WHITE = { 255, 255, 255 }
local NOTICE = { 200, 190, 215 }

-- Text cut into lines as wide as the chat (UTF-8), at spaces; `indent`: what the first line leaves for the author.
local function wrap(text, indent)
    local out, line = {}, ''
    local full = Config.Width - 24
    for word in text:gmatch('%S+') do
        while UI.width(word, Config.TextSize) > full do   -- a word longer than a line
            local n = utf8.len(word) or #word
            while n > 1 and UI.width(word:sub(1, (utf8.offset(word, n) or #word + 1) - 1), Config.TextSize) > full do n = n - 1 end
            local cut = (utf8.offset(word, n) or 2) - 1
            if line ~= '' then out[#out + 1] = line line = '' end
            out[#out + 1], word = word:sub(1, cut), word:sub(cut + 1)
        end
        local with = line == '' and word or line .. ' ' .. word
        local room = full - (#out == 0 and indent or 0)
        if line ~= '' and UI.width(with, Config.TextSize) > room then
            out[#out + 1], line = line, word
        else line = with end
    end
    out[#out + 1] = line
    return out
end

local typed, sent, back = '', {}, 0     -- the text being typed, those sent before, and which of them shows
local suggestions = {}                  -- '/name' -> help
local function matching()
    local out = {}
    local name = typed:match('^(/%S*)$')
    if not name then return out end
    for k, help in pairs(suggestions) do
        if k:sub(1, #name) == name:lower() then out[#out + 1] = { k, help } end
    end
    table.sort(out, function(a, b) return a[1] < b[1] end)
    return out
end

local function render()
    local alpha = 255
    if not typing then
        local idle = GetGameTimer() - lastActive
        local fade = Config.FadeSeconds * 1000
        if lastActive == 0 or idle >= fade + 1000 then alpha = 0
        elseif idle > fade then alpha = math.floor(255 * (1 - (idle - fade) / 1000)) end
    end
    local rh = Config.TextSize * 1.5
    local shown = math.min(Config.MaxLines, #lines)
    if alpha > 0 and (shown > 0 or typing) then
        UI.layer = 2
        UI.begin()
        UI.ox = Config.Side == 'left' and 34 or UI.wide() - Config.Width - 22
        UI.oy = Config.Y * UI.T
        local W = Config.Width
        local H = 27 + math.max(1, shown) * rh + 10
        local function a(v) return math.floor(v * alpha / 255) end
        if Config.Background > 0 then
            UI.rect('card', 0, 0, W, H, { c = { 22, 24, 50 }, c2 = { 31, 32, 52 }, down = true, a = a(Config.Background), r = 8, layer = 0 })
            UI.rect('edge', 0, 0, W, H, { c = UI.CYAN, c2 = UI.PINK, a = a(150), r = 8, line = 1.2, layer = 1 })
        end
        UI.text('head', 'CHAT', 12, 5, 80, 20, { size = 14, font = 'title', c = UI.WHITE, a = alpha })
        local key = GetKeyForCommand('openchat')
        if key and key ~= '' and not typing then
            local w = math.max(15, UI.width(key, 9.5, 'title') + 9)
            UI.rect('key', W - 12 - w, 8, w, 14, { c = UI.CYAN, a = alpha, r = 3, layer = 2 })
            UI.text('keyt', key, W - 12 - w, 8, w, 14, { size = 9.5, font = 'title', align = 'center', c = UI.DARK, a = alpha })
        end
        for slot = 1, shown do
            local line = lines[#lines - shown + slot]
            local y, x = 27 + (slot - 1) * rh, 12
            if line.author then
                local w = UI.width(line.author .. ':', Config.TextSize) + 5
                UI.text('who' .. slot, line.author .. ':', x, y, w + 4, rh, { size = Config.TextSize, c = UI.PINK, a = alpha })
                x = x + w
            end
            UI.text('line' .. slot, line.text, x, y, W - x - 6, rh, { size = Config.TextSize, c = line.color, a = alpha })
        end
        if typing then
            local y = H + 7
            UI.rect('in', 0, y, W, 26, { c = { 22, 24, 50 }, a = 238, r = 6, layer = 0 })
            UI.rect('ino', 0, y, W, 26, { c = UI.CYAN, c2 = UI.PINK, r = 6, line = 1.6, layer = 1 })
            local text = typed
            while UI.width(text .. '|', Config.TextSize) > W - 24 do text = text:sub((utf8.offset(text, 2) or 2)) end   -- its end shows
            if typed == '' then UI.text('int', Config.Prompt, 12, y, W - 24, 26, { size = Config.TextSize, c = UI.DIM })
            else UI.text('int', text .. '|', 12, y, W - 16, 26, { size = Config.TextSize, c = UI.WHITE }) end
            local found = matching()
            local n = math.min(6, #found)
            if n > 0 then
                y = y + 32
                UI.rect('sug', 0, y, W, n * 20 + 8, { c = { 22, 24, 50 }, a = 232, r = 6, layer = 0 })
                for i = 1, n do
                    local w = UI.width(found[i][1], 12.5) + 10
                    UI.text('sugn' .. i, found[i][1], 12, y + 4 + (i - 1) * 20, w, 20, { size = 12.5, c = i == 1 and UI.CYAN or UI.WHITE })
                    UI.text('sugh' .. i, found[i][2], 12 + w, y + 4 + (i - 1) * 20, W - w - 18, 20, { size = 11.5, c = UI.DIM })
                end
            end
        end
    end
    UI.flush()
end

-- A line in the chat: author (nil for a notice), text, colour.
local function addLine(author, text, color)
    text = tostring(text or ''):gsub('%^%d', '')
    if author == '' or author == '*' then author = nil end
    author = author and tostring(author):gsub('%^%d', ''):sub(1, 40) or nil
    for i, part in ipairs(wrap(text, author and UI.width(author .. ':', Config.TextSize) + 5 or 0)) do
        lines[#lines + 1] = { author = i == 1 and author or nil, text = part, color = color or (author and WHITE or NOTICE) }
    end
    while #lines > 100 do table.remove(lines, 1) end
    lastActive = GetGameTimer()
    render()
end

local function colorOf(c)
    if type(c) == 'table' and tonumber(c[1]) then return { tonumber(c[1]), tonumber(c[2]) or 255, tonumber(c[3]) or 255 } end
    return nil
end

-- chat:addMessage({ args = { author, text }, color = { r, g, b } }) or a string, from the server or a script.
RegisterNetEvent('chat:addMessage', function(msg)
    if type(msg) == 'string' then msg = { args = { msg } } end
    if type(msg) ~= 'table' then return end
    local args = msg.args or {}
    if #args >= 2 then
        local rest = {}
        for i = 2, #args do rest[#rest + 1] = tostring(args[i]) end
        addLine(tostring(args[1]), table.concat(rest, ' '), colorOf(msg.color))
    elseif #args == 1 then
        addLine(nil, args[1], colorOf(msg.color))
    elseif msg.message or msg.text then
        addLine(nil, msg.message or msg.text, colorOf(msg.color))
    end
end)

-- The older form: chatMessage(author, { r, g, b }, text).
RegisterNetEvent('chatMessage', function(author, color, text)
    addLine(author, text, colorOf(color))
end)

RegisterNetEvent('chat:clear', function()
    lines = {}
    render()
end)

-- T: the input line under the chat. Enter sends, Esc cancels, Up / Down: the lines sent before, Tab completes
-- the command.
RegisterCommand('openchat', function()
    if typing or IsTextInputOpen() then return end
    typed, back = '', 0
    local ok = OpenTextInput({
        maxLength = Config.MaxLength,
        draw = function(text) typed = text typing = true render() end,
        key = function(key, text)
            if key == 'TAB' then
                local found = matching()
                return found[1] and found[1][1] .. ' ' or text
            end
            back = math.max(0, math.min(#sent, back + (key == 'UP' and 1 or -1)))
            return back > 0 and sent[#sent + 1 - back] or ''
        end,
    }, function(text)
        typing, typed = false, ''
        lastActive = GetGameTimer()
        render()
        if not text then return end
        text = (text:gsub('^%s+', ''):gsub('%s+$', ''))
        if text == '' then return end
        sent[#sent + 1] = text
        if #sent > 30 then table.remove(sent, 1) end
        -- "/name ...": a command of this game's scripts first, else the server's.
        if text:sub(1, 1) == '/' and ExecuteCommand(text:sub(2)) then return end
        TriggerServerEvent('_chat:messageEntered', GetPlayerName(PlayerId()), { 255, 255, 255 }, text)
    end)
    if not ok then typing = false end
end)
RegisterKeyMapping('openchat', 'Open the chat', 'keyboard', Config.OpenKey)

-- /clearchat: empties this player's chat.
RegisterCommand('clearchat', function()
    lines = {}
    render()
end)

-- Command suggestions: as the player types "/ki", the input shows /kill and its help (Tab completes, Up /
-- Down choose). The server's commands come from VIMPChat on the server; this game's own commands are
-- added by VIMP itself. chat:addSuggestion(name, help) adds one, as other mods do.

local function addSuggestion(name, help)
    if type(name) ~= 'string' or name == '' then return end
    if name:sub(1, 1) ~= '/' then name = '/' .. name end
    suggestions[name:lower()] = type(help) == 'string' and help or (suggestions[name:lower()] or '')
end

RegisterNetEvent('VIMPChat:commands', function(list)
    for _, c in ipairs(list or {}) do addSuggestion(c.name, c.help) end
end)

AddEventHandler('chat:addSuggestion', function(name, help)
    addSuggestion(name, help)
end)

AddEventHandler('chat:removeSuggestion', function(name)
    if type(name) ~= 'string' then return end
    if name:sub(1, 1) ~= '/' then name = '/' .. name end
    suggestions[name:lower()] = nil
end)

CreateThread(function()
    for name, help in pairs(Config.CommandHelp or {}) do addSuggestion(name, help) end
    -- the server's list, once in the game and again a little later (resources started after this one)
    for _, wait in ipairs({ 2000, 20000 }) do
        Wait(wait)
        TriggerServerEvent('VIMPChat:commands')
    end
end)

-- The fade.
CreateThread(function()
    while true do
        Wait(100)
        render()
    end
end)
