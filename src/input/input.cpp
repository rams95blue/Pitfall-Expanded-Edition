// Input layer between DirectInput and the game's controller logic.
//
//   PCController_Update (0x663B80)            <- wrapped at both call sites
//     Pad_GetState(player)   (0x6E8660)       <- wrapped: returns NULL while the menu is open
//     Keyboard_Poll()        (0x6E8A80)       <- wrapped: post-processes keyState[256]
//     PCController_GetButtons -> mask, sticks
//
// After Keyboard_Poll we rewrite keyState so the unmodified game logic sees:
//   - nothing at all while the ptlefix menu is open
//   - mouse buttons at codes 0xF1..0xF5 (bindable like keys)
//   - secondary binds pressed as their slot's primary
//   - quick item keys as Toggle Item + Item direction
// After PCController_Update we scale the left stick for walking (mouse look: qol/mousecam.cpp).
#include "input.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <windows.h>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "bindings.h"
#include "keys.h"
#include "xpad.h"

namespace tuning { void OnGameFrame(); extern float g_camDistance; }

namespace plugins { void OnTick(); }
namespace levels { void Tick(); }
namespace objedit { void Tick(); }

namespace input {
void TakeHandDelta(int* dx, int* dy);
namespace {

using Poll_t = void(__cdecl*)();
using GetPad_t = void*(__cdecl*)(int);
using Update_t = void(__thiscall*)(void*);

const auto Keyboard_Poll_Orig = reinterpret_cast<Poll_t>(addr::Keyboard_Poll);
const auto Pad_GetState_Orig = reinterpret_cast<GetPad_t>(addr::Pad_GetState);
const auto Update_Orig = reinterpret_cast<Update_t>(addr::PCController_Update);

uint8_t g_raw[256];
bool g_mouse[6];
// Wheel notches from WM_MOUSEWHEEL (window thread), consumed one per poll (game thread).
volatile LONG g_wheelQueued[2] = {0, 0};  // 0 = up, 1 = down
bool g_wheelHeld[2] = {false, false};
volatile bool g_blocked = false;
volatile bool g_pausePulse = false;
bool g_walkToggled = false;
// Speed control ([Controls] SpeedControl): bindable keys (the wheel by default) set a movement
// speed level, Splinter Cell style
volatile float g_speedLevel = 1.0f;
volatile double g_speedChangedAt = -10.0, g_zoomChangedAt = -10.0;

double NowSec() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}
volatile LONG g_mouseDx = 0, g_mouseDy = 0;
volatile LONG g_handDx = 0, g_handDy = 0;  // 0.54: the same motion for the hands (the camera keeps its own)
Monitor g_mon;
volatile bool g_steering = false;

bool GameHasFocus() {
    HWND h = *reinterpret_cast<HWND*>(addr::g_hWnd);
    return h && GetForegroundWindow() == h;
}

void ReadMouse() {
    const bool focus = GameHasFocus();
    static const int vks[6] = {0, VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    for (int i = 1; i <= 5; ++i) g_mouse[i] = focus && (GetAsyncKeyState(vks[i]) & 0x8000);
    // A notch is down for one poll and up for the next, so the game sees a new press per notch
    // (its IsKeyPressed is "down now, up last poll"). At most 2 notches wait in the queue: a fast
    // spin should not keep jumping for a second after the wheel stops.
    for (int d = 0; d < 2; ++d) {
        if (g_wheelHeld[d]) {
            g_wheelHeld[d] = false;
        } else if (g_wheelQueued[d] > 0) {
            InterlockedDecrement(&g_wheelQueued[d]);
            g_wheelHeld[d] = focus;
        }
    }
}

bool Down(uint8_t code) {
    if (code == 0) return false;
    if (keys::IsWheel(code)) return g_wheelHeld[code - keys::kWheelUp];
    if (keys::IsMouse(code)) return g_mouse[code - keys::kMouse1 + 1];
    return (g_raw[code] & 0x80) != 0;
}

void __cdecl Keyboard_Poll_Hook() {
    Keyboard_Poll_Orig();
    plugins::OnTick();
    levels::Tick();
    objedit::Tick();
    auto* state = reinterpret_cast<uint8_t*>(addr::g_KeyState);
    // Alt-Tab: DirectInput stops reporting while the window is in the background, so a key held
    // when it lost focus (the W Harry was running with, the Alt of Alt-Tab) stayed down until
    // pressed again. Out of focus nothing is down, and for a moment after focus comes back a key
    // only counts if Windows also says it is down.
    {
        static DWORD focusAt = 0;
        static bool had = true;
        const bool focus = GameHasFocus();
        if (focus && !had) focusAt = GetTickCount();
        had = focus;
        if (!focus) {
            std::memset(state, 0, 256);
        } else if (GetTickCount() - focusAt < 1500) {
            int n = 0;
            const keys::KeyInfo* all = keys::All(&n);
            for (int i = 0; i < n; ++i)
                if (all[i].vk && !keys::IsMouse(all[i].dik) && (state[all[i].dik] & 0x80) && !(GetAsyncKeyState(all[i].vk) & 0x8000))
                    state[all[i].dik] = 0;
        }
    }
    std::memcpy(g_raw, state, 256);
    ReadMouse();
    if (g_cfg.debugInputLog) {
        static int n = 0;
        for (int i = 1; i < 256 && n < 300; ++i)
            if (g_raw[i] & 0x80) {
                LOG("input: key %02X down (blocked %d)", i, g_blocked ? 1 : 0);
                ++n;
                break;
            }
    }

    if (g_pausePulse) {  // one-poll Esc edge: IsKeyDown(1) fires when cur=down && prev=up
        g_pausePulse = false;
        state[0x01] = 0x80;
        reinterpret_cast<uint8_t*>(addr::g_KeyStatePrev)[0x01] = 0;
        return;
    }
    if (g_blocked) {
        std::memset(state, 0, 256);
        return;
    }
    if (!g_cfg.overrideBindings) return;

    // Mouse buttons live at 0xF1..0xF5 in the game's view.
    for (int i = 1; i <= 5; ++i) state[keys::kMouse1 + i - 1] = g_mouse[i] ? 0x80 : 0;
    state[keys::kWheelUp] = g_wheelHeld[0] ? 0x80 : 0;
    state[keys::kWheelDown] = g_wheelHeld[1] ? 0x80 : 0;

    // The mouse-steer key belongs to ptlefix while that feature is on: it presses nothing in game.
    const uint8_t steer = g_cfg.grabSteer ? g_cfg.steerKey : 0;
    g_steering = steer && Down(steer);
    if (steer) state[steer] = 0;
    if (g_cfg.zoomInKey) state[g_cfg.zoomInKey] = 0;  // zoom keys belong to ptlefix too
    if (g_cfg.breakdanceKey) state[g_cfg.breakdanceKey] = 0;  // and the special-move keys
    if (g_cfg.heroicDiveKey) state[g_cfg.heroicDiveKey] = 0;
    if (g_cfg.risingKickKey) state[g_cfg.risingKickKey] = 0;
    if (g_cfg.zoomOutKey) state[g_cfg.zoomOutKey] = 0;
    // a Pause key of the player's (the Pause binding's secondary): it presses Esc, the only key the
    // game pauses on
    if (const uint8_t pk = bindings::g_binds[16].secondary)
        if (pk != 0x01 && (state[pk] & 0x80)) state[pk] = 0, state[0x01] = 0x80;
    if (g_cfg.speedWheel) {  // and the speed keys while speed control is on
        if (g_cfg.speedUpKey) state[g_cfg.speedUpKey] = 0;
        if (g_cfg.speedDownKey) state[g_cfg.speedDownKey] = 0;
    }

    // Item mouse: while ItemMouseKey is held, mouse buttons work Harry's hands (the item keys /
    // right stick: use, swing or throw what he holds; held = aim, released = throw) instead of
    // their own bindings.
    bool mouseTaken[6] = {};
    // [Controls] SlingMouse: aiming the sling (17 super shot, 18 intro, 19 aim, 20 shot) or a thrown
    // item (74 intro, 75 aim) needs no item key: the mouse buttons are the item's at once (left =
    // hands up: hold to charge, let go to shoot). With the sling only in hand, the left button stays
    // Strike, which is the sling's quick shot there.
    bool autoItem = false;
    if (g_cfg.slingMouse && g_cfg.itemMouse) {
        const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
        if (h >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) {
            const int16_t st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
            autoItem = (st >= 17 && st <= 20) || st == 74 || st == 75;
        }
    }
    if (g_cfg.itemMouse && ((g_cfg.itemMouseKey && Down(g_cfg.itemMouseKey)) || autoItem)) {
        static const int dirSlot[5] = {0, 4, 5, 6, 7};  // up, down, left, right item slots
        if (g_cfg.itemMouseKey) state[g_cfg.itemMouseKey] = 0;
        // 5 = circle: the hands go round (up, up-right, right, ...), a step every 45 ms, for the
        // moves made by turning the stick (the pickaxe spin)
        static const int ring[8][2] = {{1, 0}, {1, 4}, {4, 0}, {2, 4}, {2, 0}, {2, 3}, {3, 0}, {1, 3}};
        static double circleStart = -1;
        bool circling = false;
        for (int i = 1; i <= 5; ++i) {
            const int d = g_cfg.itemMouseDir[i - 1];
            if (d < 1 || d > 5) continue;
            mouseTaken[i] = true;
            state[keys::kMouse1 + i - 1] = 0;
            if (!g_mouse[i]) continue;
            if (d == 5) {
                circling = true;
                if (circleStart < 0) circleStart = NowSec();
                const int step = static_cast<int>((NowSec() - circleStart) / 0.045) & 7;
                for (int k = 0; k < 2; ++k)
                    if (ring[step][k]) {
                        const uint8_t code = bindings::GameCode(dirSlot[ring[step][k]]);
                        if (code) state[code] = 0x80;
                    }
                continue;
            }
            const uint8_t code = bindings::GameCode(dirSlot[d]);
            if (code) state[code] = 0x80;
        }
        if (!circling) circleStart = -1;
    }

    // Secondary binds press the slot's game code.
    for (int s = 0; s < bindings::kSlots; ++s) {
        const auto& b = bindings::g_binds[s];
        const uint8_t code = bindings::GameCode(s);
        if (b.secondary >= keys::kMouse1 && b.secondary <= keys::kMouse5 && mouseTaken[b.secondary - keys::kMouse1 + 1]) continue;
        if (code && b.secondary && b.secondary != steer && Down(b.secondary)) state[code] = 0x80;
    }

    // [Controls] ItemWheelKeys: while Toggle Item is down, W A S D (configurable) are the item
    // directions, like the arrows: a tap picks the item in that slot, held half a second opens the
    // item-swap dialog (whose grid input.cpp already moves with W A S D). Only the arrows (Item
    // Up/Down/Left/Right) did that: Tab + W walked Harry forward instead. The keys do not move him
    // while Toggle Item is held.
    if (g_cfg.itemWheelKeys) {
        const uint8_t toggle = bindings::GameCode(18);
        if (toggle && (state[toggle] & 0x80)) {
            static const int dirSlot[4] = {4, 5, 6, 7};  // Item Up, Down, Left, Right
            for (int i = 0; i < 4; ++i) {
                const uint8_t k = g_cfg.itemWheelKey[i];
                if (!k || keys::IsMouse(k) || !Down(k)) continue;
                state[k] = 0;
                const uint8_t dir = bindings::GameCode(dirSlot[i]);
                if (dir) state[dir] = 0x80;
            }
        }
    }

    // Quick items: 1..4 = Toggle Item + Up/Right/Down/Left.
    if (g_cfg.quickItems) {
        static const int dirSlot[4] = {4, 7, 5, 6};
        const uint8_t toggle = bindings::GameCode(18);
        // Toggle Item goes down a frame before the direction: both on the same poll read as the
        // plain item key (the hands), so holding the key never opened the item-swap dialog
        static int held[4] = {};
        for (int i = 0; i < 4; ++i) {
            if (!Down(g_cfg.quickItemKeys[i])) {
                held[i] = 0;
                continue;
            }
            ++held[i];
            const uint8_t dir = bindings::GameCode(dirSlot[i]);
            if (toggle && dir) {
                state[toggle] = 0x80;
                if (held[i] > 1) state[dir] = 0x80;
            }
        }
    }

    // Walk toggle / hold.
    static bool walkPrev = false;
    const bool walkNow = Down(g_cfg.walkKey);
    if (g_cfg.walkMode == 0 && walkNow && !walkPrev) g_walkToggled = !g_walkToggled;
    walkPrev = walkNow;
}

void* __cdecl Pad_GetState_Hook(int player) {
    void* p = Pad_GetState_Orig(player);
    g_mon.padPresent = p != nullptr;
    // With an XInput pad in use, hide the DirectInput view of it (no doubled input).
    if (g_cfg.xinput && xpad::Connected()) return nullptr;
    return g_blocked ? nullptr : p;
}

inline float& F(void* c, int off) { return *reinterpret_cast<float*>(static_cast<char*>(c) + off); }
inline uint32_t& U(void* c, int off) { return *reinterpret_cast<uint32_t*>(static_cast<char*>(c) + off); }

// A key used as a step control: true on the press, then auto-repeat while held (0.4 s, then
// every 0.12 s). A wheel binding is down for exactly one poll per notch, so each notch is a press.
struct Stepper {
    bool prev = false;
    double next = 0;
    bool Step(bool down, double now) {
        bool fire = false;
        if (down && !prev) {
            fire = true;
            next = now + 0.4;
        } else if (down && now >= next) {
            fire = true;
            next = now + 0.12;
        }
        prev = down;
        return fire;
    }
};

// Speed control ([Controls] SpeedControl, SpeedUpKey / SpeedDownKey, default the wheel): each
// press moves the speed level (Splinter Cell style); both keys together go back to full speed.
void UpdateSpeed(double now) {
    static Stepper up, down;
    static bool bothLatch = false;
    if (!g_cfg.speedWheel) return;
    const bool u = Down(g_cfg.speedUpKey), d = Down(g_cfg.speedDownKey);
    if (u && d && !keys::IsWheel(g_cfg.speedUpKey) && !keys::IsWheel(g_cfg.speedDownKey)) {
        if (!bothLatch) {
            g_speedLevel = 1.0f;
            g_speedChangedAt = now;
        }
        bothLatch = true;
        up.Step(true, now), down.Step(true, now);
        return;
    }
    if (bothLatch) {  // until both are released: no stray step from the key let go last
        bothLatch = u || d;
        up.Step(u, now), down.Step(d, now);
        return;
    }
    float v = g_speedLevel;
    if (up.Step(u, now)) v += g_cfg.speedWheelStep;
    if (down.Step(d, now)) v -= g_cfg.speedWheelStep;
    v = v < 0.2f ? 0.2f : v > 1.0f ? 1.0f : v;
    if (v != g_speedLevel) {
        g_speedLevel = v;
        g_speedChangedAt = now;
    }
}

// Zoom keys ([Controls] ZoomInKey / ZoomOutKey): scale the follow camera's distance
// (tuning::g_camDistance, used by mousecam). ZoomStep 0 = smooth while held (a wheel binding
// steps 12% per notch), otherwise each press moves by that much (auto-repeat while held).
// Both keys together reset the distance to the game's own (1.0x).
void UpdateZoom() {
    static double last = 0;
    static Stepper in, out;
    static bool bothLatch = false;
    const double now = NowSec();
    const float dt = last > 0 ? static_cast<float>(now - last) : 0.0f;
    last = now;
    UpdateSpeed(now);
    const bool i = Down(g_cfg.zoomInKey), o = Down(g_cfg.zoomOutKey);
    float v = tuning::g_camDistance;
    if (i && o) {
        if (!bothLatch && v != 1.0f) {
            tuning::g_camDistance = 1.0f;
            g_zoomChangedAt = now;
        }
        bothLatch = true;
        in.Step(true, now), out.Step(true, now);
        return;
    }
    if (bothLatch) {
        bothLatch = i || o;
        in.Step(i, now), out.Step(o, now);
        return;
    }
    const float step = g_cfg.zoomStep;
    for (int dir = 0; dir < 2; ++dir) {
        const uint8_t key = dir ? g_cfg.zoomOutKey : g_cfg.zoomInKey;
        const bool down = dir ? o : i;
        Stepper& st = dir ? out : in;
        const float sgn = dir ? 1.0f : -1.0f;  // in = closer = smaller distance
        if (step > 0.0f) {
            if (st.Step(down, now)) {
                // land on multiples of the step, so 1.0x is always reachable again
                const float n = std::round(v / step);
                v = (n + sgn) * step;
            }
        } else if (down) {
            if (keys::IsWheel(key)) v *= dir ? 1.0f / 0.88f : 0.88f;
            else v *= std::exp(sgn * 1.1f * (dt < 0.1f ? dt : 0.1f));
        }
    }
    v = v < 0.25f ? 0.25f : v > 4.0f ? 4.0f : v;  // 0.53: wider (was 0.5x .. 2.5x)
    if (v != tuning::g_camDistance) {
        tuning::g_camDistance = v;
        g_zoomChangedAt = now;
    }
}

// ---- climbing vines with a key held ([Controls] RopeModKey, default LCtrl; bhop.cpp has the rest)
// Vines are climbed with Harry's hands (the right stick; on a keyboard the item keys). While the
// modifier is held and Harry is on a vine, RopeUpKey / RopeDownKey (W / S) drive the hands axis
// instead of the movement stick (so they climb rather than pump the swing), and the game doesn't see
// the actions bound to the modifier key itself (Ctrl is Crouch, which on a vine would act too).
// Vine states: 57 swinging, 73 climbing, 97 to idle, 98 hanging still.
bool g_ropeHeld = false;
bool OnVine() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (!h || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return false;
    const int16_t st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
    return st == 57 || st == 73 || st == 97 || st == 98;
}
// [Controls] BreakdanceKey / RisingKickKey: the heroic moves as one key each. The game reads them as
// combinations: the breakdance strike (strikespin 41) is the heroic button (Run, HEROIC_SHIFT) while
// crouched (22 crouch idle, 52 crouch intro, 50 crouch strike: +0xBE8, 0x4D21D9); the rising kick (47)
// is Jump while charging a strike (39 strikecharge, 0x4D5D26). The key presses the first part, waits
// for Harry's state, then adds the second for a few frames.
// dev: buttons pressed for a few frames from the command file ("bits <hex mask> [frames]")
volatile LONG g_injectMask = 0, g_injectFrames = 0;
void Inject(void* self) {
    if (g_injectFrames <= 0) return;
    U(self, 0x58) |= static_cast<uint32_t>(g_injectMask);
    U(self, 0x6C) |= static_cast<uint32_t>(g_injectMask);
    InterlockedDecrement(&g_injectFrames);
}

void SpecialMoves(void* self) {
    struct Move {
        uint8_t key;
        uint32_t hold, add;  // buttons held from the start / added once Harry is ready
        bool (*ready)(int st);
    };
    const Move moves[2] = {
        {g_cfg.breakdanceKey, 0x10, 0x20, [](int st) { return st == 22 || st == 52 || st == 50; }},
        {g_cfg.risingKickKey, 0x80, 0x40, [](int st) { return st == 39 || st == 40; }},
    };
    static int phase[2] = {}, frames[2] = {};
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    const int st = (h >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) ? *reinterpret_cast<const int16_t*>(h + 0x3DC) : -1;
    for (int i = 0; i < 2; ++i) {
        const Move& m = moves[i];
        if (!m.key || !Down(m.key) || st < 0) {
            phase[i] = frames[i] = 0;
            continue;
        }
        uint32_t bits = 0;
        if (phase[i] == 0) {  // first part until Harry is ready (at most ~1 s)
            bits = m.hold;
            if (m.ready(st)) phase[i] = 1, frames[i] = 0;
            else if (++frames[i] > 60) phase[i] = 3;
        }
        if (phase[i] == 1) {  // both for 4 frames
            bits = m.hold | m.add;
            if (++frames[i] >= 4) phase[i] = 2;
        }
        // phase 2 / 3: done until the key is let go
        U(self, 0x58) |= bits;
        U(self, 0x6C) |= bits;
    }
}

void RopeModifier(void* self) {
    g_ropeHeld = false;
    if (!g_cfg.ropeKeys || !g_cfg.ropeModKey || !Down(g_cfg.ropeModKey) || !OnVine()) return;
    g_ropeHeld = true;
    const float a = (Down(g_cfg.ropeUpKey) ? 1.0f : 0.0f) - (Down(g_cfg.ropeDownKey) ? 1.0f : 0.0f);
    F(self, 0x5C) = F(self, 0x60) = F(self, 0x70) = F(self, 0x74) = 0.0f;  // W/S don't move / pump
    if (a != 0.0f) F(self, 0x68) = F(self, 0x7C) = a;
    static const uint32_t kSlotBit[bindings::kSlots] = {0, 0, 0, 0, 0, 0, 0, 0, 0x40, 0x10, 0x80, 0x20, 0x01, 0x02, 0x04, 0x08, 0, 0x100, 0x200, 0x400};
    uint32_t mask = 0;
    for (int s = 0; s < bindings::kSlots; ++s)
        if (bindings::g_binds[s].primary == g_cfg.ropeModKey || bindings::g_binds[s].secondary == g_cfg.ropeModKey) mask |= kSlotBit[s];
    U(self, 0x58) &= ~mask;
    U(self, 0x6C) &= ~mask;
}

// ---- Esc goes Back in the book menus ([Controls] EscBack). The book's Back is the B / "cancel"
// button (0x20, on the keyboard the Run key, LShift by default), and Esc is Start (0x800: pause, and in
// the pause book "exit"). While a book is open (the front end's menu: EFrontEndGame +0x10 == 7; in a
// level: EMainGame display mode +0x28 == 2, the pause book) Esc presses Back instead, and in the
// pause book the Back key takes over "exit". The footer prompts follow: the game formats them once
// into fixed buffers (0x6659A0: prompt index 3 = the Back key's name at 0x920620, index 8 = Esc's at
// 0x920260, 0x78 bytes each), which are swapped while the book is open and put back after.
namespace {
constexpr uintptr_t kPromptBack = 0x920620, kPromptStart = 0x920260;
constexpr size_t kPromptBytes = 0x78;
uint8_t g_promptBack[kPromptBytes], g_promptStart[kPromptBytes];
int g_bookMode = 0;  // 0 none, 1 front-end book, 2 pause book (prompts swapped while non-zero)
bool g_backKeyWas = false;

int BookOpen() {
    const uintptr_t g = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (g < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(g), 0x30)) return 0;
    const uint32_t vt = *reinterpret_cast<const uint32_t*>(g);
    if (vt == 0x877444) return *reinterpret_cast<const int32_t*>(g + 0x10) == 7 ? 1 : 0;  // EFrontEndGame: the book
    if (vt == 0x888E80) return *reinterpret_cast<const int32_t*>(g + 0x28) == 2 ? 2 : 0;  // EMainGame: pause book
    return 0;
}
void SwapPrompts(int mode) {
    if (mode == g_bookMode) return;
    uint8_t* back = reinterpret_cast<uint8_t*>(kPromptBack);
    uint8_t* start = reinterpret_cast<uint8_t*>(kPromptStart);
    if (g_bookMode) {  // put the game's own text back
        std::memcpy(back, g_promptBack, kPromptBytes);
        std::memcpy(start, g_promptStart, kPromptBytes);
    }
    if (mode) {
        std::memcpy(g_promptBack, back, kPromptBytes);
        std::memcpy(g_promptStart, start, kPromptBytes);
        std::memcpy(back, g_promptStart, kPromptBytes);                // BACK shows [Esc]
        if (mode == 2) std::memcpy(start, g_promptBack, kPromptBytes);  // EXIT shows the old Back key
    }
    g_bookMode = mode;
}
}  // namespace

void BookKeys(void* self) {
    const int mode = g_cfg.escBack ? BookOpen() : 0;
    SwapPrompts(mode);
    if (!mode) {
        g_backKeyWas = false;
        return;
    }
    const bindings::Bind& run = bindings::g_binds[11];  // the Back key (Run)
    const bool backKey = (run.primary && Down(run.primary)) || (run.secondary && Down(run.secondary));
    const bool esc = Down(0x01);
    const bool exitPress = mode == 2 && backKey && !g_backKeyWas;
    g_backKeyWas = backKey;
    // +0x58 collects this poll's buttons, +0x6C is what the game reads (its previous frame at +0x80)
    for (int off : {0x58, 0x6C}) {
        uint32_t& b = U(self, off);
        if (mode == 2 && backKey) {  // pause book: the old Back key is "exit" (Start, on its press only)
            b &= ~0x20u;
            if (exitPress) b |= 0x800;
        }
        if (esc) b = (b & ~0x800u) | 0x20;
    }
}

// The item-swap dialog ("Map which item to [Tab+Down]?", EUIHudInventoryMapping, vtable 0x89FF50,
// EMainGame +0x13C) opens when Toggle Item + a direction is held half a second. Its grid moves with
// actions 0x2A / 0x2B (left / right) and 0x28 / 0x29 (up / down), which the PC action table
// (0x8F1A90) binds only to buttons 0x8000 / 0x2000 / 0x1000 / 0x4000: Toggle Item + an arrow.
// Nothing on the keyboard said so, so only the first row (canteen, sling, torch) could be picked,
// never the gas mask. While it is open, WASD and the arrows move the selection (one step per
// press), and Esc is Back like in the books.
bool SwapDialogOpen() {
    const uintptr_t g = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (g < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(g), 0x140)) return false;
    if (*reinterpret_cast<const uint32_t*>(g) != 0x888E80) return false;
    const uintptr_t d = *reinterpret_cast<const uintptr_t*>(g + 0x13C);
    return d >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(d), 0xB8) && *reinterpret_cast<const uint32_t*>(d) == 0x89FF50 &&
           *reinterpret_cast<const uint32_t*>(d + 0xB4) == 2;
}
void SwapDialogKeys(void* self) {
    static uint32_t step = 0;  // the grid button being pulsed
    static int pulse = 0;      // frames into the pulse
    static uint32_t prevDirs = 0;
    if (!SwapDialogOpen()) {
        step = 0, pulse = 0;
        prevDirs = 0;
        return;
    }
    const uint32_t b = U(self, 0x6C);
    // directions from the stick bits (WASD) and the right stick bits (arrows), on their press
    const uint32_t up = 0x10000 | 0x100000, right = 0x20000 | 0x200000, down = 0x40000 | 0x400000, left = 0x80000 | 0x800000;
    uint32_t dirs = 0;
    if (b & up) dirs |= 1;
    if (b & right) dirs |= 2;
    if (b & down) dirs |= 4;
    if (b & left) dirs |= 8;
    const uint32_t pressed = dirs & ~prevDirs;
    prevDirs = dirs;
    if (!step) step = (pressed & 2) ? 0x2000 : (pressed & 8) ? 0x8000 : (pressed & 4) ? 0x4000 : (pressed & 1) ? 0x1000 : 0;
    uint32_t add = 0;
    if (step) {  // one step = the grid's button down 2 frames (its repeat starts after 0.33 s)
        add = step;
        if (++pulse >= 2) pulse = 0, step = 0;
    }
    const bool esc = Down(0x01);
    for (int off : {0x58, 0x6C}) {
        uint32_t& v = U(self, off);
        v &= ~(up | right | down | left);
        v |= add;
        if (esc) v = (v & ~0x800u) | 0x20;
    }
}

// Ice picks (state 56 icepicking, 0x4C7B70): on the Xbox each hand had its own stick (left stick, left
// pick; right stick, right pick), pushed all the way and let go between strokes. On the keys that was
// WASD for one hand and the arrow keys (the item keys feed the right stick) for the other, and the
// mouse turning the camera moved the right stick too: picks swung by themselves and directions
// mixed. The movement keys (or the left stick) now drive whichever pick moves next (Harry +0x12C0 is
// the hand that moved last), the other stick stays still, and the mouse leaves the picks alone.
void IcePicks(void* self) {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x12C0), 4)) return;
    if (*reinterpret_cast<const int16_t*>(h + 0x3DC) != 56) return;
    const int next = *reinterpret_cast<const uint8_t*>(h + 0x12C0) ^ 1;
    const float lx = F(self, 0x70), ly = F(self, 0x74);
    // a firm push counts (the game wants 0.95 of a squared axis): the keys give 1, a stick near it
    auto Firm = [](float v) { return std::fabs(v) > 0.6f ? (v > 0 ? 1.0f : -1.0f) : (std::fabs(v) < 0.1f ? 0.0f : v); };
    const float x = Firm(lx), y = Firm(ly);
    if (next == 0) {
        F(self, 0x5C) = F(self, 0x70) = x, F(self, 0x60) = F(self, 0x74) = y;
        F(self, 0x64) = F(self, 0x78) = 0, F(self, 0x68) = F(self, 0x7C) = 0;
    } else {
        F(self, 0x64) = F(self, 0x78) = x, F(self, 0x68) = F(self, 0x7C) = y;
        F(self, 0x5C) = F(self, 0x70) = 0, F(self, 0x60) = F(self, 0x74) = 0;
    }
    static bool once = false;
    if (!once) once = true, LOG("input: ice picks on the movement keys (each stroke goes to the pick whose turn it is)");
}

// The raft (states 107-110): each arm paddles on its own stick's up/down (left stick, left arm; right
// stick, right arm), which on the keys was W / S for one arm and the arrow keys for the other. 0.54: the
// look-left key and move-left (Q / A) swing the left arm forward / back, look-right and move-right
// (E / D) the right arm, and with the steer key (middle mouse) held the mouse paddles: up and down both
// arms, sideways one arm forward and the other back (turning). Q / E don't turn the camera there.
bool OnRaft() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return false;
    const int16_t st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
    return st == 109;  // raftwater only: on the ground (raftland, 110) WASD still moves Harry down the slope
}
void Raft(void* self) {
    static float mf = 0, mt = 0;  // the mouse's paddle stroke (forward, turn), leaking back to rest
    if (!OnRaft()) {
        mf = mt = 0;
        return;
    }
    auto key = [](int slot) {
        const bindings::Bind& b = bindings::g_binds[slot];
        return (b.primary && Down(b.primary)) || (b.secondary && Down(b.secondary));
    };
    const float lk = (key(14) ? 1.0f : 0.0f) - (key(2) ? 1.0f : 0.0f);
    const float rk = (key(15) ? 1.0f : 0.0f) - (key(3) ? 1.0f : 0.0f);
    // 0.55: a stroke is the stick pushed all the way one way and then the other: the mouse's motion is
    // turned into full pushes (a small motion was a tiny push that never counted as a stroke, 0.54), held
    // while the mouse keeps going that way and let go a moment after it stops
    if (g_steering) {
        int dx = 0, dy = 0;
        TakeHandDelta(&dx, &dy);
        const float k = 0.06f * g_cfg.mouseSens;
        mf = mf * 0.9f + static_cast<float>(g_cfg.mouseInvertY ? dy : -dy) * k;
        mt = mt * 0.9f + static_cast<float>(g_cfg.mouseInvertX ? -dx : dx) * k;
    } else {
        mf *= 0.8f, mt *= 0.8f;
    }
    auto push = [](float v) { return v > 0.25f ? 1.0f : v < -0.25f ? -1.0f : 0.0f; };
    float l = 0, r = 0;
    if (std::fabs(mf) >= std::fabs(mt)) l = r = push(mf);  // up / down: both arms
    else l = push(mt), r = -push(mt);                        // sideways: one forward, one back
    if (lk != 0) l = lk;
    if (rk != 0) r = rk;
    if (l != 0 && std::fabs(l) >= std::fabs(F(self, 0x60))) F(self, 0x60) = F(self, 0x74) = l;
    if (r != 0 && std::fabs(r) >= std::fabs(F(self, 0x68))) F(self, 0x68) = F(self, 0x7C) = r;
    if (key(2) || key(3)) F(self, 0x5C) = F(self, 0x70) = 0;  // A / D paddle: no sideways stick
    if (key(14) || key(15)) U(self, 0x58) &= ~0x0Cu, U(self, 0x6C) &= ~0x0Cu;  // Q / E paddle: no camera turn
    static bool told = false;
    if (!told) told = true, LOG("input: raft: Q/A and E/D paddle the left and right arms, middle mouse + mouse paddles");
}

void __fastcall PCController_Update_Hook(void* self, void* /*edx*/) {
    Update_Orig(self);
    BookKeys(self);
    SwapDialogKeys(self);
    tuning::OnGameFrame();  // game thread, once per frame
    if (!g_blocked) UpdateZoom();
    if (g_blocked) {
        g_mouseDx = g_mouseDy = 0;
        return;
    }
    // Left stick at +0x5C/+0x60 (copied to +0x70/+0x74), right stick +0x64/+0x68 (+0x78/+0x7C).
    float target = Walking() ? g_cfg.walkSpeed : 1.0f;
    if (g_cfg.speedWheel && g_speedLevel < target) target = g_speedLevel;
    if (target < 0.999f) {
        const float lx = F(self, 0x5C), ly = F(self, 0x60);
        const float mag = std::sqrt(lx * lx + ly * ly);
        if (mag > target && mag > 0.0001f) {
            const float k = target / mag;
            F(self, 0x5C) = lx * k;
            F(self, 0x60) = ly * k;
            F(self, 0x70) = lx * k;
            F(self, 0x74) = ly * k;
        }
    }
    xpad::Apply(self);
    Raft(self);

    // Under water the game steers like a plane (stick forward = nose down). [Controls] SwimInvert=0
    // (default) turns that round: forward / W swims up. States: submerge 89, swimufo 111.
    if (!g_cfg.swimInvert) {
        const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
        if (h >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) {
            const int16_t st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
            if (st == 89 || st == 111) F(self, 0x60) = -F(self, 0x60), F(self, 0x74) = -F(self, 0x74);
        }
    }

    // First-person Look (button 0x01, also sling aiming): the left stick *position* is the look
    // offset (the view springs back when the stick is released), so the mouse accumulates into a
    // virtual stick that holds its position while Look is held and resets when it is let go.
    {
        static float vx = 0, vy = 0;
        static bool wasLooking = false;
        bool slingAim = false;  // the sling's aim takes the mouse itself (sling.cpp)
        if (g_cfg.slingMouse) {
            const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
            slingAim = h >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2) && *reinterpret_cast<const int16_t*>(h + 0x3DC) == 19;
        }
        const bool looking = g_cfg.mouseCamera && g_cfg.mouseInLook && !slingAim && ((U(self, 0x58) | U(self, 0x6C)) & 0x01);
        if (looking) {
            if (!wasLooking) {
                int ox, oy;
                TakeMouseDelta(&ox, &oy);  // drop motion from before Look was pressed
                vx = vy = 0;
            }
            int dx = 0, dy = 0;
            TakeMouseDelta(&dx, &dy);
            const float k = 0.004f * g_cfg.mouseSens;  // full deflection after ~250 counts
            vx += static_cast<float>(g_cfg.mouseInvertX ? -dx : dx) * k;
            vy += static_cast<float>(g_cfg.mouseInvertY ? dy : -dy) * k;
            const float m = std::sqrt(vx * vx + vy * vy);
            if (m > 1.0f) vx /= m, vy /= m;
            if (vx * vx + vy * vy > F(self, 0x5C) * F(self, 0x5C) + F(self, 0x60) * F(self, 0x60)) {
                F(self, 0x5C) = F(self, 0x70) = vx;
                F(self, 0x60) = F(self, 0x74) = vy;
            }
        }
        wasLooking = looking;

        // Mouse steer: while the steer key is held, recent mouse motion is the left stick, so
        // ledge shimmies, vine swings and grabs go the way the mouse moves. The virtual stick
        // leaks back to centre (time constant 0.3 s): stop moving the mouse and Harry stops.
        static float sx = 0, sy = 0;
        static bool wasSteering = false;
        static LARGE_INTEGER last = {};
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        float dt = last.QuadPart ? static_cast<float>(now.QuadPart - last.QuadPart) / static_cast<float>(freq.QuadPart) : 0.0f;
        if (dt > 0.1f) dt = 0.1f;
        last = now;
        if (g_steering && !looking && g_cfg.steerTarget == 0 && !OnRaft()) {
            // Hands: the right stick (arrow keys) is where Harry reaches / grabs. The mouse moves a
            // virtual stick that stays where it is put while the button is held. (0.54: from its own
            // copy of the motion: the camera keeps turning with the mouse meanwhile)
            if (!wasSteering) {
                int ox, oy;
                TakeHandDelta(&ox, &oy);
                sx = sy = 0;
            }
            int dx = 0, dy = 0;
            TakeHandDelta(&dx, &dy);
            const float k = 0.006f * g_cfg.mouseSens;  // ~170 counts = full reach
            sx += static_cast<float>(g_cfg.mouseInvertX ? -dx : dx) * k;
            sy += static_cast<float>(g_cfg.mouseInvertY ? dy : -dy) * k;
            const float m = std::sqrt(sx * sx + sy * sy);
            if (m > 1.0f) sx /= m, sy /= m;
            if (sx * sx + sy * sy > F(self, 0x64) * F(self, 0x64) + F(self, 0x68) * F(self, 0x68)) {
                F(self, 0x64) = F(self, 0x78) = sx;
                F(self, 0x68) = F(self, 0x7C) = sy;
            }
            // the reach/grab animation is driven by the item-direction buttons the arrow keys also
            // press (up 0x100000, right 0x200000, down 0x400000, left 0x800000), not by the stick
            uint32_t dirBits = 0;
            if (sy > 0.45f) dirBits |= 0x100000;
            if (sx > 0.45f) dirBits |= 0x200000;
            if (sy < -0.45f) dirBits |= 0x400000;
            if (sx < -0.45f) dirBits |= 0x800000;
            U(self, 0x58) |= dirBits;
            U(self, 0x6C) |= dirBits;
        } else if (g_steering && !looking) {
            if (!wasSteering) {
                int ox, oy;
                TakeMouseDelta(&ox, &oy);
                sx = sy = 0;
            }
            int dx = 0, dy = 0;
            TakeMouseDelta(&dx, &dy);
            const float k = 0.012f * g_cfg.mouseSens;  // ~80 counts = full deflection
            const float leak = std::exp(-dt / 0.3f);
            sx = sx * leak + static_cast<float>(g_cfg.mouseInvertX ? -dx : dx) * k;
            sy = sy * leak + static_cast<float>(g_cfg.mouseInvertY ? dy : -dy) * k;
            const float m = std::sqrt(sx * sx + sy * sy);
            if (m > 1.0f) sx /= m, sy /= m;
            if (sx * sx + sy * sy > F(self, 0x5C) * F(self, 0x5C) + F(self, 0x60) * F(self, 0x60)) {
                F(self, 0x5C) = F(self, 0x70) = sx;
                F(self, 0x60) = F(self, 0x74) = sy;
            }
        }
        wasSteering = g_steering && !looking;
    }
    if (g_cfg.debugInputLog && (F(self, 0x78) != 0.0f || F(self, 0x7C) != 0.0f)) {
        static DWORD next = 0;
        if (GetTickCount() >= next) {
            next = GetTickCount() + 300;
            LOG("input: right stick %.2f %.2f (raw %.2f %.2f) left %.2f %.2f buttons %08X %08X", F(self, 0x78), F(self, 0x7C), F(self, 0x64), F(self, 0x68), F(self, 0x70), F(self, 0x74), U(self, 0x58), U(self, 0x6C));
        }
    }
    if (g_cfg.debugInputLog) {  // Harry's per-frame button flags (+0xBB0..+0xBE8), to map them
        const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
        static uint32_t prev[15];
        if (h >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(h + 0xBB0), 15 * 4)) {
            for (int i = 0; i < 15; ++i) {
                const uint32_t v = *reinterpret_cast<const uint32_t*>(h + 0xBB0 + 4 * i);
                if (v != prev[i]) LOG("input: harry +0x%X = %u (buttons %08X)", 0xBB0 + 4 * i, v, U(self, 0x6C)), prev[i] = v;
            }
        }
    }
    SpecialMoves(self);
    Inject(self);
    RopeModifier(self);
    IcePicks(self);
    g_mon.buttons = U(self, 0x6C);
    g_mon.lx = F(self, 0x70);
    g_mon.ly = F(self, 0x74);
    g_mon.rx = F(self, 0x78);
    g_mon.ry = F(self, 0x7C);
    g_mon.walking = Walking();
}

}  // namespace

bool RawDown(uint8_t code) { return Down(code); }
void InjectButtons(uint32_t mask, int frames) {
    InterlockedExchange(&g_injectMask, static_cast<LONG>(mask));
    InterlockedExchange(&g_injectFrames, frames);
}
bool RopeHeld() { return g_ropeHeld; }
bool Steering() { return g_steering; }

uint8_t CapturePress() {
    static bool prev[256];
    int n;
    const keys::KeyInfo* all = keys::All(&n);
    uint8_t found = 0;
    for (int i = 0; i < n; ++i) {
        const int vk = all[i].vk;
        if (!vk) continue;
        const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (down && !prev[all[i].dik] && !found) found = all[i].dik;
        prev[all[i].dik] = down;
    }
    return found;
}

void SetBlocked(bool b) { g_blocked = b; }
void PulsePause() { g_pausePulse = true; }

// [Controls] MouseSensY scales the vertical motion for every mouse use (camera, Look, sling, steer);
// the fraction left over is kept for the next call so slow movements are not lost
void TakeMouseDelta(int* dx, int* dy) {
    *dx = InterlockedExchange(&g_mouseDx, 0);
    const int raw = InterlockedExchange(&g_mouseDy, 0);
    static float rest = 0;
    const float r = g_cfg.mouseSensY > 0.05f ? g_cfg.mouseSensY : 1.0f;
    if (r == 1.0f) {
        *dy = raw;
        rest = 0;
        return;
    }
    const float v = static_cast<float>(raw) * r + rest;
    *dy = static_cast<int>(std::lround(v));
    rest = v - static_cast<float>(*dy);
}

void AddWheel(int delta) {
    if (g_blocked || delta == 0) return;
    const int d = delta > 0 ? 0 : 1;
    int notches = (delta > 0 ? delta : -delta) / WHEEL_DELTA;
    if (notches < 1) notches = 1;  // high-resolution wheels send fractions of a notch
    LONG q = g_wheelQueued[d] + notches;
    InterlockedExchange(&g_wheelQueued[d], q > 2 ? 2 : q);
}

void AddMouseDelta(int dx, int dy) {
    if (!g_cfg.mouseCamera || g_blocked) return;
    // Ignore warps (e.g. the cursor being placed by the system or a remote desktop tool).
    if (dx > 400 || dx < -400 || dy > 400 || dy < -400) return;
    InterlockedExchangeAdd(&g_mouseDx, dx);
    InterlockedExchangeAdd(&g_mouseDy, dy);
    InterlockedExchangeAdd(&g_handDx, dx);
    InterlockedExchangeAdd(&g_handDy, dy);
}
// the mouse motion since the last call, for Harry's hands (steering, the raft's paddles): taken apart
// from the camera's, so the camera can turn with the same motion (0.54)
void TakeHandDelta(int* dx, int* dy) {
    *dx = InterlockedExchange(&g_handDx, 0);
    const int raw = InterlockedExchange(&g_handDy, 0);
    const float r = g_cfg.mouseSensY > 0.05f ? g_cfg.mouseSensY : 1.0f;
    *dy = static_cast<int>(std::lround(static_cast<float>(raw) * r));
}

const Monitor& GetMonitor() { return g_mon; }

float SpeedLevel() { return g_speedLevel; }
double SpeedChangedAt() { return g_speedChangedAt; }
double ZoomChangedAt() { return g_zoomChangedAt; }
double Now() { return NowSec(); }

bool Walking() {
    if (g_cfg.walkMode == 1) return Down(g_cfg.walkKey);
    return g_walkToggled;
}

void Install() {
    int n = 0;
    n += patch::RedirectCall(addr::site_Update_PollKeyboard, reinterpret_cast<void*>(&Keyboard_Poll_Hook));
    n += patch::RedirectCall(addr::site_Update_GetPad, reinterpret_cast<void*>(&Pad_GetState_Hook));
    n += patch::RedirectCall(addr::site_ControllerUpdate_A, reinterpret_cast<void*>(&PCController_Update_Hook));
    n += patch::RedirectCall(addr::site_ControllerUpdate_B, reinterpret_cast<void*>(&PCController_Update_Hook));
    LOG("input: %d/4 hooks installed", n);
}

}  // namespace input
