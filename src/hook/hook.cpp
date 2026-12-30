#include "hook/hook.h"
#include <MinHook.h>

namespace bc::Hooking {

// May be called more than once: DllMain calls it before it holds the game's archive reads, the worker calls it again.
bool Init() {
    const MH_STATUS status = MH_Initialize();
    return status == MH_OK || status == MH_ERROR_ALREADY_INITIALIZED;
}

void Shutdown() {
    MH_Uninitialize();
}

bool Create(void* target, void* detour, void** original) {
    return MH_CreateHook(target, detour, original) == MH_OK;
}

bool Enable(void* target) {
    return MH_EnableHook(target) == MH_OK;
}

bool Disable(void* target) {
    return MH_DisableHook(target) == MH_OK;
}

bool Remove(void* target) {
    return MH_RemoveHook(target) == MH_OK;
}

}
