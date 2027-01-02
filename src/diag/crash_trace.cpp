#include "diag/crash_trace.h"
#include <windows.h>
#ifdef _MSC_VER
#include <intrin.h>
#else
#define _ReturnAddress() __builtin_return_address(0)
#endif
#include <cstdio>
#include "hook/hook.h"

namespace bc::Diag {

namespace {

HANDLE g_file = INVALID_HANDLE_VALUE;
SRWLOCK g_lock = SRWLOCK_INIT;
volatile LONG g_exceptions = 0;
ULONGLONG g_start = 0;

using NtTerminateProcess_t = LONG(NTAPI*)(HANDLE, LONG);
NtTerminateProcess_t g_terminate = nullptr;

void Write(const char* text) {
    if (g_file == INVALID_HANDLE_VALUE) return;
    AcquireSRWLockExclusive(&g_lock);
    DWORD written = 0;
    WriteFile(g_file, text, static_cast<DWORD>(strlen(text)), &written, nullptr);
    WriteFile(g_file, "\r\n", 2, &written, nullptr);
    FlushFileBuffers(g_file);
    ReleaseSRWLockExclusive(&g_lock);
}

void Describe(DWORD64 address, char* out, size_t size) {
    HMODULE module = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &module) && module) {
        char path[MAX_PATH]{};
        GetModuleFileNameA(module, path, MAX_PATH);
        const char* name = path;
        for (const char* p = path; *p; ++p) {
            if (*p == '\\' || *p == '/') name = p + 1;
        }
        snprintf(out, size, "%s+0x%llx", name, address - reinterpret_cast<DWORD64>(module));
    } else {
        snprintf(out, size, "0x%llx (no module)", address);
    }
}

void WriteFrame(int index, DWORD64 address) {
    char where[320];
    char line[400];
    Describe(address, where, sizeof(where));
    snprintf(line, sizeof(line), "    #%02d %s", index, where);
    Write(line);
}

void Unwind(CONTEXT context) {
    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const DWORD64 low = reinterpret_cast<DWORD64>(tib->StackLimit);
    const DWORD64 high = reinterpret_cast<DWORD64>(tib->StackBase);
    for (int i = 0; i < 32 && context.Rip; ++i) {
        WriteFrame(i, context.Rip);
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
        if (function) {
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handlerData, &establisher, nullptr);
        } else {
            if (context.Rsp < low || context.Rsp + 8 > high) break;
            context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
            context.Rsp += 8;
        }
    }
}

// Return addresses left on the stack, for code with no unwind data (VMProtect, a driver) where Unwind stops early.
void ScanStack(DWORD64 rsp) {
    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const DWORD64 high = reinterpret_cast<DWORD64>(tib->StackBase);
    if (rsp < reinterpret_cast<DWORD64>(tib->StackLimit) || rsp >= high) return;
    Write("  stack scan (values that point into loaded code):");
    int found = 0;
    for (DWORD64 at = rsp & ~7ull; at + 8 <= high && at < rsp + 0x4000 && found < 24; at += 8) {
        const DWORD64 value = *reinterpret_cast<DWORD64*>(at);
        if (value < 0x10000) continue;
        HMODULE module = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCSTR>(value), &module) || !module) continue;
        WriteFrame(found++, value);
    }
}

bool IsFatal(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_IN_PAGE_ERROR:
    case 0xC0000374:  // heap corruption
    case 0xC0000409:  // fail fast
        return true;
    default:
        return false;
    }
}

LONG CALLBACK OnException(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    if (!IsFatal(record->ExceptionCode)) return EXCEPTION_CONTINUE_SEARCH;
    const LONG count = InterlockedIncrement(&g_exceptions);
    if (count > 16) return EXCEPTION_CONTINUE_SEARCH;

    char where[320];
    char line[600];
    Describe(reinterpret_cast<DWORD64>(record->ExceptionAddress), where, sizeof(where));
    snprintf(line, sizeof(line), "[+%llu ms] exception #%ld: code 0x%08lX at %s, thread %lu (first chance; the game may still handle it)",
             GetTickCount64() - g_start, count, record->ExceptionCode, where, GetCurrentThreadId());
    Write(line);
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2) {
        const ULONG_PTR kind = record->ExceptionInformation[0];
        snprintf(line, sizeof(line), "  %s address 0x%llx", kind == 0 ? "reading" : kind == 1 ? "writing" : "executing",
                 static_cast<unsigned long long>(record->ExceptionInformation[1]));
        Write(line);
    }
    const CONTEXT* c = info->ContextRecord;
    snprintf(line, sizeof(line), "  rax=%llx rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx r8=%llx r9=%llx rsp=%llx",
             c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->R8, c->R9, c->Rsp);
    Write(line);
    if (record->ExceptionCode != EXCEPTION_STACK_OVERFLOW) {
        Write("  unwound stack:");
        Unwind(*c);
        ScanStack(c->Rsp);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG NTAPI OnTerminate(HANDLE process, LONG status) {
    if (process == nullptr || process == GetCurrentProcess() || GetProcessId(process) == GetCurrentProcessId()) {
        char where[320];
        char line[600];
        Describe(reinterpret_cast<DWORD64>(_ReturnAddress()), where, sizeof(where));
        snprintf(line, sizeof(line), "[+%llu ms] the process ends itself: NtTerminateProcess(%s, status 0x%08lX) called from %s, thread %lu",
                 GetTickCount64() - g_start, process == nullptr ? "other threads" : "self", static_cast<unsigned long>(status), where,
                 GetCurrentThreadId());
        Write(line);
        void* frames[32]{};
        const USHORT count = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
        for (USHORT i = 0; i < count; ++i) WriteFrame(i, reinterpret_cast<DWORD64>(frames[i]));
    }
    return g_terminate(process, status);
}

}

void InstallCrashTrace() {
    g_start = GetTickCount64();
    wchar_t path[MAX_PATH]{};
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return;
    while (length > 0 && path[length - 1] != L'\\') --length;
    path[length] = L'\0';
    if (wcscat_s(path, L"logs") != 0) return;
    CreateDirectoryW(path, nullptr);
    if (wcscat_s(path, L"\\modloader_crash.log") != 0) return;
    g_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_file == INVALID_HANDLE_VALUE) return;

    AddVectoredExceptionHandler(1, OnException);

    bool hooked = false;
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        if (void* target = reinterpret_cast<void*>(GetProcAddress(ntdll, "NtTerminateProcess"))) {
            hooked = Hooking::Create(target, reinterpret_cast<void*>(&OnTerminate), reinterpret_cast<void**>(&g_terminate)) &&
                     Hooking::Enable(target);
        }
    }
    char line[200];
    snprintf(line, sizeof(line), "Crash trace on (process %lu). Exception handler: first. Exit hook: %s.", GetCurrentProcessId(),
             hooked ? "on" : "FAILED");
    Write(line);
}

}
