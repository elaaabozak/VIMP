# VIMPMaps

The server's own map, drawn in the middle of VIMP's pause menu (**SESSION** tab; **M** opens the pause menu
on it). There is no separate full-screen map any more. It shows every player (and their name once zoomed in),
your position and the server's icons from `Config.Blips`. It replaces the game's pause map, whose icons cannot be
hidden online (`Config.DisableGamePauseMenu = true` keeps the game's one closed). The pause menu itself is part
of VIMP; this resource gives it the server's map picture or tiles.

In the map: **drag with the mouse** to move it, the **mouse wheel** or **+ / -** zoom, **Home** goes back to you,
**Esc** resumes the game. The buttons at its top left (zoom in, zoom out, you) can be clicked. The map always
fills its frame: it cannot be zoomed out or moved past the edges of the world (no black around it).
`Config.StartZoom` (3) is the zoom when it opens, `Config.MaxZoom` (16) the closest.

**Tiles are recommended**: with them the map stays sharp at every zoom, however big the full set is, since each
player only downloads the tiles they look at.

## The map tiles (best, not included)

Put a **`tiles`** folder in this resource's folder: `tiles\tiles.txt` and pictures named `<level>_<x>_<y>.jpg`
(512 x 512 each). `tiles.txt` has one line per level of detail:

    level cols rows originX originY unitsPerPixel
    0 3 4 862.9 888.4 12.0
    1 5 7 1681.1 1774.1 6.1
    2 10 13 3362.2 3548.2 3.05

Level 0 is the whole map; each next level is twice as sharp. The map shows the sharpest level that fits the zoom,
with level 0 under it only while those tiles are still coming, and the server sends a player only the tiles they look at (kept by the server
in memory, 256 tiles at most; up to 120 tiles per player every 10 seconds, and the whole-map answer once per 30 seconds). The tiles are sent as the
.jpg files themselves (about 15 times smaller than pixels), and the game decodes them. Server owners with VIMP's map tiles copy
the `tiles` folder they were given into `resources\VIMPMaps\tiles`.

## The map picture (without tiles)

Without `tiles\tiles.txt`, the map uses one picture: put your own **`map.jpg`** (or `.png`) in this folder.
A map of the game's world (picture or tiles) is the game's art: do not put it in a public repository
(`map*.jpg`, `map*.png` and `tiles/` are in `.gitignore`).

`Config.Calibration` in `config.lua` tells where the game's positions fall on the picture. The values given
fit a 1240 x 1640 picture of the whole of Leonida (north up, 12.0 game units per pixel). For another picture,
find two places on it and in the game (`/pos`) and work out `OriginX`, `OriginY` and `UnitsPerPixel`:

    px = OriginX + x / UnitsPerPixel
    py = OriginY - y / UnitsPerPixel

## Icons

Small pictures for the map: put `.png` files (transparent background, about 64 x 64) in the `icons` folder and
name them in `Config.Icons` (`spawn = 'icons/spawn.png'`). The point is the picture's bottom centre (a pin's tip).
`Config.Maps.SpawnIcon` shows VIMPFreeroam’s points with one; an icon line of `Config.Blips` can use one with
`mapIcon = 'name'`. Without an icon, a small mark is drawn instead. `icons/spawn.png` (a pink pin) comes with this resource.

The server sends the picture to each player once (up to 1024 pixels high, `Config.ImageHeight`).
Without a picture, the server console says so and the map shows "This server has no map picture".
