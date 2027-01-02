#include "diag/guarded_call.h"
#include <windows.h>
#include <stdio.h>

static int succeeds(void* context) { return *(int*)context; }
static int faults(void* context) { return *(volatile int*)context; }

int main(void) {
    int value = 7;
    void* inaccessible = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    if (!inaccessible) return 1;
    int ok = GuardedCall(succeeds, &value) == 7 && GuardedCall(faults, inaccessible) == 0;
    VirtualFree(inaccessible, 0, MEM_RELEASE);
    if (!ok) { puts("guarded call test failed"); return 1; }
    puts("guarded call test passed");
    return 0;
}
