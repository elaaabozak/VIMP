Config = {}

-- Blips
Config.Blips = {}
do
local Config = Config.Blips
Config.Enabled = true
-- The minimap (radar) in the bottom left corner: true shows it, false hides it.
Config.Minimap = false   -- the game's own minimap stays off: VIMPMaps draws the server's (only the server's icons)

-- The server's icons on the map (and the minimap). Copy a line to add one. Your position: the admin
-- menu's TOOLS tab (F1). sprite: the game's icon name (BLIP_...), for example BLIP_ACTIVITY_RACING_CLASS_STREET,
-- BLIP_GALLERY, BLIP_EMOJI_MONEY (or its hash, a number). scale: the icon's size (1.0: normal).
-- mapIcon: a picture of VIMPMaps' Config.Icons for its map (for example mapIcon = 'spawn').
-- name and color are kept for later: VIMP does not know yet how to set them in this game.
-- Configure markers in the list below.
Config.Blips = {
    -- { name = 'Arrival', x = -2263.89, y = -651.38, z = 10.16, sprite = 'BLIP_ACTIVITY_RACING_CLASS_STREET', scale = 1.0 },
}

end

-- Maps
Config.Maps = {}
do
local Config = Config.Maps
Config.Enabled = true
-- The key that opens VIMP's pause menu (as Esc does): the map is drawn in its middle.
Config.Key = 'M'

-- true: the game's own pause menu and map stay closed (their icons cannot be hidden online).
Config.DisableGamePauseMenu = true

-- The map (not included, see README.md). Best: a tiles\ folder in this resource (tiles.txt and
-- <level>_<x>_<y>.jpg, 512 x 512): sharp at every zoom, and players only download the tiles they look at.
-- Without tiles\tiles.txt, the server sends one picture instead: Config.Image, at most ImageHeight pixels
-- high (up to 1024: sharper, but more to download when they join).
Config.Image = 'map.jpg'
Config.ImageHeight = 1024

-- Where the game's positions fall on the picture, in pixels of the picture as it is in the folder:
--   px = OriginX + x / UnitsPerPixel        py = OriginY - y / UnitsPerPixel      (north up)
-- These fit the 1240 x 1640 Leonida day map; change them for another picture. With tiles, tiles.txt gives
-- each level's own values, and Width / Height are the size of the whole map at level 0.
Config.Calibration = { OriginX = 862.9, OriginY = 888.4, UnitsPerPixel = 12.0, Width = 1240, Height = 1640 }

-- On the map: the players (with their names) and the server's icons (VIMPBlips).
Config.ShowPlayers = true
Config.ShowNames = true
Config.ShowBlips = true

-- Small pictures (.png, transparent background) for the map, in this resource's folder: a name and its file.
-- The point's place is the picture's bottom centre (a pin's tip). Add your own and use their names below,
-- or in VIMPBlips (mapIcon = 'name' on an icon line).
Config.Icons = {
    spawn = 'icons/spawn.png',
}
Config.IconSize = 0.032         -- their height, 0..1 of the window

-- The spawn points of VIMPSpawn on the map, with this icon (false: not shown).
Config.SpawnIcon = 'spawn'

-- The zoom: 1 = the map fills its place in the pause menu (it can never show past its edges), from MinZoom up
-- to MaxZoom; StartZoom when the pause menu opens (on you). MinZoom 2: zooming out stops before the far tiles
-- that looked broken.
Config.MinZoom = 2
Config.MaxZoom = 16
Config.StartZoom = 3

-- The minimap: the server's map in VIMPHealth's card at the bottom left (north up, on you), with the players
-- and the server's icons. MinimapZoom: 1 = the sharpest tiles at their own size on a 1440p screen (bigger: closer).
-- HideGameRadar: the game's own radar is turned off while ours shows. MinimapHeadingSign: -1 for the game's
-- headings (counter-clockwise), 1 if your arrow turns the wrong way.
-- Off by default: the game's own minimap stays (it shows the server's icons of VIMPBlips and the players).
Config.Minimap = true
Config.MinimapZoom = 1.6
Config.HideGameRadar = true
Config.MinimapHeadingSign = -1
-- MinimapHeadingOffset: degrees added to the game's heading on foot (0 since the engine gives the on-foot
-- heading itself: with 180 the map was upside down on foot, 2026-12-18 12:22 test; 180 on 2026-12-13).
Config.MinimapHeadingOffset = 0
-- MinimapCarHeadingOffset: the same in a vehicle, whose heading the game gives another way (0: the
-- vehicle's heading 0 is north; 2026-12-18 test, the map was upside down in a car with 180).
Config.MinimapCarHeadingOffset = 0

end

-- Icon
Config.Icon = {}
do
local Config = Config.Icon
Config.Enabled = true
-- The server's own small picture, at the top right: replace logo.png in this resource's folder, or give
-- another file's name (.png with transparency, or .jpg). Config.Enabled = false above: none.
Config.File = 'logo.png'

-- Its height on screen (0..1 of the screen height; 0.07 is about 75 pixels at 1080p) and its opacity (0..255).
Config.Height = 0.075
Config.Alpha = 255

-- Its top right corner (0..1 of the screen).
Config.Right = 0.988
Config.Top = 0.026

end
