local Config = Config.Health
if not Config.Enabled then return end

-- VIMP health, on the server: the kill feed in the chat, kills and deaths (/stats).
local health = {}   -- player id -> { hp, max }
local stats = {}    -- player id -> { kills, deaths } (connected players only)
local lastHit = {}  -- victim id -> { by = shooter id, at = ms }: the server's own record of who hit whom

local function of(id)
    if not GetPlayerName(id) then return { kills = 0, deaths = 0 } end   -- never a table entry for an id that is not here
    stats[id] = stats[id] or { kills = 0, deaths = 0 }
    return stats[id]
end

-- The hits the server itself relayed: a kill is only given to a player who really hit the victim lately
-- (a game's death line names the killer, but a modified game could name anyone).
AddEventHandler('VIMP:playerHit', function(victim)
    local by = source
    victim = tonumber(victim)
    if by and by > 0 and victim and GetPlayerName(victim) then lastHit[victim] = { by = by, at = GetGameTimer() } end
end)

local function feed(text)
    if Config.KillFeed then TriggerClientEvent('chat:addMessage', -1, { args = { text } }) end
end

RegisterNetEvent('VIMPHealth:health', function(hp, max)
    if type(hp) == 'number' and type(max) == 'number' and hp == hp and max == max and GetPlayerName(source) then
        health[source] = { hp = math.max(0, math.min(hp, 100000)), max = math.max(0, math.min(max, 100000)) }
    end
end)

local diedAt = {}   -- player id -> their last death (one per 3 s: a death line cannot flood the kill feed)
RegisterNetEvent('VIMPHealth:died', function(killer)
    local victim = source
    if not GetPlayerName(victim) or (diedAt[victim] and GetGameTimer() - diedAt[victim] < 3000) then return end
    diedAt[victim] = GetGameTimer()
    local name = GetPlayerName(victim) or ('#' .. victim)
    of(victim).deaths = of(victim).deaths + 1
    killer = tonumber(killer) or 0
    local hit = lastHit[victim]
    lastHit[victim] = nil
    if not hit or hit.by ~= killer or GetGameTimer() - hit.at > (Config.KillWindow or 10) * 1000 then killer = 0 end
    local kname = killer > 0 and killer ~= victim and GetPlayerName(killer)
    if kname then
        of(killer).kills = of(killer).kills + 1
        local h = health[killer]
        local left = h and h.max > 0 and (' ^0(%d%% health left)'):format(math.floor(h.hp * 100 / h.max)) or ''
        feed(('^1%s^0 killed ^1%s^0%s'):format(kname, name, left))
        print(('%s killed %s'):format(kname, name))
    else
        feed(('^1%s^0 died'):format(name))
    end
end)

-- /stats [id]: kills and deaths.
RegisterCommand('stats', function(src, args)
    local id = tonumber(args[1]) or src
    local s = of(id)
    TriggerClientEvent('chat:addMessage', src, { args = { 'Stats', ('%s: %d kills, %d deaths'):format(GetPlayerName(id) or ('#' .. id), s.kills, s.deaths) } })
end)

local function tell(src, text)
    TriggerClientEvent('chat:addMessage', src, { args = { 'Health', text } })
end

local lastHeal = {}   -- player id -> GetGameTimer() of their last /heal

-- /heal [id] [hp]: full health (or hp, 0..100). Players heal themselves when Config.HealCommand allows it
-- ('everyone', with Config.HealCooldown seconds between two; 'staff'; false: nobody); the staff may heal
-- anyone. From the server console: heal <id> [hp].
RegisterCommand('heal', function(src, args)
    local target, hp = tonumber(args[1]), math.max(0, math.min(100, tonumber(args[2]) or 100))
    if src == 0 then
        if not target or not GetPlayerName(target) then print('heal <id> [hp]') return end
        TriggerClientEvent('VIMPHealth:set', target, hp)
        print(('%s: health %d'):format(GetPlayerName(target), hp))
        return
    end
    local staff = IsPlayerStaff and IsPlayerStaff(src)
    if target and target ~= src then
        if not staff then return tell(src, 'Only the staff can heal another player.') end
        if not GetPlayerName(target) then return tell(src, 'No player ' .. target .. '.') end
        TriggerClientEvent('VIMPHealth:set', target, hp)
        TriggerClientEvent('VIMP:notify', target, 'You were healed by ' .. GetPlayerName(src) .. '.', 'HEALTH')
        return tell(src, GetPlayerName(target) .. ' healed.')
    end
    if not staff then
        if Config.HealCommand ~= 'everyone' then return tell(src, 'Healing yourself is not allowed on this server.') end
        local wait = (lastHeal[src] or -1e9) + Config.HealCooldown * 1000 - GetGameTimer()
        if wait > 0 then return tell(src, ('You can heal again in %d s.'):format(math.ceil(wait / 1000))) end
        lastHeal[src] = GetGameTimer()
        hp = 100
    end
    TriggerClientEvent('VIMPHealth:set', src, hp)
end)

-- /kill [id]: you die (and respawn); the staff may kill another player. From the console: kill <id>.
RegisterCommand('kill', function(src, args)
    local target = tonumber(args[1])
    if src == 0 then
        if not target or not GetPlayerName(target) then print('kill <id>') return end
        TriggerClientEvent('VIMPHealth:kill', target)
        return
    end
    if target and target ~= src then
        if not (IsPlayerStaff and IsPlayerStaff(src)) then return tell(src, 'Only the staff can kill another player.') end
        if not GetPlayerName(target) then return tell(src, 'No player ' .. target .. '.') end
        TriggerClientEvent('VIMPHealth:kill', target)
        return tell(src, GetPlayerName(target) .. ' killed.')
    end
    if not Config.KillCommand then return tell(src, '/kill is off on this server.') end
    TriggerClientEvent('VIMPHealth:kill', src)
end)

AddEventHandler('playerDropped', function()
    health[source], stats[source], lastHeal[source], lastHit[source], diedAt[source] = nil, nil, nil, nil, nil
end)
