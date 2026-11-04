// Walking legs while aiming the sling.
//
// [Controls] SlingWalk lets Harry walk while aiming (sling.cpp moves him), but the aim animation has
// no walk: he slid along with his legs still. His own walk animation is reused for the legs: one
// cycle of it, each leg bone relative to the pelvis, was recorded from the game (Harry walking at
// the walk key's speed, [Debug] RecordWalk=1 writes ptlefix_walk.bin; tools/legs/walkcycle.py turns
// a recording into legs_walk.h). While he walks with the sling up, the legs take that pose, paced by
// the distance he covers (backwards when he backs up), on top of whatever the pelvis does; the upper
// body keeps the aim. Blended in and out over a fifth of a second.
//
// The matrices ComputeMatrices leaves are skinning matrices S = inverse bind * world (row vectors),
// so a leg bone relative to the pelvis, R = S_leg * inverse(S_pelvis), does not depend on where Harry
// stands or faces, in either of the two computes (world and model space); S_leg' = R * S_pelvis puts
// it back under the current pelvis.
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../game/anim.h"
#include "legs_walk.h"

namespace sling { bool Walking(float* speed, float* forward); float WalkSide(); }

namespace legs {
namespace {

using M = float[16];

// general 4x4 inverse (row-major)
bool Inverse(const float* m, float* o) {
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (std::fabs(det) < 1e-12f) return false;
    for (int i = 0; i < 16; ++i) o[i] = inv[i] / det;
    return true;
}
void Mul(const float* a, const float* b, float* o) {  // o = a * b
    float t[16];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) t[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + a[r * 4 + 3] * b[12 + c];
    std::memcpy(o, t, sizeof(t));
}

// a rigid blend of two bone matrices: rotation by normalized quaternion interpolation, scale and
// translation linearly. A plain per-element blend of two rotations shrinks and shears the bone
// between them: while the walk faded in or out (half weight), the legs and hips came out skewed.
void ToQuat(const float* m, const float* sc, float* q) {
    float r[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r[i * 3 + j] = m[i * 4 + j] / sc[i];
    const float tr = r[0] + r[4] + r[8];
    if (tr > 0) {
        const float k = std::sqrt(tr + 1.0f) * 2;
        q[3] = 0.25f * k, q[0] = (r[5] - r[7]) / k, q[1] = (r[6] - r[2]) / k, q[2] = (r[1] - r[3]) / k;
    } else if (r[0] > r[4] && r[0] > r[8]) {
        const float k = std::sqrt(1.0f + r[0] - r[4] - r[8]) * 2;
        q[3] = (r[5] - r[7]) / k, q[0] = 0.25f * k, q[1] = (r[3] + r[1]) / k, q[2] = (r[6] + r[2]) / k;
    } else if (r[4] > r[8]) {
        const float k = std::sqrt(1.0f + r[4] - r[0] - r[8]) * 2;
        q[3] = (r[6] - r[2]) / k, q[0] = (r[3] + r[1]) / k, q[1] = 0.25f * k, q[2] = (r[7] + r[5]) / k;
    } else {
        const float k = std::sqrt(1.0f + r[8] - r[0] - r[4]) * 2;
        q[3] = (r[1] - r[3]) / k, q[0] = (r[6] + r[2]) / k, q[1] = (r[7] + r[5]) / k, q[2] = 0.25f * k;
    }
}
void FromQuat(const float* q, const float* sc, float* m) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
                        2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                        2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) m[i * 4 + j] = r[i * 3 + j] * sc[i];
}
void Blend(const float* a, const float* b, float t, float* o) {
    float sa[3], sb[3], sc[3], qa[4], qb[4], q[4];
    for (int i = 0; i < 3; ++i) {
        sa[i] = std::sqrt(a[i * 4] * a[i * 4] + a[i * 4 + 1] * a[i * 4 + 1] + a[i * 4 + 2] * a[i * 4 + 2]);
        sb[i] = std::sqrt(b[i * 4] * b[i * 4] + b[i * 4 + 1] * b[i * 4 + 1] + b[i * 4 + 2] * b[i * 4 + 2]);
        if (sa[i] < 1e-6f || sb[i] < 1e-6f) {  // degenerate: element-wise
            for (int k = 0; k < 16; ++k) o[k] = a[k] + (b[k] - a[k]) * t;
            return;
        }
        sc[i] = sa[i] + (sb[i] - sa[i]) * t;
    }
    ToQuat(a, sa, qa);
    ToQuat(b, sb, qb);
    const float dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    const float sgn = dot < 0 ? -1.0f : 1.0f;
    float l = 0;
    for (int i = 0; i < 4; ++i) q[i] = qa[i] + (sgn * qb[i] - qa[i]) * t, l += q[i] * q[i];
    l = l > 1e-12f ? 1.0f / std::sqrt(l) : 1.0f;
    for (int i = 0; i < 4; ++i) q[i] *= l;
    float m[16];
    FromQuat(q, sc, m);
    m[3] = a[3] + (b[3] - a[3]) * t, m[7] = a[7] + (b[7] - a[7]) * t, m[11] = a[11] + (b[11] - a[11]) * t;
    for (int k = 12; k < 16; ++k) m[k] = a[k] + (b[k] - a[k]) * t;
    std::memcpy(o, m, sizeof(m));
}
// the turn about the vertical axis between two skinning matrices (degrees): how much b is turned from
// a beyond their bind pose (S = inverse bind * world, so S_b * inverse(S_a) is b relative to a)
float YawBetween(const float* a, const float* b) {
    float ia[16], r[16];
    if (!Inverse(a, ia)) return 0;
    Mul(b, ia, r);
    return std::atan2(r[1], r[0]) * 57.29578f;
}

struct Rig {
    const void* skeleton = nullptr;
    int pelvis = -1;
    int spine[2] = {-1, -1};  // Bip01 Spine, Spine1: they take part of the turn (a twist, not a break)
    int chest = -1;           // Bip01 Spine2: the aim's, measured against the pelvis by the probe
    std::vector<int> nodes;  // the legs' nodes, in legs_walk.h's order (-1 = missing)
    bool ok = false;
};
Rig g_rig;

bool IsHarryRig(anim::Controller* c) { return anim::FindNode(c, "BackPackBone") >= 0 && anim::FindNode(c, "Bip01 L Thigh") >= 0; }

void Build(anim::Controller* c) {
    g_rig = Rig();
    g_rig.skeleton = c->skeleton;
    g_rig.pelvis = anim::FindNode(c, "Bip01 Pelvis");
    g_rig.spine[0] = anim::FindNode(c, "Bip01 Spine");
    g_rig.spine[1] = anim::FindNode(c, "Bip01 Spine1");
    g_rig.chest = anim::FindNode(c, "Bip01 Spine2");
    int found = 0;
    for (int i = 0; i < kWalkNodes; ++i) {
        const int n = anim::FindNode(c, kWalkNodeNames[i]);
        g_rig.nodes.push_back(n);
        found += n >= 0;
    }
    g_rig.ok = g_rig.pelvis >= 0 && found == kWalkNodes;
    LOG("legs: rig %p: %d/%d leg nodes%s", static_cast<const void*>(c->skeleton), found, kWalkNodes, g_rig.ok ? "" : " (walk cycle off)");
}

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

// ---- recording ([Debug] RecordWalk=1): every world compute of Harry while he walks or runs (state 8)
FILE* g_rec = nullptr;
void Record(anim::Controller* c) {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (!h || *reinterpret_cast<const int16_t*>(h + 0x3DC) != 8) return;
    if (!g_rec) {
        char path[MAX_PATH];
        lstrcpynA(path, ConfigPath(), MAX_PATH);
        char* slash = std::strrchr(path, '\\');
        lstrcpyA(slash ? slash + 1 : path, "ptlefix_walk.bin");
        g_rec = std::fopen(path, "wb");
        if (!g_rec) return;
        const int n = kWalkNodes;
        std::fwrite(&n, 4, 1, g_rec);
        LOG("legs: recording the walk to %s", path);
    }
    const float* vel = reinterpret_cast<const float*>(h + 0x330);
    float hdr[2] = {static_cast<float>(Now()), std::sqrt(vel[0] * vel[0] + vel[1] * vel[1])};
    std::fwrite(hdr, 4, 2, g_rec);
    float ip[16];
    if (!Inverse(c->world[g_rig.pelvis].m, ip)) std::memset(ip, 0, sizeof(ip));
    for (int k = 0; k < kWalkNodes; ++k) {
        float r[16];
        Mul(c->world[g_rig.nodes[k]].m, ip, r);
        std::fwrite(r, 4, 16, g_rec);
    }
    std::fflush(g_rec);
}

// ---- playback
double g_phase = 0;        // walk cycles done
float g_weight = 0;        // blend 0..1
double g_last = 0;         // last world compute stepped
bool g_backwards = false;
float g_yaw = 0;           // the lower body's turn towards where he walks (radians, + = to his left)
float g_dir[2] = {1, 0};   // the step's direction (forward, left), smoothed
float g_stanceSeen = 0.8f; // the aim's hips-from-chest turn (radians), as last measured
double g_lastStep = 0;
bool g_wasWalking = false;
// [Debug] SlingProbe=1 (F1 > Gameplay > Testing): the sling walk logged 10 times a second
// (slingprobe in ptlefix.log): speed, the step's angle, forwards or backwards, the legs' turn, the
// blend, the cycle, and the waist: how far the hips, the lower spine and the chest are turned from
// each other before and after the walk is put on (the aim's own pose, then ours)
bool g_probe = false, g_probeDue = false, g_probeWalking = false;
double g_probeAt = 0;
int g_flips = 0;
float g_ang = 0, g_want = 0, g_speed = 0;

void Pose(float phase, int k, float* out) {  // node k's pose relative to the pelvis at `phase` (cycles)
    float f = phase - std::floor(phase);
    const float x = f * kWalkFrames;
    const int a = static_cast<int>(x) % kWalkFrames, b = (a + 1) % kWalkFrames;
    const float t = x - std::floor(x);
    const float* pa = kWalkCycle[a][k];
    const float* pb = kWalkCycle[b][k];
    for (int i = 0; i < 16; ++i) out[i] = pa[i] + (pb[i] - pa[i]) * t;
}

}  // namespace

double LastStep() { return g_last; }  // when the walk was last stepped (Now() seconds), 0 never
double Clock() { return Now(); }
bool ProbeOn() { return g_probe; }

// after every ComputeMatrices (jiggle.cpp's anim::PostCompute), before the springs
void Apply(anim::Controller* c, const float* root) {
    if (!c->skeleton || !c->world || !root) return;
    if (g_rig.skeleton != c->skeleton) {
        if (!IsHarryRig(c)) return;
        Build(c);
    }
    if (!g_rig.ok) return;
    const float rt = std::sqrt(root[12] * root[12] + root[13] * root[13] + root[14] * root[14]);
    const bool worldCall = rt > 5.0f;
    static int recFlag = -1;
    static DWORD recAt = 0;
    if (GetTickCount() - recAt > 2000) recAt = GetTickCount(), recFlag = GetPrivateProfileIntA("Debug", "RecordWalk", 0, ConfigPath());
    if (recFlag > 0 && worldCall) Record(c);
    {
        // the probe's switch, read every 2 s; turning it on says so (and why the legs would not run)
        static DWORD probeRead = 0;
        if (GetTickCount() - probeRead > 2000) {
            probeRead = GetTickCount();
            const bool on = GetPrivateProfileIntA("Debug", "SlingProbe", 0, ConfigPath()) > 0;
            if (on != g_probe)
                LOG("slingprobe: %s (sling walk %s, its legs %s)", on ? "on: walk with the sling up, 10 lines a second" : "off", g_cfg.slingWalk ? "on" : "OFF",
                    g_cfg.slingWalkLegs ? "on" : "OFF ([Controls] SlingWalkLegs=0)");
            g_probe = on;
        }
    }
    if (!g_cfg.slingWalk || !g_cfg.slingWalkLegs || kWalkCycleDistance <= 0.0f) return;

    if (worldCall) {  // step the phase and the blend once per frame
        const double now = Now();
        float dt = g_last > 0 ? static_cast<float>(now - g_last) : 0.0f;
        if (dt > 0.004f || g_last <= 0) {
            g_last = now;
            if (dt > 0.1f) dt = 0.1f;
            float speed = 0, fwd = 1;
            const bool moving = sling::Walking(&speed, &fwd);
            // still walking down to a slow creep (a light stick push hovered at Walking's 0.3 units / s:
            // the walk faded in and out every few frames and the legs stayed half blended), and for a
            // tenth of a second without a step (a wall slide drops a frame's step now and then)
            if (moving) g_lastStep = now;
            const bool walking = moving || (g_wasWalking && (speed > 0.08f || now - g_lastStep < 0.1));
            g_wasWalking = walking;
            g_weight += (walking ? 1.0f : -1.0f) * dt / 0.2f;
            g_weight = g_weight < 0 ? 0 : g_weight > 1 ? 1 : g_weight;
            if (walking) {
                // any direction: the walk (forwards, or backwards when the step points behind him)
                // with the pelvis and legs turned towards the step, up to 50 degrees; the spine
                // keeps the aim, so the body twists at the waist like a strafing walk.
                // The step's direction, smoothed over ~0.1 s (sliding along a wall switches it between
                // the axes from frame to frame, and the legs flipped between forwards and backwards)
                const float k = dt / 0.1f > 1 ? 1 : dt / 0.1f;
                g_dir[0] += (fwd - g_dir[0]) * k, g_dir[1] += (sling::WalkSide() - g_dir[1]) * k;
                const float ang = std::atan2(g_dir[1], g_dir[0]);  // the step's angle from his facing
                // 50 degrees: the most the hips turn from the chest (65 up to 0.42: the probe showed the
                // chest 60-65 degrees off the hips walking sideways, a twist that read as a broken waist;
                // the feet slide a little more on a sideways step instead)
                const float lim = 0.87f;
                // forwards or backwards: whichever keeps the hips nearest the aim's stance (turned
                // about 45 degrees to his left of the chest, an archer's stance) and the legs nearest
                // the step's direction. Sideways to his right he backs off with the hips still turned
                // left; to his left he walks on. (0.38.3 chose by the angle alone with a 90 / 105
                // degree switch: walking sideways after backing up, the hips swung 110 degrees out of
                // the stance to the other side, the broken waist.)
                auto Cost = [&](float raw) {
                    const float w = raw > lim ? lim : raw < -lim ? -lim : raw;
                    return 0.5f * std::fabs(w - g_stanceSeen) + std::fabs(raw - w);
                };
                const float rawF = ang, rawB = ang > 0 ? ang - 3.14159265f : ang + 3.14159265f;
                const float cf = Cost(rawF), cb = Cost(rawB);
                const bool back = g_backwards ? !(cf + 0.26f < cb) : cb + 0.26f < cf;  // 15 degrees either way to switch
                if (back != g_backwards) {
                    // the legs swap from walking one way to the other: the cycle runs the other way
                    // from the same pose, and the turn eases over to the new side
                    ++g_flips;
                    if (g_probe) LOG("slingprobe: now walking %s (step at %.0f degrees, stance %.0f)", back ? "BACKWARDS" : "forwards", ang * 57.29578f,
                                     g_stanceSeen * 57.29578f);
                }
                g_backwards = back;
                float want = back ? rawB : rawF;
                want = want > lim ? lim : want < -lim ? -lim : want;
                g_yaw += (want - g_yaw) * (dt / 0.12f > 1 ? 1 : dt / 0.12f);
                g_ang = ang, g_want = want, g_speed = speed;
                // the legs cover the step's length along their own direction
                g_phase += (g_backwards ? -1.0 : 1.0) * speed * dt / kWalkCycleDistance;
            } else {
                g_yaw += (0 - g_yaw) * (dt / 0.2f > 1 ? 1 : dt / 0.2f);
                g_dir[0] = 1, g_dir[1] = 0;
            }
            if (walking != g_probeWalking) {
                if (g_probe) LOG("slingprobe: walk %s (speed %.2f)", walking ? "starts" : "stops", speed);
                g_probeWalking = walking;
            }
            g_probeDue = g_probe && (walking || g_weight > 0) && now - g_probeAt >= 0.1;
            if (g_probeDue) g_probeAt = now;
        }
    }
    if (g_weight <= 0.001f) return;
    // the turn: about the vertical line through his root (row vectors: v' = (v - c) * Rz + c)
    auto TurnMatrix = [&](float ang, float* q) {
        const float cy = std::cos(ang), sy = std::sin(ang);
        const float cx0 = root[12], cy0 = root[13];
        const float t[16] = {cy, sy, 0, 0, -sy, cy, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        std::memcpy(q, t, sizeof(t));
        q[12] = cx0 - (cx0 * cy - cy0 * sy);
        q[13] = cy0 - (cx0 * sy + cy0 * cy);
    };
    float* pelm = c->world[g_rig.pelvis].m;
    // The aim's stance already has the hips turned from the chest (sideways, about 45 degrees): the
    // turn towards the step came on top of it, 90 degrees between hips and chest walking diagonally
    // (the broken waist the probe showed). The legs' turn is now where the hips end up relative to the
    // chest (which keeps the aim): the stance's own turn is taken off first.
    float stance = 0;
    if (g_rig.chest >= 0) stance = -YawBetween(pelm, c->world[g_rig.chest].m) / 57.29578f;  // hips from the chest
    if (stance > 1.4f || stance < -1.4f) stance = 0;  // not a stance: leave it
    if (worldCall) g_stanceSeen += (stance - g_stanceSeen) * 0.1f;
    const float turnBy = (g_yaw - stance) * g_weight;
    float q[16];
    TurnMatrix(turnBy, q);
    const bool turn = std::fabs(turnBy) > 1e-3f;
    float pel[16];
    std::memcpy(pel, pelm, sizeof(pel));
    const bool probe = g_probeDue && worldCall && g_rig.chest >= 0;
    float before[3] = {0, 0, 0};
    if (probe) {
        before[0] = YawBetween(pelm, c->world[g_rig.spine[0] >= 0 ? g_rig.spine[0] : g_rig.pelvis].m);
        before[1] = YawBetween(pelm, c->world[g_rig.chest].m);
        before[2] = YawBetween(pelm, c->world[g_rig.nodes[0]].m);
    }
    for (int k = 0; k < kWalkNodes; ++k) {
        float r[16], s[16];
        Pose(static_cast<float>(g_phase - std::floor(g_phase)), k, r);
        Mul(r, pel, s);
        if (turn) Mul(s, q, s);
        float* m = c->world[g_rig.nodes[k]].m;
        if (g_weight >= 0.999f) std::memcpy(m, s, sizeof(s));
        else Blend(m, s, g_weight, m);
    }
    if (turn) {
        Mul(pel, q, pelm);
        // the waist: the lower spine turns two thirds and one third of the way, so the body twists
        // from the hips up to the chest (the pelvis alone turned made a break at the waist)
        static const float kShare[2] = {0.66f, 0.33f};
        for (int i = 0; i < 2; ++i) {
            const int n = g_rig.spine[i];
            if (n < 0) continue;
            float qs[16], m[16];
            TurnMatrix(turnBy * kShare[i], qs);
            Mul(c->world[n].m, qs, m);
            std::memcpy(c->world[n].m, m, sizeof(m));
        }
    }
    if (probe) {
        g_probeDue = false;
        const float spineAfter = YawBetween(pelm, c->world[g_rig.spine[0] >= 0 ? g_rig.spine[0] : g_rig.pelvis].m);
        const float chestAfter = YawBetween(pelm, c->world[g_rig.chest].m);
        const float legAfter = YawBetween(pelm, c->world[g_rig.nodes[0]].m);
        const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
        LOG("slingprobe: speed %.2f, step %.0f deg (want %.0f, %s), legs turned %.0f deg, blend %.2f, cycle %.2f; waist (hips to): lower spine "
            "%.0f -> %.0f, chest %.0f -> %.0f, first leg bone %.0f -> %.0f deg; hips turned by %.0f; flips so far %d, state %d",
            g_speed, g_ang * 57.29578f, g_want * 57.29578f, g_backwards ? "backwards" : "forwards", g_yaw * g_weight * 57.29578f, g_weight,
            static_cast<float>(g_phase - std::floor(g_phase)), before[0], spineAfter, before[1], chestAfter, before[2], legAfter, turnBy * 57.29578f, g_flips,
            h ? *reinterpret_cast<const int16_t*>(h + 0x3DC) : -1);
    }
}

}  // namespace legs
