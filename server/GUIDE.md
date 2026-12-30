# Turning a BattleCat server into a modded server

This kit lets the XDefiant mod loader (`version.dll`) know which mods to use on your server. The rule is simple:
**the server decides.**

| Server mode (`server.ini` `[Mods] ModsMode`) | What a player who joins gets |
|---|---|
| `Vanilla` (the default) | The plain game. Mods the player has installed stay off. |
| `Modded` | The mods you publish. The loader downloads what is missing or changed, and only those mods are on. |
| `Local` | For your own PC only: the mods in your game's `mods` folder that are switched on in the Mods window. |

A server that never got this kit acts like `Vanilla` (it answers "not found" when asked for a mod list).

## 1. Players: install the mod loader

1. Put `version.dll` in the game folder, next to `XDefiant.exe` and `BattleCatLauncher.exe`.
2. Start the game from the BattleCat launcher as usual. The loader reads the server picked in the launcher and asks
   it for its mod list before the game loads.

The loader keeps downloaded mods in `<game>\mods\`, and keeps its own records in `<game>\mods\.modloader\`.

## 2. Server owners: add mod support

You need a BattleCat-Server checkout and Python 3.

```
python install_modserver.py <server repository> --mode modded --publish <published folder>
python install_modserver.py <server repository> --check
```

The installer:

- copies `modloader_route.js` into `server/backend/src/`
- adds three marked lines (`// [modloader]`) to `router.js`
- writes the `[Mods]` settings into `server.ini`

You can run it again safely. It backs up every file it changes as `<file>.before-modserver`. It reports an older
hand-made `/modloader/` route but does not remove it; take that out yourself.

Then restart the server, because the backend reads the module and `server.ini` only when it starts.

`server.ini`:

```ini
[Mods]
ModsMode=Modded            ; Vanilla, Modded or Local
PublishFolder=/srv/xd/mods ; Modded: what publish_mods.py writes (index.txt, objects/, seed_r*.tar.gz)
ModsFolder=                ; Local: the game's mods folder, e.g. C:\Games\XDefiant\mods
```

The key is `ModsMode`, not `Mode`. BattleCat's settings reader ignores sections, so `Mode` would clash with
`[Server] Mode`. The environment variables `XD_MODS_MODE`, `XD_MODS_PUBLISH` and `XD_MODS_DIR` override these
settings.

## 3. Modded: publish your mods

Keep your mods as plain folders in one tree, laid out like the game's `mods` folder: one folder per mod, holding
`data/`, `add/` and optionally `server/`. Put the tree in `<published folder>/tree`, then publish it:

```
python publish_mods.py --mods <published folder> --pack <name> --seed
python publish_mods.py --mods <published folder> --dry-run          # what would change
python publish_mods.py --mods <published folder> --rollback 3       # publish release 3 again
```

- **`--pack`:** the name players' loaders keep your mods under. Choose it once and keep it. Use a name of your own,
  so that your mods and another server's mods don't collide.
- **`--replaces a,b`:** names older packs that this one takes the place of on players' PCs.
- **`--seed`:** also builds one archive of the whole tree. A fresh install downloads that single file instead of
  thousands. Run it again after big changes.
- **After a change:** each publish is a new release. Players download only the files whose content changed.
- **Players don't get `server/` folders.** Those are server data, covered in section 4.

## 4. Mods that change the server's data

A mod's `server/<path>` holds the server data it changes, for example `server/content/weapons/combat.json` or
`server/content/factions.json`. A stock BattleCat server reads only its own `data` folder, so merge those changes
into it:

```
python merge_mods.py <server repository> <mods folder> --out <work folder>
```

- **What it merges:** every JSON file under the mods' `server/` folders, laid over the server's own file (taken
  untouched from git HEAD).
- **How it merges:**
  - objects key by key (`null` removes a key)
  - lists of named things entry by entry
  - `{"$add": [...]}` adds values to a list
  - a new file in a folder of one file per thing adds that thing (a new ability, for example)
- **What it skips:** mods that `local_list.txt` switches off, and paths the server has no file for (both are
  reported).

Check the result before it goes live: copy the server's `data` folder, copy `--out` over the copy, and let the game
server play a short bot match on it:

```
XD_DATA_DIR=<that copy> <repo>/build/cargo/release/battlecat-gameserver simulate arena tdm --max-minutes 2
```

If the match runs, copy `--out` over the server's `data` folder and restart the server.

## 5. Local: your own local server, with the Mods window

Set `ModsMode=Local` and `ModsFolder` to your game's `mods` folder, then restart the server. Pick the local server
(`https://127.0.0.1`) in the BattleCat launcher.

**The Mods window** opens beside the launcher:

- one switch for each mod folder
- type to filter the list
- ALL ON and ALL OFF (they act on the mods shown)
- OPEN FOLDER

Your choices go into `mods\local_list.txt` (`on <folder>` / `off <folder>`), which you can also edit by hand. A mod
you install later is added as on.

**When changes take effect:**

- Game files change the next time the game starts.
- Mods tagged **SERVER** have server data, so your local server also needs a restart.

**Limits:**

- The loader accepts a local list only from a server on the same PC (127.0.0.1, localhost or ::1). A server
  elsewhere can't switch on whatever a player happens to have installed.
- The window shows up only while the selected server answers with a local list. For any other server, that
  server's list decides.
- To keep the window from ever showing, set the environment variable `MODLOADER_NO_MODS_WINDOW=1`.

An online server that you host on your own PC is a `Modded` (or `Vanilla`) server like any other: when you join it,
its published list decides, not your mods folder.

## 6. Not covered yet

- **P2P mode** (the launcher's `BattleCatHost.exe`): the peer host runs its own copy of the server data
  (`battlecat\host\data`) and has no mod list yet. A modded P2P game needs the merged data from section 4 in the
  host's data folder. The loader on each player then finds no list, so it plays vanilla game files.
- **Restarting a public server** kicks everyone who is playing. Announce it first. Never regenerate the server's TLS
  certificate keys: players' launchers pin the key (`settings.json` `identity`) and would refuse the server.
