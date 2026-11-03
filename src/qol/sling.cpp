// Sling with the mouse ([Controls] SlingMouse, SlingSens, SlingWalk, SlingWalkSpeed).
//
// The sling's aim (state 19 slingaim, logic 0x4CD940; the shoulder view with the cross-hair) turns
// with the movement stick: sideways (+0xB84) turns Harry's heading +0x340 at 2 rad/s (smoothed into
// +0x33C at rate 20), forward/back (+0xB80) raises the aim +0x1308 at 1.5 rad/s, clamped to
// -0.9 .. 1.2 (smoothed into +0x1304 at rate 15). It fires with the item direction "up" (+0xB88:
// held = charge, let go = shot, full charge = slingsuper 17); Strike is the sling punch (141). The
// PC port deprecated the sling walk (state 16, "MoveSlingWalk() - was depricated"; already so in the
// Nov 2003 Xbox prototype, whose slingwalk logic is an empty function), so Harry stands while aiming.
// Its animate function (0x4C66D0: slingwalkslow / slingwalkfast blended by speed) and the two
// animations survive.
//
// Here the mouse writes the heading and the aim directly (like a shooter, no turn-rate cap). With
// SlingWalk the movement keys walk instead of turning: Harry is moved here (camera-relative, wall
// test by the world's sphere cast, ground followed), the aim's root motion is off meanwhile, and the
// aim's animate keeps playing (the upper body aims, charges and shoots) with the walk on the legs
// (legs.cpp). Walking off an edge is the aim's own ground test:
// a fall. The mouse buttons work the item without holding the item key in the sling and throw
// states (input.cpp, autoItem).
#include <windows.h>

#include <cmath>
#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/input.h"

namespace overlay { bool IsOpen(); }

namespace legs { double LastStep(); double Clock(); bool ProbeOn(); }

namespace sling {
namespace {

using Fn_t = void(__fastcall*)(void* h);
constexpr uintptr_t kStateTable = 0x8EAB38;
constexpr int kSlingAim = 19;
Fn_t oAim = nullptr;
Fn_t oAimAnim = nullptr;           // slingaim's animate (state table +0x14, 0x4C6C20)
constexpr uintptr_t kWalkAnim = 0x4C66D0;  // slingwalk's animate: still whole in the port
bool g_walking = false, g_walkAnim = false;
float g_walkSpeed = 0, g_walkForward = 1, g_walkSide = 0;  // for legs.cpp: units / s, how much of it is forward (-1 back .. 1), to his left (-1 .. 1)
uint32_t g_savedMode = 3;

float& F(void* h, int o) { return *reinterpret_cast<float*>(static_cast<char*>(h) + o); }
int16_t State(void* h) { return *reinterpret_cast<int16_t*>(static_cast<char*>(h) + 0x3DC); }

// The world's sphere cast (0x6298C0, thiscall(world = Harry +0xC, filter = Harry +0x1940, from*,
// to*, radius, hit info*) ret 0x14, true on a hit): the aim's own ground test casts 2 units down
// from 1 above his feet. Used here to stop at walls and to keep him on the ground.
using Cast_t = bool(__thiscall*)(void*, void*, const float*, const float*, float, void*);
bool Cast(void* h, const float* a, const float* b, float radius) {
    void* world = *reinterpret_cast<void**>(static_cast<char*>(h) + 0xC);
    if (!world) return true;
    alignas(16) uint8_t info[0x100] = {};
    return reinterpret_cast<Cast_t>(0x6298C0)(world, static_cast<char*>(h) + 0x1940, a, b, radius, info);
}

// Moving: Harry's place is the translation of his matrix +0x840 (+0x870), with a copy in +0x2F0
// (+0x320) that the aim's ground test reads. Each frame he moves by the wish direction (dirx, diry,
// length 0..1) at SlingWalkSpeed, unless a cast at chest height towards the new place hits
// something (then each axis on its own: sliding along walls); the ground test of the aim itself
// drops him into a fall at an edge. The game's velocity (+0x330) follows so speed readouts and
// effects see the walk.
void Walk(void* h, float dirx, float diry) {
    float* vel = &F(h, 0x330);
    uint32_t& mode = *reinterpret_cast<uint32_t*>(static_cast<char*>(h) + 0xB64);
    if (dirx == 0.0f && diry == 0.0f) {
        if (g_walking) {
            vel[0] = vel[1] = 0.0f;
            F(h, 0x344) = 0.0f;
            mode = g_savedMode;
        }
        g_walking = false;
        return;
    }
    // the walk animation has root motion; the aim's movement mode (+0xB64, bit 0/1 = x/y root motion
    // applied, 0x4C31FD) would add it to the walk below, so it is off while walking
    if (!g_walking) g_savedMode = mode;
    g_walking = true;
    mode = 0;
    const float dt = *reinterpret_cast<const float*>(0x8FB968);  // the game's step (1/60)
    const float speed = g_cfg.slingWalkSpeed > 0.5f ? g_cfg.slingWalkSpeed : 9.0f;
    float* pos = &F(h, 0x870);
    const float step[2] = {dirx * speed * dt, diry * speed * dt};
    const float chest = 2.5f, r = 0.9f;
    const float from[3] = {pos[0], pos[1], pos[2] + chest};
    float mv[2] = {step[0], step[1]};
    // look a little further than this frame's step so he stops a body width from the wall
    auto Clear = [&](float sx, float sy) {
        const float l = std::sqrt(sx * sx + sy * sy);
        if (l < 1e-5f) return true;
        const float k = (l + r) / l;
        const float to[3] = {from[0] + sx * k, from[1] + sy * k, from[2]};
        return !Cast(h, from, to, 0.5f);
    };
    if (!Clear(mv[0], mv[1])) {
        if (Clear(mv[0], 0)) mv[1] = 0;
        else if (Clear(0, mv[1])) mv[0] = 0;
        else mv[0] = mv[1] = 0;
    }
    pos[0] += mv[0], pos[1] += mv[1];
    {
        // facing: the matrix's Y row (+0x850). 0.38.x took -Y, which flipped forward and back (the
        // legs walked backwards going forward and the other way round)
        const float fx = F(h, 0x850), fy = F(h, 0x854), fl = std::sqrt(fx * fx + fy * fy);
        const float ml = std::sqrt(mv[0] * mv[0] + mv[1] * mv[1]);
        g_walkSpeed = dt > 0 ? ml / dt : 0.0f;
        g_walkForward = fl > 1e-4f && ml > 1e-6f ? (mv[0] * fx + mv[1] * fy) / (fl * ml) : 1.0f;
        g_walkSide = fl > 1e-4f && ml > 1e-6f ? (fx * mv[1] - fy * mv[0]) / (fl * ml) : 0.0f;
    }
    F(h, 0x320) += mv[0], F(h, 0x324) += mv[1];
    if (legs::ProbeOn()) {  // the sling probe: the walk as sling.cpp sees it, whether or not the legs run
        static double at = 0;
        const double now = legs::Clock();
        if (now - at >= 0.25) {
            at = now;
            const double last = legs::LastStep();
            LOG("slingprobe: walking: step %.2f %.2f (speed %.2f, forward %.2f, left %.2f), %s", mv[0], mv[1], g_walkSpeed, g_walkForward, g_walkSide,
                last <= 0 ? "the legs have NOT run yet" : now - last > 0.3 ? "the legs have NOT run for a while" : "the legs run");
        }
    }
    vel[0] = dt > 0 ? mv[0] / dt : 0, vel[1] = dt > 0 ? mv[1] / dt : 0;
    F(h, 0x344) = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1]);
    // stay on the ground: down to 1.5 below the feet, and follow it (slopes, steps)
    const float top[3] = {pos[0], pos[1], pos[2] + 1.0f};
    for (float drop = 0.0f; drop <= 1.5f; drop += 0.25f) {
        const float bot[3] = {pos[0], pos[1], pos[2] + 0.75f - drop};
        if (Cast(h, top, bot, 0.3f)) {
            const float adj = 0.75f - drop - 0.25f;  // where the probe first touched, roughly
            if (adj < -0.05f || adj > 0.05f) {
                pos[2] += adj * 0.5f;
                F(h, 0x328) += adj * 0.5f;
            }
            break;
        }
    }
    static int logged = 0;
    if (logged++ == 0) LOG("sling: walking while aiming (%.1f units/s)", speed);
}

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
    if (!g_cfg.slingWalk) return oAim(h);
    // walking while aiming: the keys move Harry instead of turning the aim (the mouse aims)
    const float fwd = F(h, 0xB80), side = F(h, 0xB84);
    const bool keys = std::fabs(fwd) > 0.05f || std::fabs(side) > 0.05f;
    if (keys && g_cfg.mouseCamera) F(h, 0xB80) = F(h, 0xB84) = 0.0f;
    oAim(h);
    F(h, 0xB80) = fwd, F(h, 0xB84) = side;
    if (!keys || !g_cfg.mouseCamera || State(h) != kSlingAim) {
        Walk(h, 0, 0);
        return;
    }
    // camera-relative like the game's own move (camera axes +0x440 / +0x44C, as DoMoveWalkRun)
    const float wx = side * F(h, 0x440) - fwd * F(h, 0x44C), wy = side * F(h, 0x444) - fwd * F(h, 0x450);
    const float n = std::sqrt(wx * wx + wy * wy);
    if (n < 1e-3f) return Walk(h, 0, 0);
    const float m = n > 1.0f ? 1.0f : n;
    Walk(h, wx / n * m, wy / n * m);
}

// Animation while walking: the sling walk's own animate (slingwalkslow / slingwalkfast blended by
// speed, from the walk blend table 0x8EC8D0 entry 6 = 0x8EC844), the aim's otherwise. Leaving the
// walk fades its two animations out again (the aim's animate does not know them).
using Weight_t = void(__thiscall*)(void*, void*, float, float, float);  // 0x61D1A0: (anim, weight, rate, eps)
void __fastcall AimAnim_Hook(void* h) {
    // The sling walk's own animations (slingwalkslow / fast, left from the cut sling walk) moved the
    // whole body: the arms swung about instead of holding the aim, and the aim's charge and shot
    // animations (which the shot waits for) never played, so he could not shoot while walking. The
    // aim's own animate runs now while he walks too; legs.cpp walks his legs under it
    // ([Controls] SlingWalkLegs). Without the walking legs, the sling walk's animations as before.
    if (g_walking && State(h) == kSlingAim && !g_cfg.slingWalkLegs) {
        reinterpret_cast<Fn_t>(kWalkAnim)(h);
        g_walkAnim = true;
        return;
    }
    if (g_walking && State(h) == kSlingAim) {
        // the aim's animate blends in the sling walk's animations by Harry's speed (+0x344, and the
        // velocity +0x330): his arms swung with them. For the aim's animate he stands still; the
        // legs walk in legs.cpp.
        float* vel = &F(h, 0x330);
        const float v0 = vel[0], v1 = vel[1], sp = F(h, 0x344);
        vel[0] = vel[1] = 0.0f;
        F(h, 0x344) = 0.0f;
        oAimAnim(h);
        vel[0] = v0, vel[1] = v1, F(h, 0x344) = sp;
        return;
    }
    if (g_walkAnim) {
        g_walkAnim = false;
        const uintptr_t list = *reinterpret_cast<const uintptr_t*>(static_cast<char*>(h) + 0xE54);
        const int first = static_cast<int>((*reinterpret_cast<const uintptr_t*>(0x8EC8E8) - 0x8EC6A0) / 0x1C);
        if (list)
            for (int i = first; i <= first + 1; ++i) {
                void* anim = *reinterpret_cast<void* const*>(list + i * 0xC + 4);
                if (anim) reinterpret_cast<Weight_t>(0x61D1A0)(static_cast<char*>(h) + 0xB4, anim, 0.0f, 12.0f, 0.01f);
            }
    }
    oAimAnim(h);
}

}  // namespace

// Harry holds the sling: his inventory (+0x93C) has it as the current item (+0x10); the sling's
// item object is the first entry of the item table 0x8EEB94 (the one HarryAddInventoryItem uses)
// the world's sphere cast from a to b (Harry's collision filter): true when something is in the way
// (mousecam.cpp keeps the low look-up camera out of walls and the ground)
bool Blocked(const float* a, const float* b, float radius) {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000) return false;
    return Cast(reinterpret_cast<void*>(h), a, b, radius);
}

// walking with the sling up (legs.cpp plays the walk cycle on the legs)
bool Walking(float* speed, float* forward) {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (!g_walking || !h || State(reinterpret_cast<void*>(h)) != kSlingAim) return false;
    if (speed) *speed = g_walkSpeed;
    if (forward) *forward = g_walkForward;
    return g_walkSpeed > 0.3f;
}

float WalkSide() { return g_walkSide; }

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
    const uintptr_t aslot = slot + 4;  // +0x14: animate
    if (*reinterpret_cast<uint32_t*>(aslot) == 0x4C6C20 && patch::MatchesHex(kWalkAnim, "55 8B EC 83 EC 24")) {
        oAimAnim = *reinterpret_cast<Fn_t*>(aslot);
        const uintptr_t ta = reinterpret_cast<uintptr_t>(&AimAnim_Hook);
        patch::Write(aslot, &ta, 4);
    }
    LOG("sling: mouse aim hooked");
}

}  // namespace sling
