#pragma once

namespace bc::Mod {

// Checks the connected server's mod manifest and downloads any missing or outdated packs.
// Called before InstallModFiles, while archive reads are held.
// server_url: the BATTLECAT_BACKEND_URL value (e.g. "https://1.2.3.4" or "https://play.example.com:8443").
// Returns true if the server has a mod manifest (mods should be enabled), false if not (play vanilla).
// Returns only when every pack is downloaded and unpacked (or has failed, which the log says) and the progress banner
// is closed: the caller may let the game go on as soon as this returns, and not before.
bool DownloadMods(const char* server_url);

}
