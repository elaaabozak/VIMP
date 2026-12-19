Config = {}

-- What happens when a player breaks a rule (after Config.Strikes for the checks that count strikes):
--   'kick': the player is disconnected with the reason
--   'ban':  the player is banned by the server (Discord id, IP and PC, like the console's ban) and disconnected
--   'log':  only written in the server console (and told to the staff in game)
Config.Action = 'kick'

-- The staff (admins and moderators of the server) are never punished; their breaks are only logged.
Config.StaffExempt = true

-- Tell the staff in game (a notification at the top right) each time a rule is broken.
Config.NotifyStaff = true

-- The reason shown to the player (%s: what was found).
Config.Reason = 'VIMPGuard: %s'

-- Forbidden weapons. By default none: every weapon is allowed.
-- By spec name (the admin menu's weapon list, or GetWeaponList), for example 'weaponspec_launched_rpg_default':
Config.ForbiddenWeapons = {
    -- 'weaponspec_launched_rpg_default',
    -- 'weaponspec_launched_rpg_homing',
}
-- By kind, the start of the spec name (weaponspec_<kind>_...), for example 'launched' for every launcher:
Config.ForbiddenWeaponKinds = {
    -- 'launched',
}

-- Forbidden vehicles. By default none: every vehicle is allowed.
-- By model hash, as the admin menu shows it (Developer > Show the aimed entity), for example 'FDF0D712CD97F52C'.
-- If VIMPFreeroam offers that vehicle, take it out of its Config.Vehicles too.
Config.ForbiddenVehicles = {
    -- 'FDF0D712CD97F52C',
}

-- What a forbidden weapon or vehicle does: true = Config.Action at once, false = it is only logged.
Config.PunishForbidden = true

-- Checks that count strikes: Config.Action once a player has this many within Config.StrikeMinutes.
Config.Strikes = 3
Config.StrikeMinutes = 10

-- A hit from farther than this (metres) is cancelled and counts a strike. 0: no check.
Config.MaxHitDistance = 800

-- A hit doing more than this (VIMP health points, 0..100) is cancelled and counts a strike. 0: no check.
-- (VIMPWeapons sets each weapon's damage; a game hit is never above 100.)
Config.MaxHitDamage = 0

-- Moving faster than this (metres per second, on foot or in a vehicle) counts a strike. Teleports by the
-- staff, respawns and the arrival point do not count. 0: no check.
Config.MaxSpeed = 160

-- Chat: more than this many messages in 10 seconds is spam: the message is not sent and counts a strike. 0: no check.
Config.ChatPerTenSeconds = 6

-- Each player's game sends its state every few seconds; none for this long (seconds, once in the game) means
-- the guard was stopped in that game: a strike. 0: no check.
Config.HeartbeatSeconds = 30
