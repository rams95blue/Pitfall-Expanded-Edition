// Load profiler (see loadprof.h).
//
// A sampler thread suspends each of the game's threads in turn (every 4 ms), reads its instruction
// pointer and copies the top of its stack, and lets it go again. Nothing that takes a lock (the heap,
// the log) happens while a thread is suspended: samples go into a buffer allocated up front, and the
// stack is turned into a call chain afterwards (return addresses are the stack words that point just
// after a call instruction in a loaded module). At the end of the load each thread gets a line with
// where its time went by module, and its busiest call chains with module+offset (exports named for
// system DLLs), the game's own addresses as they are in the exe.
#include "loadprof.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "config.h"
#include "log.h"

namespace loadprof {
namespace {

constexpr int kFrames = 8;
constexpr int kStackBytes = 2048;
constexpr int kMaxSamples = 300000;
constexpr DWORD kIntervalMs = 4;
constexpr DWORD kMaxMs = 180000;

struct Sample {
    uint16_t thread;
    uint8_t nfr;
    uint8_t pad;
    uint32_t eip;
    uint32_t fr[kFrames];
};

struct Module {
    uintptr_t base, end;
    std::string name;
};

struct Thread {
    DWORD id;
    HANDLE h;
    uintptr_t start;
};

Sample* g_buf = nullptr;
volatile LONG g_count = 0;
volatile LONG g_running = 0;
volatile LONG g_stop = 0;
HANDLE g_thread = nullptr;
DWORD g_samplerId = 0, g_mainId = 0;
volatile DWORD g_presentId = 0;
char g_what[96] = "";
DWORD g_t0 = 0;
std::vector<Module> g_mods;
std::vector<Thread> g_threads;

bool Enabled() { return g_cfg.verbose || g_cfg.debugLoadProfile; }

void SnapModules() {
    g_mods.clear();
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (s == INVALID_HANDLE_VALUE) return;
    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    for (BOOL ok = Module32First(s, &me); ok; ok = Module32Next(s, &me))
        g_mods.push_back({reinterpret_cast<uintptr_t>(me.modBaseAddr), reinterpret_cast<uintptr_t>(me.modBaseAddr) + me.modBaseSize, me.szModule});
    CloseHandle(s);
    std::sort(g_mods.begin(), g_mods.end(), [](const Module& a, const Module& b) { return a.base < b.base; });
}

const Module* ModOf(uintptr_t a) {
    auto it = std::upper_bound(g_mods.begin(), g_mods.end(), a, [](uintptr_t v, const Module& m) { return v < m.base; });
    if (it == g_mods.begin()) return nullptr;
    --it;
    return a < it->end ? &*it : nullptr;
}

uintptr_t StartAddress(HANDLE h) {
    using Q_t = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static Q_t q = reinterpret_cast<Q_t>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread"));
    uintptr_t a = 0;
    if (q) q(h, 9, &a, sizeof(a), nullptr);  // ThreadQuerySetWin32StartAddress
    return a;
}

void SnapThreads() {
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (s == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te;
    te.dwSize = sizeof(te);
    const DWORD pid = GetCurrentProcessId();
    for (BOOL ok = Thread32First(s, &te); ok; ok = Thread32Next(s, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == g_samplerId) continue;
        bool known = false;
        for (const Thread& t : g_threads) known |= t.id == te.th32ThreadID;
        if (known || g_threads.size() >= 64) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (h) g_threads.push_back({te.th32ThreadID, h, StartAddress(h)});
    }
    CloseHandle(s);
}

// a stack word that is a return address: it points into a module, just after a call instruction
bool IsReturn(uint32_t v) {
    const Module* m = ModOf(v);
    if (!m || v < m->base + 8) return false;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(v);
    if (IsBadReadPtr(p - 7, 7)) return false;  // (a module unloaded since the snapshot)
    if (p[-5] == 0xE8) return true;                                                       // call rel32
    if (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10 && ((p[-5] >> 6) == 2 || (p[-5] & 0xC7) == 0x05)) return true;  // call [disp32] / [reg+disp32]
    if (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10 && (p[-2] >> 6) == 1) return true;        // call [reg+disp8]
    if (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10 && ((p[-1] >> 6) == 3 || ((p[-1] >> 6) == 0 && (p[-1] & 7) != 4 && (p[-1] & 7) != 5)))
        return true;                                                                      // call reg / [reg]
    if (p[-7] == 0xFF && (p[-6] & 0x38) == 0x10 && (p[-6] & 7) == 4 && (p[-6] >> 6) == 2) return true;  // call [sib+disp32]
    return false;
}

DWORD WINAPI SamplerMain(void*) {
    static uint8_t stack[kStackBytes];
    DWORD lastSnap = GetTickCount();
    while (!g_stop && GetTickCount() - g_t0 < kMaxMs) {
        if (GetTickCount() - lastSnap > 1000) {
            SnapThreads();
            lastSnap = GetTickCount();
        }
        for (size_t ti = 0; ti < g_threads.size() && g_count < kMaxSamples; ++ti) {
            const Thread& t = g_threads[ti];
            if (SuspendThread(t.h) == static_cast<DWORD>(-1)) continue;
            CONTEXT c;
            c.ContextFlags = CONTEXT_CONTROL;
            size_t n = 0;
            uint32_t eip = 0;
            if (GetThreadContext(t.h, &c)) {
                eip = c.Eip;
                MEMORY_BASIC_INFORMATION mbi;
                if (VirtualQuery(reinterpret_cast<void*>(c.Esp), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
                    const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                    n = std::min<size_t>(kStackBytes, end - c.Esp);
                    std::memcpy(stack, reinterpret_cast<void*>(c.Esp), n);
                }
            }
            ResumeThread(t.h);
            if (!eip) continue;
            Sample& s = g_buf[g_count];
            s.thread = static_cast<uint16_t>(ti);
            s.eip = eip;
            s.nfr = 0;
            for (size_t o = 0; o + 4 <= n && s.nfr < kFrames; o += 4) {
                uint32_t v;
                std::memcpy(&v, stack + o, 4);
                if (IsReturn(v)) s.fr[s.nfr++] = v;
            }
            InterlockedIncrement(&g_count);
        }
        Sleep(kIntervalMs);
    }
    return 0;
}

// ---- report
struct Exports {
    std::vector<std::pair<uintptr_t, std::string>> list;  // sorted by address
};
std::map<uintptr_t, Exports> g_exports;

const Exports& ExportsOf(const Module& m) {
    auto it = g_exports.find(m.base);
    if (it != g_exports.end()) return it->second;
    Exports& e = g_exports[m.base];
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m.base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return e;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(m.base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!d.VirtualAddress || !d.Size) return e;
    const auto* ed = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(m.base + d.VirtualAddress);
    const auto* names = reinterpret_cast<const DWORD*>(m.base + ed->AddressOfNames);
    const auto* ords = reinterpret_cast<const WORD*>(m.base + ed->AddressOfNameOrdinals);
    const auto* funcs = reinterpret_cast<const DWORD*>(m.base + ed->AddressOfFunctions);
    for (DWORD i = 0; i < ed->NumberOfNames; ++i) {
        const DWORD rva = funcs[ords[i]];
        if (rva >= d.VirtualAddress && rva < d.VirtualAddress + d.Size) continue;  // forwarder
        e.list.push_back({m.base + rva, reinterpret_cast<const char*>(m.base + names[i])});
    }
    std::sort(e.list.begin(), e.list.end());
    return e;
}

bool IsExe(const Module* m) { return m && m->base == reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)); }

std::string Name(uint32_t a) {
    const Module* m = ModOf(a);
    char buf[160];
    if (!m) {
        snprintf(buf, sizeof(buf), "%08X", a);
        return buf;
    }
    if (IsExe(m)) {
        snprintf(buf, sizeof(buf), "game %06X", a);
        return buf;
    }
    const Exports& e = ExportsOf(*m);
    auto it = std::upper_bound(e.list.begin(), e.list.end(), std::make_pair(static_cast<uintptr_t>(a), std::string("\xff")));
    if (it != e.list.begin()) {
        --it;
        if (a - it->first < 0x4000) {
            snprintf(buf, sizeof(buf), "%s!%s+%X", m->name.c_str(), it->second.c_str(), static_cast<unsigned>(a - it->first));
            return buf;
        }
    }
    snprintf(buf, sizeof(buf), "%s+%X", m->name.c_str(), static_cast<unsigned>(a - m->base));
    return buf;
}

// the function an address is in, for grouping: the export below it (system DLLs), or 16-byte buckets
uint32_t Bucket(uint32_t a) {
    const Module* m = ModOf(a);
    if (!m || IsExe(m)) return a & ~0xFu;
    const Exports& e = ExportsOf(*m);
    auto it = std::upper_bound(e.list.begin(), e.list.end(), std::make_pair(static_cast<uintptr_t>(a), std::string("\xff")));
    if (it != e.list.begin() && a - (it - 1)->first < 0x4000) return static_cast<uint32_t>((it - 1)->first);
    return a & ~0xFu;
}

void Report() {
    const LONG total = g_count;
    const DWORD ms = GetTickCount() - g_t0;
    LOG("loadprof: %s: %.1f s, %ld samples over %u threads (one per %lu ms each)", g_what, ms / 1000.0, static_cast<long>(total),
        static_cast<unsigned>(g_threads.size()), static_cast<unsigned long>(kIntervalMs));
    for (size_t ti = 0; ti < g_threads.size(); ++ti) {
        std::vector<const Sample*> ss;
        for (LONG i = 0; i < total; ++i)
            if (g_buf[i].thread == ti) ss.push_back(&g_buf[i]);
        if (ss.empty()) continue;
        const Thread& t = g_threads[ti];
        const char* role = t.id == g_mainId ? " main" : t.id == g_presentId ? " render (Present)" : "";
        // where it is, by module
        std::map<std::string, int> mods;
        for (const Sample* s : ss) {
            const Module* m = ModOf(s->eip);
            ++mods[m ? (IsExe(m) ? std::string("game") : m->name) : std::string("?")];
        }
        std::vector<std::pair<int, std::string>> mv;
        for (auto& kv : mods) mv.push_back({kv.second, kv.first});
        std::sort(mv.rbegin(), mv.rend());
        std::string line;
        for (size_t i = 0; i < mv.size() && i < 6; ++i) {
            char b[96];
            snprintf(b, sizeof(b), "%s%s %.0f%%", i ? ", " : "", mv[i].second.c_str(), 100.0 * mv[i].first / ss.size());
            line += b;
        }
        LOG("loadprof: thread %lu%s (starts at %s): %u samples: %s", static_cast<unsigned long>(t.id), role, Name(static_cast<uint32_t>(t.start)).c_str(),
            static_cast<unsigned>(ss.size()), line.c_str());
        // busiest call chains: the function it is in and the first four callers
        std::map<std::vector<uint32_t>, std::pair<int, const Sample*>> chains;
        for (const Sample* s : ss) {
            std::vector<uint32_t> k{Bucket(s->eip)};
            for (int i = 0; i < s->nfr && i < 4; ++i) k.push_back(s->fr[i]);
            auto& c = chains[k];
            if (!c.first) c.second = s;
            ++c.first;
        }
        std::vector<std::pair<int, const Sample*>> cv;
        for (auto& kv : chains) cv.push_back(kv.second);
        std::sort(cv.begin(), cv.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (size_t i = 0; i < cv.size() && i < 8; ++i) {
            if (cv[i].first * 50 < static_cast<int>(ss.size())) break;  // under 2%
            const Sample* s = cv[i].second;
            std::string chain = Name(s->eip);
            for (int f = 0; f < s->nfr && f < 6; ++f) chain += " < " + Name(s->fr[f]);
            LOG("loadprof:   %4.1f%% %s", 100.0 * cv[i].first / ss.size(), chain.c_str());
        }
    }
}

}  // namespace

void Start(const char* what) {
    if (!Enabled() || InterlockedCompareExchange(&g_running, 1, 0) != 0) return;
    if (!g_buf) g_buf = static_cast<Sample*>(VirtualAlloc(nullptr, sizeof(Sample) * kMaxSamples, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_buf) {
        g_running = 0;
        return;
    }
    lstrcpynA(g_what, what ? what : "load", sizeof(g_what));
    g_mainId = GetCurrentThreadId();
    g_count = 0;
    g_stop = 0;
    g_t0 = GetTickCount();
    for (const Thread& t : g_threads) CloseHandle(t.h);
    g_threads.clear();
    SnapModules();
    g_thread = CreateThread(nullptr, 0, &SamplerMain, nullptr, CREATE_SUSPENDED, &g_samplerId);
    if (!g_thread) {
        g_running = 0;
        return;
    }
    SnapThreads();
    SetThreadPriority(g_thread, THREAD_PRIORITY_ABOVE_NORMAL);
    ResumeThread(g_thread);
}

void Stop() {
    if (!g_running) return;
    g_stop = 1;
    WaitForSingleObject(g_thread, 2000);
    CloseHandle(g_thread);
    g_thread = nullptr;
    SnapModules();  // (modules loaded during the load)
    Report();
    for (const Thread& t : g_threads) CloseHandle(t.h);
    g_threads.clear();
    g_running = 0;
}

void NotePresentThread() { g_presentId = GetCurrentThreadId(); }

}  // namespace loadprof
