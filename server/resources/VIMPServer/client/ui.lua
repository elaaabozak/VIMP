-- The look of VIMP's menus: dark blue cards with a thin light edge, pink and cyan lights.
-- The same file is in each resource that draws a menu. Sizes are in units: 745 of them make the screen's height.
UI = { T = 745, shown = {}, used = {}, made = {}, ox = 0, oy = 0, layer = 10 }
UI.WHITE, UI.TEXT, UI.DIM = { 255, 255, 255 }, { 238, 240, 250 }, { 138, 142, 168 }
UI.PINK, UI.CYAN, UI.DARK = { 255, 92, 190 }, { 84, 222, 250 }, { 16, 22, 44 }

local ratio = 16 / 9
function UI.begin(x, y)
    local w, h = GetActiveScreenResolution()
    if w and w > 0 and h and h > 0 then ratio = w / h end
    UI.ox, UI.oy = x or 0, y or 0
end
function UI.wide() return UI.T * ratio end            -- the screen's width, in units
local function fx(v) return v / UI.T / ratio end
local function fy(v) return v / UI.T end

function UI.rect(id, x, y, w, h, o)
    UI.used[id] = true
    local at = { layer = UI.layer + (o.layer or 0), click = o.click, radius = fy(o.r or 0), shape = o.shape, vertical = o.down,
        backgroundColor = o.c, background = o.a or 255, backgroundColor2 = o.c2, background2 = o.a2 or o.a or 255,
        line = o.line and fy(o.line), soft = o.soft and fy(o.soft) }
    SetOverlayRect(id, fx(UI.ox + x), fy(UI.oy + y), fx(w), fy(h), at)
end
-- A text in the middle of its height; align 'left', 'center' or 'right' in its width.
function UI.text(id, s, x, y, w, h, o)
    UI.used[id] = true
    SetOverlayText(id, s, fx(UI.ox + x), fy(UI.oy + y), { layer = UI.layer + (o.layer or 4), click = o.click, width = fx(w), height = fy(h),
        size = fy(o.size or 13), color = o.c or UI.TEXT, alpha = o.a, align = o.align, font = o.font, bold = o.bold })
end
function UI.width(s, size, font) return MeasureText(s, fy(size), font) * UI.T * ratio + 0.5 end
-- A picture (base64 of a .png), as high as h.
function UI.picture(id, file, x, y, h, layer)
    UI.used[id] = true
    if UI.made[id] == file then
        SetOverlayImageView(id, fx(UI.ox + x), fy(UI.oy + y), fy(h))
    elseif SetOverlayPicture(id, file, fx(UI.ox + x), fy(UI.oy + y), { height = fy(h), layer = UI.layer + (layer or 4) }) then
        UI.made[id] = file
    end
end
-- What was not drawn again goes.
function UI.flush()
    for id in pairs(UI.shown) do
        if not UI.used[id] then RemoveOverlayText(id) UI.made[id] = nil end
    end
    UI.shown, UI.used = UI.used, {}
end

function UI.card(w, h)
    UI.rect('shade', -7, -5, w + 14, h + 14, { c = { 0, 0, 8 }, a = 110, r = 14, soft = 12, layer = -2 })
    UI.rect('card', 0, 0, w, h, { c = { 22, 24, 50 }, c2 = { 31, 32, 52 }, down = true, a = 236, r = 8, layer = -1 })
    UI.rect('cardline', 0, 0, w, h, { c = { 150, 156, 205 }, c2 = { 104, 104, 140 }, a = 150, r = 8, line = 1.2, layer = 1 })
end
-- A small box with a line from pink to cyan and its light.
function UI.badge(id, s, right, y)
    local w = UI.width(s, 10.5, 'title') + 17
    UI.rect(id .. 'glow', right - w - 5, y - 5, w + 10, 31, { c = UI.PINK, c2 = UI.CYAN, a = 80, r = 9, soft = 7, layer = 0 })
    UI.rect(id, right - w, y, w, 21, { c = { 34, 22, 56 }, c2 = { 18, 36, 62 }, a = 245, r = 5, layer = 1 })
    UI.rect(id .. 'line', right - w, y, w, 21, { c = UI.PINK, c2 = UI.CYAN, r = 5, line = 1.4, layer = 2 })
    UI.text(id .. 't', s, right - w, y, w, 21, { size = 10.5, font = 'title', align = 'center', c = { 255, 176, 234 } })
end
function UI.line(id, x, y, w) UI.rect(id, x, y, w, 1, { c = { 170, 176, 214 }, a = 58, layer = 1 }) end
-- The chosen row: a soft light and a pink mark at its left.
function UI.focus(id, x, y, w, h, click)
    UI.rect(id, x, y, w, h, { c = { 255, 92, 190 }, c2 = { 84, 222, 250 }, a = 62, a2 = 16, r = 5, layer = 1, click = click })
    UI.rect(id .. 'bar', x, y + 3, 2.4, h - 6, { c = UI.PINK, c2 = UI.CYAN, down = true, r = 1.2, layer = 2 })
end
-- A key and what it does; returns where it ends. `pink` for the one that closes.
function UI.key(id, keys, label, x, y, pink, click)
    local colour = pink and UI.PINK or UI.CYAN
    for i, k in ipairs(keys) do
        if k == 'or' then
            local w = UI.width(k, 10)
            UI.text(id .. 'k' .. i, k, x + 1, y, w, 16, { size = 10 })
            x = x + w + 4
        else
            local w = math.max(15, UI.width(k, 9.5, 'title') + 9)
            UI.rect(id .. 'g' .. i, x - 3, y - 3, w + 6, 22, { c = colour, a = 90, r = 7, soft = 5, layer = 0, click = click })
            UI.rect(id .. 'b' .. i, x, y, w, 16, { c = colour, r = 3, layer = 2, click = click })
            UI.text(id .. 'k' .. i, k, x, y, w, 16, { size = 9.5, font = k:find('^%w+$') and 'title' or nil, align = 'center', c = UI.DARK, click = click })
            x = x + w + 2.5
        end
    end
    local w = UI.width(label, 10.5, 'title')
    UI.text(id .. 'l', label, x + 3, y, w + 2, 16, { size = 10.5, font = 'title', click = click })
    return x + 3 + w
end
-- The same, from what the player holds: the keyboard's names or the controller's.
function UI.keys()
    local pad = IsUsingController and IsUsingController()
    local ps = pad and GetControllerStyle() == 'playstation'
    if not pad then return { ok = { 'ENTER' }, change = { '←', '→' }, back = { 'ESC' }, prev = 'Q', next = 'E' } end
    return { ok = { ps and '✕' or 'A' }, change = { '◀', '▶' }, back = { ps and '○' or 'B' }, prev = ps and 'L1' or 'LB', next = ps and 'R1' or 'RB' }
end
