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

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../game/anim.h"
#include "jiggle.h"

namespace wet { float Wetness(); }
namespace {
bool HarryHair(const char* n) { return !std::strcmp(n, "F_HairBone") || !std::strcmp(n, "L_HairBone") || !std::strcmp(n, "R_HairBone"); }
}  // namespace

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
// Harry's secondary bones (docs/harry_skeleton.txt), then every other character's, from a survey of
// the skeletons in all datasets (tools/level: the Characters resources list their bone names).
// Chains (tails, ponytails, cloth strips) get one spring per link with a small offset each: the
// offsets add up down the chain, so the tip trails the most.
const BoneDef kBones[] = {
    // Harry (and Nicole / the native athlete wearing his rig)
    {"BackPFlapBone_1", 0.10f, 2.0f}, {"F_HairBone", 0.022f, 0.25f}, {"L_HairBone", 0.022f, 0.25f},
    {"R_HairBone", 0.022f, 0.25f},    {"SlingBone_2", 0.10f, 2.0f}, {"HatBone", 0.02f, 0.0f},
    // Mama Monkey
    {"Bone_Breast", 0.12f, 1.0f}, {"Bone_FaceHair", 0.03f, 0.5f}, {"Bone_Hair_L", 0.04f, 0.6f}, {"Bone_Hair_R", 0.04f, 0.6f},
    {"Bone_Belly", 0.06f, 1.5f},  // also penguins
    // cutscene / NPC models: Nicole's hair strands, Micay's, Pusca's and the chief's ponytails
    {"Bone_Hair_01", 0.05f, 0.8f}, {"Bone_Hair_02", 0.04f, 0.8f}, {"Bone_Hair_03", 0.04f, 0.8f},
    {"Bone_Hair_04", 0.04f, 0.8f}, {"Bip01 Ponytail1", 0.08f, 1.5f}, {"Bip01 Ponytail11", 0.05f, 1.0f},
    {"Bip02 Ponytail1", 0.08f, 1.5f}, {"Bip02 Ponytail11", 0.05f, 1.0f}, {"Bone_Hair", 0.04f, 0.5f},
    {"BONE_HairBack_Left_01", 0.05f, 0.8f}, {"BONE_HairBack_Right_01", 0.05f, 0.8f},   // St. Clair
    {"BONE_HairFront_Left_01", 0.03f, 0.5f}, {"BONE_HairFront_Right_01", 0.03f, 0.5f},
    {"F_L_HairBone", 0.04f, 0.5f}, {"F_R_HairBone", 0.04f, 0.5f}, {"R_HairBone2", 0.04f, 0.5f},  // Leech
    // ears, earrings, ear flaps
    {"BONE_EarLeft", 0.03f, 0.3f}, {"BONE_EarRight", 0.03f, 0.3f}, {"BONE_EarLeft_01", 0.03f, 0.3f},
    {"BONE_EarRight_01", 0.03f, 0.3f}, {"BONE_Ear_L", 0.03f, 0.3f}, {"BONE_Ear_R", 0.03f, 0.3f},
    {"earLeftBone", 0.03f, 0.3f}, {"earRightBone", 0.03f, 0.3f}, {"Bone_Earing_L", 0.03f, 1.5f}, {"Bone_Earing_R", 0.03f, 1.5f},
    {"Bone_Earflap_01_L", 0.03f, 1.0f}, {"Bone_Earflap_01_R", 0.03f, 1.0f}, {"Bone_Earflap_02_L", 0.02f, 1.0f},
    {"Bone_Earflap_02_R", 0.02f, 1.0f}, {"BONE_Earflap_Left_01", 0.03f, 1.0f}, {"BONE_Earflap_Right_01", 0.03f, 1.0f},
    {"BONE_Earflap_Left_02", 0.02f, 1.0f}, {"BONE_Earflap_Right_02", 0.02f, 1.0f}, {"Bone_Cheek", 0.02f, 0.5f},
    // cloth, skirts, bags, straps, scarves
    {"BONE_ClothFront_01", 0.04f, 1.5f}, {"BONE_ClothFront_02", 0.03f, 1.5f}, {"BONE_ClothRear_01", 0.04f, 1.5f},
    {"BONE_ClothRear_02", 0.03f, 1.5f}, {"BONE_Cloth_ChestFront_01", 0.03f, 1.5f}, {"BONE_Cloth_ChestRear_01", 0.03f, 1.5f},
    {"BONE_Cloth_LoinFront_01", 0.04f, 1.5f}, {"BONE_Cloth_LoinFront_02", 0.03f, 1.5f}, {"BONE_Cloth_LoinRear_01", 0.04f, 1.5f},
    {"BONE_Cloth_LoinRear_02", 0.03f, 1.5f}, {"Back_Cloth01_BONE", 0.05f, 1.5f}, {"Back_Cloth02_BONE", 0.04f, 1.5f},
    {"Front_Cloth01_BONE", 0.05f, 1.5f}, {"Front_Cloth02_BONE", 0.04f, 1.5f},
    {"Bone_SkirtBack_01_L", 0.04f, 1.5f}, {"Bone_SkirtBack_01_Mid", 0.04f, 1.5f}, {"Bone_SkirtBack_01_R", 0.04f, 1.5f},
    {"Bone_SkirtFront_01_L", 0.04f, 1.5f}, {"Bone_SkirtFront_01_R", 0.04f, 1.5f}, {"Bone_Skirt_01", 0.04f, 1.5f},
    {"Bone_Skirt_02", 0.03f, 1.5f}, {"Bone_Bag_01", 0.06f, 2.0f}, {"Bone_BagFlap_01", 0.04f, 1.5f},
    {"Bone_StrapBk", 0.02f, 1.0f}, {"Bone_StrapFrnt", 0.02f, 1.0f}, {"Bone_Scarf_01", 0.05f, 1.5f},
    {"Bone_Scarf_02", 0.04f, 1.5f}, {"Bone_Scarf_03", 0.03f, 1.5f},
    {"Tail01_BONE", 0.04f, 1.5f}, {"Tail02_BONE", 0.03f, 1.5f},  // the guards' feather tails
    // tails (names match case-insensitively): monkeys, howlers, quickclaw, Supai, penguins, porcupines, crocodiles, scorpions, fish, birds
    {"Bone_Tail_01", 0.03f, 1.0f}, {"Bone_Tail_02", 0.03f, 1.0f}, {"Bone_Tail_03", 0.03f, 1.0f}, {"Bone_Tail_04", 0.03f, 1.0f},
    {"Bone_Tail_05", 0.03f, 1.0f}, {"Bone_Tail_06", 0.03f, 1.0f}, {"Bone_Tail_07", 0.03f, 1.0f},
    {"TailBone_1", 0.025f, 0.8f}, {"TailBone_2", 0.025f, 0.8f}, {"TailBone_3", 0.025f, 0.8f}, {"TailBone_4", 0.025f, 0.8f},
    {"TailBone_5", 0.025f, 0.8f}, {"TailBone_6", 0.025f, 0.8f}, {"TailBone_7", 0.025f, 0.8f}, {"TailBone_8", 0.025f, 0.8f},
    {"Bone_Tail01", 0.03f, 1.0f}, {"Bone_Tail02", 0.03f, 1.0f}, {"tailBone01", 0.02f, 0.8f}, {"tailBone02", 0.02f, 0.8f},
    {"tailBone03", 0.02f, 0.8f}, {"tailBone04", 0.02f, 0.8f}, {"tailBone05", 0.02f, 0.8f},
    {"Tail_01_Bone", 0.05f, 0.5f}, {"Tail_02_Bone", 0.05f, 0.5f}, {"Tail_03_Bone", 0.05f, 0.5f}, {"Tail_04_Bone", 0.05f, 0.5f},
    {"Tail_05_Bone", 0.05f, 0.5f}, {"Tail_06_Bone", 0.05f, 0.5f}, {"Tail_07_Bone", 0.05f, 0.5f}, {"Tail_08_Bone", 0.05f, 0.5f},
    {"Bone_Tail", 0.03f, 0.5f},
};

struct Spring {
    int node = -1;
    const BoneDef* def = nullptr;
    float q[3] = {}, v[3] = {};  // simulated point, velocity (world)
    float off[3] = {};           // current world offset
    float bone[3] = {};          // the joint's world position, for the debug view
    float shown[3] = {};         // the joint + the simulated lag, for the debug view
    bool init = false;
};

struct Rig {
    const void* skeleton = nullptr;
    std::vector<Spring> springs;
    std::vector<std::vector<int>> subtree;  // per spring: the bone and its descendants
    double lastT = 0;
    float rootRot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // world root rotation (rows)
    float scale = 0;  // world units per unit of the bone table's sizes (the rig's height / 1.6), 0 = not measured yet
};

std::map<anim::Controller*, Rig> g_rigs;
float g_strength = 1.0f, g_stiffness = 55.0f, g_damping = 5.0f;

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

// where joint i is: its bind position (skeleton node +0x10, model space) carried by its matrix
void Joint(const anim::Controller* c, int i, float* out) {
    const float* b = reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(&c->skeleton->nodes[i]) + 0x10);
    const float* m = c->world[i].m;
    for (int k = 0; k < 3; ++k) out[k] = b[0] * m[k] + b[1] * m[4 + k] + b[2] * m[8 + k] + m[12 + k];
}

void BuildRig(anim::Controller* c, Rig& r) {
    r.skeleton = c->skeleton;
    r.springs.clear();
    r.subtree.clear();
    const anim::Skeleton* sk = c->skeleton;
    for (const auto& d : kBones) {
        const int n = anim::FindNode(c, d.name);
        if (n < 0) continue;
        bool dup = false;
        for (const Spring& o : r.springs) dup = dup || o.node == n;
        if (dup) continue;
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
    GetPrivateProfileStringA("Jiggle", "Stiffness", "55", buf, sizeof(buf), ConfigPath());
    g_stiffness = static_cast<float>(atof(buf));
    GetPrivateProfileStringA("Jiggle", "Damping", "5", buf, sizeof(buf), ConfigPath());
    g_damping = static_cast<float>(atof(buf));
    g_strength = g_cfg.jiggleStrength;
    if (!g_testNode.empty()) LOG("jiggle: test mode, node '%s' offset %.2f", g_testNode.c_str(), g_testOffset);
    LOG("jiggle: %s (strength %.2f, stiffness %.0f, damping %.1f)", g_cfg.jiggle ? "on" : "off", g_strength, g_cfg.jiggleStiffness, g_cfg.jiggleDamping);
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
    // 0.62.2: Harry's hair while he is wet (wet.cpp): heavier (more damping, more gravity), hanging lower (a sag
    // the spring settles into) and with more reach for it, so it droops and barely bounces
    const float wetK = worldCall ? wet::Wetness() : 0.0f;
    anim::Matrix44* m = c->world;
    const float maxScale = g_cfg.jiggleStrength;
    if (worldCall) {
        for (int i = 0; i < 9; ++i) r.rootRot[i] = root[(i / 3) * 4 + i % 3];
        // The offsets in kBones were tuned as if a character were 1.6 units tall; in the world
        // Harry is several times that, which left the sway too small to see. Measure the rig once
        // (its bones' height span) and scale offsets and gravity with it.
        if (r.scale <= 0) {
            // span of the bones' heights without the extremes (some skeletons carry helper nodes
            // far from the body), clamped to a sane range
            std::vector<float> zs;
            const anim::Skeleton* sk = c->skeleton;
            for (int i = 0; i < sk->count; ++i) zs.push_back(m[i].m[14]);
            std::sort(zs.begin(), zs.end());
            const size_t nz = zs.size();
            const float h = nz >= 4 ? (zs[nz * 9 / 10 < nz ? nz * 9 / 10 : nz - 1] - zs[nz / 10]) * 1.25f : 0.0f;
            r.scale = h > 0.5f ? std::fmin(std::fmax(h / 1.6f, 1.0f), 8.0f) : 1.0f;
            static int shown = 0;
            if (shown++ < 12) LOG("jiggle: rig %p is %.2f units tall (sway scale %.2f)", static_cast<void*>(c), h, r.scale);
        }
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
            // (the matrices are skinning matrices: their translation is not where the joint is,
            // which put the debug view's springs at Harry's feet; the joint is the bind position
            // carried by the matrix. The spring itself can follow the translation: a world offset
            // added to it moves the joint by the same amount.)
            if (step || !s.init) Joint(c, s.node, s.bone);  // the frame's first world compute (not a shadow / reflection one)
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
                const bool hair = wetK > 0 && HarryHair(s.def->name);
                const float damp = g_cfg.jiggleDamping * (hair ? 1.0f + 2.5f * wetK : 1.0f);
                const float grav = s.def->gravity * (hair ? 1.0f + 4.0f * wetK : 1.0f);
                const float sag = hair ? wetK * 0.9f * s.def->maxOffset * maxScale * r.scale : 0.0f;
                for (int it = 0; it < steps; ++it) {
                    for (int a = 0; a < 3; ++a) {
                        float acc = g_cfg.jiggleStiffness * (p[a] - (a == 2 ? sag : 0.0f) - s.q[a]) - damp * s.v[a];
                        if (a == 2) acc -= grav * r.scale;  // world Z is up (X/Y are the ground plane)
                        s.v[a] += acc * h;
                        s.q[a] += s.v[a] * h;
                    }
                }
            }
            float d[3] = {s.q[0] - p[0], s.q[1] - p[1], s.q[2] - p[2]};
            const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            const bool wetHair = wetK > 0 && HarryHair(s.def->name);
            const float lim = s.def->maxOffset * maxScale * r.scale * (wetHair ? 1.0f + wetK : 1.0f);
            // soft limit: the shown lag eases into the bone's reach (lim * tanh(len / lim)) instead of
            // stopping dead at it, which made the motion read stiff; the simulated point may go up to
            // twice as far, and loses the speed that would carry it further out
            if (lim > 1e-6f && len > 1e-6f) {
                if (len > 2.0f * lim) {
                    const float f = 2.0f * lim / len;
                    float vr = 0;
                    for (int a = 0; a < 3; ++a) d[a] *= f, s.q[a] = p[a] + d[a], vr += s.v[a] * d[a];
                    if (vr > 0)
                        for (int a = 0; a < 3; ++a) s.v[a] -= vr * d[a] / (4.0f * lim * lim);
                }
                const float l2 = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                const float show = lim * std::tanh(l2 / lim) / l2;
                for (int a = 0; a < 3; ++a) d[a] *= show;
            }
            std::memcpy(s.off, d, sizeof(d));
            for (int a = 0; a < 3; ++a) s.shown[a] = s.bone[a] + s.q[a] - p[a];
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

// debug view (F1 > Objects): every spring's bone and simulated point, and a push to see them swing
void DebugSprings(std::vector<DebugSpring>& out, int* rigs) {
    out.clear();
    int n = 0;
    for (auto& kv : g_rigs) {
        if (kv.second.springs.empty()) continue;
        ++n;
        for (const Spring& s : kv.second.springs) {
            if (!s.init) continue;
            DebugSpring d;
            std::memcpy(d.bone, s.bone, sizeof(d.bone));
            std::memcpy(d.point, s.shown, sizeof(d.point));
            d.name = s.def->name;
            out.push_back(d);
        }
    }
    if (rigs) *rigs = n;
}

void Kick(float speed) {
    for (auto& kv : g_rigs)
        for (Spring& s : kv.second.springs) {
            const float a = static_cast<float>(std::rand()) / RAND_MAX * 6.2832f;
            s.v[0] += std::cos(a) * speed;
            s.v[1] += std::sin(a) * speed;
            s.v[2] += speed * 0.5f;
        }
}

}  // namespace jiggle

namespace chest { void OnCompute(anim::Controller* c, const float* root); }
namespace headlook { void Apply(anim::Controller* c, const float* root); }
namespace legs { void Apply(anim::Controller* c, const float* root); }
namespace dev { bool Noclip(); }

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
    // noclip: Harry in his bind pose (the T-pose), a flying debug marker. The matrices left here are
    // skinning matrices (bind -> now), so the bind pose is the model's own transform on every node.
    if (dev::Noclip() && root && c->skeleton && c->world && FindNode(c, "BackPackBone") >= 0 && FindNode(c, "Bip01 Head") >= 0) {
        for (int i = 0; i < c->skeleton->count; ++i) std::memcpy(c->world[i].m, root, 64);
        return;
    }
    legs::Apply(c, root);      // the walk cycle on the legs while aiming the sling (before the springs)
    headlook::Apply(c, root);  // first: the hair springs follow the turned head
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
