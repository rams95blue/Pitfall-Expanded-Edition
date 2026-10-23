// Verbose debug log. With [Debug] Verbose=1 the mod writes ptlefix_verbose.log next to the ini:
//   level      every level request and load, with how long the load took
//   resource   every resource the game reads from the archives (section, hash, size), with the
//              loose/pack replacements and the dataset copies the overlay serves
//   texture    textures created and hashed, replacements asked for, prepared and drawn
//   sound      sound buffers created, played and released (format, size)
//   movie      Bink calls on the movies and music
//   harry      Harry's state changes (number and name from the state table)
//   script     the script natives the game calls: the first calls of each, with name and arguments'
//              types, then a count per native every minute (which natives a level's scripts really use)
//   engine     the game's own messages (the engine log, [Debug] EngineLog, is turned on with it)
// The file is buffered and written every quarter second; it grows quickly (tens of MB per hour).
#include "verbose.h"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "config.h"
#include "log.h"
#include "patch.h"

namespace verbose {
namespace {
bool g_on = false;
FILE* g_f = nullptr;
CRITICAL_SECTION g_cs;
std::vector<char> g_buf;

DWORD WINAPI Flusher(void*) {
    for (;;) {
        Sleep(250);
        EnterCriticalSection(&g_cs);
        if (!g_buf.empty()) {
            std::fwrite(g_buf.data(), 1, g_buf.size(), g_f);
            std::fflush(g_f);
            g_buf.clear();
        }
        LeaveCriticalSection(&g_cs);
    }
}
}  // namespace

bool On() { return g_on; }

void Open(const char* path) {
    if (g_on || !g_cfg.verbose) return;
    g_f = std::fopen(path, "w");
    if (!g_f) return;
    InitializeCriticalSection(&g_cs);
    g_buf.reserve(1 << 20);
    g_on = true;
    std::fprintf(g_f, "ptlefix %s verbose log ([Debug] Verbose=1). [time] [thread] area: text\n", PTLEFIX_VERSION);
    std::fflush(g_f);
    HANDLE t = CreateThread(nullptr, 0, Flusher, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    LOG("verbose: writing %s", path);
}

void Log(const char* area, const char* fmt, ...) {
    if (!g_on) return;
    char line[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = std::snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] [%5lu] %-8s ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                          static_cast<unsigned long>(GetCurrentThreadId()), area);
    if (n < 0) return;
    va_list a;
    va_start(a, fmt);
    const int m = std::vsnprintf(line + n, sizeof(line) - n - 1, fmt, a);
    va_end(a);
    if (m < 0) return;
    n = std::min<int>(n + m, static_cast<int>(sizeof(line)) - 2);
    line[n++] = '\n';
    EnterCriticalSection(&g_cs);
    g_buf.insert(g_buf.end(), line, line + n);
    if (g_buf.size() > (8u << 20)) {  // the flusher fell behind: write now
        std::fwrite(g_buf.data(), 1, g_buf.size(), g_f);
        g_buf.clear();
    }
    LeaveCriticalSection(&g_cs);
}

// ---------------------------------------------------------------- script natives
// The 11 native tables (tools/script/ptlescript.py): records {name, parameter types, return type,
// fn} of 16 bytes in .data. Each fn is pointed at a small stub that counts the call and jumps on:
//   pushfd; pushad; push id; call Count; add esp,4; popad; popfd; jmp [orig]
// so registers and the stack reach the native exactly as before.
namespace {
struct Table {
    uintptr_t base;
    int count;
};
const Table kTables[] = {{0x8FBB10, 182}, {0x8FC9A8, 15}, {0x8FCAA8, 40}, {0x8FC728, 39}, {0x8FCD38, 43}, {0x8FCFF8, 15},
                         {0x8EEDE0, 400}, {0x8F06F0, 103}, {0x8F0FD0, 97}, {0x8F0D70, 37}, {0x8F15F0, 72}};
struct Native {
    const char* name;
    const char* sig;
    char ret;
    uintptr_t fn;
    volatile LONG calls;
    LONG logged;
    int table, index;
};
std::vector<Native> g_natives;
uintptr_t* g_orig = nullptr;  // per stub, the address to jump on to

void __cdecl Count(uint32_t id) {
    if (id >= g_natives.size()) return;
    Native& n = g_natives[id];
    const LONG c = InterlockedIncrement(&n.calls);
    if (c <= 3) Log("script", "%d:%d %s(%s) -> %c  (call %ld)", n.table, n.index, n.name, n.sig, n.ret ? n.ret : ' ', static_cast<long>(c));
}

DWORD WINAPI ScriptStats(void*) {
    std::vector<LONG> last(g_natives.size(), 0);
    for (;;) {
        Sleep(60000);
        // the natives called in the last minute, most first
        std::vector<std::pair<LONG, size_t>> d;
        for (size_t i = 0; i < g_natives.size(); ++i) {
            const LONG c = g_natives[i].calls;
            if (c != last[i]) d.push_back({c - last[i], i});
            last[i] = c;
        }
        std::sort(d.begin(), d.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        Log("script", "natives called in the last minute: %u different", static_cast<unsigned>(d.size()));
        for (size_t k = 0; k < d.size() && k < 60; ++k) {
            const Native& n = g_natives[d[k].second];
            Log("script", "  %8ld  %d:%d %s(%s)", static_cast<long>(d[k].first), n.table, n.index, n.name, n.sig);
        }
    }
}
bool Readable(uintptr_t p) { return p >= 0x401000 && p < 0x95B000; }
}  // namespace

void HookScriptNatives() {
    if (!g_on) return;
    for (int t = 0; t < 11; ++t)
        for (int i = 0; i < kTables[t].count; ++i) {
            const uintptr_t rec = kTables[t].base + static_cast<uintptr_t>(i) * 16;
            Native n = {};
            uintptr_t name, sig, ret, fn;
            std::memcpy(&name, reinterpret_cast<void*>(rec), 4);
            std::memcpy(&sig, reinterpret_cast<void*>(rec + 4), 4);
            std::memcpy(&ret, reinterpret_cast<void*>(rec + 8), 4);
            std::memcpy(&fn, reinterpret_cast<void*>(rec + 12), 4);
            if (!Readable(name) || !Readable(fn)) continue;
            n.name = reinterpret_cast<const char*>(name);
            n.sig = Readable(sig) ? reinterpret_cast<const char*>(sig) : "";
            n.ret = static_cast<char>(ret >= 32 && ret < 127 ? ret : '?');
            n.fn = fn;
            n.table = t, n.index = i;
            g_natives.push_back(n);
        }
    const size_t count = g_natives.size();
    if (!count) return;
    g_orig = new uintptr_t[count];
    const size_t stubSize = 32;
    uint8_t* code = static_cast<uint8_t*>(VirtualAlloc(nullptr, count * stubSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!code) return;
    size_t hooked = 0;
    for (size_t k = 0; k < count; ++k) {
        const Native& n = g_natives[k];
        g_orig[k] = n.fn;
        uint8_t* s = code + k * stubSize;
        size_t o = 0;
        s[o++] = 0x9C;                                   // pushfd
        s[o++] = 0x60;                                   // pushad
        s[o++] = 0x68;                                   // push id
        const uint32_t id = static_cast<uint32_t>(k);
        std::memcpy(s + o, &id, 4), o += 4;
        s[o++] = 0xE8;                                   // call Count
        const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&Count) - (reinterpret_cast<uintptr_t>(s) + o + 4));
        std::memcpy(s + o, &rel, 4), o += 4;
        s[o++] = 0x83, s[o++] = 0xC4, s[o++] = 0x04;    // add esp,4
        s[o++] = 0x61;                                   // popad
        s[o++] = 0x9D;                                   // popfd
        s[o++] = 0xFF, s[o++] = 0x25;                    // jmp [g_orig + k]
        const uint32_t at = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_orig[k]));
        std::memcpy(s + o, &at, 4), o += 4;
        const uintptr_t rec = kTables[n.table].base + static_cast<uintptr_t>(n.index) * 16 + 12;
        const uint32_t stub = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(s));
        if (patch::Write(rec, &stub, 4)) ++hooked;
    }
    FlushInstructionCache(GetCurrentProcess(), code, count * stubSize);
    HANDLE t = CreateThread(nullptr, 0, ScriptStats, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    Log("script", "%u natives counted (11 tables)", static_cast<unsigned>(hooked));
    LOG("verbose: %u script natives counted", static_cast<unsigned>(hooked));
}
}  // namespace verbose
