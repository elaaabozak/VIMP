local Config = Config.Maps
if not Config.Enabled then return end

-- VIMP maps, on the server: the map for each player who asks. Two ways, the sharpest first:
--   tiles\  (tiles.txt and <level>_<x>_<y>.jpg, 512 x 512): sent one by one, only the ones a player looks at,
--           in the level of detail that fits the zoom (see README.md);
--   map.jpg (Config.Image): one picture, at most 1024 pixels, sent once.
local res = GetCurrentResourceName()
local pixels, w, h, why
local levels                  -- from tiles.txt: { { level, cols, rows, originX, originY, upp }, ... } (false: none)

local function load()
    if pixels or why then return end
    pixels, w, h = LoadResourceImage(res, Config.Image, Config.ImageHeight or 1024)
    if not pixels then
        why = w or 'not found'
        if not levels then
            print(('VIMPMaps: no map (no tiles\\tiles.txt, no %s: %s). See README.md.'):format(Config.Image, why))
        end
    else
        print(('VIMPMaps: map %s, %d x %d'):format(Config.Image, w, h))
    end
end

local function loadLevels()
    if levels ~= nil then return end
    levels = false
    local text = LoadResourceFile(res, 'tiles/tiles.txt')
    if not text then return end
    local list = {}
    for line in text:gmatch('[^\r\n]+') do
        local l, c, r, ox, oy, upp = line:match('^%s*(%d+)%s+(%d+)%s+(%d+)%s+([%d%.%-]+)%s+([%d%.%-]+)%s+([%d%.]+)')
        if l then
            list[#list + 1] = { level = tonumber(l), cols = tonumber(c), rows = tonumber(r), originX = tonumber(ox), originY = tonumber(oy), upp = tonumber(upp) }
        end
    end
    table.sort(list, function(a, b) return a.level < b.level end)
    if #list > 0 then
        levels = list
        print(('VIMPMaps: map tiles, %d levels of detail'):format(#list))
    end
end

-- The map icons (Config.Icons): small pictures, read once.
local icons
local function loadIcons()
    if icons then return end
    icons = {}
    for name, file in pairs(Config.Icons or {}) do
        local px, iw, ih = LoadResourceImage(res, file, 64)
        if px then
            icons[name] = { pixels = px, w = iw, h = ih }
        else
            print(('VIMPMaps: icon %s (%s) could not be read: %s'):format(name, file, tostring(iw)))
        end
    end
end

local gotAt = {}   -- player id -> when they last asked for the map (each answer can be big: once per 30 s)
RegisterNetEvent('VIMPMaps:get', function()
    local src = source
    if gotAt[src] and GetGameTimer() - gotAt[src] < 30000 then return end
    gotAt[src] = GetGameTimer()
    loadIcons()
    TriggerClientEvent('VIMPMaps:icons', src, icons)
    loadLevels()
    if levels then
        TriggerClientEvent('VIMPMaps:tiles', src, levels)
        return
    end
    load()
    if pixels then
        TriggerClientEvent('VIMPMaps:picture', src, pixels, w, h)
    else
        TriggerClientEvent('VIMPMaps:picture', src, false)
    end
end)

-- One tile: its .jpg file as it is (base64), decoded by the player's game: about 15 times smaller on the wire
-- than pixels. The last ones read are kept, and each player may ask for 120 tiles every 10 seconds.
local cache, order = {}, {}
local asked = {}   -- player -> { since, count }

-- base64 of a file's bytes: the server's own function, else in Lua (slower).
local B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/'
local function toBase64(data)
    local out = {}
    for i = 1, #data, 3 do
        local a, b, c = data:byte(i, i + 2)
        local n = a * 65536 + (b or 0) * 256 + (c or 0)
        local c1, c2, c3, c4 = (n >> 18) & 63, (n >> 12) & 63, (n >> 6) & 63, n & 63
        out[#out + 1] = B64:sub(c1 + 1, c1 + 1) .. B64:sub(c2 + 1, c2 + 1) .. (b and B64:sub(c3 + 1, c3 + 1) or '=') .. (c and B64:sub(c4 + 1, c4 + 1) or '=')
    end
    return table.concat(out)
end

local function readTile(file)
    if LoadResourceFileBase64 then return LoadResourceFileBase64(res, file) end
    local data = LoadResourceFile(res, file)
    return data and toBase64(data) or nil
end

RegisterNetEvent('VIMPMaps:tile', function(level, x, y)
    local src = source
    level, x, y = tonumber(level), tonumber(x), tonumber(y)
    if not levels or not level or not x or not y then return end
    local lv
    for _, l in ipairs(levels) do if l.level == level then lv = l end end
    if not lv or x < 0 or y < 0 or x >= lv.cols or y >= lv.rows or x ~= math.floor(x) or y ~= math.floor(y) then return end
    local a = asked[src]
    if not a or GetGameTimer() - a.since > 10000 then a = { since = GetGameTimer(), count = 0 } asked[src] = a end
    a.count = a.count + 1
    if a.count > 120 then return end   -- a whole view is about 30 tiles: enough to pan and zoom, not to flood
    local key = ('%d_%d_%d'):format(level, x, y)
    local t = cache[key]
    if not t then
        t = readTile(('tiles/%d_%d_%d.jpg'):format(level, x, y))
        if not t then return end
        cache[key] = t
        order[#order + 1] = key
        if #order > 256 then cache[table.remove(order, 1)] = nil end
    end
    TriggerClientEvent('VIMPMaps:tile', src, level, x, y, t)
end)

AddEventHandler('playerDropped', function()
    asked[source], gotAt[source] = nil, nil
end)

CreateThread(function()
    loadLevels()
    if not levels then load() end
end)
