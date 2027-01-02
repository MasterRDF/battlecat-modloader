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
| `lib/miniz/` | [miniz 3.0.2](https://github.com/richgel999/miniz) for in-process ZIP and gzip decompression (MIT license, included in its source files). |
| `server/` | The kit for server owners: mod lists served at `/modloader/`, the installer for a BattleCat-Server, publishing, and merging mods' server data. Start with [`server/GUIDE.md`](server/GUIDE.md). |
| `tests/` | `mods_window_test`: shows the Mods window beside a stand-in launcher and takes pictures. `sync/`: the download and sync code run outside the game against a server. |

## Installing

1. Download `version.dll` from the [Releases page](https://github.com/MasterRDF/battlecat-modloader/releases).
2. Put it in the game folder, next to `XDefiant.exe` and `BattleCatLauncher.exe`.
3. Start the game from the BattleCat launcher.

The log is `logs\modloader.log` in the game folder.

## The source

This repository holds the loader's full source, so that anyone can check what it does. Players don't need it: the
release is ready to use.

If you want to build it yourself anyway, you need Visual Studio with "Desktop development with C++". Run
`build.bat`; the result is `build\version.dll`. ZIP and `.tar.gz` extraction are built into the DLL, so the player's
Windows or Wine/Proton environment does not need `tar.exe` or another archive program.

`build-linux.sh` cross-compiles the Windows DLL using MinGW and Clang (Clang supplies structured exception handling).
Archive extraction checks can be run on Windows with `tests\archive\build_test.bat` (requires Python).

## Licence

GPL-3.0 (see `LICENSE`). The CRC, hook and memory code comes from
[BattleCat-Client](https://github.com/BattleCat-Team/BattleCat-Client), used under its licence.
