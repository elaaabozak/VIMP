local Config = Config.Spawn
if not Config.Enabled then return end

-- VIMP spawn points, in each player's game. The chosen point is also where VIMP brings the player back
-- after a death (SetRespawnPoint).
local REQUEST_COLLISION_AT_COORD = 0x9D5FCC36F5C8DF0E
local current                  -- the point the player was really taken to

local function go(index, move)
    local s = Config.Spawns[index]
    if not s then return end
    local x, y, z, h = s.x + 0.0, s.y + 0.0, s.z + 0.0, (s.heading or 0.0) + 0.0
    if Config.OnRespawn and SetRespawnPoint then SetRespawnPoint(x, y, z, h) end
    if not move then return end
    current = index
    CreateThread(function()
        -- Put a metre above the point, then watched for a few seconds: the ground of a far place comes after
        -- the move, and one look at 0.7 s with 3 m of margin let players fall under the map (user test
        -- 2026-12-18: 2.6 m under the point, then through it).
        local function put()
            if Citizen.InvokeNative then pcall(Citizen.InvokeNative, REQUEST_COLLISION_AT_COORD, x, y, z) end
            SetEntityCoords(PlayerPedId(), x, y, z + 1.0)
            SetEntityHeading(PlayerPedId(), h)
        end
        put()
        local steady, t = 0, GetGameTimer()
        while GetGameTimer() - t < 8000 and steady < 4 do
            Wait(300)
            local p = GetEntityCoords(PlayerPedId())
            if p and p.z < z - 1.5 then
                steady = 0
                put()   -- under the point: fell through, or the ground was not there yet
            else
                steady = steady + 1
            end
        end
    end)
end

local function list()
    local out = {}
    for i, s in ipairs(Config.Spawns) do out[#out + 1] = { index = i, label = s.name or ('Spawn ' .. i) } end
    return out
end

-- VIMPFreeroam asks for the points, and says which one the player picked.
local menu = false
AddEventHandler('VIMPSpawn:request', function()
    menu = true
    TriggerEvent('VIMPSpawn:list', list())
end)
-- A map (VIMPMaps) asks for the points to show them.
AddEventHandler('VIMPSpawn:points', function()
    local out = {}
    for i, s in ipairs(Config.Spawns) do out[#out + 1] = { name = s.name or ('Spawn ' .. i), x = s.x, y = s.y, z = s.z } end
    TriggerEvent('VIMPSpawn:pointList', out)
end)

local chosen = false
AddEventHandler('VIMPSpawn:go', function(index)
    if chosen or not Config.Spawns[index] then return end
    chosen = true
    go(index, index ~= current)
end)

-- After a death: where the engine brings the player back (the menu holds the respawn until this choice).
AddEventHandler('VIMPSpawn:respawn', function(index)
    local s = Config.Spawns[index]
    if not s then return end
    chosen, current = true, index
    if SetRespawnPoint then SetRespawnPoint(s.x + 0.0, s.y + 0.0, s.z + 0.0, (s.heading or 0.0) + 0.0) end
end)

CreateThread(function()
    if #Config.Spawns == 0 then return end
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    TriggerEvent('VIMPSpawn:list', list())
    Wait(1000)
    if chosen then return end
    -- One point, or no menu to choose in: the player goes there (a random one of several).
    if #Config.Spawns == 1 or not menu then
        go(#Config.Spawns == 1 and 1 or math.random(1, #Config.Spawns), true)
    else
        go(1, false)   -- until the player picks one, deaths bring them to the first
    end
end)

AddEventHandler('onClientResourceStop', function(res)
    if res == GetCurrentResourceName() and SetRespawnPoint then SetRespawnPoint(false) end
end)
