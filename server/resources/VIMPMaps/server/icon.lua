local Config = Config.Icon
if not Config.Enabled then return end

-- VIMP server logo, on the server: the picture is read here (LoadResourceImage) and sent to each game.
local pixels, width, height

local function load()
    local why
    pixels, width, height = LoadResourceImage(GetCurrentResourceName(), Config.File, 160)
    if not pixels then
        why = width
        print(('logo: %s could not be read (%s)'):format(Config.File, tostring(why)))
    else
        print(('logo: %s, %dx%d'):format(Config.File, width, height))
    end
end
load()

local sentAt = {}   -- player id -> when the logo was last sent (once per 30 s: a request is small, the answer is not)
RegisterNetEvent('VIMPIcon:get', function()
    local src = source
    if not pixels or (sentAt[src] and GetGameTimer() - sentAt[src] < 30000) then return end
    sentAt[src] = GetGameTimer()
    TriggerClientEvent('VIMPIcon:logo', src, pixels, width, height)
end)

AddEventHandler('playerDropped', function()
    sentAt[source] = nil
end)
