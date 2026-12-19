// The one place the version is written (exes' version information, the launcher's
// update check, the setup and the update installer).
#pragma once
#define VI_VERSION_MAJOR 1
#define VI_VERSION_MINOR 4
#define VI_VERSION_PATCH 0
#define VI_VERSION_STR "1.4.0"
#define VI_VERSION_WSTR L"1.4.0"
// The multiplayer sync's own revision: client and server must match it too (builds of the same version
// with a different sync were let in and saw each other wrong). Raised at each sync change.
#define VI_SYNC_REV "s12"
#define VI_SYNC_REV_W L"s12"
// VIMP's own version (VIMP.exe, Launch Server.exe, the server list's "Version" line).
#define VI_MP_VERSION_MAJOR 1
#define VI_MP_VERSION_MINOR 0
#define VI_MP_VERSION_PATCH 0
#define VI_MP_VERSION_STR "1.0.0"
#define VI_MP_VERSION_WSTR L"1.0.0"
// The build's name, shown to the player (launcher footer, benchmark). Never compared: the update check and the
// server's check use the numbers above. At the final release, leave only L"Release " VI_VERSION_WSTR.
#define VI_BUILD_NAME_W L"Release " VI_VERSION_WSTR L" Alpha Test"
