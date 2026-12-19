-- VIMP example resource: welcome message, a few chat commands, join/leave notices.
-- Started by "ensure VIMPServer" in server.cfg. Copy this folder to start your own resource.
fx_version 'cerulean'
game 'gta6'

author 'VIMP'
description 'Welcome message, basic chat commands, staff menu (F1) and console (F2)'
version '1.0.0'

shared_script 'config.lua'
client_script 'client/icons.lua'
client_script 'client/ui.lua'
client_script 'client/admin.lua'
server_script 'server.lua'
server_script 'server/admin.lua'
