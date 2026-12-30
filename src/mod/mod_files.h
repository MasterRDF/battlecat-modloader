#pragma once

#include <string>
#include <vector>

// Changed game files from a folder: a file under <game>\mods\<mod>\data\<game path> is opened in place of the
// file of that path in the game's archives. Mods are taken in the order of their folder names; a later one wins.
// BATTLECAT_DEBUG_TRACE_OPENS names a file to list every path the game opens in (once each).
namespace bc::Mod {

void InstallModFiles();

// Mod folders (by name) that InstallModFiles is to leave out: those of packs the server joined does not list. To be
// called before it.
void SetModFoldersOff(std::vector<std::string> names);
// The top folders of the packs that the server joined lists (or of its local list, for a local server). Only these
// folders are on: a mod the server does not list stays out, however it came onto this PC. Only a blocklist.txt in
// one of these hides game files: what is hidden is the server's say, never this PC's. Call before InstallModFiles.
// Without a call (MODLOADER_LOCAL=1) every folder is on.
void SetServerPackFolders(std::vector<std::string> names);

// The game's reads from its archives wait from HoldArchiveReads (the DLL's first moment) until ReleaseArchiveReads
// (the mod file hooks are in, or cannot be put in), so that no file is read before a mod can stand in for it.
void HoldArchiveReads();
void ReleaseArchiveReads();
// The loader's own worker thread never waits on the hold (it is the one that ends it).
void ExemptThisThreadFromHold();
// A held read gives up after 10 minutes, so that a stuck loader does not keep the game from starting for ever. Around
// the download of the mod packs that limit is taken away (true before it, false after it): a first download can take
// longer, and the game must not go on while the packs are half way onto the disk.
void HoldWithoutLimit(bool on);

}
