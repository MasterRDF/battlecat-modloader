#pragma once

// The Mods window: the organizer of the local server's mods, shown beside the BattleCat launcher.
//
// It runs in the launcher's process (which loads this DLL as its version.dll too) and does nothing until the server
// selected in the launcher says it is a local server: a server on this PC whose /modloader/index.txt is a local list
// ("local 1", see modloader_route.js). Then it lists the folders of the game's mods folder with a switch each and
// writes the player's choice to mods\local_list.txt, the file the local server makes its list from. The game takes
// the change the next time it starts; a mod with server parts (a server/ folder) also needs the local server
// restarted. For any other server (a modded one, a vanilla one, or none answering) the window is not there: that
// server decides which mods are on, not the player.
namespace bc::Mod {

// Starts the window's thread and returns at once. `settings_file` (the launcher's settings.json) and `mods_folder`
// (the game's mods folder) are for tests; nullptr means the real ones.
void StartModsWindow(const wchar_t* settings_file = nullptr, const wchar_t* mods_folder = nullptr);

}
