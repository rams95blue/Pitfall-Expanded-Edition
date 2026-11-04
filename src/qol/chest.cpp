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
// Thighs: each side follows its own thigh bone ("Bip01 L/R Thigh"); centre 40% of the way from the
// hip joint to the knee ("Bip01 L/R Calf"), radius 0.42 x thigh length, and only vertices on that
// leg's side of the body move. Belly: one centre in front of the lower spine, 0.30 H above the
// pelvis, 0.22 H in front of it, radius 0.2 H, front side only. Both are stiffer and travel less
// than the chest: a subtle settle on landings and footsteps.
//
// [Jiggle] Chest=1, ChestStrength, Glutes=1, GluteStrength, Thighs=1, ThighStrength,
// Belly=1, BellyStrength (strengths 0..3).
#include <d3d9.h>
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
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

// one soft area = two springs (one per side; the belly uses only side 0)
enum { kChest, kGlutes, kThighs, kBelly, kAreas };
const char* const kAreaName[kAreas] = {"chest", "glutes", "thighs", "belly"};
enum Filter { kFront, kBack, kOwnSide };
struct Area {
    bool ok = false;
    bool single = false;        // one centre (side 0 only)
    int anchor[2] = {-1, -1};   // node whose skinning matrix carries each side
    float c[2][3] = {};         // centre per side, bind space
    float radius = 0;
    Filter filter = kFront;
    float filterVal = 0;        // kFront: keep the front of y = v; kBack: the back; kOwnSide: keep |x| > v on the side's half
    float front = -1.0f;        // bind-space y direction the model faces (Nicole as Harry: -y)
};

void SetMirrored(Area* a, int anchor, float cx, float cy, float cz) {
    a->anchor[0] = a->anchor[1] = anchor;
    a->c[0][0] = cx, a->c[0][1] = cy, a->c[0][2] = cz;
    a->c[1][0] = -cx, a->c[1][1] = cy, a->c[1][2] = cz;
}

// spring tuning per area: reference radius (reach scales with body size), stiffness, damping,
// gravity, maximum offset, and how much of the lag reaches each bind axis (x, y, z)
struct Tune {
    float refRadius, stiffness, damping, gravity, maxOff, axis[3];
};
const Tune kTune[kAreas] = {
    {0.34f, 160.0f, 6.5f, 3.0f, 0.090f, {0.45f, 0.55f, 1.0f}},  // chest
    {0.30f, 210.0f, 7.5f, 2.4f, 0.070f, {0.35f, 0.45f, 1.0f}},  // glutes: firmer, the pelvis bounces every step
    {0.55f, 300.0f, 9.0f, 1.6f, 0.035f, {0.7f, 0.7f, 0.5f}},    // thighs: subtle
    {0.30f, 240.0f, 8.0f, 2.0f, 0.040f, {0.25f, 0.6f, 1.0f}},   // belly: subtle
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

// torso height (neck - pelvis) or 0
float TorsoHeight(anim::Controller* c, int* pelvisOut) {
    const int pelvis = anim::FindNode(c, "Bip01 Pelvis"), neck = anim::FindNode(c, "Bip01 Neck");
    if (pelvis < 0 || neck < 0) return 0;
    const float h = BindPos(c, neck)[2] - BindPos(c, pelvis)[2];
    if (!(h > 0.2f && h < 50.0f)) return 0;
    *pelvisOut = pelvis;
    return h;
}

// The way the model faces in bind space: its toes are in front of its ankles. Most rigs face -y, but
// some cutscene models face +y, and the areas built for -y sat on their backs (the "inverted chest").
float FrontSign(anim::Controller* c) {
    const int foot = anim::FindNode(c, "Bip01 L Foot"), toe = anim::FindNode(c, "Bip01 L Toe0");
    if (foot < 0 || toe < 0) return -1.0f;
    return BindPos(c, toe)[1] > BindPos(c, foot)[1] ? 1.0f : -1.0f;
}

void DeriveGlutes(anim::Controller* c, Area* g, float fs) {
    int pelvis;
    const float h = TorsoHeight(c, &pelvis);
    if (h <= 0) return;
    const float* pz = BindPos(c, pelvis);
    SetMirrored(g, pelvis, 0.113f * h, pz[1] - fs * 0.13f * h, pz[2] - 0.15f * h);
    g->radius = 0.2f * h;
    g->filter = kBack;
    g->filterVal = pz[1] - fs * 0.03f * h;
    g->front = fs;
    g->ok = true;
}

void DeriveThighs(anim::Controller* c, Area* t) {
    const int th[2] = {anim::FindNode(c, "Bip01 R Thigh"), anim::FindNode(c, "Bip01 L Thigh")};
    const int ca[2] = {anim::FindNode(c, "Bip01 R Calf"), anim::FindNode(c, "Bip01 L Calf")};
    if (th[0] < 0 || th[1] < 0 || ca[0] < 0 || ca[1] < 0) return;
    float len = 0;
    for (int s = 0; s < 2; ++s) {
        const float* hip = BindPos(c, th[s]);
        const float* knee = BindPos(c, ca[s]);
        const float d[3] = {knee[0] - hip[0], knee[1] - hip[1], knee[2] - hip[2]};
        len += 0.5f * std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (int a = 0; a < 3; ++a) t->c[s][a] = hip[a] + 0.4f * d[a];
        t->anchor[s] = th[s];
    }
    if (!(len > 0.1f && len < 50.0f)) return;
    if (t->c[0][0] < t->c[1][0]) {  // side 0 is the +x leg (as the chest/glute side 0)
        std::swap(t->anchor[0], t->anchor[1]);
        for (int a = 0; a < 3; ++a) std::swap(t->c[0][a], t->c[1][a]);
    }
    t->radius = 0.42f * len;
    t->filter = kOwnSide;
    t->filterVal = 0.25f * std::fabs(t->c[0][0] - t->c[1][0]) * 0.5f;
    t->ok = true;
}

void DeriveBelly(anim::Controller* c, Area* b, float fs) {
    int pelvis;
    const float h = TorsoHeight(c, &pelvis);
    const int spine = anim::FindNode(c, "Bip01 Spine");
    if (h <= 0 || spine < 0) return;
    const float* pz = BindPos(c, pelvis);
    SetMirrored(b, spine, 0.0f, pz[1] + fs * 0.22f * h, pz[2] + 0.30f * h);
    b->single = true;
    b->radius = 0.2f * h;
    b->filter = kFront;
    b->filterVal = pz[1] + fs * 0.08f * h;
    b->front = fs;
    b->ok = true;
}

void Derive(anim::Controller* c, const Profile& p, Params* out) {
    *out = Params();
    const float fs = p.measured ? -1.0f : FrontSign(c);
    DeriveGlutes(c, &out->a[kGlutes], fs);
    DeriveThighs(c, &out->a[kThighs]);
    DeriveBelly(c, &out->a[kBelly], fs);
    Area& ch = out->a[kChest];
    ch.filter = kFront;
    ch.front = fs;
    if (p.measured) {
        const int an = anim::FindNode(c, p.anchorNode);
        SetMirrored(&ch, an, p.cx, p.cy, p.cz);
        ch.radius = p.radius, ch.filterVal = p.frontY;
        ch.ok = an >= 0;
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
    SetMirrored(&ch, a, 0.153f * h, sp[1] + fs * 0.30f * h, pz[2] + 0.74f * h);
    ch.radius = 0.227f * h;
    ch.filterVal = sp[1] + fs * 0.22f * h;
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
            for (int s = 0; s < (a.single ? 1 : 2); ++s) {
                // half-space filter, soft over part of the radius: chest/belly = front (the model's
                // facing, -y on most rigs), glutes = back, thighs = this leg's side (side 0 = +x)
                float side;
                if (a.filter == kFront) side = a.front * (v[1] - a.filterVal) / (0.6f * a.radius);
                else if (a.filter == kBack) side = -a.front * (v[1] - a.filterVal) / (0.5f * a.radius);
                else side = ((s ? -v[0] : v[0]) - a.filterVal) / (0.3f * a.radius);
                if (side <= 0.0f) continue;
                const float dx = v[0] - a.c[s][0], dy = v[1] - a.c[s][1], dz = v[2] - a.c[s][2];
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
    if (g_cfg.debugDumpKey) {  // which area took which vertices (bind-space bounding box per area)
        for (int k = 0; k < kAreas; ++k) {
            int cnt = 0;
            float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
            for (const auto& e : st.verts) {
                if (e.w[k][0] + e.w[k][1] <= 0.05f) continue;
                const float* v = reinterpret_cast<const float*>(st.orig.data() + e.i * stride);
                for (int a = 0; a < 3; ++a) lo[a] = v[a] < lo[a] ? v[a] : lo[a], hi[a] = v[a] > hi[a] ? v[a] : hi[a];
                ++cnt;
            }
            if (cnt)
                LOG("chest:   %s: %d vertices, x %.2f..%.2f y %.2f..%.2f z %.2f..%.2f", kAreaName[k], cnt, lo[0], hi[0], lo[1],
                    hi[1], lo[2], hi[2]);
        }
    }
}

// [Debug] ChestTest=x,y,z[,area]: a fixed bind-space offset on every area or on one (0 chest,
// 1 glutes, 2 thighs, 3 belly), applied here on the render side so it also works with the game
// frozen (time scale 0), to check the vertex selection with A/B screenshots
float g_test[3] = {0, 0, 0};
int g_testArea = -1;
LONG g_testSeq = 0;

void ReadTest() {
    static DWORD next = 0;
    if (!g_cfg.debugDumpKey || GetTickCount() < next) return;
    next = GetTickCount() + 1000;
    char buf[64];
    GetPrivateProfileStringA("Debug", "ChestTest", "", buf, sizeof(buf), ConfigPath());
    float t[3] = {0, 0, 0};
    int area = -1;
    sscanf(buf, "%f,%f,%f,%d", &t[0], &t[1], &t[2], &area);
    if (std::memcmp(t, g_test, sizeof(t)) != 0 || area != g_testArea) {
        std::memcpy(g_test, t, sizeof(t));
        g_testArea = area;
        ++g_testSeq;
    }
}

bool Testing() { return g_test[0] != 0 || g_test[1] != 0 || g_test[2] != 0; }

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
    if (!alive && !Testing()) return false;
    if (Testing()) {
        seq = -2 - g_testSeq;
        for (int k = 0; k < kAreas; ++k)
            for (int side = 0; side < 2; ++side)
                for (int a = 0; a < 3; ++a)
                    off[k][side][a] = (g_testArea < 0 || g_testArea == k) ? g_test[a] * (a == 0 && side ? -1.0f : 1.0f) : 0.0f;
    }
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

bool AreaOn(int k) {
    switch (k) {
        case kChest: return g_cfg.chestJiggle;
        case kGlutes: return g_cfg.gluteJiggle;
        case kThighs: return g_cfg.thighJiggle;
        default: return g_cfg.bellyJiggle;
    }
}
float AreaStrength(int k) {
    switch (k) {
        case kChest: return g_cfg.chestStrength;
        case kGlutes: return g_cfg.gluteStrength;
        case kThighs: return g_cfg.thighStrength;
        default: return g_cfg.bellyStrength;
    }
}
bool AnyOn() { return g_cfg.chestJiggle || g_cfg.gluteJiggle || g_cfg.thighJiggle || g_cfg.bellyJiggle; }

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
    ReadTest();
    if (s == 0 && vb && AnyOn() && (stride == 48 || stride == 64)) {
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
    if (!AnyOn() || !c->skeleton || !root) return;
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
                LOG("chest: controller %p is %s, %s: nodes %d/%d, centre %.3f %.3f %.3f r %.3f, filter %d %.3f, faces %sy",
                    static_cast<void*>(c), prof.name, kAreaName[k], a.anchor[0], a.anchor[1], a.c[0][0], a.c[0][1], a.c[0][2],
                    a.radius, static_cast<int>(a.filter), a.filterVal, a.front > 0 ? "+" : "-");
            else
                LOG("chest: %s: no usable bones for the %s", prof.name, kAreaName[k]);
        }
    }
    LeaveCriticalSection(&g_lock);
    bool anyArea = false;
    for (int k = 0; k < kAreas; ++k) anyArea |= s.par.a[k].ok;
    if (!anyArea) return;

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

    // in the air (jump, double jump, fall, the jump's crouch) the torso's sharp take-off and turns made
    // the springs lag far, and a lag mapped into the body read as the chest sinking in (Nicole): less
    // reach there, and almost nothing inward
    bool air = false;
    {
        const char* hp = *reinterpret_cast<const char* const volatile*>(addr::g_pHarry);
        const int st = hp ? *reinterpret_cast<const volatile int16_t*>(hp + 0x3DC) : -1;
        air = st == 9 || st == 11 || st == 26 || st == 27 || st == 28;
    }
    float off[kAreas][2][3] = {};
    for (int k = 0; k < kAreas; ++k) {
        const Area& ar = s.par.a[k];
        if (!ar.ok || !AreaOn(k)) {
            s.init[k] = false;  // re-seat the springs when switched back on
            continue;
        }
        // springs tuned on Nicole; reach scales with body size (radius / reference radius)
        const Tune& tu = kTune[k];
        const float scale = ar.radius / tu.refRadius;
        const float stiffness = tu.stiffness, damping = tu.damping;
        const float gravity = tu.gravity * scale, maxOff = tu.maxOff * AreaStrength(k) * scale * (air ? 0.5f : 1.0f);
        for (int side = 0; side < (ar.single ? 1 : 2); ++side) {
            const float* m = c->world[ar.anchor[side]].m;
            const float* bind = ar.c[side];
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
            for (int a = 0; a < 3; ++a) {
                const float* row = m + a * 4;
                const float l2 = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
                off[k][side][a] = l2 > 1e-6f ? tu.axis[a] * (row[0] * d[0] + row[1] * d[1] + row[2] * d[2]) / l2 : 0.0f;
            }
            // never far into the body: a lag pointing inward (the torso lunging forward for the chest
            // and belly, back for the glutes) pushed the front vertices behind the ones next to them
            // and the surface folded through itself. Inward is limited to a quarter of the reach,
            // softly, outward stays free.
            {
                const float in = (air ? 0.06f : 0.25f) * maxOff;
                float& y = off[k][side][1];
                const bool frontArea = ar.filter == kFront;
                const bool backArea = ar.filter == kBack;
                // front surface: against the facing is into the body; back surface: along it
                const float inward = frontArea ? -ar.front : backArea ? ar.front : 0.0f;
                if (inward != 0.0f && y * inward > 0) y = inward * in * std::tanh(y * inward / in);
            }
        }
        s.init[k] = true;
    }
    EnterCriticalSection(&g_lock);
    std::memcpy(s.off, off, sizeof(off));
    ++s.seq;
    LeaveCriticalSection(&g_lock);
}

void OnDevice(IDirect3DDevice9* dev) {
    if (oSSS) {
        g_dev = dev;  // a later device: hooks are on the shared vtable already
        return;
    }
    g_dev = dev;
    InitializeCriticalSection(&g_lock);
    patch::DeviceHook(dev, 94, reinterpret_cast<void*>(&VSC_H), &oVSC);
    patch::DeviceHook(dev, 100, reinterpret_cast<void*>(&SSS_H), &oSSS);
    LOG("chest: hooked (chest %s, glutes %s, thighs %s, belly %s)", g_cfg.chestJiggle ? "on" : "off",
        g_cfg.gluteJiggle ? "on" : "off", g_cfg.thighJiggle ? "on" : "off", g_cfg.bellyJiggle ? "on" : "off");
}

void OnPresent() {}

}  // namespace chest
