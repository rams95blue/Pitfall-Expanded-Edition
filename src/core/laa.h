// Large Address Aware: the PE header flag (IMAGE_FILE_LARGE_ADDRESS_AWARE) that lets a 32-bit
// program use up to 4 GB of address space on 64-bit Windows (2 GB without it). It is read when the
// exe starts, so it can only be changed in the file, taking effect the next time the game starts.
#pragma once

namespace laa {

// The flag in the exe file on disk (-1: can't read the file).
int FileFlag(const char* exe);
// The flag of the running process (game only; false in the launcher).
bool Active();
// Set or clear the flag in the file (recomputes the PE checksum, keeps "<exe>.bak" of the original
// the first time). If the exe is the running game, it is renamed to "<exe>.old" (Windows allows
// renaming a running exe, not writing it) and a patched copy takes its name; the .old copy is deleted
// on the next start (Cleanup). On failure returns false and fills err.
bool Set(const char* exe, bool on, char* err, int errLen);
void Cleanup(const char* exe);
// Path of the game exe: the running module in game, the launcher sets it.
const char* GameExe();
void SetGameExe(const char* path);

}  // namespace laa
