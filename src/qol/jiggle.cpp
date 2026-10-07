// Secondary motion ("jiggle bones") on character skeletons.
//
// Hook: anim::PostCompute, called after EAnimController::ComputeMatrices (0x61B860) filled the
// per-node matrices. A controller is computed more than once per frame: once with a world-space
// root (level coordinates) and once with a model-space root (near the origin; Z-up). The skinned
// mesh follows these matrices (verified by lifting Bip01 Head).
//
// Per chosen bone a point mass trails the animated bone position (damped spring, gravity, in world
// space, simulated on the world-space call). Its lag, clamped to a radius, is turned into an offset
// that is added to the bone and all of its descendants: world-space offset on the world call, the
// same offset rotated into the root's frame on the model call. Small offsets on short bones
// (hair tufts, backpack flap, sling) read as sway; the bone's children move with it so the mesh
// stays attached.
//
// [Jiggle] Enabled=1, Strength (0..2, scales the max offset), Stiffness, Damping; bone list built in.
#include <windows.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../game/anim.h"

namespace jiggle {

std::string g_testNode;
float g_testOffset = 1.0f;
int g_testAxis = 13;
std::map<const void*, int> g_cache;  // skeleton -> node index (test mode)

namespace {

struct BoneDef {
    const char* name;
    float maxOffset;  // world units (Harry is ~1.6 units tall)
    float gravity;    // pull down, units/s^2
};
// Harry's secondary bones (docs/harry_skeleton.txt) plus generic names other characters share.
const BoneDef kBones[] = {
    {"BackPFlapBone_1", 0.10f, 2.0f}, {"F_HairBone", 0.05f, 0.5f}, {"L_HairBone", 0.05f, 0.5f},
    {"R_HairBone", 0.05f, 0.5f},      {"SlingBone_2", 0.10f, 2.0f}, {"HatBone", 0.02f, 0.0f},
    {"Bone_Breast", 0.12f, 1.0f},  // Mama Monkey
    // cutscene / NPC models: Nicole's hair strands, Micay's (and Pusca's) ponytail
    {"Bone_Hair_01", 0.05f, 0.8f},    {"Bone_Hair_02", 0.04f, 0.8f}, {"Bone_Hair_03", 0.04f, 0.8f},
    {"Bone_Hair_04", 0.04f, 0.8f},    {"Bip01 Ponytail1", 0.08f, 1.5f}, {"Bip01 Ponytail11", 0.05f, 1.0f},
};

struct Spring {
    int node = -1;
    const BoneDef* def = nullptr;
    float q[3] = {}, v[3] = {};  // simulated point, velocity (world)
    float off[3] = {};           // current world offset
    bool init = false;
};

struct Rig {
    const void* skeleton = nullptr;
    std::vector<Spring> springs;
    std::vector<std::vector<int>> subtree;  // per spring: the bone and its descendants
    double lastT = 0;
    float rootRot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // world root rotation (rows)
};

std::map<anim::Controller*, Rig> g_rigs;
float g_strength = 1.0f, g_stiffness = 120.0f, g_damping = 9.0f;

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

void BuildRig(anim::Controller* c, Rig& r) {
    r.skeleton = c->skeleton;
    r.springs.clear();
    r.subtree.clear();
    const anim::Skeleton* sk = c->skeleton;
    for (const auto& d : kBones) {
        const int n = anim::FindNode(c, d.name);
        if (n < 0) continue;
        Spring s;
        s.node = n;
        s.def = &d;
        r.springs.push_back(s);
        std::vector<int> sub = {n};  // nodes are stored parents-first
        for (int i = n + 1; i < sk->count; ++i)
            for (int p : sub)
                if (sk->nodes[i].parent == p) {
                    sub.push_back(i);
                    break;
                }
        r.subtree.push_back(sub);
    }
}

}  // namespace

void Install() {
    char buf[64];
    GetPrivateProfileStringA("Debug", "AnimTestNode", "", buf, sizeof(buf), ConfigPath());
    g_testNode = buf;
    GetPrivateProfileStringA("Debug", "AnimTestOffset", "1.0", buf, sizeof(buf), ConfigPath());
    g_testOffset = static_cast<float>(atof(buf));
    GetPrivateProfileStringA("Jiggle", "Stiffness", "120", buf, sizeof(buf), ConfigPath());
    g_stiffness = static_cast<float>(atof(buf));
    GetPrivateProfileStringA("Jiggle", "Damping", "9", buf, sizeof(buf), ConfigPath());
    g_damping = static_cast<float>(atof(buf));
    g_strength = g_cfg.jiggleStrength;
    if (!g_testNode.empty()) LOG("jiggle: test mode, node '%s' offset %.2f", g_testNode.c_str(), g_testOffset);
    LOG("jiggle: %s (strength %.2f, stiffness %.0f, damping %.1f)", g_cfg.jiggle ? "on" : "off", g_strength, g_stiffness, g_damping);
}

// Called after every ComputeMatrices. `root` is the matrix node 0 was attached to.
void Apply(anim::Controller* c, const float* root) {
    if (!g_cfg.jiggle || !c->skeleton || !root) return;
    Rig& r = g_rigs[c];
    if (r.skeleton != c->skeleton) BuildRig(c, r);
    if (r.springs.empty()) return;
    static int logged = 0;
    if (logged < 6) {
        ++logged;
        LOG("jiggle: controller %p skeleton %p springs %u root t=(%.2f %.2f %.2f)", static_cast<void*>(c), static_cast<const void*>(c->skeleton),
            static_cast<unsigned>(r.springs.size()), root[12], root[13], root[14]);
    }
    if (g_cfg.debugInputLog) {
        static DWORD nextLog = 0;
        if (GetTickCount() >= nextLog && !r.springs.empty() && r.springs[0].init) {
            nextLog = GetTickCount() + 500;
            const Spring& s0 = r.springs[0];
            LOG("jiggle: %s offset %.3f %.3f %.3f", s0.def->name, s0.off[0], s0.off[1], s0.off[2]);
        }
    }
    const float rt = std::sqrt(root[12] * root[12] + root[13] * root[13] + root[14] * root[14]);
    const bool worldCall = rt > 5.0f;  // level coordinates; the model-space root sits near the origin
    anim::Matrix44* m = c->world;
    const float maxScale = g_cfg.jiggleStrength;
    if (worldCall) {
        for (int i = 0; i < 9; ++i) r.rootRot[i] = root[(i / 3) * 4 + i % 3];
        const double now = Now();
        // several world-space computes can happen in one frame (shadows, reflections): step the
        // springs once per frame and reuse the result for the others
        const bool step = r.lastT <= 0 || now - r.lastT > 0.004;
        float dt = r.lastT > 0 ? static_cast<float>(now - r.lastT) : 0.0f;
        if (step) r.lastT = now;
        if (dt > 0.05f) dt = 0.05f;
        for (size_t k = 0; k < r.springs.size(); ++k) {
            Spring& s = r.springs[k];
            const float* p = &m[s.node].m[12];
            if (!step && s.init) {
                for (int n : r.subtree[k])
                    for (int a = 0; a < 3; ++a) m[n].m[12 + a] += s.off[a];
                continue;
            }
            if (!s.init || dt <= 0) {
                std::memcpy(s.q, p, sizeof(s.q));
                std::memset(s.v, 0, sizeof(s.v));
                s.init = true;
            } else {
                // a few substeps keep the spring stable at low frame rates
                const int steps = 4;
                const float h = dt / steps;
                for (int it = 0; it < steps; ++it) {
                    for (int a = 0; a < 3; ++a) {
                        float acc = g_stiffness * (p[a] - s.q[a]) - g_damping * s.v[a];
                        if (a == 2) acc -= s.def->gravity;  // world Z is up (X/Y are the ground plane)
                        s.v[a] += acc * h;
                        s.q[a] += s.v[a] * h;
                    }
                }
            }
            float d[3] = {s.q[0] - p[0], s.q[1] - p[1], s.q[2] - p[2]};
            const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            const float lim = s.def->maxOffset * maxScale;
            if (len > lim && len > 1e-6f) {  // keep the simulated point within reach
                const float f = lim / len;
                for (int a = 0; a < 3; ++a) {
                    d[a] *= f;
                    s.q[a] = p[a] + d[a];
                }
            }
            std::memcpy(s.off, d, sizeof(d));
            for (int n : r.subtree[k])
                for (int a = 0; a < 3; ++a) m[n].m[12 + a] += d[a];
        }
    } else {
        // model-space call: rotate the world offset into the root frame (rows of the world root
        // rotation are the model axes expressed in world space, so model = R * world)
        for (size_t k = 0; k < r.springs.size(); ++k) {
            const Spring& s = r.springs[k];
            if (!s.init) continue;
            float d[3];
            for (int a = 0; a < 3; ++a) {
                const float* row = &r.rootRot[a * 3];
                const float len2 = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
                d[a] = len2 > 1e-6f ? (row[0] * s.off[0] + row[1] * s.off[1] + row[2] * s.off[2]) / len2 : 0.0f;
            }
            for (int n : r.subtree[k])
                for (int a = 0; a < 3; ++a) m[n].m[12 + a] += d[a];
        }
    }
}

void Forget(anim::Controller* c) { g_rigs.erase(c); }

}  // namespace jiggle

namespace chest { void OnCompute(anim::Controller* c, const float* root); }

namespace anim {
void PostCompute(Controller* c, const float* root) {
    // debug: re-read the test settings every 2 s so they can be changed while the game runs
    static DWORD next = 0;
    if (g_cfg.debugDumpKey && GetTickCount() >= next) {
        next = GetTickCount() + 2000;
        char buf[64];
        GetPrivateProfileStringA("Debug", "AnimTestNode", "", buf, sizeof(buf), ConfigPath());
        if (jiggle::g_testNode != buf) {
            jiggle::g_testNode = buf;
            jiggle::g_cache.clear();
        }
        GetPrivateProfileStringA("Debug", "AnimTestOffset", "1.0", buf, sizeof(buf), ConfigPath());
        jiggle::g_testOffset = static_cast<float>(atof(buf));
        GetPrivateProfileStringA("Debug", "AnimTestAxis", "13", buf, sizeof(buf), ConfigPath());
        jiggle::g_testAxis = atoi(buf);
    }
    jiggle::Apply(c, root);
    chest::OnCompute(c, root);
    if (jiggle::g_testNode.empty() || !c->skeleton) return;
    auto it = jiggle::g_cache.find(c->skeleton);
    int idx;
    if (it == jiggle::g_cache.end()) {
        idx = FindNode(c, jiggle::g_testNode.c_str());
        jiggle::g_cache[c->skeleton] = idx;
    } else {
        idx = it->second;
    }
    if (idx < 0) return;
    const int ax = jiggle::g_testAxis;
    if (ax >= 0 && ax < 16) c->world[idx].m[ax] += jiggle::g_testOffset;
}
}  // namespace anim
