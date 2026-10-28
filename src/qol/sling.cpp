// Sling with the mouse ([Controls] SlingMouse, SlingSens).
//
// The sling's aim (state 19 slingaim, logic 0x4CD940; the shoulder view with the cross-hair) turns
// with the movement stick: sideways (+0xB84) turns Harry's heading +0x340 at 2 rad/s (smoothed into
// +0x33C at rate 20), forward/back (+0xB80) raises the aim +0x1308 at 1.5 rad/s, clamped to
// -0.9 .. 1.2 (smoothed into +0x1304 at rate 15). It fires with the item direction "up" (+0xB88:
// held = charge, let go = shot, full charge = slingsuper 17); Strike is the sling punch (141). The
// PC port deprecated the sling walk (state 16, "MoveSlingWalk() - was depricated"), so Harry stands
// while aiming. (Calling the ground move DoMoveWalkRun 0x4D2260 from the aim sets a velocity but
// nothing moves him: the aim's movement mode +0xB64 = 3 is a standing one.)
//
// Here the mouse writes the heading and the aim directly (like a shooter, no turn-rate cap); the
// keys still turn it too. The mouse buttons work the item without holding the item key in the sling
// and throw states (input.cpp, autoItem).
#include <windows.h>

#include <cmath>
#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/input.h"

namespace overlay { bool IsOpen(); }

namespace sling {
namespace {

using Fn_t = void(__fastcall*)(void* h);
constexpr uintptr_t kStateTable = 0x8EAB38;
constexpr int kSlingAim = 19;
Fn_t oAim = nullptr;

float& F(void* h, int o) { return *reinterpret_cast<float*>(static_cast<char*>(h) + o); }

void __fastcall Aim_Hook(void* h) {
    if (!g_cfg.slingMouse) return oAim(h);
    // mouse: heading and aim height
    int dx = 0, dy = 0;
    if (g_cfg.mouseCamera && !overlay::IsOpen()) input::TakeMouseDelta(&dx, &dy);
    if (!*reinterpret_cast<uint8_t*>(static_cast<char*>(h) + 0x3D9)) dx = dy = 0;  // first frame: motion from before
    const float k = 0.0022f * g_cfg.mouseSens * g_cfg.slingSens;  // radians per count
    if (dx) F(h, 0x340) -= static_cast<float>(g_cfg.mouseInvertX ? -dx : dx) * k;
    if (dy) {
        float p = F(h, 0x1308) - static_cast<float>(g_cfg.mouseInvertY ? -dy : dy) * k;
        F(h, 0x1308) = p < -0.9f ? -0.9f : p > 1.2f ? 1.2f : p;
    }
    oAim(h);
}

}  // namespace

// Harry holds the sling: his inventory (+0x93C) has it as the current item (+0x10); the sling's
// item object is the first entry of the item table 0x8EEB94 (the one HarryAddInventoryItem uses)
bool Equipped() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x93C), 4)) return false;
    const uintptr_t inv = *reinterpret_cast<const uintptr_t*>(h + 0x93C);
    if (inv < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(inv + 0x10), 4)) return false;
    const uintptr_t cur = *reinterpret_cast<const uintptr_t*>(inv + 0x10);
    return cur && cur == *reinterpret_cast<const uintptr_t*>(0x8EEB94);
}

void Install() {
    const uintptr_t slot = kStateTable + kSlingAim * 0x30 + 0x10;
    if (*reinterpret_cast<uint32_t*>(slot) != 0x4CD940) {
        LOG("sling: slingaim logic not as expected, mouse aim off");
        return;
    }
    oAim = *reinterpret_cast<Fn_t*>(slot);
    const uintptr_t to = reinterpret_cast<uintptr_t>(&Aim_Hook);
    patch::Write(slot, &to, 4);
    LOG("sling: mouse aim hooked");
}

}  // namespace sling
