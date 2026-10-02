// Low-level code/data patching helpers for the 32-bit game image.
// Every patch verifies the bytes it expects before writing, so a different
// game build fails loudly instead of corrupting code.
#pragma once
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <windows.h>

namespace patch {

// Compare memory at `addr` against `expected` (-1 = wildcard byte).
bool Matches(uintptr_t addr, std::initializer_list<int> expected);
bool MatchesHex(uintptr_t addr, const char* hex);  // "55 8B EC ?? 51"

bool Write(uintptr_t addr, const void* data, size_t size);
template <typename T>
bool WriteValue(uintptr_t addr, T value) { return Write(addr, &value, sizeof(T)); }

// E9 rel32 at `at` jumping to `to`. `total` bytes are covered, the rest NOP'd.
bool Jmp(uintptr_t at, const void* to, size_t total = 5);
// Replace an `E8 rel32` call's target (verifies the E8 opcode).
bool RedirectCall(uintptr_t callSite, const void* to);
// Turn `FF 15 [iat]` (6 bytes) into `E8 rel32; 90`, verifying the IAT slot.
bool RedirectIndirectCall(uintptr_t callSite, uintptr_t iatSlot, const void* to);

// Hook a whole function by writing a jmp at its entry, after checking its prologue.
bool ReplaceFunction(uintptr_t fn, const char* expectedPrologueHex, const void* to);

// Classic detour: verify `prologueHex` (whole instructions, no relative jumps/calls) at `fn`,
// copy it to an executable trampoline followed by a jmp back, then jmp fn -> `to`.
// Returns the trampoline (call it to run the original), or nullptr.
void* Detour(uintptr_t fn, const char* prologueHex, const void* to);

// Patch one COM vtable slot; returns the previous pointer (or nullptr on failure).
void* VtableSwap(void* comObject, size_t slot, void* replacement);

}  // namespace patch
