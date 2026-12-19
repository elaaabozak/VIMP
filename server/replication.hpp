#pragma once
#include <string>
#include <string_view>
#include <cstdlib>

namespace replication {
enum Channel : unsigned {
    Players=1, Vehicles=2, Appearance=4, Health=8, Animation=16,
    Equipment=32, Props=64, Time=128, VehicleDamage=256, VehicleLook=512,
    Velocity=1024, Explosions=2048, Crowd=4096, Traffic=8192, All=16383
};
inline constexpr struct Option { const char* name; unsigned bit; const char* help; } options[] = {
    {"players",Players, "Other players' presence and position. Off also hides their related states."},{"vehicles",Vehicles, "Vehicles, seats, horn, siren, radio station and lights from game scripts and Lua. Needed by vehicle_damage and vehicle_look."},{"appearance",Appearance, "Characters' model and outfit."},
    {"health",Health, "Remote characters' shown health. Does not change the damage dealt."},{"animations",Animation, "Jumps, climbing, crouching and falls."},{"equipment",Equipment, "Remote characters' equipment and aim."},
    {"props",Props, "Props moved or broken on the map."},{"time",Time, "Shared clock from time_start and time_minute_ms."},{"vehicle_damage",VehicleDamage, "Visible vehicle damage."},
    {"vehicle_look",VehicleLook, "Paint and parts, also after parking."},{"velocity",Velocity, "Speed and movement vector, rotation after an impact for driven vehicles."},
    {"explosions",Explosions, "Explosions seen by one player's game, made in the others' (grenades, rockets, vehicles)."},
    {"crowd",Crowd, "Pedestrians: the game of the lowest player id in a zone keeps its own, the players near it see copies of them."},
    {"traffic",Traffic, "Traffic, driver, three passenger seats and impact motion shared by the lowest player ID within 150 m."}
};
inline unsigned channel(std::string_view name) {
    for (auto option : options) if (name == option.name) return option.bit;
    return 0;
}
inline unsigned effective(unsigned mask) {
    if (!(mask & Vehicles)) mask &= ~(VehicleDamage | VehicleLook);
    if (!(mask & Players)) mask &= ~(Appearance | Health | Animation | Equipment | Velocity | VehicleDamage | VehicleLook);
    return mask;
}

// Only state sent to a viewer. Cleanup, authentication, scripting and game authority remain independent.
inline bool filter(unsigned mask, const std::string& line, std::string& output) {
    mask = effective(mask);
    if (mask == All) return true;
    std::string_view data(line);
    const auto tag = data.substr(0, data.find('\t'));
    if (tag == "TIME") return mask & Time;
    if (tag == "PROP") return mask & Props;
    if (tag == "BLAST") return mask & Explosions;
    if (tag == "CROWD") return mask & Crowd;
    if (tag == "TRAFFIC") return mask & Traffic;
    if (tag == "VEH" || tag == "VEHICLE") return mask & Vehicles;
    if (tag == "SIGNAL") return (mask & (Players | Vehicles)) == (Players | Vehicles);
    if (tag == "LOOK") return mask & VehicleLook;
    if (tag == "DMG") return mask & VehicleDamage;
    if (tag == "CHAR" || tag == "OUTFIT") return mask & Appearance;
    if (tag != "POS") return true;
    if (!(mask & Players)) return false;
    constexpr unsigned fields = Vehicles | Health | Velocity | Animation | Equipment | Appearance;
    if ((mask & fields) == fields) return true;
    bool compactDriver = false, ride = false, flight = false;
    output.reserve(line.size());
    for (unsigned i=0;; ++i) {
        const auto end = data.find('\t');
        auto part = data.substr(0,end);
        if (i == 23 && part == "FLIGHT") {
            if (!(mask & Equipment)) break;
            flight = true;
        }
        if (ride && i == 26 && (!(mask & Velocity) || !(mask & Vehicles))) break;
        if (i) output += '\t';
        if (i == 8) compactDriver = (part == "-1" || part == "-3") && end != data.npos && data.find('\t',end+1) == data.npos;
        if (i == 23) ride = part == "RID";
        if (flight) output.append(part.data(), part.size());
        else if (ride && i >= 23) {
            if ((mask & Vehicles) && (i < 26 || (mask & Velocity))) output.append(part.data(), part.size());
            else output += '-';
        } else if (i == 18) {
            unsigned flags = std::strtoul(data.data(), nullptr, 10);
            if (!(mask & Vehicles)) flags &= ~(1u|4u|256u);
            if (!(mask & Velocity)) flags &= ~256u;
            if (!(mask & Animation)) flags &= ~(2u|16u|64u|128u);
            if (!(mask & Equipment)) flags &= ~32u;
            output += std::to_string(flags);
        } else if (i == 9 && compactDriver) output += (mask & Vehicles) ? std::string(part) : "-";
        else if (i == 9 && !(mask & Health)) output += '1';
        else if (i == 23 && !(mask & Appearance)) output += '-';
        else if (i == 24 && !(mask & Health)) output += '-';
        else if (i >= 25 && !(mask & Vehicles)) output += '-';
        else if ((!(mask & Vehicles) && (i==8 || i==10 || (i>=15 && i<=17))) ||
                 (!(mask & Velocity) && (i==7 || (i>=12 && i<=14))) ||
                 (!(mask & Equipment) && i>=19 && i<=22)) output += '0';
        else output.append(part.data(), part.size());
        if (end == data.npos) break;
        data.remove_prefix(end+1);
    }
    return true;
}
// player 0 targets the server. action -1 queries, 0 disables, 1 enables.
int configure(unsigned bit, int player, int action);

// What the players of this server may do: server.cfg decides, server Lua may change it, for everyone or for one player.
enum Rule : unsigned {
    Pvp=1, VehicleTheft=2, Loot=4, SlowMotion=8, QuickSelect=16,
    Money=32, Radio=64, Phone=128, Companion=256, CharacterSwitch=512, WeaponWheel=1024, Emotes=2048, Minimap=4096, Voice=8192, GameHud=16384, Highlight=32768, GameMap=65536, Interactions=131072, Scenarios=262144, ParkedVehicles=524288, Speech=1048576, VimpMinimap=2097152,
    // The game's own parts are all off unless server.cfg turns them on (user, 2026-12-18).
    DefaultRules=Pvp|Radio|Voice|VimpMinimap
};
inline constexpr Option rules[] = {
    {"pvp",Pvp, "Players can hurt each other."},
    {"vehicle_theft",VehicleTheft, "A player can pull another one out of their vehicle. Off: they take a free seat instead."},
    {"loot",Loot, "Characters and vehicles can be searched."},
    {"slow_motion",SlowMotion, "The special ability, and the slow motion of crashes and jumps."},
    {"quick_select",QuickSelect, "The game's quick-select wheel, pings and story character wheel."},
    {"money",Money, "Off: GetPedMoney returns 0 and SetPedMoney ignores writes for the local player. Keep the economy in server Lua."},
    {"radio",Radio, "Share the station between players. Does not disable the local radio wheel."},
    {"phone",Phone, "phone = off also blocks the long press for WAiNKit. Lua bindings remain active. The game's phone: in co-op (story = on) and for the host only, the player whose game runs on the server's own PC.\n# "
     "Off for everyone else, whatever is written here. A co-op server on a separate machine (a VPS): nobody has it.\n# "
     "The host joins through 127.0.0.1 or their local address: through their internet address they may not be recognised."},
    {"companion",Companion, "Calling the story companion and the companion's pings."},
    {"character_switch",CharacterSwitch, "Switching between the two story characters."},
    {"weapon_wheel",WeaponWheel, "The weapon wheel. Off blocks the wheel while resource bindings remain available."},
    {"emotes",Emotes, "The emote wheel and emotes."},
    {"minimap",Minimap, "The game's minimap and the players' radar of the engine. Off: both hidden on screen."},
    {"voice",Voice, "VIMP's own proximity voice (hold N to talk), within voice_range. Off for one player: they are muted.\n"
        "# Your server has its own voice script? voice = off: VIMP's voice, its key and its microphone icon are gone."},
    {"game_hud",GameHud, "The game's own HUD: money, health, focus and stamina. Off: hidden on screen (VIMPHealth shows its own bars)."},
    {"highlight",Highlight, "The game's highlight mode: both sticks make loot and doors glow."},
    {"game_map",GameMap, "The game's own map (pause screen). Off: only your server's map, VIMPMaps (M)."},
    {"interactions",Interactions, "The game's own interactions with the world: shop counters, drinks machines, tills (the F prompts). Off: stopped in the engine."},
    {"scenarios",Scenarios, "Street scenes: the characters the game places sitting, working, talking or smoking. Off: removed, even with ambient_peds = on."},
    {"parked_vehicles",ParkedVehicles, "The game's parked vehicles. Off: removed, even with ambient_traffic = on. Vehicles of players and of the server stay."},
    {"speech",Speech, "The game's own lines said by the players' characters. Off: they stay silent (VIMP's voice is not changed)."},
    {"vimp_minimap",VimpMinimap, "The server's own minimap (VIMPMaps), drawn by the engine for every picture shown. Off: no minimap at all."}
};
inline unsigned rule(std::string_view name) {
    for (auto option : rules) if (name == option.name) return option.bit;
    return 0;
}
// As configure.
int setRule(unsigned bit, int player, int action);
}
