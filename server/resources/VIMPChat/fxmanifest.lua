-- VIMP chat: press T in the game, type, Enter. Lines starting with "/" are commands
-- (the client's own first, then the server's RegisterCommand). Add "ensure VIMPChat" to server.cfg.
fx_version 'cerulean'
game 'gta6'

author 'VIMP'
description 'Text chat in the game'
version '1.0.0'

shared_script 'config.lua'
client_script 'client/ui.lua'
client_script 'client/main.lua'
server_script 'server/main.lua'
