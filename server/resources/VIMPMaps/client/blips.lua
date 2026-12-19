local Config = Config.Blips
if not Config.Enabled then return end

-- VIMP blips, in each player's game: the server's icons from config.lua on the map, and the minimap on or off.
local made = {}

local function clear()
    for _, h in ipairs(made) do RemoveBlip(h) end
    made = {}
end

CreateThread(function()
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    Wait(2000)   -- after the game's own map setup
    if DisplayRadar then
        DisplayRadar(Config.Minimap ~= false)
        print('VIMPBlips: minimap ' .. (Config.Minimap ~= false and 'on' or 'off'))
    end
    if not AddBlipForCoord then
        print('VIMPBlips: map icons are not supported by this VIMP version')
        return
    end
    for i, b in ipairs(Config.Blips or {}) do
        local h = AddBlipForCoord(b.x + 0.0, b.y + 0.0, b.z + 0.0, {
            sprite = b.sprite, color = b.color, scale = b.scale, name = b.name,
        })
        if h then
            made[#made + 1] = h
            print(('VIMPBlips: icon %d (%s) made'):format(i, b.name or '?'))
        else print(('VIMPBlips: icon %d (%s) was not made'):format(i, b.name or '?')) end
    end
end)

-- VIMPMaps (and other resources) ask for the icons to show them on their own map.
AddEventHandler('VIMPBlips:request', function()
    TriggerEvent('VIMPBlips:list', Config.Blips or {})
end)

AddEventHandler('onClientResourceStop', function(res)
    if res ~= GetCurrentResourceName() then return end
    clear()
    if DisplayRadar then DisplayRadar(true) end
end)
