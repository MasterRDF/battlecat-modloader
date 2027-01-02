#include <share.h>
#include "log/logger.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <string>

namespace bc::Log {

namespace {

SRWLOCK g_lock = SRWLOCK_INIT;
FILE* g_file = nullptr;
bool g_ready = false;

}

void Message(Level level, std::string_view category, const char* format, ...) {
    char message[1024];
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (length < 0) return;
    const auto size = std::min<size_t>(static_cast<size_t>(length), sizeof(message) - 1);

    AcquireSRWLockExclusive(&g_lock);
    if (g_ready && g_file) {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        const char* mark = level == Level::Error ? "!!" : level == Level::Warn ? "!!" : level == Level::Trace ? " ." : "  ";
        std::fprintf(g_file, "%02u:%02u:%02u %s %-11.*s %.*s\n", now.wHour, now.wMinute, now.wSecond, mark,
                     static_cast<int>(category.size()), category.data(), static_cast<int>(size), message);
        std::fflush(g_file);
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void Init() {
    AcquireSRWLockExclusive(&g_lock);
    if (!g_file) {
        wchar_t exe[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (length > 0 && length < MAX_PATH) {
            std::wstring path(exe, length);
            const auto sep = path.rfind(L'\\');
            if (sep != std::wstring::npos) path.resize(sep);
            path += L"\\logs";
            CreateDirectoryW(path.c_str(), nullptr);
            path += L"\\modloader.log";
            g_file = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
        }
    }
    g_ready = true;
    ReleaseSRWLockExclusive(&g_lock);
}

void Shutdown() {
    if (!TryAcquireSRWLockExclusive(&g_lock)) return;
    g_ready = false;
    if (g_file) { std::fclose(g_file); g_file = nullptr; }
    ReleaseSRWLockExclusive(&g_lock);
}

}
