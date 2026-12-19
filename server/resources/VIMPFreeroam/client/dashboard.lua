local Config = Config.Dashboard
if not Config or not Config.Enabled then return end

-- The dashboard, in each player's game: in a vehicle, at the bottom right beside the microphone, the engine's
-- condition (green, amber, red) and the fuel left (an icon that empties, the game's own, read by the engine: GetOwnDrive),
-- the speed above them.
local T = 736                                -- the screen's height in the units below, as the microphone's
local GREEN, AMBER, RED = { 70, 200, 110 }, { 255, 184, 84 }, { 255, 84, 84 }
local EMPTY = Config.EmptyAt or 0.015        -- this part of the tank left: empty
local shown, made, last, iconKey = {}, {}, nil, {}

local function draw(speed, engine, fuel)
    local w, h = GetActiveScreenResolution()
    if not w or w <= 0 or not h or h <= 0 then w, h = 1920, 1080 end
    local key = ('%s %s %s %s %s'):format(speed, engine, fuel, w, h)
    if key == last then return end
    last = key
    local ratio, used = w / h, {}
    local function fx(v) return v / T / ratio end
    local function fy(v) return v / T end
    local function rect(id, x, y, s, c, a, line, layer)
        used[id] = true
        SetOverlayRect(id, fx(x), fy(y), fx(s), fy(s), { backgroundColor = c, background = a, radius = fy(s / 2), line = line and fy(line), layer = layer })
    end
    local function text(id, s, x, y, wide, high, size, c, align, font)
        used[id] = true
        SetOverlayText(id, s, fx(x), fy(y), { width = fx(wide), height = fy(high), size = fy(size), color = c, align = align, font = font, layer = 8 })
    end
    -- A picture, put again at its place each time; clip: the part of it shown, as parts of the screen.
    local function picture(id, file, x, y, alpha, clip)
        used[id] = true
        if made[id] then
            SetOverlayImageView(id, fx(x), fy(y), fy(20))
            if clip then SetOverlayClip(id, clip[1], clip[2], clip[3], clip[4]) end
        else
            made[id] = SetOverlayPicture(id, file, fx(x), fy(y), { height = fy(20), layer = 7, alpha = alpha, clip = clip })
        end
        if not made[id] then last = nil iconKey = {} end   -- not decoded yet: again next time
    end
    -- One round icon as the microphone's. The engine: green, amber or red. The fuel: its picture fills from the bottom.
    -- An icon is drawn again only when what it shows changes (colour, fuel level, place, screen): drawn at every
    -- change of the speed, it blinked.
    local function icon(name, x, left)
        local state = left <= Config.Bad and '_bad' or left <= Config.Low and '_low' or ''
        local part = math.max(0, math.min(1, left / 100))
        local key = ('%s %s %s %s %s'):format(state, name == 'fuel' and left or '', x, w, h)
        local ids = name == 'engine' and { 'engineb', 'engineo', 'enginep' }
            or part > 0 and { 'fuelb', 'fuelo', 'fuelp', 'fuelf' .. state } or { 'fuelb', 'fuelo', 'fuelp' }
        if iconKey[name] == key then
            for _, id in ipairs(ids) do used[id] = true end
            return
        end
        iconKey[name] = key
        local c = state == '_bad' and RED or state == '_low' and AMBER or GREEN
        local y = 676
        rect(name .. 'b', x, y, 34, { 20, 21, 40 }, 200, nil, 5)
        rect(name .. 'o', x, y, 34, c, name == 'engine' and 150 or 90, 1.5, 6)
        -- A picture of its own for each colour: another file under the same name is not taken.
        if name == 'engine' then
            picture('enginep', DASH.engine, x + 7, y + 7, 255)
        else
            picture('fuelp', DASH.fuel, x + 7, y + 7, 70)
            if part > 0 then
                picture('fuelf' .. state, DASH['fuel' .. state], x + 7, y + 7, 255,
                    { fx(x + 7), fy(y + 7 + 20 * (1 - part)), fx(20), fy(20 * part) })
            end
        end
    end
    if not speed then iconKey = {} end
    if speed then
        local right = T * ratio - 62 - 10    -- left of the microphone
        local x = right - 34
        if fuel then icon('fuel', x, fuel) x = x - 44 end
        if engine then icon('engine', x, engine) end
        if Config.Speed then
            text('speed', tostring(speed), right - 150, 630, 118, 40, 36, { 238, 240, 250 }, 'right', 'title')
            text('unit', Config.Unit == 'kmh' and 'KM/H' or 'MPH', right - 28, 646, 40, 18, 12, { 170, 174, 204 }, 'left', 'title')
        end
    end
    for id in pairs(shown) do
        if not used[id] then RemoveOverlayText(id) made[id] = nil end
    end
    shown = used
end

local function percent(v) return v and math.ceil(math.max(0, math.min(1, v)) * 100 - 0.01) end

CreateThread(function()
    local away = 0
    while not GetOwnDrive do Wait(60000) end   -- an engine older than this file
    while true do
        Wait(100)
        local d = GetOwnDrive()
        away = d and 0 or away + 1
        if d and not IsPauseMenuOpen() then
            local speed = d.speed * (Config.Unit == 'kmh' and 3.6 or 2.236936)
            draw(math.floor(speed + 0.5), Config.Engine and percent(d.engine) or nil, Config.Fuel and d.fuel and (d.fuel <= EMPTY and 0 or percent(d.fuel)) or nil)
        elseif IsPauseMenuOpen() or away >= 3 then draw() end
    end
end)

-- An empty tank: the engine of the vehicle this player drives is stopped, and kept so; with fuel again, it may start.
if Config.Fuel and Config.StopWhenEmpty and SetVehicleEngineOn then
    CreateThread(function()
        local stopped
        while true do
            Wait(stopped and 1000 or 250)   -- each order waits for the game: less often once it is stopped
            local d = GetOwnDrive and GetOwnDrive()
            if d and d.driver and d.fuel and (d.fuel <= EMPTY or stopped) then
                local car = GetOwnVehicle()
                if car ~= 0 and d.fuel <= EMPTY then
                    SetVehicleEngineOn(car, false, false, true)
                    stopped = car
                elseif car ~= 0 then
                    if stopped == car then SetVehicleEngineOn(car, true, false, false) end
                    stopped = nil
                end
            end
        end
    end)
end

-- Fuel off: the tank of the vehicle this player drives never goes down (the game's own floor, set to full).
if not Config.Fuel then
    CreateThread(function()
        while true do
            Wait(3000)
            local d = GetOwnDrive and GetOwnDrive()
            if d and d.driver and d.fuel and d.fuel < 0.99 and SetVehicleMinFuelLevel then
                local car = GetOwnVehicle()
                if car ~= 0 then SetVehicleMinFuelLevel(car, 1.0) end
            end
        end
    end)
end
