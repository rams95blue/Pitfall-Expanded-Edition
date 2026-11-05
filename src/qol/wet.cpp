// 0.62 [Graphics] WetHarry: after swimming Harry is wet for a while. Water drips off him (drops falling from his
// head, arms, hands, backpack, legs and feet, fewer as he dries; one landing on hi-res water makes a small
// ripple there, water.cpp QueueDrip) and his lighting is darker and deeper (icecube.cpp HarryLighting calls
// Shade), drying over [Graphics] WetDryTime seconds.
//
// The game has drip particles (animevent_piranha_watersplash_jump_drip, pf_water_droplets, pf_canteen_drip),
// but each level preloads only the particle types it uses and most have none of them, so the drops are drawn
// here: small streaks, camera-facing along their fall, in the 3D view with the scene's depth (ssao.cpp calls
// Draw where it draws the test map's runway, before the AO and the post effects).
#include <d3d9.h>
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "ssao_shaders_bin.h"

#include <vector>

namespace headlook { int Body(float (*out)[3]); }
namespace gametex { bool Load(const char* name, std::vector<uint32_t>& px, UINT& w, UINT& h); }
namespace ssao { bool TorchInHand(); }
namespace textures { uint32_t HashOf(const void* tex); }
namespace water {
bool SurfaceAt(float x, float y, float* z);
void QueueDrip(float x, float y, float amp);
}  // namespace water

namespace wet {
namespace {

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

// Harry's water states: swimming, swim hit, submerged, the underwater levels' swim
bool InWater(int st) { return st == 54 || st == 33 || st == 89 || st == 111; }
int HarryState() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return -1;
    return *reinterpret_cast<const int16_t*>(h + 0x3DC);
}

volatile float g_light = 0.8f;     // how bright Harry is lit (the drops follow it)

struct Drop {
    float p[3], v[3];
    float floor, size;
    bool alive;
};
constexpr int kMax = 320;
Drop g_drops[kMax];
float g_prev[16][3];
int g_prevN = 0;
double g_lastT = 0, g_spawnAcc = 0;
uint32_t g_rng = 0x12345678;
float Rnd() {  // 0..1
    g_rng = g_rng * 1664525u + 1013904223u;
    return static_cast<float>((g_rng >> 8) & 0xFFFF) / 65535.0f;
}

// 0.62.2: the drops can use the game's own water droplet (particle_water) and land in the game's rain splash
// (0_jm_rain splasha..d, four frames side by side in one texture), both read from its textures.arc at start
// ([Graphics] WetDropStyle 1, the default; 0 = the Expanded Edition's bead)
struct Splash {
    float p[3];
    double t0;
    float size;
};
constexpr int kMaxSplash = 96;
Splash g_splash[kMaxSplash];
int g_splashNext = 0;
constexpr double kSplashLife = 0.24;
volatile LONG g_artState = 0;  // 0 not asked, 1 loading, 2 done
std::vector<uint32_t> g_dropPx, g_splashPx;
UINT g_dropW = 0, g_dropH = 0, g_splashW = 0, g_splashH = 0;
DWORD WINAPI LoadArt(void*) {
    UINT w = 0, h = 0;
    if (!gametex::Load("particle_water", g_dropPx, g_dropW, g_dropH)) g_dropPx.clear();
    static const char* const kFrames[4] = {"0_jm_rain splasha", "0_jm_rain splashb", "0_jm_rain splashc", "0_jm_rain splashd"};
    std::vector<uint32_t> f[4];
    bool ok = true;
    for (int i = 0; i < 4 && ok; ++i) ok = gametex::Load(kFrames[i], f[i], w, h) && w == 16 && h == 16;
    if (ok) {
        g_splashW = 64, g_splashH = 16;
        g_splashPx.assign(64 * 16, 0);
        for (int i = 0; i < 4; ++i)
            for (int y = 0; y < 16; ++y) std::memcpy(&g_splashPx[y * 64 + i * 16], &f[i][y * 16], 16 * 4);
    }
    InterlockedExchange(&g_artState, 2);
    return 0;
}
IDirect3DTexture9* Upload(IDirect3DDevice9* d, const std::vector<uint32_t>& px, UINT w, UINT h) {
    if (px.empty() || !w || !h) return nullptr;
    IDirect3DTexture9* t = nullptr;
    if (FAILED(d->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr)) || !t) return nullptr;
    D3DLOCKED_RECT lr;
    if (FAILED(t->LockRect(0, &lr, nullptr, 0))) {
        t->Release();
        return nullptr;
    }
    for (UINT y = 0; y < h; ++y) std::memcpy(static_cast<uint8_t*>(lr.pBits) + y * lr.Pitch, &px[y * w], w * 4);
    t->UnlockRect(0);
    return t;
}
IDirect3DTexture9 *g_gameDrop = nullptr, *g_gameSplash = nullptr;
IDirect3DDevice9* g_artDev = nullptr;
void GameArt(IDirect3DDevice9* d) {
    if (InterlockedCompareExchange(&g_artState, 1, 0) == 0) {
        HANDLE t = CreateThread(nullptr, 0, LoadArt, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else g_artState = 2;
    }
    if (g_artState != 2 || g_artDev == d) return;
    g_artDev = d;
    g_gameDrop = Upload(d, g_dropPx, g_dropW, g_dropH);
    g_gameSplash = Upload(d, g_splashPx, g_splashW, g_splashH);
    LOG("wet: the game's droplet %s, its rain splash %s", g_gameDrop ? "loaded" : "NOT found (the Expanded Edition's drop is used)",
        g_gameSplash ? "loaded" : "NOT found (no splashes)");
}

IDirect3DTexture9* g_tex = nullptr;
IDirect3DDevice9* g_texDev = nullptr;
// a drop: a soft-edged bead, brighter towards one side (the light's glint)
bool MakeTexture(IDirect3DDevice9* d) {
    if (g_tex && g_texDev == d) return true;
    g_tex = nullptr, g_texDev = d;
    if (FAILED(d->CreateTexture(32, 32, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_tex, nullptr)) || !g_tex) return false;
    D3DLOCKED_RECT lr;
    if (FAILED(g_tex->LockRect(0, &lr, nullptr, 0))) return false;
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x) {
            const float u = (x + 0.5f) / 16.0f - 1.0f, v = (y + 0.5f) / 16.0f - 1.0f;
            const float r = std::sqrt(u * u + v * v);
            float a = r >= 1 ? 0.0f : 1.0f - r * r;
            a = a * (0.55f + 0.45f * (r > 0.6f ? 1.0f : r / 0.6f));  // the rim a little stronger than the middle
            const float gu = u + 0.35f, gv = v + 0.45f;
            const float glint = std::exp(-(gu * gu + gv * gv) * 18.0f);
            const float c = 0.72f + 0.28f * glint;
            const float al = a * 0.85f + glint * 0.5f * (r < 1 ? 1.0f : 0.0f);
            auto B = [](float f) { return static_cast<uint32_t>((f < 0 ? 0 : f > 1 ? 1 : f) * 255.0f + 0.5f); };
            reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(lr.pBits) + y * lr.Pitch)[x] =
                (B(al) << 24) | (B(c * 0.92f) << 16) | (B(c * 0.97f) << 8) | B(c);
        }
    g_tex->UnlockRect(0);
    return true;
}

}  // namespace

// how wet Harry is, 0..1: 1 in the water, then drying over WetDryTime, or WetTorchDryTime while he holds the
// torch out (0.62.3: the level falls at the rate of the moment, so pulling the torch out halfway dries the rest
// fast). Any thread; the level is stepped under a lock.
CRITICAL_SECTION g_wetCs;
volatile LONG g_wetCsInit = 0;
double g_wetT = 0;
float g_wetLevel = 0;
float Wetness() {
    if (!g_cfg.wetHarry) return 0;
    if (InterlockedCompareExchange(&g_wetCsInit, 1, 0) == 0) InitializeCriticalSection(&g_wetCs), g_wetCsInit = 2;
    while (g_wetCsInit != 2) Sleep(0);
    const int st = HarryState();
    const double now = Now();
    EnterCriticalSection(&g_wetCs);
    if (st < 0) {
        g_wetLevel = 0;
    } else if (InWater(st)) {
        g_wetLevel = 1;
    } else if (g_wetLevel > 0 && now > g_wetT) {
        const float dry = ssao::TorchInHand() ? (g_cfg.wetTorchDryTime < 0.5f ? 0.5f : g_cfg.wetTorchDryTime)
                                              : (g_cfg.wetDryTime < 1 ? 1.0f : g_cfg.wetDryTime);
        const double dt = now - g_wetT < 0.25 ? now - g_wetT : 0.25;
        g_wetLevel -= static_cast<float>(dt / dry);
        if (g_wetLevel < 0) g_wetLevel = 0;
    }
    g_wetT = now;
    const float k = g_wetLevel;
    LeaveCriticalSection(&g_wetCs);
    return k * k * (3 - 2 * k);  // eases out at both ends
}

volatile float g_wetNow = 0;  // the game thread's last Wetness(), for the render thread's draw hook
// Harry's lighting result (icecube.cpp: ambient r[0..2], light 1 r[4..6], light 2 r[12..14], averaged r[20..22])
// made darker and deeper while he is wet: a wet surface loses its diffuse, matte brightness, the ambient most
void Shade(float* r) {
    g_light = (r[0] + r[1] + r[2] + r[4] + r[5] + r[6]) / 3.0f;
    const float k = Wetness();
    g_wetNow = k;
    if (k <= 0) return;
    g_wetNow = k;
    // a little darker and cooler all over; the outfit's darkening and the skin's sheen are the wet pass's (below)
    static const float kTint[3] = {0.95f, 0.98f, 1.0f};
    const float amb = 1.0f - 0.20f * k, dir = 1.0f - 0.08f * k;
    for (int i = 0; i < 3; ++i) {
        const float t = 1.0f + k * (kTint[i] - 1.0f);
        r[i] *= amb * t, r[4 + i] *= dir * t, r[12 + i] *= dir * t, r[20 + i] *= dir * t;
    }
    static bool logged = false;
    if (!logged) logged = true, LOG("wet: Harry is wet (lighting darkened, drops falling)");
}

bool Visible() {
    if (!g_cfg.wetHarry) return false;
    for (const Drop& d : g_drops)
        if (d.alive) return true;
    return Wetness() > 0.02f && !InWater(HarryState());
}

// render thread, in the 3D view (view, proj: the game's matrices as uploaded, rows in the constants)
void Draw(IDirect3DDevice9* d, const float* view, const float* proj) {
    const double now = Now();
    float dt = g_lastT > 0 ? static_cast<float>(now - g_lastT) : 0.0f;
    g_lastT = now;
    if (dt > 0.1f) dt = 0.1f;
    if (!g_cfg.wetHarry) {
        for (Drop& dr : g_drops) dr.alive = false;
        return;
    }
    // new drops, from the body points (their motion carried a little)
    float body[16][3];
    const int n = headlook::Body(body);
    const float wetK = Wetness();
    const int st = HarryState();
    if (n > 0 && wetK > 0.01f && !InWater(st) && dt > 0) {
        float vel[16][3] = {};
        if (g_prevN == n)
            for (int i = 0; i < n; ++i)
                for (int k = 0; k < 3; ++k) {
                    const float v = (body[i][k] - g_prev[i][k]) / dt;
                    vel[i][k] = v > 40 ? 40 : v < -40 ? -40 : v;
                }
        std::memcpy(g_prev, body, sizeof(float) * 3 * static_cast<size_t>(n));
        g_prevN = n;
        float floorZ = body[0][2];
        for (int i = 0; i < n; ++i) floorZ = body[i][2] < floorZ ? body[i][2] : floorZ;
        floorZ -= 0.45f;  // the lowest joint is an ankle: the ground is a little under it
        const uintptr_t hp = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
        if (hp > 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(hp + 0x870), 12)) {
            const float fz = *reinterpret_cast<const float*>(hp + 0x878);  // where his feet stand
            if (std::isfinite(fz) && std::fabs(fz - floorZ) < 1.5f) floorZ = fz + 0.02f;
        }
        g_spawnAcc += dt * 45.0 * std::pow(wetK, 1.6);  // drops a second
        int budget = 12;
        while (g_spawnAcc >= 1.0 && budget-- > 0) {
            g_spawnAcc -= 1.0;
            Drop* fr = nullptr;
            for (Drop& dr : g_drops)
                if (!dr.alive) {
                    fr = &dr;
                    break;
                }
            if (!fr) break;
            const int i = static_cast<int>(Rnd() * n) % n;
            fr->p[0] = body[i][0] + (Rnd() - 0.5f) * 0.5f;
            fr->p[1] = body[i][1] + (Rnd() - 0.5f) * 0.5f;
            fr->p[2] = body[i][2] - Rnd() * 0.15f;
            for (int k = 0; k < 3; ++k) fr->v[k] = vel[i][k] * 0.55f;
            fr->v[0] += (Rnd() - 0.5f) * 0.6f, fr->v[1] += (Rnd() - 0.5f) * 0.6f;
            fr->floor = floorZ;
            fr->size = 0.045f + Rnd() * 0.04f;
            fr->alive = true;
        }
        if (g_spawnAcc > 4) g_spawnAcc = 4;
    } else {
        g_prevN = 0;
    }
    // fall: about 1 unit = 0.3 m, so 9.8 m/s2 is 32 units/s2
    int alive = 0;
    for (Drop& dr : g_drops) {
        if (!dr.alive) continue;
        dr.v[2] -= 32.0f * dt;
        const float z0 = dr.p[2];
        for (int k = 0; k < 3; ++k) dr.p[k] += dr.v[k] * dt;
        float surf = 0;
        if (water::SurfaceAt(dr.p[0], dr.p[1], &surf) && z0 >= surf && dr.p[2] < surf) {
            water::QueueDrip(dr.p[0], dr.p[1], 0.05f + dr.size);
            dr.alive = false;
        } else if (dr.p[2] < dr.floor || dr.p[2] < z0 - 50) {
            dr.alive = false;
            const bool airborne = st == 9 || st == 10 || st == 11 || st == 27 || st == 90;  // (jumping: no ground under the drop)
            if (!airborne && dr.p[2] > z0 - 50) {
                Splash& sp = g_splash[g_splashNext++ % kMaxSplash];
                sp.p[0] = dr.p[0], sp.p[1] = dr.p[1], sp.p[2] = dr.floor, sp.t0 = now, sp.size = 0.18f + dr.size * 2.5f;
            }
        }
        if (dr.alive) ++alive;
    }
    {
        static double nextLog = 0;
        if (wetK > 0 && now > nextLog) {
            nextLog = now + 5;
            static int logs = 0;
            if (logs++ < 6) LOG("wet: wetness %.2f, %d body points, %d drops falling%s", wetK, n, alive, view ? "" : " (no view matrix: not drawn)");
        }
    }
    int splashes = 0;
    for (const Splash& sp : g_splash)
        if (sp.t0 > 0 && now - sp.t0 < kSplashLife) ++splashes;
    if ((!alive && !splashes) || !d || !view || !proj || !MakeTexture(d)) return;
    GameArt(d);
    const bool gameStyle = g_cfg.wetDropStyle == 1 && g_gameDrop;

    // camera position and the screen's axes, world space, from the view matrix (rows: right, up, back)
    const float right[3] = {view[0], view[1], view[2]};
    const float back[3] = {view[8], view[9], view[10]};
    struct DV {
        float p[3];
        DWORD c;
        float uv[2];
    };
    static DV verts[kMax * 6 + kMaxSplash * 6];
    int nv = 0;
    float lit = g_light * 0.9f + 0.25f;
    lit = lit < 0.3f ? 0.3f : lit > 1.1f ? 1.1f : lit;
    const DWORD col = (static_cast<DWORD>(150) << 24) | (static_cast<DWORD>(200 * lit > 255 ? 255 : 200 * lit) << 16) |
                      (static_cast<DWORD>(215 * lit > 255 ? 255 : 215 * lit) << 8) | static_cast<DWORD>(235 * lit > 255 ? 255 : 235 * lit);
    for (const Drop& dr : g_drops) {
        if (!dr.alive) continue;
        // along the fall (a streak when fast), across it facing the camera
        float a[3] = {dr.v[0], dr.v[1], dr.v[2]};
        const float sp = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        if (sp > 0.01f)
            for (float& x : a) x /= sp;
        else
            a[0] = 0, a[1] = 0, a[2] = -1;
        float s[3] = {a[1] * back[2] - a[2] * back[1], a[2] * back[0] - a[0] * back[2], a[0] * back[1] - a[1] * back[0]};
        float sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        if (sl < 1e-3f) {
            std::memcpy(s, right, sizeof(s));
            sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
            if (sl < 1e-3f) continue;
        }
        // the game's droplet is a round sprite with some margin: bigger, and only a little stretched by the fall
        const float sz = gameStyle ? dr.size * 2.2f : dr.size;
        const float w = sz / sl, len = gameStyle ? sz + sp * 0.004f : sz + sp * 0.012f;
        float c0[3], c1[3];
        for (int k = 0; k < 3; ++k) c0[k] = dr.p[k] - a[k] * len, c1[k] = dr.p[k] + a[k] * sz;
        const float vt = gameStyle ? 1.0f : 0.0f, vb = 1.0f - vt;  // (the game's droplet: its round end leads)
        const DV q[4] = {{{c0[0] - s[0] * w, c0[1] - s[1] * w, c0[2] - s[2] * w}, col, {0, vt}},
                         {{c0[0] + s[0] * w, c0[1] + s[1] * w, c0[2] + s[2] * w}, col, {1, vt}},
                         {{c1[0] + s[0] * w, c1[1] + s[1] * w, c1[2] + s[2] * w}, col, {1, vb}},
                         {{c1[0] - s[0] * w, c1[1] - s[1] * w, c1[2] - s[2] * w}, col, {0, vb}}};
        verts[nv++] = q[0], verts[nv++] = q[1], verts[nv++] = q[2];
        verts[nv++] = q[0], verts[nv++] = q[2], verts[nv++] = q[3];
    }
    const int nDrop = nv;
    // the splashes: four frames over their short life, lying on the ground (0.62.2 stood them up facing the
    // camera, and the ones landing in front of Harry's feet were drawn over his boots), turned with the camera
    if (g_gameSplash) {
        float ax[2] = {right[0], right[1]};
        const float al = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1]);
        if (al > 1e-3f) ax[0] /= al, ax[1] /= al;
        else ax[0] = 1, ax[1] = 0;
        const float ay[2] = {-ax[1], ax[0]};
        for (const Splash& sp : g_splash) {
            if (sp.t0 <= 0 || now - sp.t0 >= kSplashLife || al <= 1e-3f) continue;
            const int fr = static_cast<int>((now - sp.t0) / kSplashLife * 4) & 3;
            const float u0 = fr * 0.25f, u1 = u0 + 0.25f, hw = sp.size * 0.5f, z = sp.p[2] + 0.03f;
            const float* o = sp.p;
            const DV q[4] = {{{o[0] - ax[0] * hw - ay[0] * hw, o[1] - ax[1] * hw - ay[1] * hw, z}, col, {u0, 1}},
                             {{o[0] + ax[0] * hw - ay[0] * hw, o[1] + ax[1] * hw - ay[1] * hw, z}, col, {u1, 1}},
                             {{o[0] + ax[0] * hw + ay[0] * hw, o[1] + ax[1] * hw + ay[1] * hw, z}, col, {u1, 0}},
                             {{o[0] - ax[0] * hw + ay[0] * hw, o[1] - ax[1] * hw + ay[1] * hw, z}, col, {u0, 0}}};
            if (nv + 6 > kMax * 6 + kMaxSplash * 6) break;
            verts[nv++] = q[0], verts[nv++] = q[1], verts[nv++] = q[2];
            verts[nv++] = q[0], verts[nv++] = q[2], verts[nv++] = q[3];
        }
    }
    if (!nv) return;

    D3DMATRIX v, p, id = {}, ov, op, ow;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) v.m[r][c] = view[c * 4 + r], p.m[r][c] = proj[c * 4 + r];
    id._11 = id._22 = id._33 = id._44 = 1.0f;
    d->GetTransform(D3DTS_VIEW, &ov);
    d->GetTransform(D3DTS_PROJECTION, &op);
    d->GetTransform(D3DTS_WORLD, &ow);
    static const D3DRENDERSTATETYPE kRs[] = {D3DRS_LIGHTING, D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_CULLMODE,
                                             D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_ALPHATESTENABLE,
                                             D3DRS_FOGENABLE, D3DRS_STENCILENABLE, D3DRS_COLORWRITEENABLE,
                                             D3DRS_BLENDOP, D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_SRGBWRITEENABLE};
    constexpr int kNRs = sizeof(kRs) / sizeof(kRs[0]);
    static const D3DTEXTURESTAGESTATETYPE kTs[] = {D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP,
                                                   D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS};
    constexpr int kNTs = sizeof(kTs) / sizeof(kTs[0]);
    static const D3DSAMPLERSTATETYPE kSs[] = {D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER,
                                              D3DSAMP_SRGBTEXTURE};
    constexpr int kNSs = sizeof(kSs) / sizeof(kSs[0]);
    DWORD rs[kNRs], ts[kNTs], ss[kNSs], ts1 = 0, fvf = 0;
    for (int i = 0; i < kNRs; ++i) d->GetRenderState(kRs[i], &rs[i]);
    for (int i = 0; i < kNTs; ++i) d->GetTextureStageState(0, kTs[i], &ts[i]);
    for (int i = 0; i < kNSs; ++i) d->GetSamplerState(0, kSs[i], &ss[i]);
    d->GetTextureStageState(1, D3DTSS_COLOROP, &ts1);
    d->GetFVF(&fvf);
    IDirect3DVertexDeclaration9* decl = nullptr;
    d->GetVertexDeclaration(&decl);
    IDirect3DVertexShader9* ovs = nullptr;
    IDirect3DPixelShader9* ops = nullptr;
    IDirect3DBaseTexture9* otex = nullptr;
    d->GetVertexShader(&ovs);
    d->GetPixelShader(&ops);
    d->GetTexture(0, &otex);
    d->SetTransform(D3DTS_WORLD, &id);
    d->SetTransform(D3DTS_VIEW, &v);
    d->SetTransform(D3DTS_PROJECTION, &p);
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    d->SetRenderState(D3DRS_LIGHTING, FALSE);
    d->SetRenderState(D3DRS_ZENABLE, TRUE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);  // (the game's shadows leave REVSUBTRACT: the drops came out black)
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    d->SetTexture(0, g_tex);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, 0);
    if (nDrop) {
        d->SetTexture(0, gameStyle ? g_gameDrop : g_tex);
        d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(nDrop / 3), verts, sizeof(DV));
    }
    if (nv > nDrop) {
        d->SetTexture(0, g_gameSplash);
        d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>((nv - nDrop) / 3), verts + nDrop, sizeof(DV));
    }
    for (int i = 0; i < kNRs; ++i) d->SetRenderState(kRs[i], rs[i]);
    for (int i = 0; i < kNTs; ++i) d->SetTextureStageState(0, kTs[i], ts[i]);
    for (int i = 0; i < kNSs; ++i) d->SetSamplerState(0, kSs[i], ss[i]);
    d->SetTextureStageState(1, D3DTSS_COLOROP, ts1);
    if (decl) d->SetVertexDeclaration(decl), decl->Release();
    else d->SetFVF(fvf);
    d->SetVertexShader(ovs);
    d->SetPixelShader(ops);
    d->SetTexture(0, otex);
    if (ovs) ovs->Release();
    if (ops) ops->Release();
    if (otex) otex->Release();
    d->SetTransform(D3DTS_WORLD, &ow);
    d->SetTransform(D3DTS_VIEW, &ov);
    d->SetTransform(D3DTS_PROJECTION, &op);
    static int logged = 0;
    if (logged++ == 0) LOG("wet: drops drawn (%d falling)", alive);
}

// ---- 0.62.3: the wet pass. While Harry is wet each of his draws is made a second time with ssao_shaders.h's
// kWetPS, depth EQUAL (only his own pixels), blended dst * alpha + rgb: the outfit darker and deeper, the skin (told
// apart by its colour in the texture, as his textures carry skin and clothes side by side) less so and with a
// sheen where the light on it is strongest. Harry's draws are known by their texture (the content hashes of his
// textures, as the texture dump / export names them).
namespace {
using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
DIP_t oDIP = nullptr;
IDirect3DPixelShader9* g_wetPS = nullptr;
IDirect3DDevice9* g_wetDev = nullptr;
bool HarryTexture(uint32_t h) {
    switch (h) {
        case 0x998F4E61:  // harrybody
        case 0x3EB87382:  // harrybodyparts
        case 0x9F474BC5:  // harrybodyparts_snow
        case 0x747078D4:  // harryhead
        case 0x40D16960:  // harryface_pack
        case 0x53E16BBC:  // harry_boots_pack
        case 0x95D07E19:  // harrybkpack
        case 0xCB62FE92:  // harry_face_clean
        case 0xC7C28467:  // harry_face_ruff
        case 0xED9DAD70:  // harry_whiphat
            return true;
        default:
            return false;
    }
}
template <class F>
void WetPass(IDirect3DDevice9* d, F draw) {
    const float k = g_wetNow;
    if (k < 0.01f || !g_cfg.wetHarry || g_cfg.wetSkin <= 0) return;
    IDirect3DBaseTexture9* tex = nullptr;
    d->GetTexture(0, &tex);
    const uint32_t h = textures::HashOf(tex);
    if (tex) tex->Release();
    if (!HarryTexture(h)) return;
    IDirect3DVertexShader9* vs = nullptr;
    d->GetVertexShader(&vs);
    if (!vs) return;  // (fixed function: no vertex shader outputs to pair a ps_2_0 with)
    vs->Release();
    if (d != g_wetDev) {
        g_wetDev = d, g_wetPS = nullptr;
        const bool ok = SUCCEEDED(d->CreatePixelShader(reinterpret_cast<const DWORD*>(ssao::kWetPS_bin), &g_wetPS));
        LOG("wet: wet look shader %s", ok ? "made" : "NOT made");
    }
    if (!g_wetPS) return;
    static const D3DRENDERSTATETYPE kRs[] = {D3DRS_ZFUNC, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP,
                                             D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_FOGENABLE, D3DRS_COLORWRITEENABLE,
                                             D3DRS_SRGBWRITEENABLE};
    constexpr int kN = sizeof(kRs) / sizeof(kRs[0]);
    DWORD rs[kN];
    for (int i = 0; i < kN; ++i) d->GetRenderState(kRs[i], &rs[i]);
    IDirect3DPixelShader9* ps = nullptr;
    d->GetPixelShader(&ps);
    float c0[4] = {};
    d->GetPixelShaderConstantF(0, c0, 1);
    const float s = g_cfg.wetSkin > 2 ? 2.0f : g_cfg.wetSkin;
    const float w[4] = {k, 1.0f - 0.45f * s, 1.0f - 0.10f * s, 0.30f * s};  // wetness, outfit, skin, sheen
    d->SetPixelShader(g_wetPS);
    d->SetPixelShaderConstantF(0, w, 1);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_EQUAL);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    draw();
    for (int i = 0; i < kN; ++i) d->SetRenderState(kRs[i], rs[i]);
    d->SetPixelShaderConstantF(0, c0, 1);
    d->SetPixelShader(ps);
    if (ps) ps->Release();
    static int logged = 0;
    if (logged++ == 0) LOG("wet: wet look drawn on Harry (texture %08X)", static_cast<unsigned>(h));
}
HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT base, UINT mn, UINT nv, UINT start, UINT cnt) {
    const HRESULT hr = oDIP(d, t, base, mn, nv, start, cnt);
    WetPass(d, [&] { oDIP(d, t, base, mn, nv, start, cnt); });
    return hr;
}
using DP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
DP_t oDP = nullptr;
HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT start, UINT cnt) {
    const HRESULT hr = oDP(d, t, start, cnt);
    WetPass(d, [&] { oDP(d, t, start, cnt); });
    return hr;
}
}  // namespace
void OnDevice(IDirect3DDevice9* dev) {
    if (!dev) return;
    patch::DeviceHook(dev, 82, reinterpret_cast<void*>(&DIP_H), &oDIP);
    patch::DeviceHook(dev, 81, reinterpret_cast<void*>(&DP_H), &oDP);
}

void OnDeviceLost() {
    if (g_tex) g_tex->Release();
    g_tex = nullptr;
    g_texDev = nullptr;
}

}  // namespace wet
