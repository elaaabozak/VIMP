-- VIMP's own pause menu (Escape, or a pad's Menu button) and the microphone's light, on every server.
-- Run by the engine in a state of its own: what it knows of the player (friends, settings, keys) never
-- reaches a server's scripts. What the server adds comes as events: VIMP:serverInfo, VIMP:pauseButton,
-- VIMP:openPause, VIMP:pauseEnabled. VIMPMaps draws the map in the place given by VIMP:pauseMap.

-- The launcher's language (VI_LANG: en, fr, ru, it, es, de): every text of this menu in it (user 2026-12-18 15:37).
local LANG = (GetLauncherLanguage and GetLauncherLanguage() or 'en'):lower()
local SAID = {
    fr = {
        ["SESSION"] = "SESSION",
        ["FRIENDS"] = "AMIS",
        ["DISPLAY"] = "AFFICHAGE",
        ["GAMEPLAY"] = "JEU",
        ["GRAPHICS"] = "GRAPHISMES",
        ["ADVANCED"] = "AVANCÉ",
        ["EXPERT"] = "EXPERT",
        ["KEYBOARD"] = "CLAVIER",
        ["SERVER CONTROLS"] = "TOUCHES DU SERVEUR",
        ["PAUSE"] = "PAUSE",
        ["ABOUT"] = "DÉTAILS",
        ["SERVER"] = "SERVEUR",
        ["%d%s PLAYERS"] = "%d%s JOUEURS",
        ["Resume"] = "Reprendre",
        ["Friends"] = "Amis",
        ["Disconnect"] = "Se déconnecter",
        ["Disconnect: press again"] = "Se déconnecter : appuie encore",
        ["Return to desktop"] = "Retour au bureau",
        ["Return to desktop: press again"] = "Retour au bureau : appuie encore",
        ["Join %s: press again"] = "Rejoindre %s : appuie encore",
        ["Plays on a VIMP server. Select twice to leave this one and join."] = "Joue sur un serveur VIMP. Sélectionne deux fois pour quitter celui-ci et le rejoindre.",
        ["Online on Discord."] = "En ligne sur Discord.",
        ["Offline."] = "Hors ligne.",
        ["No friend yet"] = "Pas encore d'ami",
        ["Discord is not linked"] = "Discord n'est pas lié",
        ["Your Discord friends show here, and those you add in VIMP's launcher (Friends)."] = "Tes amis Discord s'affichent ici, ainsi que ceux ajoutés dans le launcher VIMP (Amis).",
        ["Link Discord in VIMP's launcher (Friends): your friends then show here."] = "Lie Discord dans le launcher VIMP (Amis) : tes amis s'afficheront ici.",
        ["%s  /%s\n\nServer's key: %s.%s\n\nEnter: press the new key. Delete: no key. Backspace: the server's key again.\nYour choice is kept for this resource on every server."] = "%s  /%s\n\nTouche du serveur : %s.%s\n\nEntrée : appuie sur la nouvelle touche. Suppr : aucune touche. Retour arrière : la touche du serveur.\nTon choix est gardé pour cette ressource sur tous les serveurs.",
        ["\nAlso on this key: "] = "\nAussi sur cette touche : ",
        ["This server has no keys of its own"] = "Ce serveur n'a pas de touches à lui",
        ["Mouse sensitivity"] = "Sensibilité de la souris",
        ["How fast the camera turns with the mouse."] = "La vitesse à laquelle la caméra tourne avec la souris.",
        ["A key of the game, the same as in VIMP's launcher.\n\nEnter: press the new key. Delete: no key."] = "Une touche du jeu, la même que dans le launcher VIMP.\n\nEntrée : appuie sur la nouvelle touche. Suppr : aucune touche.",
        ["Reset all keys"] = "Réinitialiser toutes les touches",
        ["Reset all keys: press again"] = "Réinitialiser toutes les touches : appuie encore",
        ["Every key of the game back to the Classic PC layout."] = "Toutes les touches du jeu reviennent à la disposition PC classique.",
        ["None (native game)"] = "Aucun (jeu natif)",
        ["VI-Engine (recommended)"] = "VI-Engine (recommandé)",
        ["DLSS MFG (NVIDIA, up to 6x)"] = "DLSS MFG (NVIDIA, jusqu’à 6x)",
        ["VI-Engine (any card, up to 6x)"] = "VI-Engine (toute carte, jusqu’à 6x)",
        ["Move forward"] = "Avancer",
        ["Move back"] = "Reculer",
        ["Move left"] = "Aller à gauche",
        ["Move right"] = "Aller à droite",
        ["Run"] = "Courir",
        ["Walk"] = "Marcher",
        ["Jump / Handbrake"] = "Sauter / Frein à main",
        ["Crouch / Back"] = "S’accroupir / Retour",
        ["Melee"] = "Corps à corps",
        ["Enter vehicle / Interact"] = "Entrer dans un véhicule / Interagir",
        ["Aim (key)"] = "Viser (touche)",
        ["Shoot (key)"] = "Tirer (touche)",
        ["Weapon wheel"] = "Roue des armes",
        ["Cover"] = "Se mettre à couvert",
        ["Look behind"] = "Regarder derrière",
        ["Focus"] = "Concentration",
        ["Change view"] = "Changer de vue",
        ["Phone (D-pad up)"] = "Téléphone (haut de la croix)",
        ["Horn"] = "Klaxon",
        ["Headlights"] = "Phares",
        ["Radio"] = "Radio",
        ["Map"] = "Carte",
        ["Nothing to change here"] = "Rien à changer ici",
        ["\n\nSet in VIMP's launcher."] = "\n\nRéglé dans le launcher VIMP.",
        ["\n\nFrom the next start of the game."] = "\n\nAu prochain lancement du jeu.",
        ["PRESS A KEY"] = "APPUIE SUR UNE TOUCHE",
        ["This server shows no map."] = "Ce serveur n'affiche pas de carte.",
        ["Welcome!"] = "Bienvenue !",
        ["%d player  |  %s scripts"] = "%d joueur  |  %s scripts",
        ["%d players  |  %s scripts"] = "%d joueurs  |  %s scripts",
        ["DISCORD CONNECTED"] = "DISCORD CONNECTÉ",
        ["DISCORD NOT CONNECTED"] = "DISCORD NON CONNECTÉ",
        ["Back"] = "Retour",
        ["Select"] = "Choisir",
        ["Open the chat"] = "Ouvrir le chat",
        ["Free roam menu"] = "Menu freeroam",
        ["Holster weapon"] = "Ranger l'arme",
        ["Next Freeroam weapon"] = "Arme suivante",
        ["Previous Freeroam weapon"] = "Arme précédente",
        ["Vehicle menu"] = "Menu véhicule",
        ["Open the map"] = "Ouvrir la carte",
        ["Staff menu"] = "Menu staff",
        ["Staff console"] = "Console staff",
    },
    ru = {
        ["SESSION"] = "СЕССИЯ",
        ["FRIENDS"] = "ДРУЗЬЯ",
        ["DISPLAY"] = "ЭКРАН",
        ["GAMEPLAY"] = "ИГРА",
        ["GRAPHICS"] = "ГРАФИКА",
        ["ADVANCED"] = "ДОПОЛНИТЕЛЬНО",
        ["EXPERT"] = "ЭКСПЕРТ",
        ["KEYBOARD"] = "КЛАВИАТУРА",
        ["SERVER CONTROLS"] = "КЛАВИШИ СЕРВЕРА",
        ["PAUSE"] = "ПАУЗА",
        ["ABOUT"] = "ПОДРОБНО",
        ["SERVER"] = "СЕРВЕР",
        ["%d%s PLAYERS"] = "%d%s ИГРОКОВ",
        ["Resume"] = "Продолжить",
        ["Friends"] = "Друзья",
        ["Disconnect"] = "Отключиться",
        ["Disconnect: press again"] = "Отключиться: нажмите ещё раз",
        ["Return to desktop"] = "Выйти на рабочий стол",
        ["Return to desktop: press again"] = "Выйти на рабочий стол: нажмите ещё раз",
        ["Join %s: press again"] = "Присоединиться к %s: нажмите ещё раз",
        ["Plays on a VIMP server. Select twice to leave this one and join."] = "Играет на сервере VIMP. Выберите дважды, чтобы выйти отсюда и присоединиться.",
        ["Online on Discord."] = "В сети в Discord.",
        ["Offline."] = "Не в сети.",
        ["No friend yet"] = "Пока нет друзей",
        ["Discord is not linked"] = "Discord не привязан",
        ["Your Discord friends show here, and those you add in VIMP's launcher (Friends)."] = "Здесь показаны ваши друзья из Discord и те, кого вы добавили в лаунчере VIMP (Друзья).",
        ["Link Discord in VIMP's launcher (Friends): your friends then show here."] = "Привяжите Discord в лаунчере VIMP (Друзья): ваши друзья появятся здесь.",
        ["%s  /%s\n\nServer's key: %s.%s\n\nEnter: press the new key. Delete: no key. Backspace: the server's key again.\nYour choice is kept for this resource on every server."] = "%s  /%s\n\nКлавиша сервера: %s.%s\n\nEnter: нажмите новую клавишу. Delete: без клавиши. Backspace: снова клавиша сервера.\nВаш выбор сохраняется для этого ресурса на всех серверах.",
        ["\nAlso on this key: "] = "\nТакже на этой клавише: ",
        ["This server has no keys of its own"] = "У этого сервера нет своих клавиш",
        ["Mouse sensitivity"] = "Чувствительность мыши",
        ["How fast the camera turns with the mouse."] = "Как быстро камера поворачивается мышью.",
        ["A key of the game, the same as in VIMP's launcher.\n\nEnter: press the new key. Delete: no key."] = "Клавиша игры, та же, что в лаунчере VIMP.\n\nEnter: нажмите новую клавишу. Delete: без клавиши.",
        ["Reset all keys"] = "Сбросить все клавиши",
        ["Reset all keys: press again"] = "Сбросить все клавиши: нажмите ещё раз",
        ["Every key of the game back to the Classic PC layout."] = "Все клавиши игры возвращаются к классической раскладке ПК.",
        ["None (native game)"] = "Нет (родная картинка игры)",
        ["VI-Engine (recommended)"] = "VI-Engine (рекомендуется)",
        ["DLSS MFG (NVIDIA, up to 6x)"] = "DLSS MFG (NVIDIA, до 6x)",
        ["VI-Engine (any card, up to 6x)"] = "VI-Engine (любая карта, до 6x)",
        ["Move forward"] = "Вперёд",
        ["Move back"] = "Назад",
        ["Move left"] = "Влево",
        ["Move right"] = "Вправо",
        ["Run"] = "Бег",
        ["Walk"] = "Ходьба",
        ["Jump / Handbrake"] = "Прыжок / Ручной тормоз",
        ["Crouch / Back"] = "Присесть / Назад",
        ["Melee"] = "Ближний бой",
        ["Enter vehicle / Interact"] = "Сесть в транспорт / Действие",
        ["Aim (key)"] = "Прицел (клавиша)",
        ["Shoot (key)"] = "Стрельба (клавиша)",
        ["Weapon wheel"] = "Оружейное колесо",
        ["Cover"] = "Укрытие",
        ["Look behind"] = "Смотреть назад",
        ["Focus"] = "Фокус",
        ["Change view"] = "Сменить вид",
        ["Phone (D-pad up)"] = "Телефон (вверх на крестовине)",
        ["Horn"] = "Сигнал",
        ["Headlights"] = "Фары",
        ["Radio"] = "Радио",
        ["Map"] = "Карта",
        ["Nothing to change here"] = "Здесь нечего менять",
        ["\n\nSet in VIMP's launcher."] = "\n\nНастраивается в лаунчере VIMP.",
        ["\n\nFrom the next start of the game."] = "\n\nСо следующего запуска игры.",
        ["PRESS A KEY"] = "НАЖМИТЕ КЛАВИШУ",
        ["This server shows no map."] = "Этот сервер не показывает карту.",
        ["Welcome!"] = "Добро пожаловать!",
        ["%d player  |  %s scripts"] = "%d игрок  |  скриптов: %s",
        ["%d players  |  %s scripts"] = "Игроков: %d  |  скриптов: %s",
        ["DISCORD CONNECTED"] = "DISCORD ПОДКЛЮЧЁН",
        ["DISCORD NOT CONNECTED"] = "DISCORD НЕ ПОДКЛЮЧЁН",
        ["Back"] = "Назад",
        ["Select"] = "Выбрать",
        ["Open the chat"] = "Открыть чат",
        ["Free roam menu"] = "Меню свободной игры",
        ["Holster weapon"] = "Убрать оружие",
        ["Next Freeroam weapon"] = "Следующее оружие",
        ["Previous Freeroam weapon"] = "Предыдущее оружие",
        ["Vehicle menu"] = "Меню транспорта",
        ["Open the map"] = "Открыть карту",
        ["Staff menu"] = "Меню персонала",
        ["Staff console"] = "Консоль персонала",
    },
    it = {
        ["SESSION"] = "SESSIONE",
        ["FRIENDS"] = "AMICI",
        ["DISPLAY"] = "SCHERMO",
        ["GAMEPLAY"] = "GIOCO",
        ["GRAPHICS"] = "GRAFICA",
        ["ADVANCED"] = "AVANZATE",
        ["EXPERT"] = "ESPERTO",
        ["KEYBOARD"] = "TASTIERA",
        ["SERVER CONTROLS"] = "TASTI DEL SERVER",
        ["PAUSE"] = "PAUSA",
        ["ABOUT"] = "DETTAGLI",
        ["SERVER"] = "SERVER",
        ["%d%s PLAYERS"] = "%d%s GIOCATORI",
        ["Resume"] = "Riprendi",
        ["Friends"] = "Amici",
        ["Disconnect"] = "Disconnetti",
        ["Disconnect: press again"] = "Disconnetti: premi di nuovo",
        ["Return to desktop"] = "Torna al desktop",
        ["Return to desktop: press again"] = "Torna al desktop: premi di nuovo",
        ["Join %s: press again"] = "Raggiungi %s: premi di nuovo",
        ["Plays on a VIMP server. Select twice to leave this one and join."] = "Gioca su un server VIMP. Seleziona due volte per lasciare questo e raggiungerlo.",
        ["Online on Discord."] = "Online su Discord.",
        ["Offline."] = "Offline.",
        ["No friend yet"] = "Ancora nessun amico",
        ["Discord is not linked"] = "Discord non è collegato",
        ["Your Discord friends show here, and those you add in VIMP's launcher (Friends)."] = "Qui compaiono i tuoi amici Discord e quelli aggiunti nel launcher VIMP (Amici).",
        ["Link Discord in VIMP's launcher (Friends): your friends then show here."] = "Collega Discord nel launcher VIMP (Amici): i tuoi amici appariranno qui.",
        ["%s  /%s\n\nServer's key: %s.%s\n\nEnter: press the new key. Delete: no key. Backspace: the server's key again.\nYour choice is kept for this resource on every server."] = "%s  /%s\n\nTasto del server: %s.%s\n\nInvio: premi il nuovo tasto. Canc: nessun tasto. Backspace: di nuovo il tasto del server.\nLa tua scelta resta per questa risorsa su ogni server.",
        ["\nAlso on this key: "] = "\nAnche su questo tasto: ",
        ["This server has no keys of its own"] = "Questo server non ha tasti propri",
        ["Mouse sensitivity"] = "Sensibilità del mouse",
        ["How fast the camera turns with the mouse."] = "Quanto velocemente la telecamera gira con il mouse.",
        ["A key of the game, the same as in VIMP's launcher.\n\nEnter: press the new key. Delete: no key."] = "Un tasto del gioco, lo stesso del launcher VIMP.\n\nInvio: premi il nuovo tasto. Canc: nessun tasto.",
        ["Reset all keys"] = "Ripristina tutti i tasti",
        ["Reset all keys: press again"] = "Ripristina tutti i tasti: premi di nuovo",
        ["Every key of the game back to the Classic PC layout."] = "Tutti i tasti del gioco tornano alla disposizione PC classica.",
        ["None (native game)"] = "Nessuno (gioco nativo)",
        ["VI-Engine (recommended)"] = "VI-Engine (consigliato)",
        ["DLSS MFG (NVIDIA, up to 6x)"] = "DLSS MFG (NVIDIA, fino a 6x)",
        ["VI-Engine (any card, up to 6x)"] = "VI-Engine (qualsiasi scheda, fino a 6x)",
        ["Move forward"] = "Avanti",
        ["Move back"] = "Indietro",
        ["Move left"] = "A sinistra",
        ["Move right"] = "A destra",
        ["Run"] = "Corri",
        ["Walk"] = "Cammina",
        ["Jump / Handbrake"] = "Salta / Freno a mano",
        ["Crouch / Back"] = "Abbassati / Indietro",
        ["Melee"] = "Corpo a corpo",
        ["Enter vehicle / Interact"] = "Entra nel veicolo / Interagisci",
        ["Aim (key)"] = "Mira (tasto)",
        ["Shoot (key)"] = "Spara (tasto)",
        ["Weapon wheel"] = "Ruota delle armi",
        ["Cover"] = "Copertura",
        ["Look behind"] = "Guarda dietro",
        ["Focus"] = "Concentrazione",
        ["Change view"] = "Cambia visuale",
        ["Phone (D-pad up)"] = "Telefono (croce su)",
        ["Horn"] = "Clacson",
        ["Headlights"] = "Fari",
        ["Radio"] = "Radio",
        ["Map"] = "Mappa",
        ["Nothing to change here"] = "Niente da cambiare qui",
        ["\n\nSet in VIMP's launcher."] = "\n\nSi imposta nel launcher VIMP.",
        ["\n\nFrom the next start of the game."] = "\n\nDal prossimo avvio del gioco.",
        ["PRESS A KEY"] = "PREMI UN TASTO",
        ["This server shows no map."] = "Questo server non mostra una mappa.",
        ["Welcome!"] = "Benvenuto!",
        ["%d player  |  %s scripts"] = "%d giocatore  |  %s script",
        ["%d players  |  %s scripts"] = "%d giocatori  |  %s script",
        ["DISCORD CONNECTED"] = "DISCORD CONNESSO",
        ["DISCORD NOT CONNECTED"] = "DISCORD NON CONNESSO",
        ["Back"] = "Indietro",
        ["Select"] = "Seleziona",
        ["Open the chat"] = "Apri la chat",
        ["Free roam menu"] = "Menu free roam",
        ["Holster weapon"] = "Riponi l'arma",
        ["Next Freeroam weapon"] = "Arma successiva",
        ["Previous Freeroam weapon"] = "Arma precedente",
        ["Vehicle menu"] = "Menu veicolo",
        ["Open the map"] = "Apri la mappa",
        ["Staff menu"] = "Menu staff",
        ["Staff console"] = "Console staff",
    },
    es = {
        ["SESSION"] = "SESIÓN",
        ["FRIENDS"] = "AMIGOS",
        ["DISPLAY"] = "PANTALLA",
        ["GAMEPLAY"] = "JUEGO",
        ["GRAPHICS"] = "GRÁFICOS",
        ["ADVANCED"] = "AVANZADO",
        ["EXPERT"] = "EXPERTO",
        ["KEYBOARD"] = "TECLADO",
        ["SERVER CONTROLS"] = "TECLAS DEL SERVIDOR",
        ["PAUSE"] = "PAUSA",
        ["ABOUT"] = "DETALLES",
        ["SERVER"] = "SERVIDOR",
        ["%d%s PLAYERS"] = "%d%s JUGADORES",
        ["Resume"] = "Reanudar",
        ["Friends"] = "Amigos",
        ["Disconnect"] = "Desconectar",
        ["Disconnect: press again"] = "Desconectar: pulsa otra vez",
        ["Return to desktop"] = "Volver al escritorio",
        ["Return to desktop: press again"] = "Volver al escritorio: pulsa otra vez",
        ["Join %s: press again"] = "Unirse a %s: pulsa otra vez",
        ["Plays on a VIMP server. Select twice to leave this one and join."] = "Juega en un servidor VIMP. Selecciona dos veces para salir de este y unirte.",
        ["Online on Discord."] = "En línea en Discord.",
        ["Offline."] = "Desconectado.",
        ["No friend yet"] = "Aún no hay amigos",
        ["Discord is not linked"] = "Discord no está vinculado",
        ["Your Discord friends show here, and those you add in VIMP's launcher (Friends)."] = "Aquí aparecen tus amigos de Discord y los que añadas en el launcher de VIMP (Amigos).",
        ["Link Discord in VIMP's launcher (Friends): your friends then show here."] = "Vincula Discord en el launcher de VIMP (Amigos): tus amigos aparecerán aquí.",
        ["%s  /%s\n\nServer's key: %s.%s\n\nEnter: press the new key. Delete: no key. Backspace: the server's key again.\nYour choice is kept for this resource on every server."] = "%s  /%s\n\nTecla del servidor: %s.%s\n\nIntro: pulsa la nueva tecla. Supr: sin tecla. Retroceso: de nuevo la tecla del servidor.\nTu elección se guarda para este recurso en todos los servidores.",
        ["\nAlso on this key: "] = "\nTambién en esta tecla: ",
        ["This server has no keys of its own"] = "Este servidor no tiene teclas propias",
        ["Mouse sensitivity"] = "Sensibilidad del ratón",
        ["How fast the camera turns with the mouse."] = "La rapidez con la que gira la cámara con el ratón.",
        ["A key of the game, the same as in VIMP's launcher.\n\nEnter: press the new key. Delete: no key."] = "Una tecla del juego, la misma que en el launcher de VIMP.\n\nIntro: pulsa la nueva tecla. Supr: sin tecla.",
        ["Reset all keys"] = "Restablecer todas las teclas",
        ["Reset all keys: press again"] = "Restablecer todas las teclas: pulsa otra vez",
        ["Every key of the game back to the Classic PC layout."] = "Todas las teclas del juego vuelven a la distribución clásica de PC.",
        ["None (native game)"] = "Ninguno (juego nativo)",
        ["VI-Engine (recommended)"] = "VI-Engine (recomendado)",
        ["DLSS MFG (NVIDIA, up to 6x)"] = "DLSS MFG (NVIDIA, hasta 6x)",
        ["VI-Engine (any card, up to 6x)"] = "VI-Engine (cualquier tarjeta, hasta 6x)",
        ["Move forward"] = "Avanzar",
        ["Move back"] = "Retroceder",
        ["Move left"] = "Ir a la izquierda",
        ["Move right"] = "Ir a la derecha",
        ["Run"] = "Correr",
        ["Walk"] = "Caminar",
        ["Jump / Handbrake"] = "Saltar / Freno de mano",
        ["Crouch / Back"] = "Agacharse / Atrás",
        ["Melee"] = "Cuerpo a cuerpo",
        ["Enter vehicle / Interact"] = "Entrar al vehículo / Interactuar",
        ["Aim (key)"] = "Apuntar (tecla)",
        ["Shoot (key)"] = "Disparar (tecla)",
        ["Weapon wheel"] = "Rueda de armas",
        ["Cover"] = "Cobertura",
        ["Look behind"] = "Mirar atrás",
        ["Focus"] = "Concentración",
        ["Change view"] = "Cambiar vista",
        ["Phone (D-pad up)"] = "Teléfono (cruceta arriba)",
        ["Horn"] = "Claxon",
        ["Headlights"] = "Faros",
        ["Radio"] = "Radio",
        ["Map"] = "Mapa",
        ["Nothing to change here"] = "Nada que cambiar aquí",
        ["\n\nSet in VIMP's launcher."] = "\n\nSe ajusta en el launcher de VIMP.",
        ["\n\nFrom the next start of the game."] = "\n\nDesde el próximo inicio del juego.",
        ["PRESS A KEY"] = "PULSA UNA TECLA",
        ["This server shows no map."] = "Este servidor no muestra mapa.",
        ["Welcome!"] = "¡Bienvenido!",
        ["%d player  |  %s scripts"] = "%d jugador  |  %s scripts",
        ["%d players  |  %s scripts"] = "%d jugadores  |  %s scripts",
        ["DISCORD CONNECTED"] = "DISCORD CONECTADO",
        ["DISCORD NOT CONNECTED"] = "DISCORD NO CONECTADO",
        ["Back"] = "Volver",
        ["Select"] = "Elegir",
        ["Open the chat"] = "Abrir el chat",
        ["Free roam menu"] = "Menú de juego libre",
        ["Holster weapon"] = "Guardar el arma",
        ["Next Freeroam weapon"] = "Arma siguiente",
        ["Previous Freeroam weapon"] = "Arma anterior",
        ["Vehicle menu"] = "Menú de vehículo",
        ["Open the map"] = "Abrir el mapa",
        ["Staff menu"] = "Menú de staff",
        ["Staff console"] = "Consola de staff",
    },
    de = {
        ["SESSION"] = "SITZUNG",
        ["FRIENDS"] = "FREUNDE",
        ["DISPLAY"] = "ANZEIGE",
        ["GAMEPLAY"] = "SPIEL",
        ["GRAPHICS"] = "GRAFIK",
        ["ADVANCED"] = "ERWEITERT",
        ["EXPERT"] = "EXPERTE",
        ["KEYBOARD"] = "TASTATUR",
        ["SERVER CONTROLS"] = "SERVER-TASTEN",
        ["PAUSE"] = "PAUSE",
        ["ABOUT"] = "DETAILS",
        ["SERVER"] = "SERVER",
        ["%d%s PLAYERS"] = "%d%s SPIELER",
        ["Resume"] = "Fortsetzen",
        ["Friends"] = "Freunde",
        ["Disconnect"] = "Trennen",
        ["Disconnect: press again"] = "Trennen: erneut drücken",
        ["Return to desktop"] = "Zum Desktop",
        ["Return to desktop: press again"] = "Zum Desktop: erneut drücken",
        ["Join %s: press again"] = "%s beitreten: erneut drücken",
        ["Plays on a VIMP server. Select twice to leave this one and join."] = "Spielt auf einem VIMP-Server. Zweimal wählen, um diesen zu verlassen und beizutreten.",
        ["Online on Discord."] = "Online auf Discord.",
        ["Offline."] = "Offline.",
        ["No friend yet"] = "Noch keine Freunde",
        ["Discord is not linked"] = "Discord ist nicht verbunden",
        ["Your Discord friends show here, and those you add in VIMP's launcher (Friends)."] = "Hier erscheinen deine Discord-Freunde und die im VIMP-Launcher hinzugefügten (Freunde).",
        ["Link Discord in VIMP's launcher (Friends): your friends then show here."] = "Verbinde Discord im VIMP-Launcher (Freunde): dann erscheinen deine Freunde hier.",
        ["%s  /%s\n\nServer's key: %s.%s\n\nEnter: press the new key. Delete: no key. Backspace: the server's key again.\nYour choice is kept for this resource on every server."] = "%s  /%s\n\nTaste des Servers: %s.%s\n\nEnter: neue Taste drücken. Entf: keine Taste. Rücktaste: wieder die Taste des Servers.\nDeine Wahl gilt für diese Ressource auf jedem Server.",
        ["\nAlso on this key: "] = "\nAuch auf dieser Taste: ",
        ["This server has no keys of its own"] = "Dieser Server hat keine eigenen Tasten",
        ["Mouse sensitivity"] = "Mausempfindlichkeit",
        ["How fast the camera turns with the mouse."] = "Wie schnell sich die Kamera mit der Maus dreht.",
        ["A key of the game, the same as in VIMP's launcher.\n\nEnter: press the new key. Delete: no key."] = "Eine Taste des Spiels, dieselbe wie im VIMP-Launcher.\n\nEnter: neue Taste drücken. Entf: keine Taste.",
        ["Reset all keys"] = "Alle Tasten zurücksetzen",
        ["Reset all keys: press again"] = "Alle Tasten zurücksetzen: erneut drücken",
        ["Every key of the game back to the Classic PC layout."] = "Alle Tasten des Spiels zurück auf das klassische PC-Layout.",
        ["None (native game)"] = "Keiner (natives Spiel)",
        ["VI-Engine (recommended)"] = "VI-Engine (empfohlen)",
        ["DLSS MFG (NVIDIA, up to 6x)"] = "DLSS MFG (NVIDIA, bis zu 6x)",
        ["VI-Engine (any card, up to 6x)"] = "VI-Engine (jede Karte, bis zu 6x)",
        ["Move forward"] = "Vorwärts",
        ["Move back"] = "Rückwärts",
        ["Move left"] = "Nach links",
        ["Move right"] = "Nach rechts",
        ["Run"] = "Rennen",
        ["Walk"] = "Gehen",
        ["Jump / Handbrake"] = "Springen / Handbremse",
        ["Crouch / Back"] = "Ducken / Zurück",
        ["Melee"] = "Nahkampf",
        ["Enter vehicle / Interact"] = "Fahrzeug betreten / Interagieren",
        ["Aim (key)"] = "Zielen (Taste)",
        ["Shoot (key)"] = "Schießen (Taste)",
        ["Weapon wheel"] = "Waffenrad",
        ["Cover"] = "Deckung",
        ["Look behind"] = "Nach hinten schauen",
        ["Focus"] = "Fokus",
        ["Change view"] = "Ansicht wechseln",
        ["Phone (D-pad up)"] = "Telefon (Steuerkreuz oben)",
        ["Horn"] = "Hupe",
        ["Headlights"] = "Scheinwerfer",
        ["Radio"] = "Radio",
        ["Map"] = "Karte",
        ["Nothing to change here"] = "Hier gibt es nichts zu ändern",
        ["\n\nSet in VIMP's launcher."] = "\n\nWird im VIMP-Launcher eingestellt.",
        ["\n\nFrom the next start of the game."] = "\n\nAb dem nächsten Spielstart.",
        ["PRESS A KEY"] = "TASTE DRÜCKEN",
        ["This server shows no map."] = "Dieser Server zeigt keine Karte.",
        ["Welcome!"] = "Willkommen!",
        ["%d player  |  %s scripts"] = "%d Spieler  |  %s Skripte",
        ["%d players  |  %s scripts"] = "%d Spieler  |  %s Skripte",
        ["DISCORD CONNECTED"] = "DISCORD VERBUNDEN",
        ["DISCORD NOT CONNECTED"] = "DISCORD NICHT VERBUNDEN",
        ["Back"] = "Zurück",
        ["Select"] = "Wählen",
        ["Open the chat"] = "Chat öffnen",
        ["Free roam menu"] = "Freeroam-Menü",
        ["Holster weapon"] = "Waffe wegstecken",
        ["Next Freeroam weapon"] = "Nächste Waffe",
        ["Previous Freeroam weapon"] = "Vorherige Waffe",
        ["Vehicle menu"] = "Fahrzeugmenü",
        ["Open the map"] = "Karte öffnen",
        ["Staff menu"] = "Staff-Menü",
        ["Staff console"] = "Staff-Konsole",
    },
}
local function L(text) local words = SAID[LANG] return type(text) == 'string' and words and words[text] or text end

local TABS = { 'SESSION', 'FRIENDS', 'DISPLAY', 'GAMEPLAY', 'GRAPHICS', 'ADVANCED', 'EXPERT', 'KEYBOARD', 'SERVER CONTROLS' }
local open, enabled, tab = false, true, 1
-- One place per tab (the ninth tab had none: its page stopped drawing, the one before stayed on screen).
local row, top, column = {}, {}, 1
for i = 1, #TABS do row[i], top[i] = 1, 1 end
local server = { name = 'Server', players = 1, most = 0, about = '', asked = false }
local buttons = {}                 -- the server's own: { label, command }
local waiting, sure                -- the row that waits for a key; the row to confirm
local mapThere, mapShown = false, false
local began = GetGameTimer()
local friends, linked, version = {}, false, ''
local said

local function shorten(text, width, size, font)
    if UI.width(text, size, font) <= width then return text end
    local n = utf8.len(text) or #text
    while n > 1 and UI.width(text:sub(1, (utf8.offset(text, n) or #text + 1) - 1) .. '…', size, font) > width do n = n - 1 end
    return text:sub(1, (utf8.offset(text, n) or #text + 1) - 1) .. '…'
end
-- The launcher's own words for some values, so both read the same.
local WORDS = {
    ['upscaler=off'] = 'None (native game)', ['upscaler=vi-engine'] = 'VI-Engine (recommended)',
    ['upscaler=dlss'] = 'DLSS', ['upscaler=fsr'] = 'FSR',
    ['frame_generator=dlss'] = 'DLSS MFG (NVIDIA, up to 6x)', ['frame_generator=mvfg'] = 'VI-Engine (any card, up to 6x)',
    ['frame_generator=fsr'] = 'FSR',
}
local function title(text) return (text:gsub('^%l', string.upper)) end
local function fields(text)
    local out = {}
    for f in (text .. '\t'):gmatch('([^\t]*)\t') do out[#out + 1] = f end
    return out
end

-- friends: the launcher keeps them (Discord's and the ones added by hand) in a file this PC alone reads.
local function readFriends()
    local list, now = {}, false
    for line in (MenuAsk('friends') or ''):gmatch('[^\r\n]+') do
        local f = fields(line)
        if f[1] == 'discord' then now, version = f[2] == '1', f[3] or ''
        elseif f[1] == 'friend' then
            list[#list + 1] = { online = f[2] == '1', name = f[3] or '?', status = f[4] or '', address = f[5] or '' }
        end
    end
    table.sort(list, function(a, b)
        local x, y = (a.address ~= '' and 2 or a.online and 1 or 0), (b.address ~= '' and 2 or b.online and 1 or 0)
        if x ~= y then return x > y end
        return a.name:lower() < b.name:lower()
    end)
    friends, linked = list, now
end
local function online()
    local n = 0
    for _, f in ipairs(friends) do if f.online or f.address ~= '' then n = n + 1 end end
    return n
end

-- the keys' names as a player reads them
local KEY_NAMES = { RETURN = 'ENTER', ESCAPE = 'ESC', BACK = 'BACKSPACE', PAGEUP = 'PAGE UP', PAGEDOWN = 'PAGE DOWN', MULTIPLY = 'NUM *',
    ADD = 'NUM +', SUBTRACT = 'NUM -', DECIMAL = 'NUM .', DIVIDE = 'NUM /', COMMA = ',', PERIOD = '.', SEMICOLON = ';', SLASH = '/',
    MINUS = '-', PLUS = '=', LBRACKET = '[', RBRACKET = ']', BACKSLASH = '\\', QUOTE = "'", GRAVE = '`', CAPSLOCK = 'CAPS LOCK',
    MOUSE3 = 'MIDDLE CLICK', MOUSE4 = 'MOUSE 4', MOUSE5 = 'MOUSE 5' }
local function keyName(key) return key == '' and 'NONE' or KEY_NAMES[key] or (key:gsub('^NUMPAD(%d)$', 'NUM %1')) end

local CONTROLS = {
    { 'move_up', 'Move forward' }, { 'move_down', 'Move back' }, { 'move_left', 'Move left' }, { 'move_right', 'Move right' },
    { 'crouch', 'Run' }, { 'walk', 'Walk' }, { 'sprint', 'Jump / Handbrake' }, { 'reload', 'Crouch / Back' }, { 'jump', 'Melee' },
    { 'enter_vehicle', 'Enter vehicle / Interact' }, { 'aim_key', 'Aim (key)' }, { 'shoot_key', 'Shoot (key)' },
    { 'weapon_wheel', 'Weapon wheel' }, { 'cover', 'Cover' }, { 'look_behind', 'Look behind' }, { 'focus', 'Focus' },
    { 'view', 'Change view' }, { 'dpad_up', 'Phone (D-pad up)' }, { 'horn', 'Horn' }, { 'headlights', 'Headlights' },
    { 'radio_wheel', 'Radio' }, { 'map', 'Map' },
}

local close, render
local function resume() close() end
local function confirm(id, run)
    return function()
        if sure == id then sure = nil return run() end
        sure = id
    end
end

-- The rows of a tab: label, value, keys (shown as a key), n / of, turn (left / right), run (Enter), about, clear, off.
local cached = {}
local function rows()
    local t = TABS[tab]
    if cached[t] then return cached[t] end
    local out = {}
    local function add(r) r.label, r.sure, r.about = L(r.label), L(r.sure), L(r.about) out[#out + 1] = r end
    if t == 'SESSION' then
        add { label = 'Resume', run = resume }
        add { label = 'Friends', run = function() tab = 2 readFriends() end }
        for i, b in ipairs(buttons) do
            add { label = b.label, run = function() close() ExecuteCommand(b.command) end }
        end
        add { label = 'Disconnect', sure = 'Disconnect: press again', run = confirm('Disconnect', function() MenuAsk('leave', 'browser') end) }
        add { label = 'Return to desktop', sure = 'Return to desktop: press again', run = confirm('Return to desktop', function() MenuAsk('leave', 'desktop') end) }
    elseif t == 'FRIENDS' then
        for _, f in ipairs(friends) do
            local there = f.address ~= '' and f.address ~= 'local'
            add { label = f.name, value = f.status, dot = f.address ~= '' and UI.CYAN or f.online and { 80, 224, 140 } or { 110, 112, 130 },
                sure = there and L('Join %s: press again'):format(f.name) or nil,
                about = there and 'Plays on a VIMP server. Select twice to leave this one and join.' or f.online and 'Online on Discord.' or 'Offline.',
                run = there and confirm(f.name, function() MenuAsk('leave', 'join', f.address) end) or nil }
        end
        if #out == 0 then add { label = linked and 'No friend yet' or 'Discord is not linked', off = true,
            about = linked and 'Your Discord friends show here, and those you add in VIMP\'s launcher (Friends).' or 'Link Discord in VIMP\'s launcher (Friends): your friends then show here.' } end
    elseif t == 'SERVER CONTROLS' then
        -- the keys of the server's resources (user 2026-12-18: this tab is "server controls", the game's keys "keyboard") (RegisterKeyMapping), by resource
        local all = {}
        for line in (MenuAsk('mappings') or ''):gmatch('[^\n]+') do all[#all + 1] = fields(line) end
        table.sort(all, function(a, b) if a[1] ~= b[1] then return a[1] < b[1] end return a[3] < b[3] end)
        for _, m in ipairs(all) do
            local same = {}
            for _, o in ipairs(all) do if o ~= m and o[4] == m[4] and m[4] ~= '' then same[#same + 1] = o[3] end end
            add { label = m[3] ~= '' and m[3] or m[2], note = m[1], keys = m[4], id = m[1] .. ':' .. m[2],
                about = L('%s  /%s\n\nServer\'s key: %s.%s\n\nEnter: press the new key. Delete: no key. Backspace: the server\'s key again.\nYour choice is kept for this resource on every server.')
                    :format(m[1], m[2]:gsub('^%+', ''), keyName(m[5]), #same > 0 and L('\nAlso on this key: ') .. table.concat(same, ', ') .. '.' or ''),
                take = function(key) MenuAsk('remap', m[1], m[2], key) end,
                clear = function() MenuAsk('remap', m[1], m[2], '') end,
                reset = function() MenuAsk('remap', m[1], m[2], 'default') end }
        end
        if #out == 0 then add { label = 'This server has no keys of its own', off = true } end
    elseif t == 'KEYBOARD' then
        local names, keys = {}, {}
        for i, c in ipairs(CONTROLS) do names[i] = c[1] end
        for line in (MenuAsk('controls', table.concat(names, ',')) or ''):gmatch('[^\n]+') do local f = fields(line) keys[f[1]] = f[2] end
        add { label = 'Mouse sensitivity', value = MenuAsk('sensitivity', '0') or '', turn = function(d) MenuAsk('sensitivity', d > 0 and '0.05' or '-0.05') end,
            about = 'How fast the camera turns with the mouse.' }
        for _, c in ipairs(CONTROLS) do
            if keys[c[1]] then
                add { label = c[2], keys = keys[c[1]], id = c[1], about = 'A key of the game, the same as in VIMP\'s launcher.\n\nEnter: press the new key. Delete: no key.',
                    take = function(key) MenuAsk('control', c[1], key) end, clear = function() MenuAsk('control', c[1], '') end }
            end
        end
        add { label = 'Reset all keys', sure = 'Reset all keys: press again', run = confirm('Reset all keys', function() MenuAsk('resetcontrols') end),
            about = 'Every key of the game back to the Classic PC layout.' }
    else
        for line in (MenuAsk('settings') or ''):gmatch('[^\n]+') do
            local f = fields(line)
            if f[2] == t:lower() then
                local value = f[5]:gsub('^default %((.*)%)$', '%1'):gsub('^title %((.*)%)$', '%1'):gsub('^title$', 'Auto')
                -- The engine's own words in the language chosen (f[10]); the launcher's wording for a few values.
                value = L(WORDS[f[1] .. '=' .. value:lower()]) or (f[10] ~= '' and f[10]) or value
                add { label = f[3], value = title(value), n = tonumber(f[6]), of = tonumber(f[7]), off = f[8] == '1',
                    turn = f[8] ~= '1' and function(d) MenuAsk('choose', f[1], d > 0 and '1' or '0') end or nil,
                    about = f[4] .. (f[8] == '1' and L('\n\nSet in VIMP\'s launcher.') or f[9] == '1' and L('\n\nFrom the next start of the game.') or '') }
            end
        end
        if #out == 0 then add { label = 'Nothing to change here', off = true } end
    end
    cached[t] = out
    return out
end

-- drawing ---------------------------------------------------------------------------------------
local function panel(id, x, y, w, h)
    UI.rect(id .. 'g', x - 9, y - 9, w + 18, h + 18, { c = UI.CYAN, c2 = UI.PINK, a = 105, r = 20, soft = 12, layer = 0 })
    UI.rect(id, x, y, w, h, { c = { 23, 24, 42 }, c2 = { 18, 19, 34 }, down = true, a = 240, r = 12, layer = 1 })
    UI.rect(id .. 'l', x, y, w, h, { c = UI.CYAN, c2 = UI.PINK, r = 12, line = 2.2, layer = 2 })
end
local function heading(id, text, x, y, size) UI.text(id, text, x, y, 500, 26, { size = size or 22, font = 'title', c = UI.WHITE }) end
local function chip(id, text, x, y, right)
    local w = UI.width(text, 12) + 16
    if right then x = x - w end
    UI.rect(id, x, y, w, 22, { c = { 12, 13, 26 }, a = 215, r = 4, layer = 3 })
    UI.text(id .. 't', text, x, y, w, 22, { size = 12, align = 'center', layer = 4 })
    return w
end
local function capKey(id, text, x, y, click)
    local w = math.max(25, UI.width(text, 12, 'title') + 12)
    UI.rect(id, x, y, w, 18, { c = { 168, 172, 190 }, r = 4, layer = 3, click = click })
    UI.text(id .. 't', text, x, y, w, 18, { size = 12, font = 'title', align = 'center', c = UI.DARK, layer = 4, click = click })
    return w
end

local LIST_Y, LIST_H = 214, 43.3
local function drawList(x, w, most, height)
    local list = rows()
    row[tab] = math.max(1, math.min(row[tab], #list))
    top[tab] = math.max(1, math.min(top[tab], math.max(1, #list - most + 1)))
    if row[tab] < top[tab] then top[tab] = row[tab] elseif row[tab] >= top[tab] + most then top[tab] = row[tab] - most + 1 end
    for n = 0, math.min(most, #list) - 1 do
        local i = top[tab] + n
        local r, id, y = list[i], 'row' .. i, LIST_Y + n * height
        local bh = height - 7
        local focus = i == row[tab]
        if focus then
            UI.rect(id .. 'g', x - 5, y - 5, w + 10, bh + 10, { c = UI.PINK, a = 120, r = 10, soft = 6, layer = 3, click = id })
            UI.rect(id, x, y, w, bh, { c = UI.WHITE, c2 = { 255, 180, 226 }, r = 5, layer = 4, click = id })
        else
            UI.rect(id, x, y, w, bh, { c = { 44, 46, 68 }, c2 = { 38, 39, 58 }, a = 235, r = 5, layer = 4, click = id })
            UI.rect(id .. 'o', x, y, w, bh, { c = { 128, 132, 168 }, a = 95, r = 5, line = 1, layer = 5, click = id })
        end
        local c = focus and { 24, 22, 40 } or r.off and UI.DIM or UI.TEXT
        local dim = focus and { 104, 72, 110 } or UI.DIM
        local at = x + 12
        if r.dot then UI.rect(id .. 'd', at, y + bh / 2 - 4, 8, 8, { c = r.dot, r = 4, layer = 6, click = id }) at = at + 16 end
        local label = sure and r.sure and focus and r.sure or r.label
        UI.text(id .. 'l', shorten(label, (r.value or r.keys) and w * 0.5 or w - 24, 14), at, y, w - 24, bh, { size = 14, c = c, layer = 6, click = id })
        local right = x + w - 12
        if r.keys then
            local text = waiting == r.id and L('PRESS A KEY') or keyName(r.keys)
            local kw = math.min(230, UI.width(text, 12.5, 'title') + 18)
            local colour = waiting == r.id and UI.PINK or UI.CYAN
            UI.rect(id .. 'k', right - kw, y + bh / 2 - 10, kw, 20, { c = r.keys == '' and waiting ~= r.id and { 90, 94, 120 } or colour, r = 4, layer = 6, click = id })
            UI.text(id .. 'kt', text, right - kw, y + bh / 2 - 10, kw, 20, { size = 12.5, font = 'title', align = 'center', c = UI.DARK, layer = 7, click = id })
            if r.note then UI.text(id .. 'n', r.note, right - kw - 190, y, 180, bh, { size = 12, align = 'right', c = dim, layer = 6, click = id }) end
        elseif r.value then
            if r.turn then
                UI.text(id .. 'r', '›', right - 12, y - 1.5, 14, bh, { size = 22, align = 'center', c = focus and { 190, 30, 130 } or UI.CYAN, layer = 7, click = 'right' .. i })
                UI.text(id .. 'a', '‹', right - 32, y - 1.5, 14, bh, { size = 22, align = 'center', c = focus and { 190, 30, 130 } or UI.CYAN, layer = 7, click = 'left' .. i })
                right = right - 40
                if r.n and r.of then
                    UI.text(id .. 'n', ('%d / %d'):format(r.n, r.of), right - 56, y, 56, bh, { size = 12, align = 'right', c = dim, layer = 6, click = id })
                    right = right - 66
                end
            end
            UI.text(id .. 'v', shorten(r.value, w * 0.5, 13.5), x + w * 0.35, y, right - x - w * 0.35, bh, { size = 13.5, align = 'right', c = r.dot and dim or c, layer = 6, click = id })
        end
    end
    if #list > most then
        local track = most * height - 7
        local h = math.max(18, track * most / #list)
        UI.rect('sbt', x + w + 6, LIST_Y, 3, track, { c = UI.WHITE, a = 28, r = 1.5, layer = 4 })
        UI.rect('sb', x + w + 6, LIST_Y + (track - h) * (top[tab] - 1) / (#list - most), 3, h, { c = UI.CYAN, c2 = UI.PINK, down = true, r = 1.5, layer = 5 })
    end
    UI.line('listline', x, 613, w)
    UI.text('count', ('%d / %d'):format(row[tab], #list), x, 620, w, 24, { size = 13, align = 'right', c = UI.DIM })
    return list
end

-- Text on as many lines as it takes in a width.
local function paragraph(id, text, x, y, w, size, colour, most)
    local n = 0
    for part in (text .. '\n'):gmatch('([^\n]*)\n') do
        local line = ''
        for word in part:gmatch('%S+') do
            local with = line == '' and word or line .. ' ' .. word
            if line ~= '' and UI.width(with, size) > w then
                n = n + 1
                if n > most then return n end
                UI.text(id .. n, line, x, y + (n - 1) * size * 1.45, w + 4, size * 1.45, { size = size, c = colour })
                line = word
            else line = with end
        end
        n = n + 1
        if n > most then return n end
        if line ~= '' then UI.text(id .. n, line, x, y + (n - 1) * size * 1.45, w + 4, size * 1.45, { size = size, c = colour }) end
    end
    return n
end

local MAP = { 411, 279, 563, 358 }
local function showMap(on)
    if on == mapShown then return end
    mapShown = on
    if on then
        TriggerEvent('VIMP:pauseMap', (UI.ox + MAP[1]) / UI.wide(), (UI.oy + MAP[2]) / UI.T, MAP[3] / UI.wide(), MAP[4] / UI.T)
    else TriggerEvent('VIMP:pauseMap') end
end

local function drawSession()
    heading('h1', 'SESSION', 65, 168) heading('h2', 'MAP', 392, 168)
    panel('p1', 65, 201, 311, 455) panel('p2', 392, 201, 601, 455) panel('p3', 1009, 201, 235, 127) panel('p4', 1009, 342, 235, 314)
    drawList(84, 273, 9, LIST_H)
    heading('mh', shorten('MAP - ' .. server.name:upper(), 420, 21, 'title'), 411, 216, 21)
    local p = GetEntityCoords(PlayerPedId())
    if p then
        local w = chip('mx', ('X %.1f'):format(p.x), 411, 248)
        chip('my', ('Y %.1f'):format(p.y), 411 + w + 6, 248)
    end
    local minutes = (GetGameTimer() - began) // 60000
    chip('mt', ('Time played: %dh %02dm'):format(minutes // 60, minutes % 60), 974, 217, true)
    chip('mp', ('Players online: %d%s'):format(server.players, server.most > 0 and ' / ' .. server.most or ''), 974, 248, true)
    UI.rect('map', MAP[1], MAP[2], MAP[3], MAP[4], { c = { 12, 14, 28 }, a = 255, r = 5, layer = 3, click = 'map' })
    if not mapThere then
        UI.text('mapn', L('This server shows no map.'), MAP[1], MAP[2], MAP[3], MAP[4], { size = 14, align = 'center', c = UI.DIM })
    end
    heading('s1', 'CURRENT SERVER', 1027, 216, 21)
    UI.text('s2', shorten(server.name, 200, 14), 1027, 249, 206, 20, { size = 14 })
    UI.text('s3', shorten(server.about ~= '' and server.about or L('Welcome!'), 200, 13), 1027, 274, 206, 19, { size = 13, c = { 158, 162, 186 } })
    UI.text('s4', L(server.players == 1 and '%d player  |  %s scripts' or '%d players  |  %s scripts'):format(server.players, MenuAsk('scripts') or '0'), 1027, 293, 206, 19, { size = 13, c = { 158, 162, 186 } })
    heading('f1', ('FRIENDS ONLINE (%d)'):format(online()), 1027, 357, 21)
    local n = 0
    for _, f in ipairs(friends) do
        if (f.online or f.address ~= '') and n < 6 then
            n = n + 1
            local y = 388 + (n - 1) * 43
            UI.rect('fd' .. n, 1027, y + 7, 8, 8, { c = f.address ~= '' and UI.CYAN or { 80, 224, 140 }, r = 4, layer = 4 })
            UI.text('fn' .. n, shorten(f.name, 180, 13.5), 1041, y, 192, 21, { size = 13.5 })
            UI.text('fs' .. n, shorten(f.status, 185, 11.5), 1041, y + 19, 192, 17, { size = 11.5, c = { 148, 152, 176 } })
        end
    end
    if n == 0 then
        paragraph('fe', linked and 'None of your friends is online.' or 'Link Discord or add friends in VIMP\'s launcher (Friends).', 1027, 388, 200, 13, { 158, 162, 186 }, 5)
    end
end

local function drawTab()
    local list
    heading('h1', L(TABS[tab]), 65, 168) heading('h2', L('ABOUT'), 1009, 168)
    panel('p1', 65, 201, 928, 455) panel('p3', 1009, 201, 235, 455)
    list = drawList(84, 884, 9, LIST_H)
    local r = list[row[tab]]
    if r then
        local lines = paragraph('a', r.label, 1027, 216, 198, 15, UI.WHITE, 3)
        if r.about then paragraph('b', r.about, 1027, 226 + lines * 21.8, 200, 12.5, { 172, 176, 200 }, 21) end
    end
end

render = function()
    if open then
        local w, h = GetActiveScreenResolution()
        UI.T = math.max(736, 1310 * (h or 9) / (w or 16))
        UI.layer = 50
        UI.begin()
        UI.ox, UI.oy = (UI.wide() - 1310) / 2, (UI.T - 736) / 2
        UI.used.bg = true
        if not UI.made.bg then
            UI.made.bg = SetOverlayPicture('bg', PICTURES.bg, 0, 0, { width = 1, height = 1, layer = 48 }) and true or nil
        end
        heading('pause', L('PAUSE'), 65, 34, 32)
        UI.picture('logo', PICTURES.vi, 604, 27, 86)
        -- the server, at the right
        local parts = { L('SERVER'), server.name:upper(), L('%d%s PLAYERS'):format(server.players, server.most > 0 and ' / ' .. server.most or '') }
        if version ~= '' then parts[4] = 'VIMP ' .. version end
        parts[2] = shorten(parts[2], 260, 13, 'title')
        local total = 34
        for i, p in ipairs(parts) do total = total + UI.width(p, 13, 'title') + (i > 1 and 19 or 0) end
        local x = 1245 - total
        UI.rect('srv', x, 35, total, 30, { c = { 24, 25, 44 }, a = 225, r = 5, layer = 1 })
        UI.rect('srvo', x, 35, total, 30, { c = { 136, 140, 176 }, a = 130, r = 5, line = 1, layer = 2 })
        UI.rect('srvd', x + 10, 46.5, 7, 7, { c = { 80, 224, 140 }, r = 3.5, layer = 3 })
        x = x + 22
        for i, p in ipairs(parts) do
            if i > 1 then UI.rect('srvl' .. i, x + 9, 43, 1, 14, { c = { 150, 154, 186 }, a = 130, layer = 3 }) x = x + 19 end
            local tw = UI.width(p, 13, 'title')
            UI.text('srvt' .. i, p, x, 35, tw + 4, 30, { size = 13, font = 'title', c = i == 1 and { 80, 224, 140 } or UI.TEXT })
            x = x + tw
        end
        -- the tabs
        local k = UI.keys()
        x = 65 + capKey('prev', k.prev, 65, 127, 'prev') + 9
        for i, name in ipairs(TABS) do
            name = L(name)
            local id, tw = 'tab' .. i, UI.width(name, 16, 'title') + 12
            if i == tab then
                UI.rect(id .. 'g', x - 8, 113, tw + 16, 46, { c = UI.CYAN, c2 = UI.PINK, a = 150, r = 13, soft = 9, layer = 0, click = id })
                UI.rect(id, x, 121, tw, 30, { c = { 70, 200, 232 }, c2 = { 255, 96, 178 }, r = 5, layer = 1, click = id })
            else UI.rect(id, x, 121, tw, 30, { c = { 38, 39, 60 }, a = 225, r = 5, layer = 1, click = id }) end
            UI.rect(id .. 'o', x, 121, tw, 30, { c = i == tab and UI.WHITE or { 130, 134, 170 }, a = i == tab and 200 or 110, r = 5, line = 1, layer = 2, click = id })
            UI.text(id .. 't', name, x, 121, tw, 30, { size = 16, font = 'title', align = 'center', c = UI.WHITE, click = id })
            x = x + tw + 8
        end
        capKey('next', k.next, x + 2, 127, 'next')
        if tab == 1 then drawSession() else drawTab() end
        -- the foot
        UI.text('foot', ('VIMP %s  •  %s'):format(version, linked and L('DISCORD CONNECTED') or L('DISCORD NOT CONNECTED')), 65, 686, 420, 22, { size = 11.5, c = { 176, 180, 204 } })
        if said then UI.text('said', said, 392, 686, 600, 22, { size = 13, align = 'center', c = UI.CYAN }) end
        x = 1245
        for i, b in ipairs({ { L('Back'), k.back[1], 'back', UI.PINK }, { L('Select'), k.ok[1], 'ok', { 96, 168, 240 } } }) do
            local kw = math.max(20, UI.width(b[2], 11, 'title') + 12)
            local bw = UI.width(b[1], 14.5) + kw + 34
            x = x - bw
            UI.rect('fb' .. i, x, 680, bw, 35, { c = { 28, 29, 48 }, a = 230, r = 6, layer = 1, click = b[3] })
            UI.rect('fbo' .. i, x, 680, bw, 35, { c = { 130, 134, 170 }, a = 110, r = 6, line = 1, layer = 2, click = b[3] })
            UI.text('fbt' .. i, b[1], x + 14, 680, bw, 35, { size = 14.5, click = b[3] })
            UI.rect('fbk' .. i, x + bw - kw - 12, 687.5, kw, 20, { c = b[4], r = 10, line = 1.6, layer = 3, click = b[3] })
            UI.text('fbkt' .. i, b[2], x + bw - kw - 12, 687.5, kw, 20, { size = 11, font = b[2]:find('^%w+$') and 'title' or nil, align = 'center', c = b[4], click = b[3] })
            x = x - 10
        end
        showMap(tab == 1)
    else
        showMap(false)
    end
    -- the microphone, where VIMP's own voice is on: grey, then in the theme's colours while this player talks
    if not open and IsWorldReady() and IsVoiceAvailable() then
        local talk = NetworkIsPlayerTalking()
        UI.T, UI.layer = 736, 4
        UI.begin()
        local x, y = UI.wide() - 62, 676
        if talk then UI.rect('micg', x - 12, y - 12, 58, 58, { c = UI.PINK, c2 = UI.CYAN, down = true, a = 190, r = 29, soft = 18, layer = 0 }) end
        UI.rect('micb', x, y, 34, 34, { c = { 20, 21, 40 }, a = talk and 235 or 130, r = 17, layer = 1 })
        UI.rect('mico', x, y, 34, 34, { c = talk and UI.PINK or { 130, 134, 170 }, c2 = talk and UI.CYAN or nil, down = true, a = talk and 255 or 90, r = 17, line = talk and 2 or 1, layer = 2 })
        UI.picture(talk and 'mic1' or 'mic0', talk and PICTURES.mic_on or PICTURES.mic_off, x + 7, y + 7, 20, 3)
    end
    UI.flush()
end

-- opening, closing, keys ------------------------------------------------------------------------
local function refresh() cached = {} end
close = function()
    if not open then return end
    open, waiting, sure, said = false, nil, nil, nil
    SetKeyboardCapture(false)
    render()
end
local function show(name)
    if open or not enabled or not IsWorldReady() or IsTextInputOpen() then return end
    if not SetKeyboardCapture(true) then return end
    open, tab, waiting, sure = true, 1, nil, nil
    for i, t in ipairs(TABS) do if type(name) == 'string' and t == name:upper() then tab = i end end
    row[1] = 1
    refresh()
    readFriends()
    render()
end
RegisterCommand('vimppause', function() show() end)
AddEventHandler('VIMP:openPause', show)
AddEventHandler('VIMP:pauseEnabled', function(on)
    enabled = on and true or false
    if not enabled then close() end
    MenuAsk('pausekeys', enabled and IsWorldReady() and '1' or '0')
end)
AddEventHandler('VIMP:pauseButton', function(label, command)
    if type(label) ~= 'string' or type(command) ~= 'string' then return end
    label = label:sub(1, 40)
    for _, b in ipairs(buttons) do if b.command == command then b.label = label return refresh() end end
    if #buttons < 5 then buttons[#buttons + 1] = { label = label, command = command } refresh() end
end)
AddEventHandler('VIMP:pauseMapHere', function() mapThere = true end)
RegisterNetEvent('VIMP:serverInfo', function(name, players, most, about)
    server.name = type(name) == 'string' and name:sub(1, 80) or server.name
    server.players, server.most = tonumber(players) or server.players, tonumber(most) or 0
    server.about = type(about) == 'string' and about:gsub('%s+', ' '):sub(1, 160) or ''
end)

local function go(to)
    tab, waiting, sure = (to - 1) % #TABS + 1, nil, nil
    refresh()
    if TABS[tab] == 'FRIENDS' then readFriends() end
end
local function choose()
    local r = rows()[row[tab]]
    if not r or r.off then return end
    if r.take then waiting = r.id
    elseif r.run then r.run() refresh()
    elseif r.turn then r.turn(1) refresh() end
end
local function turn(d)
    local r = rows()[row[tab]]
    if r and r.turn then r.turn(d) refresh() end
end

AddEventHandler('onKeyDown', function(key)
    if not open then return end
    local r = rows()[row[tab]]
    if key == 'LOST' then return close() end
    if waiting then
        waiting = nil
        if key ~= 'ESCAPE' and not key:find('^WHEEL') and r and r.take then r.take(key) refresh() end
        return render()
    end
    if tab == 1 and (key == 'WHEELUP' or key == 'WHEELDOWN') then TriggerEvent('VIMP:pauseMapKey', key) return end
    if key == 'WHEELUP' or key == 'WHEELDOWN' then
        local count, delta = #rows(), key == 'WHEELUP' and -3 or 3
        row[tab] = math.max(1, math.min(count, row[tab] + delta))
        top[tab] = math.max(1, math.min(count - 9 + 1, top[tab] + delta))
        return render()
    end
    if key ~= 'RETURN' then sure = nil end
    local count = #rows()
    if key == 'UP' then row[tab] = row[tab] > 1 and row[tab] - 1 or count
    elseif key == 'DOWN' then row[tab] = row[tab] < count and row[tab] + 1 or 1
    elseif key == 'PAGEUP' then row[tab] = math.max(1, row[tab] - 9)
    elseif key == 'PAGEDOWN' then row[tab] = math.min(count, row[tab] + 9)
    elseif key == 'Q' then go(tab - 1)
    elseif key == 'E' or key == 'TAB' then go(tab + 1)
    elseif key == 'LEFT' or key == 'RIGHT' then turn(key == 'LEFT' and -1 or 1)
    elseif key == 'RETURN' then choose()
    elseif key == 'DELETE' then if r and r.clear then r.clear() refresh() end
    elseif key == 'BACK' then if r and r.reset then r.reset() refresh() end
    elseif key == 'ESCAPE' then return close()
    end
    if open then render() end
end)
AddEventHandler('onOverlayClick', function(id, x, y)
    if not open then return end
    waiting = nil
    if id == 'map' then TriggerEvent('VIMP:pauseMapClick', x, y) return end
    local t, n = tonumber(id:match('^tab(%d+)$') or ''), tonumber(id:match('^row(%d+)$') or '')
    local side, at = id:match('^(%a+)(%d+)$')
    if t then go(t)
    elseif id == 'prev' then go(tab - 1)
    elseif id == 'next' then go(tab + 1)
    elseif id == 'ok' then choose()
    elseif id == 'back' then return close()
    elseif n then
        if n ~= row[tab] then sure = nil end
        row[tab] = n
        local r = rows()[n]
        if r and (r.run or r.take) then choose() end
    elseif side == 'left' or side == 'right' then
        row[tab] = tonumber(at)
        turn(side == 'left' and -1 or 1)
    end
    if open then render() end
end)
AddEventHandler('onOverlayDrag', function(id, dx, dy)
    if open and id == 'map' then TriggerEvent('VIMP:pauseMapDrag', dx, dy) end
end)
AddEventHandler('onOverlayHover', function(id)
    if not open or waiting then return end
    local n = tonumber(id:match('^row(%d+)$') or id:match('^left(%d+)$') or id:match('^right(%d+)$') or '')
    if n and n ~= row[tab] then row[tab], sure = n, nil render() end
end)

RegisterKeyMapping('vimppause', 'Pause menu', 'keyboard', 'ESCAPE')
CreateThread(function()
    while not IsWorldReady() do Wait(250) end
    began = GetGameTimer()
    if enabled then MenuAsk('pausekeys', '1') end
    local talked, lastFriends, drawn = nil, 0, 0
    while true do
        Wait(open and 500 or 60)
        local now = GetGameTimer()
        if open and now - lastFriends > 3000 then
            lastFriends = now
            readFriends()
            if TABS[tab] == 'FRIENDS' and not waiting then refresh() render() end
        end
        -- Drawn again only when something changed (each key and click draws on its own): a full
        -- redraw every half second made every menu slow.
        local talk = IsVoiceAvailable() and (NetworkIsPlayerTalking() and 2 or 1) or 0
        if talk ~= talked or (open and tab == 1 and not waiting and now - (drawn or 0) >= 5000) then talked, drawn = talk, now render() end
    end
end)
