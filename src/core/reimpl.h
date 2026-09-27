// Decompilation bookkeeping.
//
// Each function we reimplement in C++ registers itself with PTLE_REIMPL. At startup the
// original function's prologue is verified and a jmp to our version is written, so the
// game (including virtual calls through its vtables) runs our code instead. This is the
// incremental "hook-and-replace" model used by re3/reccmp-style decomps: the exe keeps
// working while more and more of it moves into source.
#pragma once
#include <cstdint>

namespace reimpl {

struct Entry {
    uintptr_t address;
    const void* function;
    const char* name;
    const char* prologue;  // expected original bytes, hex, ?? = wildcard
    bool (*enabled)();     // may be null = always
    Entry* next;
};

void Register(Entry* e);
int InstallAll();  // returns number installed
void Dump(const char* path);

}  // namespace reimpl

#define PTLE_REIMPL_IF(addr, fn, prologue, cond)                                                   \
    static ::reimpl::Entry _reimpl_##fn{addr, reinterpret_cast<const void*>(&fn), #fn, prologue,  \
                                        cond, nullptr};                                            \
    static const bool _reimpl_reg_##fn = (::reimpl::Register(&_reimpl_##fn), true)

#define PTLE_REIMPL(addr, fn, prologue) PTLE_REIMPL_IF(addr, fn, prologue, nullptr)
