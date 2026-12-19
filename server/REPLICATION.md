# Réplication VIMP 1.0.0

## Impacts, tirs et météo (s12)

Après un choc, le conducteur peut ajouter SPIN et trois vitesses angulaires à POS. Le serveur contrôle chaque composante de −32 à 32 et transmet le suffixe après RID si les canaux véhicules et vitesse sont actifs. TRAFFIC accepte aussi 19 champs au lieu de 16 pour un choc avec rotation. La physique reste locale. À pied, la visée correspond au dernier tir observé avant l’envoi. Le suffixe FLIGHT décrit le décalage initial par rapport au joueur (4 m maximum) et la vitesse (2 à 200). Seul le dernier tir à pied peut porter cette mesure. Le serveur retire ces données si sync_equipment est coupé. Le jeu destinataire simule la suite de la trajectoire. En cas de tonneau, le conducteur transmet aussi la rotation toutes les 150 ms pendant 1,5 seconde au maximum, tant que la vitesse angulaire reste significative.

## Équipements des véhicules (s10)

sync_vehicles partage le klaxon, la sirène, la station et les commandes d’éclairage du conducteur dans un rayon de 450 m. Seuls les appels aux fonctions natives suivies ou à SetOwnVehicleLights sont transmis. radio = off coupe le partage de la station. Les commandes émises en interne sans passer par ces fonctions peuvent rester locales. Le message SIGNAL contient la clé du véhicule, le klaxon, la sirène, la station et les feux. Le serveur ajoute le conducteur et vérifie la clé, la zone, la distance et la fréquence (16 messages par seconde). Un tiret indique une valeur inconnue. Le klaxon expire après 450 ms de silence, les autres commandes temporaires après 2,5 s. La radio transmet la station uniquement.

## Véhicules partagés (s9)

Le serveur attribue une clé valable tant que le véhicule est enregistré dans cette session. Les positions complètes peuvent fournir cette clé après les 20 champs habituels. Le serveur vérifie instance, modèle et disponibilité avant la reprise. Le client recherche le personnage local aux places 0 à 2. À défaut, il propose la seule place occupée si elle est identifiable. Le serveur conserve la réservation existante, sinon accorde la place suggérée si disponible, puis la première place libre. Il refuse un quatrième passager. La place attribuée aux répliques ne garantit pas la place physique du joueur local. Le premier rattachement sans clé utilise encore le modèle et la proximité. Les positions compactes conservent leur identifiant de trajet. Aucun nouveau réglage Lua ou server.cfg.

En s8, DMG et LOOK commencent par la clé du véhicule. Le serveur vérifie le conducteur et son instance, puis ajoute son identifiant devant la clé (0 pour une voiture stationnée). Les dégâts, les réparations partielles, la peinture et les pièces suivent le véhicule lors du stationnement et des changements de conducteur. Le dernier état reçu reste en mémoire pendant la session.

## Vérification du client VIEngine

Le tableau ci-dessous décrit les canaux du protocole. Leur activation ne garantit pas que le client sait déjà reproduire chaque effet dans le jeu.

Le client utilise le profil natif de la version reconnue du jeu. Il sélectionne les 64 joueurs distants les plus proches dans un rayon de 424 mètres, avec une demande de création par cycle au maximum. Le moteur confie la marche et la course au jeu.

Les fichiers `replica.rs` et `appearance.rs` du client appliquent les canaux suivants. Ses essais utilisent un faux jeu et le vrai serveur en local. **Rien n’est encore vérifié en jeu.**

| Canal | Dans le client VIEngine |
|---|---|
| vehicles | Modèle exact, rotation, passagers, véhicules laissés ou créés par le serveur (32 au maximum) |
| vehicle_damage | Portes, pneus, vitres, carrosserie et moteur, dans les deux sens |
| appearance | Personnage choisi et tenue, pièce par pièce |
| health | Mort, retour en vie, dégâts entre joueurs |
| animations | Saut, escalade, accroupissement et chute |
| equipment | Arme en main, visée et tirs |
| velocity | Trajectoire entre deux positions |
| time | Horloge du jeu |
| weather | One sky for everyone (server.cfg `weather`, see below) |
| voice | Proximity voice, hold N (see below) |
| explosions | Explosions seen near a player, made in the other games (see below) |
| crowd | Pedestrians shared by one game per zone (see below) |
| traffic | Traffic shared by one game per zone (see below) |
| vehicle_look | Peinture et pièces du véhicule |
| props | Objets de la carte déplacés ou cassés, dans un rayon de 12 mètres |

Un objet n’est suivi qu’après deux secondes sans bouger. Si la recherche d’objets est trop lente sur un PC, elle se réduit puis s’arrête.

À contrôler en jeu avec deux clients, en particulier les rebonds et les projectiles rapides.

Avec `SetPlayerRoutingBucket(id, bucket)`, le serveur place des joueurs dans des mondes séparés : rien de ces canaux ne passe d’un monde à l’autre.

Au démarrage, le journal indique les fonctions du jeu introuvables (`natives not found`). Seul l’effet concerné est coupé.

Pour essayer seul, tapez `bot run` ou `bot drive` dans la console du serveur.

### Contrôles à vérifier en jeu

1. Démarrez un serveur avec les six ressources de `server.cfg.example`. Après votre arrivée dans le monde, ouvrez Freeroam avec F3. Sélectionnez un point de départ et vérifiez la position après validation. Pour demander une Sultan, choisissez une zone dégagée devant le personnage.
2. Ouvrez le chat avec T. Saisissez `/freeroam` et validez. Fermez le menu avec Échap. Vérifiez que le jeu reprend les commandes et que les touches de déplacement ne bougent pas le personnage pendant la saisie.
3. Ouvrez la carte avec M. Sans image compatible, une grille kilométrique sert de repère. Vérifiez les points de départ et les autres joueurs. Utilisez les flèches et la molette, puis fermez la carte avec Échap.
4. Avec deux clients, vérifiez les déplacements dans les deux sens, le départ et le retour d’un joueur. Vérifiez aussi que l’ancien personnage disparaît après une reconnexion. Pour un essai individuel, utilisez `TEST-VIMPBOT.bat`. F1 et le vol sont réservés à l’administration de cet essai local.

Depuis la racine du projet, `VIEngine/tools/test-vimpbot-network.ps1` lance les tests de transport avec le serveur de test local sur le port 49879. Les tests de transport ne lancent ni le rendu du jeu ni les animations.

Dans server.cfg, chaque canal est actif par défaut. Utilisez par exemple `sync_vehicle_damage = off` puis redémarrez le serveur. Dans une ressource Lua serveur, utilisez le nom sans le préfixe `sync_`.

| Canal | État transmis |
|---|---|
| players | Présence et position des autres joueurs et des bots de test |
| vehicles | Véhicules stationnés, modèle, occupant et rotation |
| vehicle_damage | Dégâts visuels du véhicule, y compris le dernier état reçu avant le stationnement pour les nouveaux arrivants (DMG, joueur 0, clé du véhicule, état) |
| vehicle_look | Personnalisation du véhicule |
| appearance | Personnage et tenue |
| health | Santé affichée des autres joueurs |
| animations | Saut, escalade, accroupissement et chute |
| equipment | Équipement tenu, visée et compteur de tirs |
| velocity | Vitesse et vecteur de déplacement |
| props | Objets de la carte déplacés ou cassés |
| time | Horloge commune |
| explosions | Explosions (grenades, rockets, vehicles), `sync_explosions` |
| crowd | Pedestrians, `sync_crowd` |
| traffic | Traffic, `sync_traffic` |

```lua
SetReplicationEnabled("props", false) -- pour tout le serveur
AddEventHandler("playerJoining", function()
    local id = tonumber(source)
    if id and id > 0 then
        SetReplicationEnabled("animations", false, id)
        print(IsReplicationEnabled("animations", id))
    end
end)
```

Le troisième argument limite ce que reçoit ce joueur jusqu’à sa déconnexion. Sans identifiant, la modification concerne tout le serveur jusqu’au redémarrage. Les deux fonctions renvoient l’état effectif, ou nil pour un joueur absent. Une autorisation individuelle respecte les restrictions globales. Réservez ces appels au serveur et vérifiez les permissions avant de proposer des préférences en jeu.

Sans players, les états liés aux personnages sont également coupés. Les véhicules stationnés restent indépendants. Les canaux vehicle_damage et vehicle_look nécessitent players et vehicles. Le serveur continue de traiter les positions et les règles de jeu. Désactiver health ne rend personne invincible.

Les réglages filtrent les prochains envois et les états transmis à l’arrivée. Couper players retire les personnages distants. Couper un autre canal ne réinitialise pas forcément un objet déjà affiché. L’horloge revient à la prochaine synchronisation périodique. Les événements personnalisés Lua restent indépendants.

## Règles du serveur

Les règles de server.cfg, `on` ou `off`, disent ce que les joueurs ont le droit de faire.

| Règle | Par défaut | Effet si elle est active |
|---|---|---|
| pvp | on | Les joueurs peuvent se blesser. Le serveur refuse les coups sinon. |
| vehicle_theft | off | Un joueur peut en sortir un autre de son véhicule. Sinon, il prend une place libre. |
| loot | off | Les personnages et les véhicules peuvent être fouillés. |
| slow_motion | off | Capacité spéciale et ralenti des accidents et des sauts. |
| quick_select | off | Roue rapide, repères et roue des personnages. |
| money | on | Off: GetPedMoney returns 0 and SetPedMoney ignores changes for the local player while the handlers are available. No periodic reset. Other inventory or reward paths are unverified. Keep authoritative balances in server Lua. |
| radio | on | Station replication. Does not block the radio wheel. |
| phone | on | The game's phone. |
| companion | on | Calling the story companion, companion pings. |
| character_switch | on | Switching between the two story characters. |
| weapon_wheel | on | Weapon wheel and weapon selection keys. |
| emotes | on | Emote wheel and emotes. |
| minimap | on | Minimap modes (expand, simple) and the engine's players radar. The game's minimap itself is not hidden yet. |
| voice | on | Proximity voice. Off for one player (`SetServerRule("voice", false, id)`): they are muted and hear no one. |
| scenarios | off | Scènes de rue du jeu (personnages assis, au travail, qui discutent). Coupées aussi par ambient_peds = off. |
| parked_vehicles | off | Véhicules garés du jeu. Coupés aussi par ambient_traffic = off. |
| speech | off | Répliques du jeu dites par les personnages des joueurs. La voix VIMP ne change pas. |

```lua
SetServerRule("pvp", false)        -- pour tout le serveur
SetServerRule("pvp", true, id)     -- pour ce joueur, jusqu'à sa déconnexion
print(IsServerRuleEnabled("loot")) -- aussi côté client, sans identifiant
```

pvp et vehicle_theft doivent être actives pour les deux joueurs concernés.

## Weather

`weather` (server.cfg) is the same for every player:

| Value | Effect |
|---|---|
| shared (default) | The game of one player (the first one in) keeps its own weather cycle and tells the server; every other game is given that weather within 5 s. When that player leaves, another player's game takes over. |
| game | Each player keeps their own weather, as before. |
| a name or a key | That weather for everyone, held: `clear`, `clouds`, `rain`, `thunder`, `foggy`... (key = joaat of the lower-case name) or `0x54a69840`. |

```lua
SetServerWeather("rain")      -- everyone, held
SetServerWeather("shared")    -- back to one player's game cycle
print(GetServerWeather())     -- "shared", "game" or the key in use ("0x54a69840")
```

The client reads the weather with GET_NEXT_WEATHER_TYPE_HASH_NAME and sets it with SET_WEATHER_TYPE (0x01F6A4A5A6E8B0E5, by key) then SET_CURR_WEATHER_STATE (0x5E2192A205C1C357, arguments supposed). Which names this game knows is unverified: the server log writes `Weather: 0x...` each time the leading game's weather changes, which gives the real keys. Not split by routing bucket. In shared mode the leader may append rain (0 to 1) and wind speed (0 to 40) to WEATHER every five seconds. These are protocol limits. Followers check every five seconds and release overrides on mode or leader changes or once samples are older than 12.5 seconds. Shared WEATHER optionally includes W=degrees before the climate fields, for the leader too. With weather = shared, wind_direction accepts 0 to 359 degrees and defaults to 0. Use game for local direction.

## Explosions

Each game looks for explosions within 80 m of its player every 150 ms (IS_EXPLOSION_IN_SPHERE 0x27D3446F29D227B9, then IS_EXPLOSION_IN_AREA 0xEC5DA52C7C6E45BC halving a box, 21 questions, to 2 m), finds its kind (0 to 63) and tells the server `BLAST <x> <y> <z> <kind>`. The server passes one on to the other games of the bucket (`BLAST <player> <x> <y> <z> <kind>`) and drops the others within 6 m and 2 s, since every game near it sees the same one. A game makes it with ADD_OWNED_EXPLOSION (0x9B2B2FE927B56E85), owned by that player's character, unless one already went off there; with `pvp` off it does no damage. Both search natives are "likely" in the native database: unverified in game. At most 4 a second per player.

A parked vehicle that one game saw pushed, hit or turned over is told once it is still again, moved 0.7 m or turned 20 degrees: `VEHMOVE <key> <x> <y> <z> <pitch> <roll> <yaw>`, by games within 60 m. The server takes it for a vehicle nobody drives, in the same bucket, within 40 m of where it stood, keeps the new place for later games and passes it on; the others put it there. At most 8 a second per player.

Copy vehicles are not invincible: what a player's shots take off a copy's vehicle (body and engine, out of 250) is given back at once and told, gathered three times a second at most: `VHIT <key> <body> <engine>`. With `pvp` on for both, the server tells the driver (`VHURT <attacker> <key> <body> <engine>`), whose game takes it off; its `DMG` then reaches every game.

## Crowd (pedestrians)

In a zone, the game whose player has the lowest id with no lower id within 150 m keeps its own pedestrians and, while another player is within 250 m, tells them twice a second: the 24 nearest within 100 m that are not players, not mission characters and not dead, `CROWD <serial>,<model hex>,<x>,<y>,<z>,<heading>,<speed>;...`. The server passes it to the other games of the bucket within 300 m (`CROWD <player> <list>`), at most 4 a second per player, nothing kept. The other games show copies of the 12 nearest within 90 m (walking where they walk, same model) and, while they show some, stop their own pedestrians from coming (density 0). A copy goes when it is no longer told for 3 s; when the leading player leaves, the next lowest id takes over. Unverified in game: the copies use the remote players' character task.

## Traffic

La désactivation de sync_traffic ou sync_crowd retire les copies concernées au prochain cycle du jeu, sans attendre le délai réseau.

Le serveur vérifie la priorité dans un rayon de 150 m en 3D dans la même instance. Une copie de circulation ne doit ni reprendre un véhicule présent avant sa création, ni supprimer une voiture reprise par un joueur.

Same leader as the crowd. While another player is within 250 m, the leading game tells five times a second its 16 nearest vehicles within 150 m that are not players', not standing server vehicles, not mission ones and not its own: `TRAFFIC <serial>,<model hex>,<x>,<y>,<z>,<heading>,<vx>,<vy>,<vz>;...`. The server passes it to the other games of the bucket within 300 m (`TRAFFIC <player> <list>`), at most 8 a second per player. The other games make copies of the 12 nearest within 140 m (asked to the game like standing vehicles, one every 2 s, taken when one of that model appears there), drive each one towards where it should be now (told place plus speed times the time since), put it there when more than 6 m off, and stop their own traffic (density 0) while they show some. A copy goes 3 s after it is no longer told. Traffic reports the driver and three passenger models by seat. Local copies use up to 24 occupants and never replace someone already seated. A detected collision shares velocity and orientation without adding another impulse. Brief contacts between updates may be missed. TRAFFIC accepts 9, 13 or 16 fields. After velocity come four hexadecimal models (driver then seats 0–2, zero for empty), then optionally three rotation angles in degrees during contact. Player POS bit 256 marks initial contact for drivers with rotation and velocity enabled. Each velocity component is bounded to ±150 and each rotation angle to ±360° inclusive, including rounded values. This does not synchronize the physics solver. See [native research](VEHICLE_NATIVES.md).

## Voice

Hold the push-to-talk key (**N** by default; launcher Settings > VOICE: key, microphone, microphone volume 0-200 %, output, voices volume) to talk, game window in front, not while typing. Opus, 48 kHz mono, 20 ms frames, about 24 kbit/s, only while the key is held. The microphone is opened when N is pressed and closed a second after it is released. Devices by name (waveIn/waveOut), Windows' default when none is chosen or it is gone. The launcher passes `VI_VOICE_KEY`, `VI_VOICE_MIC`, `VI_VOICE_OUT`, `VI_VOICE_MIC_VOLUME`, `VI_VOICE_VOLUME`.

The server passes each frame only to the players of the same routing bucket within `voice_range` metres (server.cfg, default 30, 0 = no voice), both with the rule `voice`. The client then plays it louder the nearer the speaker is (full up to a fifth of the range, fading to nothing at the range), with 40 ms of buffer against network jitter.

Client Lua: `NetworkIsPlayerTalking(id)` (another player heard in the last 300 ms), `NetworkIsPlayerTalking()` (this player).

Wire: client `VOICE <sequence> 1 48000 <hex>`; server `VOICE <player> <sequence> 1 48000 <hex>` and `VOICECFG <range>` at join. At most 60 frames a second per player.

## Personnage du joueur

`player_model` (server.cfg) est le personnage de tous, dans leur propre jeu et chez les autres. `SetPlayerCharacter(id, modèle)` côté serveur ou `SetPlayerCharacter(modèle)` côté client en donne un autre. Le changement attend que le joueur soit à pied et en vie. Le personnage de l'histoire est gardé caché, puis rendu à la déconnexion. À vérifier en jeu.
