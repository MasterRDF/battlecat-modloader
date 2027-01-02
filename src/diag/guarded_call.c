#include "diag/guarded_call.h"
#include <windows.h>

int GuardedCall(GuardedCallback callback, void* context) {
    __try {
        return callback(context);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
