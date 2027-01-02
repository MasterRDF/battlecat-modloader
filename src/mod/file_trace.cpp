#include <share.h>
#include "mod/file_trace.h"
#include <windows.h>
#include <MinHook.h>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace bc::Mod {

namespace {

decltype(&CreateFileW) g_createFile = nullptr;
decltype(&GetFileAttributesW) g_attributes = nullptr;
decltype(&GetFileAttributesExW) g_attributesEx = nullptr;
decltype(&FindFirstFileExW) g_findFirst = nullptr;

std::mutex g_lock;
std::unordered_set<std::wstring> g_seen;
FILE* g_out = nullptr;
thread_local bool t_inside = false;

// One line per call and path, the first time it is seen: the time, the call, whether it found the file, the path.
void Note(const wchar_t* call, const wchar_t* path, bool found, DWORD error) {
    if (!path || t_inside) return;
    t_inside = true;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        if (g_out && g_seen.size() < 400000 && g_seen.insert(std::wstring(call) + L"|" + path).second) {
            std::fwprintf(g_out, L"%llu\t%ls\t%ls\t%lu\t%ls\n", GetTickCount64(), call, found ? L"found" : L"missing", found ? 0 : error, path);
            std::fflush(g_out);
        }
    }
    t_inside = false;
}

HANDLE WINAPI HookCreateFile(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security, DWORD disposition, DWORD flags, HANDLE model) {
    const HANDLE result = g_createFile(path, access, share, security, disposition, flags, model);
    const DWORD error = GetLastError();
    Note(L"open", path, result != INVALID_HANDLE_VALUE, error);
    SetLastError(error);
    return result;
}

DWORD WINAPI HookAttributes(LPCWSTR path) {
    const DWORD result = g_attributes(path);
    const DWORD error = GetLastError();
    Note(L"attributes", path, result != INVALID_FILE_ATTRIBUTES, error);
    SetLastError(error);
    return result;
}

BOOL WINAPI HookAttributesEx(LPCWSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID out) {
    const BOOL result = g_attributesEx(path, level, out);
    const DWORD error = GetLastError();
    Note(L"attributes", path, result != FALSE, error);
    SetLastError(error);
    return result;
}

HANDLE WINAPI HookFindFirst(LPCWSTR path, FINDEX_INFO_LEVELS level, LPVOID out, FINDEX_SEARCH_OPS search, LPVOID filter, DWORD flags) {
    const HANDLE result = g_findFirst(path, level, out, search, filter, flags);
    const DWORD error = GetLastError();
    Note(L"find", path, result != INVALID_HANDLE_VALUE, error);
    SetLastError(error);
    return result;
}

// The calls below Windows' own file functions, which see every file whatever function the game used.
struct NtName { USHORT length, capacity; PWSTR text; };
struct NtObject { ULONG size; HANDLE root; NtName* name; ULONG attributes; PVOID security, quality; };
using NtCreateFileFn = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, NtObject*, PVOID, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
using NtOpenFileFn = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, NtObject*, PVOID, ULONG, ULONG);
using NtQueryFn = LONG(NTAPI*)(NtObject*, PVOID);
NtCreateFileFn g_ntCreate = nullptr;
NtOpenFileFn g_ntOpen = nullptr;
NtQueryFn g_ntQuery = nullptr, g_ntQueryFull = nullptr;

void NoteNt(const wchar_t* call, const NtObject* object, LONG status) {
    if (!object || !object->name || !object->name->text || t_inside) return;
    const std::wstring path(object->name->text, object->name->length / sizeof(wchar_t));
    Note(call, path.c_str(), status >= 0, static_cast<DWORD>(status));
}

// Reads from the game's archive packages, with who asked: the return addresses in the game's code, and the file
// paths that lie on the stack at that moment. This is for finding the engine's own file lookup.
using NtReadFileFn = LONG(NTAPI*)(HANDLE, HANDLE, PVOID, PVOID, PVOID, PVOID, ULONG, PLARGE_INTEGER, PULONG);
NtReadFileFn g_ntRead = nullptr;
std::unordered_map<HANDLE, std::wstring> g_packages;
std::unordered_set<unsigned long long> g_stacks;
int g_reads = 0;

bool Readable(const void* address, size_t bytes) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT) return false;
    if ((info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 || (info.Protect & 0xff) == 0) return false;
    return static_cast<const char*>(address) + bytes <= static_cast<const char*>(info.BaseAddress) + info.RegionSize;
}

// A path-like text at this address ("battlecat/ui/x.dds"), or nothing.
std::string PathAt(const char* text) {
    if (!Readable(text, 256)) return {};
    size_t length = 0;
    bool slash = false, dot = false;
    for (; length < 250; ++length) {
        const unsigned char c = static_cast<unsigned char>(text[length]);
        if (c == 0) break;
        if (c < 0x20 || c > 0x7e) return {};
        slash = slash || c == '/' || c == '\\';
        dot = dot || c == '.';
    }
    return length >= 8 && length < 250 && slash && dot ? std::string(text, length) : std::string();
}

void NoteRead(HANDLE file, ULONG length, PLARGE_INTEGER offset) {
    if (t_inside) return;
    t_inside = true;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        const auto package = g_packages.find(file);
        if (package != g_packages.end() && g_out && g_reads < 4000) {
            void* frames[40]{};
            const USHORT count = RtlCaptureStackBackTrace(1, 40, frames, nullptr);
            const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            unsigned long long key = 1469598103934665603ull;
            std::wstring stack;
            for (USHORT i = 0; i < count; ++i) {
                const auto address = reinterpret_cast<uintptr_t>(frames[i]);
                if (address < base || address - base > 0x10000000) continue;
                key = (key ^ (address - base)) * 1099511628211ull;
                wchar_t word[24];
                swprintf_s(word, L" %llx", static_cast<unsigned long long>(address - base));
                stack += word;
            }
            ++g_reads;
            // Every read is listed; its stack and the paths on it only the first time that stack is seen.
            std::fwprintf(g_out, L"%llu\tread\t%ls\t%lld\t%lu\tthread %lu\tstack %llx", GetTickCount64(), package->second.c_str(),
                offset ? offset->QuadPart : -1, length, GetCurrentThreadId(), key);
            if (g_stacks.insert(key).second) {
                std::fwprintf(g_out, L"\t%ls\t", stack.c_str());
                const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
                const auto* top = static_cast<const uintptr_t*>(tib->StackBase);
                const auto* slot = reinterpret_cast<const uintptr_t*>(frames) + 40;
                int found = 0;
                for (int index = 0; slot < top && index < 0x600 && found < 12; ++slot, ++index) {
                    const std::string path = PathAt(reinterpret_cast<const char*>(*slot));
                    if (path.empty()) continue;
                    ++found;
                    std::fwprintf(g_out, L" +%x:%hs", index * 8, path.c_str());
                }
            }
            std::fwprintf(g_out, L"\n");
            std::fflush(g_out);
        }
    }
    t_inside = false;
}

LONG NTAPI HookNtRead(HANDLE file, HANDLE event, PVOID routine, PVOID context, PVOID status, PVOID buffer, ULONG length, PLARGE_INTEGER offset, PULONG key) {
    NoteRead(file, length, offset);
    return g_ntRead(file, event, routine, context, status, buffer, length, offset, key);
}

void NotePackage(const NtObject* object, PHANDLE handle, LONG status) {
    if (status < 0 || !handle || !object || !object->name || !object->name->text) return;
    const std::wstring path(object->name->text, object->name->length / sizeof(wchar_t));
    if (path.size() < 8 || path.compare(path.size() - 8, 8, L".sdfdata") != 0) return;
    std::lock_guard<std::mutex> guard(g_lock);
    g_packages[*handle] = path.substr(path.find_last_of(L'\\') + 1);
}

LONG NTAPI HookNtCreate(PHANDLE handle, ACCESS_MASK access, NtObject* object, PVOID status, PLARGE_INTEGER size, ULONG attributes, ULONG share,
                        ULONG disposition, ULONG options, PVOID extended, ULONG extendedLength) {
    const LONG result = g_ntCreate(handle, access, object, status, size, attributes, share, disposition, options, extended, extendedLength);
    NoteNt(L"nt-create", object, result);
    NotePackage(object, handle, result);
    return result;
}

LONG NTAPI HookNtOpen(PHANDLE handle, ACCESS_MASK access, NtObject* object, PVOID status, ULONG share, ULONG options) {
    const LONG result = g_ntOpen(handle, access, object, status, share, options);
    NoteNt(L"nt-open", object, result);
    NotePackage(object, handle, result);
    return result;
}

LONG NTAPI HookNtQuery(NtObject* object, PVOID out) {
    const LONG result = g_ntQuery(object, out);
    NoteNt(L"nt-attributes", object, result);
    return result;
}

LONG NTAPI HookNtQueryFull(NtObject* object, PVOID out) {
    const LONG result = g_ntQueryFull(object, out);
    NoteNt(L"nt-attributes", object, result);
    return result;
}

template <typename T>
void Add(const char* name, T detour, T* original, const wchar_t* module = L"kernelbase.dll") {
    LPVOID target = nullptr;
    if (MH_CreateHookApiEx(module, name, reinterpret_cast<LPVOID>(detour), reinterpret_cast<LPVOID*>(original), &target) == MH_OK) MH_EnableHook(target);
}

}  // namespace

void InstallFileTrace() {
    wchar_t file[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"BATTLECAT_DEBUG_TRACE_FILES", file, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return;
    g_out = _wfsopen(file, L"w, ccs=UTF-8", _SH_DENYNO);
    if (!g_out) return;
    wchar_t level[8]{};
    if (GetEnvironmentVariableW(L"BATTLECAT_DEBUG_TRACE_LEVEL", level, 8) > 0 && level[0] == L'w') {
        Add("CreateFileW", &HookCreateFile, &g_createFile);
        Add("GetFileAttributesW", &HookAttributes, &g_attributes);
        Add("GetFileAttributesExW", &HookAttributesEx, &g_attributesEx);
        Add("FindFirstFileExW", &HookFindFirst, &g_findFirst);
        return;
    }
    Add("NtCreateFile", &HookNtCreate, &g_ntCreate, L"ntdll.dll");
    Add("NtReadFile", &HookNtRead, &g_ntRead, L"ntdll.dll");
    Add("NtOpenFile", &HookNtOpen, &g_ntOpen, L"ntdll.dll");
    Add("NtQueryAttributesFile", &HookNtQuery, &g_ntQuery, L"ntdll.dll");
    Add("NtQueryFullAttributesFile", &HookNtQueryFull, &g_ntQueryFull, L"ntdll.dll");
}

}  // namespace bc::Mod
