Config = {}

-- Health
Config.Health = {}
do
local Config = Config.Health
Config.Enabled = true
-- The server's minimap, and under it the bars at the bottom left: the health (pink), the armour (blue) and the
-- stamina (yellow), all three the game's own. false: none.
Config.Bar = true
-- Their left edge and bottom (0..1 of the screen), and their size (1: normal).
Config.X = 0.026
Config.Bottom = 0.95
Config.Scale = 1.0

-- The server's minimap (VIMPMaps) above the bars. false: none.
Config.Minimap = true

-- Full health when the player appears (first spawn and after each death).
Config.FullHealthOnSpawn = true

-- A hit counts for the kill when it came at most this many seconds before the death.
Config.KillWindow = 10

-- Kills and deaths in the chat, for everyone.
Config.KillFeed = true

-- /heal for the players themselves: 'everyone', 'staff' or false (the staff can always heal anyone).
Config.HealCommand = 'everyone'
-- Seconds between two /heal of a player (not the staff).
Config.HealCooldown = 60
-- /kill (kill yourself) for everyone; the staff can always kill another player with /kill <id>.
Config.KillCommand = true

-- Stamina: the game's own. false: unlimited sprint. VIMPServer's Config.Stamina wins over this when it runs.
Config.Stamina = true

end

-- Weapons
Config.Weapons = {}
do
local Config = Config.Weapons
Config.Enabled = true
-- The damage a hit does to a player, on VIMP's health (0..100, server_health=1 in VIMP.ini).
-- One hit of a weapon of a kind, by the start of its spec name (weaponspec_<kind>_...):
Config.Kinds = {
    pistol    = 20,
    revolver  = 34,
    smg       = 14,
    autorifle = 18,
    heavy     = 22,
    shotgun   = 40,
    sniper    = 80,
    launched  = 100,
    melee     = 15,
    proximity = 100,
    special   = 5,
    sports    = 0,
}

-- One weapon, by its spec name (see GetWeaponList, or the admin menu's weapon list). Wins over Config.Kinds.
Config.Weapons = {
    weaponspec_pistol_fiftycal_default   = 40,
    weaponspec_revolver_magnum_default   = 45,
    weaponspec_revolver_heavy_default    = 45,
    weaponspec_sniper_heavy_default      = 100,
    weaponspec_sniper_country_default    = 60,
    weaponspec_melee_knife_default       = 25,
    weaponspec_melee_machete_default     = 30,
    weaponspec_melee_sledgehammer_01a    = 35,
    weaponspec_special_stungun_default   = 0,
    weaponspec_special_flaregun_default  = 20,
}

-- Unarmed or a weapon not found above: a number, or 'game' for the damage the game itself gave.
Config.Unknown = 'game'

-- All damage times this (1.0: as written above). Friendly fire off: Config.Multiplier = 0.
Config.Multiplier = 1.0

-- Damage from the world (falls, crashes, fire, water; world_damage=1 in VIMP.ini) times this. 0: none.
Config.World = 1.0

-- Print every hit in the server console (to tune the table).
Config.Debug = false

end
