#pragma once

namespace bc::Diag {

// Records fatal exceptions and every self-termination of the process to logs\modloader_crash.log, before any other
// handler can swallow them. Call once, in the game process, after the hooking framework is up.
void InstallCrashTrace();

}
