#include "patch.h"

#include <cstdlib>
#include <cstring>
#include <vector>

#include "log.h"

namespace patch {
namespace {

class Unprotect {
public:
    Unprotect(uintptr_t addr, size_t size) : addr_(addr), size_(size) {
        ok_ = VirtualProtect(reinterpret_cast<void*>(addr_), size_, PAGE_EXECUTE_READWRITE, &old_) != 0;
    }
    ~Unprotect() {
        if (ok_) {
            DWORD tmp;
            VirtualProtect(reinterpret_cast<void*>(addr_), size_, old_, &tmp);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(addr_), size_);
        }
    }
    bool ok() const { return ok_; }

private:
    uintptr_t addr_;
    size_t size_;
    DWORD old_ = 0;
    bool ok_;
};

std::vector<int> ParseHex(const char* hex) {
    std::vector<int> out;
    for (const char* p = hex; *p;) {
        while (*p == ' ') ++p;
        if (!*p) break;
        if (p[0] == '?') {
            out.push_back(-1);
            p += (p[1] == '?') ? 2 : 1;
            continue;
        }
        char buf[3] = {p[0], p[1], 0};
        out.push_back(static_cast<int>(strtoul(buf, nullptr, 16)));
        p += 2;
    }
    return out;
}

bool MatchesVec(uintptr_t addr, const std::vector<int>& expected) {
    const auto* mem = reinterpret_cast<const uint8_t*>(addr);
    for (size_t i = 0; i < expected.size(); ++i) {
        if (expected[i] >= 0 && mem[i] != static_cast<uint8_t>(expected[i])) return false;
    }
    return true;
}

}  // namespace

bool Matches(uintptr_t addr, std::initializer_list<int> expected) {
    return MatchesVec(addr, std::vector<int>(expected));
}

bool MatchesHex(uintptr_t addr, const char* hex) { return MatchesVec(addr, ParseHex(hex)); }

bool Write(uintptr_t addr, const void* data, size_t size) {
    Unprotect u(addr, size);
    if (!u.ok()) {
        LOG("patch: VirtualProtect failed at %08X", static_cast<unsigned>(addr));
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(addr), data, size);
    return true;
}

bool Jmp(uintptr_t at, const void* to, size_t total) {
    if (total < 5) return false;
    std::vector<uint8_t> code(total, 0x90);
    code[0] = 0xE9;
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - (at + 5));
    std::memcpy(&code[1], &rel, 4);
    return Write(at, code.data(), code.size());
}

bool RedirectCall(uintptr_t callSite, const void* to) {
    if (*reinterpret_cast<const uint8_t*>(callSite) != 0xE8) {
        LOG("patch: %08X is not an E8 call", static_cast<unsigned>(callSite));
        return false;
    }
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - (callSite + 5));
    return Write(callSite + 1, &rel, 4);
}

bool RedirectIndirectCall(uintptr_t callSite, uintptr_t iatSlot, const void* to) {
    const auto* p = reinterpret_cast<const uint8_t*>(callSite);
    uint32_t slot;
    std::memcpy(&slot, p + 2, 4);
    if (p[0] != 0xFF || p[1] != 0x15 || slot != iatSlot) {
        LOG("patch: %08X is not call [%08X]", static_cast<unsigned>(callSite), static_cast<unsigned>(iatSlot));
        return false;
    }
    uint8_t code[6] = {0xE8, 0, 0, 0, 0, 0x90};
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - (callSite + 5));
    std::memcpy(&code[1], &rel, 4);
    return Write(callSite, code, sizeof(code));
}

bool ReplaceFunction(uintptr_t fn, const char* expectedPrologueHex, const void* to) {
    if (!MatchesHex(fn, expectedPrologueHex)) {
        LOG("patch: prologue mismatch at %08X, not hooking", static_cast<unsigned>(fn));
        return false;
    }
    return Jmp(fn, to, 5);
}

void* VtableSwap(void* comObject, size_t slot, void* replacement) {
    auto** vtbl = *reinterpret_cast<void***>(comObject);
    void* old = vtbl[slot];
    if (old == replacement) return old;
    if (!Write(reinterpret_cast<uintptr_t>(&vtbl[slot]), &replacement, sizeof(void*))) return nullptr;
    return old;
}

namespace {
struct DevHook {
    size_t slot;
    void* fn;
    void** orig;
};
std::vector<DevHook> g_devHooks;
void** volatile g_hookedVt = nullptr;
CRITICAL_SECTION* DevLock() {
    static CRITICAL_SECTION cs;
    static bool init = false;
    if (!init) {
        InitializeCriticalSection(&cs);
        init = true;
    }
    return &cs;
}
}  // namespace

void* DeviceHook(void* device, size_t slot, void* replacement, void* orig) {
    EnterCriticalSection(DevLock());
    void* old = VtableSwap(device, slot, replacement);
    if (old) {
        if (orig) *static_cast<void**>(orig) = old;
        bool known = false;
        for (const DevHook& h : g_devHooks) known |= h.slot == slot && h.fn == replacement;
        if (!known) g_devHooks.push_back({slot, replacement, static_cast<void**>(orig)});
        g_hookedVt = *reinterpret_cast<void***>(device);
    }
    LeaveCriticalSection(DevLock());
    return old;
}

namespace {
HMODULE ModuleOf(const void* p) {
    HMODULE m = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(p), &m);
    return m;
}
bool IsOurs(const void* p) {
    for (const DevHook& h : g_devHooks)
        if (h.fn == p) return true;
    return false;
}
}  // namespace

// Put every remembered hook back where it belongs. Two ways native d3d9 loses them:
//  - the device gets another vtable (all slots back to the runtime at once), and
//  - the runtime rewrites entries of the *same* table (Windows 10 d3d9 keeps a per-device copy of the
//    table on the heap and refills it shortly after CreateDevice): some slots point at d3d9.dll
//    again, and a hook made afterwards on such a slot chains straight to the runtime, cutting the
//    earlier hooks of that slot out.
// Per slot, the chain is rebuilt in hook order (runtime <- first hook <- ... <- last) whenever the
// table entry or a link is not what it should be. A slot whose entry points into another module
// (an overlay that hooked over ours and chains to it) is left alone.
int RehookDevice(void* device) {
    if (!device || IsBadReadPtr(device, 4)) return 0;
    void** vt = *reinterpret_cast<void***>(device);
    if (!vt || IsBadReadPtr(vt, 120 * sizeof(void*))) return 0;
    EnterCriticalSection(DevLock());
    int n = 0;
    const bool newTable = vt != g_hookedVt;
    bool done[128] = {};
    for (size_t i = 0; i < g_devHooks.size(); ++i) {
        const size_t slot = g_devHooks[i].slot;
        if (slot >= 128 || done[slot]) continue;
        done[slot] = true;
        // this slot's hooks, in the order they were made
        std::vector<const DevHook*> chain;
        for (const DevHook& h : g_devHooks)
            if (h.slot == slot) chain.push_back(&h);
        void* cur = vt[slot];
        bool ok = !newTable && cur == chain.back()->fn;
        for (size_t k = 1; ok && k < chain.size(); ++k)
            ok = chain[k]->orig && *chain[k]->orig == chain[k - 1]->fn;
        if (ok && chain[0]->orig && IsOurs(*chain[0]->orig)) ok = false;
        if (ok) continue;
        // the runtime's function: the entry itself, or the end of the chain it starts
        void* base = cur;
        for (int guard = 0; guard < 16 && IsOurs(base); ++guard) {
            const DevHook* hk = nullptr;
            for (const DevHook* c : chain)
                if (c->fn == base) hk = c;
            if (!hk || !hk->orig) break;
            base = *hk->orig;
        }
        if (IsOurs(base)) continue;  // cannot tell where the runtime is: leave it
        // an entry in a foreign module that is not the runtime we wrapped: someone else's hook
        if (!newTable && !IsOurs(cur) && chain[0]->orig && *chain[0]->orig && ModuleOf(cur) != ModuleOf(*chain[0]->orig)) continue;
        void* prev = base;
        for (const DevHook* c : chain) {
            if (c->orig) *c->orig = prev;
            prev = c->fn;
        }
        if (cur != prev && Write(reinterpret_cast<uintptr_t>(&vt[slot]), &prev, sizeof(prev))) ++n;
        else if (cur == prev) ++n;  // only a link was repaired
    }
    g_hookedVt = vt;
    LeaveCriticalSection(DevLock());
    return n;
}

// test aid ([Debug] SimulateHookLoss): put the runtime's functions back into every hooked slot,
// the way native d3d9 rewrites its table, so RehookDevice can be checked under Wine / DXVK
int DebugResetTable(void* device) {
    if (!device || IsBadReadPtr(device, 4)) return 0;
    void** vt = *reinterpret_cast<void***>(device);
    EnterCriticalSection(DevLock());
    int n = 0;
    bool done[128] = {};
    for (const DevHook& h : g_devHooks) {
        if (h.slot >= 128 || done[h.slot] || !h.orig) continue;
        done[h.slot] = true;
        void* base = *h.orig;  // the slot's first hook wraps the runtime
        if (base && !IsOurs(base) && Write(reinterpret_cast<uintptr_t>(&vt[h.slot]), &base, sizeof(base))) ++n;
    }
    LeaveCriticalSection(DevLock());
    return n;
}

void* HookedVtable() { return g_hookedVt; }
int DeviceHookCount() { return static_cast<int>(g_devHooks.size()); }

int DeviceHooks(void* device, HookInfo* out, int max) {
    if (!device || IsBadReadPtr(device, 4)) return 0;
    void** vt = *reinterpret_cast<void***>(device);
    EnterCriticalSection(DevLock());
    int n = 0;
    for (const DevHook& h : g_devHooks) {
        if (n >= max) break;
        out[n++] = {h.slot, h.fn, IsBadReadPtr(&vt[h.slot], 4) ? nullptr : vt[h.slot]};
    }
    LeaveCriticalSection(DevLock());
    return n;
}

void* Detour(uintptr_t fn, const char* prologueHex, const void* to) {
    if (!MatchesHex(fn, prologueHex)) {
        LOG("patch: detour %08X prologue mismatch", static_cast<unsigned>(fn));
        return nullptr;
    }
    size_t n = 0;  // bytes in the hex pattern
    for (const char* p = prologueHex; *p;) {
        while (*p == ' ') ++p;
        if (!*p) break;
        ++n;
        p += 2;
    }
    if (n < 5) return nullptr;
    auto* tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, n + 5, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return nullptr;
    std::memcpy(tramp, reinterpret_cast<const void*>(fn), n);
    tramp[n] = 0xE9;
    const int32_t rel = static_cast<int32_t>((fn + n) - (reinterpret_cast<uintptr_t>(tramp) + n + 5));
    std::memcpy(tramp + n + 1, &rel, 4);
    FlushInstructionCache(GetCurrentProcess(), tramp, n + 5);
    if (!Jmp(fn, to, n)) return nullptr;
    return tramp;
}

}  // namespace patch
