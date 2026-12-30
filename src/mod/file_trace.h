#pragma once

// A list of the files the game asks Windows for, for finding out where it looks for loose files.
// BATTLECAT_DEBUG_TRACE_FILES names the file to write the list to; without it nothing is hooked.
namespace bc::Mod {

void InstallFileTrace();

}
