// Natural motion: Harry turns his head toward where the camera looks ([Gameplay] HeadLook).
//
// Hook: anim::PostCompute (jiggle.cpp), after EAnimController::ComputeMatrices filled a skeleton's
// world matrices (row-major, rows 0-2 = the node's axes, row 3 = its position; points transform as
// p * M; skinning matrices, see Joint()). On Harry's rig (Bip01 Neck1 > Bip01 Head, with a BackPackBone) the head and
// neck are turned on top of the animation:
//   yaw   about the world's up axis (Z), 40% at the neck (Neck1 and everything under it, around the
//         neck) and 60% at the head (around the head), so the turn runs down the neck;
//   pitch about the body's side axis, at the head only.
// The target is the main camera's forward (ssao.cpp's view capture): the horizontal angle between
// it and Harry's facing (from the clavicles: up x (right clavicle - left clavicle)), limited to
// +-70 degrees (+-45 while running), and faded out when the camera looks back at Harry's face
// (past 110 degrees) rather than snapping the head round. Angles ease toward the target (0.18 s)
// and fade to nothing in states where the head belongs to the animation (cutscenes, climbing,
// swimming, attacks, first-person look).
//
// A controller is computed more than once per frame: with a world-space root (level coordinates)
// and with a model-space root near the origin (jiggle.cpp). The angles are found on the world-space
// call; the model-space call gets the same rotations, their axes taken into the root's frame.
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <map>

#include "../core/config.h"
#include "../core/log.h"
#include "../game/anim.h"
#include "ssao.h"

namespace headlook {
namespace {

struct Rig {
    const void* skeleton = nullptr;
    int neck = -1, head = -1, lcl = -1, rcl = -1, pelvis = -1, hold = -1, rhand = -1;
    int limb[4] = {-1, -1, -1, -1};  // hands and feet (water ripples, water.cpp)
    int body[16];                     // where drops fall from a wet Harry (wet.cpp), -1 = none
    int bodyN = 0;
    bool harry = false;
    double lastT = 0;
    float yaw = 0, pitch = 0;           // eased angles (radians)
    float worldSide[3] = {1, 0, 0};     // pitch axis (world), from the last world-space call
    float rootRot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool valid = false;
};
std::map<anim::Controller*, Rig> g_rigs;
// which way a positive angle turns about the skeleton's own axes (set from a look at the game)
constexpr float kYawSign = 1.0f, kPitchSign = 1.0f;

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void Cross(const float* a, const float* b, float* o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
bool Norm(float* v) {
    const float l = std::sqrt(Dot(v, v));
    if (l < 1e-6f) return false;
    v[0] /= l, v[1] /= l, v[2] /= l;
    return true;
}
// v rotated about the unit axis u by angle a (Rodrigues)
void Rot(float* v, const float* u, float c, float s) {
    float x[3];
    Cross(u, v, x);
    const float d = Dot(u, v) * (1 - c);
    for (int i = 0; i < 3; ++i) v[i] = v[i] * c + x[i] * s + u[i] * d;
}
// every node of the subtree rotated about `axis` through `pivot`
void Turn(anim::Controller* c, int top, const float* axis, float angle, const float* pivot) {
    if (std::fabs(angle) < 1e-5f) return;
    const float co = std::cos(angle), si = std::sin(angle);
    const anim::Skeleton* sk = c->skeleton;
    int in[512];
    const int n = sk->count < 512 ? sk->count : 512;
    for (int i = 0; i < n; ++i) in[i] = i == top ? 1 : (i > top && sk->nodes[i].parent >= 0 && sk->nodes[i].parent < i && in[sk->nodes[i].parent]) ? 1 : 0;
    for (int i = top; i < n; ++i) {
        if (!in[i]) continue;
        float* m = c->world[i].m;
        for (int r = 0; r < 3; ++r) Rot(&m[r * 4], axis, co, si);
        float t[3] = {m[12] - pivot[0], m[13] - pivot[1], m[14] - pivot[2]};
        Rot(t, axis, co, si);
        m[12] = t[0] + pivot[0], m[13] = t[1] + pivot[1], m[14] = t[2] + pivot[2];
    }
}

// The matrices ComputeMatrices leaves are skinning matrices (bind pose -> now): their translation
// is not where the joint is. The joint is its bind position (skeleton node +0x10, model space)
// carried by its own matrix.
void Joint(const anim::Controller* c, int i, float* out) {
    const float* b = reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(&c->skeleton->nodes[i]) + 0x10);
    const float* m = c->world[i].m;
    for (int k = 0; k < 3; ++k) out[k] = b[0] * m[k] + b[1] * m[4 + k] + b[2] * m[8 + k] + m[12 + k];
}

// how much the head may follow in Harry's current state (0 = leave it to the animation)
float StateWeight(float* maxYaw) {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return 0;
    const int st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
    *maxYaw = 70.0f;
    switch (st) {
        case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7:  // idles
        case 22: case 36: case 46: case 15: case 16: case 101: case 100: case 98:  // crouch, idle turn, hold, sling, shield, vine idle
            return 1.0f;
        case 8:  // walk / run
            *maxYaw = 45.0f;
            return 0.8f;
        case 9: case 10: case 11: case 27:  // jumping, landing, falling, double jump
            *maxYaw = 35.0f;
            return 0.5f;
        default:
            return 0;
    }
}

void Setup(anim::Controller* c, Rig& r) {
    r = Rig();
    r.skeleton = c->skeleton;
    r.neck = anim::FindNode(c, "Bip01 Neck1");
    r.head = anim::FindNode(c, "Bip01 Head");
    r.lcl = anim::FindNode(c, "Bip01 L Clavicle");
    r.rcl = anim::FindNode(c, "Bip01 R Clavicle");
    r.pelvis = anim::FindNode(c, "Bip01 Pelvis");
    r.hold = anim::FindNode(c, "R_HandHold");
    r.rhand = anim::FindNode(c, "Bip01 R Hand");
    r.limb[0] = anim::FindNode(c, "Bip01 L Hand");
    r.limb[1] = r.rhand;
    r.limb[2] = anim::FindNode(c, "Bip01 L Foot");
    r.limb[3] = anim::FindNode(c, "Bip01 R Foot");
    static const char* const kBody[] = {"Bip01 Head", "Bip01 L UpperArm", "Bip01 R UpperArm", "Bip01 L Forearm", "Bip01 R Forearm",
                                        "Bip01 L Hand", "Bip01 R Hand", "Bip01 Spine1", "Bip01 Pelvis", "BackPackBone", "Bip01 L Thigh",
                                        "Bip01 R Thigh", "Bip01 L Calf", "Bip01 R Calf", "Bip01 L Foot", "Bip01 R Foot"};
    r.bodyN = 0;
    for (const char* n : kBody) {
        const int i = anim::FindNode(c, n);
        if (i >= 0) r.body[r.bodyN++] = i;
    }
    r.harry = r.neck >= 0 && r.head > r.neck && r.lcl >= 0 && r.rcl >= 0 && r.pelvis >= 0 && anim::FindNode(c, "BackPackBone") >= 0;
}

}  // namespace

namespace {
// ---- head in the mud (dsmix.cpp: the underwater muffle in quicksand only once the head is under).
// When Harry starts sinking (state 92) the surface is where his feet (node 0, Bip01) are; the head
// is under once its joint drops below that.
volatile bool g_headUnder = false;
float g_sinkSurface = 0, g_sinkXY[2] = {};
bool g_sinking = false;
void TrackMud(anim::Controller* c, const Rig& r, const float* root) {
    const float rt = std::sqrt(root[12] * root[12] + root[13] * root[13] + root[14] * root[14]);
    if (rt < 5.0f) return;  // world-space computes only
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return;
    const int st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
    if (st != 92) {
        g_sinking = false;
        g_headUnder = false;
        return;
    }
    float head[3], feet[3];
    Joint(c, r.head, head);
    if (!g_sinking) {
        g_sinking = true;
        Joint(c, 0, feet);
        g_sinkSurface = feet[2];
        g_sinkXY[0] = feet[0], g_sinkXY[1] = feet[1];
    }
    g_headUnder = head[2] < g_sinkSurface;
}

}  // namespace

bool HeadUnderMud() { return g_headUnder; }
// the camera below the quicksand Harry is sinking in (postfx.cpp: the mud look), within 15 units of him
bool CameraInMud(const float* cam) {
    if (!g_sinking) return false;
    const float dx = cam[0] - g_sinkXY[0], dy = cam[1] - g_sinkXY[1];
    return dx * dx + dy * dy < 15.0f * 15.0f && cam[2] < g_sinkSurface - 0.05f && cam[2] > g_sinkSurface - 30.0f;
}

// ---- Harry's hands and feet, world space (water.cpp: a kick or a wave of the hand in the water makes
// ripples). Written by the world-space compute, read by the water's update (both the game thread).
namespace {
float g_limbs[4][3] = {};
double g_limbT = 0;
void TrackLimbs(anim::Controller* c, const Rig& r, const float* root) {
    const float rt = std::sqrt(root[12] * root[12] + root[13] * root[13] + root[14] * root[14]);
    if (rt < 5.0f) return;  // world-space computes only
    for (int i = 0; i < 4; ++i)
        if (r.limb[i] >= 0) Joint(c, r.limb[i], g_limbs[i]);
    g_limbT = Now();
}
}  // namespace
// ---- the body points drops fall from (wet.cpp, render thread): written here on the game thread
namespace {
CRITICAL_SECTION g_bodyCs;
volatile LONG g_bodyCsInit = 0;
float g_body[16][3] = {};
int g_bodyN = 0;
DWORD g_bodyTick = 0;
void TrackBody(anim::Controller* c, const Rig& r, const float* root) {
    const float rt = std::sqrt(root[12] * root[12] + root[13] * root[13] + root[14] * root[14]);
    if (rt < 5.0f || r.bodyN == 0) return;  // world-space computes only
    static int logged = 0;
    if (logged++ == 0) LOG("headlook: %d body points tracked (drops off a wet Harry)", r.bodyN);
    float p[16][3];
    for (int i = 0; i < r.bodyN; ++i) Joint(c, r.body[i], p[i]);
    if (InterlockedCompareExchange(&g_bodyCsInit, 1, 0) == 0) InitializeCriticalSection(&g_bodyCs), g_bodyCsInit = 2;
    if (g_bodyCsInit != 2) return;
    EnterCriticalSection(&g_bodyCs);
    std::memcpy(g_body, p, sizeof(float) * 3 * static_cast<size_t>(r.bodyN));
    g_bodyN = r.bodyN;
    g_bodyTick = GetTickCount();
    LeaveCriticalSection(&g_bodyCs);
}
}  // namespace
// Harry's body points (head, arms, hands, back, legs, feet: world space); their count, 0 if stale (any thread)
int Body(float (*out)[3]) {
    if (g_bodyCsInit != 2) return 0;
    EnterCriticalSection(&g_bodyCs);
    const int n = GetTickCount() - g_bodyTick < 1000 ? g_bodyN : 0;
    std::memcpy(out, g_body, sizeof(float) * 3 * static_cast<size_t>(n));
    LeaveCriticalSection(&g_bodyCs);
    return n;
}
// the four limbs (left hand, right hand, left foot, right foot) and when they were taken
double Limbs(float (*out)[3]) {
    std::memcpy(out, g_limbs, sizeof(g_limbs));
    return g_limbT;
}

// ---- the held item's grip (torch light, ssao.cpp): R_HandHold and the hand, world space, game thread
namespace {
CRITICAL_SECTION g_handCs;
bool g_handCsInit = false;
float g_grip[3], g_gripDir[3];
DWORD g_gripTick = 0;
void TrackHand(anim::Controller* c, const Rig& r, const float* root) {
    const float rt = std::sqrt(root[12] * root[12] + root[13] * root[13] + root[14] * root[14]);
    if (rt < 5.0f || r.hold < 0 || r.rhand < 0) return;  // world-space computes only
    float g[3], hnd[3];
    Joint(c, r.hold, g);
    Joint(c, r.rhand, hnd);
    if (!g_handCsInit) InitializeCriticalSection(&g_handCs), g_handCsInit = true;
    EnterCriticalSection(&g_handCs);
    for (int k = 0; k < 3; ++k) g_grip[k] = g[k], g_gripDir[k] = g[k] - hnd[k];
    g_gripTick = GetTickCount();
    LeaveCriticalSection(&g_handCs);
}
}  // namespace

// where Harry's right hand grips its item (world) and the hand -> grip direction; false if stale
bool Grip(float* pos, float* dir) {
    if (!g_handCsInit) return false;
    EnterCriticalSection(&g_handCs);
    const bool ok = GetTickCount() - g_gripTick < 300;
    for (int k = 0; k < 3; ++k) pos[k] = g_grip[k], dir[k] = g_gripDir[k];
    LeaveCriticalSection(&g_handCs);
    return ok;
}

void Apply(anim::Controller* c, const float* root) {
    if (!c || !c->skeleton || !root || !c->world) return;
    Rig& r = g_rigs[c];
    if (r.skeleton != c->skeleton) Setup(c, r);
    if (!r.harry) return;
    TrackMud(c, r, root);
    TrackHand(c, r, root);
    TrackLimbs(c, r, root);
    TrackBody(c, r, root);
    if (!g_cfg.headLook) return;
    // the angles: once per frame, in the level's own terms (Z up): Harry's facing (+0x850)
    // against the camera's forward
    const double now = Now();
    if (r.lastT <= 0 || now - r.lastT > 0.004) {
        float dt = r.lastT > 0 ? static_cast<float>(now - r.lastT) : 0.0f;
        if (dt > 0.1f) dt = 0.1f;
        r.lastT = now;
        float targetYaw = 0, targetPitch = 0, maxYaw = 70.0f;
        const float w = StateWeight(&maxYaw) * (g_cfg.headLookStrength < 0 ? 0 : g_cfg.headLookStrength > 1 ? 1 : g_cfg.headLookStrength);
        const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
        float camPos[3] = {}, camFwd[3] = {};
        const bool camOk = ssao::MainCamera(camPos, camFwd);
        if (w > 0 && h > 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(h + 0x850), 8) && camOk) {
            float face[3] = {*reinterpret_cast<const float*>(h + 0x850), *reinterpret_cast<const float*>(h + 0x854), 0};
            float flat[3] = {camFwd[0], camFwd[1], 0};
            if (Norm(face) && Norm(flat)) {
                const float ang = std::atan2(face[0] * flat[1] - face[1] * flat[0], Dot(face, flat));  // + = counter-clockwise seen from above
                const float deg = std::fabs(ang) * 57.29578f;
                // camera looking back at the face: let go instead of swinging round
                const float back = deg <= 110 ? 1.0f : deg >= 150 ? 0.0f : (150 - deg) / 40.0f;
                const float lim = maxYaw / 57.29578f;
                targetYaw = (ang > lim ? lim : ang < -lim ? -lim : ang) * back * w;
                // looking down (forward.z < 0) bows the head: half the camera's pitch, at most 25 degrees;
                // looking up (the camera raised past its lowest point, mousecam) lifts it further: 0.7 of
                // the camera's pitch, up to 38 degrees, so Harry looks up with the view
                const float ca = std::asin(camFwd[2] < -1 ? -1 : camFwd[2] > 1 ? 1 : camFwd[2]);
                const float cp = ca * (ca > 0 ? 0.7f : 0.5f);
                const float plimUp = 38.0f / 57.29578f, plimDown = 25.0f / 57.29578f;
                targetPitch = (cp > plimUp ? plimUp : cp < -plimDown ? -plimDown : cp) * back * w;
            }
        }
        const float k = dt > 0 ? 1.0f - std::exp(-dt / 0.18f) : 0.0f;
        r.yaw += (targetYaw - r.yaw) * k;
        r.pitch += (targetPitch - r.pitch) * k;
        r.valid = true;
        static double nextLog = 0;
        if (g_cfg.debugInputLog && now > nextLog) {
            nextLog = now + 1.0;
            LOG("headlook: yaw %.1f (target %.1f) pitch %.1f (target %.1f) weight %.2f camera %d (fwd %.2f %.2f %.2f)", r.yaw * 57.3f, targetYaw * 57.3f, r.pitch * 57.3f,
                targetPitch * 57.3f, w, camOk ? 1 : 0, camFwd[0], camFwd[1], camFwd[2]);
        }
    }
    if (!r.valid || (std::fabs(r.yaw) < 1e-4f && std::fabs(r.pitch) < 1e-4f)) return;
    // the axes from the skeleton itself, in whatever frame this compute uses (world or model space):
    // up = pelvis -> neck, side = left -> right clavicle (square to up)
    float pv[3], nk[3], hd[3], lc[3], rc[3];
    Joint(c, r.pelvis, pv), Joint(c, r.neck, nk), Joint(c, r.head, hd), Joint(c, r.lcl, lc), Joint(c, r.rcl, rc);
    float up[3] = {nk[0] - pv[0], nk[1] - pv[1], nk[2] - pv[2]};
    float side[3] = {rc[0] - lc[0], rc[1] - lc[1], rc[2] - lc[2]};
    if (!Norm(up)) return;
    const float d = Dot(side, up);
    for (int i = 0; i < 3; ++i) side[i] -= up[i] * d;
    if (!Norm(side)) return;
    const float yaw = kYawSign * r.yaw, pitch = kPitchSign * r.pitch;
    Rot(side, up, std::cos(yaw), std::sin(yaw));  // the side axis turns with the head
    Turn(c, r.neck, up, yaw * 0.4f, nk);
    Joint(c, r.head, hd);  // where the neck's turn took it
    Turn(c, r.head, up, yaw * 0.6f, hd);
    float eye0[3] = {}, eye1[3] = {};
    const int eye = g_cfg.debugInputLog ? anim::FindNode(c, "L_EyeBall") : -1;
    if (eye >= 0) Joint(c, eye, eye0);
    Turn(c, r.head, side, pitch, hd);
    if (eye >= 0) {
        Joint(c, eye, eye1);
        static double nextEye = 0;
        if (now > nextEye) nextEye = now + 1.0, LOG("headlook:   pitch %.1f moved the eye by %.3f in height (should be negative when looking down)", r.pitch * 57.3f, eye1[2] - eye0[2]);
    }
    static double nextLog = 0;
    if (g_cfg.debugInputLog && now > nextLog) {
        nextLog = now + 1.0;
        LOG("headlook:   pelvis %.2f %.2f %.2f neck %.2f %.2f %.2f head %.2f %.2f %.2f up %.2f %.2f %.2f side %.2f %.2f %.2f", pv[0], pv[1], pv[2], nk[0],
            nk[1], nk[2], hd[0], hd[1], hd[2], up[0], up[1], up[2], side[0], side[1], side[2]);
    }
}

void Forget(anim::Controller* c) { g_rigs.erase(c); }

}  // namespace headlook
