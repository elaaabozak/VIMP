local Config = Config.Blips
if not Config.Enabled then return end

-- VIMP blips, on the server: nothing to do but say what is set.
print(('VIMPBlips: %d icon%s, minimap %s'):format(#Config.Blips, #Config.Blips == 1 and '' or 's', Config.Minimap ~= false and 'on' or 'off'))
