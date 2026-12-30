# Unofficial Battlecat Mod Loader

A mod loader for XDefiant on BattleCat servers. It is a `version.dll` that sits next to `XDefiant.exe`. The game
loads it, and it forwards every real `version.dll` call. On the side it:

- puts mod files in place of the game's own (`mods\<mod>\data\...`)
- adds mods' additions to game files (`mods\<mod>\add\...`, including rows of the sound index)
- hides game files a server's mod lists in a `blocklist.txt`
- downloads the mods the server publishes before the game reads its files

**The server decides which mods are on:**

- A server with a mod list: the loader downloads what is missing or changed, and only those mods are on.
- A server without a list: the plain game.
- Your own local server: the mods you switch on in the **Mods window**. It appears beside the BattleCat launcher
  while the launcher's selected server is a local one.

## Layout

| Folder | What it is |
|---|---|
| `src/` | The loader. `dllmain.cpp`: the proxy and start-up. `mod/`: mod files, downloads and sync, the download banner, the Mods window. `crc/`, `hook/`: the game's tamper-protection table and hooks. |
| `lib/minhook/` | [MinHook](https://github.com/TsudaKageyu/minhook) (BSD 2-clause, see its headers). |
| `server/` | The kit for server owners: mod lists served at `/modloader/`, the installer for a BattleCat-Server, publishing, and merging mods' server data. Start with [`server/GUIDE.md`](server/GUIDE.md). |
| `tests/` | `mods_window_test`: shows the Mods window beside a stand-in launcher and takes pictures. `sync/`: the download and sync code run outside the game against a server. |

## Building

You need Visual Studio with "Desktop development with C++". Run `build.bat`; the result is `build\version.dll`. To
build the tests, run `tests\build_mods_window_test.bat` and `tests\sync\build_test.bat`.

## Installing

Copy `version.dll` into the game folder, next to `XDefiant.exe` and `BattleCatLauncher.exe`, then start the game from
the BattleCat launcher. The log is `logs\modloader.log` in the game folder.

## Licence

GPL-3.0 (see `LICENSE`). The CRC, hook and memory code comes from
[BattleCat-Client](https://github.com/BattleCat-Team/BattleCat-Client), used under its licence.
