-- After lua_shared.inc: what needs both.
do
    local ask, answer = __ask, __answer
    __ask, __answer = nil, nil
    local function send(event, ...) return TriggerServerEvent(event, ...) end
    function TriggerServerCallback(name, done, ...) ask(send, name, done, nil, ...) end
    function AwaitServerCallback(name, ...)
        local p = promise.new()
        ask(send, name, function(...) p:resolve(table.pack(...)) end, nil, ...)
        local got = Citizen.Await(p, 15000)
        return table.unpack(got, 1, got.n)
    end
    function RegisterClientCallback(name, f)
        answer(name, function(_, ...) return f(...) end, function(_, event, ...) TriggerServerEvent(event, ...) end)
    end
    RegisterNetEvent('__notify', function(title, text) ShowNotification(title, text) end)
    -- The server's convars it shares (SetConvarReplicated).
    function GetConvar(name, default)
        local v = GlobalState['convar:' .. name]
        return v == nil and default or v
    end
    function GetConvarInt(name, default) return math.tointeger(tonumber(GetConvar(name))) or default or 0 end
    function IsDuplicityVersion() return false end
    LocalPlayer = setmetatable({}, { __index = function(_, k)
        if k == 'state' then return Player(PlayerId()).state end
        if k == 'id' then return PlayerId() end
    end })
end
