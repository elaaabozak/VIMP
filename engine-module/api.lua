-- VIEngine's Lua layer for players: what a server's client scripts can call.
-- Run once in each resource's own state, before its files. __host(op, text) is the engine.
local host, yield, running = __host, coroutine.yield, coroutine.running
__host = nil
local RESOURCE = host('resource')
if RESOURCE == 'VIMPServer' then
    function GetFlightKeys() return tonumber(host('flight', 'keys') or '') end
    function ToggleFlight() return host('flight', 'toggle') == '1' end
    -- The staff's flight: whether it works for this player here, its speed in metres a second.
    function CanFly() return host('flight', 'can') == '1' end
    function SetFlightSpeed(speed) return host('flyspeed', tostring(speed)) == '1' end
    function IsFlying() return host('flying') == '1' end
end
if RESOURCE == 'VIMP' then   -- the engine's own pause menu
    function MenuAsk(op, ...) return host('menu', table.concat({ op, ... }, '\t')) end
end
local unpack, floor = table.unpack, math.floor

-- A server resource's downloaded files (its manifest's "files"): VI Launcher keeps them encrypted on this
-- PC, the engine gives them back here, part by part. nil when the server sent no such file.
local CACHE_PART = 150000   -- bytes a part (cache.rs PART)
local function cachedBase64(resource, file)
    if type(resource) ~= 'string' or type(file) ~= 'string' then return nil end
    local parts, part = {}, 0
    while true do
        local answer = host('cachefile', resource .. '\t' .. file .. '\t' .. part)
        if not answer then return nil end
        local tab = answer:find('\t', 1, true)
        local size = tab and tonumber(answer:sub(1, tab - 1))
        if not size then return nil end
        parts[#parts + 1] = answer:sub(tab + 1)
        part = part + 1
        if part * CACHE_PART >= size then return table.concat(parts) end
    end
end
local B64 = {}
for i = 1, 64 do B64[('ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/'):byte(i)] = i - 1 end
local function fromBase64(text)
    local out, n = {}, 0
    for i = 1, #text, 4 do
        local a, b, c, d = text:byte(i, i + 3)
        local v = (B64[a] or 0) << 18 | (B64[b] or 0) << 12 | (B64[c] or 0) << 6 | (B64[d] or 0)
        n = n + 1
        if d and d ~= 61 then out[n] = string.char(v >> 16 & 255, v >> 8 & 255, v & 255)
        elseif c and c ~= 61 then out[n] = string.char(v >> 16 & 255, v >> 8 & 255)
        else out[n] = string.char(v >> 16 & 255) end
    end
    return table.concat(out)
end
function LoadResourceFileBase64(resource, file) return cachedBase64(resource, file) end
function LoadResourceFile(resource, file)
    local b = cachedBase64(resource, file)
    return b and fromBase64(b)
end

-- json -------------------------------------------------------------------------------------
json = {}
local escapes = { ['"'] = '\\"', ['\\'] = '\\\\', ['\b'] = '\\b', ['\f'] = '\\f', ['\n'] = '\\n', ['\r'] = '\\r', ['\t'] = '\\t' }
local function quote(s)
    return '"' .. s:gsub('[%c"\\]', function(c) return escapes[c] or ('\\u%04x'):format(c:byte()) end) .. '"'
end
local function encode(v, depth)
    local t = type(v)
    if t == 'nil' then return 'null' end
    if t == 'boolean' then return tostring(v) end
    if t == 'string' then return quote(v) end
    if t == 'number' then
        if v ~= v or v == math.huge or v == -math.huge then return 'null' end
        return math.type(v) == 'integer' and ('%d'):format(v) or ('%.14g'):format(v)
    end
    if t ~= 'table' then error('json: a ' .. t .. ' cannot be sent', 0) end
    if depth > 32 then error('json: too many tables in tables', 0) end
    local n, count = rawlen(v), 0
    for _ in pairs(v) do count = count + 1 end
    local out = {}
    if count == n then
        for i = 1, n do out[i] = encode(v[i], depth + 1) end
        return '[' .. table.concat(out, ',') .. ']'
    end
    for k, x in pairs(v) do out[#out + 1] = quote(tostring(k)) .. ':' .. encode(x, depth + 1) end
    return '{' .. table.concat(out, ',') .. '}'
end
function json.encode(v) return encode(v, 0) end

local function decode(s)
    local at = 1
    local value
    local function space() at = s:find('[^ \t\r\n]', at) or #s + 1 end
    local function fail() error('json: not valid at ' .. at, 0) end
    local names = { b = '\b', f = '\f', n = '\n', r = '\r', t = '\t' }
    local function str()
        at = at + 1
        local out = {}
        while true do
            local stop = s:find('["\\]', at) or fail()
            out[#out + 1] = s:sub(at, stop - 1)
            at = stop + 1
            if s:sub(stop, stop) == '"' then return table.concat(out) end
            local c = s:sub(at, at)
            at = at + 1
            if c == 'u' then
                local code = tonumber(s:sub(at, at + 3), 16) or fail()
                at = at + 4
                if code >= 0xD800 and code < 0xDC00 and s:sub(at, at + 1) == '\\u' then
                    local low = tonumber(s:sub(at + 2, at + 5), 16) or fail()
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00)
                    at = at + 6
                end
                out[#out + 1] = utf8.char(code)
            else
                out[#out + 1] = names[c] or c
            end
        end
    end
    function value(depth)
        if depth > 32 then fail() end
        space()
        local c = s:sub(at, at)
        if c == '"' then return str() end
        if c == '{' or c == '[' then
            local out, n, close = {}, 0, c == '{' and '}' or ']'
            at = at + 1
            space()
            if s:sub(at, at) == close then at = at + 1 return out end
            while true do
                if c == '{' then
                    space()
                    if s:sub(at, at) ~= '"' then fail() end
                    local k = str()
                    space()
                    if s:sub(at, at) ~= ':' then fail() end
                    at = at + 1
                    out[k] = value(depth + 1)
                else
                    n = n + 1
                    out[n] = value(depth + 1)
                end
                space()
                local d = s:sub(at, at)
                at = at + 1
                if d == close then return out end
                if d ~= ',' then fail() end
            end
        end
        for word, v in pairs({ ['true'] = true, ['false'] = false }) do
            if s:sub(at, at + #word - 1) == word then at = at + #word return v end
        end
        if s:sub(at, at + 3) == 'null' then at = at + 4 return nil end
        local num = s:match('^-?%d+%.?%d*[eE]?[+-]?%d*', at) or fail()
        at = at + #num
        return tonumber(num) or fail()
    end
    local v = value(0)
    space()
    if at <= #s then fail() end
    return v
end
json.decode = decode

-- print and threads ------------------------------------------------------------------------
function print(...)
    local t = table.pack(...)
    for i = 1, t.n do t[i] = tostring(t[i]) end
    host('log', table.concat(t, ' ', 1, t.n))
end
local now = 0
function GetGameTimer() return now end
function GetCurrentResourceName() return RESOURCE end

local threads = {}
local function resume(t, ...)
    local ok, wait = coroutine.resume(t.co, ...)
    if not ok then
        host('error', tostring(wait))
        t.dead = true
    elseif coroutine.status(t.co) == 'dead' then
        t.dead = true
    else
        t.at = now + (tonumber(wait) or 0)
    end
end
function CreateThread(f)
    if type(f) ~= 'function' then error('CreateThread: a function is expected', 2) end
    if #threads >= 512 then error('CreateThread: 512 threads at most', 2) end
    local t = { co = coroutine.create(f), at = 0 }
    threads[#threads + 1] = t
    return t
end
function Wait(ms)
    local _, main = running()
    if main then error('Wait: only inside CreateThread or an event', 2) end
    return yield(ms or 0)
end
function SetTimeout(ms, f)
    CreateThread(function() Wait(ms) f() end)
end
Citizen = { CreateThread = CreateThread, Wait = Wait, SetTimeout = SetTimeout }

-- events -----------------------------------------------------------------------------------
local handlers, network, serial = {}, {}, 0
function AddEventHandler(name, f)
    if type(f) ~= 'function' then error('AddEventHandler: a function is expected', 2) end
    serial = serial + 1
    local h = { id = serial, name = name, f = f }
    handlers[name] = handlers[name] or {}
    table.insert(handlers[name], h)
    return h
end
function RemoveEventHandler(h)
    local list = type(h) == 'table' and handlers[h.name]
    for i = #(list or {}), 1, -1 do if list[i].id == h.id then table.remove(list, i) end end
end
function RegisterNetEvent(name, f)
    network[name] = true
    if f then return AddEventHandler(name, f) end
end
RegisterClientEvent = RegisterNetEvent
local function fire(name, from, args, n)
    for _, h in ipairs({ unpack(handlers[name] or {}) }) do
        local t = { co = coroutine.create(h.f), at = 0 }
        source = from
        resume(t, unpack(args, 1, n))
        if not t.dead then threads[#threads + 1] = t end
    end
end
function TriggerEvent(name, ...)
    local args = table.pack(...)
    fire(name, '', args, args.n)
    -- The other resources of this server get it on their next turn.
    -- Said one by one: a nil among them keeps its place.
    local out = {}
    for i = 1, args.n do
        local ok, text = pcall(encode, args[i], 0)
        out[i] = ok and text or 'null'
    end
    host('event', ('[%s,{"n":%d,"v":[%s]}]'):format(quote(tostring(name)), args.n, table.concat(out, ',')))
end
function TriggerServerEvent(name, ...)
    local args, out = table.pack(...), {}
    for i = 1, args.n do out[i] = encode(args[i], 0) end
    if host('server', tostring(name) .. '\t[' .. table.concat(out, ',') .. ']') ~= '1' then
        print('TriggerServerEvent: ' .. tostring(name) .. ' was not sent (60 KB at most, 256 waiting)')
    end
end
TriggerLatentServerEvent = function(name, _, ...) return TriggerServerEvent(name, ...) end

-- what the engine calls --------------------------------------------------------------------
function __tick(ms)
    now = tonumber(ms)
    -- Those started meanwhile wait for the next turn. The list stays whole until the end: the
    -- engine stops a turn that lasts too long, and only the thread then running is lost.
    for i = 1, #threads do
        local t = threads[i]
        if coroutine.status(t.co) == 'dead' then t.dead = true elseif t.at <= now then resume(t) end
    end
    local alive = {}
    for _, t in ipairs(threads) do if not t.dead then alive[#alive + 1] = t end end
    threads = alive
end
function __server(text)                       -- "name\tjson"
    local name, args = text:match('^([^\t]*)\t(.*)$')
    if not name or not network[name] then return end
    args = decode(args)
    -- A null inside the list leaves a hole: the highest index counts.
    local n = 0
    for k in pairs(args) do if type(k) == 'number' and k > n then n = k end end
    fire(name, 65535, args, n)
end
function __local(text)                        -- from another resource, or the engine
    local e = decode(text)
    fire(e[1], '', e[2].v or {}, e[2].n or 0)
end

-- players ----------------------------------------------------------------------------------
local function list() return decode(host('players')) end
function GetActivePlayers()
    local out = {}
    for i, p in ipairs(list()) do out[i] = p.id end
    return out
end
function PlayerId() return tonumber(host('me')) or -1 end
function GetPlayerServerId(id) return id end
function GetPlayerName(id)
    if id == PlayerId() then return host('myname') or '' end
    for _, p in ipairs(list()) do if p.id == id then return p.name end end
end
function GetPlayerPosition(id)               -- nil when it is not known
    if id == nil or id == PlayerId() then
        local p = host('position')
        if p then return decode(p) end
        return nil
    end
    for _, p in ipairs(list()) do if p.id == id then return { x = p.x, y = p.y, z = p.z, heading = p.heading } end end
end
function IsWorldReady() return host('ready') == '1' end
-- The language chosen in VIMP's launcher: en, fr, ru, it, es or de.
function GetLauncherLanguage() return host('language') or 'en' end
function GetOwnWeapon() return tonumber(host('weapon')) or 0 end

-- the game's own functions, on and off ------------------------------------------------------
-- Names: traffic, pedestrians, police, trains, boats. The server's settings come first at
-- each join; true, false, or nil to go back to them.
function SetGameFeature(name, on)
    return host('feature', tostring(name) .. '\t' .. (on == nil and '' or on and '1' or '0')) == '1'
end
function IsGameFeatureEnabled(name)
    local v = host('featured', tostring(name))
    if v == nil then return nil end
    return v == '1'
end

-- pages, drawn by the engine over the game --------------------------------------------------
-- Places and sizes are parts of the screen, 0 to 1. Colours are { r, g, b } or { r, g, b, a }.
local function rgba(c, alpha, default)
    c = type(c) == 'table' and c or default
    local a = (c[4] or 255) * (alpha or 255) // 255
    local function part(v) return ('%d'):format(math.max(0, math.min(255, floor(tonumber(v) or 0)))) end
    return table.concat({ part(c[1]), part(c[2]), part(c[3]), part(a) }, '\t')
end
local function num(v, default) return ('%.5f'):format(tonumber(v) or default) end
-- What a drawing can also have: its layer (higher ones over lower ones), a second colour
-- (backgroundColor2 / color2, downwards with `vertical`), only its edge (`line`), a soft edge (`soft`), a shape.
local function look(kind, o, more)
    local out = { kind, ('%d'):format(floor(tonumber(o.layer) or 0)) }
    local to = o.backgroundColor2 or o.color2
    if to then
        out[#out + 1] = 'to=' .. rgba(to, type(o.background2) == 'number' and o.background2 or type(o.background) == 'number' and o.background or o.alpha):gsub('\t', '.')
    end
    if o.vertical then out[#out + 1] = 'down' end
    if o.line then out[#out + 1] = ('line=%.5f'):format(o.line > 1 and o.line / 1080 or o.line) end
    if o.soft then out[#out + 1] = ('soft=%.5f'):format(o.soft > 1 and o.soft / 1080 or o.soft) end
    if o.shape then out[#out + 1] = 'shape=' .. tostring(o.shape):gsub('[^%a]', '') end
    if o.font == 'title' then out[#out + 1] = 'title' end
    if more then out[#out + 1] = more end
    return table.concat(out, '|')
end
local function element(id, kind, x, y, w, h, colour, size, align, radius, text)
    return host('draw', table.concat({ id, kind, num(x, 0), num(y, 0), num(w, 0), num(h, 0), colour, num(size, 0.02),
        align or 'left', num(radius, 0), (tostring(text or ''):gsub('\t', ' ')) }, '\t')) == '1'
end
local hits, serial = {}, 0
local function hotspot(id,x,y,w,h,o)
    hits[id] = nil
    if not o.click then return end
    serial = serial + 1
    hits[id] = {x=x,y=y,w=w,h=h,name=o.click,z=o.layer or 0,order=serial}
end
local function normal(v) return v and v > 1 and v/1080 or v end
local function clean(id) return (tostring(id):gsub('[%c]', ' ')) end
local function strip(text) return (tostring(text or ''):gsub('%^%d', '')) end

function SetOverlayText(id, text, x, y, o)
    o = o or {}
    id = clean(id)
    local size = normal(tonumber(o.size)) or 0.02
    local w, h = tonumber(o.width) or 0.5, tonumber(o.height) or size * 1.5
    hotspot(id,x,y,w,h,o)
    if o.background and o.background ~= 0 then
        local solid = type(o.background) == 'number' and o.background or floor((o.alpha or 255) * 0.6)
        element(id .. '#back', ('rect|%d'):format(floor(tonumber(o.layer) or 0)), x, y, w, h, rgba(o.backgroundColor, solid, { 0, 0, 0 }), 0, nil, normal(o.radius))
    else
        host('undraw', id .. '#back')
    end
    -- One line in the middle of the height the script gave; else from the top, on as many lines as it takes.
    local middle = o.height and not tostring(text or ''):find('\n', 1, true) and not o.wrap and 'middle' or nil
    return element(id, look(o.bold and 'bold' or 'text', { layer = o.layer, font = o.font }, middle), (x or 0) + (o.background and 0.004 or 0), y, w, h,
        rgba(o.color, o.alpha, { 255, 255, 255 }), size, o.align, 0, strip(text))
end
-- How wide a text is (a part of the screen's width). font: 'title' for the narrow one of the titles.
function MeasureText(s, size, font)
    return tonumber(host('measure', ('%.5f\t%s\t%s\t%s'):format(normal(tonumber(size)) or 0.02, font == 'bold' and '1' or '0',
        font == 'title' and '1' or '0', strip(s)))) or 0
end
function RemoveOverlayText(id)
    id = clean(id)
    host('undraw', id .. '#back')
    hits[id] = nil
    host('undraw', id)
end
function SetOverlayRect(id, x, y, w, h, o)
    o = o or {}
    id = clean(id)
    hotspot(id,x,y,w,h,o)
    local alpha = type(o.background)=='number' and o.background or o.alpha
    return element(id, look('rect', o), x, y, w, h, rgba(o.backgroundColor or o.color or o, alpha, {0,0,0,180}), 0, nil, normal(o.radius))
end
RemoveOverlayRect = RemoveOverlayText

-- ShowPage('menu', { title = '...', text = '...', progress = 0.4, x =, y =, w =, h =, color =, accent = })
local PARTS = { 'back', 'line', 'title', 'text', 'track', 'bar' }
function ShowPage(id, o)
    o = o or {}
    id = 'page:' .. clean(id) .. ':'
    local w, h = tonumber(o.w) or 0.44, tonumber(o.h) or 0.5
    local x, y = tonumber(o.x) or (1 - w) / 2, tonumber(o.y) or (1 - h) / 2
    local full = w >= 1 and h >= 1
    local pad = full and 0.06 or 0.022
    local layer = ('|%d'):format(floor(tonumber(o.layer) or 20))
    element(id .. 'back', 'rect' .. layer, x, y, w, h, rgba(o.color, o.alpha, { 18, 10, 30, 235 }), 0, nil, full and 0 or 0.012)
    element(id .. 'line', 'rect' .. layer, x, y, w, 0.004, rgba(o.accent, 255, { 233, 30, 140 }))
    element(id .. 'title', 'bold' .. layer, x + pad, y + pad, w - 2 * pad, 0.06, rgba(o.titleColor, 255, { 255, 255, 255 }), 0.036, o.align, 0, strip(o.title))
    local bottom = o.progress and 0.05 or 0
    element(id .. 'text', 'text' .. layer, x + pad, y + pad + 0.07, w - 2 * pad, math.max(0.02, h - 2 * pad - 0.07 - bottom),
        rgba(o.textColor, 255, { 220, 210, 232 }), o.size or 0.022, o.align, 0,
        strip(type(o.text) == 'table' and table.concat(o.text, '\n') or o.text))
    if o.progress then
        local p = math.max(0, math.min(1, tonumber(o.progress) or 0))
        element(id .. 'track', 'rect' .. layer, x + pad, y + h - pad - 0.01, w - 2 * pad, 0.01, rgba(nil, 255, { 70, 70, 89 }), 0, nil, 0.005)
        element(id .. 'bar', 'rect' .. layer, x + pad, y + h - pad - 0.01, (w - 2 * pad) * p, 0.01, rgba(o.accent, 255, { 233, 30, 140 }), 0, nil, 0.005)
    else
        host('undraw', id .. 'track')
        host('undraw', id .. 'bar')
    end
end
function HidePage(id)
    for _, part in ipairs(PARTS) do host('undraw', 'page:' .. clean(id) .. ':' .. part) end
end
-- A loading page over the whole screen.
function ShowLoading(title, text, progress)
    ShowPage('loading', { title = title or 'VIEngine', text = text, progress = progress or 0, x = 0, y = 0, w = 1, h = 1,
        color = { 14, 8, 26, 255 }, align = 'center' })
end
function HideLoading() HidePage('loading') end
-- The line of the engine's own loading screen while the player joins (nil: its own again).
function SetLoadingStatus(text) host('status', strip(text)) end
-- The server's loading screen stays after the player is in the world, until this script says go: call
-- SetLoadingScreenHeld(true) when the resource starts, then ShutdownLoadingScreen() when its own screen is
-- ready (VIMPFreeroam: when its menu shows). It goes by itself a minute after the player is in the world.
function SetLoadingScreenHeld(on) return host('loadhold', on == false and '0' or '1') == '1' end
function ShutdownLoadingScreen() return SetLoadingScreenHeld(false) end
local notice, noticeParts = 0, {}
-- A small card at the right edge of the screen, in the menus' theme (dark, a pink bar), gone after five seconds.
function ShowNotification(title, text)
    if text == nil then title, text = 'VIEngine', title end
    notice = notice + 1
    local mine = notice
    -- The same ids are written again (a second one in the same moment showed over the first one when the old
    -- parts were removed first); only the ids this one does not use go.
    local old = noticeParts
    noticeParts = {}
    local w, h = GetActiveScreenResolution()
    if not w or w <= 0 or not h or h <= 0 then w, h = 1920, 1080 end
    local T, ratio = 736, w / h
    local function fx(v) return v / T / ratio end
    local function fy(v) return v / T end
    local width, pad, size = 236, 14, 13
    local lines, line = {}, ''
    for word in tostring(text):gsub('%c', ' '):gmatch('%S+') do
        local try = line == '' and word or line .. ' ' .. word
        if line ~= '' and MeasureText(try, fy(size)) * T * ratio > width - 2 * pad then lines[#lines + 1], line = line, word else line = try end
    end
    if line ~= '' then lines[#lines + 1] = line end
    while #lines > 6 do lines[#lines] = nil end
    local height = 36 + #lines * 17
    local x, y = T * ratio - width - 14, 96
    local function rect(id, rx, ry, rw, rh, color, alpha, o)
        noticeParts[id] = true
        o = o or {}
        SetOverlayRect(id, fx(rx), fy(ry), fx(rw), fy(rh), { backgroundColor = color, background = alpha, radius = fy(o.radius or 0), line = o.line and fy(o.line), layer = 45 })
    end
    local function words(id, s, tx, ty, tw, th, tsize, color, font)
        noticeParts[id] = true
        SetOverlayText(id, s, fx(tx), fy(ty), { width = fx(tw), height = fy(th), size = fy(tsize), color = color, font = font, layer = 47 })
    end
    rect('notice_b', x, y, width, height, { 23, 24, 42 }, 242, { radius = 9 })
    rect('notice_o', x, y, width, height, { 84, 222, 250 }, 14, { radius = 9, line = 1.5 })
    rect('notice_a', x + 6, y + 8, 3, height - 16, { 255, 92, 190 }, 255, { radius = 1.5 })
    words('notice_t', tostring(title):upper(), x + pad + 6, y + 7, width - 2 * pad - 6, 20, 16, { 255, 255, 255 }, 'title')
    for i, l in ipairs(lines) do words('notice_l' .. i, l, x + pad + 6, y + 29 + (i - 1) * 17, width - 2 * pad - 6, 17, size, { 200, 204, 228 }) end
    for id in pairs(old) do
        if not noticeParts[id] then RemoveOverlayText(id) end
    end
    SetTimeout(5000, function()
        if notice == mine then
            for id in pairs(noticeParts) do RemoveOverlayText(id) end
            noticeParts = {}
        end
    end)
end


-- Client commands and input. Only the engine can dispatch a physical input event.
local commands, editor, captured, hovered, pressed = {}, nil, false, nil, nil
function RegisterCommand(name, callback)
    assert(type(callback)=='function', 'command callback required')
    name = name:lower()
    if host('command',name) ~= '1' then return false end
    commands[name] = callback
    return true
end
-- A key for a command of this resource. The player sees it in the pause menu (KEYBOARD) and may choose
-- another one, kept for the next times. '+name': '+name' runs when the key goes down, '-name' when it comes up.
function RegisterKeyMapping(command, description, device, key)
    device = tostring(device or 'keyboard'):lower()
    if device ~= 'keyboard' and device ~= 'mouse_button' or type(command) ~= 'string' then return false end
    return host('bind', table.concat({ command, (tostring(description or command):gsub('%c', ' ')), tostring(key or '') }, '\t')) == '1'
end
-- The key a command is on now ('F3', '' for none), nil for no such command.
function GetKeyForCommand(command) return host('keyof', tostring(command)) end
local function execute(line)
    local name, rest=line:match('^%s*/?([^%s]+)%s*(.*)$')
    local callback=name and commands[name:lower()]
    if not callback then return false end
    local args={}
    for word in rest:gmatch('%S+') do args[#args+1]=word end
    local t={co=coroutine.create(callback),at=0}
    resume(t,0,args,line)
    if not t.dead then threads[#threads+1]=t end
    return true
end
function ExecuteCommand(line)
    if execute(line) then return true end
    local name=line:match('^%s*/?([^%s]+)')
    local owner=name and host('resolve',name:lower())
    if not owner then return false end
    TriggerEvent('__command',owner,line)
    return true
end
AddEventHandler('__command',function(owner,line)
    if owner==RESOURCE then execute(line) end
end)
-- The server's minimap drawn by the engine, anew for each picture shown: it moves as smoothly as the game. o: x, y, w,
-- h (0..1 of the screen), zoom, blips and destination ({ x =, y = }, in the world), players (false: not shown), hidden
-- (ids of players not shown), headingSign, footOffset, carOffset (degrees); nil: not shown any more. The map is the
-- resource's own files: tiles/tiles.txt and tiles/<level>_<x>_<y>.jpg, 512 x 512, in its manifest's "files".
-- False: not possible here (no tiles on this PC). With vimp_minimap = off in server.cfg nothing is drawn.
function SetEngineMinimap(o)
    if not o then return host('minimap', '') == '1' end
    local function at(p) return ('%.2f %.2f'):format(p.x, p.y) end
    local blips, hidden = {}, {}
    for _, b in ipairs(o.blips or {}) do
        if tonumber(b.x) and tonumber(b.y) then blips[#blips + 1] = at(b) end
    end
    for _, id in ipairs(o.hidden or {}) do hidden[#hidden + 1] = tostring(id) end
    return host('minimap', ('%.5f %.5f %.5f %.5f %.3f %d %.2f %.2f %d\t%s\t%s\t%s'):format(o.x, o.y, o.w, o.h, o.zoom or 1,
        (o.headingSign or -1) < 0 and -1 or 1, o.footOffset or 0, o.carOffset or 0, o.players == false and 0 or 1,
        table.concat(blips, ' '), o.destination and at(o.destination) or '', table.concat(hidden, ' '))) == '1'
end
function IsPauseMenuOpen() return host('pause')=='1' end
-- VIMP's own pause menu (Escape): opened on a tab ('session', 'friends', 'keyboard'...); off, the game's own
-- menu is back; a button of the server's in it, which runs a command.
function OpenPauseMenu(tab) TriggerEvent('VIMP:openPause', tab) end
function SetPauseMenuEnabled(on) TriggerEvent('VIMP:pauseEnabled', on ~= false) end
function AddPauseMenuButton(label, command) TriggerEvent('VIMP:pauseButton', tostring(label), tostring(command)) end
function IsTextInputOpen() return host('typing')=='1' end
function SetKeyboardCapture(on)
    if editor or host('capture',on and 'menu' or 'off')~='1' then return false end
    captured=not not on
    hovered=nil
    return true
end
local function renderInput()
    local o=editor.options
    if o.draw then return o.draw(editor.value) end
    SetOverlayText('__editor',(o.prompt or '')..editor.value..'|',o.x or .05,o.y or .7,
        {background=true,width=o.width or .6,size=o.size or .022,layer=40})
end
-- options: prompt, maxLength, x, y, width, size; draw(text) to draw it oneself; key(key, text) gets Tab, Up
-- and Down and may give a new text back.
function OpenTextInput(options,callback)
    if editor or type(callback)~='function' or type(options)~='table' then return false end
    local limit=math.max(1,math.min(512,math.floor(tonumber(options.maxLength) or 100)))
    if host('capture','text')~='1' then return false end
    editor={options=options,callback=callback,value='',limit=limit}
    renderInput()
    return true
end
-- Closes this resource's own text input, as Escape would: the callback gets nil.
function CloseTextInput()
    if not editor then return false end
    __input('ESCAPE')
    return true
end
function __input(key)
    if key=='LOST' then captured=false end
    if editor then
        if key=='RETURN' or key=='ESCAPE' or key=='LOST' then
            local e=editor
            editor=nil
            if not e.options.draw then RemoveOverlayText('__editor') end
            host('capture',captured and 'menu' or 'off')
            e.callback(key=='RETURN' and e.value or nil)
        elseif key=='BACK' then
            local at=utf8.offset(editor.value,-1)
            if at then editor.value=editor.value:sub(1,at-1) end
            renderInput()
        elseif (key=='TAB' or key=='UP' or key=='DOWN') and editor.options.key then
            -- the script's own use of them: what it gives back is the new text
            local new=editor.options.key(key,editor.value)
            if type(new)=='string' and utf8.len(new) and utf8.len(new)<=editor.limit then editor.value=new end
            renderInput()
        elseif key:sub(1,5)=='char:' and utf8.len(editor.value)<editor.limit then
            editor.value=editor.value..key:sub(6)
            renderInput()
        end
        if key~='LOST' then return end
    end
    if key:sub(1,4)=='run:' then
        local cmd=key:sub(5)
        if not captured or cmd:sub(1,1)=='-' then execute(cmd) end
        return
    end
    if not captured and key~='LOST' then return end
    local kind,x,y=key:match('^(%a+):([^:]+):([^:]+)$')
    if kind=='drag' then
        -- the mouse moves with its button down: what it was pressed on, and by how much
        x,y=tonumber(x),tonumber(y)
        if pressed then
            fire('onOverlayDrag','',{pressed.name,x-pressed.x,y-pressed.y},3)
            pressed.x,pressed.y=x,y
        end
    elseif kind=='click' or kind=='hover' then
        x,y=tonumber(x),tonumber(y)
        local best
        for _,v in pairs(hits) do
            if x>=v.x and x<v.x+v.w and y>=v.y and y<v.y+v.h and
                (not best or v.z>best.z or v.z==best.z and v.order>best.order) then best=v end
        end
        local name=best and best.name
        if kind=='click' then pressed=name and {name=name,x=x,y=y} or nil else pressed=nil end
        if kind=='click' and name then fire('onOverlayClick','',{name,x,y},3)
        elseif kind=='hover' and name~=hovered then
            hovered=name
            if name then fire('onOverlayHover','',{name,x,y},3) end
        end
    else
        fire('onKeyDown','',{key},1)
    end
end

function GetPlayerMapPositions()
    local players=list()
    local p=GetPlayerPosition()
    if p then p.me=true p.id=PlayerId() p.name=GetPlayerName(p.id) players[#players+1]=p end
    return players
end
function GetActiveScreenResolution()
    local w,h=(host('screen') or ''):match('^(%d+) (%d+)$')
    return tonumber(w),tonumber(h)
end
-- Copies this player's place ("x = ..., y = ..., z = ..., heading = ...") to the clipboard; returns the text.
function CopyOwnPosition() return host('copyplace') end
function IsUsingController() return host('device')~='keyboard' end
function GetControllerStyle() return host('device') end
function SetOverlayImageView(id,x,y,h)
    return host('view',clean(id)..'\t'..table.concat({x,y,0,h},' '))=='1'
end
function SetOverlayClip(id,x,y,w,h)
    return host('clip',clean(id)..'\t'..table.concat({x,y,w,h},' '))=='1'
end

function SetOverlayImage(id,data,w,h,x,y,o)
    o=o or {}
    return host('draw',table.concat({clean(id),('image|%d'):format(floor(tonumber(o.layer) or 0)),x,y,o.width or 0,o.height or .1,
        255,255,255,o.alpha or 255,w,o.align or 'left',h,data},'\t'))=='1'
end
RemoveOverlayImage=RemoveOverlayText
-- A .jpg or .png file (base64 of its bytes). options: width, height, alpha, layer, clip = { x, y, w, h }.
function SetOverlayPicture(id,file,x,y,o)
    o=o or {}
    local good=host('draw',table.concat({clean(id),('picture|%d'):format(floor(tonumber(o.layer) or 0)),x,y,o.width or 0,o.height or .1,
        255,255,255,floor(o.alpha or 255),0,'left',0,file},'\t'))=='1'
    if good and o.clip then SetOverlayClip(id,o.clip[1],o.clip[2],o.clip[3],o.clip[4]) end
    return good
end
-- A picture turned clockwise (radians) around a point of the screen; round: its clip's corners.
function SetOverlayRotation(id,angle,x,y,round)
    return host('turn',clean(id)..'\t'..table.concat({angle,x or 0,y or 0,normal(round) or 0},' '))=='1'
end

-- The game's functions. Each is called on the game's own thread: an answer takes a moment, and is
-- nil while the game is loading. `game` gives the text back.
local BY_HASH, KINDS = {}, {}
local function word(v, kind)
    if kind == 'b' then return (v == true or type(v) == 'number' and v ~= 0) and '1' or '0' end
    if kind == 'f' then return ('%.9g'):format(tonumber(v) or 0) end
    if math.type(v) == 'integer' then return ('%d'):format(v) end
    if math.type(v) == 'float' then return v == floor(v) and ('%.0f'):format(v) or ('%.9g'):format(v) end
    return (tostring(v):gsub('[|%c]', ''))
end
local function spot(x, y, z)
    if type(x) == 'table' then x, y, z = x.x or x[1], x.y or x[2], x.z or x[3] end
    return ('%.9g %.9g %.9g'):format(tonumber(x) or 0, tonumber(y) or 0, tonumber(z) or 0)
end
local function game(op, ...) return host('game', op .. '\t' .. table.concat({ ... }, '|')) end
local function vector(text)
    local x, y, z = (text or ''):match('^(%S+) (%S+) (%S+)$')
    if x then return vector3(tonumber(x), tonumber(y), tonumber(z)) end
end
for name, hash, kinds, result in host('natives'):gmatch('(%S+) (%S+) (%S+) (%S+)\n') do
    kinds = kinds:gsub('[%d%-FK]', '')
    local function call(...)
        local given, out, at = table.pack(...), {}, 1
        for kind in kinds:gmatch('.') do
            local v = given[at]
            if kind == 'v' then
                out[#out + 1] = spot(v, given[at + 1], given[at + 2])
                at = at + (type(v) == 'table' and 1 or 3)
            else
                out[#out + 1] = word(v == nil and (kind == 'b' and false or 0) or v, kind)
                at = at + 1
            end
        end
        local answer = game(name, unpack(out))
        if result == 'n' or result == 'x' then return answer ~= nil end
        if result == 'b' then return answer == '1' end
        if result == 'v' then return vector(answer) end
        if result == 'f' then return answer and tonumber(answer) + 0.0 end
        return tonumber(answer)
    end
    _G[name], BY_HASH[tonumber(hash)], KINDS[name] = call, call, true
end
-- By its hash: only those this build knows, the same as by name.
function InvokeNative(hash, ...)
    local call = BY_HASH[hash]
    if not call then error(('InvokeNative: 0x%016X is not one of the functions scripts may call'):format(hash), 2) end
    return call(...)
end
Citizen.InvokeNative = InvokeNative
-- What an answer is read as: each function knows its own here.
for _, kind in ipairs({ 'Long', 'Integer', 'Float', 'String', 'Vector' }) do Citizen['ResultAs' .. kind] = function() end end
Citizen.ReturnResultAnyway = Citizen.ResultAsLong
function IsNativeAvailable(name) return host('native', tostring(name)) == '1' end

-- A player's character is their id plus one. The game's other entities are numbers from 65536.
function GetPlayerPed(id)
    if id == -1 then id = PlayerId() end
    return GetPlayerPosition(id) and id + 1 or 0
end
function PlayerPedId() return GetPlayerPed(PlayerId()) end
local function player(ped) return math.type(ped) == 'integer' and ped > 0 and ped < 65536 and ped - 1 end
function GetEntityCoords(e)
    if player(e) then
        local p = GetPlayerPosition(e - 1)
        if not p then return nil end
        local v = vector3(p.x, p.y, p.z)
        v.heading = p.heading
        return v
    end
    return e and e ~= 0 and vector(game('coords', word(e))) or nil
end
function DoesEntityExist(e)
    if player(e) then return GetPlayerPosition(e - 1) ~= nil end
    return math.type(e) == 'integer' and e ~= 0 and game('exists', word(e)) == '1'
end
function GetEntityHeading(e)
    if e == PlayerPedId() then
        return tonumber(host('facing'))   -- never asked of the game: each wait held every script
    end
    local p = player(e) and GetPlayerPosition(e - 1)
    if p and p.heading then return p.heading end
    return e and e ~= 0 and tonumber(game('heading', word(e))) or nil
end
function SetEntityCoords(e, x, y, z)
    if not e or e == 0 then return false end
    if game('place', word(e), spot(x, y, z)) == '1' then return true end
    if type(x) == 'table' then x, y, z = x.x, x.y, x.z end
    return e == PlayerPedId() and host('move', ('%f %f %f'):format(x, y, z)) == '1'
end
SetEntityCoordsNoOffset, SetPedCoordsKeepVehicle = SetEntityCoords, SetEntityCoords
function SetEntityHeading(e, h)
    if not e or e == 0 then return false end
    if game('turn', word(e), word(h, 'f')) == '1' then return true end
    return e == PlayerPedId() and host('face', tostring(h)) == '1'
end
function TeleportPlayer(x, y, z, heading)
    local ped = PlayerPedId()
    local ok = SetEntityCoords(ped, x, y, z)
    if type(x) == 'table' then heading = heading or y or x.w end
    if ok and heading then SetEntityHeading(ped, heading) end
    return ok
end

-- health ------------------------------------------------------------------------------------
local function ownHealth()
    local now, full = (host('health') or ''):match('^(%-?%d+) (%d+)$')
    return tonumber(now), tonumber(full)
end
-- This player's stamina and armour, read by the engine every 100 ms: { stamina, maxStamina, armour,
-- slot0, maxSlot0, slot1, maxSlot1 } (a field is nil when the game did not say it); nil when unknown.
function GetOwnVitals()
    local text = host('vitals')
    if not text then return nil end
    local v, i = {}, 0
    for w in text:gmatch('%S+') do i = i + 1 v[i] = tonumber(w) end
    if i ~= 7 then return nil end
    return v
end
-- Network debug (VI Launcher, Settings > Advanced): the lines not read yet, oldest first; nil when it is off.
-- One resource reads them (VIMPServer's F2 console): a line is given once.
function GetNetworkDebug()
    local text = host('netdebug')
    if not text then return nil end
    local out = {}
    for line in text:gmatch('[^\n]+') do out[#out + 1] = line end
    return out
end
-- The model of the vehicle this player is in, without waiting for the game: 0 on foot, nil when unknown.
function GetOwnVehicleModel() return tonumber(host('carmodel')) end
-- The vehicle this player is in, read by the engine every 100 ms: { speed (metres a second), engine (its
-- condition, 0..1), fuel (what is left, 0..1; nil without a tank), driver }; nil on foot or when unknown.
function GetOwnDrive()
    local speed, engine, fuel, driver = (host('drive') or ''):match('^(%S+) (%S+) (%S+) (%S+)$')
    speed = tonumber(speed)
    if not speed then return nil end
    return { speed = speed, engine = tonumber(engine), fuel = tonumber(fuel), driver = driver == '1' }
end
function GetEntityHealth(e)
    if e == PlayerPedId() then return (ownHealth()) end
    if player(e) then
        for _, p in ipairs(list()) do if p.id + 1 == e then return p.health end end
        return nil
    end
    return e and e ~= 0 and tonumber(game('health', word(e))) or nil
end
local fullHealth = GetEntityMaxHealth
function GetEntityMaxHealth(e)
    if e == PlayerPedId() then local _, full = ownHealth() return full end
    return fullHealth(e)
end
function SetEntityHealth(e, health)
    if not e or e == 0 or not tonumber(health) then return false end
    if e == PlayerPedId() then return host('heal', tostring(floor(health))) == '1' end
    return game('sethealth', word(e), word(floor(health))) == '1'
end
function IsEntityDead(e)
    local health = GetEntityHealth(e)
    if player(e) then return health ~= nil and health <= 0 end
    return e and e ~= 0 and game('dead', word(e)) == '1' or false
end
IsPedDeadOrDying, IsPlayerDead = IsEntityDead, function(id) return IsEntityDead(GetPlayerPed(id)) end
-- The game's own minimap (a resource that draws its own turns it off); nothing: whether it is shown.
function DisplayRadar(on) return host('radar', on and '1' or '0') == '1' end
function IsRadarDisplayed() return host('radar', '?') == '1' end
function KillOwnPlayer() return host('heal', '0') == '1' end
function ResurrectPlayer(x, y, z, heading)
    if game('revive') ~= '1' then return false end
    if x then TeleportPlayer(x, y, z, heading) end
    return true
end
NetworkResurrectLocalPlayer = ResurrectPlayer
function GetLastAttacker()                    -- id, milliseconds ago; 0, -1 for nobody
    local id, ago = (host('attacker') or ''):match('^(%d+) (%d+)$')
    return tonumber(id) or 0, tonumber(ago) or -1
end
local invincible = false
function SetPlayerInvincible(on)
    if type(on) == 'number' then return false end
    local ok = SetEntityInvincible(PlayerPedId(), on)
    if ok then invincible = not not on end
    return ok
end
function GetPlayerInvincible() return invincible end
-- Where this player comes back after a death; nothing: where the game says.
function SetRespawnPoint(x, y, z, heading)
    if not x then return game('respawn') ~= nil end
    if type(x) == 'table' then heading = y or x.w x, y, z = x.x, x.y, x.z end
    return game('respawn', spot(x, y, z), word(heading or 0, 'f')) == '1'
end
function ClearRespawnPoint() return SetRespawnPoint() end
-- true after a death: this player stays dead (hidden, for the others too) until HoldRespawn(false).
function HoldRespawn(on) return game('holdrespawn', on and '1' or '0') == '1' end

-- what is around ------------------------------------------------------------------------------
local KIND = { CPed = 1, CVehicle = 2, CObject = 3 }
local function near(kind, at, radius)
    local out = {}
    at = at or GetEntityCoords(PlayerPedId())
    if not at then return out end
    for n in (game('near', tostring(kind), spot(at), word(radius, 'f')) or ''):gmatch('%S+') do out[#out + 1] = tonumber(n) end
    return out
end
function GetGamePool(name)                    -- CPed, CVehicle or CObject, 300 m around
    return near(KIND[name] or error('GetGamePool: CPed, CVehicle or CObject', 2), nil, 300)
end
function GetPedsInArea(at, radius) return near(1, at, radius) end
function GetVehiclesInArea(at, radius) return near(2, at, radius) end
function GetObjectsInArea(at, radius) return near(3, at, radius) end
GetAllPeds = function() return GetGamePool('CPed') end
GetAllVehicles = function() return GetGamePool('CVehicle') end
GetAllObjects = function() return GetGamePool('CObject') end
local function closest(kind, x, y, z, radius, model)
    local at = x
    if type(x) == 'table' then radius, model = y, z elseif x then at = vector3(x, y, z) else at = GetEntityCoords(PlayerPedId()) end
    local best, far, own = 0, nil, PlayerPedId()
    for _, e in ipairs(near(kind, at, radius or 10)) do
        if e ~= own and (not model or model == 0 or GetEntityModel(e) == model) then
            local p = GetEntityCoords(e)
            local d = p and #(p.xyz - vector3(at))
            if d and (not far or d < far) then best, far = e, d end
        end
    end
    return best, far
end
function GetClosestPed(...) return closest(1, ...) end
function GetClosestVehicle(...) return closest(2, ...) end
function GetClosestObject(...) return closest(3, ...) end
function GetPlayersInRadius(radius, at)
    at = vector3(at or GetEntityCoords(PlayerPedId()) or {})
    local out = {}
    for _, p in ipairs(list()) do if #(vector3(p.x, p.y, p.z) - at) <= radius then out[#out + 1] = p.id end end
    return out
end
function GetClosestPlayer(at)
    at = vector3(at or GetEntityCoords(PlayerPedId()) or {})
    local best, far = -1, -1
    for _, p in ipairs(list()) do
        local d = #(vector3(p.x, p.y, p.z) - at)
        if best == -1 or d < far then best, far = p.id, d end
    end
    return best, far
end
function GetEntityForwardVector(e)
    local h = GetEntityHeading(e) or 0
    return vector3(-math.sin(h), math.cos(h), 0)
end
function GetOffsetFromEntityInWorldCoords(e, x, y, z)
    local at = GetEntityCoords(e)
    if not at then return nil end
    if type(x) == 'table' then x, y, z = x.x, x.y, x.z end
    local f = GetEntityForwardVector(e)
    return vector3(at.x + f.y * x + f.x * y, at.y - f.x * x + f.y * y, at.z + z)
end
function GetEntitySpeed(e)
    local v = GetEntityVelocity(e)
    return v and #v or 0.0
end
function IsEntityAPed(e) return GetEntityType(e) == 1 end
function IsEntityAVehicle(e) return GetEntityType(e) == 2 end
function IsEntityAnObject(e) return GetEntityType(e) == 3 end
function GetAimedEntity() return tonumber(game('aimed')) or 0 end
function TaskGoStraightToCoord(ped, x, y, z, pace)
    if type(x) == 'table' then pace = y x, y, z = x.x, x.y, x.z end
    return game('goto', word(ped), spot(x, y, z), word(pace or 1, 'f')) == '1'
end
TaskGoToCoord = TaskGoStraightToCoord

-- players -------------------------------------------------------------------------------------
function GetPlayerFromServerId(id) return id end
function NetworkIsPlayerActive(id) return id == PlayerId() or GetPlayerName(id) ~= nil end
function NetworkIsSessionStarted() return PlayerId() ~= -1 end
function NetworkGetPlayerIndexFromPed(ped) return player(ped) or -1 end
function IsPedAPlayer(ped) return player(ped) and DoesEntityExist(ped) or false end
function GetNumberOfPlayers() return #list() + 1 end

-- vehicles ------------------------------------------------------------------------------------
local function catalogue(name)
    local out
    return function()
        if not out then
            out = {}
            for spec, label in host('list', name):gmatch('([^\t\r\n]+)\t([^\r\n]+)') do out[#out + 1] = { label = label, spec = spec } end
        end
        return out
    end
end
GetVehicleList, GetWeaponList = catalogue('vehicles'), catalogue('weapons')
function IsVehicleSpawnSupported() return IsNativeAvailable('GetVehicleModelFromSpec') end
-- In front of the player, or at a place. Its model's key, false when refused: it appears a moment later.
function RequestVehicleSpawn(spec) return game('queuecar', word(spec or '')) == '1' end
function SpawnVehicle(spec, x, y, z, heading)
    local args = { word(spec) }
    if x then
        if type(x) == 'table' then heading = y or x.w x, y, z = x.x, x.y, x.z end
        args[2], args[3] = spot(x, y, z), word(heading or 0, 'f')
    end
    return tonumber(game('spawn', unpack(args))) or false
end
-- The same, and waits for the vehicle: inside a thread. 0 when it did not appear.
function CreateVehicle(spec, x, y, z, heading)
    if type(x) == 'table' then heading = y or x.w x, y, z = x.x, x.y, x.z end
    local at = vector3(x, y, z)
    local before = {}
    for _, e in ipairs(near(2, at, 10)) do before[e] = true end
    local model = SpawnVehicle(spec, x, y, z, heading)
    if not model then return 0 end
    local started = GetGameTimer()
    while GetGameTimer() - started < 20000 do
        Wait(200)
        for _, e in ipairs(near(2, at, 10)) do
            if not before[e] and GetEntityModel(e) == model then return e end
        end
    end
    return 0
end
function DeleteVehicle(e) return e and e ~= 0 and game('unspawn', word(e)) == '1' end
DeleteEntity = function(e) return IsEntityAVehicle(e) and DeleteVehicle(e) end
local vehicleIn = GetVehiclePedIsIn
function GetVehiclePedIsIn(ped, last) return vehicleIn(ped, last) or 0 end
--- The heading of the vehicle this player is in, without waiting for the game; nil on foot.
function GetOwnVehicleHeading() return tonumber(host('carheading')) end
IsPedInAnyVehicle = IsPedSittingInAnyVehicle
function GetOwnVehicle() return GetVehiclePedIsIn(PlayerPedId()) end
local function ownVehicle(f)
    return function(...)
        local car = GetOwnVehicle()
        return car ~= 0 and f(car, ...)
    end
end
function GetVehicleLook(car)                  -- { preset = hash, items = { hash... } }
    local out
    for n in (game('look', word(car)) or ''):gmatch('%S+') do
        if out then out.items[#out.items + 1] = tonumber(n) else out = { preset = tonumber(n), items = {} } end
    end
    return out
end
function SetOwnVehicleIndicators(mode)
    return game('indicators', word(mode)) == '1'
end
function SetOwnVehicleLights(mode, high, left, right)
    if mode ~= 0 and mode ~= 1 and mode ~= 2 then return false end
    if high and mode ~= 2 then return false end
    local mask = mode + (high and 4 or 0) + (left and 8 or 0) + (right and 16 or 0)
    return game('ownlights', tostring(math.floor(mask))) == '1'
end
function SetVehiclePreset(car, preset) return game('preset', word(car), word(preset)) == '1' end
function AddVehicleItem(car, item, on) return game(on == false and 'unitem' or 'item', word(car), word(item)) == '1' end
function RemoveVehicleItem(car, item) return AddVehicleItem(car, item, false) end
function SetVehicleLook(car, look)            -- as GetVehicleLook gives it; inside a thread
    if look.preset and look.preset ~= 0 then SetVehiclePreset(car, look.preset) Wait(1500) end
    local have, want = {}, {}
    for _, i in ipairs((GetVehicleLook(car) or { items = {} }).items) do have[i] = true end
    for _, i in ipairs(look.items or {}) do want[i] = true end
    for i in pairs(have) do if not want[i] then RemoveVehicleItem(car, i) end end
    for i in pairs(want) do if not have[i] then AddVehicleItem(car, i) end end
end
RepairOwnVehicle = ownVehicle(SetVehicleFixed)
SetOwnVehicleDirt = ownVehicle(SetVehicleDirtLevel)
SetOwnVehiclePreset = ownVehicle(SetVehiclePreset)
AddOwnVehicleItem = ownVehicle(AddVehicleItem)
GetOwnVehicleLook = ownVehicle(GetVehicleLook)

-- weapons and clothes ----------------------------------------------------------------------------
-- With its ammunition, in the hand unless `equip` is false.
function GiveWeapon(spec, equip) return game('give', word(spec), equip == false and '0' or '1') == '1' end
function SetCurrentPedWeapon(ped, spec) return ped == PlayerPedId() and game('equip', word(spec)) == '1' end
function GiveWeaponToPed(ped, spec) return ped == PlayerPedId() and GiveWeapon(spec) end
-- Another character for this player, seen by everyone: a model's name or number; nothing: the server's.
-- Takes a moment: wait while IsChangingCharacter(). Never at the wheel of a vehicle.
function SetPlayerCharacter(model) return game('character', word(model or '')) == '1' end
function GetPlayerCharacter() return tonumber(game('owncharacter') or '0') end   -- 0: the story's
function IsChangingCharacter() return game('changing') == '1' end
-- Voice (hold N): whether a player is talking now; nothing: this player.
function NetworkIsPlayerTalking(player) return host('talking', tostring(player or '')) == '1' end
-- Whether VIMP's own voice works here: off with voice = off or voice_range = 0 in server.cfg.
function IsVoiceAvailable() return host('voice') == '1' end
-- What server.cfg lets players do: 'pvp', 'vehicle_theft', 'loot', 'slow_motion', 'quick_select', 'voice', 'scenarios', 'parked_vehicles', 'speech'...
function IsServerRuleEnabled(name)
    local v = host('rule', tostring(name))
    if not v then error('unknown rule: ' .. tostring(name), 2) end
    return v == '1'
end
function GetOwnOutfit() return game('outfit') end
function SetOwnOutfit(outfit) return game('wear', word(outfit)) == '1' end

-- controls, by name: 'input_sprint', 'input_jump'... ------------------------------------------------
function SetControlBlocked(name, on) return game('block', word(name), on == false and '0' or '1') == '1' end
function SetPlayerControl(on)                 -- false: no control of the game works
    return SetControlBlocked('*', not on)
end
function SetSprintBlocked(on) return SetControlBlocked('input_sprint', not not on) end
function IsOwnSprinting() return IsPedSprinting(PlayerPedId()) end

-- icons on the map ------------------------------------------------------------------------------------
-- options: sprite (a name or a hash), scale. The icon's number, nil when it was not made.
function AddBlipForCoord(x, y, z, options)
    if type(x) == 'table' then options = y x, y, z = x.x, x.y, x.z end
    options = options or {}
    return tonumber(game('blip', spot(x, y, z), options.sprite and word(options.sprite) or '', options.scale and word(options.scale, 'f') or ''))
end
function RemoveBlip(blip) return blip and game('unblip', word(blip)) == '1' or false end

-- what lua_shared.inc needs of the client -----------------------------------------------------------------
__side = {
    get = function(bag, key)
        local text = host('state', bag .. '\t' .. tostring(key))
        return text and decode(text)
    end,
    -- This player's own values only; the server has the last word.
    set = function(bag, key, value)
        if __bag(bag) ~= 'player:' .. PlayerId() then error("a game can only set its own player's state", 3) end
        TriggerServerEvent('__state', tostring(key), value)
    end,
    entity = function(e)
        if player(e) then return 'player:' .. (e - 1) end
        return 'entity:' .. tostring(e)
    end,
    listen = function(f) RegisterNetEvent('__state', f) end,
    call = function(resource, name, ...)
        local args = table.pack(...)
        local out = {}
        for i = 1, args.n do out[i] = encode(args[i], 0) end
        local text = host('export', ('%s\t%s\t{"n":%d,"v":[%s]}'):format(resource, name, args.n, table.concat(out, ',')))
        if not text then error(('exports.%s:%s: not running, or busy calling this resource'):format(resource, name), 3) end
        local back = decode(text)
        if back.error then error(back.error, 3) end
        return unpack(back.v or {}, 1, back.n or 0)
    end,
}
function __exported(text)                     -- another resource calls one of this one's exports
    local name, args = text:match('^([^\t]*)\t(.*)$')
    args = decode(args)
    local got = table.pack(pcall(__export, name, unpack(args.v or {}, 1, args.n or 0)))
    local out = {}
    for i = 2, got.n do
        local ok, one = pcall(encode, got[i], 0)
        out[#out + 1] = ok and one or 'null'
    end
    host('exported', got[1] and ('{"n":%d,"v":[%s]}'):format(#out, table.concat(out, ',')) or ('{"error":%s}'):format(quote(tostring(got[2]))))
end

-- The player's spawn: the loading screen is gone, the player's character is in the world and the
-- ground around it is there (the game shows the world a moment after its loading screen). Scripts that
-- open a menu or move the player at the start wait for it: WaitForPlayerSpawn(), IsPlayerSpawned(), or
-- the event 'playerSpawned' (once per join).
local spawned = false
function IsPlayerSpawned() return spawned end
function WaitForPlayerSpawn() while not spawned do Wait(250) end end
if RESOURCE ~= 'VIMP' then
    CreateThread(function()
        while not IsWorldReady() do Wait(250) end
        for _ = 1, 40 do   -- at most 20 s for the ground around the player
            if not HasCollisionLoadedAroundEntity or HasCollisionLoadedAroundEntity(PlayerPedId()) then break end
            Wait(500)
        end
        Wait(2000)
        spawned = true
        TriggerEvent('playerSpawned')
    end)
end
