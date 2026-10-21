#include "xpad.h"

#include <windows.h>
#include <xinput.h>

#include <cmath>
#include <cstring>
#include <initializer_list>

#include "../core/config.h"
#include "../core/log.h"

namespace xpad {

int g_map[kButtons];

namespace {

using GetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
GetState_t g_getState = nullptr;
bool g_loaded = false;
bool g_connected = false;
int g_pad = -1;
DWORD g_nextScan = 0;
float g_rx = 0, g_ry = 0;

const char* kButtonNames[kButtons] = {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start",
                                      "LS", "RS", "DpadUp", "DpadDown", "DpadLeft", "DpadRight"};
const char* kActionNames[kActions] = {"None",     "Jump",    "Crouch",    "Strike",     "Run",      "Look",
                                      "Sneak",    "LookLeft", "LookRight", "Pause",      "Extra100", "ToggleItem",
                                      "Extra400", "ItemUp",  "ItemDown",  "ItemLeft",   "ItemRight"};
// Controller bit per action (PCController_GetButtons 0x664320); items go to the right stick.
const uint32_t kBits[kActions] = {0, 0x40, 0x10, 0x80, 0x20, 0x01, 0x02, 0x04, 0x08, 0x800, 0x100, 0x200, 0x400, 0, 0, 0, 0};

bool Load() {
    if (g_loaded) return g_getState != nullptr;
    g_loaded = true;
    for (const char* dll : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"}) {
        HMODULE m = LoadLibraryA(dll);
        if (!m) continue;
        g_getState = reinterpret_cast<GetState_t>(GetProcAddress(m, "XInputGetState"));
        if (g_getState) {
            LOG("xpad: using %s", dll);
            return true;
        }
    }
    LOG("xpad: no XInput DLL found");
    return false;
}

void Stick(SHORT sx, SHORT sy, float dead, float* ox, float* oy) {
    // radial deadzone so diagonals keep their full range
    float x = sx / 32767.0f, y = sy / 32767.0f;
    const float m = std::sqrt(x * x + y * y);
    if (m < dead) {
        *ox = *oy = 0;
        return;
    }
    const float k = (m > 1.0f ? 1.0f : m - dead) / (1.0f - dead) / m;
    *ox = x * k;
    *oy = y * k;
    if (*ox > 1) *ox = 1;
    if (*ox < -1) *ox = -1;
    if (*oy > 1) *oy = 1;
    if (*oy < -1) *oy = -1;
}

bool Poll(XINPUT_STATE* st) {
    if (!g_cfg.xinput || !Load()) return g_connected = false;
    if (g_pad >= 0 && g_getState(static_cast<DWORD>(g_pad), st) == ERROR_SUCCESS) return g_connected = true;
    // XInputGetState on an empty slot is slow: rescan at most every 2 seconds.
    const DWORD now = GetTickCount();
    if (g_pad >= 0 || now >= g_nextScan) {
        g_nextScan = now + 2000;
        const int prev = g_pad;
        g_pad = -1;
        for (int i = 0; i < 4; ++i)
            if (g_getState(static_cast<DWORD>(i), st) == ERROR_SUCCESS) {
                g_pad = i;
                if (prev != i) LOG("xpad: controller %d connected", i);
                return g_connected = true;
            }
        if (prev >= 0) LOG("xpad: controller %d disconnected", prev);
    }
    return g_connected = false;
}

inline float& F(void* c, int off) { return *reinterpret_cast<float*>(static_cast<char*>(c) + off); }
inline uint32_t& U(void* c, int off) { return *reinterpret_cast<uint32_t*>(static_cast<char*>(c) + off); }

}  // namespace

const char* ButtonName(int b) { return b >= 0 && b < kButtons ? kButtonNames[b] : "?"; }
const char* ActionName(int a) { return a >= 0 && a < kActions ? kActionNames[a] : "?"; }
int ActionFromName(const char* s) {
    for (int a = 0; a < kActions; ++a)
        if (_stricmp(s, kActionNames[a]) == 0) return a;
    return -1;
}

void DefaultMap() {
    // Back and the right stick click are the Xbox's own 0x100 and 0x400 (Xbox pad reader 0x3FFB68)
    const int def[kButtons] = {Jump,   Run,       Strike, ToggleItem, LookLeft, LookRight, Look,     Crouch,
                               Extra100, Pause,   Sneak,  Extra400,   ItemUp,   ItemDown,  ItemLeft, ItemRight};
    std::memcpy(g_map, def, sizeof(def));
}

bool Connected() { return g_connected; }

void CameraStick(float* x, float* y) {
    *x = g_connected ? g_rx : 0.0f;
    *y = g_connected ? g_ry : 0.0f;
}

void Apply(void* c) {
    XINPUT_STATE st;
    if (!Poll(&st)) {
        g_rx = g_ry = 0;
        return;
    }
    const XINPUT_GAMEPAD& p = st.Gamepad;
    const float dead = g_cfg.padDeadzone;
    bool down[kButtons] = {};
    const WORD w = p.wButtons;
    down[A] = w & XINPUT_GAMEPAD_A;
    down[B] = w & XINPUT_GAMEPAD_B;
    down[X] = w & XINPUT_GAMEPAD_X;
    down[Y] = w & XINPUT_GAMEPAD_Y;
    down[LB] = w & XINPUT_GAMEPAD_LEFT_SHOULDER;
    down[RB] = w & XINPUT_GAMEPAD_RIGHT_SHOULDER;
    down[LT] = p.bLeftTrigger > 64;
    down[RT] = p.bRightTrigger > 64;
    down[Back] = w & XINPUT_GAMEPAD_BACK;
    down[Start] = w & XINPUT_GAMEPAD_START;
    down[LS] = w & XINPUT_GAMEPAD_LEFT_THUMB;
    down[RS] = w & XINPUT_GAMEPAD_RIGHT_THUMB;
    down[DUp] = w & XINPUT_GAMEPAD_DPAD_UP;
    down[DDown] = w & XINPUT_GAMEPAD_DPAD_DOWN;
    down[DLeft] = w & XINPUT_GAMEPAD_DPAD_LEFT;
    down[DRight] = w & XINPUT_GAMEPAD_DPAD_RIGHT;

    uint32_t bits = 0;
    float ix = 0, iy = 0;  // item / game right stick
    for (int b = 0; b < kButtons; ++b) {
        if (!down[b]) continue;
        const int a = g_map[b];
        if (a <= None || a >= kActions) continue;
        bits |= kBits[a];
        if (a == ItemUp) iy = 1;
        if (a == ItemDown) iy = -1;
        if (a == ItemLeft) ix = -1;
        if (a == ItemRight) ix = 1;
    }

    float lx, ly;
    Stick(p.sThumbLX, p.sThumbLY, dead, &lx, &ly);
    Stick(p.sThumbRX, p.sThumbRY, dead, &g_rx, &g_ry);

    // Buttons: raw mask +0x58 and the per-frame copy +0x6C.
    U(c, 0x58) |= bits;
    U(c, 0x6C) |= bits;
    // Left stick +0x5C/+0x60 (+0x70/+0x74): the pad wins when it is deflected further.
    if (lx * lx + ly * ly > F(c, 0x5C) * F(c, 0x5C) + F(c, 0x60) * F(c, 0x60)) {
        F(c, 0x5C) = F(c, 0x70) = lx;
        F(c, 0x60) = F(c, 0x74) = ly;
    }
    // Game right stick (items) +0x64/+0x68 (+0x78/+0x7C).
    if (ix != 0 || iy != 0) {
        F(c, 0x64) = F(c, 0x78) = ix;
        F(c, 0x68) = F(c, 0x7C) = iy;
    }
}

}  // namespace xpad
