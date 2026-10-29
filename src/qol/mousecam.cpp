// Mouse look for the third-person follow camera.
//
// EICameraFollow::UpdateStateFollow (0x450E20, thiscall(float dt), vtable slot 109 of the
// follow-camera family: 0x871050, 0x8715F0 (EICameraTethered), 0x871840, 0x871FB0, 0x872AE8)
// keeps the camera's orbit around its target in three floats (PC offsets; Xbox debug is -0x50):
//   +0x14C distance   +0x150 pitch   +0x154 yaw          (Xbox debug: +0xFC, +0x100, +0x104)
// It reads them, runs the follow/lag logic (0x450C30 and friends) and writes them back, so
// adding the mouse movement to yaw/pitch before it runs turns the camera like a stick would,
// while the game keeps doing its collision and line-of-sight handling. Harry's movement is
// camera-relative, so "forward" follows the view.
//
// (0.2's "mouse camera" pushed the mouse into the right stick, which in this game moves
// Harry's hands / item selection, not the camera.)
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "../input/input.h"
#include "../input/xpad.h"

namespace tuning { extern float g_camDistance; }
namespace dev { bool Noclip(); }
namespace postfx { float HalfFovY(); }

namespace mousecam {
namespace {

using Follow_t = void(__thiscall*)(void*, uint32_t);
const auto Follow_Orig = reinterpret_cast<Follow_t>(addr::EICameraFollow_UpdateStateFollow);

constexpr float kPitchSign = 1.0f;  // + pitch = the camera looks down (checked in the game)
inline float& F(void* c, int off) { return *reinterpret_cast<float*>(static_cast<char*>(c) + off); }

int g_logged = 0;
volatile double g_lastFollow = -100;
volatile float g_pitchNow = 0;      // the player's follow camera's pitch (radians, + = looking down)
volatile double g_pitchAt = -100;  // the player's follow camera last ran (postfx: cutscene = it stopped)

// [Controls] CameraLookUp. The follow camera builds its view matrix in 0x448E50 with
// LookAt(eye +0xCC, look point +0x758, up) (0x6EE560, called at 0x449B9A / 0x449BC4). The orbit
// cannot go below just above Harry's feet (lower, it is in the ground), so it could not look up.
// Past that point the rest of the upward input raises the look point around the eye, as far as keeps
// Harry in the picture: his head and chest stay above the bottom edge (0.35.1 turned the view freely
// and framed him out). Harry's head follows the view (headlook), so he looks up with it. The camera
// does not move and the field of view never changes (0.32 - 0.35.0 widened it).
volatile float g_lookUp = 0;      // radians the view is raised past the orbit's lowest point
volatile float g_lookRoom = 1.0f;  // how far it can be raised with Harry still in the picture (LookAt_Hook)
constexpr float kMaxElevation = 1.40f;  // the view's own elevation stops at 80 degrees (LookAt degenerates at 90)
constexpr float kHarryChest = 2.6f;     // world units above Harry's feet kept in the picture: his head and chest (he is ~4.6 tall)

uintptr_t Harry() { return *reinterpret_cast<volatile uintptr_t*>(0x917034); }
bool IsHarrys(const void* cam) { const uintptr_t h = Harry(); return h && *reinterpret_cast<const uintptr_t*>(static_cast<const char*>(cam) + 0x64C) == h; }

using LookAt_t = void*(__thiscall*)(void*, const float*, const float*, const float*);
const auto LookAt_Orig = reinterpret_cast<LookAt_t>(0x6EE560);
void* __fastcall LookAt_Hook(void* m, void* /*edx*/, const float* e, const float* target, const float* up) {
    char* cam = static_cast<char*>(m) - 0xE0;
    float t[3] = {target[0], target[1], target[2]};
    if (g_cfg.cameraLookUp && IsHarrys(cam)) {
        const float d[3] = {t[0] - e[0], t[1] - e[1], t[2] - e[2]};
        const float h = std::sqrt(d[0] * d[0] + d[1] * d[1]), len = std::sqrt(h * h + d[2] * d[2]);
        if (h > 1e-3f && len > 1e-3f) {
            const float el0 = std::atan2(d[2], h);
            float half = postfx::HalfFovY();
            if (!(half > 0.1f && half < 1.4f)) half = 0.6f;
            // the point that must stay in: Harry's chest, as seen from the eye
            const float* hp = reinterpret_cast<const float*>(Harry() + 0x870);
            const float c[3] = {hp[0] - e[0], hp[1] - e[1], hp[2] + kHarryChest - e[2]};
            const float elChest = std::atan2(c[2], std::sqrt(c[0] * c[0] + c[1] * c[1]));
            const float elMax = std::fmin(kMaxElevation, elChest + half - 0.06f);
            g_lookRoom = std::fmax(0.0f, elMax - el0);
            const float lu = g_lookUp;
            if (lu > 1e-3f) {
                float el = el0 + lu;
                if (el > elMax) el = elMax;
                if (el > el0) {
                    const float cs = std::cos(el) * len / h, sn = std::sin(el) * len;
                    t[0] = e[0] + d[0] * cs, t[1] = e[1] + d[1] * cs, t[2] = e[2] + sn;
                    return LookAt_Orig(m, e, t, up);
                }
            }
        }
    }
    return LookAt_Orig(m, e, target, up);  // untouched otherwise: the game's own pointers
}

// Zoom (Z / X, Gameplay > Camera distance): a factor on the follow camera's desired distance
// (+0x144). The game sets that field from the level and camera volumes; the last value it wrote is
// remembered per camera (base) and scaled (set). Per camera since 0.31: one value kept for whichever
// camera ran last made the jump's camera scale the follow camera's distance again.
// The game also turns the camera's actual position back into an orbit (0x451D00: distance and pitch
// from eye - target; after a level loads, when a camera takes over, when collision pulls it in).
// That distance is already zoomed; taken as the game's own it was zoomed again, and after every load
// the camera crept in (19.3 -> 16.4 -> 14.1 -> 12.9...) until Z / X reset it. What 0x451D00 writes
// never becomes the base now: the base changes only when the level, a camera volume or a script
// sets the distance, and the camera always aims at base * zoom. (Zooming the finished view instead,
// by moving the eye in the LookAt, left a reloaded level black; dividing 0x451D00's distance by the
// zoom pushed the camera out, as that function also follows the camera's own settling.)
struct Dist {
    void* cam;
    float base, set;
};
Dist g_dists[8] = {};
int g_nextDist = 0;
// a distance the game copied from another camera's zoomed one (cameras hand over by copying their
// orbit, 0x457A70): that camera's base, else the value itself
float Unzoomed(const void* cam, float want) {
    for (const Dist& e : g_dists)
        if (e.cam && e.cam != cam && e.set > 0 && std::fabs(e.set - want) < 1e-3f) return e.base;
    return want;
}
Dist* DistFor(void* cam, float want) {
    for (Dist& e : g_dists)
        if (e.cam == cam) return &e;
    Dist* d = &g_dists[g_nextDist++ % 8];
    d->cam = cam, d->base = want, d->set = -1;
    return d;
}
float Zoom() { return tuning::g_camDistance > 0.2f ? tuning::g_camDistance : 1.0f; }

using Orbit_t = void(__thiscall*)(void*, const float*, const float*, char);
const auto Orbit_Orig = reinterpret_cast<Orbit_t>(0x451D00);
void __fastcall Orbit_Hook(void* cam, void* /*edx*/, const float* eye, const float* target, char snap) {
    Orbit_Orig(cam, eye, target, snap);
    const float want = F(cam, 0x144);
    for (Dist& e : g_dists)
        if (e.cam == cam) {
            if (g_cfg.debugInputLog) LOG("mousecam: cam %p: orbit from its position, distance %.3f (base stays %.3f)", cam, want, e.base);
            e.set = want;  // not the game's own distance: the base stays, and the next update aims at base * zoom again
        }
}

// Orbit fields of the follow camera (PC offsets):
//   +0x140 desired yaw   +0x144 desired distance   +0x148 desired pitch
//   +0x14C distance      +0x150 pitch               +0x154 yaw
//   +0x3B0 pitch max     +0x3D0 pitch min
// 0x450C30 eases current -> desired every frame (yaw through an angle lerp), which is the
// "camera swings back behind Harry" behaviour. While the player is steering the camera we set
// desired = current, so it stays where it was put; after MouseLookHold seconds without camera
// input the game's own follow logic takes over again.
struct Hold {
    void* cam = nullptr;
    double until = 0;
};
Hold g_hold;

double Now() {
    static LARGE_INTEGER freq = {};
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(freq.QuadPart);
}

float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

void __fastcall Follow_Hook(void* self, void* /*edx*/, uint32_t arg) {
    g_lastFollow = Now();
    int dx = 0, dy = 0;
    if (!input::Steering()) input::TakeMouseDelta(&dx, &dy);  // steering: the mouse is Harry's stick
    float& pitch = F(self, 0x150);
    float& yaw = F(self, 0x154);
    if (g_logged < 3) {
        LOG("mousecam: follow cam %p dist %.2f/%.2f pitch %.3f/%.3f [%.3f..%.3f] yaw %.3f/%.3f", self, F(self, 0x14C),
            F(self, 0x144), pitch, F(self, 0x148), F(self, 0x3D0), F(self, 0x3B0), yaw, F(self, 0x140));
        ++g_logged;
    }
    const double now = Now();
    static double last = 0;
    const float dt = last > 0 ? static_cast<float>(Clamp(static_cast<float>(now - last), 0.0f, 0.1f)) : 0.0f;
    last = now;

    float turn = 0, tilt = 0;  // radians this frame
    if (g_cfg.mouseCamera && (dx || dy)) {
        const float k = 0.0025f * g_cfg.mouseSens;  // radians per mouse count
        turn += static_cast<float>(dx) * k * (g_cfg.mouseInvertX ? -1.0f : 1.0f);
        tilt += static_cast<float>(g_cfg.mouseInvertY ? -dy : dy) * k;
    }
    float sx, sy;
    xpad::CameraStick(&sx, &sy);
    if (sx != 0.0f || sy != 0.0f) {
        const float rate = 2.6f * g_cfg.padCameraSpeed * dt;  // ~150 deg/s at full tilt
        turn += sx * rate * (g_cfg.padInvertX ? -1.0f : 1.0f);
        tilt += sy * rate * 0.6f * (g_cfg.padInvertY ? 1.0f : -1.0f);
    }

    const bool steering = turn != 0.0f || tilt != 0.0f;
    if (steering) {
        g_hold.cam = self;
        g_hold.until = now + g_cfg.mouseHold;
        yaw += turn;
        float lo = F(self, 0x3D0), hi = F(self, 0x3B0);
        if (!(lo < hi) || hi - lo > 3.0f) lo = -1.2f, hi = 1.2f;  // sanity
        // [Controls] CameraFreePitch: past the level's limits, nearly straight up and down (the game's
        // own collision still keeps the camera out of walls and the ground)
        // Below the target (pitch < 0) the camera went through the ground (its target is low on Harry),
        // so only the top is opened: from the level's own lowest point up to nearly overhead.
        if (g_cfg.cameraFreePitch) hi = std::fmax(hi, 1.45f);
        // the target is at Harry's feet: level with it (the game's lowest, 0), the camera sat in the
        // floor and looked at its underside. A few degrees above stays clear of flat ground.
        lo = std::fmax(lo, 0.12f);
        if (hi < lo) hi = lo;
        // tilting down while looking up levels the view first; tilting up past the lowest point looks up
        if (tilt > 0 && g_lookUp > 0) {
            const float back = std::fmin(tilt, g_lookUp);
            g_lookUp = g_lookUp - back;
            tilt -= back;
        }
        float np = pitch + tilt;
        if (np < lo && tilt < 0 && g_cfg.cameraLookUp && IsHarrys(self)) {
            g_lookUp = std::fmin(g_lookUp + (std::fmin(pitch, lo) - np), g_lookRoom);  // the part below the lowest point
        }
        pitch = Clamp(np, lo, hi);
        // the game eases the pitch back inside its own limits (+0x3B0): widen it too
        if (g_cfg.cameraFreePitch) F(self, 0x3B0) = std::fmax(F(self, 0x3B0), hi);
    }
    const bool holding = g_hold.cam == self && (now < g_hold.until || g_cfg.mouseHold <= 0);  // 0: until moved again
    if (holding) {
        F(self, 0x140) = yaw;    // desired yaw
        F(self, 0x148) = pitch;  // desired pitch
    } else if (g_lookUp > 0 && IsHarrys(self)) {
        // the game's follow logic took over again: the view levels off with the swing back
        g_lookUp = std::fmax(0.0f, g_lookUp - 1.5f * dt);
    }
    if (!g_cfg.cameraLookUp) g_lookUp = 0;
    Dist* dd = DistFor(self, F(self, 0x144));
    float& want = F(self, 0x144);
    if (want != dd->set) {  // the game wrote a new one
        if (g_cfg.debugInputLog) LOG("mousecam: cam %p: the game set distance %.3f (base was %.3f)", self, want, dd->base);
        dd->base = Unzoomed(self, want);
    }
    dd->set = want = dd->base * Zoom();
    // Noclip: the follow camera's target (+0xB4, copy +0xC0) comes from Harry's movement code, which
    // does not run while flying, so it stayed where the flight began. Carry it along with Harry.
    {
        static bool flying = false;
        static float off[3];
        const uintptr_t harry = *reinterpret_cast<volatile uintptr_t*>(0x917034);
        const bool mine = harry && *reinterpret_cast<uintptr_t*>(static_cast<char*>(self) + 0x64C) == harry;
        if (mine && dev::Noclip()) {
            const float* hp = reinterpret_cast<const float*>(harry + 0x870);
            if (!flying)
                for (int i = 0; i < 3; ++i) off[i] = F(self, 0xB4 + 4 * i) - hp[i];
            flying = true;
            for (int i = 0; i < 3; ++i) F(self, 0xB4 + 4 * i) = F(self, 0xC0 + 4 * i) = hp[i] + off[i];
        } else if (mine) {
            flying = false;
        }
    }
    const float yawIn = yaw, pitchIn = pitch;
    Follow_Orig(self, arg);
    if (want != dd->set) {  // set inside the update (camera volume, script): a new base
        if (g_cfg.debugInputLog) LOG("mousecam: cam %p: distance %.3f set inside the update (base was %.3f)", self, want, dd->base);
        dd->base = Unzoomed(self, want);
        dd->set = want = dd->base * Zoom();
    }
    // the pitch for the status panel
    if (IsHarrys(self)) g_pitchNow = F(self, 0x150), g_pitchAt = Now();
    static int dbg = 0;
    if (g_cfg.debugInputLog && steering && dbg < 200) {
        ++dbg;
        LOG("mousecam: d(%d,%d) yaw %.3f->%.3f (want %.3f) pitch %.3f->%.3f", dx, dy, yawIn, F(self, 0x154), F(self, 0x140), pitchIn,
            F(self, 0x150));
    }
}

}  // namespace

// degrees the view is tilted up past the orbit's lowest point (0 = none)
float LookUpDeg() { return Now() - g_pitchAt > 0.25 ? 0.0f : g_lookUp * 57.2958f; }

// the follow camera's pitch in degrees (+ = looking down), or -999 when it is not running
float PitchDeg() { return Now() - g_pitchAt > 0.25 ? -999.0f : g_pitchNow * kPitchSign * 57.2958f; }

// seconds since the follow camera last updated (large in cutscenes, menus and loading screens)
double SinceFollow() { return Now() - g_lastFollow; }

void Install() {
    if (!patch::MatchesHex(addr::EICameraFollow_UpdateStateFollow, "55 8B EC 81 EC E0 00 00 00")) {
        LOG("mousecam: UpdateStateFollow not as expected, mouse look disabled");
        return;
    }
    int n = 0;
    for (uintptr_t slot : addr::vt_UpdateStateFollow)
        if (patch::MatchesHex(slot, "20 0E 45 00")) {
            const uintptr_t hook = reinterpret_cast<uintptr_t>(&Follow_Hook);
            n += patch::Write(slot, &hook, sizeof(hook));
        }
    for (uintptr_t site : addr::call_UpdateStateFollow) n += patch::RedirectCall(site, reinterpret_cast<void*>(&Follow_Hook));
    LOG("mousecam: follow camera hooked (%d/7 sites)", n);
    // the follow camera's view matrix (look-up past the lowest point)
    int la = 0;
    for (uintptr_t site : {static_cast<uintptr_t>(0x449B9A), static_cast<uintptr_t>(0x449BC4)})
        if (patch::MatchesHex(site, "E8")) la += patch::RedirectCall(site, reinterpret_cast<void*>(&LookAt_Hook));
    LOG("mousecam: look-up view %s (%d/2 sites)", la == 2 ? "hooked" : "NOT hooked", la);
    int ob = 0;
    for (uintptr_t site : {0x447A19u, 0x448789u, 0x448EEDu, 0x44A18Au, 0x44EBBBu, 0x44F6E8u, 0x4505D0u, 0x451CA8u, 0x451CEFu, 0x453341u})
        if (patch::MatchesHex(site, "E8")) ob += patch::RedirectCall(site, reinterpret_cast<void*>(&Orbit_Hook));
    LOG("mousecam: orbit-from-position %d/10 sites (zoom kept out of the game's distance)", ob);
}

}  // namespace mousecam
