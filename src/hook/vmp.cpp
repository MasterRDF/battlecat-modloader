#include "hook/vmp.h"
#include "diag/guarded_call.h"
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace bc::Hooking {

namespace {
struct PatchArgs { const uint8_t* neighbour; uint8_t* target; };

int PatchVirtualProtect(void* context) {
    const auto* args = static_cast<PatchArgs*>(context);
    const auto* neighbour = args->neighbour;
    auto* target = args->target;

    const uint8_t index = static_cast<uint8_t>(neighbour[4] - 1);
    const uint8_t stub[] = {0x4C, 0x8B, 0xD1, 0xB8, index};  // mov r10, rcx ; mov eax, <index>

    DWORD oldProtect = 0;
    if (!VirtualProtect(target, sizeof(stub), PAGE_EXECUTE_READWRITE, &oldProtect)) {
        return false;
    }
    std::memcpy(target, stub, sizeof(stub));
    DWORD restored = 0;
    VirtualProtect(target, sizeof(stub), oldProtect, &restored);
    FlushInstructionCache(GetCurrentProcess(), target, sizeof(stub));
    return true;
}
}

bool DisableVmpVirtualProtect() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) return false;
    PatchArgs args{
        reinterpret_cast<const uint8_t*>(GetProcAddress(ntdll, "NtQuerySection")),
        reinterpret_cast<uint8_t*>(GetProcAddress(ntdll, "NtProtectVirtualMemory"))
    };
    if (!args.neighbour || !args.target) return false;
    return GuardedCall(PatchVirtualProtect, &args) != 0;
}

}
