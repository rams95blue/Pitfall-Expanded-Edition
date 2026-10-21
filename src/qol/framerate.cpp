// Frame rate limit (the original caps at ~60 fps).
//
// EEngine's frame (e_engine.cpp, 0x615A60..): after rendering it measures the frame time and, if it
// is below the constant 0.01657 s at 0x8A56A0, Sleep()s the rest -> a 60 fps cap. The game time
// step is then dt = clamp(frame time, target, 15 * target) averaged over 3 frames (0x615BFB), with
// target = 1/60 s at 0x917794 (set at start-up, 0x6152F0; 1/50 for PAL). Because of that lower
// clamp simply removing the Sleep would make the game run faster than real time, so both the
// limiter and the target are moved together. Everything in the game that moves uses dt (the PC port
// already runs with a variable time step), so this is mostly safe; it is still an experimental option.
//
// The wait itself was Sleep(whole milliseconds) at the system timer's resolution (15.6 ms unless
// something raised it), so every limit ended at ~64 fps. The Sleep call (0x615B32) now goes to a
// precise wait: the caller's measured frame time (its [ebp-4]) gives the exact remainder, slept in
// 1 ms steps (timer resolution raised to 1 ms) and the last moment spun.
//
// 0.24.1: the bigger culprit. The engine's timer object (0x923894, vtable 0x8AC580) measures with
// GetTickCount: Start 0x68E0A0 stores the tick count, Elapsed 0x68E0C0 (float s) / 0x68E100 (double s)
// subtract. GetTickCount advances in 15.6 ms steps, so frame times read 0 or 15.6 ms and the frame
// rate settled at 64 whatever the limit. The three are replaced with a microsecond clock (QPC);
// the stored start keeps its 32 bits (microseconds wrap after 71 minutes; intervals stay right).
//
// [Display] FpsLimit = 60 (original) .. 360; VSync = 1/0 (present interval).
#include <windows.h>
#include <mmsystem.h>

#include <cstdint>
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

extern "C" void __cdecl PtlePreciseWait(float frameTime) {
    const float limit = *reinterpret_cast<const volatile float*>(0x8A56A0);
    const double remain = static_cast<double>(limit) - static_cast<double>(frameTime);
    if (!(remain > 0) || remain > 0.25) return;
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t0, t;
    QueryPerformanceCounter(&t0);
    const LONGLONG end = t0.QuadPart + static_cast<LONGLONG>(remain * static_cast<double>(f.QuadPart));
    for (;;) {
        QueryPerformanceCounter(&t);
        const double left = static_cast<double>(end - t.QuadPart) / static_cast<double>(f.QuadPart);
        if (left <= 0) break;
        if (left > 0.0025) Sleep(1);
        else YieldProcessor();
    }
}
// called in place of `call [Sleep]` with the game's ebp: hands over its frame time, drops the ms
asm(".text\n"
    ".globl _PtleWaitThunk\n"
    "_PtleWaitThunk:\n"
    "    movl -4(%ebp), %eax\n"
    "    pushl %eax\n"
    "    call _PtlePreciseWait\n"
    "    addl $4, %esp\n"
    "    ret $4\n");
extern "C" void PtleWaitThunk();

namespace {
uint32_t NowUs() {
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<uint32_t>(static_cast<unsigned long long>(t.QuadPart) * 1000000ull / static_cast<unsigned long long>(f.QuadPart));
}
void __fastcall TimerStart(void*, void*, uint32_t* out) { *out = NowUs(); }
float __fastcall TimerElapsedF(void*, void*, const uint32_t* start) { return static_cast<float>(static_cast<uint32_t>(NowUs() - *start) / 1e6); }
double __fastcall TimerElapsedD(void*, void*, const uint32_t* start) { return static_cast<uint32_t>(NowUs() - *start) / 1e6; }
}  // namespace

namespace framerate {

void Install() {
    timeBeginPeriod(1);
    const bool t1 = patch::ReplaceFunction(0x68E0A0, "55 8B EC 51 89 4D FC FF 15 C4 90 86 00 8B 4D 08", reinterpret_cast<void*>(&TimerStart));
    const bool t2 = patch::ReplaceFunction(0x68E0C0, "55 8B EC 83 EC 14 89 4D F8 FF 15 C4 90 86 00", reinterpret_cast<void*>(&TimerElapsedF));
    const bool t3 = patch::ReplaceFunction(0x68E100, "55 8B EC 83 EC 1C 89 4D F4 FF 15 C4 90 86 00", reinterpret_cast<void*>(&TimerElapsedD));
    LOG("framerate: engine timer %s (microseconds instead of GetTickCount's 15.6 ms)", t1 && t2 && t3 ? "replaced" : "NOT replaced");
    // 0x615B32: call [Sleep] (FF 15 58 90 86 00), right after the frame time check
    if (patch::MatchesHex(0x615B32, "FF 15 58 90 86 00")) {
        uint8_t code[6] = {0xE8, 0, 0, 0, 0, 0x90};
        const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&PtleWaitThunk) - (0x615B32 + 5));
        std::memcpy(code + 1, &rel, 4);
        patch::Write(0x615B32, code, 6);
        LOG("framerate: precise frame wait installed");
    } else {
        LOG("framerate: frame wait not as expected (Sleep kept)");
    }
    const int fps = g_cfg.fpsLimit;
    if (fps == 60 || fps < 30 || fps > 1000) return;
    // 0x6152F0: mov dword [ebp-0x18], 0x3C888889 (1/60)
    if (!patch::MatchesHex(0x6152F0, "C7 45 E8 89 88 88 3C") || !patch::MatchesHex(0x8A56A0, "CF BD 87 3C")) {
        LOG("framerate: frame limiter not as expected, staying at 60 fps");
        return;
    }
    const float target = 1.0f / static_cast<float>(fps);
    const float limit = target * 0.994f;  // like the original 0.01657 vs 1/60
    patch::Write(0x6152F3, &target, 4);
    patch::Write(0x8A56A0, &limit, 4);
    LOG("framerate: limit %d fps (time step %.5f s)", fps, target);
}

}  // namespace framerate
