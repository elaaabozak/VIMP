Config = {}

-- Spawn
Config.Spawn = {}
do
local Config = Config.Spawn
Config.Enabled = true
-- The spawn points: a name, x, y, z, and the heading in radians (this game uses radians, 0..6.28; not degrees).
-- Copy a line to add one.
-- In the game, the admin menu's TOOLS tab (F1) shows your position and copies it.
-- One point: everyone spawns there. Several: chosen in the VIMPFreeroam menu (or a random one without it).
Config.Spawns = {
    { name = 'Spot 1', x = -2263.89, y = -651.38, z = 10.16, heading = 3.96 },
    { name = 'Spot 2', x = -2274.68, y = -748.57, z =  9.97, heading = 6.06 },
    { name = 'Spot 3', x = -2274.09, y = -884.41, z = 10.16, heading = 5.60 },
    { name = 'Spot 4', x = -2149.49, y = -924.94, z = 10.16, heading = 0.07 },
}

-- After a death, VIMP brings the player back to their spawn point (false: to the server's arrival point).
-- With Config.Freeroam.MenuOnDeath, the point picked in the menu is always used.
Config.OnRespawn = true

end

-- Freeroam
Config.Freeroam = {}
do
local Config = Config.Freeroam
Config.Enabled = true
-- This key opens the menu at any time.
Config.MenuKey = 'F3'
-- The menu shows at the first spawn.
Config.ShowOnSpawn = true
-- The menu shows after every death, and the player comes back only once they chose where (false: at once).
Config.MenuOnDeath = true

-- Seconds between two vehicles from the menu (0: no limit).
Config.VehicleCooldown = 10

-- What the menu offers. Empty: every vehicle / weapon the game has (the admin menu's lists).
-- Otherwise a list of specs, e.g. { 'banshee_base_spec', 'sultan_base_spec' } (see GetVehicleList()).
Config.Vehicles = { }
Config.Weapons = { }
Config.Ammo = 250

-- Characters to choose from (needs a VIMP that has SetPlayerCharacter).
Config.Characters = {
    { label = 'Woman', kind = 'female' },
    { label = 'Man', kind = 'male' },
}

-- The other players on the map (icons that follow them).
Config.PlayerBlips = true
-- BLIP_ADD_FOR_ENTITY's arguments on this game build (style hash, then three unknowns): change them here if
-- the icons do not show.
Config.BlipNative = 0x2591839EDC08B3D0
Config.BlipStyle = 0
Config.BlipArg3 = 0
Config.BlipArg4 = 0

-- Where the menu's top left corner is (0..1 of the screen). Nothing (the default): in the middle.
-- Config.X, Config.Y = 0.7, 0.2

end

-- Vehicle
Config.Vehicle = {}
do
local Config = Config.Vehicle
Config.Enabled = true
-- The key that opens the vehicle menu (in a vehicle), and its command (/vehicle).
Config.MenuKey = 'F5'

-- Who may use the menu and /repair, /dirt: 'everyone' or 'staff'.
Config.Allowed = 'everyone'

-- Seconds between two repairs of a player (not the staff). 0: no limit.
Config.RepairCooldown = 30

-- Paints and looks offered (a look preset sets the paint and the variant in one hash). VIMP lists the ones
-- that fit the vehicle by itself when the game allows it; these are added to them:
--   { label = 'Pink', preset = 'name_of_the_preset' or 0x12345678 }
Config.Presets = { }

-- Parts offered (added or taken off): { label = 'Spoiler', item = 'name_of_the_item' or 0x12345678 }.
Config.Items = { }

-- Where the menu's top left corner is (0..1 of the screen).
Config.X = 0.026
Config.Y = 0.2

end

-- Dashboard
Config.Dashboard = {}
do
local Config = Config.Dashboard
-- In a vehicle, at the bottom right beside the microphone. false: nothing is shown and the fuel is the game's own.
Config.Enabled = true
-- The speed, and its unit: 'mph' or 'kmh'.
Config.Speed = true
Config.Unit = 'mph'
-- The engine's condition.
Config.Engine = true
-- The fuel left. false: no fuel on this server, the icon is gone and the tank of the vehicle driven stays full.
Config.Fuel = true
-- An empty tank stops the engine (the game itself lets the vehicle drive on). Needs Config.Fuel.
Config.StopWhenEmpty = true
-- The part of the tank counted as empty: the game uses the last drops very slowly, and the vehicle drove on.
Config.EmptyAt = 0.015
-- The engine's light and the fuel's fill turn amber, then red, at this much left (in percent).
Config.Low = 40
Config.Bad = 15

end
