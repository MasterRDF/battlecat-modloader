#include <share.h>
#include "mod/mod_files.h"
#include <windows.h>
#ifdef _MSC_VER
#include <intrin.h>
#else
#define _ReturnAddress() __builtin_return_address(0)
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/hook.h"
#include "hook/protected.h"
#include "log/logger.h"

namespace bc::Mod {

namespace {

using Signature = std::array<uint8_t, 12>;

struct Site {
    uint32_t rva;
    Signature bytes;
};

// Season 3 (main_1963). The engine's file object opens a path: from the archives first, and from the disk when
// the archives do not have it or when the caller asks for the disk (flag 0x400). A file opened for reading is
// read whole into memory, or kept open as a stream (flag 0x10).
//   bool Open(File* file, const char* path, uint32_t flags)
constexpr Site kOpen{0x2e8d190, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x18, 0x56, 0x57}};
// The engine's text assignment; the file object keeps its path in such a text at +0x20.
//   Text* Assign(Text* text, const char* value)
constexpr Site kAssign{0x2e42a20, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x56, 0x48, 0x83, 0xec, 0x20, 0x0f, 0xb6}};
// Which mounted device (archive) holds a path; every file system call that takes a path asks this first.
//   Device* Find(const char* path, bool* flag)
constexpr Site kFind{0x2e70c70, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89}};
// Whether a path is a file of the archives or the disk. An animation's event file (<clip>.manimevent) is only opened
// after this says so, so one at a path of a mod's own is never read unless it is answered for here.
//   bool Exists(const char* path, bool onlyDisk)
constexpr Site kExists{0x2e5f240, {0x40, 0x53, 0x48, 0x81, 0xec, 0x50, 0x01, 0x00, 0x00, 0x48, 0x8b, 0xd9}};
// Reads the next bytes of an open file; the file keeps its length at +4 and its place at +8.
//   bool Read(File* file, void* to, uint32_t bytes)
constexpr Site kRead{0x2e96a70, {0x48, 0x89, 0x6c, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57, 0x48}};
// Lists the files that match "<folder>/*.<extension>" into an array of names, 0x104 bytes each. The game finds
// its items, global variables, skill scripts, environments and more this way, a few fixed folders for each kind
// (hunter/gen_systempaths.bin names them), so a file of a mod's own is only seen if it is put on the list.
//   ? FindFiles(const char* pattern, bool below, Names* found, bool flag)
constexpr Site kFindFiles{0x2e61420, {0x48, 0x8b, 0xc4, 0x44, 0x88, 0x48, 0x20, 0x88, 0x50, 0x10, 0x55, 0x48}};
// Makes room in such an array.   void Reserve(Names* names, uint32_t room)
constexpr Site kReserve{0x9ec4e0, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x56, 0x48, 0x83, 0xec, 0x20, 0x8b, 0x41}};
constexpr size_t kNameSize = 0x104;
struct Names {
    char* data;
    uint32_t count;  // the top bit is a flag
    uint32_t room;   // the top bit is a flag
};
constexpr uint32_t kWrite = 0x2, kFromDisk = 0x400;
constexpr size_t kPathOffset = 0x20;

using OpenFn = bool(__fastcall*)(void* file, const char* path, uint32_t flags);
using AssignFn = void*(__fastcall*)(void* text, const char* value);
using FindFn = void*(__fastcall*)(const char* path, bool* flag);
using ExistsFn = bool(__fastcall*)(const char* path, bool onlyDisk);
using ReadFn = bool(__fastcall*)(void* file, void* to, uint32_t bytes);
using FindFilesFn = uintptr_t(__fastcall*)(const char* pattern, bool below, Names* found, bool flag);
using ReserveFn = void(__fastcall*)(Names* names, uint32_t room);

std::mutex g_lock;

// For study (BATTLECAT_DEBUG_TRACE_READS=<file>, BATTLECAT_DEBUG_TRACE_READS_OF=<part of a game path, lower case>):
// every open of a path with that part in it, and every read of a file so opened.
ReadFn g_read = nullptr;
FILE* g_reads = nullptr;
std::string g_reads_of;
std::unordered_set<void*> g_read_files;

void TraceOpen(void* file, const std::string& name, const char* path, uint32_t flags, const char* from, bool opened, uintptr_t caller) {
    if (!g_reads) return;
    const bool ours = name.find(g_reads_of) != std::string::npos;
    std::lock_guard<std::mutex> guard(g_lock);
    if (!ours) {
        g_read_files.erase(file);
        return;
    }
    if (opened) g_read_files.insert(file);
    const auto* bytes = static_cast<const uint8_t*>(file);
    uint32_t length = 0;
    uint64_t stream = 0;
    if (opened) {
        std::memcpy(&length, bytes + 4, sizeof length);
        std::memcpy(&stream, bytes + 0x50, sizeof stream);
    }
    std::fprintf(g_reads, "%llu\topen\t%p\tthread %lu\tflags %x\t%s\tfrom %s\t%s\tlength %u\tstream %llx\tcaller %llx\n", GetTickCount64(), file,
                 GetCurrentThreadId(), flags, path, from, opened ? "ok" : "failed", length, static_cast<unsigned long long>(stream),
                 static_cast<unsigned long long>(caller));
    // Who asked: the return addresses up the stack that lie in the game's image.
    void* frames[40]{};
    const USHORT count = RtlCaptureStackBackTrace(0, 40, frames, nullptr);
    std::fprintf(g_reads, "\tstack");
    for (USHORT at = 0; at < count; ++at) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(frames[at]);
        if (address >= Crc::g_imageBase && address - Crc::g_imageBase < 0x10000000) std::fprintf(g_reads, " %llx", static_cast<unsigned long long>(address - Crc::g_imageBase));
    }
    std::fprintf(g_reads, "\n");
    std::fflush(g_reads);
}

bool __fastcall HookRead(void* file, void* to, uint32_t bytes) {
    bool ours;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        ours = g_read_files.count(file) != 0;
    }
    uint32_t place = 0;
    if (ours) std::memcpy(&place, static_cast<const uint8_t*>(file) + 8, sizeof place);
    const bool done = g_read(file, to, bytes);
    if (ours) {
        const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - Crc::g_imageBase;
        std::lock_guard<std::mutex> guard(g_lock);
        std::fprintf(g_reads, "%llu\tread\t%p\tthread %lu\tat %u\tbytes %u\t%s\tcaller %llx\n", GetTickCount64(), file, GetCurrentThreadId(), place, bytes,
                     done ? "ok" : "failed", static_cast<unsigned long long>(caller));
        std::fflush(g_reads);
    }
    return done;
}

FindFn g_find = nullptr;
FILE* g_finds = nullptr;
OpenFn g_open = nullptr;
AssignFn g_assign = nullptr;
// Game path (lower case, forward slashes) to the file on disk that stands in for it. Not changed once filled.
std::unordered_map<std::string, std::string> g_files;
std::unordered_set<std::string> g_told;
FILE* g_opens = nullptr;
// Additions: <game>\mods\<mod>\add\<game path> is text put at the end of that file, after the game's own (or
// after the file of the last mod that replaces it), so that several mods can each add to one file (the list of
// props a server may set out). Additions to the sound index (.sif) are rows put into its tables instead. The file with the additions is written to <game>\mods\.merged on its first open.
std::unordered_map<std::string, std::vector<std::filesystem::path>> g_adds;
std::unordered_map<std::string, std::string> g_merged;
std::filesystem::path g_mods;
ReadFn g_read_whole = nullptr;

std::string GamePath(const char* path) {
    std::string name(path);
    for (auto& letter : name) {
        if (letter == '\\') letter = '/';
        else if (letter >= 'A' && letter <= 'Z') letter = static_cast<char>(letter - 'A' + 'a');
    }
    size_t start = 0;
    while (name.compare(start, 2, "./") == 0) start += 2;
    return start ? name.substr(start) : name;
}

// The sound index (baked_audio/soundinfo.sif) is tables of rows of one length each, a table sorted by the 16-byte
// id its rows begin with (two 64-bit numbers, the first counts most). A mod's addition is an index that holds only
// the mod's own rows; they are put into the tables where they belong, a row with an id the table has takes its place.
bool AddToSoundIndex(std::string& index, const std::string& more) {
    constexpr size_t kHeader = 132, kTables = 15;
    struct Table { size_t start, rows, size; };
    const auto read = [](const std::string& data, std::vector<Table>& tables) {
        if (data.size() < kHeader || std::memcmp(data.data(), "SIF1", 4) != 0) return false;
        uint32_t words[2 + 2 * kTables];
        std::memcpy(words, data.data() + 4, sizeof(words));
        if (words[0] != 5 || words[1] != kHeader) return false;
        size_t at = kHeader;
        for (size_t table = 0; table < kTables; ++table) {
            tables.push_back({at, words[2 + 2 * table], words[3 + 2 * table]});
            at += static_cast<size_t>(words[2 + 2 * table]) * words[3 + 2 * table];
        }
        return at == data.size();
    };
    const auto key = [](const char* row) {
        uint64_t parts[2];
        std::memcpy(parts, row, 16);
        return std::make_pair(parts[0], parts[1]);
    };
    std::vector<Table> have, add;
    if (!read(index, have) || !read(more, add)) return false;
    for (size_t table = 0; table < kTables; ++table) {
        if (add[table].rows != 0 && add[table].size != have[table].size) return false;
    }
    std::string result(index, 0, kHeader);
    for (size_t table = 0; table < kTables; ++table) {
        const size_t size = have[table].size;
        std::vector<const char*> rows;
        rows.reserve(have[table].rows + add[table].rows);
        for (size_t row = 0; row < have[table].rows; ++row) rows.push_back(index.data() + have[table].start + row * size);
        bool sorted = size >= 16;
        for (size_t row = 1; sorted && row < rows.size(); ++row) sorted = key(rows[row - 1]) < key(rows[row]);
        for (size_t row = 0; row < add[table].rows; ++row) {
            const char* extra = more.data() + add[table].start + row * size;
            if (!sorted) {
                rows.push_back(extra);
                continue;
            }
            const auto place = std::lower_bound(rows.begin(), rows.end(), extra, [&](const char* left, const char* right) { return key(left) < key(right); });
            if (place != rows.end() && key(*place) == key(extra)) *place = extra;
            else rows.insert(place, extra);
        }
        const uint32_t count = static_cast<uint32_t>(rows.size());
        std::memcpy(result.data() + 12 + 8 * table, &count, 4);
        for (const char* row : rows) result.append(row, size);
    }
    index = std::move(result);
    return true;
}

// The file with every mod's additions at its end, made on the first call. The base is read through the engine,
// into the caller's file object, which the open that follows closes again. Empty when it cannot be made.
std::string Merged(void* file, const std::string& name, const char* path, uint32_t flags, const std::string* replaced,
                   const std::vector<std::filesystem::path>& adds) {
    std::lock_guard<std::mutex> guard(g_lock);
    const auto made = g_merged.find(name);
    if (made != g_merged.end()) return made->second;
    std::string& result = g_merged[name];
    if (g_read_whole == nullptr) return result;
    std::string text;
    if (replaced ? g_open(file, replaced->c_str(), flags | kFromDisk) : g_open(file, path, flags)) {
        const uint32_t length = *reinterpret_cast<uint32_t*>(static_cast<char*>(file) + 4);
        if (length > 64u * 1024 * 1024) return result;
        text.resize(length);
        if (length > 0 && !g_read_whole(file, text.data(), length)) {
            Log::Message(Log::Level::Warn, "Mods", "Could not read %s to add to it; the additions are left out", path);
            return result;
        }
    }
    size_t count = 0;
    for (const auto& add : adds) {
        std::ifstream part(add, std::ios::binary);
        if (!part) continue;
        const std::string more((std::istreambuf_iterator<char>(part)), std::istreambuf_iterator<char>());
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".sif") == 0) {
            if (!AddToSoundIndex(text, more)) {
                Log::Message(Log::Level::Warn, "Mods", "%s is not a sound index of this game's kind; its rows are left out", add.string().c_str());
                continue;
            }
        } else {
            if (!text.empty() && text.back() != '\n') text += "\r\n";
            text += more;
        }
        ++count;
    }
    std::error_code error;
    const std::filesystem::path target = g_mods / L".merged" / std::filesystem::path(name);
    std::filesystem::create_directories(target.parent_path(), error);
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (!out) {
        Log::Message(Log::Level::Warn, "Mods", "Could not write %s; the additions to %s are left out", target.string().c_str(), path);
        return result;
    }
    result = target.string();
    Log::Message(Log::Level::Info, "Mods", "%s has the additions of %zu mods", path, count);
    return result;
}

bool __fastcall HookOpen(void* file, const char* path, uint32_t flags) {
    const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - Crc::g_imageBase;
    if (path == nullptr || path[0] == 0 || (flags & (kWrite | kFromDisk)) != 0) {
        const bool opened = g_open(file, path, flags);
        if (g_reads && path) TraceOpen(file, GamePath(path), path, flags, "the game (as asked)", opened, caller);
        return opened;
    }
    const std::string name = GamePath(path);
    if (g_opens) {
        std::lock_guard<std::mutex> guard(g_lock);
        if (g_told.size() < 2000000 && g_told.insert("?" + name).second) {
            std::fprintf(g_opens, "%llu\t%x\t%s\n", GetTickCount64(), flags, path);
            std::fflush(g_opens);
        }
    }
    const auto mod = g_files.find(name);
    const auto adds = g_adds.find(name);
    if (adds != g_adds.end()) {
        const std::string merged = Merged(file, name, path, flags, mod == g_files.end() ? nullptr : &mod->second, adds->second);
        if (!merged.empty() && g_open(file, merged.c_str(), flags | kFromDisk)) {
            TraceOpen(file, name, path, flags, "mods' additions", true, caller);
            g_assign(static_cast<char*>(file) + kPathOffset, path);
            return true;
        }
    }
    if (mod == g_files.end()) {
        const bool found = g_open(file, path, flags);
        TraceOpen(file, name, path, flags, "the game", found, caller);
        return found;
    }
    const bool opened = g_open(file, mod->second.c_str(), flags | kFromDisk);
    TraceOpen(file, name, path, flags, "a mod", opened, caller);
    bool first;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        first = g_told.insert(name).second;
    }
    if (!opened) {
        if (first) Log::Message(Log::Level::Warn, "Mods", "Could not open %s; the game's own %s is used", mod->second.c_str(), path);
        return g_open(file, path, flags);
    }
    // The file keeps the name the game asked for.
    g_assign(static_cast<char*>(file) + kPathOffset, path);
    if (first) Log::Message(Log::Level::Info, "Mods", "%s comes from %s", path, mod->second.c_str());
    return true;
}

ExistsFn g_exists = nullptr;
constexpr char kEventFile[] = ".manimevent";
constexpr size_t kEventFileSize = sizeof kEventFile - 1;

bool __fastcall HookExists(const char* path, bool onlyDisk) {
    if (path && !onlyDisk) {
        const size_t size = std::strlen(path);
        if (size > kEventFileSize && _stricmp(path + size - kEventFileSize, kEventFile) == 0 && g_files.count(GamePath(path)) != 0) return true;
    }
    return g_exists(path, onlyDisk);
}

FindFilesFn g_find_files = nullptr;
ReserveFn g_reserve = nullptr;
std::vector<std::string> g_blocklist;
std::vector<std::string> g_folders_off;     // lower case
std::vector<std::string> g_folders_of_server;   // lower case: the folders of the packs the server joined lists
bool g_only_server_folders = false;             // set by SetServerPackFolders: only those folders are on

bool IsBlocked(const std::string& name) {
    for (const auto& prefix : g_blocklist) {
        if (name.find(prefix) != std::string::npos) return true;
    }
    return false;
}

// The game's list of the files in a folder, with the mods' own files of that folder and kind added,
// and blocklisted files removed.
uintptr_t __fastcall HookFindFiles(const char* pattern, bool below, Names* found, bool flag) {
    const uintptr_t result = g_find_files(pattern, below, found, flag);
    if (pattern == nullptr || found == nullptr) return result;

    // Remove blocklisted files from the game's results.
    if (!g_blocklist.empty() && found->data != nullptr) {
        uint32_t count = found->count & 0x7fffffff;
        uint32_t write = 0;
        for (uint32_t at = 0; at < count; ++at) {
            const std::string name = GamePath(found->data + at * kNameSize);
            if (IsBlocked(name)) continue;
            if (write != at) std::memmove(found->data + write * kNameSize, found->data + at * kNameSize, kNameSize);
            ++write;
        }
        if (write < count) {
            found->count = (found->count & 0x80000000) | write;
        }
    }

    if (g_files.empty()) return result;
    std::string wanted = GamePath(pattern);
    for (size_t at; (at = wanted.find("//")) != std::string::npos;) wanted.erase(at, 1);
    const size_t star = wanted.rfind("/*.");
    if (star == std::string::npos || wanted.find('*') != star + 1 || wanted.find('?') != std::string::npos) return result;
    const std::string folder = wanted.substr(0, star + 1), ending = wanted.substr(star + 2);
    std::unordered_set<std::string> listed;
    bool read = false;
    for (const auto& [name, disk] : g_files) {
        if (name.size() <= folder.size() + ending.size() || name.size() >= kNameSize) continue;
        if (name.compare(0, folder.size(), folder) != 0 || name.compare(name.size() - ending.size(), ending.size(), ending) != 0) continue;
        if (!below && name.find('/', folder.size()) != std::string::npos) continue;
        uint32_t count = found->count & 0x7fffffff;
        if (!read) {
            read = true;
            for (uint32_t at = 0; at < count; ++at) listed.insert(GamePath(found->data + at * kNameSize));
        }
        if (!listed.insert(name).second) continue;
        if (count + 1 > (found->room & 0x7fffffff)) g_reserve(found, count + 16);
        if (found->data == nullptr || count + 1 > (found->room & 0x7fffffff)) return result;
        std::memcpy(found->data + count * kNameSize, name.c_str(), name.size() + 1);
        found->count = (found->count & 0x80000000) | (count + 1);
        Log::Message(Log::Level::Info, "Mods", "%s is a new file of a mod, added to the game's list of %s (%u files, the first: %s)",
                     name.c_str(), pattern, count, count ? found->data : "");
    }
    return result;
}

// For study (BATTLECAT_DEBUG_TRACE_FINDS=<file>): each path asked about, once for each place in the game that asks.
void* __fastcall HookFind(const char* path, bool* flag) {
    if (path && path[0]) {
        const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - Crc::g_imageBase;
        char place[24];
        std::snprintf(place, sizeof place, "%llx\t", static_cast<unsigned long long>(caller));
        // A lock and a list of its own: the game asks this from inside an open, which may hold the other lock.
        static std::mutex lock;
        static std::unordered_set<std::string> told;
        std::lock_guard<std::mutex> guard(lock);
        if (told.size() < 4000000 && told.insert(place + GamePath(path)).second) {
            std::fprintf(g_finds, "%s%s\n", place, path);
            std::fflush(g_finds);
        }
    }
    return g_find(path, flag);
}

bool Matches(Crc::SafeMemoryAccess& memory, const Site& site) {
    Signature actual{};
    return memory.Read(site.rva, actual.data(), actual.size()) && actual == site.bytes;
}

// Every file under <game>\mods\<mod>\data, by its path below that folder.
size_t Collect() {
    wchar_t exe[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return 0;
    std::error_code error;
    const std::filesystem::path mods = std::filesystem::path(exe).parent_path() / L"mods";
    g_mods = mods;
    std::filesystem::remove_all(mods / L".merged", error);
    error.clear();
    std::vector<std::filesystem::path> folders;
    for (std::filesystem::directory_iterator it(mods, error), end; !error && it != end; it.increment(error)) {
        if (!it->is_directory(error)) continue;
        // A mod has game files (data, add), or is only a blocklist (a mod that hides game files, such as a lock on
        // the game's own guns).
        if (std::filesystem::is_directory(it->path() / L"data", error) || std::filesystem::is_directory(it->path() / L"add", error) ||
            std::filesystem::is_regular_file(it->path() / L"blocklist.txt", error)) folders.push_back(it->path());
    }
    std::sort(folders.begin(), folders.end());
    // Folders of packs that the server joined does not list stay out, with all that is in them.
    folders.erase(std::remove_if(folders.begin(), folders.end(), [](const std::filesystem::path& folder) {
        std::string name = folder.filename().string();
        for (auto& c : name) { if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); }
        const bool off = std::find(g_folders_off.begin(), g_folders_off.end(), name) != g_folders_off.end();
        if (off) {
            Log::Message(Log::Level::Info, "Mods", "Mod %s: left out, its pack is not on this server", folder.filename().string().c_str());
            return true;
        }
        // The server's list decides: a folder it does not list stays out, however it came onto this PC.
        if (g_only_server_folders && std::find(g_folders_of_server.begin(), g_folders_of_server.end(), name) == g_folders_of_server.end()) {
            Log::Message(Log::Level::Info, "Mods", "Mod %s: left out, this server's mod list does not have it", folder.filename().string().c_str());
            return true;
        }
        return false;
    }), folders.end());
    // Game files to hide (the game's own weapons, where a pack brings its weapons in their place): only the server
    // says so. A blocklist.txt is in force when it came in a pack that the server joined lists, in one of that
    // pack's folders. One put on this PC by hand, in .modloader or in a mod's folder, hides nothing.
    const auto readBlocklist = [](const std::filesystem::path& blockFile) {
        std::ifstream blockIn(blockFile);
        if (!blockIn) return;
        std::string line;
        while (std::getline(blockIn, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            for (auto& c : line) { if (c == '\\') c = '/'; if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); }
            if (std::find(g_blocklist.begin(), g_blocklist.end(), line) == g_blocklist.end()) g_blocklist.push_back(line);
        }
    };
    g_blocklist.clear();
    if (std::filesystem::exists(mods / L".modloader" / L"blocklist.txt", error)) {
        Log::Message(Log::Level::Info, "Mods", "mods\\.modloader\\blocklist.txt is not read: only a pack of the server hides game files");
    }
    error.clear();
    for (const auto& folder : folders) {
        if (!std::filesystem::exists(folder / L"blocklist.txt", error)) { error.clear(); continue; }
        std::string name = folder.filename().string();
        for (auto& c : name) { if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); }
        if (std::find(g_folders_of_server.begin(), g_folders_of_server.end(), name) == g_folders_of_server.end()) {
            Log::Message(Log::Level::Info, "Mods", "Mod %s: its blocklist.txt is not read, the folder is not of a pack this server lists", folder.filename().string().c_str());
            continue;
        }
        const size_t before = g_blocklist.size();
        readBlocklist(folder / L"blocklist.txt");
        Log::Message(Log::Level::Info, "Mods", "Mod %s (of a pack of this server): its blocklist.txt hides %zu kinds of game files", folder.filename().string().c_str(), g_blocklist.size() - before);
    }
    if (!g_blocklist.empty()) Log::Message(Log::Level::Info, "Mods", "Blocklist: %zu patterns loaded, all from the server's packs", g_blocklist.size());
    size_t mods_found = 0;
    for (const auto& folder : folders) {
        const std::filesystem::path data = folder / L"data";
        size_t count = 0;
        for (std::filesystem::recursive_directory_iterator it(data, error), end; !error && it != end; it.increment(error)) {
            if (!it->is_regular_file(error)) continue;
            try {
                const std::string relative = std::filesystem::relative(it->path(), data).generic_string();
                g_files[GamePath(relative.c_str())] = it->path().string();
                ++count;
            } catch (const std::exception&) {
                // A name this code page cannot write: the engine could not open it either.
            }
        }
        error.clear();
        size_t added = 0;
        const std::filesystem::path add = folder / L"add";
        for (std::filesystem::recursive_directory_iterator it(add, error), end; !error && it != end; it.increment(error)) {
            if (!it->is_regular_file(error)) continue;
            try {
                const std::string relative = std::filesystem::relative(it->path(), add).generic_string();
                g_adds[GamePath(relative.c_str())].push_back(it->path());
                ++added;
            } catch (const std::exception&) {
            }
        }
        error.clear();
        if (count > 0 || added > 0) {
            ++mods_found;
            Log::Message(Log::Level::Info, "Mods", "Mod %s: %zu files, additions to %zu", folder.filename().string().c_str(), count, added);
        }
    }
    return mods_found;
}

}  // namespace

// The game reads its first files (the sound index among them) about a second after its code starts, and the hooks
// above can only go in once that code is unpacked and its tamper table is found: a race the game sometimes wins,
// and a file it has read is not read again. So from the DLL's first moment the game's reads from its archives are
// made to wait, in Windows' own read call (not game code, so it can be hooked at once), until the hooks are in.
namespace {

using NtReadFileFn = LONG(NTAPI*)(HANDLE, HANDLE, PVOID, PVOID, PVOID, PVOID, ULONG, PLARGE_INTEGER, PULONG);
NtReadFileFn g_nt_read = nullptr;
void* g_nt_read_target = nullptr;
HANDLE g_hooks_in = nullptr;
std::atomic<bool> g_holding{false}, g_hold_failed{false}, g_hold_gave_up{false};
std::atomic<int> g_hold_without_limit{0};
std::atomic<unsigned> g_held_reads{0};
std::atomic<unsigned long long> g_held_since{0}, g_first_archive_read{0};
DWORD g_own_thread = 0;

bool IsArchive(HANDLE file) {
    wchar_t name[1024];
    const DWORD length = GetFinalPathNameByHandleW(file, name, 1024, FILE_NAME_OPENED | VOLUME_NAME_NONE);
    if (length < 8 || length >= 1024) return false;
    return _wcsicmp(name + length - 8, L".sdfdata") == 0 || _wcsicmp(name + length - 7, L".sdftoc") == 0;
}

LONG NTAPI HeldRead(HANDLE file, HANDLE event, PVOID routine, PVOID context, PVOID status, PVOID buffer, ULONG length, PLARGE_INTEGER offset, PULONG key) {
    if (g_holding.load() && GetCurrentThreadId() != g_own_thread && IsArchive(file)) {
        unsigned long long none = 0;
        g_first_archive_read.compare_exchange_strong(none, GetTickCount64());
        ++g_held_reads;
        // While mod packs are downloaded and unpacked the wait has no limit: a first download is a few GB and takes
        // as long as the connection needs, and a game let go half way would read its files with half the mods on disk.
        // Outside that, 10 minutes of waiting mean the loader is stuck, and the game goes on without mods.
        unsigned waited = 0;
        while (WaitForSingleObject(g_hooks_in, 250) == WAIT_TIMEOUT) {
            if (!g_holding.load()) break;
            if (g_hold_without_limit.load() > 0) continue;
            waited += 250;
            if (waited >= 600000) {
                g_hold_gave_up = true;
                g_holding = false;
                break;
            }
        }
    }
    return g_nt_read(file, event, routine, context, status, buffer, length, offset, key);
}

}  // namespace

// Called from DllMain, on a thread of the game: that thread's reads are held like any other's. Needs
// Hooking::Init() first.
void HoldArchiveReads() {
    g_hooks_in = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    g_nt_read_target = ntdll ? reinterpret_cast<void*>(GetProcAddress(ntdll, "NtReadFile")) : nullptr;
    if (g_hooks_in == nullptr || g_nt_read_target == nullptr) {
        g_hold_failed = true;
        return;
    }
    g_held_since = GetTickCount64();
    g_holding = true;
    if (!Hooking::Create(g_nt_read_target, reinterpret_cast<void*>(&HeldRead), reinterpret_cast<void**>(&g_nt_read)) || !Hooking::Enable(g_nt_read_target)) {
        g_holding = false;
        g_hold_failed = true;
    }
}

void ExemptThisThreadFromHold() {
    g_own_thread = GetCurrentThreadId();
}

void HoldWithoutLimit(bool on) {
    if (on) ++g_hold_without_limit;
    else --g_hold_without_limit;
}

void ReleaseArchiveReads() {
    if (g_hold_failed.exchange(false)) {
        Log::Message(Log::Level::Warn, "Mods", "The game's reads from its archives could not be held: files it read before the mod files were ready "
                                               "(the sound index among them) are without the mods' changes");
    }
    if (!g_holding.exchange(false)) {
        if (g_hold_gave_up.exchange(false)) {
            SetEvent(g_hooks_in);
            Hooking::Disable(g_nt_read_target);
            Log::Message(Log::Level::Warn, "Mods", "The game's reads from its archives stopped waiting after 10 minutes, before the mod files were ready: "
                                                   "files it read since then are without the mods' changes");
        }
        return;
    }
    const unsigned long long now = GetTickCount64(), first = g_first_archive_read.load();
    SetEvent(g_hooks_in);
    Hooking::Disable(g_nt_read_target);
    if (first != 0) {
        Log::Message(Log::Level::Info, "Mods", "The game's reads from its archives waited %llu ms for the mod files (%u reads; the hold began %llu ms earlier)",
                     now - first, g_held_reads.load(), first - g_held_since.load());
    } else {
        Log::Message(Log::Level::Info, "Mods", "The mod files were ready %llu ms after the start, before the game read from its archives", now - g_held_since.load());
    }
}

void SetModFoldersOff(std::vector<std::string> names) {
    for (auto& name : names) {
        for (auto& c : name) { if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); }
    }
    g_folders_off = std::move(names);
}

void SetServerPackFolders(std::vector<std::string> names) {
    for (auto& name : names) {
        for (auto& c : name) { if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); }
    }
    g_folders_of_server = std::move(names);
    g_only_server_folders = true;
}

void InstallModFiles() {
    static bool done = false;
    if (done || Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) return;
    done = true;
    wchar_t list[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"BATTLECAT_DEBUG_TRACE_OPENS", list, MAX_PATH);
    if (length > 0 && length < MAX_PATH) g_opens = _wfsopen(list, L"w", _SH_DENYNO);
    wchar_t finds[MAX_PATH]{};
    const DWORD finds_length = GetEnvironmentVariableW(L"BATTLECAT_DEBUG_TRACE_FINDS", finds, MAX_PATH);
    if (finds_length > 0 && finds_length < MAX_PATH) g_finds = _wfsopen(finds, L"w", _SH_DENYNO);
    wchar_t reads[MAX_PATH]{};
    const DWORD reads_length = GetEnvironmentVariableW(L"BATTLECAT_DEBUG_TRACE_READS", reads, MAX_PATH);
    char reads_of[MAX_PATH]{};
    const DWORD of_length = GetEnvironmentVariableA("BATTLECAT_DEBUG_TRACE_READS_OF", reads_of, MAX_PATH);
    if (reads_length > 0 && reads_length < MAX_PATH && of_length > 0 && of_length < MAX_PATH) {
        g_reads = _wfsopen(reads, L"w", _SH_DENYNO);
        g_reads_of = reads_of;
    }
    Collect();
    if (g_files.empty() && g_adds.empty() && !g_opens && !g_finds && !g_reads) return;
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    if (g_finds && Matches(memory, kFind)) {
        Hooking::InstallProtected(reinterpret_cast<FindFn>(Crc::g_imageBase + kFind.rva), &HookFind, &g_find);
    }
    if (!Matches(memory, kOpen) || !Matches(memory, kAssign)) {
        Log::Message(Log::Level::Warn, "Mods", "Mod files are not available for this game version");
        return;
    }
    g_assign = reinterpret_cast<AssignFn>(Crc::g_imageBase + kAssign.rva);
    if (Matches(memory, kRead)) {
        g_read_whole = reinterpret_cast<ReadFn>(Crc::g_imageBase + kRead.rva);
        if (g_reads && Hooking::InstallProtected(g_read_whole, &HookRead, &g_read) && g_read) g_read_whole = g_read;
    } else if (!g_adds.empty()) {
        Log::Message(Log::Level::Warn, "Mods", "Additions to files are not available for this game version");
    }
    if (!g_files.empty() && Matches(memory, kFindFiles) && Matches(memory, kReserve)) {
        g_reserve = reinterpret_cast<ReserveFn>(Crc::g_imageBase + kReserve.rva);
        if (!Hooking::InstallProtected(reinterpret_cast<FindFilesFn>(Crc::g_imageBase + kFindFiles.rva), &HookFindFiles, &g_find_files)) {
            Log::Message(Log::Level::Warn, "Mods", "New files of mods will not be listed (hook failed)");
        }
    } else if (!g_files.empty()) {
        Log::Message(Log::Level::Warn, "Mods", "Listing new files of mods is not available for this game version");
    }
    const bool events = std::any_of(g_files.begin(), g_files.end(), [](const auto& file) {
        return file.first.size() > kEventFileSize && file.first.compare(file.first.size() - kEventFileSize, kEventFileSize, kEventFile) == 0;
    });
    if (events && (!Matches(memory, kExists) || !Hooking::InstallProtected(reinterpret_cast<ExistsFn>(Crc::g_imageBase + kExists.rva), &HookExists, &g_exists))) {
        Log::Message(Log::Level::Warn, "Mods", "Animation events at new paths of mods will not be read (hook failed)");
    }
    if (Hooking::InstallProtected(reinterpret_cast<OpenFn>(Crc::g_imageBase + kOpen.rva), &HookOpen, &g_open)) {
        Log::Message(Log::Level::Info, "Mods", "Mod files are on: %zu files stand in for the game's, %zu have additions", g_files.size(), g_adds.size());
    } else {
        Log::Message(Log::Level::Warn, "Mods", "Could not turn on mod files (hook failed)");
    }
}

}  // namespace bc::Mod
