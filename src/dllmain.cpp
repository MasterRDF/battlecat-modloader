// XDefiant Mod Loader — version.dll proxy
// Loads as the game's version.dll, forwards all calls to the real one, and runs mod file hooks on the side.
// GPL-3.0 (CRC, hook and memory infrastructure from BattleCat-Client, used under its licence).

#include <Windows.h>
#include <cstdio>
#include "crc/bootstrap.h"
#include "diag/crash_trace.h"
#include "hook/hook.h"
#include "hook/vmp.h"
#include "log/logger.h"
#include "mod/mod_download.h"
#include "mod/mod_files.h"
#include "mod/file_trace.h"
#include "mod/mods_window.h"

// ============================================================
// version.dll proxy: load the real DLL, forward every export
// ============================================================

namespace {

HMODULE g_realVersion = nullptr;

using GetFileVersionInfoA_t       = BOOL(WINAPI*)(LPCSTR, DWORD, DWORD, LPVOID);
using GetFileVersionInfoByHandle_t = BOOL(WINAPI*)(DWORD, LPCWSTR, HANDLE, DWORD, LPVOID);
using GetFileVersionInfoExA_t     = BOOL(WINAPI*)(DWORD, LPCSTR, DWORD, DWORD, LPVOID);
using GetFileVersionInfoExW_t     = BOOL(WINAPI*)(DWORD, LPCWSTR, DWORD, DWORD, LPVOID);
using GetFileVersionInfoSizeA_t   = DWORD(WINAPI*)(LPCSTR, LPDWORD);
using GetFileVersionInfoSizeExA_t = DWORD(WINAPI*)(DWORD, LPCSTR, LPDWORD);
using GetFileVersionInfoSizeExW_t = DWORD(WINAPI*)(DWORD, LPCWSTR, LPDWORD);
using GetFileVersionInfoSizeW_t   = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
using GetFileVersionInfoW_t       = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
using VerFindFileA_t              = DWORD(WINAPI*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT, LPSTR, PUINT);
using VerFindFileW_t              = DWORD(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT, LPWSTR, PUINT);
using VerInstallFileA_t           = DWORD(WINAPI*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT);
using VerInstallFileW_t           = DWORD(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT);
using VerLanguageNameA_t          = DWORD(WINAPI*)(DWORD, LPSTR, DWORD);
using VerLanguageNameW_t          = DWORD(WINAPI*)(DWORD, LPWSTR, DWORD);
using VerQueryValueA_t            = BOOL(WINAPI*)(LPCVOID, LPCSTR, LPVOID*, PUINT);
using VerQueryValueW_t            = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);

GetFileVersionInfoA_t       pGetFileVersionInfoA = nullptr;
GetFileVersionInfoByHandle_t pGetFileVersionInfoByHandle = nullptr;
GetFileVersionInfoExA_t     pGetFileVersionInfoExA = nullptr;
GetFileVersionInfoExW_t     pGetFileVersionInfoExW = nullptr;
GetFileVersionInfoSizeA_t   pGetFileVersionInfoSizeA = nullptr;
GetFileVersionInfoSizeExA_t pGetFileVersionInfoSizeExA = nullptr;
GetFileVersionInfoSizeExW_t pGetFileVersionInfoSizeExW = nullptr;
GetFileVersionInfoSizeW_t   pGetFileVersionInfoSizeW = nullptr;
GetFileVersionInfoW_t       pGetFileVersionInfoW = nullptr;
VerFindFileA_t              pVerFindFileA = nullptr;
VerFindFileW_t              pVerFindFileW = nullptr;
VerInstallFileA_t           pVerInstallFileA = nullptr;
VerInstallFileW_t           pVerInstallFileW = nullptr;
VerLanguageNameA_t          pVerLanguageNameA = nullptr;
VerLanguageNameW_t          pVerLanguageNameW = nullptr;
VerQueryValueA_t            pVerQueryValueA = nullptr;
VerQueryValueW_t            pVerQueryValueW = nullptr;

bool LoadRealVersion() {
    char path[MAX_PATH];
    if (!GetSystemDirectoryA(path, MAX_PATH)) return false;
    strcat_s(path, "\\version.dll");
    g_realVersion = LoadLibraryA(path);
    if (!g_realVersion) return false;

    pGetFileVersionInfoA       = (GetFileVersionInfoA_t)GetProcAddress(g_realVersion, "GetFileVersionInfoA");
    pGetFileVersionInfoByHandle = (GetFileVersionInfoByHandle_t)GetProcAddress(g_realVersion, "GetFileVersionInfoByHandle");
    pGetFileVersionInfoExA     = (GetFileVersionInfoExA_t)GetProcAddress(g_realVersion, "GetFileVersionInfoExA");
    pGetFileVersionInfoExW     = (GetFileVersionInfoExW_t)GetProcAddress(g_realVersion, "GetFileVersionInfoExW");
    pGetFileVersionInfoSizeA   = (GetFileVersionInfoSizeA_t)GetProcAddress(g_realVersion, "GetFileVersionInfoSizeA");
    pGetFileVersionInfoSizeExA = (GetFileVersionInfoSizeExA_t)GetProcAddress(g_realVersion, "GetFileVersionInfoSizeExA");
    pGetFileVersionInfoSizeExW = (GetFileVersionInfoSizeExW_t)GetProcAddress(g_realVersion, "GetFileVersionInfoSizeExW");
    pGetFileVersionInfoSizeW   = (GetFileVersionInfoSizeW_t)GetProcAddress(g_realVersion, "GetFileVersionInfoSizeW");
    pGetFileVersionInfoW       = (GetFileVersionInfoW_t)GetProcAddress(g_realVersion, "GetFileVersionInfoW");
    pVerFindFileA              = (VerFindFileA_t)GetProcAddress(g_realVersion, "VerFindFileA");
    pVerFindFileW              = (VerFindFileW_t)GetProcAddress(g_realVersion, "VerFindFileW");
    pVerInstallFileA           = (VerInstallFileA_t)GetProcAddress(g_realVersion, "VerInstallFileA");
    pVerInstallFileW           = (VerInstallFileW_t)GetProcAddress(g_realVersion, "VerInstallFileW");
    pVerLanguageNameA          = (VerLanguageNameA_t)GetProcAddress(g_realVersion, "VerLanguageNameA");
    pVerLanguageNameW          = (VerLanguageNameW_t)GetProcAddress(g_realVersion, "VerLanguageNameW");
    pVerQueryValueA            = (VerQueryValueA_t)GetProcAddress(g_realVersion, "VerQueryValueA");
    pVerQueryValueW            = (VerQueryValueW_t)GetProcAddress(g_realVersion, "VerQueryValueW");
    return true;
}

}

// Exported forwarding functions — the game calls these, we pass through to the real version.dll.
extern "C" {

__declspec(dllexport) BOOL WINAPI ML_GetFileVersionInfoA(LPCSTR a, DWORD b, DWORD c, LPVOID d) {
    return pGetFileVersionInfoA ? pGetFileVersionInfoA(a, b, c, d) : FALSE;
}
__declspec(dllexport) BOOL WINAPI ML_GetFileVersionInfoByHandle(DWORD a, LPCWSTR b, HANDLE c, DWORD d, LPVOID e) {
    return pGetFileVersionInfoByHandle ? pGetFileVersionInfoByHandle(a, b, c, d, e) : FALSE;
}
__declspec(dllexport) BOOL WINAPI ML_GetFileVersionInfoExA(DWORD a, LPCSTR b, DWORD c, DWORD d, LPVOID e) {
    return pGetFileVersionInfoExA ? pGetFileVersionInfoExA(a, b, c, d, e) : FALSE;
}
__declspec(dllexport) BOOL WINAPI ML_GetFileVersionInfoExW(DWORD a, LPCWSTR b, DWORD c, DWORD d, LPVOID e) {
    return pGetFileVersionInfoExW ? pGetFileVersionInfoExW(a, b, c, d, e) : FALSE;
}
__declspec(dllexport) DWORD WINAPI ML_GetFileVersionInfoSizeA(LPCSTR a, LPDWORD b) {
    return pGetFileVersionInfoSizeA ? pGetFileVersionInfoSizeA(a, b) : 0;
}
__declspec(dllexport) DWORD WINAPI ML_GetFileVersionInfoSizeExA(DWORD a, LPCSTR b, LPDWORD c) {
    return pGetFileVersionInfoSizeExA ? pGetFileVersionInfoSizeExA(a, b, c) : 0;
}
__declspec(dllexport) DWORD WINAPI ML_GetFileVersionInfoSizeExW(DWORD a, LPCWSTR b, LPDWORD c) {
    return pGetFileVersionInfoSizeExW ? pGetFileVersionInfoSizeExW(a, b, c) : 0;
}
__declspec(dllexport) DWORD WINAPI ML_GetFileVersionInfoSizeW(LPCWSTR a, LPDWORD b) {
    return pGetFileVersionInfoSizeW ? pGetFileVersionInfoSizeW(a, b) : 0;
}
__declspec(dllexport) BOOL WINAPI ML_GetFileVersionInfoW(LPCWSTR a, DWORD b, DWORD c, LPVOID d) {
    return pGetFileVersionInfoW ? pGetFileVersionInfoW(a, b, c, d) : FALSE;
}
__declspec(dllexport) DWORD WINAPI ML_VerFindFileA(DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPSTR e, PUINT f, LPSTR g, PUINT h) {
    return pVerFindFileA ? pVerFindFileA(a, b, c, d, e, f, g, h) : 0;
}
__declspec(dllexport) DWORD WINAPI ML_VerFindFileW(DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPWSTR e, PUINT f, LPWSTR g, PUINT h) {
    return pVerFindFileW ? pVerFindFileW(a, b, c, d, e, f, g, h) : 0;
}
__declspec(dllexport) DWORD WINAPI ML_VerInstallFileA(DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPCSTR e, LPCSTR f, LPSTR g, PUINT h) {
    return pVerInstallFileA ? pVerInstallFileA(a, b, c, d, e, f, g, h) : 0;
}
__declspec(dllexport) DWORD WINAPI ML_VerInstallFileW(DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPCWSTR e, LPCWSTR f, LPWSTR g, PUINT h) {
    return pVerInstallFileW ? pVerInstallFileW(a, b, c, d, e, f, g, h) : 0;
}
__declspec(dllexport) DWORD WINAPI ML_VerLanguageNameA(DWORD a, LPSTR b, DWORD c) {
    return pVerLanguageNameA ? pVerLanguageNameA(a, b, c) : 0;
}
__declspec(dllexport) DWORD WINAPI ML_VerLanguageNameW(DWORD a, LPWSTR b, DWORD c) {
    return pVerLanguageNameW ? pVerLanguageNameW(a, b, c) : 0;
}
__declspec(dllexport) BOOL WINAPI ML_VerQueryValueA(LPCVOID a, LPCSTR b, LPVOID* c, PUINT d) {
    return pVerQueryValueA ? pVerQueryValueA(a, b, c, d) : FALSE;
}
__declspec(dllexport) BOOL WINAPI ML_VerQueryValueW(LPCVOID a, LPCWSTR b, LPVOID* c, PUINT d) {
    return pVerQueryValueW ? pVerQueryValueW(a, b, c, d) : FALSE;
}

}

// ============================================================
// Read the server URL from BattleCat launcher's settings.json
// ============================================================

namespace {

bool ReadServerFromLauncher(char* out, size_t outSize) {
    char localAppData[MAX_PATH]{};
    if (!GetEnvironmentVariableA("LOCALAPPDATA", localAppData, MAX_PATH)) return false;

    char settingsPath[MAX_PATH]{};
    snprintf(settingsPath, sizeof(settingsPath), "%s\\BattleCat\\settings.json", localAppData);

    HANDLE file = CreateFileA(settingsPath, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    DWORD fileSize = GetFileSize(file, nullptr);
    if (fileSize == INVALID_FILE_SIZE || fileSize > 65536) { CloseHandle(file); return false; }

    char* buf = (char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, fileSize + 1);
    if (!buf) { CloseHandle(file); return false; }

    DWORD bytesRead = 0;
    BOOL ok = ReadFile(file, buf, fileSize, &bytesRead, nullptr);
    CloseHandle(file);
    if (!ok) { HeapFree(GetProcessHeap(), 0, buf); return false; }
    buf[bytesRead] = '\0';

    const char* key = strstr(buf, "\"selected\"");
    if (!key) { HeapFree(GetProcessHeap(), 0, buf); return false; }

    const char* colon = strchr(key + 10, ':');
    if (!colon) { HeapFree(GetProcessHeap(), 0, buf); return false; }

    const char* quote1 = strchr(colon + 1, '"');
    if (!quote1) { HeapFree(GetProcessHeap(), 0, buf); return false; }
    quote1++;

    const char* quote2 = strchr(quote1, '"');
    if (!quote2 || (size_t)(quote2 - quote1) >= outSize) { HeapFree(GetProcessHeap(), 0, buf); return false; }

    memcpy(out, quote1, quote2 - quote1);
    out[quote2 - quote1] = '\0';

    HeapFree(GetProcessHeap(), 0, buf);
    return out[0] != '\0';
}

}

// ============================================================
// Worker thread: CRC bootstrap, file hooks, mod downloading
// ============================================================

namespace {

// BattleCat.dll installs its own fixes in the game's first seconds and rewrites the same tamper-protection table for
// each one. Ours go in only once it has stopped: two writers interleaving on the chained table corrupt it.
void WaitForQuietTable() {
    uint32_t last = 0;
    if (bc::Crc::g_repatch == nullptr || !bc::Crc::g_repatch->ReadRoot(last)) return;
    const ULONGLONG start = GetTickCount64();
    ULONGLONG changedAt = start;
    int changes = 0;
    while (GetTickCount64() - changedAt < 3000 && GetTickCount64() - start < 30000) {
        Sleep(100);
        uint32_t now = 0;
        if (!bc::Crc::g_repatch->ReadRoot(now)) break;
        if (now != last) {
            last = now;
            changedAt = GetTickCount64();
            ++changes;
        }
    }
    bc::Log::Message(bc::Log::Level::Info, "Protection", "Tamper-protection table quiet after %llu ms (%d changes by others while waiting)",
                     GetTickCount64() - start, changes);
}

DWORD WINAPI Worker(LPVOID) {
    bc::Mod::ExemptThisThreadFromHold();
    bc::Log::Init();
    if (!bc::Hooking::Init()) {
        bc::Log::Message(bc::Log::Level::Error, "ModLoader", "Could not start: the hooking framework failed");
        bc::Mod::ReleaseArchiveReads();
        return 1;
    }

    bc::Mod::InstallFileTrace();

    char serverUrl[2048]{};
    GetEnvironmentVariableA("BATTLECAT_BACKEND_URL", serverUrl, sizeof(serverUrl));
    if (!serverUrl[0]) {
        if (ReadServerFromLauncher(serverUrl, sizeof(serverUrl)))
            bc::Log::Message(bc::Log::Level::Info, "ModLoader", "Server (from launcher): %s", serverUrl);
    }

    bool modsEnabled = false;
    char forceLocal[16]{};
    GetEnvironmentVariableA("MODLOADER_LOCAL", forceLocal, sizeof(forceLocal));
    if (forceLocal[0] == '1') {
        bc::Log::Message(bc::Log::Level::Info, "ModLoader", "MODLOADER_LOCAL=1: loading local mods without a manifest (no server, so no game files are hidden)");
        modsEnabled = true;
    } else if (serverUrl[0]) {
        bc::Log::Message(bc::Log::Level::Info, "ModLoader", "Server: %s", serverUrl);
        bc::Mod::HoldWithoutLimit(true);
        modsEnabled = bc::Mod::DownloadMods(serverUrl);
        bc::Mod::HoldWithoutLimit(false);
    } else {
        bc::Log::Message(bc::Log::Level::Info, "ModLoader", "No server selected in launcher; mods disabled");
    }

    if (!modsEnabled) {
        bc::Log::Message(bc::Log::Level::Info, "ModLoader", "No mods for this server; running vanilla");
        bc::Mod::ReleaseArchiveReads();
        return 0;
    }

    bc::Log::Message(bc::Log::Level::Info, "ModLoader", "Waiting for the game to unpack...");

    bool crcReady = false;
    for (int attempt = 0; attempt < 60; ++attempt) {
        crcReady = bc::Crc::Bootstrap();
        if (crcReady) break;
        Sleep(500);
    }

    if (crcReady) {
        WaitForQuietTable();
        bc::Hooking::DisableVmpVirtualProtect();
        bc::Mod::InstallModFiles();
        bc::Log::Message(bc::Log::Level::Info, "ModLoader", "Mod files are ready");
    } else {
        bc::Log::Message(bc::Log::Level::Error, "ModLoader", "CRC bootstrap failed after 30 seconds; mods are not available");
    }

    bc::Mod::ReleaseArchiveReads();
    bc::Log::Message(bc::Log::Level::Info, "ModLoader", "Archive reads released, game proceeding");
    return 0;
}

}

// ============================================================
// DLL entry point
// ============================================================

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        if (!LoadRealVersion()) return FALSE;
        // The hold is a hook, so the hooking framework must be up first: without this the hold was never put in,
        // the game read its sound index and other first files before the mod file hooks, and no mod's additions
        // to them (every mod weapon's sounds among them) were merged.
        // Only in the game: the launcher beside it loads this DLL too and has no archives to wait for.
        wchar_t exe[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const wchar_t* name = exe;
        for (DWORD at = 0; at < length && at < MAX_PATH; ++at) {
            if (exe[at] == L'\\' || exe[at] == L'/') name = exe + at + 1;
        }
        // The launcher loads this DLL too: it gets the version.dll forwarding and the Mods window, which shows itself
        // only while the server picked in the launcher is a local server (mods_window.h).
        if (_wcsicmp(name, L"BattleCatLauncher.exe") == 0) {
            if (GetEnvironmentVariableW(L"MODLOADER_NO_MODS_WINDOW", nullptr, 0) == 0) bc::Mod::StartModsWindow();
            return TRUE;
        }
        if (_wcsicmp(name, L"XDefiant.exe") != 0 && GetEnvironmentVariableW(L"MODLOADER_HOLD_ANY_HOST", nullptr, 0) == 0) return TRUE;
        bc::Hooking::Init();
        bc::Diag::InstallCrashTrace();
        bc::Mod::HoldArchiveReads();
        const HANDLE thread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    } else if (reason == DLL_PROCESS_DETACH) {
        bc::Log::Shutdown();
        if (g_realVersion) FreeLibrary(g_realVersion);
    }
    return TRUE;
}
