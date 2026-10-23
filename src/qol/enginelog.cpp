// The engine's own warnings, asserts and debug prints, to ptlefix_engine.log.
//
// The retail exe keeps the format strings of the developers' checks ("EICinematic:%s has invalid
// Start script", "FAILED Lookup on \"%s\"", "Warning: sound %s WAS NOT ADDED TO A DATASET!", ...),
// but the functions they were handed to were compiled out: all of them, and every other empty
// function of the program, were folded into one `push ebp; mov ebp,esp; pop ebp; ret` at 0x401D60
// (about 1960 call sites; the symbol tables give it the name of one of the empty constructors).
// Two shapes reach it with text:
//   assert(cond, "text %s", ...)   cond 0 or 1, then a string: printed when cond is 0
//   print("text %s", ...)          a string first
// Everything else (empty constructors, empty virtuals) passes through untouched. Each call site is
// written out at most 20 times; a count of the rest goes with the next line from it.
//
// [Debug] EngineLog=1 (off by default while it is being checked).
#include <windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/verbose.h"

extern "C" void __cdecl PtleEngineMsg(const uint32_t* frame);
// called in place of the empty function: the caller's frame is ret, arg0, arg1...
asm(".text\n"
    ".globl _PtleEngineThunk\n"
    "_PtleEngineThunk:\n"
    "    pushfl\n"
    "    pushal\n"
    "    leal 36(%esp), %eax\n"  // -> return address (8 regs + flags pushed)
    "    pushl %eax\n"
    "    call _PtleEngineMsg\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "    popfl\n"
    "    ret\n");
extern "C" void PtleEngineThunk();

namespace enginelog {
namespace {
uintptr_t g_lo = 0, g_hi = 0;  // the exe's data sections (where the strings are)
CRITICAL_SECTION g_cs;
FILE* g_f = nullptr;
std::unordered_map<uint32_t, uint32_t>* g_seen = nullptr;
volatile LONG g_inside = 0;

bool IsText(uintptr_t p) {
    if (p < g_lo || p >= g_hi) return false;
    const unsigned char* s = reinterpret_cast<const unsigned char*>(p);
    int n = 0;
    for (; n < 6; ++n) {
        if (!s[n]) break;
        if (s[n] < 0x20 && s[n] != '\n' && s[n] != '\t') return false;
        if (s[n] > 0x7E) return false;
    }
    return n >= 4;
}

// printf for the engine's arguments: %s pointers are checked, %f takes a double
void Format(char* out, size_t cap, const char* fmt, const uint32_t* args) {
    size_t o = 0;
    auto put = [&](const char* s) {
        while (*s && o + 1 < cap) out[o++] = *s++;
    };
    for (const char* p = fmt; *p && o + 1 < cap; ++p) {
        if (*p != '%') {
            out[o++] = *p == '\n' ? ' ' : *p;
            continue;
        }
        char spec[16] = "%";
        int k = 1;
        ++p;
        while (*p && std::strchr("-+ #0123456789.lhI", *p) && k < 12) spec[k++] = *p++;
        if (!*p) break;
        const char c = *p;
        spec[k++] = c;
        spec[k] = 0;
        char b[256];
        switch (c) {
            case '%': put("%"); break;
            case 's': {
                const char* s = reinterpret_cast<const char*>(*args++);
                if (!s) put("(null)");
                else if (IsBadReadPtr(s, 1)) put("(bad)");
                else {
                    lstrcpynA(b, s, 200);
                    put(b);
                }
                break;
            }
            case 'f': case 'g': case 'e': {
                double d;
                std::memcpy(&d, args, 8);
                args += 2;
                std::snprintf(b, sizeof(b), spec, d);
                put(b);
                break;
            }
            case 'd': case 'i': case 'u': case 'x': case 'X': case 'c': case 'p': case 'o':
                std::snprintf(b, sizeof(b), spec, *args++);
                put(b);
                break;
            default: put(spec); break;
        }
    }
    out[o] = 0;
}
}  // namespace
}  // namespace enginelog

volatile LONG g_calls = 0, g_texty = 0;
DWORD WINAPI StatsThread(void*) {  // a check that the stub is reached at all ([Debug] EngineLog)
    for (int i = 0; i < 4; ++i) {
        Sleep(60000);
        const uint8_t* c = reinterpret_cast<const uint8_t*>(0x401D60);
        LOG("enginelog: %ld calls through the stub, %ld with text (stub %02X %02X %02X %02X %02X)", static_cast<long>(g_calls), static_cast<long>(g_texty),
            c[0], c[1], c[2], c[3], c[4]);
    }
    return 0;
}
extern "C" void __cdecl PtleEngineMsg(const uint32_t* frame) {
    using namespace enginelog;
    const uint32_t ret = frame[0], a0 = frame[1], a1 = frame[2];
    InterlockedIncrement(&g_calls);
    if (IsText(a0) || IsText(a1)) InterlockedIncrement(&g_texty);
    const char* fmt = nullptr;
    const uint32_t* args = nullptr;
    // the condition is pushed as a whole register after `setne cl`: only its low byte counts
    if ((a0 & 0xFF) <= 1 && IsText(a1) && !IsText(a0)) {
        if (a0 & 0xFF) return;  // an assert that holds
        fmt = reinterpret_cast<const char*>(a1);
        args = frame + 3;
    } else if (IsText(a0)) {
        fmt = reinterpret_cast<const char*>(a0);
        args = frame + 2;
    } else {
        return;
    }
    if (InterlockedExchange(&g_inside, 1)) return;  // one at a time; a nested one is dropped
    EnterCriticalSection(&g_cs);
    uint32_t& n = (*g_seen)[ret];
    ++n;
    if (n <= 20 || (n & (n - 1)) == 0) {  // the first 20, then at powers of two
        char msg[600];
        Format(msg, sizeof(msg), fmt, args);
        SYSTEMTIME t;
        GetLocalTime(&t);
        std::fprintf(g_f, "[%02d:%02d:%02d.%03d] %08X %s%s", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, static_cast<unsigned>(ret - 5),
                     fmt == reinterpret_cast<const char*>(a1) ? "assert: " : "", msg);
        if (n > 20) std::fprintf(g_f, "  (x%u)", static_cast<unsigned>(n));
        std::fputc('\n', g_f);
        verbose::Log("engine", "%08X %s%s", static_cast<unsigned>(ret - 5), fmt == reinterpret_cast<const char*>(a1) ? "assert: " : "", msg);
        std::fflush(g_f);
    }
    LeaveCriticalSection(&g_cs);
    InterlockedExchange(&g_inside, 0);
}

namespace enginelog {
void Install() {
    if (!GetPrivateProfileIntA("Debug", "EngineLog", 0, ConfigPath()) && !verbose::On()) return;
    // .rdata and .data of the unpacked exe (the shipped exe is one packed section, 0x401000-0x95B000)
    g_lo = 0x869000;
    g_hi = 0x8E4000 + 0x77000;
    char path[MAX_PATH];
    lstrcpynA(path, ConfigPath(), MAX_PATH);
    char* s = std::strrchr(path, '\\');
    if (!s) return;
    lstrcpyA(s + 1, "ptlefix_engine.log");
    g_f = std::fopen(path, "w");
    if (!g_f) return;
    InitializeCriticalSection(&g_cs);
    g_seen = new std::unordered_map<uint32_t, uint32_t>();
    std::fprintf(g_f, "The game engine's own warnings and failed checks (see enginelog.cpp). Address = the call site.\n");
    std::fflush(g_f);
    HANDLE stats = CreateThread(nullptr, 0, StatsThread, nullptr, 0, nullptr);
    if (stats) CloseHandle(stats);
    if (!patch::MatchesHex(0x401D60, "55 8B EC 5D C3") || !patch::Jmp(0x401D60, reinterpret_cast<void*>(&PtleEngineThunk), 5)) {
        LOG("enginelog: message stub not as expected");
        return;
    }
    // The checks themselves are compiled as  if (!cond) { if (1) goto skip; print(...); } skip:
    // (mov r,1 / test r,r / je print / jmp skip): the print block is never reached. Clearing the
    // `jmp skip` of each (1891 of the 1960 calls; every print block falls through to skip again)
    // lets a failed check reach the print.
    const uint8_t* lo = reinterpret_cast<const uint8_t*>(0x401000);
    const uint8_t* hi = reinterpret_cast<const uint8_t*>(0x869000);
    int opened = 0;
    for (const uint8_t* p = lo + 80; p + 5 < hi; ++p) {
        if (*p != 0xE8) continue;
        int32_t rel;
        std::memcpy(&rel, p + 1, 4);
        if (reinterpret_cast<uintptr_t>(p) + 5 + rel != 0x401D60) continue;
        // the last  mov r32,1 / test r,r / je +n / jmp  in the 80 bytes before the call
        for (const uint8_t* q = p - 12; q >= p - 80; --q) {
            if (!((q[0] >= 0xB8 && q[0] <= 0xBB) || q[0] == 0xBE || q[0] == 0xBF) || q[1] != 1 || q[2] || q[3] || q[4]) continue;
            if (q[5] != 0x85 || q[6] < 0xC0 || q[7] != 0x74) continue;
            const uint8_t* jmp = q + 9;
            const size_t len = jmp[0] == 0xEB ? 2 : jmp[0] == 0xE9 ? 5 : 0;
            if (!len) continue;
            if (q + 9 + static_cast<int8_t>(q[8]) != jmp + len) continue;  // je must land right after the jmp
            static const uint8_t nops[5] = {0x0F, 0x1F, 0x44, 0x00, 0x00};
            if (len == 2) {
                const uint8_t n2[2] = {0x66, 0x90};
                patch::Write(reinterpret_cast<uintptr_t>(jmp), n2, 2);
            } else {
                patch::Write(reinterpret_cast<uintptr_t>(jmp), nops, 5);
            }
            ++opened;
            break;
        }
    }
    LOG("enginelog: the engine's messages go to ptlefix_engine.log (%d checks opened)", opened);
}
}  // namespace enginelog
