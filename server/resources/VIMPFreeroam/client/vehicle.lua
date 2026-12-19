local Config = Config.Vehicle
if not Config.Enabled then return end

-- VIMP vehicle, in each player's game: the menu for the vehicle you are in (F5 or /vehicle), /repair and
-- /dirt <0-15>. A card on the right, drawn with client/ui.lua; keyboard, mouse and controller. Each action is asked of the server first (Config.Allowed, the repair cooldown).
local open, screen = false, 'main'   -- 'main' or 'parts'
local row, partRow = 1, 1
local first, limit = 1, 10
local dirt = 0
local preset = 1                     -- index in presets(): 1 is the vehicle's own
local original                       -- the look when the menu opened: { preset, items }

local function notify(text)
    if ShowNotification then ShowNotification('VEHICLE', text) else print(text) end
end

local function inVehicle()
    return GetOwnVehicleLook and GetOwnVehicleLook() ~= nil
end

local function presets()
    local list = { { label = 'Its own', preset = original and original.preset or 0 } }
    for _, p in ipairs(Config.Presets) do list[#list + 1] = p end
    return list
end

local function hasItem(hash)
    local _, items = GetOwnVehicleLook()
    for _, i in ipairs(items or {}) do if i == hash then return true end end
    return false
end

local function hashOf(v)
    if type(v) == 'number' then return v end
    if type(v) == 'string' and v:match('^0[xX]') then return tonumber(v:sub(3), 16) end
    return GetHashKey(v)
end

local W, PAD, ROW = 313, 17, 34          -- the card's width, its margin, a row's height, in units (client/ui.lua)
local function drawRow(i, y, label, value, n, count, focus)
    local id = 'row' .. i
    if focus then UI.focus(id, PAD - 8, y + 1, W - 2 * PAD + 16, ROW - 2, id)
    else UI.rect(id, PAD - 8, y + 1, W - 2 * PAD + 16, ROW - 2, { c = UI.DARK, a = 0, layer = 1, click = id }) end
    UI.text(id .. 'l', label, PAD, y, 150, ROW, { size = 14, click = id })
    local right = W - PAD
    if count and count > 1 then
        UI.text(id .. 'r', '›', right - 11, y - 1.5, 13, ROW, { size = 21, align = 'center', c = UI.CYAN, layer = 5, click = 'right' .. i })
        UI.text(id .. 'a', '‹', right - 30, y - 1.5, 13, ROW, { size = 21, align = 'center', c = UI.CYAN, layer = 5, click = 'left' .. i })
        UI.text(id .. 'n', ('%d / %d'):format(n, count), right - 82, y, 46, ROW, { size = 12.3, align = 'right', c = UI.DIM, click = id })
        right = right - 88
    end
    UI.text(id .. 'v', value or '', right - 110, y, 110, ROW, { size = 13.5, align = 'right', click = id })
    UI.line('line' .. i, PAD, y + ROW - 0.5, W - 2 * PAD)
end

-- The main rows: { key, label, value, n, count }.
local indicator = 0
local signals = { 'Off', 'Left', 'Right', 'Hazards' }
local function mainRows()
    local p = presets()
    local rows = {
        { 'repair', 'Repair', '' },
        { 'clean', 'Clean', '' },
        { 'signal', 'Indicators', signals[indicator + 1], indicator + 1, 4 },
        { 'dirt', 'Dirt', tostring(dirt), dirt + 1, 16 },
    }
    if #p > 1 then rows[#rows + 1] = { 'preset', 'Paint and look', p[preset] and p[preset].label or '-', preset, #p } end
    if #Config.Items > 0 then rows[#rows + 1] = { 'parts', 'Parts', ('%d'):format(#Config.Items) } end
    rows[#rows + 1] = { 'copy', 'Show my look', 'log' }
    return rows
end

local function render()
    if open then
        UI.begin()
        UI.ox, UI.oy = math.min(Config.X * UI.wide(), UI.wide() - W - 12), Config.Y * UI.T
        local list = {}
        if screen == 'main' then list = mainRows()
        else
            for _, it in ipairs(Config.Items) do list[#list + 1] = { it.item, it.label or tostring(it.item), hasItem(hashOf(it.item)) and 'On' or 'Off' } end
        end
        local selected = screen == 'main' and row or partRow
        local shown = math.min(limit, #list)
        first = math.max(1, math.min(first, #list - shown + 1))
        if selected < first then first = selected elseif selected >= first + shown then first = selected - shown + 1 end
        local H = 53 + ROW * shown + 42
        local title = screen == 'main' and 'VEHICLE' or 'PARTS'
        UI.card(W, H)
        UI.text('title', title, PAD, 13, 130, 30, { size = 25, font = 'title', c = UI.WHITE })
        UI.picture('logo', ICONS.vi, PAD + UI.width(title, 25, 'title') + 5, 9, 37)
        for i = first, first + shown - 1 do
            local r = list[i]
            drawRow(i, 53 + (i - first) * ROW, r[2], r[3], r[4], r[5], i == selected)
        end
        if #list > shown then
            local track = shown * ROW
            local h = math.max(12, track * shown / #list)
            UI.rect('sb', W - 6, 53 + (track - h) * (first - 1) / (#list - shown), 3, h, {c = UI.CYAN, c2 = UI.PINK, down = true, layer = 3})
        end
        local k = UI.keys()
        UI.key('ok', k.ok, screen == 'main' and 'SELECT' or 'ON / OFF', PAD, H - 29)
        if screen == 'main' then UI.key('change', k.change, 'CHANGE', PAD + 108, H - 29) end
        local word = screen == 'main' and 'CLOSE' or 'BACK'
        UI.key('back', k.back, word, W - PAD - UI.width(word, 10.5, 'title') - math.max(15, UI.width(k.back[1], 9.5, 'title') + 9) - 5.5, H - 29, true, 'back')
    end
    UI.flush()
end

local function close()
    open = false
    SetKeyboardCapture(false)
    render()
end

local function openMenu()
    if open or IsTextInputOpen() then return end
    if not inVehicle() then return notify('Get in a vehicle first.') end
    if not SetKeyboardCapture(true) then return end
    local p, items = GetOwnVehicleLook()
    original = { preset = p, items = items }
    open, screen, row, preset = true, 'main', 1, 1
    render()
end

local function ask(action, a, b)
    if not inVehicle() then
        notify('Get in a vehicle first.')
        if open then close() end
        return
    end
    TriggerServerEvent('VIMPVehicle:ask', action, a, b)
end

-- The server said yes: done in the game.
RegisterNetEvent('VIMPVehicle:ok', function(action, a, b)
    local ok = false
    if action == 'repair' then ok = RepairOwnVehicle() if ok then SetOwnVehicleDirt(0) end
    elseif action == 'signal' and SetOwnVehicleIndicators then
        ok = SetOwnVehicleIndicators(a)
        if ok then indicator = a end
    elseif action == 'dirt' then ok = SetOwnVehicleDirt(tonumber(a) or 0)
    elseif action == 'preset' then ok = SetOwnVehiclePreset(tonumber(a) or 0)
    elseif action == 'item' then ok = AddOwnVehicleItem(tonumber(a) or 0, b and true or false)
    end
    if not ok then notify('The game refused it (not in a vehicle, or not for this one).')
    elseif action == 'repair' then notify('Repaired.') end
    render()
end)

local function activate(key, d)
    if key == 'repair' then ask('repair')
    elseif key == 'signal' then ask('signal', (indicator + (d or 1)) % 4)
    elseif key == 'clean' then dirt = 0 ask('dirt', 0)
    elseif key == 'dirt' then dirt = (dirt + (d or 1)) % 16 ask('dirt', dirt)
    elseif key == 'preset' then
        local p = presets()
        preset = (preset - 1 + (d or 1)) % #p + 1
        ask('preset', hashOf(p[preset].preset))
    elseif key == 'parts' then screen, partRow = 'parts', 1
    elseif key == 'copy' then
        local pr, items = GetOwnVehicleLook()
        if not pr then return notify('Get in a vehicle first.') end
        local list = {}
        for _, i in ipairs(items or {}) do list[#list + 1] = ('0x%08X'):format(i) end
        print(('vehicle look: preset 0x%08X, items { %s }'):format(pr, table.concat(list, ', ')))
        notify(('Preset 0x%08X, %d parts (written to the log)'):format(pr, #list))
    end
end

local function toggleItem(i)
    local it = Config.Items[i]
    if not it then return end
    local h = hashOf(it.item)
    ask('item', h, not hasItem(h))
end

AddEventHandler('onKeyDown', function(key)
    if not open then return end
    if key == 'WHEELUP' or key == 'WHEELDOWN' then
        local main = screen == 'main'
        local count = main and #mainRows() or #Config.Items
        local delta = key == 'WHEELUP' and -3 or 3
        if count <= limit then delta = delta // 3 end
        local selected = math.max(1, math.min(count, (main and row or partRow) + delta))
        if main then row = selected else partRow = selected end
        first = math.max(1, math.min(count - limit + 1, first + delta))
        return render()
    end
    if key == 'LOST' then return close() end
    if screen == 'main' then
        local rows = mainRows()
        if key == 'UP' then row = row > 1 and row - 1 or #rows
        elseif key == 'DOWN' then row = row < #rows and row + 1 or 1
        elseif (key == 'LEFT' or key == 'RIGHT') and rows[row] and rows[row][5] then activate(rows[row][1], key == 'LEFT' and -1 or 1)
        elseif key == 'RETURN' and rows[row] then activate(rows[row][1], 1)
        elseif key == 'ESCAPE' or key == Config.MenuKey then return close()
        end
    else
        local n = #Config.Items
        if key == 'UP' then partRow = partRow > 1 and partRow - 1 or n
        elseif key == 'DOWN' then partRow = partRow < n and partRow + 1 or 1
        elseif key == 'RETURN' then toggleItem(partRow)
        elseif key == 'BACK' or key == 'ESCAPE' then screen = 'main'
        end
    end
    render()
end)

AddEventHandler('onOverlayClick', function(id)
    if not open then return end
    local n = tonumber(id:match('^row(%d+)$') or '')
    local l, r = tonumber(id:match('^left(%d+)$') or ''), tonumber(id:match('^right(%d+)$') or '')
    if id == 'back' then
        if screen == 'main' then return close() end
        screen = 'main'
    elseif screen == 'main' then
        local rows = mainRows()
        if l or r then row = l or r activate(rows[row][1], l and -1 or 1)
        elseif n and rows[n] then row = n activate(rows[n][1], 1) end
    elseif n then partRow = n toggleItem(n) end
    render()
end)

AddEventHandler('onOverlayHover', function(id)
    if not open or not id then return end
    local n = tonumber(id:match('^row(%d+)$') or id:match('^left(%d+)$') or id:match('^right(%d+)$') or '')
    if not n then return end
    if screen == 'main' and n ~= row then row = n render()
    elseif screen == 'parts' and n ~= partRow then partRow = n render() end
end)

RegisterCommand('vehicle', openMenu)
RegisterKeyMapping('vehicle', 'Vehicle menu', 'keyboard', Config.MenuKey)

RegisterCommand('repair', function() ask('repair') end)

RegisterCommand('dirt', function(_, args)
    local n = tonumber(args[1])
    if not n then return notify('/dirt <0-15>') end
    dirt = math.max(0, math.min(15, math.floor(n)))
    ask('dirt', dirt)
end)

-- Out of the vehicle: the menu closes.
CreateThread(function()
    while true do
        Wait(500)
        if open and not inVehicle() then close() end
    end
end)

AddEventHandler('onClientResourceStop', function(res)
    if res == GetCurrentResourceName() and open then SetKeyboardCapture(false) end
end)
