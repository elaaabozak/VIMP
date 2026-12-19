local Config = Config.Spawn
if not Config.Enabled then return end

-- VIMP spawn points, on the server: nothing to do but say how many there are.
print(('spawn points: %d'):format(#Config.Spawns))
