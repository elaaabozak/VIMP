#pragma once
// server.cfg is in English only. Files made by older servers hold French comments: at start, those exact
// lines are replaced by the English ones. Settings and the owner's own comments are never touched.
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

namespace config_english {
inline constexpr struct Line { std::string_view old, now; } lines[] = {
    { "# Launch Server.exe (or full paths). VIMP downloads them once. Empty: the defaults,",
      "# Launch Server.exe (or full paths). VIMP downloads them once. Empty picture or music: none." },
    { "# loading\\default.jpg and loading\\default.mp3 (VIMP's own when they are missing).",
      "#" },
    { "# Fiche publique VIMP - redémarrez le serveur après modification.",
      "# VIMP public listing: restart the server after a change." },
    { "# public = 1 publie le serveur. public = 0 le masque dans la liste.",
      "# public = 1 lists the server. public = 0 hides it from the list." },
    { "# name et mode indiquent le nom et le type de partie (ex. Roleplay).",
      "# name and mode give the server name and the game type (e.g. Roleplay)." },
    { "# description apparaît sous le nom. Si elle est vide, le site reçoit motd.",
      "# description shows under the name. When empty, the site gets motd." },
    { "# Le site abrège les textes longs. Le survol affiche le texte reçu.",
      "# The site shortens long texts. Hovering shows the full text." },
    { "# country attend deux lettres (FR, RO...). Laissez vide si inconnu.",
      "# country takes two letters (FR, RO...). Leave empty if unknown." },
    { "# banner_url attend un lien HTTPS direct vers votre image, sans espaces.",
      "# banner_url takes a direct HTTPS link to your picture, without spaces." },
    { "# Exemple : https://vimp.fr/banners/mon-serveur.jpg (format conseillé 3:1).",
      "# Example: https://vimp.fr/banners/my-server.jpg (3:1 recommended)." },
    { "# story = on active les missions et événements du scénario. off les désactive.",
      "# story = on turns on the story missions and events. off turns them off." },
    { "# ambient_peds = on active la circulation et les passants locaux.",
      "# ambient_peds = on turns on local traffic and passers-by." },
    { "# Cette option ne synchronise pas les PNJ entre les joueurs.",
      "# This option does not sync NPCs between players." },
    { "# discord_required = 1 impose Discord. 0 autorise aussi la connexion via IP et PC.",
      "# discord_required = 1 requires Discord. 0 also allows joining by IP and PC." },
    { "# Les places libres dépendent de max_players et des joueurs connectés.",
      "# Free slots depend on max_players and the players connected." },
    { "# Le relais mesure le ping. Les ressources indiquées sont celles du serveur.",
      "# The relay measures the ping. The resources listed are the server's." },
    { "# Ne mettez aucune donnée privée dans les textes publics.",
      "# Put no private data in public texts." },
    { "# Présence et position des autres joueurs. Désactiver masque aussi leurs états associés.",
      "# Other players' presence and position. Off also hides their related states." },
    { "# Véhicules, places, klaxon, sirène, station radio et éclairage des scripts du jeu et de Lua. Requis pour vehicle_damage et vehicle_look.",
      "# Vehicles, seats, horn, siren, radio station and lights from game scripts and Lua. Needed by vehicle_damage and vehicle_look." },
    { "# Modèle et tenue des personnages.",
      "# Characters' model and outfit." },
    { "# Santé affichée des personnages distants. Ne modifie pas les dégâts appliqués.",
      "# Remote characters' shown health. Does not change the damage dealt." },
    { "# Sauts, escalade, accroupissement et chutes.",
      "# Jumps, climbing, crouching and falls." },
    { "# Équipement et visée des personnages distants.",
      "# Remote characters' equipment and aim." },
    { "# Objets déplacés ou cassés sur la carte.",
      "# Props moved or broken on the map." },
    { "# Horloge partagée selon time_start et time_minute_ms.",
      "# Shared clock from time_start and time_minute_ms." },
    { "# Dégâts visibles sur les véhicules.",
      "# Visible vehicle damage." },
    { "# Peinture et pièces, y compris après stationnement.",
      "# Paint and parts, also after parking." },
    { "# Vitesse et vecteur de déplacement, rotation après un choc pour les véhicules conduits.",
      "# Speed and movement vector, rotation after an impact for driven vehicles." },
};

inline std::string translate(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size();) {
        const auto end = text.find('\n', at);
        const auto next = end == std::string::npos ? text.size() : end + 1;
        std::string_view line(text.data() + at, next - at);
        auto body = line;
        while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) body.remove_suffix(1);
        const auto ending = line.substr(body.size());
        for (const auto& known : lines) if (body == known.old) { body = known.now; break; }
        out.append(body).append(ending);
        at = next;
    }
    return out;
}

// Written beside the file, then put in its place: a failed write leaves the owner's file as it was.
inline void update(const std::filesystem::path& path) {
    std::string text;
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) return;
        text.assign(std::istreambuf_iterator<char>(in), {});
        if (in.bad()) return;
    }
    const auto english = translate(text);
    if (english == text) return;
    auto temporary = path;
    temporary += ".new";
    std::error_code ec;
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out.write(english.data(), static_cast<std::streamsize>(english.size()));
    out.close();
    if (out) std::filesystem::rename(temporary, path, ec);
    if (!out || ec) std::filesystem::remove(temporary, ec);
}
}
