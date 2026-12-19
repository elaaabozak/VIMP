local Config = Config.Icon
if not Config.Enabled then return end

-- VIMP server logo, in each player's game: asks the server for the picture, shows it top right.
RegisterNetEvent('VIMPIcon:logo', function(pixels, width, height)
    SetOverlayImage('logo', pixels, width, height, Config.Right, Config.Top,
        { height = Config.Height, alpha = Config.Alpha, align = 'right' })
end)

TriggerServerEvent('VIMPIcon:get')
