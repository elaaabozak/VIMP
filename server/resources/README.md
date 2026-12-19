# VIMP server resources

A resource is a folder here (beside `Launch Server.exe`, in `resources\`) with an `fxmanifest.lua`.
Start it with a line `ensure <folder>` in `server.cfg`, or type `start <folder>` in the server console.
Scripts are **Lua 5.4**, with the usual server functions of multiplayer mods (events, commands, players). Each resource runs on its own.

```lua
-- fxmanifest.lua
fx_version 'cerulean'
game 'gta6'
shared_script 'config.lua'
server_scripts { 'server/*.lua' }
client_scripts { 'client/*.lua' } -- sent to every player and run in their game
dependency 'VIMPServer'      -- started first
```

`server/*.lua` takes every matching file of that folder, in name order. `__resource.lua` is also read.
`client_script` files (and the `shared_script` files, when the resource has client scripts) are sent to each player when they enter the game, and run there by VIMP.asi. See *Client scripts* below.

## Functions

| | |
|---|---|
| Events | `AddEventHandler(name, fn)`, `RemoveEventHandler(data)`, `RegisterNetEvent(name[, fn])`, `TriggerEvent(name, ...)`, `CancelEvent()`, `WasEventCanceled()`, the global `source` |
| To players | `TriggerClientEvent(name, target, ...)` (target: a player id, or -1 for all). `chat:addMessage` with `{ args = { author, text } }` and `chatMessage` (author, color, text) show in the players' chat |
| Commands | `RegisterCommand(name, function(source, args, rawCommand) end, restricted)`: `/name` in the chat; `restricted = true`: from the server console only (source 0). `ExecuteCommand(line)` |
| Players | `GetPlayers()`, `GetPlayerName(id)`, `GetPlayerIdentifiers(id)` (`discord:...`, `ip:...`), `GetPlayerIdentifier(id, i)`, `GetPlayerIdentifierByType(id, 'discord')`, `GetNumPlayerIdentifiers(id)`, `GetPlayerEndpoint(id)`, `GetPlayerPing(id)` (0 for now), `GetNumPlayerIndices()`, `GetPlayerFromIndex(i)`, `DropPlayer(id, reason)` |
| VIMP | `GetPlayerPosition(id)` → x, y, z while the player is in the game (nothing in the lobby). `IsPlayerStaff(id)` → 2 admin, 1 moderator (`server.cfg` `admins=` / `moderators=`), false for a player; `IsPlayerAceAllowed(id, what)` → true for the staff. `GetRegisteredCommands()` → `{ { name, restricted, resource }, ... }`. Events to the games handled by VIMP itself: `VIMP:notify` (text, title[, seconds]) shows a notification at the top right, `VIMP:teleport` (x, y, z), `VIMP:setHealth` (hp), `VIMP:kill` |
| Threads | `CreateThread(fn)`, `Wait(ms)` (in a thread or a handler), `SetTimeout(ms, fn)`, `GetGameTimer()`, `Citizen.CreateThread / Wait / SetTimeout / Trace` |
| Data | `json.encode(value)`, `json.decode(text)`, `LoadResourceImage(resource, file[, maxHeight])` → pixels, width, height (at most 1024 x 1024) (a .png / .jpg for the games' `SetOverlayImage`), `LoadResourceFile(resource, file)` (the resource must be a real one: a plain name whose folder has a manifest), `LoadResourceFileBase64(resource, file)` (a file as base64 text, at most 8 MB), `SaveResourceFile(resource, file, data[, length])` (only inside that resource's folder) |
| Database | a small key-value store per resource, kept by the server in `data\kvp\<resource>.kvp` (beside the `resources` folder, so updating a resource never wipes it; written at once on each change): `SetResourceKvp(key, text)`, `SetResourceKvpInt(key, n)`, `SetResourceKvpFloat(key, x)`, `GetResourceKvpString(key)` (nil when missing), `GetResourceKvpInt(key)` / `GetResourceKvpFloat(key)` (0 when missing), `DeleteResourceKvp(key)`, `GetResourceKvpKeys([prefix])` → sorted keys, and the usual `StartFindKvp(prefix)` / `FindKvp(handle)` / `EndFindKvp(handle)`. Store tables with `json.encode`: `SetResourceKvp('inv:' .. license, json.encode(items))`. For a real database server (MySQL...), a resource can still keep its own files with `SaveResourceFile` |
| Settings | `GetConvar(name, default)`, `GetConvarInt(name, default)`: `set <name> <value>` lines in `server.cfg`; also `sv_hostname`, `sv_maxclients`, `sv_projectDesc`, `gametype` |
| Resources | `GetCurrentResourceName()`, `GetResourcePath(name)`, `GetResourceState(name)`, `StartResource(name)`, `StopResource(name)` |
| Lua | the standard libraries; `print` writes to the server console and `server.log` with the resource's name; `require` finds modules in the resource's folder |

## Events the server raises

| Event | Arguments | |
|---|---|---|
| `playerConnecting` | `name, setKickReason, deferrals` | `source` is the new player's id. `setKickReason('...')` or `CancelEvent()` refuses them. `deferrals.done('reason')` refuses too; `defer` / `update` do nothing (players are not held) |
| `playerJoining` | | the player is in (`source`) |
| `playerDropped` | `reason` | |
| `chatMessage` | `source, name, message` | `CancelEvent()`: the message is not sent |
| `VIMP:playerHit` | `victim, weaponSpec, damage` | `source` (the shooter) hurt `victim`; `weaponSpec`: the weapon spec's hash as `"%08X"` text (`"00000000"`: unarmed or unknown), `damage`: the game's. `SetHitDamage(n)` sets the damage (0..100 of VIMP's health), `CancelEvent()` stops the hit |
| `onResourceStart` / `onServerResourceStart` | `resourceName` | to every resource, after one starts |
| `onResourceStop` / `onServerResourceStop` | `resourceName` | before one stops |

A client's `TriggerServerEvent(name, ...)` only reaches the handlers of events the server registered with `RegisterNetEvent(name)`; `source` is that player's id.

| `VIMP:playerSpawned` / `VIMP:playerDied` / `VIMP:playerRespawned` | | `source` entered the world, died, came back |
| `VIMP:enteredVehicle` / `VIMP:leftVehicle` | `model, driver` | the model's key (0 for a passenger), the driver's id when it is another player |
| `VIMP:weaponChanged` | `weapon, before` | hashes, 0 for none |

## More server functions

The complete list, with an example for each, is on the site's wiki. An entity is a number: a player's character (`GetPlayerPed(id)`) or a vehicle of the world.

| | |
|---|---|
| Vectors and tools | `vector2/3/4`, `#(a - b)`, `GetHashKey`, `SetInterval`, `ClearTimeout`, `table.clone/contains/count`, `string.split/trim`, `math.clamp/round` |
| Promises | `promise.new()` (`:resolve`, `:reject`, `:next`), `Citizen.Await(p[, ms])` |
| Exports | `exports('name', fn)`, then `exports.resource:name(...)` from another resource. Values are copied; a function cannot be passed |
| State | `GlobalState.key = value`, `Player(id).state.key`, `Entity(e).state.key`, `AddStateBagChangeHandler(key, bag, fn)`. Sent to every game, also to those who join later. A player's game may only write its own values, and never one the server has set |
| Questions | `RegisterServerCallback(name, fn(player, ...))`, `TriggerClientCallback`, `AwaitClientCallback(name, player, ...)` |
| Players | `GetPlayerState(id)`, `GetEntityCoords(ped)`, `GetEntityHealth(ped)`, `IsPedAiming(ped)`..., `SetPlayerCoords`, `SetPlayerHealth`, `RevivePlayer`, `FreezePlayer`, `GivePlayerWeapon`, `SetPlayerOutfit`... Their own game carries it out |
| Worlds | `SetPlayerRoutingBucket(id, n)`: players of different buckets neither see nor hurt each other |
| Vehicles | `CreateVehicle(model, x, y, z, heading)`, `DeleteVehicle`, `GetAllVehicles`, `GetVehiclePedIsIn`, `GetPedInVehicleSeat` |
| Time | `GetServerTime()`, `SetServerTime(h, m[, ms])`, `FreezeServerTime(on)` |
| HTTP | `PerformHttpRequest(url, fn(status, body, headers), method, body, headers)`, 16 MB at most |

## Client scripts

The server sends them to each player's game, where VIEngine runs them in a state of their own.

For safety they only get the `base`, `coroutine`, `table`, `string`, `math` and `utf8` libraries: no files, no system,
and `load` takes text only. They draw on screen, read the keys while one of their menus is open, and call the game's
functions the engine lists, by name or with `InvokeNative(hash, ...)`. Any other hash is an error, and no memory address
is ever passed. Other players' characters can be read, not changed. What a script changed on the player's own character
(invincible, frozen, hidden, blocked controls, map icons) is put back when the session ends.

A call of the game's functions waits for the game's own thread, usually less than a frame. It answers `nil` at once while the
game is loading or paused (its pause, VIMP's own menu). The same vectors, promises, exports, state and timers as on the server are there, with
`RegisterClientCallback`, `TriggerServerCallback` and `AwaitServerCallback`. The complete list is on the site's wiki.

| | |
|---|---|
| Events | `AddEventHandler`, `RemoveEventHandler`, `RegisterNetEvent(name[, fn])` (needed to receive the server's `TriggerClientEvent`), `TriggerEvent(name, ...)` (this player's resources), `TriggerServerEvent(name, ...)`, the global `source` (65535 in a server event) |
| Threads | `CreateThread(fn)`, `Wait(ms)` (`Wait(0)` = next frame), `SetTimeout(ms, fn)`, `GetGameTimer()`, `Citizen.*` |
| Spawn | `IsPlayerSpawned()`: the world is ready, the ground around the player is loaded (20 s at most), then 2 s: the player really sees the game. `WaitForPlayerSpawn()` (in a thread) waits for it; the event `playerSpawned` comes at that moment, once per connection. Open your arrival menus after it |
| Loading screen | `SetLoadingStatus(text)`: the line of the loading screen while the player joins. `SetLoadingScreenHeld(true)` when the resource starts keeps the server's loading screen after the player is in the world, until `ShutdownLoadingScreen()` (VIMPFreeroam: when its menu shows); it goes by itself a minute after the player is in the world |
| Server minimap | `SetEngineMinimap({ x =, y =, w =, h =, zoom =, blips =, destination =, hidden = })`: the resource's own map tiles (`tiles/tiles.txt`, `tiles/<level>_<x>_<y>.jpg` in its `files`) drawn by the engine for every picture shown, generated ones included; `nil` removes it; false without tiles on the player's PC. `vimp_minimap = off` in server.cfg: none (VIMPMaps follows it) |
| Minimap | `DisplayRadar(false)` removes the game's minimap and the players radar for this player, `DisplayRadar(true)` brings them back, `IsRadarDisplayed()`. With `minimap = off` in server.cfg they stay removed |
| Natives | by name: `SetVehicleDoorOpen(car, 0)`, `TaskJump(ped)`... or `InvokeNative(hash, ...)`; `IsNativeAvailable(name)` tells whether this build of the game has it |
| Player | `PlayerPedId()`, `PlayerId()`, `GetPlayerPed(-1)`, `GetPlayerServerId(PlayerId())`, `GetActivePlayers()`, `GetPlayerName(PlayerId())` |
| Own character | `GetOwnVitals()` → `{ stamina, maxStamina, armour, slot0, maxSlot0, slot1, maxSlot1 }`, read by the engine every 100 ms without waiting for the game (a field is nil when the game did not say it; nil when unknown). Prefer it to `GetPedStamina` / `GetPedArmour` in a loop: every resource's scripts run on one thread, and each call to the game holds them all for a game frame |
| Own vehicle | `GetOwnDrive()` → `{ speed, engine, fuel, driver }` (metres a second, 0..1, 0..1 or nil without a tank, true for the driver), read by the engine every 100 ms without waiting for the game; nil on foot. `SetVehicleFuelLevel(car, 0..1)`, `SetVehicleMinFuelLevel(car, 0..1)`: the tank never goes under that |
| Network debug | `GetNetworkDebug()` → the lines not read yet (a line is given once), nil when the player's launcher option is off (VIMP, Settings > Advanced > Network debug). VIMPServer shows them in its F2 console, with the scripts' errors: `[client]` this game's (and its `print`), `[server]` the server's (admins) |
| Entities | `GetEntityCoords(e)` → `vector3`, `SetEntityCoords(e, x, y, z)`, `Get/SetEntityHeading` (radians in this game), `Get/SetEntityHealth`, `GetEntityModel`, `GetVehiclePedIsIn(ped)`, `GetGamePool('CVehicle')`, `GetClosestVehicle(position, radius)`... |
| Data | `vector3(x, y, z)` / `vec3` (with `+ - * /`, `#v` = length, `.x .y .z`), `json.encode`, `json.decode`, `GetHashKey(name)`, `GetCurrentResourceName()`, `LoadResourceFile(resource, file)` / `LoadResourceFileBase64(resource, file)`: a file of a resource's manifest `files` (downloaded before the game starts and kept encrypted on the player's PC; nil when the server sent no such file, at most 64 MB) |
| Screen | `SetOverlayText(id, text, x, y[, { color = { r, g, b }, alpha, size, background, width }])`: text over the game until `RemoveOverlayText(id)` (or the resource stops). `x, y, width`: 0..1 of the game's window; `size`: pixels at 1080p (default 18); `background` 0..255: a dark box behind; `^0`..`^9` in the text change the colour. More options: `backgroundColor`, `backgroundColor2` (a left-to-right gradient), `radius` (rounded corners), `accent = { r, g, b }` (a bar on the left), `height`, `align = 'center' / 'right'`, `font = 'title'`, `layer` (higher draws on top), `background2` (the gradient's end opacity: a fade), `vertical = true` (the gradient top to bottom), `shape = 'palm'` (a palm tree's silhouette, `height` high, `mirror`), `click = 'name'` (see *Mouse*). `SetOverlayRect(id, x, y, w, h[, options])`: a box alone. `GetActiveScreenResolution()` → width, height. The overlay never takes the focus: it stays right above the game window (also when the mouse is on another screen, after the Windows key or Alt+Tab). `ShowNotification(text[, title[, seconds]])`: a notification at the top right |
| Mouse | while a menu is open (`SetKeyboardCapture(true)`), what has a `click` name can be clicked: event `onOverlayClick(name, rightButton)` to that resource; moving over it raises `onOverlayHover(name)` (`nil` when the mouse leaves). The mouse wheel comes to `onKeyDown` as `WHEELUP` / `WHEELDOWN` |
| Controller | in a menu the controller's buttons come as keys to `onKeyDown`: D-pad `UP` `DOWN` `LEFT` `RIGHT`, A / Cross `RETURN`, B / Circle `ESCAPE`, LB / L1 `Q`, RB / R1 `E`, X / Square `X`, Menu / Options `ESCAPE`. `IsUsingController()` (the last input came from it), `GetControllerStyle()` → `'playstation'` or `'xbox'` (the player's choice in the pause menu), for your own button hints |
| Text input | `OpenTextInput({ prompt, maxLength, x, y, width, size }, function(text) end)`: a line typed by the player (the game's controls are off while it is open; Enter: `text`, Esc: `nil`; Ctrl+V pastes; Up / Down: the lines sent before). False if one is already open. `CloseTextInput()`, `IsTextInputOpen()`. To draw it yourself: `draw = function(text) end` in the options, called at each change; `key = function(key, text) return newText end` gets `TAB`, `UP` and `DOWN` (completion, history), as VIMPChat does |
| Menus | `SetKeyboardCapture(true)`: the keys go to the event `onKeyDown(key)` (`UP`, `RETURN`, `ESCAPE`, `A`...) instead of the game, until `SetKeyboardCapture(false)`; held arrows repeat. `SetOverlayImage(id, pixels, width, height, x, y[, { height, alpha, align = 'right', layer }])`: a picture from the server's `LoadResourceImage`; `SetOverlayImageView(id, x, y, height, sx, sy, sw, sh)`: moves it and shows only that part of it (zoom, a map). `SetOverlayPicture(id, base64, x, y[, { height, alpha, align, layer, clip = { x, y, w, h } }])`: a .jpg / .png sent as text (the server's `LoadResourceFileBase64`), decoded in the game (much smaller to send than pixels); `SetOverlayClip(id, x, y, w, h)`: only that part of the window shows it. `MeasureText(text[, size[, font]])` → the width a text needs (0..1 of the window), so hints and labels never get cut. `SetOverlayRect` with `shape = 'heart'` or `'bolt'`: a small icon in `color`, the rect's height. The event `onOverlayDrag(click, dx, dy)` comes while the mouse drags an item with `click` (dx, dy: 0..1 of the window) |
| Game | `GetVehicleList()`, `GetWeaponList()` → `{ { spec, label }, ... }`, `SpawnVehicle(spec[, x, y, z, heading])`, `CreateVehicle(spec, x, y, z, heading)` (waits for the vehicle, inside a thread), `DeleteVehicle(car)`, `GiveWeapon(spec)`, `SetRespawnPoint(x, y, z, heading)`, `HoldRespawn(on)` (after a death: the player stays dead and hidden until `HoldRespawn(false)`), `SetPlayerInvincible(on)`, `SetControlBlocked('input_jump', on)`, `AddBlipForCoord(x, y, z[, { sprite, scale }])`, `GetOwnOutfit()` / `SetOwnOutfit(outfit)`, `GetVehicleLook(car)` / `SetVehicleLook(car, look)`, `RepairOwnVehicle()` |
| Commands | `RegisterCommand(name, function(source, args, raw) end)` (in this game), `ExecuteCommand(line)` → true if a client command ran, `RegisterKeyMapping(command, description, 'keyboard', key)`: the key runs the command. The player sees it in the pause menu's **KEYBOARD** tab and can choose another one, kept on their PC for this resource on every server; `key` is only the default (`''`: none). Names: letters, digits, `F1`..`F24`, `RETURN`, `SPACE`, `TAB`, `SHIFT`, `CTRL`, `BACK`, `DELETE`, `INSERT`, `HOME`, `END`, `PAGEUP`, `PAGEDOWN`, `UP`, `DOWN`, `LEFT`, `RIGHT`, `NUMPAD0`..`9`, `ADD`, `SUBTRACT`, `MULTIPLY`, `DIVIDE`, `GRAVE`, `COMMA`, `PERIOD`, `MINUS`, `PLUS`, `MOUSE3`..`MOUSE5` (`'mouse_button'` with `MOUSE_MIDDLE`, `MOUSE_EXTRABTN1`, `MOUSE_EXTRABTN2` works too). A command `+name` runs `+name` when the key goes down and `-name` when it comes up (register both). `GetKeyForCommand(command)` → the key in use, for your hints |
| Pause menu | VIMP's own (Escape, Menu on a controller), on every server: session and map, friends, settings, keys. `OpenPauseMenu([tab])`, `IsPauseMenuOpen()`, `AddPauseMenuButton(label, command)`: a button of yours in SESSION (5 at most), `SetPauseMenuEnabled(false)`: the game's own menu instead |
| Voice | `IsVoiceAvailable()`: VIMP's own voice works here (`voice = on`, `voice_range` over 0 in server.cfg), `NetworkIsPlayerTalking([id])`. With a voice script of yours, set `voice = off`: VIMP's microphone, key and icon are gone |

| Event | Arguments | |
|---|---|---|
| `onClientResourceStart` | `resourceName` | after a resource's scripts ran |
| `onClientResourceStop` | `resourceName` | before it stops |
| `playerSpawned` | | this player sees the game (see *Spawn*), once per connection |
| `VIMP:pauseMap` | `x, y, w, h, full` (0..1 of the window) | the pause menu has a place for the map (the middle of SESSION); no arguments: hide it. `VIMP:pauseMapKey` (key): a key while the pointer is over it. Used by VIMPMaps, a server can draw its own map there |
| `VIMP:pauseMapKey` | `key` | a key for the map while the pause menu shows it: `ZOOMIN`, `ZOOMOUT`, `UP`, `DOWN`, `LEFT`, `RIGHT`, `HOME`... |
| `VIMP:pauseMapClick` / `VIMP:pauseMapDrag` | `x, y` / `dx, dy` (0..1 of the window) | the mouse on the pause menu's map |
| `VIMP:pauseMapHere` | | raise it when you draw a map in that place (else the menu says there is none) |
| `VIMP:serverInfo` | `name, players, max` (server → game) | the server's name and player count on the pause menu's badge; VIMPServer sends it |

```lua
-- client/main.lua
RegisterNetEvent('hello:welcome', function(text)
    print('server says: ' .. text)
end)

AddEventHandler('onClientResourceStart', function(res)
    if res ~= GetCurrentResourceName() then return end
    local pos = GetEntityCoords(PlayerPedId())
    TriggerServerEvent('hello:here', pos.x, pos.y, pos.z)
end)
```

```lua
-- server/main.lua
RegisterNetEvent('hello:here', function(x, y, z)
    print(('%s is at %.1f %.1f %.1f'):format(GetPlayerName(source), x, y, z))
    TriggerClientEvent('hello:welcome', source, 'hi ' .. GetPlayerName(source))
end)
```

## The chat (`ensure VIMPChat`)

The `VIMPChat` resource is the text chat in the game: **T** opens the input line (`Config.OpenKey` in
`VIMPChat\config.lua`), Enter sends, Esc cancels. The lines fade after 15 seconds. What players type in the game
goes through the server like the lobby's chat: `/name ...` runs a `RegisterCommand` (a client command of the
same name first; typing `/` suggests the commands with their help, Tab completes: `Config.CommandHelp`, `chat:addSuggestion(name, help)`), the rest raises `chatMessage` (`CancelEvent()` stops it) and goes to everyone, in the game
and in the lobby. Scripts show a line with `TriggerClientEvent('chat:addMessage', target, { args = { 'Author', 'text' } })`
(or `chatMessage`, `chat:clear`). Console: `clearchat`. `/clearchat` in the game empties your own chat.

## The other resources

Each grouped resource has a config.lua. Change Enabled inside a section and restart the resource. Event names such as VIMPBlips:request remain unchanged.

- VIMPMaps contains Maps, Blips and Icon (logo.png).
- VIMPFreeroam contains Spawn, Freeroam, Vehicle and Dashboard (in a vehicle: speed in mph or km/h, engine condition, fuel left; `Config.Fuel = false`: no fuel, the tank stays full).
- VIMPHealth contains Health and Weapons.

| Resource | |
|---|---|
| `VIMPServer` | welcome message, `/players`, `/me`, `/roll`, `/pos`, console `announce`, the stamina settings; staff menu **F1** (SELF, PLAYERS, VEHICLES, WEAPONS, SERVER) and staff console **F2** (`/help`, `/players`, `/tp`, `/bring`, `/heal`, `/revive`, `/kill`, `/freeze`, `/unfreeze`, `/car`, `/pos`, `/fly`, `/god`, `/time`, `/weather`, `/say`, `/kick`, `/ban`, `/bans`, `/unban`, `/clear`) for `admins=` / `moderators=` (moderators: `/tp` and `/bring` only) |
| `VIMPFreeroam` | at first spawn a small menu on the right: character (woman / man), a vehicle (none by default), a weapon (none by default), then PLAY (and the spawn point, with `VIMPSpawn`). **F3** opens it again. Mouse and controller. Other players show on the map. Lists and keys in `config.lua` |
| `VIMPHealth` | health (heart icon) and stamina (bolt icon) above the minimap (full health at each spawn; no sprint once the stamina is empty), and "X killed Y (63% health left)" in the chat; `/stats [id]`, `/heal [id]`, `/kill [id]` (another player: staff); console `heal <id> [hp]`, `kill <id>` |
| `VIMPMaps` | the server's own map in the middle of VIMP's pause menu (**M** opens it; drag to move, wheel zooms) with the players and the `VIMPBlips` icons, instead of the game's pause map. Needs map tiles or a `map.jpg` of your own in its folder (see its README) |
| `VIMPGuard` | anti-cheat and blacklists: forbidden weapons (by spec or kind) and vehicles (none by default), hit distance and damage, speed, chat spam, heartbeat; kick, ban or log (`config.lua`, see its README) |

## Server console

`help`, `status`, `say <text>`, `kick <id> [reason]`, `start | stop | restart | ensure <resource>`,
`resources`, `quit`, and every command the resources register.

### Multiplayer validation

Checks are automatic. Player damage requires positions at most three seconds old, a maximum 3D distance of 300 m and the same instance. Scripts must check permissions and balances on the server. Both players must have PvP enabled. Vehicle appearance and damage reports require a recent driver state. Vehicle theft requires a driver within 12 m. These checks add no commands or configuration keys. Client coordinates remain claims, not proof. Shots must match the reported weapon or the previous one for half a second after switching. VIMP checks the Windows launch policy before engine initialization.

### Traffic replication (s9)

Traffic reports the driver and three passenger models by seat. Local copies use up to 24 occupants and never replace someone already seated. A detected collision shares velocity and orientation without adding another impulse. Brief contacts between updates may be missed. Use `SetReplicationEnabled("traffic", false, id)` to disable incoming traffic for one player.

### SetOwnVehicleLights(mode, high, left, right)

In a client thread the driver sets headlights (0 automatic, 1 off, 2 on), high beams (mode 2 only) and left and right indicators. Enable both for hazards. Returns false on failure. sync_vehicles shares the horn, siren, radio station and SetOwnVehicleLights commands within 450 m. radio = off disables station sharing. The radio setting controls station sharing only. Commands from the three monitored game setters also update their respective fields. Internal changes that bypass these calls can remain local.

```lua
CreateThread(function()
    SetOwnVehicleLights(2, false, true, true)
    Wait(3000)
    SetOwnVehicleLights(0, false, false, false)
end)
```

### VIMP s12

SetServerWeather("shared") also shares rain and wind speed when available. For impact spin enable sync_vehicles and sync_velocity for drivers, and sync_traffic for traffic. Set weather = shared in server.cfg for the same effect at startup. The weather source reports every five seconds. With weather = shared, wind_direction accepts 0 to 359 degrees and defaults to 0. Use game for local direction. sync_equipment shares the latest on-foot projectile launch. For example, set wind_direction = 90 in server.cfg. Switching to weather = game releases the direction override.

### Phone input

phone = off also blocks the long press for WAiNKit. Lua bindings remain active. The co-op host can enable the phone with phone = on.

### Multiplayer session rules

Built-in rules need no block_scripts list. With game_map = off, the game map is blocked on hold and release. Rules stay active during reconnection. The ambient scene thread is protected from termination.

### Freeroam weapon selection

With weapon_wheel = off the wheel is blocked. In Freeroam, 1 holsters and 2 or 3 selects the previous or next weapon received through F3. Remap in KEYBOARD. Use `SetCurrentPedWeapon(PlayerPedId(), spec)` to request selection of an existing weapon without giving ammunition. The return value indicates dispatch, not possession.

### Player controls and administration

The server loading screen shows the VIMP logo in 4K. Freeroam opens again after a death and the player comes back once a spawn point is confirmed (`Config.MenuOnDeath`). The minimap artwork shifts two pixels north at 1440p to align bridges. The player stays centered. Scroll lists in F1, F3, F5 and pause with the wheel. F1 caches vehicle and weapon lists. F2 displays replies at the bottom. Admins can use Up and Down to review the last 100 events in memory, including joins, departures, refusals and VIMPGuard alerts. F3 offers one spawn choice per session, plus one after each death. Position is checked for four seconds after respawn. F3 stays available without location selection. With weather = shared the first player shares the weather cycle. F1 changes reach the engine without waiting five seconds, even if the next weather is unknown. Outside co-op, native trunk access is blocked and nearby cars are marked as searched. With slow_motion = off the engine filters simultaneous L3 and R3 clicks. Built-in rules work without BLOCK-NATIVES-ON.bat.

### VIMP menu and waypoint testing

The engine reuses the dynamic layer while its content stays unchanged. Freeroam sends the selected character even while paused. Overlapping menu elements retain their drawing order. Click the pause map to set a waypoint. Click it again to remove it. It appears on the minimap when nearby. Road routing is pending. Phone and companion filters also handle extra command arguments. Only the co-op host can use the phone with phone = on. Input filtering replaces three interceptions related to photos, rendering and outfits.

### Freeroam and pause settings

F3 shows Play first, then Confirm. With the same character, the vehicle request is queued directly after any spawn move. The pause menu separates VI-Engine presets from DLSS and FSR quality levels like the launcher. RequestVehicleSpawn(spec) queues a vehicle in front of the player. true means queued, without guaranteeing creation. Example: `local queued = RequestVehicleSpawn("sultan_base_spec")`.
