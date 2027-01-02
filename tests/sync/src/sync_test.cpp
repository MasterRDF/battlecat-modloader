// Runs the mod loader's download/sync code outside the game, against a real server, on the mods folder next to this
// exe. Stand-ins for the two mod_files calls the sync makes (the real ones live with the game's file hooks).
//   sync_test.exe https://your.server
#include <cstdio>
#include <string>
#include <vector>
#include <windows.h>
#include "log/logger.h"
#include "mod/mod_download.h"
#include "mod/mod_files.h"

namespace bc::Mod {
void SetModFoldersOff(std::vector<std::string> names) {
    std::printf("[stub] folders left out: %zu\n", names.size());
    for (const auto& n : names) std::printf("  off %s\n", n.c_str());
}
void SetServerPackFolders(std::vector<std::string> names) {
    std::printf("[stub] only these folders are on: %zu\n", names.size());
    for (size_t i = 0; i < names.size() && i < 8; ++i) std::printf("  on %s\n", names[i].c_str());
    if (names.size() > 8) std::printf("  ... and %zu more\n", names.size() - 8);
}
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: sync_test <server url>\n"); return 2; }
    bc::Log::Init();
    const ULONGLONG start = GetTickCount64();
    const bool enabled = bc::Mod::DownloadMods(argv[1]);
    std::printf("DownloadMods -> %s in %.1f s\n", enabled ? "mods on" : "vanilla", (GetTickCount64() - start) / 1000.0);
    return enabled ? 0 : 1;
}
