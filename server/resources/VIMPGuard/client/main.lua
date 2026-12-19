-- VIMP guard, in each player's game: the weapon in hand and the vehicle, sent to the server when they
-- change (and every few seconds, so the server knows the guard runs). The server decides (server/main.lua).
local lastWeapon, lastVehicle, lastSent = nil, nil, 0

CreateThread(function()
    while IsWorldReady and not IsWorldReady() do Wait(1000) end
    while true do
        Wait(1000)
        local weapon = GetOwnWeapon and GetOwnWeapon() or 0
        -- Read by the engine: asking the game held every script (the minimap too) up to 250 ms each second.
        local model
        if GetOwnVehicleModel then model = GetOwnVehicleModel()
        else
            local car = GetVehiclePedIsIn and GetVehiclePedIsIn(PlayerPedId(), false)
            model = (car and car ~= 0 and GetEntityModel) and GetEntityModel(car) or 0
        end
        -- nil: not known now (a loading), what was sent stays.
        local vehicle = model == nil and (lastVehicle or '') or model ~= 0 and ('%016X'):format(model) or ''
        local now = GetGameTimer()
        if weapon ~= lastWeapon or vehicle ~= lastVehicle or now - lastSent > 10000 then
            lastWeapon, lastVehicle, lastSent = weapon, vehicle, now
            TriggerServerEvent('VIMPGuard:state', ('%08X'):format(weapon & 0xFFFFFFFF), vehicle)
        end
    end
end)

-- The server took the weapon (a forbidden one, with Config.Action = 'log' for the staff, it stays).
RegisterNetEvent('VIMPGuard:warn', function(text)
    if ShowNotification then ShowNotification('VIMP GUARD', text) end
end)
