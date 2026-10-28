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

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "../input/input.h"
#include "../input/xpad.h"

namespace tuning { extern float g_camDistance; }
namespace dev { bool Noclip(); }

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

// [Controls] CameraLookUp. The orbit cannot go lower than just above Harry's feet (below, the camera
// is in the ground), so from there the camera could not look up at all. Past that lowest point the
// rest of the upward tilt turns the view instead: the look-at point the follow camera builds its
// matrix from (0x448E50: LookAt(eye +0xCC, target +0x758, up), 0x6EE560 at 0x449B9A / 0x449BC4) is
// swung up around the eye. The camera keeps its place and distance; the field of view is untouched.
// (0.32 - 0.35 widened the FOV there instead, which is not what looking up should do.)
volatile float g_lookUp = 0;           // radians the view is tilted up past the orbit's lowest point
constexpr float kMaxElevation = 1.40f;  // the view's own elevation stops at 80 degrees (the LookAt degenerates at 90)
constexpr float kMaxLookUp = 1.55f;

uintptr_t Harry() { return *reinterpret_cast<volatile uintptr_t*>(0x917034); }
bool IsHarrys(const void* cam) { const uintptr_t h = Harry(); return h && *reinterpret_cast<const uintptr_t*>(static_cast<const char*>(cam) + 0x64C) == h; }

using LookAt_t = void*(__thiscall*)(void*, const float*, const float*, const float*);
const auto LookAt_Orig = reinterpret_cast<LookAt_t>(0x6EE560);
void* __fastcall LookAt_Hook(void* m, void* /*edx*/, const float* eye, const float* target, const float* up) {
    float t[3] = {target[0], target[1], target[2]};
    const float lu = g_lookUp;
    if (lu > 1e-3f && IsHarrys(static_cast<char*>(m) - 0xE0)) {
        const float d[3] = {t[0] - eye[0], t[1] - eye[1], t[2] - eye[2]};
        const float h = std::sqrt(d[0] * d[0] + d[1] * d[1]), len = std::sqrt(h * h + d[2] * d[2]);
        if (h > 1e-3f && len > 1e-3f) {
            float el = std::atan2(d[2], h) + lu;
            if (el > kMaxElevation) el = kMaxElevation;
            const float c = std::cos(el) * len / h, sn = std::sin(el) * len;
            t[0] = eye[0] + d[0] * c, t[1] = eye[1] + d[1] * c, t[2] = eye[2] + sn;
        }
    }
    return LookAt_Orig(m, eye, t, up);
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
            g_lookUp = std::fmin(g_lookUp + (std::fmin(pitch, lo) - np), kMaxLookUp);  // the part below the lowest point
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
    // camera distance multiplier on the desired distance (+0x144). The game sets that field from
    // the level / camera volumes; remember the last value it wrote and scale that. Remembered per
    // camera: up to 0.30 one value was kept for whichever camera ran last, so going back to a camera
    // took the already scaled distance as the game's and scaled it again (the follow camera and the
    // jump's camera take turns: the view crept in, or out, with every jump).
    struct Dist {
        void* cam;
        float base, set;
    };
    static Dist dists[8] = {};
    static int nextDist = 0;
    Dist* dd = nullptr;
    for (Dist& e : dists)
        if (e.cam == self) dd = &e;
    float& want = F(self, 0x144);
    if (!dd) {
        dd = &dists[nextDist++ % 8];
        dd->cam = self, dd->base = want, dd->set = -1;
    }
    if (want != dd->set) dd->base = want;  // the game wrote a new one
    // looking up from below Harry's level (pitch < 0 = the camera under its target): the camera comes
    // closer as it tilts, keeping the height it had at a slight upward look, so it pivots near the
    // ground like GTA's instead of sinking through it
    const float pitchK = 1.0f;
    dd->set = dd->base * tuning::g_camDistance * pitchK;
    want = dd->set;
    float& distBase = dd->base;
    float& distSet = dd->set;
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
    // the pitch for the status panel
    if (IsHarrys(self)) g_pitchNow = F(self, 0x150), g_pitchAt = Now();
    if (want != distSet) {  // changed inside the update: new base
        distBase = want;
        distSet = want = distBase * tuning::g_camDistance * pitchK;
    }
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
}

}  // namespace mousecam
