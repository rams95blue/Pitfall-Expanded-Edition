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

namespace sling { bool Walking(float* speed, float* forward); }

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

struct Rig {
    const void* skeleton = nullptr;
    int pelvis = -1;
    std::vector<int> nodes;  // the legs' nodes, in legs_walk.h's order (-1 = missing)
    bool ok = false;
};
Rig g_rig;
anim::Controller* g_harry = nullptr;  // the controller last seen with Harry's skeleton

bool IsHarryRig(anim::Controller* c) { return anim::FindNode(c, "BackPackBone") >= 0 && anim::FindNode(c, "Bip01 L Thigh") >= 0; }

void Build(anim::Controller* c) {
    g_rig = Rig();
    g_rig.skeleton = c->skeleton;
    g_rig.pelvis = anim::FindNode(c, "Bip01 Pelvis");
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
    if (!g_cfg.slingWalk || !g_cfg.slingWalkLegs || kWalkCycleDistance <= 0.0f) return;

    if (worldCall) {  // step the phase and the blend once per frame
        const double now = Now();
        float dt = g_last > 0 ? static_cast<float>(now - g_last) : 0.0f;
        if (dt > 0.004f || g_last <= 0) {
            g_last = now;
            if (dt > 0.1f) dt = 0.1f;
            float speed = 0, fwd = 1;
            const bool walking = sling::Walking(&speed, &fwd);
            g_weight += (walking ? 1.0f : -1.0f) * dt / 0.2f;
            g_weight = g_weight < 0 ? 0 : g_weight > 1 ? 1 : g_weight;
            if (walking) {
                g_backwards = fwd < -0.3f;
                g_phase += (g_backwards ? -1.0 : 1.0) * speed * dt / kWalkCycleDistance;
            }
        }
    }
    if (g_weight <= 0.001f) return;
    const float* pel = c->world[g_rig.pelvis].m;
    for (int k = 0; k < kWalkNodes; ++k) {
        float r[16], s[16];
        Pose(static_cast<float>(g_phase - std::floor(g_phase)), k, r);
        Mul(r, pel, s);
        float* m = c->world[g_rig.nodes[k]].m;
        for (int i = 0; i < 16; ++i) m[i] += (s[i] - m[i]) * g_weight;
    }
}

}  // namespace legs
