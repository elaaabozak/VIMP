Config = {}

-- The key that opens the chat (a letter, F1..F24, RETURN, GRAVE, ...).
Config.OpenKey = 'T'

-- What the input line shows while it is empty.
Config.Prompt = 'Say something, or /command'

-- How many lines are shown, and how long (seconds) they stay after the last message.
Config.MaxLines = 10
Config.FadeSeconds = 15

-- The longest message a player may type.
Config.MaxLength = 200

-- Where the chat is: on the 'right' or the 'left' of the screen, its top (0..1 of the screen), and its width
-- and text size (745 units make the screen's height).
Config.Side = 'right'
Config.Y = 0.14
Config.Width = 300
Config.TextSize = 13

-- The card behind the messages, 0 (none) .. 255.
Config.Background = 205

-- The help shown next to each command the chat suggests (as the player types "/ki", /kill shows with it).
-- Add your own resources' commands here (or TriggerEvent('chat:addSuggestion', '/name', 'help') in a client script).
Config.CommandHelp = {
    help = 'the commands',
    players = 'who is on the server',
    me = '<action>  "* Name waves"',
    roll = '[sides]  a die for everyone to see',
    pos = 'where you are in the game',
    stats = '[id]  kills and deaths',
    heal = '[id]  full health (staff: another player)',
    kill = '[id]  kill yourself (staff: another player)',
    clearchat = 'empty your chat',
    freeroam = 'the free roam menu (character, vehicle, weapon)',
    map = 'the map',
    repair = 'repair your vehicle',
    vehicle = 'the vehicle menu (repair, colour, parts)',
    dirt = '<0-15>  how dirty your vehicle is',
}
