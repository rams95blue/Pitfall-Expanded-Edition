// Soft-body chest motion for female character models that have no chest bones.
//
// How characters are drawn (render command 0x69FB40, palette upload 0x69B56E): every mesh strip
// has its own vertex buffer (D3DPOOL_DEFAULT, stride 48 rigid / 64 blended) holding bind-pose
// positions in model space (Z up, feet at 0, front = -Y). Before the strip is drawn, up to four
// skinning matrices (EAnimController +0x04 = world * inverse bind) go to VS constants c44..c55,
// three registers each, transposed. Nicole's body (nichole_as_harry, the "play as Nicole" cheat)
// uses Harry's 76-node skeleton, which has no chest bones, so a bone spring cannot move her chest.
//
// Instead, per profile, two anchor points in bind space get a damped spring each (simulated in
// world space on the game thread, after EAnimController::ComputeMatrices). Their lag is turned into
// a bind-space offset (through the anchor bone's rotation) and added to the bind positions of the
// vertices around the anchors, weighted by a smooth falloff. The game's vertex buffers stay
// untouched: the strips that contain chest vertices get a system-memory copy that is rewritten
// with the displaced positions and swapped in at SetStreamSource. The skinning shader then moves
// the displaced points with the torso as usual.
//
// Characters are recognised by the model hash the skeleton carries (ESkeleton +0x0C, e.g. 0x7BBEDDE3
// nichole_as_harry). Nicole as Harry has measured anchors; the other female models (cutscene Nicole,
// Nicole with the parachute, Micay) get anchors derived from their bind-pose skeleton (ESkeleton node
// +0x10 = bind position): torso height H = neck - pelvis, anchors at x = +-0.153 H, 0.30 H in front of
// the spine, 0.74 H above the pelvis, radius 0.227 H (the proportions measured on Nicole).
//
// A second area does the same for the glutes: anchored to "Bip01 Pelvis", centres at
// x = +-0.113 H, 0.13 H behind the pelvis, 0.15 H below it, radius 0.2 H, and only vertices on the
// back side (y > pelvis + 0.03 H) move (measured on nichole_as_harry: glute apex x +-0.17,
// y 0.62-0.80, z 2.3-2.7 with the pelvis at y 0.43, z 2.64).
//
// [Jiggle] Chest=1, ChestStrength, Glutes=1, GluteStrength (0..3).
#include <d3d9.h>
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/anim.h"

namespace chest {
namespace {

struct Profile {
    uint32_t model;             // ESkeleton +0x0C
    const char* name;
    const char* anchorNode;     // the torso bone the chest follows ("" = auto: Spine2, else Spine1)
    bool measured;              // cx..frontY given; otherwise derived from the skeleton
    float cx, cy, cz, radius, frontY;
    bool (*active)();
};

bool Always() { return true; }
bool NicoleActive() { return *reinterpret_cast<volatile uint8_t*>(0x90DA18) != 0; }

const Profile kProfiles[] = {
    // Nicole as Harry (cheat): measured from the mesh (breast apex x +-0.23, z 3.62-3.9, y -0.13)
    {0x7BBEDDE3, "nichole_as_harry", "Bip01 Spine2", true, 0.23f, 0.0f, 3.75f, 0.34f, 0.12f, NicoleActive},
    {0xC140A75E, "nichole", "", false, 0, 0, 0, 0, 0, Always},
    {0xFD2D7939, "nichole_stage2", "", false, 0, 0, 0, 0, 0, Always},
    {0x503D2B7E, "NicholeWchuteModel", "", false, 0, 0, 0, 0, 0, Always},
    {0x0954D8DF, "Micay", "", false, 0, 0, 0, 0, 0, Always},
};

// one soft area = two springs (left/right) around mirrored centres
enum { kChest, kGlutes, kAreas };
struct Area {
    bool ok = false;
    int anchor = -1;            // node whose skinning matrix carries the area
    float cx, cy, cz, radius;   // right-side centre (x mirrored for the left), bind space
    float filterY;              // half-space: chest keeps y < filterY (front), glutes y > filterY (back)
};
struct Params {
    Area a[kAreas];
};

// ------------------------------------------------------------------ simulation (game thread)
struct Sim {
    const Profile* prof = nullptr;
    Params par = {};
    float q[kAreas][2][3] = {}, v[kAreas][2][3] = {};
    bool init[kAreas] = {};
    double lastT = 0;
    float tr[2][128][3] = {};  // two snapshots of the controller's matrix translations (for matching)
    int nTr = 0, cur = 0;
    float off[kAreas][2][3] = {};  // published bind-space offsets
    LONG seq = 0;
};
std::unordered_map<anim::Controller*, Sim> g_sims;  // guarded by g_lock
std::unordered_map<const void*, int> g_skelProfile;  // skeleton -> profile index (-1 none)
CRITICAL_SECTION g_lock;

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

void Xform(const float* m, const float* p, float* out) {  // row-vector * M (D3D layout)
    for (int a = 0; a < 3; ++a) out[a] = p[0] * m[a] + p[1] * m[4 + a] + p[2] * m[8 + a] + m[12 + a];
}

const float* BindPos(const anim::Controller* c, int node) {
    return reinterpret_cast<const float*>(reinterpret_cast<const char*>(&c->skeleton->nodes[node]) + 0x10);
}

void DeriveGlutes(anim::Controller* c, Area* g) {
    const int pelvis = anim::FindNode(c, "Bip01 Pelvis"), neck = anim::FindNode(c, "Bip01 Neck");
    if (pelvis < 0 || neck < 0) return;
    const float* pz = BindPos(c, pelvis);
    const float h = BindPos(c, neck)[2] - pz[2];
    if (!(h > 0.2f && h < 50.0f)) return;
    g->cx = 0.113f * h;
    g->cy = pz[1] + 0.13f * h;
    g->cz = pz[2] - 0.15f * h;
    g->radius = 0.2f * h;
    g->filterY = pz[1] + 0.03f * h;
    g->anchor = pelvis;
    g->ok = true;
}

void Derive(anim::Controller* c, const Profile& p, Params* out) {
    *out = Params();
    DeriveGlutes(c, &out->a[kGlutes]);
    Area& ch = out->a[kChest];
    if (p.measured) {
        ch.cx = p.cx, ch.cy = p.cy, ch.cz = p.cz, ch.radius = p.radius, ch.filterY = p.frontY;
        ch.anchor = anim::FindNode(c, p.anchorNode);
        ch.ok = ch.anchor >= 0;
        return;
    }
    int a = anim::FindNode(c, "Bip01 Spine2");
    if (a < 0) a = anim::FindNode(c, "Bip01 Spine1");
    const int pelvis = anim::FindNode(c, "Bip01 Pelvis"), neck = anim::FindNode(c, "Bip01 Neck");
    if (a < 0 || pelvis < 0 || neck < 0) return;
    const float* pz = BindPos(c, pelvis);
    const float* nz = BindPos(c, neck);
    const float* sp = BindPos(c, a);
    const float h = nz[2] - pz[2];
    if (!(h > 0.2f && h < 50.0f)) return;
    ch.cx = 0.153f * h;
    ch.cy = sp[1] - 0.30f * h;
    ch.cz = pz[2] + 0.74f * h;
    ch.radius = 0.227f * h;
    ch.filterY = sp[1] - 0.22f * h;
    ch.anchor = a;
    ch.ok = true;
}

// ------------------------------------------------------------------ render side
using SSS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, IDirect3DVertexBuffer9*, UINT, UINT);
using SetVSC_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, const float*, UINT);
SSS_t oSSS;
SetVSC_t oVSC;
IDirect3DDevice9* g_dev = nullptr;
float g_palT[4][3];  // translations of the current palette
int g_palN = 0;

struct Strip {
    bool chest = false;
    anim::Controller* owner = nullptr;
    IDirect3DVertexBuffer9* copy = nullptr;
    std::vector<uint8_t> orig;
    struct Vert {
        UINT i;
        float w[kAreas][2];  // weight per area and side
    };
    std::vector<Vert> verts;
    UINT stride = 0;
    LONG seq = -1;
};
std::unordered_map<IDirect3DVertexBuffer9*, Strip> g_strips;

// which simulated character does the current palette belong to? (render thread)
anim::Controller* PaletteOwner(Params* par) {
    if (!g_palN) return nullptr;
    anim::Controller* found = nullptr;
    EnterCriticalSection(&g_lock);
    for (auto& kv : g_sims) {
        const Sim& s = kv.second;
        for (int k = 0; k < 2 && !found; ++k)
            for (int i = 0; i < s.nTr && !found; ++i) {
                const float* t = s.tr[k][i];
                if (std::fabs(t[0] - g_palT[0][0]) < 1e-3f && std::fabs(t[1] - g_palT[0][1]) < 1e-3f &&
                    std::fabs(t[2] - g_palT[0][2]) < 1e-3f) {
                    found = kv.first;
                    *par = s.par;
                }
            }
        if (found) break;
    }
    LeaveCriticalSection(&g_lock);
    return found;
}

void Classify(IDirect3DVertexBuffer9* vb, UINT stride, Strip& st, const Params& p, anim::Controller* owner, const char* name) {
    D3DVERTEXBUFFER_DESC d;
    if (FAILED(vb->GetDesc(&d)) || stride < 12) return;
    void* data = nullptr;
    if (FAILED(vb->Lock(0, 0, &data, D3DLOCK_READONLY))) return;
    st.orig.assign(static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + d.Size);
    vb->Unlock();
    st.stride = stride;
    st.owner = owner;
    const UINT n = d.Size / stride;
    for (UINT i = 0; i < n; ++i) {
        const float* v = reinterpret_cast<const float*>(st.orig.data() + i * stride);
        Strip::Vert e = {i, {}};
        bool any = false;
        for (int k = 0; k < kAreas; ++k) {
            const Area& a = p.a[k];
            if (!a.ok) continue;
            // half-space filter: chest = front (-y), glutes = back (+y); soft over 0.6 r / 0.5 r
            const float side = k == kChest ? (a.filterY - v[1]) / (0.6f * a.radius) : (v[1] - a.filterY) / (0.5f * a.radius);
            if (side <= 0.0f) continue;
            for (int s = 0; s < 2; ++s) {
                const float cx = s ? -a.cx : a.cx;
                const float dx = v[0] - cx, dy = v[1] - a.cy, dz = v[2] - a.cz;
                const float r2 = (dx * dx + dy * dy + dz * dz) / (a.radius * a.radius);
                if (r2 < 1.0f) e.w[k][s] = (1.0f - r2) * (1.0f - r2) * (side > 1.0f ? 1.0f : side);
                if (e.w[k][s] > 0.01f) any = true;
            }
        }
        if (any) st.verts.push_back(e);
    }
    if (st.verts.empty()) {
        st.orig.clear();
        st.orig.shrink_to_fit();
        return;
    }
    if (FAILED(g_dev->CreateVertexBuffer(d.Size, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_SYSTEMMEM, &st.copy, nullptr))) {
        st.verts.clear();
        return;
    }
    vb->AddRef();  // keep the game's buffer alive so its address is never reused for another mesh
    st.chest = true;
    LOG("chest: strip %p (%u vertices, %u moved) for %s", static_cast<void*>(vb), n, static_cast<unsigned>(st.verts.size()), name);
}

// returns false when the owner is gone (draw the original)
bool Update(Strip& st) {
    float off[kAreas][2][3];
    LONG seq;
    EnterCriticalSection(&g_lock);
    auto it = g_sims.find(st.owner);
    const bool alive = it != g_sims.end() && Now() - it->second.lastT < 1.0;
    if (alive) {
        std::memcpy(off, it->second.off, sizeof(off));
        seq = it->second.seq;
    }
    LeaveCriticalSection(&g_lock);
    if (!alive) return false;
    if (st.seq == seq) return true;
    st.seq = seq;
    void* data = nullptr;
    if (FAILED(st.copy->Lock(0, 0, &data, D3DLOCK_DISCARD))) return false;
    std::memcpy(data, st.orig.data(), st.orig.size());
    for (const auto& e : st.verts) {
        float* v = reinterpret_cast<float*>(static_cast<uint8_t*>(data) + e.i * st.stride);
        for (int k = 0; k < kAreas; ++k)
            for (int a = 0; a < 3; ++a) v[a] += e.w[k][0] * off[k][0][a] + e.w[k][1] * off[k][1][a];
    }
    st.copy->Unlock();
    return true;
}

HRESULT STDMETHODCALLTYPE VSC_H(IDirect3DDevice9* d, UINT r, const float* f, UINT n) {
    if (f && n == 3 && r >= 44 && r <= 53 && (r - 44) % 3 == 0) {
        const int slot = static_cast<int>(r - 44) / 3;
        g_palT[slot][0] = f[3];
        g_palT[slot][1] = f[7];
        g_palT[slot][2] = f[11];
        g_palN = slot + 1;
    }
    return oVSC(d, r, f, n);
}

HRESULT STDMETHODCALLTYPE SSS_H(IDirect3DDevice9* d, UINT s, IDirect3DVertexBuffer9* vb, UINT off, UINT stride) {
    if (s == 0 && vb && (g_cfg.chestJiggle || g_cfg.gluteJiggle) && (stride == 48 || stride == 64)) {
        auto it = g_strips.find(vb);
        if (it == g_strips.end()) {
            Params par;
            if (anim::Controller* owner = PaletteOwner(&par)) {
                const char* name = "?";
                EnterCriticalSection(&g_lock);
                auto si = g_sims.find(owner);
                if (si != g_sims.end() && si->second.prof) name = si->second.prof->name;
                LeaveCriticalSection(&g_lock);
                Strip& st = g_strips[vb];
                Classify(vb, stride, st, par, owner, name);
                it = g_strips.find(vb);
            }
        } else if (it->second.chest) {
            // the same mesh drawn for another instance of the model: follow whoever is drawing it
            Params par;
            if (anim::Controller* owner = PaletteOwner(&par)) it->second.owner = owner;
        }
        if (it != g_strips.end() && it->second.chest && Update(it->second)) vb = it->second.copy;
    }
    return oSSS(d, s, vb, off, stride);
}

}  // namespace

// Game thread, after every ComputeMatrices (from anim::PostCompute).
void OnCompute(anim::Controller* c, const float* root) {
    if (!(g_cfg.chestJiggle || g_cfg.gluteJiggle) || !c->skeleton || !root) return;
    const float rt = std::sqrt(root[12] * root[12] + root[13] * root[13] + root[14] * root[14]);
    if (rt <= 5.0f) return;  // model-space pass; the drawn palette comes from the world pass
    // profile for this skeleton (cached)
    int pi;
    auto pc = g_skelProfile.find(c->skeleton);
    if (pc == g_skelProfile.end()) {
        const uint32_t model = *reinterpret_cast<const uint32_t*>(reinterpret_cast<const char*>(c->skeleton) + 0x0C);
        pi = -1;
        for (int i = 0; i < static_cast<int>(sizeof(kProfiles) / sizeof(kProfiles[0])); ++i)
            if (kProfiles[i].model == model) pi = i;
        g_skelProfile[c->skeleton] = pi;
    } else {
        pi = pc->second;
    }
    if (pi < 0 || !kProfiles[pi].active()) return;
    const Profile& prof = kProfiles[pi];

    EnterCriticalSection(&g_lock);
    Sim& s = g_sims[c];
    if (s.prof != &prof) {
        s = Sim();
        s.prof = &prof;
        Derive(c, prof, &s.par);
        for (int k = 0; k < kAreas; ++k) {
            const Area& a = s.par.a[k];
            if (a.ok)
                LOG("chest: controller %p is %s, %s: node %d, centre %.3f %.3f %.3f r %.3f, filter y %.3f", static_cast<void*>(c),
                    prof.name, k ? "glutes" : "chest", a.anchor, a.cx, a.cy, a.cz, a.radius, a.filterY);
            else
                LOG("chest: %s: no usable bones for the %s", prof.name, k ? "glutes" : "chest");
        }
    }
    LeaveCriticalSection(&g_lock);
    if (!s.par.a[kChest].ok && !s.par.a[kGlutes].ok) return;

    const double now = Now();
    float dt = s.lastT > 0 ? static_cast<float>(now - s.lastT) : 0.0f;
    if (s.lastT > 0 && dt < 0.004f) return;  // one step per frame (shadow/reflection passes)
    if (dt > 0.05f) dt = 0.05f;

    EnterCriticalSection(&g_lock);
    s.lastT = now;
    s.cur ^= 1;
    s.nTr = c->skeleton->count < 128 ? c->skeleton->count : 128;
    for (int i = 0; i < s.nTr; ++i) std::memcpy(s.tr[s.cur][i], &c->world[i].m[12], 12);
    LeaveCriticalSection(&g_lock);

    float off[kAreas][2][3] = {};
    for (int k = 0; k < kAreas; ++k) {
        const Area& ar = s.par.a[k];
        const bool on = k == kChest ? g_cfg.chestJiggle : g_cfg.gluteJiggle;
        if (!ar.ok || !on) {
            s.init[k] = false;  // re-seat the springs when switched back on
            continue;
        }
        const float* m = c->world[ar.anchor].m;
        // springs tuned on Nicole (chest r 0.34, glutes r 0.30); scale reach with body size.
        // The glutes are a bit firmer and follow the pelvis, which bounces with every step.
        const bool chestArea = k == kChest;
        const float strength = chestArea ? g_cfg.chestStrength : g_cfg.gluteStrength;
        const float scale = ar.radius / (chestArea ? 0.34f : 0.30f);
        const float stiffness = chestArea ? 160.0f : 210.0f, damping = chestArea ? 6.5f : 7.5f;
        const float gravity = (chestArea ? 3.0f : 2.4f) * scale, maxOff = (chestArea ? 0.09f : 0.07f) * strength * scale;
        for (int side = 0; side < 2; ++side) {
            const float bind[3] = {side ? -ar.cx : ar.cx, ar.cy, ar.cz};
            float p[3];
            Xform(m, bind, p);
            float* q = s.q[k][side];
            float* v = s.v[k][side];
            if (!s.init[k] || dt <= 0) {
                std::memcpy(q, p, 12);
                std::memset(v, 0, 12);
            } else {
                const int steps = 4;
                const float h = dt / steps;
                for (int it = 0; it < steps; ++it)
                    for (int a = 0; a < 3; ++a) {
                        float acc = stiffness * (p[a] - q[a]) - damping * v[a];
                        if (a == 2) acc -= gravity;  // world Z is up
                        v[a] += acc * h;
                        q[a] += v[a] * h;
                    }
            }
            float d[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]};
            const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (len > maxOff && len > 1e-6f) {
                const float f = maxOff / len;
                for (int a = 0; a < 3; ++a) d[a] *= f, q[a] = p[a] + d[a];
            }
            // world offset -> bind space; mostly vertical so the surface does not sink or slide
            static const float kAxis[kAreas][3] = {{0.45f, 0.55f, 1.0f}, {0.35f, 0.45f, 1.0f}};
            for (int a = 0; a < 3; ++a) {
                const float* row = m + a * 4;
                const float l2 = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
                off[k][side][a] = l2 > 1e-6f ? kAxis[k][a] * (row[0] * d[0] + row[1] * d[1] + row[2] * d[2]) / l2 : 0.0f;
            }
        }
        s.init[k] = true;
    }
    if (g_cfg.debugDumpKey) {  // [Debug] ChestTest=x,y,z forces a bind-space offset (to check the vertex selection)
        static DWORD next = 0;
        static float test[3] = {0, 0, 0};
        if (GetTickCount() >= next) {
            next = GetTickCount() + 1000;
            char buf[64];
            GetPrivateProfileStringA("Debug", "ChestTest", "", buf, sizeof(buf), ConfigPath());
            test[0] = test[1] = test[2] = 0;
            sscanf(buf, "%f,%f,%f", &test[0], &test[1], &test[2]);
        }
        if (test[0] != 0 || test[1] != 0 || test[2] != 0)
            for (int side = 0; side < 2; ++side)
                for (int k = 0; k < kAreas; ++k)
                    for (int a = 0; a < 3; ++a) off[k][side][a] = test[a] * (a == 0 && side ? -1.0f : 1.0f);
    }
    EnterCriticalSection(&g_lock);
    std::memcpy(s.off, off, sizeof(off));
    ++s.seq;
    LeaveCriticalSection(&g_lock);
}

void OnDevice(IDirect3DDevice9* dev) {
    if (oSSS) return;
    g_dev = dev;
    InitializeCriticalSection(&g_lock);
    oVSC = reinterpret_cast<SetVSC_t>(patch::VtableSwap(dev, 94, reinterpret_cast<void*>(&VSC_H)));
    oSSS = reinterpret_cast<SSS_t>(patch::VtableSwap(dev, 100, reinterpret_cast<void*>(&SSS_H)));
    LOG("chest: hooked (chest %s, glutes %s)", g_cfg.chestJiggle ? "on" : "off", g_cfg.gluteJiggle ? "on" : "off");
}

void OnPresent() {}

}  // namespace chest
