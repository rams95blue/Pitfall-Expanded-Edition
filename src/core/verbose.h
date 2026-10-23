// Verbose debug log ([Debug] Verbose=1): ptlefix_verbose.log, everything the mod sees the game do,
// for troubleshooting and for finding what to decompile next (see verbose.cpp).
#pragma once

namespace verbose {
bool On();
void Open(const char* path);
// one line: "[time] [thread] area: text"
void Log(const char* area, const char* fmt, ...);
// the script natives the game calls, counted (verbose.cpp hooks the 11 native tables)
void HookScriptNatives();
}  // namespace verbose
