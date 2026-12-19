local Config = Config.Freeroam
if not Config.Enabled then return end

-- VIMP free roam, on the server: nothing to set up. The menu runs in each player's game (client/main.lua).
print('free roam: players get the spawn menu (' .. Config.MenuKey .. ' opens it again)')
