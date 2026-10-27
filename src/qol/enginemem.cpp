// The engine's own memory and a level-load hang.
//
// The engine allocates one block at start-up (0x64FDF3: malloc(0x5C00000), 92 MB) and runs its own
// heap in it (manager 0x917848, init 0x6167E0 -> 0x700660; block headers keep the size in 31 bits,
// so the heap can be any size). Every level, its dataset, models, textures and sounds come out of
// that block, and ptlefix's replacements (larger textures from the Wii version and the Xbox
// prototype, the mods\res files copied into each level's dataset) make levels bigger than the
// original budget. After a long session (many levels, a fragmented heap) a big level could no
// longer be loaded: seen once going from Twin Villages to Flooded Monkey Courtyard, a 14 s hang on
// the loading screen and then a crash in the engine's string reader (0x6EB250).
//
// [System] EngineHeapMB (default 192): the size of that block. The process is large-address-aware
// (laa.cpp), so a bigger block costs only address space the game never used.
//
// The string reader itself: EStream >> string (0x6EB250, thiscall(buffer, max), ret 8) reads one
// character at a time until a NUL, but keeps the last character when a read fails, so a stream that
// ran out of data (a resource cut short) made it loop until its counter wrapped round (2^31 reads)
// and wrote far outside the buffer. The replacement stops at the end of the data, logs it, and
// otherwise does exactly what the original does.
//
// enginemem::Log() writes the heap's free space and largest free block to ptlefix.log at each level
// load, to see how close a session comes to the limit.
#include <windows.h>

#include <cstdint>
#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace enginemem {
namespace {

constexpr uintptr_t kHeap = 0x917848;
using Free_t = void(__thiscall*)(void*, uint32_t* total, uint32_t* largest);
const auto HeapFree_ = reinterpret_cast<Free_t>(0x6179B0);
uint32_t g_heapBytes = 0x5C00000;
volatile LONG g_cut = 0;

// EStream >> char*: thiscall(buffer, max) ret 8; the stream's virtual +8 reads n bytes
int __fastcall ReadString(void* stream, void*, char* buf, int max) {
    using Read_t = void(__thiscall*)(void*, void*, int);
    const Read_t read = reinterpret_cast<Read_t>((*reinterpret_cast<void***>(stream))[2]);
    int i = 0;
    char c;
    do {
        c = 0;  // a failed read ends the string (the original kept the last character and looped)
        read(stream, &c, 1);
        if (i < max) buf[i] = c;
        ++i;
        if (c && i > max + (1 << 20)) {  // a megabyte of string: no string in this game is that long
            if (InterlockedIncrement(&g_cut) <= 5) LOG("enginemem: a string in a resource never ended (stream past its data); cut");
            c = 0;
        }
    } while (c);
    if (i > max) {  // too long: cut like the original (at most 80 characters kept)
        const int m = max < 0x50 ? max : 0x50;
        if (m > 0) buf[m - 1] = 0;
    }
    return i;
}

// ---- lock watch: the engine's mutexes (vtable 0x8B0F60: +4 Lock(timeout) 0x700050, +0xC Unlock
// 0x700080, each forwarding to a semaphore of count 1 at +4, so not recursive). Two are watched: the
// voice manager's (0x9231BC, every voice function takes it) and the scheduler's (0x923D28 +0x90).
// If a thread waits on one for more than 5 s, ptlefix.log says who took it last and from where
// ("HANG: ..."), the evidence for a lock left held (seen as a freeze right after a sound started).
struct Watch {
    uintptr_t lock;
    const char* name;
    volatile LONG owner;
    volatile uintptr_t ownerRet;
    volatile LONG waiter;
    volatile uintptr_t waiterRet;
    volatile DWORD waitSince;
    volatile LONG locks, unlocks;
    volatile uintptr_t lastUnlockRet;
    volatile LONG lastUnlockBy;
    bool told;
};
Watch g_watch[] = {
    {0x9231BC, "voice manager", 0, 0, 0, 0, 0, 0, 0, 0, 0, false},
    {0x923D28 + 0x90, "scheduler", 0, 0, 0, 0, 0, 0, 0, 0, 0, false},
};
Watch* WatchOf(void* self) {
    for (Watch& w : g_watch)
        if (reinterpret_cast<uintptr_t>(self) == w.lock) return &w;
    return nullptr;
}
// The watched locks are waited on here, not through the engine's wait (WaitForSingleObjectEx,
// alertable, retried on WAIT_IO_COMPLETION): a plain wait in 2 s steps. If a wait goes on while every
// take of the lock has been released (nobody holds it by the counts) for two steps in a row, the
// semaphore lost its count: it is released once and the game goes on (logged as HANG ... recovered).
// Seen under Wine: the voice lock at 0 with 4727 takes and 4727 releases, the game frozen for good.
bool WaitWatched(Watch* w, void* self, int timeout) {
    const HANDLE h = *reinterpret_cast<HANDLE*>(static_cast<char*>(self) + 8);
    const DWORD t0 = GetTickCount();
    int stuck = 0;
    for (;;) {
        DWORD step = 2000;
        if (timeout >= 0) {
            const DWORD gone = GetTickCount() - t0;
            if (gone >= static_cast<DWORD>(timeout)) step = 0;
            else if (static_cast<DWORD>(timeout) - gone < step) step = static_cast<DWORD>(timeout) - gone;
        }
        const DWORD r = WaitForSingleObject(h, step);
        if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) return true;
        if (r != WAIT_TIMEOUT) return false;
        if (timeout >= 0 && GetTickCount() - t0 >= static_cast<DWORD>(timeout)) return false;
        if (w->locks == w->unlocks && w->owner == 0) {
            if (++stuck >= 2) {
                ReleaseSemaphore(h, 1, nullptr);
                LOG("HANG: the engine's %s lock was free by every count but could not be taken for %lu s: released, the game goes on",
                    w->name, (GetTickCount() - t0) / 1000);
                stuck = 0;
            }
        } else {
            stuck = 0;
        }
    }
}
bool __fastcall Lock_H(void* self, void*, int timeout) {
    Watch* w = WatchOf(self);
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    const LONG me = static_cast<LONG>(GetCurrentThreadId());
    bool ok;
    if (w) {
        w->waiterRet = ret, w->waitSince = GetTickCount(), w->waiter = me;
        ok = WaitWatched(w, self, timeout);
        InterlockedCompareExchange(&w->waiter, 0, me);
        if (ok) w->owner = me, w->ownerRet = ret, InterlockedIncrement(&w->locks);
        w->told = false;
    } else {
        void* inner = static_cast<char*>(self) + 4;
        void** vt = *static_cast<void***>(inner);
        ok = reinterpret_cast<bool(__thiscall*)(void*, int)>(vt[1])(inner, timeout);
    }
    return ok;
}
void __fastcall Unlock_H(void* self, void*) {
    if (Watch* w = WatchOf(self)) {
        w->lastUnlockRet = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
        w->lastUnlockBy = static_cast<LONG>(GetCurrentThreadId());
        w->owner = 0;
        InterlockedIncrement(&w->unlocks);
    }
    void* inner = static_cast<char*>(self) + 4;
    void** vt = *static_cast<void***>(inner);
    reinterpret_cast<void(__thiscall*)(void*)>(vt[3])(inner);
}
// the type of the kernel object behind the lock's handle ("Semaphore" unless the handle was closed
// by someone else and reused: a double CloseHandle somewhere)
std::string HandleType(HANDLE h) {
    using Q_t = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static Q_t q = reinterpret_cast<Q_t>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryObject"));
    alignas(8) uint8_t buf[512] = {};
    ULONG n = 0;
    if (!q || q(h, 2, buf, sizeof(buf), &n) < 0) return "?";  // ObjectTypeInformation: UNICODE_STRING first
    const USHORT len = *reinterpret_cast<USHORT*>(buf);
    const wchar_t* w = *reinterpret_cast<wchar_t**>(buf + 4);
    std::string out;
    for (USHORT i = 0; w && i < len / 2 && i < 40; ++i) out.push_back(static_cast<char>(w[i]));
    return out;
}
HANDLE LockHandle(const Watch& w) { return *reinterpret_cast<HANDLE*>(w.lock + 8); }
DWORD WINAPI LockWatchdog(void*) {
    Sleep(5000);
    for (Watch& w : g_watch)
        if (*reinterpret_cast<uint32_t*>(w.lock) == 0x8B0F60)
            LOG("enginemem: %s lock handle %p (%s)", w.name, LockHandle(w), HandleType(LockHandle(w)).c_str());
    for (;;) {
        Sleep(1000);
        for (Watch& w : g_watch) {
            const LONG waiter = w.waiter;
            if (!waiter || w.told || GetTickCount() - w.waitSince < 5000) continue;
            w.told = true;
            LOG("HANG: thread %ld has waited %lu s for the engine's %s lock (from %08X); last taken by thread %ld from %08X, "
                "%ld taken / %ld released, last released by thread %ld from %08X",
                waiter, (GetTickCount() - w.waitSince) / 1000, w.name, static_cast<unsigned>(w.waiterRet), w.owner,
                static_cast<unsigned>(w.ownerRet), w.locks, w.unlocks, w.lastUnlockBy, static_cast<unsigned>(w.lastUnlockRet));
            LOG("HANG: the lock's handle %p is now a %s", LockHandle(w), HandleType(LockHandle(w)).c_str());
        }
    }
}

}  // namespace

void Log(const char* when) {
    uint32_t total = 0, largest = 0;
    if (*reinterpret_cast<const uint32_t*>(kHeap + 4) == 0) return;  // not set up yet
    HeapFree_(reinterpret_cast<void*>(kHeap), &total, &largest);
    LOG("enginemem: %s: engine heap %u of %u MB free, largest free block %u MB", when, total >> 20, g_heapBytes >> 20, largest >> 20);
}

void Install() {
    // the heap block's size: the malloc and the heap init each push it
    const int mb = g_cfg.engineHeapMB;
    if (mb > 92 && patch::MatchesHex(0x64FDF3, "68 00 00 C0 05 E8") && patch::MatchesHex(0x64FE0B, "68 00 00 C0 05 8B")) {
        const uint32_t bytes = static_cast<uint32_t>(mb) << 20;
        if (patch::WriteValue<uint32_t>(0x64FDF4, bytes) && patch::WriteValue<uint32_t>(0x64FE0C, bytes)) {
            g_heapBytes = bytes;
            LOG("enginemem: engine heap %d MB (the original 92 MB)", mb);
        }
    }
    if (patch::ReplaceFunction(0x700050, "55 8B EC 83 EC 08 89 4D F8", reinterpret_cast<void*>(&Lock_H)) &&
        patch::ReplaceFunction(0x700080, "55 8B EC 51 89 4D FC", reinterpret_cast<void*>(&Unlock_H))) {
        if (HANDLE t = CreateThread(nullptr, 0, LockWatchdog, nullptr, 0, nullptr)) CloseHandle(t);
        LOG("enginemem: voice and scheduler locks watched (HANG lines if one is held too long)");
    }
    if (patch::ReplaceFunction(0x6EB250, "55 8B EC 83 EC 10 89 4D F4 C7 45 F8 00 00 00 00", reinterpret_cast<void*>(&ReadString)))
        LOG("enginemem: string reader stops at the end of a stream");
}

}  // namespace enginemem
