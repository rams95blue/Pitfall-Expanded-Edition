// Cutscene skipping ([System] SkipCutscenes, [Controls] SkipCutsceneKey).
//
// The camera director's update (0x46AD99) asks for the SKIP_CINEMATIC action (index 0x22) through
// the controller's "pressed" query 0x662EA0 (thiscall, 1 arg) while a skippable cinematic runs
// (director +0x5E14 set, controller at +0x62F4), and on a press calls the game's own skip
// (0x646FB0: jumps the cinematic to its end and runs its end script). ptlefix redirects that one
// call: the skip key (default Space) or, with SkipCutscenes on, a short moment after the
// cinematic starts, counts as the press.
//
//   [System] SkipCutscenes = 0  play cutscenes (the skip key still skips)
//                   1  skip the in-engine cutscenes automatically
//                   2  also end the story movies (Data\Smo) as they start (movies.cpp asks Movies())
#include <windows.h>

#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/keys.h"
#include "cinema.h"
#include "diag.h"

namespace overlay { bool IsOpen(); }

namespace cutscenes {
namespace {

using Query_t = bool(__fastcall*)(void*, void*, int);
const auto oQuery = reinterpret_cast<Query_t>(0x662EA0);

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

double g_lastQuery = -100, g_started = 0, g_doneAt = 0;
bool g_allowPending = false, g_allowThis = false;  // a cutscene started from the watcher: no auto-skip
bool g_done = false, g_keyWas = false;
int g_skipped = 0;

bool Focused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

bool __fastcall Query_H(void* ctl, void* edx, int action) {
    const double now = Now();
    if (now - g_lastQuery > 0.5) {  // a new cinematic (queried every frame while one runs)
        g_allowThis = g_allowPending;
        g_allowPending = false;
        g_started = now;
        g_done = false;
        const int key = keys::ToVk(g_cfg.skipCutsceneKey);
        g_keyWas = key > 0 && (GetAsyncKeyState(key) & 0x8000);
    }
    g_lastQuery = now;
    if (oQuery(ctl, edx, action)) return true;
    if (g_done && now - g_doneAt > 1.0) g_done = false;  // still running a second later: try again
    if (g_done || overlay::IsOpen()) return false;
    bool skip = false;
    // the key counts when pressed during the cinematic (not when still held from gameplay: Space jumps)
    const int key = keys::ToVk(g_cfg.skipCutsceneKey);
    const bool down = key > 0 && Focused() && (GetAsyncKeyState(key) & 0x8000);
    if (down && !g_keyWas && now - g_started > 0.1) skip = true;
    g_keyWas = down;
    // automatic: give the cinematic a few frames to set itself up first
    if (g_cfg.skipCutscenes >= 1 && now - g_started > 0.35 && !g_allowThis) skip = true;
    if (skip) {
        g_done = true;
        g_doneAt = now;
        ++g_skipped;
        LOG("cutscenes: skipped (%s)", g_cfg.skipCutscenes >= 1 ? "automatic" : "key");
        diag::Event("cutscene skipped");
    }
    return skip;
}

}  // namespace

void AllowNext() { g_allowPending = true; }
// a cinematic is running (the director asks for the skip action every frame while one does)
bool Active() { return Now() - g_lastQuery < 0.25; }
bool Movies() { return g_cfg.skipCutscenes >= 2; }
// the skip key is down (movies.cpp ends a story movie on it)
bool KeyDown() {
    const int key = keys::ToVk(g_cfg.skipCutsceneKey);
    return key > 0 && !overlay::IsOpen() && Focused() && (GetAsyncKeyState(key) & 0x8000);
}

void Install() {
    // 0x46ADB0: push 22h; mov ecx, [ebp-48h]; mov ecx, [ecx+62F4h]; call 0x662EA0
    if (patch::MatchesHex(0x46ADB0, "6A 22 8B 4D B8 8B 89 F4 62 00 00 E8") && patch::RedirectCall(0x46ADBB, reinterpret_cast<void*>(&Query_H)))
        LOG("cutscenes: skip hooked (mode %d, key %s)", g_cfg.skipCutscenes, keys::Name(g_cfg.skipCutsceneKey));
    else
        LOG("cutscenes: skip site not as expected");
}

}  // namespace cutscenes
