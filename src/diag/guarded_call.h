#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// The callback must not require C++ stack unwinding if a structured exception occurs.
typedef int (*GuardedCallback)(void* context);
int GuardedCall(GuardedCallback callback, void* context);

#ifdef __cplusplus
}
#endif
