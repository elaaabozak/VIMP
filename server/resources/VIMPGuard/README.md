# VIMPGuard

The server's anti-cheat and blacklists. By default **nothing is forbidden**: every weapon and every vehicle is
allowed, and only the checks below run. Everything is set in `config.lua`.

## Blacklists

- `Config.ForbiddenWeapons`: weapons by spec name (`weaponspec_launched_rpg_default`, as the admin menu's weapon list shows them).
- `Config.ForbiddenWeaponKinds`: whole kinds, the start of the spec name (`launched` = every launcher).
- `Config.ForbiddenVehicles`: vehicles by model hash (admin menu > Developer > aimed entity).

A player who holds a forbidden weapon (spawned, given or picked up) or sits in a forbidden vehicle gets
`Config.Action` at once (`Config.PunishForbidden = true`), or it is only logged (`false`).

## Checks

Each check counts a strike; `Config.Strikes` strikes within `Config.StrikeMinutes` give `Config.Action`.

| Check | Setting | |
|---|---|---|
| Hit distance | `Config.MaxHitDistance` (800 m) | a hit from farther away is cancelled |
| Hit damage | `Config.MaxHitDamage` (off) | a hit doing more is cancelled |
| Speed | `Config.MaxSpeed` (160 m/s) | moving faster on foot or in a vehicle (teleports, respawns and jumps over 500 m are ignored) |
| Chat spam | `Config.ChatPerTenSeconds` (6) | the message over the limit is not sent |
| Heartbeat | `Config.HeartbeatSeconds` (30 s) | the guard stopped answering in that player's game |

## Action

`Config.Action`: `'kick'` (default), `'ban'` (the server's own ban: Discord id, IP and PC) or `'log'` (console only).
The staff are never punished (`Config.StaffExempt`), and get a notification each time a rule is broken (`Config.NotifyStaff`).
Every break is written to the server console with the player's name and id.
