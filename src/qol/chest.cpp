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
// [Jiggle] Chest=1, ChestStrength (0..3).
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
    const char* name;
    const char* signatureNode;  // skeleton must contain this node
    const char* anchorNode;     // the torso bone the chest follows
    float cx, cy, cz;           // right anchor in bind space (left is mirrored in X)
    float radius;               // falloff radius (bind units)
    float frontY;               // vertices behind this Y (towards +Y) are not moved
    bool (*active)();           // extra condition (model check)
};

bool NicoleActive() { return *reinterpret_cast<volatile uint8_t*>(0x90DA18) != 0; }

// Nicole as Harry: measured from the mesh (breast apex at x +-0.23, z 3.62-3.9, y -0.13)
const Profile kProfiles[] = {
    {"nichole_as_harry", "BackPFlapBone_1", "Bip01 Spine2", 0.23f, 0.0f, 3.75f, 0.34f, 0.12f, NicoleActive},
};

// ------------------------------------------------------------------ simulation (game thread)
struct Sim {
    anim::Controller* ctl = nullptr;
    const Profile* prof = nullptr;
    int anchor = -1;
    float q[2][3] = {}, v[2][3] = {};
    bool init = false;
    double lastT = 0;
    float tr[2][96][3] = {};  // two snapshots of the controller's matrix translations (for matching)
    int nTr = 0, cur = 0;
};
Sim g_sim;

// published to the render thread
volatile LONG g_seq = 0;
float g_offBind[2][3] = {};
volatile bool g_live = false;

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
    IDirect3DVertexBuffer9* copy = nullptr;
    std::vector<uint8_t> orig;
    std::vector<std::pair<UINT, float[2]>> verts;  // vertex index, weight per side
    UINT stride = 0;
    LONG seq = -1;
    float lastOff[2][3] = {};
};
std::unordered_map<IDirect3DVertexBuffer9*, Strip> g_strips;
CRITICAL_SECTION g_lock;

bool PaletteIsOurs() {
    if (!g_live || !g_palN) return false;
    EnterCriticalSection(&g_lock);
    bool ok = false;
    for (int s = 0; s < 2 && !ok; ++s)
        for (int i = 0; i < g_sim.nTr && !ok; ++i) {
            const float* t = g_sim.tr[s][i];
            ok = std::fabs(t[0] - g_palT[0][0]) < 1e-3f && std::fabs(t[1] - g_palT[0][1]) < 1e-3f && std::fabs(t[2] - g_palT[0][2]) < 1e-3f;
        }
    LeaveCriticalSection(&g_lock);
    return ok;
}

void Classify(IDirect3DVertexBuffer9* vb, UINT stride, Strip& st) {
    const Profile* p = g_sim.prof;
    D3DVERTEXBUFFER_DESC d;
    if (!p || FAILED(vb->GetDesc(&d)) || stride < 12) return;
    void* data = nullptr;
    if (FAILED(vb->Lock(0, 0, &data, D3DLOCK_READONLY))) return;
    st.orig.assign(static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + d.Size);
    vb->Unlock();
    st.stride = stride;
    const UINT n = d.Size / stride;
    for (UINT i = 0; i < n; ++i) {
        const float* v = reinterpret_cast<const float*>(st.orig.data() + i * stride);
        float w[2] = {0, 0};
        const float front = (p->frontY - v[1]) / 0.2f;
        if (front <= 0.0f) continue;
        for (int s = 0; s < 2; ++s) {
            const float cx = s ? -p->cx : p->cx;
            const float dx = v[0] - cx, dy = v[1] - p->cy, dz = v[2] - p->cz;
            const float r2 = (dx * dx + dy * dy + dz * dz) / (p->radius * p->radius);
            if (r2 < 1.0f) w[s] = (1.0f - r2) * (1.0f - r2) * (front > 1.0f ? 1.0f : front);
        }
        if (w[0] > 0.01f || w[1] > 0.01f) {
            st.verts.emplace_back();
            st.verts.back().first = i;
            st.verts.back().second[0] = w[0];
            st.verts.back().second[1] = w[1];
        }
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
    LOG("chest: strip %p (%u vertices, %u moved) for %s", static_cast<void*>(vb), n, static_cast<unsigned>(st.verts.size()), p->name);
}

void Update(Strip& st) {
    const LONG seq = g_seq;
    if (st.seq == seq) return;
    st.seq = seq;
    float off[2][3];
    std::memcpy(off, g_offBind, sizeof(off));
    void* data = nullptr;
    if (FAILED(st.copy->Lock(0, 0, &data, D3DLOCK_DISCARD))) return;
    std::memcpy(data, st.orig.data(), st.orig.size());
    for (const auto& e : st.verts) {
        float* v = reinterpret_cast<float*>(static_cast<uint8_t*>(data) + e.first * st.stride);
        for (int a = 0; a < 3; ++a) v[a] += e.second[0] * off[0][a] + e.second[1] * off[1][a];
    }
    st.copy->Unlock();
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
    if (s == 0 && vb && g_cfg.chestJiggle && (stride == 48 || stride == 64)) {
        auto it = g_strips.find(vb);
        if (it == g_strips.end() && PaletteIsOurs()) {
            Strip& st = g_strips[vb];
            Classify(vb, stride, st);
            it = g_strips.find(vb);
        }
        if (it != g_strips.end() && it->second.chest && g_live) {
            Update(it->second);
            vb = it->second.copy;
        }
    }
    return oSSS(d, s, vb, off, stride);
}

}  // namespace

// Game thread, after every ComputeMatrices (from anim::PostCompute).
void OnCompute(anim::Controller* c, const float* root) {
    if (!g_cfg.chestJiggle || !c->skeleton || !root) return;
    const float rt = std::sqrt(root[12] * root[12] + root[13] * root[13] + root[14] * root[14]);
    if (rt <= 5.0f) return;  // model-space pass; the drawn palette comes from the world pass
    Sim& s = g_sim;
    if (s.ctl != c) {
        // is this controller one of ours?
        for (const Profile& p : kProfiles) {
            if (!p.active() || anim::FindNode(c, p.signatureNode) < 0) continue;
            const int a = anim::FindNode(c, p.anchorNode);
            if (a < 0) continue;
            if (s.ctl && s.init && Now() - s.lastT < 0.5) return;  // the current one is still alive
            EnterCriticalSection(&g_lock);
            s = Sim();
            LeaveCriticalSection(&g_lock);
            s.ctl = c;
            s.prof = &p;
            s.anchor = a;
            LOG("chest: controller %p uses profile %s (anchor node %d)", static_cast<void*>(c), p.name, a);
            break;
        }
        if (s.ctl != c) return;
    }
    if (!s.prof->active()) {
        g_live = false;
        return;
    }
    const double now = Now();
    float dt = s.lastT > 0 ? static_cast<float>(now - s.lastT) : 0.0f;
    if (s.lastT > 0 && dt < 0.004f) return;  // one step per frame (shadow/reflection passes)
    s.lastT = now;
    if (dt > 0.05f) dt = 0.05f;

    EnterCriticalSection(&g_lock);
    s.cur ^= 1;
    s.nTr = c->skeleton->count < 96 ? c->skeleton->count : 96;
    for (int i = 0; i < s.nTr; ++i) std::memcpy(s.tr[s.cur][i], &c->world[i].m[12], 12);
    LeaveCriticalSection(&g_lock);

    const float* m = c->world[s.anchor].m;
    const float strength = g_cfg.chestStrength;
    const float stiffness = 160.0f, damping = 6.5f, gravity = 3.0f, maxOff = 0.09f * strength;
    float off[2][3];
    for (int side = 0; side < 2; ++side) {
        const float bind[3] = {side ? -s.prof->cx : s.prof->cx, s.prof->cy, s.prof->cz};
        float p[3];
        Xform(m, bind, p);
        float* q = s.q[side];
        float* v = s.v[side];
        if (!s.init || dt <= 0) {
            std::memcpy(q, p, 12);
            std::memset(v, 0, 12);
        } else {
            const int steps = 4;
            const float h = dt / steps;
            for (int it = 0; it < steps; ++it)
                for (int a = 0; a < 3; ++a) {
                    float acc = stiffness * (p[a] - q[a]) - damping * v[a];
                    if (a == 2) acc -= gravity;  // world Z is up for characters' matrices here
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
        // world offset -> bind space (rows of the anchor matrix are the bind axes in world space).
        // Mostly vertical: side-to-side and front/back motion is damped down so the surface does
        // not sink into the torso or slide sideways.
        static const float kAxis[3] = {0.45f, 0.55f, 1.0f};
        for (int a = 0; a < 3; ++a) {
            const float* row = m + a * 4;
            const float l2 = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
            off[side][a] = l2 > 1e-6f ? kAxis[a] * (row[0] * d[0] + row[1] * d[1] + row[2] * d[2]) / l2 : 0.0f;
        }
    }
    s.init = true;
    if (g_cfg.debugInputLog) {
        static DWORD next = 0;
        if (GetTickCount() >= next) {
            next = GetTickCount() + 250;
            LOG("chest: off R %.3f %.3f %.3f L %.3f %.3f %.3f", off[0][0], off[0][1], off[0][2], off[1][0], off[1][1], off[1][2]);
        }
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
                for (int a = 0; a < 3; ++a) off[side][a] = test[a] * (a == 0 && side ? -1.0f : 1.0f);
    }
    std::memcpy(g_offBind, off, sizeof(off));
    InterlockedIncrement(&g_seq);
    g_live = strength > 0.0f;
}

void OnDevice(IDirect3DDevice9* dev) {
    if (oSSS) return;
    g_dev = dev;
    InitializeCriticalSection(&g_lock);
    oVSC = reinterpret_cast<SetVSC_t>(patch::VtableSwap(dev, 94, reinterpret_cast<void*>(&VSC_H)));
    oSSS = reinterpret_cast<SSS_t>(patch::VtableSwap(dev, 100, reinterpret_cast<void*>(&SSS_H)));
    LOG("chest: hooked (%s)", g_cfg.chestJiggle ? "on" : "off");
}

void OnPresent() {}

}  // namespace chest
