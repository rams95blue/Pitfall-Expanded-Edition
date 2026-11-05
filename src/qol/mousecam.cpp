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
namespace sling { bool Blocked(const float* a, const float* b, float radius); }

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
// LookAt(eye +0xCC, look point +0x758, up) (0x6EE560, called at 0x449B9A / 0x449BC4). Its orbit
// cannot go below just above Harry's feet (lower, it is in the ground), so it could not look up.
// Past that point the rest of the upward input becomes a low camera: it swings down behind a pivot
// at Harry's chest and looks up through it. The boom shortens as it dips so the camera stays a
// little above the ground (distance <= (pivot height - clearance) / sin(angle)), which brings it
// closer to Harry the steeper it looks (GTA / Mario style): the sky fills the picture with Harry
// at its bottom, seen from below. The world's sphere cast pulls it in front of walls and slopes
// behind him. The first 10 degrees blend from the game's own camera. Harry's head follows the view
// (headlook). The field of view never changes.
volatile float g_lookUp = 0;      // radians the view is raised past the orbit's lowest point
volatile float g_lookRoom = 1.25f; // the most it can be raised (72 degrees)
double g_lookUpAt = 0;             // the last upward input that raised or kept it
constexpr float kPivot = 3.4f;     // the pivot above Harry's feet (his chest; he is ~4.6 tall)
constexpr float kClearance = 0.6f; // the camera's least height above his feet
constexpr float kMaxDip = 0.55f;   // the boom dips at most this far under the pivot (31 degrees)
constexpr float kMinDist = 4.5f;   // ... and stays at least this far from it

uintptr_t Harry() { return *reinterpret_cast<volatile uintptr_t*>(0x917034); }
bool IsHarrys(const void* cam) { const uintptr_t h = Harry(); return h && *reinterpret_cast<const uintptr_t*>(static_cast<const char*>(cam) + 0x64C) == h; }

using LookAt_t = void*(__thiscall*)(void*, const float*, const float*, const float*);
const auto LookAt_Orig = reinterpret_cast<LookAt_t>(0x6EE560);
// [Debug] CameraProbe=1 (F1 > Gameplay > Testing): what the follow camera did, logged 4 times a
// second, and at once whenever the camera comes within 3 units of Harry's chest
struct CamDbg {
    const char* path = "";
    float eye[3] = {}, a = 0, b = 0, dist = 0, game = 0, blockedAt = 1;
};
CamDbg g_cd;
int g_camProbe = 0;  // [Debug] CameraProbe
void* LookAtInner(void* m, const float* e, const float* target, const float* up) {
    char* cam = static_cast<char*>(m) - 0xE0;
    // the look-up ends when the follow camera stops running (another camera, a cutscene: it was
    // left on and kept the camera low and close, the zoom keys dead) or a zoom key is pressed
    if (g_lookUp > 0 && (input::Now() - g_lastFollow > 0.25 || input::ZoomChangedAt() > g_lookUpAt)) {
        g_cd.path = input::ZoomChangedAt() > g_lookUpAt ? "look-up ended (zoom key)" : "look-up ended (follow camera stopped)";
        g_lookUp = 0;
    }
    std::memcpy(g_cd.eye, e, sizeof(g_cd.eye));
    g_cd.blockedAt = 1;
    const float lu = g_lookUp;
    if (!g_cfg.cameraLookUp || lu <= 1e-3f || !IsHarrys(cam)) {
        if (!g_cd.path[0]) g_cd.path = "game camera";
        return LookAt_Orig(m, e, target, up);  // the game's own pointers
    }
    const float* hp = reinterpret_cast<const float*>(Harry() + 0x870);
    // facing: the game's camera's horizontal direction to its look point
    float f[2] = {target[0] - e[0], target[1] - e[1]};
    const float fl = std::sqrt(f[0] * f[0] + f[1] * f[1]);
    if (fl < 1e-3f) {
        g_cd.path = "game camera (no facing)";
        return LookAt_Orig(m, e, target, up);
    }
    f[0] /= fl, f[1] /= fl;
    const float pv[3] = {hp[0], hp[1], hp[2] + kPivot};
    const float a = lu > g_lookRoom ? g_lookRoom : lu;
    // the boom dips under the pivot by b (at most kMaxDip), shortened so the camera stays above the
    // ground, but never nearer than kMinDist: Harry stays a figure, not a close-up
    const float b = a < kMaxDip ? a : kMaxDip;
    const float cb = std::cos(b), sb = std::sin(b);
    const float g[3] = {e[0] - pv[0], e[1] - pv[1], e[2] - pv[2]};
    const float game = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
    float dist = game;
    if (sb > 1e-3f) dist = std::fmin(dist, (kPivot - kClearance) / sb);
    dist = std::fmax(dist, std::fmin(kMinDist, game));
    float eye[3] = {pv[0] - f[0] * cb * dist, pv[1] - f[1] * cb * dist, pv[2] - sb * dist};
    if (eye[2] < hp[2] + 0.3f) eye[2] = hp[2] + 0.3f;  // (a long boom at the steepest dip)
    // the view: up by b, plus as much more as keeps the pivot (his chest) above the picture's bottom
    float half = postfx::HalfFovY();
    if (!(half > 0.1f && half < 1.4f)) half = 0.6f;
    const float below = std::fmin(half - 0.15f, 0.12f + (a - b));  // the pivot's angle below the centre
    const float el = b + (below > 0 ? below : 0);
    const float v[3] = {f[0] * std::cos(el), f[1] * std::cos(el), std::sin(el)};
    // walls and slopes behind him: in front of whatever the boom passes through
    // (tested a little above the boom, with a thin sphere: the camera rides low over the ground,
    // and the ground under it counted as a wall and pulled it into Harry)
    const float lift = 0.45f, rad = 0.2f;
    const float pvu[3] = {pv[0], pv[1], pv[2] + lift};
    auto blocked = [&](float k) {
        const float q[3] = {pv[0] + (eye[0] - pv[0]) * k, pv[1] + (eye[1] - pv[1]) * k, pv[2] + (eye[2] - pv[2]) * k + lift};
        return sling::Blocked(pvu, q, rad);
    };
    if (blocked(1.0f)) {
        float lo = 0.0f, hi = 1.0f;
        for (int i = 0; i < 5; ++i) {
            const float mid = (lo + hi) * 0.5f;
            (blocked(mid) ? hi : lo) = mid;
        }
        // no room behind him (a tight passage, inside the plane): the game's own camera, never one
        // inside Harry (pulling it to a quarter of the boom put it in his chest)
        const float len = std::sqrt((eye[0] - pv[0]) * (eye[0] - pv[0]) + (eye[1] - pv[1]) * (eye[1] - pv[1]) + (eye[2] - pv[2]) * (eye[2] - pv[2]));
        g_cd.blockedAt = lo;
        if (lo * len < 2.2f) {
            g_cd.path = "look-up blocked: game camera";
            return LookAt_Orig(m, e, target, up);
        }
        for (int i = 0; i < 3; ++i) eye[i] = pv[i] + (eye[i] - pv[i]) * lo;
    }
    float t[3] = {eye[0] + v[0] * 10.0f, eye[1] + v[1] * 10.0f, eye[2] + v[2] * 10.0f};
    // the first 10 degrees blend from the game's own camera
    const float w = a >= 0.17f ? 1.0f : (a / 0.17f) * (a / 0.17f) * (3 - 2 * a / 0.17f);
    if (w < 1.0f) {
        const float tl = std::sqrt((target[0] - e[0]) * (target[0] - e[0]) + (target[1] - e[1]) * (target[1] - e[1]) + (target[2] - e[2]) * (target[2] - e[2]));
        const float gt[3] = {e[0] + (target[0] - e[0]) * 10.0f / std::fmax(tl, 1e-3f), e[1] + (target[1] - e[1]) * 10.0f / std::fmax(tl, 1e-3f),
                             e[2] + (target[2] - e[2]) * 10.0f / std::fmax(tl, 1e-3f)};
        for (int i = 0; i < 3; ++i) eye[i] = e[i] + (eye[i] - e[i]) * w, t[i] = gt[i] + (t[i] - gt[i]) * w;
    }
    g_cd.path = "look-up camera";
    g_cd.a = a, g_cd.b = b, g_cd.dist = dist, g_cd.game = game;
    std::memcpy(g_cd.eye, eye, sizeof(g_cd.eye));
    return LookAt_Orig(m, eye, t, up);
}
float Zoom();
struct Dist;
Dist* FindDist(void* cam);
float DistBase(const Dist* d);
void* __fastcall LookAt_Hook(void* m, void* /*edx*/, const float* e, const float* target, const float* up) {
    static int probe = -1;
    static DWORD probeAt = 0;
    if (GetTickCount() - probeAt > 2000) probeAt = GetTickCount(), g_camProbe = probe = GetPrivateProfileIntA("Debug", "CameraProbe", 0, ConfigPath());
    if (probe <= 0) return LookAtInner(m, e, target, up);
    g_cd = CamDbg();
    void* r = LookAtInner(m, e, target, up);
    char* cam = static_cast<char*>(m) - 0xE0;
    if (!IsHarrys(cam)) return r;
    const float* hp = reinterpret_cast<const float*>(Harry() + 0x870);
    const float dx = g_cd.eye[0] - hp[0], dy = g_cd.eye[1] - hp[1], dz = g_cd.eye[2] - (hp[2] + 3.4f);
    const float chestDist = std::sqrt(dx * dx + dy * dy + dz * dz);
    static DWORD last = 0;
    const bool close = chestDist < 3.0f;
    if (!close && GetTickCount() - last < 250) return r;
    last = GetTickCount();
    auto F = [&](int off) { return *reinterpret_cast<const float*>(cam + off); };
    const Dist* dd = FindDist(cam);
    LOG("camprobe: %s%s: eye %.1f %.1f %.1f, %.2f from Harry's chest | look-up %.2f (a %.2f b %.2f dist %.2f game %.2f, wall at %.2f of the boom) | "
        "distance want %.2f now %.2f base %.2f zoom %.2fx | pitch want %.3f now %.3f [%.3f..%.3f] yaw %.3f | follow ran %.2f s ago, steered %.2f s ago",
        close ? "CLOSE " : "", g_cd.path, g_cd.eye[0], g_cd.eye[1], g_cd.eye[2], chestDist, g_lookUp, g_cd.a, g_cd.b, g_cd.dist, g_cd.game, g_cd.blockedAt,
        F(0x144), F(0x14C), dd ? DistBase(dd) : -1.0f, Zoom(), F(0x148), F(0x150), F(0x3D0), F(0x3B0), F(0x154), input::Now() - g_lastFollow,
        input::Now() - g_lookUpAt);
    return r;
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
    bool clip;        // the game's camera collision is shortening it (values under kClipDist)
    float lastWant;   // the last value seen while clipped
    double stableAt;  // since when it has not changed
};
constexpr float kClipDist = 3.0f;  // a distance the game writes below this is its wall/floor pull-in, not a setting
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
    d->cam = cam, d->base = want < kClipDist ? 8.0f : want, d->set = -1, d->clip = false, d->lastWant = 0, d->stableAt = 0;
    return d;
}
float Zoom() { return tuning::g_camDistance > 0.2f ? tuning::g_camDistance : 1.0f; }
// [Controls] CameraDistance (0.53): Harry's follow camera keeps one distance everywhere, times the zoom
// keys; the game set its own per area and per camera volume (close in one place, far in the next).
// 0 = the game's. Not in cutscenes (their cameras are their own).
bool FixedBase(void* cam) { return g_cfg.cameraDistance >= kClipDist && IsHarrys(cam); }
Dist* FindDist(void* cam) {
    for (Dist& e : g_dists)
        if (e.cam == cam) return &e;
    return nullptr;
}
float DistBase(const Dist* d) { return d->base; }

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
    // steering Harry's movement: the mouse is his stick, the camera stays; steering his hands (0.54) or
    // paddling the raft, the camera keeps turning with the mouse
    // [Controls] SteerCamera (0.55, off by default): the camera turns with the mouse while the hands are
    // steered; off, it stays where it is (the hands need the mouse to themselves: reaching and grabbing
    // went astray with the view turning under them)
    if (!input::Steering() || (g_cfg.steerTarget == 0 && g_cfg.steerCamera)) input::TakeMouseDelta(&dx, &dy);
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
    // the follow camera did not run for a while (a load, a cutscene, another camera): looking up ends
    if (last > 0 && now - last > 0.5) g_lookUp = 0;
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
            g_lookUpAt = now;
        }
        pitch = Clamp(np, lo, hi);
        // the game eases the pitch back inside its own limits (+0x3B0): widen it too
        if (g_cfg.cameraFreePitch) F(self, 0x3B0) = std::fmax(F(self, 0x3B0), hi);
    }
    const bool holding = g_hold.cam == self && (now < g_hold.until || g_cfg.mouseHold <= 0);  // 0: until moved again
    if (holding) {
        F(self, 0x140) = yaw;    // desired yaw
        F(self, 0x148) = pitch;  // desired pitch
    }
    // looking up lasts while the view is pushed up, and CameraHold seconds after (turning sideways
    // does not keep it: with the mouse always moving it stayed up for good, the camera low and close
    // with the zoom keys doing nothing); then it levels off. A zoom key levels it at once.
    if (g_lookUp > 0 && IsHarrys(self)) {
        const double hold = g_cfg.mouseHold > 0 ? g_cfg.mouseHold : 1.5;
        if (input::ZoomChangedAt() > g_lookUpAt) g_lookUp = 0;
        else if (now - g_lookUpAt > hold) g_lookUp = std::fmax(0.0f, g_lookUp - 1.5f * dt);
    }
    if (!g_cfg.cameraLookUp) g_lookUp = 0;
    Dist* dd = DistFor(self, F(self, 0x144));
    float& want = F(self, 0x144);
    // The game's camera collision pulls the camera in by shortening this distance (0.1 when it
    // is boxed in) and lets it out again by itself. 0.37 took that short value as the camera's
    // distance for good: the camera stayed inside Harry and the zoom keys scaled 0.1. Short
    // values are now the game's to handle: left alone while they change, the setting kept, and
    // when the shortening settles the setting comes back (the collision shortens it again if the
    // wall is still there).
    if (want != dd->set) {  // the game wrote a new one
        if (want < kClipDist && !dd->clip) {
            dd->clip = true;
            dd->lastWant = want;
            dd->stableAt = now;
            if (g_cfg.debugInputLog || g_camProbe) LOG("mousecam: cam %p: the game pulled the camera in to %.3f (setting %.3f kept)", self, want, dd->base);
        } else if (!dd->clip) {
            if (g_cfg.debugInputLog || g_camProbe) LOG("mousecam: cam %p: the game set distance %.3f (base was %.3f)", self, want, dd->base);
            const float u = Unzoomed(self, want);
            if (u >= kClipDist) dd->base = u;
        }
    }
    if (dd->clip) {
        if (std::fabs(want - dd->lastWant) > 1e-4f) dd->lastWant = want, dd->stableAt = now;
        const bool settled = now - dd->stableAt > 0.6, zoomed = input::ZoomChangedAt() > dd->stableAt;
        if (!settled && !zoomed) {
            dd->set = want;  // the game's own value this frame
        } else {
            dd->clip = false;  // settled or a zoom key: the setting again
            if (g_cfg.debugInputLog || g_camProbe) LOG("mousecam: cam %p: pull-in over (%s at %.3f): back to %.3f", self, zoomed ? "zoom key" : "settled", want, dd->base * Zoom());
            dd->set = want = dd->base * Zoom();
        }
    } else {
        if (dd->base < kClipDist) dd->base = 8.0f;  // never a pulled-in value as the setting
        if (FixedBase(self)) dd->base = g_cfg.cameraDistance;
        dd->set = want = dd->base * Zoom();
    }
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
        dd->base = FixedBase(self) ? g_cfg.cameraDistance : Unzoomed(self, want);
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
