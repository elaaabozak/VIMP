local Config = Config.Maps
if not Config.Enabled then return end

-- VIMP maps, in each player's game: the server's map in the middle of VIMP's pause menu (Esc, or M), with
-- the players, the spawn points and the server's icons. VIMP gives the place (event VIMP:pauseMap) and the
-- keys (VIMP:pauseMapKey): the mouse drags it, the wheel and the + / - buttons zoom, the arrows move it,
-- Home (the target button) goes back on you. The map always fills its place: it cannot be zoomed out or moved
-- past its edges.
-- With tiles on the server (tiles\, see README.md), only the tiles in view are downloaded, as .jpg files (small
-- on the wire), in the level of detail that fits the zoom; else the one picture (map.jpg).
local PINK, PURPLE, SOFT, PANEL = { 233, 30, 140 }, { 120, 50, 200 }, { 255, 132, 196 }, { 16, 18, 36 }
local pic, picW, picH            -- the picture (base64 pixels, map.jpg) and the map's size in level 0 pixels
local blips = {}                 -- the server's icons (VIMPBlips)
local spawns = {}                -- VIMPSpawn's points
local icons = {}                 -- name -> { pixels, w, h } (Config.Icons, from the server)
local open, zoom, cx, cy = false, 1, nil, nil   -- the view: zoom (1 = the map fills the place), its centre in level 0 pixels
local last = {}                  -- overlay ids shown, to remove the ones not used any more
local missing = false
-- Tiles: levels { level, cols, rows, originX, originY, upp }; tiles received ('level_x_y' -> { data, used, made }).
local levels
local tiles, pending, tileCount = {}, {}, 0
local TILE = 512
local MAX_TILES = 160

-- The place VIMP's pause menu gives the map (0..1 of the window), and the layers over the pause menu's.
local AX, AY, AW, AH = 0.3, 0.3, 0.4, 0.5
local LAYER = 64
local destination
-- the two views of the tiles: the pause menu's map and the minimap (their place, overlay id prefix, tiles made)
local pauseView = { pre = 't', made = {} }
local miniView = { pre = 'm', made = {} }
local miniAngle, miniOdd, miniHead                                          -- the minimap's heading, and odd frames in a row
local miniLast, miniPos, miniClear, miniSaid = {}, nil, nil, nil   -- the minimap's (further down)
local hidden = {}                -- the staff who made themselves invisible (VIMPServer): not on the map
AddEventHandler('VIMPMaps:hiddenPlayers', function(list) hidden = {} for _, id in ipairs(list or {}) do hidden[id] = true end end)

local function toPicture(x, y)
    if levels then   -- level 0's pixels
        local l = levels[1]
        return l.originX + x / l.upp, l.originY - y / l.upp
    end
    local c = Config.Calibration
    return (c.OriginX + x / c.UnitsPerPixel) * picW / c.Width, (c.OriginY - y / c.UnitsPerPixel) * picH / c.Height
end
-- The trace of the GPS point: a line of small blue dots from this player to it, in the map's own coordinates. It is
-- a straight line (no road data here), drawn on the big map and on the minimap whatever of it is in view.
-- dot: a dot's size, gap: from one to the next (screen pixels); scale: the map's; most: how many dots at most.
-- whole: a line too long for them is drawn to its end all the same, its dots further apart.
local TRACE = { 40, 160, 255 }
local function trace(place, prefix, mark, scale, sw, sh, dot, gap, most, whole)
    local me
    for _, p in ipairs(destination and GetPlayerMapPositions and GetPlayerMapPositions() or {}) do
        if p.me then me = p break end
    end
    if not me then return end
    local ax, ay = toPicture(me.x, me.y)
    local bx, by = toPicture(destination.x, destination.y)
    local long = math.sqrt((bx - ax) ^ 2 + (by - ay) ^ 2) * scale
    if long <= gap then return end
    local step = gap / long
    if whole then step = math.max(step, 1 / (most + 1)) end
    for i = 1, most do
        local t = i * step
        if t >= 1 then break end
        local fx, fy = place(me.x + (destination.x - me.x) * t, me.y + (destination.y - me.y) * t)
        if fx then
            SetOverlayRect(prefix .. i, fx - dot / sw / 2, fy - dot / sh / 2, dot / sw, dot / sh, { backgroundColor = TRACE,
                background = 255, radius = dot / 2 * 1080 / sh, layer = prefix == 'trace' and LAYER + 3 or 6 })
            mark(prefix .. i)
        end
    end
end

local function screenSize()
    local sw, sh = GetActiveScreenResolution()
    if not sw or sw <= 0 then sw, sh = 1920, 1080 end
    return sw, sh
end

-- Window pixels per level 0 pixel: zoom 1 covers the whole place (no empty edge).
local function scaleOf(sw, sh)
    return math.max(AW * sw / picW, AH * sh / picH) * zoom
end

local function clampView(sw, sh)
    local scale = scaleOf(sw, sh)
    local cw, ch = AW * sw / scale, AH * sh / scale
    cx = math.max(cw / 2, math.min(picW - cw / 2, cx or picW / 2))
    cy = math.max(ch / 2, math.min(picH - ch / 2, cy or picH / 2))
    return scale, cw, ch
end

local function tileKey(level, x, y) return ('%d_%d_%d'):format(level, x, y) end

-- A tile from this PC: the server lists tiles\ in its fxmanifest "files", so VIMP downloaded them before the
-- game started. Read at once, no wait for the server; nil when it is not here.
local function localTile(level, x, y)
    if not LoadResourceFileBase64 then return nil end
    return LoadResourceFileBase64(GetCurrentResourceName(), ('tiles/%d_%d_%d.jpg'):format(level, x, y))
end

-- A tile not shown yet: from this PC, else asked of the server (once every 15 s).
local function fetchTile(level, x, y, now)
    local key = tileKey(level, x, y)
    if tiles[key] or pending[key] then return end
    local data = localTile(level, x, y)
    if data then
        tiles[key] = { data = data, used = now }
        tileCount = tileCount + 1
        return
    end
    pending[key] = now
    TriggerServerEvent('VIMPMaps:tile', level, x, y)
end

local function dropOldTiles()
    while tileCount > MAX_TILES do
        local oldest, ok
        local keep = levels and levels[1] and (levels[1].level .. '_')   -- the whole-map level stays (shown at once)
        for k, t in pairs(tiles) do
            if (not keep or k:sub(1, #keep) ~= keep) and (not oldest or t.used < oldest) then oldest, ok = t.used, k end
        end
        if not ok then break end
        for _, v in ipairs({ pauseView, miniView }) do
            if v.made[ok] then RemoveOverlayText(v.pre .. ok) end
            v.made[ok] = nil
        end
        tiles[ok] = nil
        tileCount = tileCount - 1
    end
end

-- The tiles of one level over the view: each one drawn whole at its place (one pixel bigger, so no seam shows)
-- and clipped to the map's place. Returns true when every tile in view was there.
-- v: the view (its place x, y, w, h, the prefix of its overlay ids and the tiles it has made).
local function drawTiles(v, L, layer, sx, sy, scale, sw, sh, mark, ask)
    local AX, AY, AW, AH = v.x, v.y, v.w, v.h
    local s = levels[1].upp / L.upp             -- this level's pixels per level 0 pixel
    local span = TILE / s                       -- a tile, in level 0 pixels
    local cw, ch = AW * sw / scale, AH * sh / scale
    local tx0, ty0 = math.max(0, math.floor(sx / span)), math.max(0, math.floor(sy / span))
    local tx1, ty1 = math.min(L.cols - 1, math.floor((sx + cw - 0.001) / span)), math.min(L.rows - 1, math.floor((sy + ch - 0.001) / span))
    local now = GetGameTimer()
    local all = true
    local hFrac = span * scale / sh + 1 / sh
    for ty = ty0, ty1 do
        for tx = tx0, tx1 do
            local key = tileKey(L.level, tx, ty)
            local t = tiles[key]
            if t then
                t.used = now
                local id = v.pre .. key
                local fx, fy = AX + (tx * span - sx) * scale / sw, AY + (ty * span - sy) * scale / sh
                local clip = v.clip or { AX, AY, AW, AH }
                if not v.made[key] then
                    SetOverlayPicture(id, t.data, fx, fy, { height = hFrac, layer = layer, clip = clip })
                    v.made[key] = true
                else
                    SetOverlayImageView(id, fx, fy, hFrac)
                    SetOverlayClip(id, clip[1], clip[2], clip[3], clip[4])
                end
                if SetOverlayRotation then SetOverlayRotation(id, v.angle or 0, v.pivot and v.pivot[1] or 0, v.pivot and v.pivot[2] or 0, v.round or 0) end
                mark(id)
            else
                all = false
                if ask then
                    if not pending[key] then
                        fetchTile(L.level, tx, ty, now)
                    elseif now - pending[key] > 15000 then
                        pending[key] = nil   -- asked again next time
                    end
                end
            end
        end
    end
    return all
end

local function draw()
    if not open then return end
    local sw, sh = screenSize()
    local used = {}
    local function mark(id) used[id] = true end

    -- the place (the mouse drags it, the wheel over it zooms) and the + / - / you buttons at its top left
    SetOverlayRect('area', AX, AY, AW, AH, { backgroundColor = PANEL, background = 255, radius = 4, layer = LAYER, click = 'area' }); mark('area')
    local bs = 0.019
    local bh = bs * sw / sh
    for i, b in ipairs({ { 'zoomin', '+' }, { 'zoomout', '−' }, { 'me', '◎' } }) do
        local x = AX + 0.008 + (i - 1) * (bs + 0.005)
        SetOverlayRect('btn' .. i, x, AY + 0.012, bs, bh, { backgroundColor = { 22, 24, 50 }, background = 225, radius = 5,
            layer = LAYER + 6, click = b[1] }); mark('btn' .. i)
        SetOverlayText('btnt' .. i, b[2], x, AY + 0.012, { width = bs, height = bh, align = 'center', size = 20, color = { 255, 255, 255 },
            layer = LAYER + 7, click = b[1] }); mark('btnt' .. i)
    end

    if not pic and not levels and not missing then
        SetOverlayText('none', 'Loading the map...', AX, AY + AH / 2 - 0.02,
            { width = AW, align = 'center', size = 20, color = SOFT, layer = LAYER + 2 }); mark('none')
    else
        local scale, cw, ch = clampView(sw, sh)
        local sx, sy = cx - cw / 2, cy - ch / 2
        if levels then
            -- the level whose pixels match the zoom (a tile pixel per screen pixel, or more); level 0 under it only
            -- while some of its tiles are still on their way
            local best = levels[1]
            for _, L in ipairs(levels) do
                best = L
                if levels[1].upp / L.upp >= scale then break end
            end
            pauseView.x, pauseView.y, pauseView.w, pauseView.h = AX, AY, AW, AH
            local complete = drawTiles(pauseView, best, LAYER + 3, sx, sy, scale, sw, sh, mark, true)
            if not complete then
                -- while they come: the level just under it (already sharp), then the whole map, never a hole
                local under
                for i, L in ipairs(levels) do if L == best and i > 1 then under = levels[i - 1] end end
                if under and under ~= levels[1] then
                    drawTiles(pauseView, under, LAYER + 2, sx, sy, scale, sw, sh, mark, false)
                end
                if best ~= levels[1] then
                    drawTiles(pauseView, levels[1], LAYER + 1, sx, sy, scale, sw, sh, mark, true)
                end
            end
            dropOldTiles()
        elseif not pic then
            -- Missing map artwork: keep real positions and a world-aligned grid.
            local step = 1000 / Config.Calibration.UnitsPerPixel
            for i=0,math.min(32,math.floor(cw/step)) do
                local x = AX + ((-sx)%step+i*step)*scale/sw
                if x < AX+AW then
                    SetOverlayRect('gx'..i,x,AY,1/sw,AH,{backgroundColor=SOFT,background=32})
                    mark('gx'..i)
                end
            end
            for i=0,math.min(32,math.floor(ch/step)) do
                local y = AY + ((-sy)%step+i*step)*scale/sh
                if y < AY+AH then
                    SetOverlayRect('gy'..i,AX,y,AW,1/sh,{backgroundColor=SOFT,background=32})
                    mark('gy'..i)
                end
            end
            SetOverlayText('gridInfo','N ↑   ·   1 km',AX+.01,AY+AH-.04,{size=17,color=SOFT})
            mark('gridInfo')
        else
            SetOverlayImageView('map', AX - sx * scale / sw, AY - sy * scale / sh, picH * scale / sh)
            SetOverlayClip('map', AX, AY, AW, AH)
            mark('map')
        end

        local function screen(x, y)
            local px, py = toPicture(x, y)
            local fx, fy = AX + (px - sx) * scale / sw, AY + (py - sy) * scale / sh
            if fx < AX or fx > AX + AW or fy < AY or fy > AY + AH then return nil end
            return fx, fy
        end
        local names = Config.ShowNames and zoom >= 3
        local sizeH = Config.IconSize or 0.03
        local function label(id, text, fx, fy)
            if not text or text == '' then return end
            local w = MeasureText(text, 14) + 0.008
            if fx + w > AX + AW then return end
            SetOverlayText(id .. ':n', text, fx, fy, { size = 14, height = 0.022, width = w, background = 200, backgroundColor = PANEL, radius = 4,
                color = { 255, 235, 248 }, layer = LAYER + 3 }); mark(id .. ':n')
        end
        -- A picture (Config.Icons) with its bottom centre on the point; false when there is no such icon.
        local function icon(id, x, y, name, text)
            local ic = name and icons[name]
            if not ic then return false end
            local fx, fy = screen(x, y)
            if not fx then return true end
            local wFrac = sizeH * sh * ic.w / ic.h / sw
            local ix, iy = fx - wFrac / 2, fy - sizeH
            if last[id] then
                SetOverlayImageView(id, ix, iy, sizeH)
            else
                SetOverlayImage(id, ic.pixels, ic.w, ic.h, ix, iy, { height = sizeH, layer = LAYER + 4 })
            end
            mark(id)
            label(id, text, fx + wFrac / 2 + 0.003, fy - sizeH * 0.8)
            return true
        end
        local function dot(id, x, y, glyph, color, text, size)
            local fx, fy = screen(x, y)
            if not fx then return end
            SetOverlayText(id, glyph, fx - 0.01, fy - 0.014, { width = 0.02, height = 0.028, align = 'center', size = size or 20, color = color, layer = LAYER + 4 }); mark(id)
            label(id, text, fx + 0.008, fy - 0.012)
        end
        if Config.SpawnIcon then
            for i, p in ipairs(spawns) do
                if not icon('s' .. i, p.x, p.y, Config.SpawnIcon, names and p.name or nil) then
                    dot('s' .. i, p.x, p.y, '▼', SOFT, names and p.name or nil, 16)
                end
            end
        end
        if Config.ShowBlips then
            for i, b in ipairs(blips) do
                if not icon('b' .. i, b.x, b.y, b.mapIcon, names and b.name or nil) then
                    dot('b' .. i, b.x, b.y, '◆', PURPLE, names and b.name or nil, 18)
                end
            end
        end
        if destination then
            local u = sh / 1440
            trace(screen, 'trace', mark, scale, sw, sh, 7 * u, 12 * u, 120, true)
            dot("waypoint", destination.x, destination.y, "◆", PURPLE, "GPS", 24)
        end
        if Config.ShowPlayers and GetPlayerMapPositions then
            for _, p in ipairs(GetPlayerMapPositions()) do
                if p.me then
                    dot('me', p.x, p.y, '●', SOFT, 'You', 24)
                elseif not hidden[p.id] then
                    dot('p' .. p.id, p.x, p.y, '●', PINK, Config.ShowNames and p.name or nil, 20)
                end
            end
        end
    end
    -- what is not shown any more
    -- A tile taken off is made again when it comes back (it stayed marked as made, so it came back as
    -- nothing: the map "disappeared" when moved or zoomed, 2026-12-13 test).
    for id in pairs(last) do
        if not used[id] then
            RemoveOverlayText(id)
            local key = id:match('^t(%d+_%d+_%d+)$')
            if key then pauseView.made[key] = nil end
        end
    end
    last = used
end

local function centreOnMe()
    if not picH then return end
    local p = GetEntityCoords(PlayerPedId())
    if p then cx, cy = toPicture(p.x, p.y) end
end

local function hide()
    if not open then return end
    open = false
    for id in pairs(last) do RemoveOverlayText(id) end
    RemoveOverlayText('map')
    last = {}
    for k in pairs(pauseView.made) do
        RemoveOverlayText('t' .. k)   -- made again (from the bytes kept) at the next opening
    end
    pauseView.made = {}
end

-- VIMP's pause menu gives the map its place: [x, y, w, h], or nothing when the map is not shown.
AddEventHandler('VIMP:pauseMap', function(x, y, w, h)
    TriggerEvent('VIMP:pauseMapHere')
    if not x then return hide() end
    AX, AY, AW, AH = x, y, w, h
    if not open then
        open = true
        zoom = Config.StartZoom or 3
        if pic then SetOverlayImage('map', pic, picW, picH, 0, 0, { height = 0.5, layer = LAYER + 1 }) end
        if not pic and not levels and not missing then TriggerServerEvent('VIMPMaps:get') end
        centreOnMe()
        TriggerEvent('VIMPBlips:request')
        TriggerEvent('VIMPSpawn:points')
        CreateThread(function()
            while open do
                Wait(500)   -- the players move: their dots
                if open then draw() end
            end
        end)
    end
    draw()
end)

local function zoomBy(f)
    local most = Config.MaxZoom or 16
    if levels and #levels > 1 and picW then
        -- Never closer than the sharpest tiles at 1.5 times their size: past it the map only got blurry.
        local sw, sh = screenSize()
        local fill = math.max(AW * sw / picW, AH * sh / picH)
        local sharp = levels[1].upp / levels[#levels].upp * 1.5
        most = math.min(most, math.max(Config.MinZoom or 1, sharp / fill))
    end
    zoom = math.max(Config.MinZoom or 1, math.min(most, zoom * f))
end

AddEventHandler('VIMP:pauseMapKey', function(key)
    if not open or not picH then return end
    local step = picH / zoom * 0.06
    if key == 'LEFT' then cx = (cx or 0) - step
    elseif key == 'RIGHT' then cx = (cx or 0) + step
    elseif key == 'UP' then cy = (cy or 0) - step
    elseif key == 'DOWN' then cy = (cy or 0) + step
    elseif key == 'PAGEUP' or key == 'ZOOMIN' or key == 'WHEELUP' then zoomBy(1.5)
    elseif key == 'PAGEDOWN' or key == 'ZOOMOUT' or key == 'WHEELDOWN' then zoomBy(1 / 1.5)
    elseif key == 'HOME' then centreOnMe()
    else return end
    draw()
end)

-- VIMP's pause menu has the mouse: it says where the map was clicked, and by how much it is dragged.
-- When the map was last dragged: the click that ends a drag is not a GPS point (user test 2026-12-18 14:50).
local draggedAt = -100000
local setPoint
AddEventHandler('VIMP:pauseMapClick', function(x, y)
    if not open or type(x) ~= 'number' or type(y) ~= 'number' then return end
    if GetGameTimer() - draggedAt < 400 then return end
    local sw, sh = screenSize()
    local bs = 0.019
    for i, f in ipairs({ function() zoomBy(1.5) end, function() zoomBy(1 / 1.5) end, centreOnMe }) do
        local bx, by = AX + 0.008 + (i - 1) * (bs + 0.005), AY + 0.012
        if x >= bx and x < bx + bs and y >= by and y < by + bs * sw / sh then f() draw() return end
    end
    if not picH or not cx or not cy or x < AX or x > AX + AW or y < AY or y > AY + AH then return end
    -- The click comes when the button goes down, before any drag: the point is set only if the map
    -- was not dragged in the next 350 ms (user test 2026-12-18 15:15: a drag still set a GPS point).
    local at = GetGameTimer()
    CreateThread(function()
        Wait(350)
        if open and draggedAt < at then setPoint(x, y) end
    end)
end)
setPoint = function(x, y)
    local sw, sh = screenSize()
    if not picH or not cx or not cy then return end
    local scale, cw, ch = clampView(sw, sh)
    local px = cx - cw / 2 + (x - AX) * sw / scale
    local py = cy - ch / 2 + (y - AY) * sh / scale
    if px < 0 or py < 0 or px > picW or py > picH then return end
    local clear = false
    if destination then
        local u, v = toPicture(destination.x, destination.y)
        clear = ((u-px)^2 + (v-py)^2) * scale^2 <= 18^2
    end
    local ox, oy = toPicture(0, 0)
    local ux, uy = toPicture(1, 1)
    destination = nil
    if not clear then destination = { x = (px-ox)/(ux-ox), y = (py-oy)/(uy-oy) } end
    miniPos = nil
    draw()
end
AddEventHandler('onOverlayClick', function(id)
    if not open then return end
    if id == 'zoomin' then zoomBy(1.5)
    elseif id == 'zoomout' then zoomBy(1 / 1.5)
    elseif id == 'me' then centreOnMe()
    else return end
    draw()
end)

-- The mouse dragging the map: dx, dy in 0..1 of the window.
AddEventHandler('onOverlayDrag', function(id, dx, dy)
    if not open or id ~= 'area' or not picW then return end
    if dx ~= 0 or dy ~= 0 then draggedAt = GetGameTimer() end
    local sw, sh = screenSize()
    local scale = scaleOf(sw, sh)
    cx = (cx or 0) - dx * sw / scale
    cy = (cy or 0) - dy * sh / scale
    draw()
end)

AddEventHandler('VIMP:pauseMapDrag', function(dx, dy)
    if not open or not picW or type(dx) ~= 'number' or type(dy) ~= 'number' then return end
    if dx ~= 0 or dy ~= 0 then draggedAt = GetGameTimer() end
    local sw, sh = screenSize()
    local scale = scaleOf(sw, sh)
    cx, cy = (cx or 0) - dx * sw / scale, (cy or 0) - dy * sh / scale
    draw()
end)

-- The server's tiles: their levels, then each tile asked for (.jpg bytes, base64).
local function onTiles(list)
    if type(list) ~= 'table' or #list == 0 then return end
    levels = list
    local c = Config.Calibration
    if c and c.Width and c.Height then
        picW, picH = c.Width, c.Height   -- the map without the tiles' empty edge
    else
        picW, picH = levels[1].cols * TILE, levels[1].rows * TILE
    end
    -- the whole-map level is fetched right away, in the background: the map shows at once when the menu opens
    local L = levels[1]
    if L.cols * L.rows <= 32 then
        for ty = 0, L.rows - 1 do
            for tx = 0, L.cols - 1 do
                fetchTile(L.level, tx, ty, GetGameTimer())
            end
        end
    end
    miniClear()
    miniPos = nil
    if open then
        centreOnMe()
        draw()
    end
end
RegisterNetEvent('VIMPMaps:tiles', function(data)
    if SetOverlayPicture then return onTiles(data) end
    missing=true
    picW,picH=Config.Calibration.Width,Config.Calibration.Height
    centreOnMe()
    if open then draw() end
end)

RegisterNetEvent('VIMPMaps:tile', function(level, x, y, data)
    if type(data) ~= 'string' then return end
    local key = tileKey(level, x, y)
    pending[key] = nil
    if not tiles[key] then tileCount = tileCount + 1 end
    tiles[key] = { data = data, used = GetGameTimer() }
    miniPos = nil                -- drawn again with it, even when the player stands still
    if open then draw() end
end)

RegisterNetEvent('VIMPMaps:picture', function(pixels, w, h)
    if not pixels then
        missing = true
        picW,picH=Config.Calibration.Width,Config.Calibration.Height
        centreOnMe()
        print('VIMPMaps: no map picture, using the coordinate grid')
    else
        pic, picW, picH = pixels, w, h
        if open then
            SetOverlayImage('map', pic, picW, picH, 0, 0, { height = 0.5, layer = LAYER + 1 })
            centreOnMe()
        end
    end
    if open then draw() end
end)

RegisterNetEvent('VIMPMaps:icons', function(list)
    if type(list) == 'table' then icons = list end
end)

AddEventHandler('VIMPSpawn:pointList', function(list)
    if type(list) == 'table' then spawns = list end
end)

AddEventHandler('VIMPBlips:list', function(list)
    if type(list) == 'table' then blips = list end
end)

-- The minimap: north up, on this player, in the card VIMPHealth draws at the bottom left (it gives the place with
-- VIMP:minimapArea). Tiles of the sharpest level (level 0 under them while they come), the players and the
-- server's icons, this player's arrow, and an "N" chip. Off with Config.Minimap = false.
miniClear = function()
    for id in pairs(miniLast) do RemoveOverlayText(id) end
    miniLast = {}
    for k in pairs(miniView.made) do RemoveOverlayText('m' .. k) end
    miniView.made = {}
end

-- The minimap: heading up (it turns with the player, every frame), the player a pink dot in the middle, the
-- other players and the server's icons small dots, an "N" on the edge where north is.
local function drawMini(force)
    if not miniView.x then return end
    if not levels then
        -- no tiles (yet): the place stays, with a word
        local key = ('none %s %.4f %.4f'):format(tostring(missing), miniView.x, miniView.y)
        if key == miniPos and not force then return end
        miniPos = key
        local v = miniView
        miniClear()
        SetOverlayRect('mmbg', v.x, v.y, v.w, v.h, { backgroundColor = { 20, 10, 28 }, background = 200, radius = 8 / 745, layer = 2 })
        SetOverlayText('mmnone', missing and 'No map tiles on this server' or 'Loading the map...', v.x, v.y + v.h / 2 - 0.011,
            { width = v.w, height = 0.022, align = 'center', size = 13, color = SOFT, layer = 4 })
        miniLast = { mmbg = true, mmnone = true }
        return
    end
    local ped = PlayerPedId()
    local p = ped and GetEntityCoords(ped)
    if not p then return end
    local sw, sh = screenSize()
    local px, py = toPicture(p.x, p.y)
    -- In a vehicle, the vehicle's heading; the game answers exactly 0 now and then (the map flipped
    -- round and back): the last real heading is kept then.
    -- Read without waiting for the game's thread (each wait is a whole game frame: the minimap turned in jerks).
    local head, inCar
    if GetOwnVehicleHeading then
        head = GetOwnVehicleHeading()
        inCar = head ~= nil
        head = head or (GetEntityHeading and GetEntityHeading(ped)) or 0
    else
        local car = GetVehiclePedIsIn and GetVehiclePedIsIn(ped, false) or 0
        inCar = car ~= 0
        head = (inCar and GetEntityHeading(car)) or (GetEntityHeading and GetEntityHeading(ped)) or 0
    end
    if head == 0 and miniHead then head = miniHead end
    miniHead = head
    -- the game's heading: radians (Config.MinimapHeadingSign = 1 if the map turns the wrong way). On foot and
    -- in a vehicle the game gives it from opposite sides: each has its own offset.
    local sign = Config.MinimapHeadingSign or -1
    local offset = inCar and (Config.MinimapCarHeadingOffset or 0) or (Config.MinimapHeadingOffset or 180)
    local turn = (sign * head + math.rad(offset)) % (2 * math.pi)   -- clockwise from north
    local angle = -turn                                -- the map turns the other way: where the player looks is up
    -- A heading that jumps by more than 90 degrees in one frame (the game gives one wrong value now and
    -- then, the map flipped round and back) is believed only once it holds for 4 frames. The map then
    -- follows smoothly, and redraws only when it turned at least half a degree.
    local function gap(a, b) return (a - b + math.pi) % (2 * math.pi) - math.pi end
    if miniAngle and math.abs(gap(angle, miniAngle)) > math.pi / 2 then
        miniOdd = (miniOdd or 0) + 1
        if miniOdd < 4 then angle = miniAngle end
    else miniOdd = 0 end
    if miniAngle and miniOdd == 0 then angle = miniAngle + gap(angle, miniAngle) * 0.5 end
    miniAngle = angle
    angle = math.floor(angle / 0.0087 + 0.5) * 0.0087
    local key = ('%.2f %.2f %.3f %.4f %.4f %.4f %.4f'):format(px, py, angle, miniView.x, miniView.y, miniView.w, miniView.h)
    if key == miniPos and not force then return end
    miniPos = key
    local v = miniView
    local L = levels[#levels]
    local scale = levels[1].upp / L.upp * (Config.MinimapZoom or 1) * sh / 1440   -- level pixels at 1440p
    -- turned, the box's corners need the map under its whole diagonal
    local W, H = v.w * sw, v.h * sh
    local D = math.sqrt(W * W + H * H)
    local cxm, cym = v.x + v.w / 2, v.y + v.h / 2
    local vv = { x = cxm - D / sw / 2, y = cym - D / sh / 2, w = D / sw, h = D / sh, pre = v.pre, made = v.made,
        clip = { v.x, v.y, v.w, v.h }, angle = angle, pivot = { cxm, cym }, round = 8 / 745 }
    local cw, ch = vv.w * sw / scale, vv.h * sh / scale
    -- Only the artwork moves north, before rotation. Keep the player and blips in world space.
    local sx, sy = px - cw / 2, py - ch / 2 + (2 * sh / 1440) / scale
    local used = {}
    local function mark(id) used[id] = true end
    SetOverlayRect('mmbg', v.x, v.y, v.w, v.h, { backgroundColor = { 62, 74, 98 }, background = 255, radius = 8 / 745, layer = 2 }); mark('mmbg')
    -- the whole-map level always under the sharp one: no black while sharper tiles arrive
    -- (only while sharp tiles are missing: each tile is painted turned at every frame, the whole-map one
    -- under them doubled that work for nothing)
    local full = drawTiles(vv, L, 4, sx, sy, scale, sw, sh, mark, true)
    if L ~= levels[1] and not full then drawTiles(vv, levels[1], 3, sx, sy, scale, sw, sh, mark, true) end
    -- where the minimap thinks the player is, every 10 s in the log (to check it against the game)
    local now = GetGameTimer()
    if not miniSaid or now - miniSaid > 10000 then
        miniSaid = now
        print(('VIMPMaps: minimap at x %.1f y %.1f -> map %.1f %.1f, heading %.2f, turned %.0f deg'):format(p.x, p.y, px, py, head, math.deg(angle)))
    end
    dropOldTiles()
    local c, sn = math.cos(angle), math.sin(angle)
    local function at(x, y)
        local qx, qy = toPicture(x, y)
        local dx, dy = (qx - px) * scale, (qy - py) * scale          -- screen pixels from the player, not turned
        local rx, ry = dx * c - dy * sn, dx * sn + dy * c
        local fx, fy = cxm + rx / sw, cym + ry / sh
        if fx < v.x + 0.004 or fx > v.x + v.w - 0.004 or fy < v.y + 0.007 or fy > v.y + v.h - 0.007 then return nil end
        return fx, fy
    end
    -- a round dot, d pixels wide, with a thin ring
    local function dot(id, fx, fy, d, color, ring)
        local rw, rh = (d + 4) / sw, (d + 4) / sh
        SetOverlayRect(id .. 'r', fx - rw / 2, fy - rh / 2, rw, rh, { backgroundColor = ring or { 255, 255, 255 }, background = 235,
            radius = (d + 4) / 2 * 1080 / sh, layer = 6 }); mark(id .. 'r')
        local w, h = d / sw, d / sh
        SetOverlayRect(id, fx - w / 2, fy - h / 2, w, h, { backgroundColor = color, background = 255, radius = d / 2 * 1080 / sh, layer = 7 }); mark(id)
    end
    local k = sh / 1440
    if destination then
        -- Only the dots in the box are drawn, from the player outwards.
        trace(at, 'mtrace', mark, scale, sw, sh, 6 * k, 10 * k, 30)
        local dx, dy = at(destination.x, destination.y)
        if dx then dot('mgps', dx, dy, 13 * k, PURPLE) end
    end
    if Config.ShowBlips then
        for i, b in ipairs(blips) do
            local fx, fy = at(b.x, b.y)
            if fx then dot('mb' .. i, fx, fy, 8 * k, { 176, 132, 255 }, { 30, 12, 40 }) end
        end
    end
    if Config.ShowPlayers and GetPlayerMapPositions then
        for _, q in ipairs(GetPlayerMapPositions()) do
            if not q.me and not hidden[q.id] then
                local fx, fy = at(q.x, q.y)
                if fx then dot('mp' .. q.id, fx, fy, 10 * k, { 255, 255, 255 }, { 120, 50, 200 }) end
            end
        end
    end
    -- this player: a pink dot in the middle, with its light
    local gw = 34 * k
    SetOverlayRect('mmeg', cxm - gw / sw / 2, cym - gw / sh / 2, gw / sw, gw / sh, { backgroundColor = { 84, 200, 255 }, background = 190,
        radius = gw / 2 / sh, soft = gw / 2 / sh, layer = 5 }); mark('mmeg')
    dot('mme', cxm, cym, 15 * k, { 255, 92, 190 })
    -- "N" on the box's edge, where north is
    local R = 1000
    local nx, ny = R * sn, -R * c          -- north (0, -R) turned
    local m = 15 * k
    local t = math.min((W / 2 - m) / math.max(1e-6, math.abs(nx)), (H / 2 - m) / math.max(1e-6, math.abs(ny)))
    local nfx, nfy = cxm + nx * t / sw, cym + ny * t / sh
    local nd = 22 * k
    SetOverlayRect('mmnb', nfx - nd / sw / 2, nfy - nd / sh / 2, nd / sw, nd / sh, { backgroundColor = { 8, 8, 12 }, background = 255,
        radius = nd / 2 * 1080 / sh, layer = 7 }); mark('mmnb')
    SetOverlayText('mmn', 'N', nfx - nd / sw / 2, nfy - nd / sh / 2, { width = nd / sw, height = nd / sh, align = 'center', size = 12,
        color = { 255, 240, 250 }, font = 'title', layer = 8 }); mark('mmn')
    -- A tile taken off is made again when it comes back (it stayed marked as made and came back as nothing:
    -- parts of the minimap stayed empty when turning or moving, 2026-12-18 test; the pause map had the fix).
    for id in pairs(miniLast) do
        if not used[id] then
            RemoveOverlayText(id)
            local key = id:match('^m(%d+_%d+_%d+)$')
            if key then miniView.made[key] = nil end
        end
    end
    miniLast = used
end

-- The minimap is drawn by the engine (SetEngineMinimap), for every picture shown: from here it could only move at the
-- scripts' rate, in jerks. It is told the place, the icons and the GPS point when they change. drawMini above stays
-- for a server without the tiles in its files (the picture, or tiles asked for one by one).
local engineKey, engineOn
local function engineMini()
    if not SetEngineMinimap or not miniView.x or not levels then return false end
    local ids = {}
    for id in pairs(hidden) do ids[#ids + 1] = id end
    table.sort(ids)
    local o = { x = miniView.x, y = miniView.y, w = miniView.w, h = miniView.h, zoom = Config.MinimapZoom or 1,
        blips = Config.ShowBlips and blips or {}, destination = destination, players = Config.ShowPlayers ~= false, hidden = ids,
        headingSign = Config.MinimapHeadingSign or -1, footOffset = Config.MinimapHeadingOffset or 0, carOffset = Config.MinimapCarHeadingOffset or 0 }
    local key = { o.x, o.y, o.w, o.h, destination and destination.x or '', destination and destination.y or '', table.concat(ids, ' ') }
    for _, b in ipairs(o.blips) do key[#key + 1] = tostring(b.x) .. ' ' .. tostring(b.y) end
    key = table.concat(key, '|')
    if key ~= engineKey then
        engineKey = key
        engineOn = SetEngineMinimap(o)
        if engineOn then miniClear() end
    end
    return engineOn
end
-- server.cfg: vimp_minimap = off, no minimap here at all.
local function miniAllowed()
    local ok, on = pcall(IsServerRuleEnabled, 'vimp_minimap')
    return not ok or on
end

AddEventHandler('VIMP:minimapArea', function(x, y, w, h)
    if Config.Minimap == false or type(x) ~= 'number' then return end
    local changed = miniView.x ~= x or miniView.y ~= y or miniView.w ~= w or miniView.h ~= h
    if changed and miniView.x then miniClear() end
    miniView.x, miniView.y, miniView.w, miniView.h = x, y, w, h
    if changed and miniAllowed() and not engineMini() then drawMini(true) end
end)

CreateThread(function()
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    if Config.Minimap == false then return end
    TriggerEvent('VIMPBlips:request')   -- the server's icons, on the minimap too
    local said = 0
    local shown = true
    while true do
        local on = miniAllowed()
        local now = GetGameTimer()
        if on ~= shown or said == 0 or now - said > 4000 then
            if shown and not on then
                if SetEngineMinimap then SetEngineMinimap(nil) end
                engineKey = nil
                miniClear()
            end
            said, shown = now, on
            TriggerEvent('VIMPMaps:minimap', on)   -- VIMPHealth makes room in its card
            if Config.HideGameRadar ~= false and DisplayRadar then DisplayRadar(not on) end
        end
        if on and not engineMini() then
            if not IsPauseMenuOpen() then drawMini(false) end
            Wait(0)   -- drawn from here: every frame
        else
            Wait(100)
        end
    end
end)

-- M: VIMP's pause menu, with the map in the middle (M again or Esc closes it).
-- (VIMP's pause menu can be turned off: SetPauseMenuEnabled(false); the map then opens by itself.)
local ours = OpenPauseMenu ~= nil
AddEventHandler('VIMP:pauseEnabled', function(on) ours = OpenPauseMenu ~= nil and on ~= false end)
local function show()
    if IsTextInputOpen and IsTextInputOpen() then return end
    if ours then return OpenPauseMenu('session') end
    if not open and SetKeyboardCapture(true) then
        TriggerEvent('VIMP:pauseMap',0.065,0.10,0.87,0.8)
    end
end
AddEventHandler('onKeyDown',function(key)
    if not open or ours then return end
    if key=='ESCAPE' or key=='LOST' or key==Config.Key then
        hide()
        SetKeyboardCapture(false)
    else
        TriggerEvent('VIMP:pauseMapKey',key)
    end
end)
AddEventHandler('VIMPMaps:open', show)

RegisterCommand('map', show)
RegisterKeyMapping('map', 'Open the map', 'keyboard', Config.Key)

CreateThread(function()
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    if Config.DisableGamePauseMenu and SetGamePauseMenu then
        SetGamePauseMenu(false)
        print('VIMPMaps: the game\'s pause menu and map are off, ' .. Config.Key .. ' opens the pause menu with the server\'s map')
    end
    -- The levels from this PC (tiles\tiles.txt, downloaded with the server's files), else from the server.
    local text = LoadResourceFile and LoadResourceFile(GetCurrentResourceName(), 'tiles/tiles.txt')
    if text then
        local list = {}
        for line in text:gmatch('[^\r\n]+') do
            local l, c, r, ox, oy, upp = line:match('^%s*(%d+)%s+(%d+)%s+(%d+)%s+([%d%.%-]+)%s+([%d%.%-]+)%s+([%d%.]+)')
            if l then
                list[#list + 1] = { level = tonumber(l), cols = tonumber(c), rows = tonumber(r), originX = tonumber(ox), originY = tonumber(oy), upp = tonumber(upp) }
            end
        end
        table.sort(list, function(a, b) return a.level < b.level end)
        if #list > 0 then
            print(('VIMPMaps: map tiles on this PC, %d levels of detail'):format(#list))
            onTiles(list)
        end
    end
    TriggerServerEvent('VIMPMaps:get')   -- the icons, and the levels (or the picture) if this PC has none
end)

AddEventHandler('onClientResourceStop', function(res)
    if res ~= GetCurrentResourceName() then return end
    hide()
    miniClear()
    TriggerEvent('VIMPMaps:minimap', false)
    if Config.HideGameRadar ~= false and DisplayRadar then DisplayRadar(true) end
    if SetGamePauseMenu then SetGamePauseMenu(true) end
end)
