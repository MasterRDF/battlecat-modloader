#include "mod/mod_download.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <miniz.h>
#include <miniz_zip.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <algorithm>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "log/logger.h"
#include "mod/mod_files.h"
#include "mod/progress_window.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace bc::Mod {

namespace {

ProgressWindow g_progress;

struct Pack {
    std::string name;
    int version = 0;
    std::string filename;
    uint64_t size = 0;      // 0: the manifest does not say
};

// Why a pack did not get onto the disk: what the error panel's text is made from.
enum class Failure {
    None,
    NoAnswer,       // the server could not be reached, or did not answer (code: Windows error)
    HttpStatus,     // it answered, but not with the file (code: the HTTP status)
    NoRoom,         // the disk has less free space than the pack is big (got: free bytes, expected: the pack's)
    CannotCreate,   // the pack file could not be made in the game folder (code: Windows error)
    CannotWrite,    // writing it failed half way (code: Windows error)
    Dropped,        // the connection broke, or ended early (got of expected bytes; code: Windows error, 0 if it just ended)
    Unpack,         // archive could not be read or an entry could not be written
};

struct Problem {
    Failure kind = Failure::None;
    DWORD code = 0;
    uint64_t got = 0, expected = 0;
    std::string note;
};

// Takes the banner down wherever DownloadMods leaves.
struct ProgressCloser {
    ~ProgressCloser() { g_progress.Close(); }
};

// One download at a time on this PC. A second copy of the game started meanwhile (or the launcher, which loads this
// DLL too) would write the same pack file and unpack over the first one's files, then let its game go on with half
// of them. It waits here instead and finds the packs up to date afterwards.
class DownloadLock {
public:
    DownloadLock() : mutex_(CreateMutexW(nullptr, FALSE, L"Local\\XDefiantModLoader.Download")) {}
    ~DownloadLock() {
        if (mutex_ && owned_) ReleaseMutex(mutex_);
        if (mutex_) CloseHandle(mutex_);
    }
    // False if another process has it now. A mutex left behind by a process that died counts as taken.
    bool TryAcquire() { return Wait(0); }
    void Acquire() { Wait(INFINITE); }
private:
    bool Wait(DWORD time) {
        if (!mutex_ || owned_) return true;
        const DWORD result = WaitForSingleObject(mutex_, time);
        owned_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
        return owned_ || result == WAIT_FAILED;
    }
    HANDLE mutex_;
    bool owned_ = false;
};

struct UrlParts {
    bool https;
    std::wstring host;
    INTERNET_PORT port;
    std::wstring path;
};

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int need = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring result(need, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), result.data(), need);
    return result;
}

std::string Narrow(const std::wstring& s) {
    if (s.empty()) return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string result(need, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), result.data(), need, nullptr, nullptr);
    return result;
}

bool ParseUrl(const std::string& url, UrlParts& out) {
    std::wstring wide = Widen(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{}, path[2048]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &uc)) return false;
    out.https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    out.host = host;
    out.port = uc.nPort;
    out.path = path;
    return true;
}

// What asking a server for its mod list came to. The two that matter to tell apart: the server answered and has no
// list (a server without mods: play the plain game, say nothing), and the server could not be asked at all (down,
// no internet, blocked: the player is told, since plain game files on a modded server do not work).
enum class Listing {
    Found,      // the list is in `body`
    Absent,     // the server answered, and it has no such file (HTTP 404, or another "no" in the 400s)
    Failed,     // no answer, or the server is in trouble (HTTP 500s): `problem` says which
};

Listing HttpGet(const UrlParts& url, const std::wstring& path, std::string& body, Problem& problem) {
    body.clear();
    problem = Problem{};
    HINTERNET session = WinHttpOpen(L"XDefiantModLoader/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { problem = {Failure::NoAnswer, GetLastError()}; return Listing::Failed; }

    HINTERNET conn = WinHttpConnect(session, url.host.c_str(), url.port, 0);
    if (!conn) { problem = {Failure::NoAnswer, GetLastError()}; WinHttpCloseHandle(session); return Listing::Failed; }

    DWORD flags = url.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req) { problem = {Failure::NoAnswer, GetLastError()}; WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return Listing::Failed; }

    if (url.https) {
        DWORD opts = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                     SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(req, WINHTTP_OPTION_SECURITY_FLAGS, &opts, sizeof(opts));
    }

    DWORD timeout = 10000;
    WinHttpSetOption(req, WINHTTP_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));

    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        problem = {Failure::NoAnswer, GetLastError()};
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        return Listing::Failed;
    }

    DWORD status = 0, statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &statusSize, nullptr);
    if (status != 200) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        problem = {Failure::HttpStatus, status};
        // In the 400s the server is there and says no: it has no list (a server that knows nothing of the mod loader
        // answers 404, or asks for a sign-in). Anything else is the server failing.
        return status >= 400 && status < 500 ? Listing::Absent : Listing::Failed;
    }

    char buf[8192];
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(req, buf, sizeof(buf), &read)) {
            problem = {Failure::Dropped, GetLastError(), body.size(), 0};
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return Listing::Failed;
        }
        if (read == 0) break;
        body.append(buf, read);
    }

    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return Listing::Found;
}

uint64_t FreeBytes(const std::filesystem::path& folder) {
    ULARGE_INTEGER free{};
    if (!GetDiskFreeSpaceExW(folder.c_str(), &free, nullptr, nullptr)) return UINT64_MAX;     // unknown: do not stand in the way
    return free.QuadPart;
}

// Downloads one pack to `dest`, moving the banner along. True only if the whole file is on disk: a connection that
// drops half way, a full disk or a short file are failures, so that a cut-off pack is never unpacked.
// `manifestSize` is the size the manifest gives (0 if none); `label` is the name shown in the banner.
bool HttpDownloadFile(const UrlParts& url, const std::wstring& path, const std::wstring& dest, uint64_t manifestSize, const std::string& label,
                      Problem& problem) {
    problem = Problem{};
    HINTERNET session = WinHttpOpen(L"XDefiantModLoader/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { problem = {Failure::NoAnswer, GetLastError()}; return false; }

    HINTERNET conn = WinHttpConnect(session, url.host.c_str(), url.port, 0);
    if (!conn) { problem = {Failure::NoAnswer, GetLastError()}; WinHttpCloseHandle(session); return false; }

    DWORD flags = url.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req) { problem = {Failure::NoAnswer, GetLastError()}; WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return false; }

    if (url.https) {
        DWORD opts = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                     SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(req, WINHTTP_OPTION_SECURITY_FLAGS, &opts, sizeof(opts));
    }

    DWORD timeout = 600000;
    WinHttpSetOption(req, WINHTTP_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));

    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        problem = {Failure::NoAnswer, GetLastError()};
        Log::Message(Log::Level::Warn, "Download", "No answer from the server for %s (error %lu)", Narrow(path).c_str(), problem.code);
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        return false;
    }

    DWORD status = 0, statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &statusSize, nullptr);
    if (status != 200) {
        problem = {Failure::HttpStatus, status};
        Log::Message(Log::Level::Warn, "Download", "Server returned %u for %s", status, Narrow(path).c_str());
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        return false;
    }

    // The size the server states for this very file is the one to hold the download to; the manifest's is the
    // fallback (and a manifest that disagrees is worth a line in the log).
    uint64_t expectedSize = manifestSize;
    wchar_t lengthText[32]{};
    DWORD lengthSize = sizeof(lengthText);
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, lengthText, &lengthSize, nullptr)) {
        const uint64_t stated = _wcstoui64(lengthText, nullptr, 10);
        if (stated > 0) {
            if (manifestSize > 0 && manifestSize != stated) {
                Log::Message(Log::Level::Warn, "Download", "The manifest gives %llu bytes for %s, the server sends %llu",
                             manifestSize, label.c_str(), stated);
            }
            expectedSize = stated;
        }
    }

    // Not worth starting if the pack alone does not fit (unpacked it takes more still).
    const uint64_t room = FreeBytes(std::filesystem::path(dest).parent_path());
    if (expectedSize > 0 && room < expectedSize) {
        problem = {Failure::NoRoom, 0, room, expectedSize};
        Log::Message(Log::Level::Warn, "Download", "Not enough disk space for %s: %llu bytes free, %llu needed", label.c_str(), room, expectedSize);
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        return false;
    }

    HANDLE file = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        problem = {Failure::CannotCreate, GetLastError()};
        Log::Message(Log::Level::Warn, "Download", "Could not create %s (error %lu)", Narrow(dest).c_str(), problem.code);
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        return false;
    }

    static char buf[65536];     // one download at a time, on the worker thread
    bool ok = true;
    uint64_t total = 0;
    uint64_t lastReport = 0;
    ULONGLONG lastShown = 0;
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(req, buf, sizeof(buf), &read)) {
            problem = {Failure::Dropped, GetLastError(), total, expectedSize};
            Log::Message(Log::Level::Warn, "Download", "The connection broke after %llu bytes of %s (error %lu)", total, label.c_str(), problem.code);
            ok = false;
            break;
        }
        if (read == 0) break;
        DWORD written = 0;
        if (!WriteFile(file, buf, read, &written, nullptr) || written != read) {
            problem = {Failure::CannotWrite, GetLastError()};
            Log::Message(Log::Level::Warn, "Download", "Could not write %s (error %lu): is the disk full?", Narrow(dest).c_str(), problem.code);
            ok = false;
            break;
        }
        total += read;
        if (expectedSize > 0 && total - lastReport >= 5 * 1024 * 1024) {
            lastReport = total;
            Log::Message(Log::Level::Info, "Download", "%.0f MB / %.0f MB (%.0f%%)",
                         total / 1048576.0, expectedSize / 1048576.0, total * 100.0 / expectedSize);
        }
        const ULONGLONG now = GetTickCount64();
        if (now - lastShown >= 100) {
            lastShown = now;
            char text[512];
            if (expectedSize > 0) {
                snprintf(text, sizeof(text), "%s  \xC2\xB7  %.0f MB of %.0f MB", label.c_str(), total / 1048576.0, expectedSize / 1048576.0);
                g_progress.SetProgress(total * 100.0 / expectedSize);
            } else {
                snprintf(text, sizeof(text), "%s  \xC2\xB7  %.0f MB", label.c_str(), total / 1048576.0);
                g_progress.SetProgress(-1.0);
            }
            g_progress.SetStatus(text);
        }
    }

    CloseHandle(file);
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);

    if (ok && expectedSize > 0 && total != expectedSize) {
        problem = {Failure::Dropped, 0, total, expectedSize};
        Log::Message(Log::Level::Warn, "Download", "%s is incomplete: %llu of %llu bytes arrived", label.c_str(), total, expectedSize);
        ok = false;
    }
    if (ok && total == 0) {
        problem = {Failure::Dropped, 0, 0, expectedSize};
        Log::Message(Log::Level::Warn, "Download", "%s arrived empty", label.c_str());
        ok = false;
    }
    return ok;
}

std::vector<Pack> ParseManifest(const std::string& text) {
    std::vector<Pack> packs;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (line.empty() || line[0] == '#') continue;
        Pack pack;
        char name[256]{}, filename[512]{};
        if (std::sscanf(line.c_str(), "%255s %d %511s %llu", name, &pack.version, filename, &pack.size) >= 3) {
            pack.name = name;
            pack.filename = filename;
            packs.push_back(pack);
        }
    }
    return packs;
}

int LocalVersion(const std::filesystem::path& modsDir, const std::string& packName) {
    const auto versionFile = modsDir / ".modloader" / (packName + ".version");
    std::ifstream in(versionFile);
    int version = 0;
    if (in >> version) return version;
    return 0;
}

void RecordVersion(const std::filesystem::path& modsDir, const std::string& packName, int version) {
    const auto dir = modsDir / ".modloader";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::ofstream out(dir / (packName + ".version"), std::ios::trunc);
    out << version << std::endl;
}

// A pack owns the folders it puts into the mods folder: their names are kept in .modloader\<pack>.folders. That is
// what lets a pack's mods be left out on a server that does not list the pack, and be cleared away before a newer
// version of the pack is unpacked. Only plain names of folders straight under mods count: nothing with a path in it,
// and none of the loader's own (names with a leading dot).
bool OwnableName(const std::string& name) {
    return !name.empty() && name[0] != '.' && name.find_first_of("/\\:*?\"<>|") == std::string::npos;
}

std::vector<std::string> OwnedFolders(const std::filesystem::path& modsDir, const std::string& packName) {
    std::vector<std::string> names;
    std::ifstream in(modsDir / ".modloader" / (packName + ".folders"));
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (OwnableName(line)) names.push_back(line);
    }
    return names;
}

void RecordFolders(const std::filesystem::path& modsDir, const std::string& packName, const std::vector<std::string>& names) {
    std::error_code ec;
    std::filesystem::create_directories(modsDir / ".modloader", ec);  // a first install has no .modloader yet
    std::ofstream out(modsDir / ".modloader" / (packName + ".folders"), std::ios::trunc);
    for (const auto& name : names) out << name << "\n";
}

std::string Lower(std::string text) {
    for (auto& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

std::filesystem::path GameDirectory() {
    wchar_t exe[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    return std::filesystem::path(exe).parent_path();
}

struct ZipOutput {
    HANDLE file = INVALID_HANDLE_VALUE;
    bool failed = false;
};

// Reject Windows path aliases and existing junctions/symlinks beneath the extraction root.
bool SafeArchiveTarget(const std::filesystem::path& root, const std::filesystem::path& relative) {
    auto current = root;
    for (const auto& part : relative) {
        const std::wstring name = part.wstring();
        if (name.empty() || name == L"." || name == L".." || name.back() == L'.' || name.back() == L' ') return false;
        current /= part;
        const DWORD attributes = GetFileAttributesW(current.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    }
    return true;
}

size_t WriteZipEntry(void* opaque, mz_uint64 offset, const void* data, size_t size) {
    auto& output = *static_cast<ZipOutput*>(opaque);
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(output.file, position, nullptr, FILE_BEGIN)) { output.failed = true; return 0; }
    const auto* bytes = static_cast<const BYTE*>(data);
    size_t written = 0;
    while (written < size) {
        DWORD count = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - written, MAXDWORD));
        if (!WriteFile(output.file, bytes + written, chunk, &count, nullptr) || count == 0) { output.failed = true; return written; }
        written += count;
    }
    return written;
}

class GzipReader {
public:
    explicit GzipReader(const std::filesystem::path& path) : file_(_wfopen(path.c_str(), L"rb")) {}
    ~GzipReader() {
        if (initialized_) mz_inflateEnd(&stream_);
        if (file_) fclose(file_);
    }

    bool Open() {
        if (!file_) return Fail("could not open gzip archive");
        BYTE header[10];
        if (!RawRead(header, sizeof(header)) || header[0] != 0x1f || header[1] != 0x8b || header[2] != 8 || (header[3] & 0xe0))
            return Fail("invalid gzip header");
        const BYTE flags = header[3];
        if (flags & 4) {
            BYTE lengthBytes[2];
            if (!RawRead(lengthBytes, 2) || !SkipRaw(lengthBytes[0] | (lengthBytes[1] << 8))) return Fail("invalid gzip extra field");
        }
        if ((flags & 8) && !SkipString()) return Fail("invalid gzip filename");
        if ((flags & 16) && !SkipString()) return Fail("invalid gzip comment");
        if ((flags & 2) && !SkipRaw(2)) return Fail("invalid gzip header checksum");
        stream_ = {};
        if (mz_inflateInit2(&stream_, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) return Fail("could not initialize gzip decoder");
        initialized_ = true;
        crc_ = MZ_CRC32_INIT;
        return true;
    }

    size_t Read(void* destination, size_t size) {
        auto* out = static_cast<BYTE*>(destination);
        size_t copied = 0;
        while (copied < size) {
            if (ready_ < produced_) {
                const size_t amount = std::min(size - copied, produced_ - ready_);
                memcpy(out + copied, buffer_ + ready_, amount);
                ready_ += amount;
                copied += amount;
                continue;
            }
            if (ended_ || failed_) break;
            if (stream_.avail_in == 0) {
                const size_t count = fread(input_, 1, sizeof(input_), file_);
                if (count == 0) { Fail("truncated gzip data"); break; }
                stream_.next_in = input_;
                stream_.avail_in = static_cast<unsigned int>(count);
            }
            stream_.next_out = buffer_;
            stream_.avail_out = sizeof(buffer_);
            const int status = mz_inflate(&stream_, MZ_NO_FLUSH);
            produced_ = sizeof(buffer_) - stream_.avail_out;
            ready_ = 0;
            if (produced_) {
                crc_ = mz_crc32(crc_, buffer_, produced_);
                total_ += static_cast<uint32_t>(produced_);
            }
            if (status == MZ_STREAM_END) ended_ = true;
            else if (status != MZ_OK && status != MZ_BUF_ERROR) { Fail("invalid gzip deflate stream"); break; }
            else if (produced_ == 0 && stream_.avail_in == 0 && status == MZ_BUF_ERROR) { Fail("truncated gzip data"); break; }
        }
        return copied;
    }

    bool ReadExact(void* destination, size_t size) { return Read(destination, size) == size; }

    bool Finish() {
        BYTE discard[32768];
        while (Read(discard, sizeof(discard)) != 0) {}
        if (failed_ || !ended_) return false;
        uint32_t expectedCrc = 0, expectedSize = 0;
        BYTE trailer[8];
        if (!CompressedRead(trailer, sizeof(trailer))) return Fail("missing gzip trailer");
        for (int i = 0; i < 4; ++i) { expectedCrc |= static_cast<uint32_t>(trailer[i]) << (i * 8); expectedSize |= static_cast<uint32_t>(trailer[i + 4]) << (i * 8); }
        if (expectedCrc != crc_ || expectedSize != total_) return Fail("gzip checksum mismatch");
        return true;
    }

    const std::string& Error() const { return error_; }

private:
    bool Fail(const char* message) { if (error_.empty()) error_ = message; failed_ = true; return false; }
    bool RawRead(void* destination, size_t size) { return fread(destination, 1, size, file_) == size; }
    bool SkipRaw(size_t size) {
        BYTE discard[256];
        while (size) { const size_t count = std::min(size, sizeof(discard)); if (!RawRead(discard, count)) return false; size -= count; }
        return true;
    }
    bool SkipString() { int c; do { c = fgetc(file_); if (c == EOF) return false; } while (c != 0); return true; }
    bool CompressedRead(void* destination, size_t size) {
        auto* out = static_cast<BYTE*>(destination);
        size_t done = 0;
        while (done < size) {
            if (stream_.avail_in) {
                const size_t count = std::min<size_t>(size - done, stream_.avail_in);
                memcpy(out + done, stream_.next_in, count);
                stream_.next_in += count;
                stream_.avail_in -= static_cast<unsigned int>(count);
                done += count;
            } else {
                const size_t count = fread(out + done, 1, size - done, file_);
                if (!count) return false;
                done += count;
            }
        }
        return true;
    }

    FILE* file_ = nullptr;
    mz_stream stream_{};
    bool initialized_ = false, ended_ = false, failed_ = false;
    BYTE input_[65536]{}, buffer_[65536]{};
    size_t ready_ = 0, produced_ = 0;
    uint32_t crc_ = 0, total_ = 0;
    std::string error_;
};

uint64_t TarNumber(const BYTE* field, size_t size, bool& valid) {
    if (field[0] & 0x80) {
        if (field[0] & 0x40) { valid = false; return 0; }
        uint64_t value = field[0] & 0x3f;
        for (size_t i = 1; i < size; ++i) value = (value << 8) | field[i];
        return value;
    }
    uint64_t value = 0;
    bool started = false;
    for (size_t i = 0; i < size && field[i] != 0; ++i) {
        if (field[i] == ' ' || field[i] == '\0') continue;
        if (field[i] < '0' || field[i] > '7') { valid = false; return 0; }
        started = true;
        value = value * 8 + field[i] - '0';
    }
    return started ? value : 0;
}

bool ExtractTarGz(const std::filesystem::path& archivePath, const std::filesystem::path& destDir,
                  Problem& problem, std::vector<std::string>& folders) {
    GzipReader gzip(archivePath);
    if (!gzip.Open()) { problem = {Failure::Unpack, 0, 0, 0, gzip.Error()}; return false; }
    std::error_code ec;
    std::set<std::string> seen;
    std::string longName;
    bool ok = true, sawEnd = false;
    for (;;) {
        BYTE header[512];
        if (!gzip.ReadExact(header, sizeof(header))) { problem.note = "truncated tar header"; ok = false; break; }
        if (std::all_of(header, header + sizeof(header), [](BYTE b) { return b == 0; })) { sawEnd = true; break; }
        bool valid = true;
        const uint64_t size = TarNumber(header + 124, 12, valid);
        const uint64_t expectedSum = TarNumber(header + 148, 8, valid);
        uint64_t actualSum = 0;
        for (size_t i = 0; i < sizeof(header); ++i) actualSum += (i >= 148 && i < 156) ? ' ' : header[i];
        if (!valid || expectedSum != actualSum || size > UINT64_C(1) << 42) { problem.note = "invalid tar header"; ok = false; break; }
        std::string name;
        if (!longName.empty()) { name = std::move(longName); longName.clear(); }
        else {
            const auto fieldString = [](const BYTE* field, size_t max) { size_t n = 0; while (n < max && field[n]) ++n; return std::string(reinterpret_cast<const char*>(field), n); };
            name = fieldString(header, 100);
            // GNU tar uses this area for different fields, not the POSIX ustar prefix.
            const std::string prefix = memcmp(header + 257, "ustar\0", 6) == 0 ? fieldString(header + 345, 155) : "";
            if (!prefix.empty()) name = prefix + "/" + name;
        }
        const BYTE type = header[156];
        if (type == 'L') {
            if (size > 1024 * 1024) { problem.note = "tar path is too long"; ok = false; break; }
            std::vector<char> text(static_cast<size_t>(size));
            if (!gzip.ReadExact(text.data(), text.size())) { problem.note = "truncated tar long name"; ok = false; break; }
            while (!text.empty() && text.back() == '\0') text.pop_back();
            longName.assign(text.begin(), text.end());
            const size_t padding = static_cast<size_t>((512 - size % 512) % 512);
            BYTE discard[512];
            if (padding && !gzip.ReadExact(discard, padding)) { problem.note = "truncated tar padding"; ok = false; break; }
            continue;
        }
        std::replace(name.begin(), name.end(), '\\', '/');
        while (name.compare(0, 2, "./") == 0) name.erase(0, 2);
        while (!name.empty() && name.back() == '/') name.pop_back();
        if ((name.empty() || name == ".") && type == '5' && size == 0) continue;
        if (name.empty() || name[0] == '/' || name.find(':') != std::string::npos) { problem.note = "unsafe tar path"; ok = false; break; }
        const auto relative = std::filesystem::u8path(name);
        if (!SafeArchiveTarget(destDir, relative)) { problem.note = "unsafe tar path"; ok = false; break; }
        const auto target = destDir / relative;
        if (type == '5') {
            if (size != 0) { problem.note = "invalid tar directory size"; ok = false; break; }
            std::filesystem::create_directories(target, ec);
            if (ec) { problem.note = ec.message(); ok = false; break; }
        } else if (type == 0 || type == '0') {
            std::filesystem::create_directories(target.parent_path(), ec);
            if (ec) { problem.note = ec.message(); ok = false; break; }
            HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) { problem.note = "Write failed (access denied or path unavailable)"; ok = false; break; }
            BYTE chunk[65536];
            uint64_t remaining = size;
            while (remaining) {
                const size_t wanted = static_cast<size_t>(std::min<uint64_t>(remaining, sizeof(chunk)));
                if (!gzip.ReadExact(chunk, wanted)) { problem.note = "truncated tar file data"; ok = false; break; }
                size_t written = 0;
                while (written < wanted) {
                    DWORD count = 0;
                    if (!WriteFile(file, chunk + written, static_cast<DWORD>(wanted - written), &count, nullptr) || count == 0) { problem.note = "Write failed while extracting tar entry"; ok = false; break; }
                    written += count;
                }
                if (!ok) break;
                remaining -= wanted;
            }
            CloseHandle(file);
            const size_t padding = static_cast<size_t>((512 - size % 512) % 512);
            BYTE discard[512];
            if (ok && padding && !gzip.ReadExact(discard, padding)) { problem.note = "truncated tar padding"; ok = false; }
            if (!ok) break;
            const auto slash = name.find('/');
            if (slash != std::string::npos) {
                const std::string folder = name.substr(0, slash);
                if (OwnableName(folder) && seen.insert(Lower(folder)).second) folders.push_back(folder);
            }
        } else { problem.note = "unsupported tar entry type"; ok = false; break; }
    }
    if (ok && (!sawEnd || !gzip.Finish())) { problem.note = sawEnd ? gzip.Error() : "tar end marker missing"; ok = false; }
    if (!ok) {
        problem.kind = Failure::Unpack;
        Log::Message(Log::Level::Warn, "Download", "tar.gz extraction failed: %s", problem.note.c_str());
    }
    return ok;
}

// Unpacks ZIP entries in-process. This avoids relying on tar.exe (or any other executable) being installed in the
// Windows environment, which is especially important for Wine/Proton prefixes.
// `folders` gets the names of the folders the pack put straight under the mods folder.
bool ExtractZip(const std::filesystem::path& zipPath, const std::filesystem::path& destDir, Problem& problem, std::vector<std::string>& folders) {
    problem = Problem{};
    folders.clear();
    std::error_code ec;
    std::filesystem::create_directories(destDir, ec);
    mz_zip_archive archive{};
    FILE* zipFile = _wfopen(zipPath.c_str(), L"rb");
    if (!zipFile || !mz_zip_reader_init_cfile(&archive, zipFile, 0, 0)) {
        if (zipFile) fclose(zipFile);
        problem = {Failure::Unpack, 0, 0, 0, "invalid or unreadable ZIP archive"};
        Log::Message(Log::Level::Warn, "Download", "Could not open ZIP archive");
        return false;
    }
    std::set<std::string> seen;
    bool ok = true;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&archive); ++i) {
        mz_zip_archive_file_stat entry{};
        if (!mz_zip_reader_file_stat(&archive, i, &entry) || !entry.m_is_supported || entry.m_is_encrypted) {
            problem.note = "unsupported or damaged ZIP entry";
            ok = false;
            break;
        }
        if (mz_zip_reader_get_filename(&archive, i, nullptr, 0) >= sizeof(entry.m_filename)) {
            problem.note = "ZIP entry path is too long";
            ok = false;
            break;
        }
        std::string name(entry.m_filename);
        std::replace(name.begin(), name.end(), '\\', '/');
        while (name.compare(0, 2, "./") == 0) name.erase(0, 2);
        if (name.empty() || name[0] == '/' || name.find(':') != std::string::npos) { problem.note = "unsafe ZIP path"; ok = false; break; }
        std::filesystem::path relative = std::filesystem::u8path(name);
        if (entry.m_is_directory && !name.empty() && name.back() == '/') relative = relative.parent_path();
        if (!SafeArchiveTarget(destDir, relative)) { problem.note = "unsafe ZIP path"; ok = false; break; }
        const auto target = destDir / relative;
        if (entry.m_is_directory) {
            std::filesystem::create_directories(target, ec);
            if (ec) { problem.note = ec.message(); ok = false; break; }
            continue;
        }
        std::filesystem::create_directories(target.parent_path(), ec);
        if (ec) { problem.note = ec.message(); ok = false; break; }
        ZipOutput output;
        output.file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (output.file == INVALID_HANDLE_VALUE || !mz_zip_reader_extract_to_callback(&archive, i, WriteZipEntry, &output, 0) || output.failed) {
            if (output.file != INVALID_HANDLE_VALUE) CloseHandle(output.file);
            problem.note = "could not write or verify ZIP entry";
            ok = false;
            break;
        }
        CloseHandle(output.file);
        const auto slash = name.find('/');
        if (slash != std::string::npos) {
            const std::string folder = name.substr(0, slash);
            if (OwnableName(folder) && seen.insert(Lower(folder)).second) folders.push_back(folder);
        }
    }
    mz_zip_reader_end(&archive);
    fclose(zipFile);
    if (!ok) {
        problem.kind = Failure::Unpack;
        Log::Message(Log::Level::Warn, "Download", "ZIP extraction failed: %s", problem.note.c_str());
    }
    return ok;
}

bool ExtractArchive(const std::filesystem::path& archivePath, const std::filesystem::path& destDir,
                    Problem& problem, std::vector<std::string>& folders) {
    try {
        std::wstring name = archivePath.filename().wstring();
        std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
        if (name.size() >= 7 && name.compare(name.size() - 7, 7, L".tar.gz") == 0)
            return ExtractTarGz(archivePath, destDir, problem, folders);
        return ExtractZip(archivePath, destDir, problem, folders);
    } catch (const std::filesystem::filesystem_error& error) {
        problem = {Failure::Unpack, 0, 0, 0, error.what()};
        return false;
    }
}

bool Contains(const std::string& text, const char* part) {
    return text.find(part) != std::string::npos;
}

// The error panel's three texts for a failure: what went wrong, what the player can do about it, and a small line
// to pass on to whoever helps them.
struct Explanation {
    std::string headline, help, detail;
};

Explanation Explain(const Problem& problem, const Pack& pack, const std::filesystem::path& modsDir) {
    char text[512];
    Explanation out;
    std::string code;
    const uint64_t free_bytes = FreeBytes(modsDir);
    const bool free_known = free_bytes != UINT64_MAX;
    const double free_gb = free_bytes / 1073741824.0;
    const std::string drive = Narrow(modsDir.root_name().wstring());
    const char* access_help = "Check that the game folder is not read-only and that your antivirus is not blocking it. If the game is installed "
                              "under Program Files, start the launcher as administrator. Then press Retry.";
    if (free_known) snprintf(text, sizeof(text), "Free up space on drive %s (%.1f GB free now) and press Retry.", drive.c_str(), free_gb);
    else snprintf(text, sizeof(text), "Free up space on drive %s and press Retry.", drive.c_str());
    const std::string space_help = text;

    switch (problem.kind) {
    case Failure::NoAnswer:
        if (problem.code == ERROR_WINHTTP_NAME_NOT_RESOLVED) {
            out.headline = "The mod server's address could not be found.";
            out.help = "Check your internet connection and press Retry. If other sites work, the server address set in the launcher may be wrong.";
        } else if (problem.code == ERROR_WINHTTP_SECURE_FAILURE) {
            out.headline = "A secure connection to the mod server could not be set up.";
            out.help = "Check that your PC's date and time are right, then press Retry. Antivirus that scans encrypted traffic can also cause this.";
        } else if (problem.code == ERROR_WINHTTP_TIMEOUT) {
            out.headline = "The mod server did not answer in time.";
            out.help = "The server may be busy, or your connection slow. Wait a moment and press Retry.";
        } else {
            out.headline = "Could not connect to the mod server.";
            out.help = "Check your internet connection and press Retry. If it keeps failing, the server may be offline, or a firewall or "
                       "antivirus is blocking XDefiant.";
        }
        snprintf(text, sizeof(text), "Windows error %lu", problem.code);
        code = text;
        break;
    case Failure::HttpStatus:
        if (problem.code == 404) {
            out.headline = "The server does not have the mod pack it lists.";
            out.help = "This is a problem on the server, not on your PC: let the server's host know. Retry will work once they have fixed it.";
        } else if (problem.code >= 500) {
            snprintf(text, sizeof(text), "The mod server reported an error (HTTP %lu).", problem.code);
            out.headline = text;
            out.help = "The server may be restarting or overloaded. Wait a minute and press Retry. If it keeps failing, let the server's host know.";
        } else {
            snprintf(text, sizeof(text), "The mod server refused the download (HTTP %lu).", problem.code);
            out.headline = text;
            out.help = "This is a problem on the server, not on your PC: let the server's host know. Retry will work once they have fixed it.";
        }
        snprintf(text, sizeof(text), "HTTP %lu", problem.code);
        code = text;
        break;
    case Failure::NoRoom:
        out.headline = "There is not enough free disk space for the mods.";
        snprintf(text, sizeof(text), "The download is %.1f GB and takes more than that again once unpacked, but drive %s has only %.1f GB free. "
                                     "Free up space and press Retry.", problem.expected / 1073741824.0, drive.c_str(), problem.got / 1073741824.0);
        out.help = text;
        code = "disk space";
        break;
    case Failure::CannotCreate:
        if (problem.code == ERROR_SHARING_VIOLATION) {
            out.headline = "The mod pack file is in use by another program.";
            out.help = "Close any other copy of the game, give your antivirus a moment to finish scanning, and press Retry.";
        } else {
            out.headline = "The mod pack could not be saved in the game folder.";
            out.help = access_help;
        }
        snprintf(text, sizeof(text), "Windows error %lu", problem.code);
        code = text;
        break;
    case Failure::CannotWrite:
        if (problem.code == ERROR_DISK_FULL || problem.code == ERROR_HANDLE_DISK_FULL) {
            out.headline = "The disk filled up during the download.";
            out.help = space_help;
        } else {
            out.headline = "Saving the mod pack to disk failed.";
            out.help = "Check that your antivirus is not blocking the game folder and that the drive has no errors, then press Retry.";
        }
        snprintf(text, sizeof(text), "Windows error %lu", problem.code);
        code = text;
        break;
    case Failure::Dropped:
        if (problem.expected > 0) {
            snprintf(text, sizeof(text), "The connection dropped at %.0f MB of %.0f MB.", problem.got / 1048576.0, problem.expected / 1048576.0);
        } else {
            snprintf(text, sizeof(text), "The connection dropped after %.0f MB.", problem.got / 1048576.0);
        }
        out.headline = text;
        out.help = "Check your internet connection and press Retry. The download starts again from the beginning.";
        if (problem.code != 0) {
            snprintf(text, sizeof(text), "Windows error %lu", problem.code);
            code = text;
        } else {
            code = "connection closed early";
        }
        break;
    case Failure::Unpack:
        if ((free_known && free_gb < 0.2) || Contains(problem.note, "space") || Contains(problem.note, "Write failed")) {
            out.headline = "The disk filled up while the mods were being unpacked.";
            out.help = space_help;
        } else if (Contains(problem.note, "denied") || Contains(problem.note, "ermission")) {
            out.headline = "Windows would not let the mod files be written.";
            out.help = access_help;
        } else {
            out.headline = "The mods were downloaded but could not be unpacked.";
            out.help = "Your antivirus may have blocked the files, or the download was damaged. Press Retry to download and unpack again. "
                       "If it keeps failing, add the game folder to your antivirus's exceptions.";
        }
        code = problem.note.empty() ? "archive extraction failed" : problem.note;
        if (code.size() > 90) code = code.substr(0, 90) + "...";
        break;
    case Failure::None:
        break;
    }
    out.help += " You can also continue without these mods, but the game may not work properly on this server.";
    out.detail = pack.filename + "  \xC2\xB7  " + code + "  \xC2\xB7  Details: logs\\modloader.log";
    return out;
}

// The same three texts for a mod list that could not be fetched.
Explanation ExplainListing(const Problem& problem) {
    char text[256];
    Explanation out;
    std::string code;
    if (problem.kind == Failure::HttpStatus) {
        snprintf(text, sizeof(text), "The server reported an error when asked for its mods (HTTP %lu).", problem.code);
        out.headline = text;
        out.help = "The server may be restarting or overloaded. Wait a minute and press Retry. If it keeps failing, let the server's host know.";
        snprintf(text, sizeof(text), "HTTP %lu", problem.code);
        code = text;
    } else {
        if (problem.code == ERROR_WINHTTP_NAME_NOT_RESOLVED) {
            out.headline = "The server's address could not be found.";
            out.help = "Check your internet connection and press Retry. If other sites work, the server address set in the launcher may be wrong.";
        } else if (problem.code == ERROR_WINHTTP_SECURE_FAILURE) {
            out.headline = "A secure connection to the server could not be set up.";
            out.help = "Check that your PC's date and time are right, then press Retry. Antivirus that scans encrypted traffic can also cause this.";
        } else if (problem.code == ERROR_WINHTTP_TIMEOUT) {
            out.headline = "The server did not answer in time.";
            out.help = "The server may be busy, or your connection slow. Wait a moment and press Retry.";
        } else {
            out.headline = "Could not connect to the server to check for mods.";
            out.help = "Check your internet connection and press Retry. If it keeps failing, the server may be offline, or a firewall or "
                       "antivirus is blocking XDefiant.";
        }
        snprintf(text, sizeof(text), "Windows error %lu", problem.code);
        code = text;
    }
    out.help += " You can also continue without mods, but while the server cannot be reached the game will not get far either.";
    out.detail = "mod list  \xC2\xB7  " + code + "  \xC2\xB7  Details: logs\\modloader.log";
    return out;
}

// Turns off the folders of packs that this server does not list: a pack's mods (its loadouts, its weapon list) are
// in the game only on a server that has the pack. SetServerPackFolders then makes the listed packs' folders the
// only ones on: folders no listed pack owns (other servers' packs, mods put there by hand) stay off as well.
void LeaveOutOtherPacks(const std::filesystem::path& modsDir, const std::vector<Pack>& listed, const std::vector<std::string>& alsoOn) {
    std::set<std::string> on, off;
    for (const auto& pack : listed) {
        for (const auto& name : OwnedFolders(modsDir, pack.name)) on.insert(Lower(name));
    }
    for (const auto& name : alsoOn) on.insert(Lower(name));  // the folders of the index just synced, record or not
    std::error_code ec;
    for (std::filesystem::directory_iterator it(modsDir / ".modloader", ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != L".folders") continue;
        const std::string packName = Narrow(it->path().stem().wstring());
        if (std::any_of(listed.begin(), listed.end(), [&](const Pack& pack) { return pack.name == packName; })) continue;
        std::string names;
        for (const auto& name : OwnedFolders(modsDir, packName)) {
            if (on.count(Lower(name)) == 0 && off.insert(Lower(name)).second) names += (names.empty() ? "" : ", ") + name;
        }
        if (!names.empty()) {
            if (names.size() > 600) names = names.substr(0, 600) + "...";
            Log::Message(Log::Level::Info, "Download", "Pack %s is not on this server; its mods are left out: %s", packName.c_str(), names.c_str());
        }
    }
    SetModFoldersOff(std::vector<std::string>(off.begin(), off.end()));
    SetServerPackFolders(std::vector<std::string>(on.begin(), on.end()));
}

// ---------------------------------------------------------------------------------------------------------------
// File-by-file updates. A server with an index.txt lists every file of its mod by SHA-256, size and path, and serves
// each content at /modloader/objects/<sha256>. Only the files whose content differs from the PC's are downloaded,
// and files of the mod's folders that the index no longer lists are deleted, so the folders end up exactly as the
// server has them. A first install takes the whole mod in one archive (the "seed") and then mends what changed since.
// ---------------------------------------------------------------------------------------------------------------

struct IndexFile {
    std::string sha;        // 64 lowercase hex digits
    uint64_t size = 0;
    std::string path;       // below the mods folder, with forward slashes
};

struct Index {
    std::string pack;
    int release = 0;
    std::string seedFile;
    uint64_t seedSize = 0;
    int seedShare = 50;     // the seed is taken when more than this % of its size would be downloaded file by file
    std::vector<std::string> replaces;
    std::vector<IndexFile> files;
    std::vector<std::string> folders;   // the top folders the files are in: the mod's own
};

bool IsSha(const std::string& text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// A path from the server may only name a file inside a folder of the mods folder: no drive, no root, no "..", no
// loader folder (a leading dot), nothing Windows would read differently from what it says.
bool SafePath(const std::string& path) {
    if (path.empty() || path.size() > 400 || path.find_first_of("\\:*?\"<>|") != std::string::npos) return false;
    if (std::any_of(path.begin(), path.end(), [](char c) { return static_cast<unsigned char>(c) < 32; })) return false;
    size_t start = 0;
    int parts = 0;
    for (;;) {
        const size_t slash = path.find('/', start);
        const std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ') return false;
        if (parts == 0 && !OwnableName(part)) return false;
        ++parts;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (parts < 2) return false;
    return !(path.size() >= 7 && path.compare(path.size() - 7, 7, ".mlpart") == 0);
}

bool ParseIndex(const std::string& text, Index& index) {
    std::istringstream stream(text);
    std::string line;
    bool header = false;
    std::set<std::string> seen, folders;
    size_t refused = 0;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (!header) {
            if (line != "index 1") {
                Log::Message(Log::Level::Warn, "Sync", "The server's index.txt is of a kind this loader does not know (\"%s\")", line.substr(0, 60).c_str());
                return false;
            }
            header = true;
            continue;
        }
        if (line.compare(0, 2, "f ") == 0) {
            // f <sha256> <size> <path, which may hold spaces>
            const size_t a = line.find(' ', 2);
            const size_t b = a == std::string::npos ? a : line.find(' ', a + 1);
            if (b == std::string::npos) { ++refused; continue; }
            IndexFile file;
            file.sha = line.substr(2, a - 2);
            file.size = _strtoui64(line.substr(a + 1, b - a - 1).c_str(), nullptr, 10);
            file.path = line.substr(b + 1);
            if (!IsSha(file.sha) || !SafePath(file.path) || !seen.insert(Lower(file.path)).second) { ++refused; continue; }
            const std::string top = file.path.substr(0, file.path.find('/'));
            if (folders.insert(Lower(top)).second) index.folders.push_back(top);
            index.files.push_back(std::move(file));
        } else if (line.compare(0, 5, "pack ") == 0) {
            char name[128]{};
            if (std::sscanf(line.c_str() + 5, "%127s %d", name, &index.release) == 2 && OwnableName(name)) index.pack = name;
        } else if (line.compare(0, 5, "seed ") == 0) {
            char file[260]{};
            int seedRelease = 0, share = 50;
            if (std::sscanf(line.c_str() + 5, "%259s %llu %d %d", file, &index.seedSize, &seedRelease, &share) >= 2 &&
                file[0] != '.' && std::strpbrk(file, "/\\:") == nullptr &&
                (Lower(file).ends_with(".zip") || Lower(file).ends_with(".tar.gz"))) {
                index.seedFile = file;
                index.seedShare = std::clamp(share, 0, 100);
            }
        } else if (line.compare(0, 9, "replaces ") == 0) {
            const std::string name = line.substr(9);
            if (OwnableName(name)) index.replaces.push_back(name);
        }
    }
    if (refused > 0) Log::Message(Log::Level::Warn, "Sync", "%zu line(s) of the index were refused (a bad hash or path, or a path twice)", refused);
    if (index.pack.empty()) {
        Log::Message(Log::Level::Warn, "Sync", "The server's index.txt names no pack");
        return false;
    }
    return true;
}

// A local list: the mods of the player's own local server, by folder, as they are in this PC's mods folder.
//   local 1
//   m <folder>        a mod folder to turn on (only these are on)
// Nothing is downloaded and nothing in the folders is changed: the local server runs from the same folder (and
// needs the server/ parts a download would remove).
bool ParseLocalList(const std::string& text, std::vector<std::string>& folders) {
    std::istringstream stream(text);
    std::string line;
    bool header = false;
    std::set<std::string> seen;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (!header) {
            if (line != "local 1") return false;
            header = true;
            continue;
        }
        if (line.compare(0, 2, "m ") == 0) {
            const std::string name = line.substr(2);
            if (OwnableName(name) && seen.insert(Lower(name)).second) folders.push_back(name);
        }
    }
    return header;
}

bool IsLocalList(const std::string& text) {
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        return line == "local 1";
    }
    return false;
}

// A server on this PC: only such a server may send a local list (a list that names folders, not files, would let a
// server elsewhere turn on whatever a player happens to have installed).
bool IsThisPc(const UrlParts& url) {
    return _wcsicmp(url.host.c_str(), L"127.0.0.1") == 0 || _wcsicmp(url.host.c_str(), L"localhost") == 0 ||
           _wcsicmp(url.host.c_str(), L"::1") == 0 || _wcsicmp(url.host.c_str(), L"[::1]") == 0;
}

// SHA-256 with Windows' own CNG. The algorithm is opened once; every hash is a fresh object.
class Sha256 {
public:
    Sha256() {
        static BCRYPT_ALG_HANDLE algorithm = [] {
            BCRYPT_ALG_HANDLE handle = nullptr;
            if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) handle = nullptr;
            return handle;
        }();
        if (algorithm && BCryptCreateHash(algorithm, &hash_, nullptr, 0, nullptr, 0, 0) != 0) hash_ = nullptr;
    }
    ~Sha256() { if (hash_) BCryptDestroyHash(hash_); }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    bool Ok() const { return hash_ != nullptr; }
    void Add(const void* data, size_t size) { if (hash_) BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), 0); }
    std::string Hex() {
        UCHAR digest[32]{};
        if (!hash_ || BCryptFinishHash(hash_, digest, sizeof(digest), 0) != 0) return {};
        static const char* digits = "0123456789abcdef";
        std::string out(64, '0');
        for (int i = 0; i < 32; ++i) { out[i * 2] = digits[digest[i] >> 4]; out[i * 2 + 1] = digits[digest[i] & 15]; }
        return out;
    }
private:
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

// The SHA-256 of a file on disk; empty if it cannot be read. `onBytes` hears of every block read.
std::string HashFile(const std::filesystem::path& path, const std::function<void(uint64_t)>& onBytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    Sha256 hash;
    static std::vector<char> buffer(1 << 20);     // the worker thread alone hashes
    bool ok = hash.Ok();
    for (DWORD read = 0; ok;) {
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) { ok = false; break; }
        if (read == 0) break;
        hash.Add(buffer.data(), read);
        if (onBytes) onBytes(read);
    }
    CloseHandle(file);
    return ok ? hash.Hex() : std::string{};
}

// What the PC had after the last sync, per file: so a file whose size and time have not moved since is known
// without reading it again. Only ever a shortcut: a file that does not match it is hashed.
struct Known {
    std::string sha;
    uint64_t size = 0;
    int64_t time = 0;
};

std::map<std::string, Known> ReadKnown(const std::filesystem::path& modsDir, const std::string& pack) {
    std::map<std::string, Known> known;
    std::ifstream in(modsDir / ".modloader" / (pack + ".files"));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // <sha256> <size> <time> <path>
        const size_t a = line.find(' '), b = a == std::string::npos ? a : line.find(' ', a + 1);
        const size_t c = b == std::string::npos ? b : line.find(' ', b + 1);
        if (c == std::string::npos) continue;
        Known entry{line.substr(0, a), _strtoui64(line.substr(a + 1, b - a - 1).c_str(), nullptr, 10),
                    _strtoi64(line.substr(b + 1, c - b - 1).c_str(), nullptr, 10)};
        if (IsSha(entry.sha)) known[Lower(line.substr(c + 1))] = entry;
    }
    return known;
}

void WriteKnown(const std::filesystem::path& modsDir, const std::string& pack, const std::vector<IndexFile>& files,
                const std::map<std::string, Known>& known) {
    const auto target = modsDir / ".modloader" / (pack + ".files");
    std::error_code made;
    std::filesystem::create_directories(target.parent_path(), made);  // a first install has no .modloader yet
    auto temp = target;
    temp += L".tmp";
    {
        std::ofstream out(temp, std::ios::trunc | std::ios::binary);
        for (const auto& file : files) {
            const auto it = known.find(Lower(file.path));
            if (it == known.end() || it->second.sha != file.sha) continue;
            out << it->second.sha << ' ' << it->second.size << ' ' << it->second.time << ' ' << file.path << '\n';
        }
        if (!out) return;
    }
    MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// A file as found on the disk.
struct OnDisk {
    std::filesystem::path path;
    uint64_t size = 0;
    int64_t time = 0;
};

// Every file in the mod's folders, by its lowercased path below the mods folder.
std::map<std::string, OnDisk> Survey(const std::filesystem::path& modsDir, const std::vector<std::string>& folders) {
    std::map<std::string, OnDisk> found;
    for (const auto& folder : folders) {
        std::error_code ec;
        const auto base = modsDir / Widen(folder);
        if (!std::filesystem::is_directory(base, ec)) continue;
        for (std::filesystem::recursive_directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fileError;
            if (!it->is_regular_file(fileError)) continue;
            OnDisk entry{it->path(), it->file_size(fileError), 0};
            if (fileError) continue;
            entry.time = it->last_write_time(fileError).time_since_epoch().count();
            const std::string relative = Narrow(std::filesystem::path(it->path()).lexically_relative(modsDir).generic_wstring());
            found[Lower(relative)] = entry;
        }
    }
    return found;
}

int64_t WriteTime(const std::filesystem::path& path) {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(path, ec);
    return ec ? 0 : time.time_since_epoch().count();
}

std::string Megabytes(uint64_t bytes) {
    char text[32];
    snprintf(text, sizeof(text), bytes < 10 * 1048576ull ? "%.1f MB" : "%.0f MB", bytes / 1048576.0);
    return text;
}

// Compares the index with the disk. Returns the files that must be downloaded; `known` is brought up to date for
// every file found to match. Files of unknown content are hashed, with the banner showing how far that is.
std::vector<const IndexFile*> FilesToFetch(const Index& index, const std::map<std::string, OnDisk>& disk, std::map<std::string, Known>& known) {
    std::vector<const IndexFile*> fetch, check;
    uint64_t checkBytes = 0;
    for (const auto& file : index.files) {
        const auto there = disk.find(Lower(file.path));
        if (there == disk.end() || there->second.size != file.size) { fetch.push_back(&file); continue; }
        const auto it = known.find(Lower(file.path));
        if (it != known.end() && it->second.sha == file.sha && it->second.size == there->second.size && it->second.time == there->second.time) continue;
        check.push_back(&file);
        checkBytes += file.size;
    }
    if (check.empty()) return fetch;

    Log::Message(Log::Level::Info, "Sync", "Checking %zu file(s) (%s) whose content is not known yet", check.size(), Megabytes(checkBytes).c_str());
    g_progress.Create();
    uint64_t done = 0;
    ULONGLONG lastShown = 0;
    size_t count = 0, matched = 0;
    for (const IndexFile* file : check) {
        ++count;
        const auto& there = disk.at(Lower(file->path));
        const std::string sha = HashFile(there.path, [&](uint64_t bytes) {
            done += bytes;
            const ULONGLONG now = GetTickCount64();
            if (now - lastShown < 100) return;
            lastShown = now;
            char text[256];
            snprintf(text, sizeof(text), "Checking the mod files  \xC2\xB7  %zu of %zu", count, check.size());
            g_progress.SetStatus(text);
            g_progress.SetProgress(checkBytes ? done * 100.0 / checkBytes : -1.0);
        });
        if (sha == file->sha) {
            known[Lower(file->path)] = Known{sha, there.size, there.time};
            ++matched;
        } else {
            fetch.push_back(file);
        }
    }
    Log::Message(Log::Level::Info, "Sync", "%zu of them match the server's, %zu differ", matched, check.size() - matched);
    return fetch;
}

// One connection to the server for all the files of a sync: a fresh TLS handshake for each of hundreds of small
// files would take longer than the files themselves.
class Fetcher {
public:
    explicit Fetcher(const UrlParts& url) : url_(url) {}
    ~Fetcher() { Close(); }

    // Downloads `path` into `dest` (through a .mlpart beside it) and keeps it only if it is `size` bytes whose SHA-256
    // is `sha`. `onBytes` hears of every block that arrives.
    bool Get(const std::wstring& path, const std::filesystem::path& dest, uint64_t size, const std::string& sha,
             const std::function<void(uint64_t)>& onBytes, Problem& problem) {
        problem = Problem{};
        if (!Open(problem)) return false;
        const DWORD flags = url_.https ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET req = WinHttpOpenRequest(conn_, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!req) { problem = {Failure::NoAnswer, GetLastError()}; Close(); return false; }
        if (url_.https) {
            DWORD opts = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                         SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
            WinHttpSetOption(req, WINHTTP_OPTION_SECURITY_FLAGS, &opts, sizeof(opts));
        }
        if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(req, nullptr)) {
            problem = {Failure::NoAnswer, GetLastError()};
            WinHttpCloseHandle(req);
            Close();
            return false;
        }
        DWORD status = 0, statusSize = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &statusSize, nullptr);
        if (status != 200) {
            problem = {Failure::HttpStatus, status};
            WinHttpCloseHandle(req);
            return false;
        }

        std::error_code ec;
        std::filesystem::create_directories(dest.parent_path(), ec);
        auto part = dest;
        part += L".mlpart";
        HANDLE file = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            problem = {Failure::CannotCreate, GetLastError()};
            WinHttpCloseHandle(req);
            return false;
        }
        Sha256 hash;
        static char buf[65536];     // the worker thread alone downloads
        uint64_t total = 0;
        bool ok = true;
        for (;;) {
            DWORD read = 0;
            if (!WinHttpReadData(req, buf, sizeof(buf), &read)) { problem = {Failure::Dropped, GetLastError(), total, size}; ok = false; break; }
            if (read == 0) break;
            DWORD written = 0;
            if (!WriteFile(file, buf, read, &written, nullptr) || written != read) { problem = {Failure::CannotWrite, GetLastError()}; ok = false; break; }
            hash.Add(buf, read);
            total += read;
            if (onBytes) onBytes(read);
        }
        CloseHandle(file);
        WinHttpCloseHandle(req);
        if (!ok && problem.kind == Failure::Dropped) Close();
        if (ok && total != size) { problem = {Failure::Dropped, 0, total, size}; ok = false; }
        if (ok && hash.Hex() != sha) {
            // Whole but not what the index says: the server's files and its index disagree, or the line mangled it.
            problem = {Failure::Dropped, 0, total, size};
            Log::Message(Log::Level::Warn, "Sync", "%s arrived with another SHA-256 than the index gives", Narrow(dest.filename().wstring()).c_str());
            ok = false;
        }
        if (ok && !MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            // A read-only copy of the file stands in the way.
            SetFileAttributesW(dest.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) { problem = {Failure::CannotCreate, GetLastError()}; ok = false; }
        }
        if (!ok) std::filesystem::remove(part, ec);
        return ok;
    }

private:
    bool Open(Problem& problem) {
        if (conn_) return true;
        session_ = WinHttpOpen(L"XDefiantModLoader/1.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session_) { problem = {Failure::NoAnswer, GetLastError()}; return false; }
        WinHttpSetTimeouts(session_, 10000, 10000, 30000, 60000);
        conn_ = WinHttpConnect(session_, url_.host.c_str(), url_.port, 0);
        if (!conn_) { problem = {Failure::NoAnswer, GetLastError()}; Close(); return false; }
        return true;
    }
    void Close() {
        if (conn_) WinHttpCloseHandle(conn_);
        if (session_) WinHttpCloseHandle(session_);
        conn_ = session_ = nullptr;
    }

    UrlParts url_;
    HINTERNET session_ = nullptr;
    HINTERNET conn_ = nullptr;
};

std::wstring ServerPath(const UrlParts& url, const std::string& below) {
    std::wstring path = url.path;
    if (!path.empty() && path.back() == L'/') path.pop_back();
    return path + L"/modloader/" + Widen(below);
}

// Asks the player what to do about `problem`. True for Retry; Quit ends the game here; false is Continue.
bool AskRetry(const Problem& problem, const Pack& what, const std::filesystem::path& modsDir) {
    const Explanation why = Explain(problem, what, modsDir);
    Log::Message(Log::Level::Warn, "Sync", "Shown to the player: %s %s", why.headline.c_str(), why.help.c_str());
    const ProgressWindow::Choice choice = g_progress.ShowError(why.headline.c_str(), why.help.c_str(), why.detail.c_str());
    if (choice == ProgressWindow::Choice::Retry) {
        Log::Message(Log::Level::Info, "Sync", "The player chose to retry");
        return true;
    }
    if (choice == ProgressWindow::Choice::Quit) {
        Log::Message(Log::Level::Info, "Sync", "The player chose to quit the game");
        g_progress.Close();
        TerminateProcess(GetCurrentProcess(), 0);
    }
    Log::Message(Log::Level::Warn, "Sync", "The player chose to go on without the rest of the update");
    return false;
}

// A first install, or one far behind: the whole mod as one archive is quicker than thousands of single files.
// Unpacked over the mod's folders; what changed since the archive was made is mended file by file afterwards.
// False if the player gave up on it (the sync then goes on file by file).
bool TakeSeed(const UrlParts& url, const Index& index, const std::filesystem::path& modsDir) {
    const auto archive = modsDir / ".modloader" / Widen(index.seedFile);
    const Pack what{index.pack, index.release, index.seedFile, index.seedSize};
    std::error_code ec;
    std::filesystem::create_directories(archive.parent_path(), ec);
    bool downloaded = false, unpackFailed = false;
    for (;;) {
        Problem problem;
        g_progress.Create();
        if (!downloaded) {
            g_progress.SetProgress(0.0);
            g_progress.SetStatus((index.seedFile + "  \xC2\xB7  connecting...").c_str());
            Log::Message(Log::Level::Info, "Sync", "Downloading the whole mod as %s (%s)", index.seedFile.c_str(), Megabytes(index.seedSize).c_str());
            downloaded = HttpDownloadFile(url, ServerPath(url, index.seedFile), archive.wstring(), index.seedSize, index.seedFile, problem);
            if (!downloaded) std::filesystem::remove(archive, ec);
        }
        if (downloaded) {
            g_progress.SetProgress(-1.0);
            g_progress.SetStatus((index.seedFile + "  \xC2\xB7  unpacking...").c_str());
            std::vector<std::string> folders;
            if (ExtractArchive(archive, modsDir, problem, folders)) {
                std::filesystem::remove(archive, ec);
                Log::Message(Log::Level::Info, "Sync", "%s unpacked", index.seedFile.c_str());
                return true;
            }
            if (unpackFailed) { std::filesystem::remove(archive, ec); downloaded = false; }
            unpackFailed = !unpackFailed;
        }
        if (!AskRetry(problem, what, modsDir)) {
            std::filesystem::remove(archive, ec);
            return false;
        }
    }
}

// Files the mod has moved (a new layout, folders folded into one): content this PC holds already, at a path of the
// mod's that the index no longer has or at another listed path, is linked to the new path instead of downloaded. Only
// files whose content is known from the record of the last sync (unchanged since) are taken, so nothing is hashed.
// `dropped`: the mod's folders of the last sync that the index does not list. Returns the bytes saved.
uint64_t ReuseMoved(const Index& index, const std::filesystem::path& modsDir, const std::vector<std::string>& dropped,
                    std::vector<const IndexFile*>& fetch, std::map<std::string, Known>& known, std::map<std::string, OnDisk>& disk) {
    if (fetch.empty() || known.empty()) return 0;
    std::set<std::string> wanted;
    for (const IndexFile* file : fetch) wanted.insert(Lower(file->path));
    auto old = Survey(modsDir, dropped);
    old.insert(disk.begin(), disk.end());
    std::map<std::string, const OnDisk*> bySha;
    for (const auto& [key, entry] : old) {
        if (wanted.count(key)) continue;        // to be replaced itself
        const auto it = known.find(key);
        if (it == known.end() || it->second.size != entry.size || it->second.time != entry.time) continue;
        bySha.emplace(it->second.sha, &entry);
    }
    uint64_t saved = 0;
    size_t linked = 0;
    std::vector<const IndexFile*> still;
    for (const IndexFile* file : fetch) {
        const auto source = bySha.find(file->sha);
        if (source == bySha.end() || source->second->size != file->size) { still.push_back(file); continue; }
        const auto dest = modsDir / std::filesystem::path(Widen(file->path)).make_preferred();
        std::error_code ec;
        std::filesystem::create_directories(dest.parent_path(), ec);
        SetFileAttributesW(dest.c_str(), FILE_ATTRIBUTE_NORMAL);
        std::filesystem::remove(dest, ec);
        // A hard link costs no room and no time; a copy where the disk cannot link.
        if (!CreateHardLinkW(dest.c_str(), source->second->path.c_str(), nullptr) &&
            !CopyFileW(source->second->path.c_str(), dest.c_str(), FALSE)) {
            still.push_back(file);
            continue;
        }
        const int64_t time = WriteTime(dest);
        known[Lower(file->path)] = Known{file->sha, file->size, time};
        disk[Lower(file->path)] = OnDisk{dest, file->size, time};
        saved += file->size;
        ++linked;
    }
    if (linked) Log::Message(Log::Level::Info, "Sync", "%zu file(s), %s, moved within the mod: taken from this PC, not downloaded",
                             linked, Megabytes(saved).c_str());
    fetch = std::move(still);
    return saved;
}

// Deletes what the mod's folders hold beyond the index (files the server dropped, half downloads), and what the
// packs this one replaces left behind outside them. Then the folders left empty.
void Prune(const Index& index, const std::filesystem::path& modsDir, const std::map<std::string, OnDisk>& disk) {
    std::set<std::string> listed;
    for (const auto& file : index.files) listed.insert(Lower(file.path));
    std::error_code ec;
    size_t removed = 0;
    for (const auto& [key, entry] : disk) {
        if (listed.count(key)) continue;
        SetFileAttributesW(entry.path.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (std::filesystem::remove(entry.path, ec)) ++removed;
    }
    if (removed) Log::Message(Log::Level::Info, "Sync", "Removed %zu file(s) the server's mod no longer has", removed);

    std::set<std::string> ours;
    for (const auto& folder : index.folders) ours.insert(Lower(folder));
    for (const auto& old : index.replaces) {
        if (old == index.pack) continue;
        std::string gone;
        for (const auto& folder : OwnedFolders(modsDir, old)) {
            if (ours.count(Lower(folder))) continue;
            std::filesystem::remove_all(modsDir / Widen(folder), ec);
            gone += (gone.empty() ? "" : ", ") + folder;
        }
        const bool had = std::filesystem::exists(modsDir / ".modloader" / (old + ".version"), ec) ||
                         std::filesystem::exists(modsDir / ".modloader" / (old + ".folders"), ec);
        std::filesystem::remove(modsDir / ".modloader" / (old + ".version"), ec);
        std::filesystem::remove(modsDir / ".modloader" / (old + ".folders"), ec);
        if (had) Log::Message(Log::Level::Info, "Sync", "Pack %s is replaced by %s%s%s", old.c_str(), index.pack.c_str(),
                              gone.empty() ? "" : "; removed its folders ", gone.c_str());
    }

    // Deepest first, so that a folder emptied by its children's removal goes too.
    for (const auto& folder : index.folders) {
        std::vector<std::filesystem::path> dirs;
        for (std::filesystem::recursive_directory_iterator it(modsDir / Widen(folder), ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code dirError;
            if (it->is_directory(dirError)) dirs.push_back(it->path());
        }
        ec.clear();
        std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) { return a.native().size() > b.native().size(); });
        for (const auto& dir : dirs) {
            std::error_code dirError;
            if (std::filesystem::is_empty(dir, dirError)) std::filesystem::remove(dir, dirError);
        }
    }
}

// Brings the mod's folders to the server's index. Returns when they match it, or when the player has chosen to go
// on without the rest.
void SyncIndex(const UrlParts& url, const Index& index, const std::filesystem::path& modsDir) {
    uint64_t total = 0;
    for (const auto& file : index.files) total += file.size;
    Log::Message(Log::Level::Info, "Sync", "The server's mod is %s release %d: %zu files in %zu folders, %s",
                 index.pack.c_str(), index.release, index.files.size(), index.folders.size(), Megabytes(total).c_str());

    std::map<std::string, Known> known = ReadKnown(modsDir, index.pack);
    auto disk = Survey(modsDir, index.folders);
    auto fetch = FilesToFetch(index, disk, known);
    // The mod's folders of the last sync that it no longer has: their files may have moved into the new ones.
    std::vector<std::string> dropped;
    {
        std::set<std::string> now;
        for (const auto& folder : index.folders) now.insert(Lower(folder));
        for (const auto& folder : OwnedFolders(modsDir, index.pack)) {
            if (!now.count(Lower(folder))) dropped.push_back(folder);
        }
    }
    ReuseMoved(index, modsDir, dropped, fetch, known, disk);
    uint64_t fetchBytes = 0;
    for (const IndexFile* file : fetch) fetchBytes += file->size;

    if (!index.seedFile.empty() && index.seedSize > 0 && fetchBytes > index.seedSize * index.seedShare / 100) {
        Log::Message(Log::Level::Info, "Sync", "%zu file(s), %s, to fetch: taking the whole mod in one archive instead",
                     fetch.size(), Megabytes(fetchBytes).c_str());
        if (TakeSeed(url, index, modsDir)) {
            disk = Survey(modsDir, index.folders);
            fetch = FilesToFetch(index, disk, known);
            fetchBytes = 0;
            for (const IndexFile* file : fetch) fetchBytes += file->size;
        }
    }

    bool complete = true;
    if (!fetch.empty()) {
        Log::Message(Log::Level::Info, "Sync", "Downloading %zu changed file(s), %s", fetch.size(), Megabytes(fetchBytes).c_str());
        Fetcher fetcher(url);
        g_progress.Create();
        for (;;) {
            const uint64_t room = FreeBytes(modsDir);
            if (room == UINT64_MAX || room >= fetchBytes) break;
            Log::Message(Log::Level::Warn, "Sync", "Not enough disk space for the update: %llu bytes free, %llu needed", room, fetchBytes);
            if (!AskRetry(Problem{Failure::NoRoom, 0, room, fetchBytes}, Pack{index.pack, index.release, "update", fetchBytes}, modsDir)) {
                complete = false;
                break;
            }
            g_progress.Create();
        }
        uint64_t done = 0;
        ULONGLONG lastShown = 0;
        for (size_t i = 0; i < fetch.size() && complete; ++i) {
            const IndexFile& file = *fetch[i];
            const auto dest = modsDir / std::filesystem::path(Widen(file.path)).make_preferred();
            const uint64_t before = done;
            for (;;) {
                Problem problem;
                if (fetcher.Get(ServerPath(url, "objects/" + file.sha), dest, file.size, file.sha, [&](uint64_t bytes) {
                               done += bytes;
                               const ULONGLONG now = GetTickCount64();
                               if (now - lastShown < 100) return;
                               lastShown = now;
                               char text[256];
                               snprintf(text, sizeof(text), "Updating the mods  \xC2\xB7  file %zu of %zu  \xC2\xB7  %s of %s",
                                        i + 1, fetch.size(), Megabytes(done).c_str(), Megabytes(fetchBytes).c_str());
                               g_progress.SetStatus(text);
                               g_progress.SetProgress(fetchBytes ? done * 100.0 / fetchBytes : -1.0);
                           }, problem)) {
                    known[Lower(file.path)] = Known{file.sha, file.size, WriteTime(dest)};
                    disk[Lower(file.path)] = OnDisk{dest, file.size, 0};
                    break;
                }
                done = before;
                Log::Message(Log::Level::Warn, "Sync", "Could not download %s", file.path.c_str());
                const std::string shortName = file.path.substr(file.path.rfind('/') + 1);
                if (!AskRetry(problem, Pack{index.pack, index.release, shortName, file.size}, modsDir)) { complete = false; break; }
                g_progress.Create();
            }
        }
    }

    // The half downloads (.mlpart) and the files the index no longer lists; their list was taken before the
    // downloads, which only ever add listed files.
    Prune(index, modsDir, disk);
    // The folders the mod no longer has go, once what moved out of them is in place (they came with it: the record
    // of the last sync names them).
    if (complete && !dropped.empty()) {
        std::string gone;
        for (const auto& folder : dropped) {
            std::error_code ec;
            std::filesystem::remove_all(modsDir / Widen(folder), ec);
            gone += (gone.empty() ? "" : ", ") + folder;
        }
        Log::Message(Log::Level::Info, "Sync", "Removed %zu folder(s) the server's mod no longer has: %s", dropped.size(), gone.c_str());
    }
    WriteKnown(modsDir, index.pack, index.files, known);
    std::vector<std::string> folders = index.folders;
    // Not done: the folders it no longer has stay in the record, so that the next sync still takes from them.
    if (!complete) folders.insert(folders.end(), dropped.begin(), dropped.end());
    RecordFolders(modsDir, index.pack, folders);
    if (complete) {
        RecordVersion(modsDir, index.pack, index.release);
        Log::Message(Log::Level::Info, "Sync", fetch.empty() ? "%s release %d: up to date" : "%s release %d: installed",
                     index.pack.c_str(), index.release);
    }
}

// Fetches one list from the server (index.txt or manifest.txt): Found, Absent (the server has none) or, if the
// server cannot be asked and the player chose to go on without it, Failed. Quit ends the game here.
Listing FetchList(const UrlParts& url, const std::wstring& path, const char* what, std::string& body) {
    for (int attempt = 1;; ++attempt) {
        Problem problem;
        const Listing listing = HttpGet(url, path, body, problem);
        if (listing != Listing::Failed) return listing;
        if (problem.kind == Failure::HttpStatus) {
            Log::Message(Log::Level::Warn, "Download", "The server could not give its %s: HTTP %lu (attempt %d)", what, problem.code, attempt);
        } else {
            Log::Message(Log::Level::Warn, "Download", "The server could not be reached for its %s: Windows error %lu (attempt %d)", what, problem.code, attempt);
        }
        if (attempt == 1) {
            Sleep(1500);
            continue;
        }
        const Explanation why = ExplainListing(problem);
        Log::Message(Log::Level::Warn, "Download", "Shown to the player: %s %s", why.headline.c_str(), why.help.c_str());
        const ProgressWindow::Choice choice = g_progress.ShowError(why.headline.c_str(), why.help.c_str(), why.detail.c_str());
        if (choice == ProgressWindow::Choice::Retry) {
            Log::Message(Log::Level::Info, "Download", "The player chose to retry");
            g_progress.SetProgress(-1.0);
            g_progress.SetStatus("Checking the server for mods...");
            continue;
        }
        if (choice == ProgressWindow::Choice::Quit) {
            Log::Message(Log::Level::Info, "Download", "The player chose to quit the game");
            g_progress.Close();
            TerminateProcess(GetCurrentProcess(), 0);
        }
        return Listing::Failed;
    }
}

}

bool DownloadMods(const char* server_url) {
    if (!server_url || server_url[0] == '\0') {
        Log::Message(Log::Level::Info, "Download", "No server URL; mods disabled");
        return false;
    }

    const auto gameDir = GameDirectory();
    if (gameDir.empty()) return false;
    const auto modsDir = gameDir / L"mods";

    UrlParts url;
    if (!ParseUrl(server_url, url)) {
        Log::Message(Log::Level::Warn, "Download", "Could not parse server URL: %s; mods disabled", server_url);
        return false;
    }

    Log::Message(Log::Level::Info, "Download", "Checking mods on %s ...", server_url);

    // "No list" and "no answer" are different things. A server without a list is a server without mods. A server that
    // does not answer is asked once more, and then the player is: going on in silence would put the plain game on
    // what may well be a modded server.
    //
    // A server with an index.txt is kept up to date file by file; one with only a manifest.txt, pack by pack.
    {
        std::string indexText;
        Listing listing;
        {
            ProgressCloser closer;
            listing = FetchList(url, ServerPath(url, "index.txt"), "mod index", indexText);
        }
        if (listing == Listing::Failed) {
            Log::Message(Log::Level::Warn, "Download", "The player chose to go on without the server's mod list; mods disabled (vanilla game)");
            return false;
        }
        if (listing == Listing::Found && IsLocalList(indexText)) {
            if (!IsThisPc(url)) {
                Log::Message(Log::Level::Warn, "Sync", "The server sent a local list, which only a server on this PC may send; mods disabled (vanilla game)");
                return false;
            }
            std::vector<std::string> named, on;
            ParseLocalList(indexText, named);
            std::error_code ec;
            for (const auto& name : named) {
                if (std::filesystem::is_directory(modsDir / Widen(name), ec)) on.push_back(name);
                else Log::Message(Log::Level::Warn, "Sync", "The local list names %s, which is not in the mods folder", name.c_str());
            }
            Log::Message(Log::Level::Info, "Sync", "This is a local server: its local list turns on %zu mod folder(s), as they are in the mods folder", on.size());
            SetModFoldersOff({});
            SetServerPackFolders(on);
            return true;
        }
        if (listing == Listing::Found) {
            Index index;
            if (!ParseIndex(indexText, index)) {
                Log::Message(Log::Level::Warn, "Sync", "The server's mod index could not be read; mods disabled (vanilla game)");
                return false;
            }
            DownloadLock lock;
            ProgressCloser closer;
            if (!lock.TryAcquire()) {
                Log::Message(Log::Level::Info, "Sync", "Another copy of the game is updating the mods; waiting for it");
                g_progress.Create();
                g_progress.SetProgress(-1.0);
                g_progress.SetStatus("Another copy of the game is updating the mods...");
                lock.Acquire();
            }
            SyncIndex(url, index, modsDir);
            LeaveOutOtherPacks(modsDir, {Pack{index.pack, index.release, "index.txt", 0}}, index.folders);
            g_progress.Close();
            return true;
        }
    }

    std::string manifest;
    {
        ProgressCloser closer;
        const Listing listing = FetchList(url, ServerPath(url, "manifest.txt"), "mod list", manifest);
        if (listing == Listing::Absent) {
            Log::Message(Log::Level::Info, "Download", "This server has no mod list; mods disabled (vanilla game)");
            return false;
        }
        if (listing == Listing::Failed) {
            Log::Message(Log::Level::Warn, "Download", "The player chose to go on without the server's mod list; mods disabled (vanilla game)");
            return false;
        }
    }

    const auto packs = ParseManifest(manifest);
    if (packs.empty()) {
        Log::Message(Log::Level::Info, "Download", "Manifest is empty; mods disabled (vanilla game)");
        return false;
    }

    Log::Message(Log::Level::Info, "Download", "Manifest lists %zu mod pack(s)", packs.size());

    // Declared in this order: on every way out the banner is taken down first, then the lock is let go.
    DownloadLock lock;
    ProgressCloser closer;
    if (!lock.TryAcquire()) {
        Log::Message(Log::Level::Info, "Download", "Another copy of the game is downloading mods; waiting for it");
        g_progress.Create();
        g_progress.SetProgress(-1.0);
        g_progress.SetStatus("Another copy of the game is downloading the mods...");
        lock.Acquire();
    }

    // Packs lie over one another in the order of the list (a later pack's files replace an earlier one's). So once a
    // pack has been unpacked, every pack after it in the list is unpacked again, up to date or not.
    bool anyDownloaded = false;
    for (const auto& pack : packs) {
        const int local = LocalVersion(modsDir, pack.name);
        if (local >= pack.version && !anyDownloaded) {
            Log::Message(Log::Level::Info, "Download", "%s is up to date (v%d)", pack.name.c_str(), local);
            continue;
        }
        bool unpackFailed = false;

        std::wstring dlPath = url.path;
        if (!dlPath.empty() && dlPath.back() == L'/') dlPath.pop_back();
        dlPath += L"/modloader/" + Widen(pack.filename);

        const auto tempZip = gameDir / L"mods" / L".modloader" / Widen(pack.filename);
        std::error_code ec;
        std::filesystem::create_directories(tempZip.parent_path(), ec);

        // Until the pack is in, or the player has had enough of it. A pack that arrived whole but would not unpack is
        // kept for one more go at unpacking (the usual cause, a full disk, is mended without a new download).
        bool downloaded = false;
        for (;;) {
            char msg[512];
            Problem problem;
            g_progress.Create();
            if (!downloaded) {
                g_progress.SetProgress(0.0);
                snprintf(msg, sizeof(msg), "%s  \xC2\xB7  connecting...", pack.filename.c_str());
                g_progress.SetStatus(msg);
                snprintf(msg, sizeof(msg), "Downloading %s v%d (%.0f MB)...", pack.name.c_str(), pack.version, pack.size / 1048576.0);
                Log::Message(Log::Level::Info, "Download", "%s", msg);
                downloaded = HttpDownloadFile(url, dlPath, tempZip.wstring(), pack.size, pack.filename, problem);
                if (!downloaded) {
                    Log::Message(Log::Level::Warn, "Download", "Failed to download %s", pack.name.c_str());
                    std::filesystem::remove(tempZip, ec);
                }
            } else {
                Log::Message(Log::Level::Info, "Download", "Unpacking the %s already downloaded once more", pack.filename.c_str());
            }

            if (downloaded) {
                // tar gives no measure of how far it is, so the bar sweeps while it works.
                g_progress.SetProgress(-1.0);
                snprintf(msg, sizeof(msg), "%s  \xC2\xB7  unpacking...", pack.filename.c_str());
                g_progress.SetStatus(msg);
                Log::Message(Log::Level::Info, "Download", "Extracting %s...", pack.name.c_str());
                // What the version before this one put there goes first: a file the new version no longer has must
                // not stay behind and keep being loaded.
                for (const auto& name : OwnedFolders(modsDir, pack.name)) std::filesystem::remove_all(modsDir / Widen(name), ec);
                std::vector<std::string> folders;
                if (ExtractArchive(tempZip, modsDir, problem, folders)) {
                    std::filesystem::remove(tempZip, ec);
                    RecordFolders(modsDir, pack.name, folders);
                    RecordVersion(modsDir, pack.name, pack.version);
                    Log::Message(Log::Level::Info, "Download", "%s v%d installed", pack.name.c_str(), pack.version);
                    anyDownloaded = true;
                    break;
                }
                Log::Message(Log::Level::Warn, "Download", "Failed to extract %s", pack.name.c_str());
                // Kept for the first retry; if that fails too, the file itself is suspect and is fetched anew.
                if (unpackFailed) {
                    std::filesystem::remove(tempZip, ec);
                    downloaded = false;
                }
                unpackFailed = !unpackFailed;
            }

            const Explanation why = Explain(problem, pack, modsDir);
            Log::Message(Log::Level::Warn, "Download", "Shown to the player: %s %s", why.headline.c_str(), why.help.c_str());
            const ProgressWindow::Choice choice = g_progress.ShowError(why.headline.c_str(), why.help.c_str(), why.detail.c_str());
            if (choice == ProgressWindow::Choice::Retry) {
                Log::Message(Log::Level::Info, "Download", "The player chose to retry");
                continue;
            }
            std::filesystem::remove(tempZip, ec);
            if (choice == ProgressWindow::Choice::Quit) {
                Log::Message(Log::Level::Info, "Download", "The player chose to quit the game");
                g_progress.Close();
                // The game's own threads are still held at their first read and it has no window yet: there is nothing
                // of its own to shut down in an orderly way.
                TerminateProcess(GetCurrentProcess(), 0);
            }
            Log::Message(Log::Level::Warn, "Download", "The player chose to go on without %s", pack.name.c_str());
            break;
        }
    }

    LeaveOutOtherPacks(modsDir, packs, {});

    // Returns only when the banner's window is gone: the caller lets the game go on right after this.
    g_progress.Close();
    if (anyDownloaded) {
        Log::Message(Log::Level::Info, "Download", "Mod downloads complete");
    }
    return true;
}

}
