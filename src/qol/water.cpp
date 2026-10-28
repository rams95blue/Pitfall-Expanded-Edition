// Hi-res water: fix what it breaks, and a better water shader.
//
// The PC port added "Enable hi-res water" (shader model 3): a GPU wave simulation (HLSL at
// 0x8FD118) and a vertex-texture-fetch water surface (assembly at 0x8FE3D8, pixel shaders at
// 0x8FF0A8 / 0x8FF2D8, assembled at load by 0x680F08..). Turning it on sets 0x91768E, and then
// for every wave patch (EIWavePatch) the original CPU water is skipped:
//   * EIWavePatch::Update (vf11, 0x66CC30) deletes every ripple the moment it is created, so
//     ripples that move or that their creator keeps steering (by the id AddRipple returns) are gone;
//   * the same function stops advancing the texture scroll (+0x1B4/+0x1B8 by speed +0x1AC/+0x1B0),
//     so flowing water (currents) stands still;
//   * AddRipple (0x66C920) only drops a one-off splash into the GPU simulation, ignoring the
//     ripple's velocity and lifetime.
// That is what breaks the special water effects. Each patch has a "classic water" switch at
// +0x2B0 +0x1FA (getter 0x680A60, setter 0x680AA0) which the game itself uses for quicksand and the
// well. Up to 0.29 ptlefix flipped it for every patch with a flowing texture: currents kept moving
// but lost the hi-res surface and its reflection.
//
// 0.30: flowing water stays hi-res. The water texture's coordinates in the hi-res surface come
// straight from the mesh (vs_3_0 at 0x8FE3D8: o2.zw = v3.zw), so the scroll the classic path adds
// (+0x18C = -size/2 + scroll) is added in the vertex shader instead: o2.zw = v3.zw + c66.xy. The
// scroll advances here as the game's own code does it (+0x1B4 += speed / 60, wrapped to 0..1), and
// at each draw of the water shader c66 gets the scroll of the patch being drawn, recognised by the
// wave simulation texture bound to the vertex sampler (each patch has its own).
//
// The shader: the original pixel shaders mix the reflection, the water texture and a Fresnel term
// (R0 in c22) but have no highlight. The improved ones add a sun glint (Blinn-Phong on the
// simulated normal, world space, Z up) and Schlick's exponent 5 for the Fresnel term.
//
// 0.17: the glint was a bright streak across some water (a fixed sun direction, also in caves): it
// is now tighter, scaled by how bright the reflection is there, and its strength is a setting.
//
// [Game] HiResWater=1, [Graphics] WaterFix=1, WaterShader=1, WaterGlint=0.2 (0 = no glint)
#include <windows.h>
#include <d3d9.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/verbose.h"

namespace water {
namespace {

constexpr uintptr_t kHiResFlag = 0x91768E;   // set by the shader cache when hi-res water is in use
constexpr uintptr_t kUpdate = 0x66CC30;      // EIWavePatch::vf11 (update)
constexpr uintptr_t kAddRipple = 0x66C920;   // EIWavePatch::AddRipple(pos2*, vel2*, amp, life) -> id
constexpr uintptr_t kForceClassic = 0x680AA0;
constexpr int kHiRes = 0x2B0, kClassicByte = 0x1FA, kScrollSpeed = 0x1AC;

using Update_t = void(__thiscall*)(void*);
using AddRipple_t = uint32_t(__thiscall*)(void*, const float*, const float*, float, float);
using ForceClassic_t = void(__thiscall*)(void*);
Update_t oUpdate;
AddRipple_t oAddRipple;
const auto ForceClassic = reinterpret_cast<ForceClassic_t>(kForceClassic);

bool HiResOn() { return *reinterpret_cast<volatile uint8_t*>(kHiResFlag) != 0; }
bool Classic(void* patch) { return *(static_cast<uint8_t*>(patch) + kHiRes + kClassicByte) != 0; }

void MakeClassic(void* patch, const char* why) {
    ForceClassic(static_cast<uint8_t*>(patch) + kHiRes);
    static int n = 0;
    if (n++ < 40) LOG("water: patch %p uses %s: classic water for it (hi-res elsewhere)", patch, why);
}

// Ripples on hi-res water. The classic water keeps a list of ripples (0x44 bytes: +4 life, +8 amp,
// +0x14/+0x18 position, +0x1C/+0x20 velocity, +0x24 age, +0x38 id). Hi-res water drops a splash into
// its simulation and deletes the ripple at once. 0.24.1 redrew ripples created with a velocity as a
// trail of splashes, but the raft's bow wave and the eels create a still ripple and then steer it by
// its id every frame (GetRipple 0x66C8D0: position set to theirs, age reset to keep it alive): with
// the ripple gone, GetRipple returned nothing and they had no water effect at all (0.31 report).
// Now every ripple made on hi-res water gets a stand-in kept here: GetRipple hands it out when the
// game's list no longer has the id, its velocity moves it, and while it moves (or is kept alive) a
// splash is dropped along its path.
struct Shadow {
    uint8_t r[0x44];   // the ripple as its creator sees it
    void* patch;
    uint32_t id;
    float amp;         // AddRipple's amplitude
    float lastPos[2];  // where the last splash went
    double last, lastEmit, touched;
};
std::vector<Shadow*> g_shadows;
volatile LONG g_shadowLookups = 0;
float& RF(Shadow* sh, int o) { return *reinterpret_cast<float*>(sh->r + o); }
double Seconds() {
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

// ---- flowing water on the hi-res surface (see the top)
struct Flow {
    void* patch;
    volatile float scroll[2];
    volatile DWORD seen;        // GetTickCount of its last update
    void* tex;                  // the wave texture the render thread found for it (0: not yet)
    DWORD since;                // registered at
};
Flow g_flow[32];
volatile LONG g_flowCount = 0;
bool g_flowShader = false;      // the water vertex shader takes the scroll (c66)
IDirect3DVertexShader9* volatile g_waterVS = nullptr;
volatile bool g_anyMatch = false;   // a flowing patch's draw has been recognised this session
volatile LONG g_waterDraws = 0;     // draws with the hi-res water shader

Flow* FlowOf(void* patch, bool add) {
    const LONG n = g_flowCount;
    for (LONG i = 0; i < n; ++i)
        if (g_flow[i].patch == patch) return &g_flow[i];
    if (!add) return nullptr;
    // a free slot: an unused one, or one not updated for 3 s (its level is gone)
    for (LONG i = 0; i < n; ++i)
        if (GetTickCount() - g_flow[i].seen > 3000) {
            g_flow[i].tex = nullptr, g_flow[i].scroll[0] = g_flow[i].scroll[1] = 0, g_flow[i].patch = patch;
            g_flow[i].since = g_flow[i].seen = GetTickCount();
            LOG("water: patch %p has flowing water: kept hi-res, its texture scrolls in the shader", patch);
            return &g_flow[i];
        }
    if (n >= 32) return nullptr;
    LOG("water: patch %p has flowing water: kept hi-res, its texture scrolls in the shader", patch);
    g_flow[n].patch = patch;
    g_flow[n].tex = nullptr;
    g_flow[n].since = g_flow[n].seen = GetTickCount();
    InterlockedIncrement(&g_flowCount);
    return &g_flow[n];
}

void __fastcall Update_H(void* self, void*) {
    const float* sp = reinterpret_cast<const float*>(static_cast<uint8_t*>(self) + kScrollSpeed);
    const bool flowing = sp[0] != 0.0f || sp[1] != 0.0f;
    static bool once = false;
    if (!once) once = true, LOG("water: first wave patch update: hi-res water %s, classic switch %d", HiResOn() ? "on" : "off", Classic(self) ? 1 : 0);
    if (g_cfg.waterFix && HiResOn() && !Classic(self) && flowing && !g_flowShader) MakeClassic(self, "a flowing texture");
    oUpdate(self);
    if (g_cfg.waterFix && g_flowShader && HiResOn() && !Classic(self) && flowing) {
        // what the classic path does each update (0x66D9EC..): scroll += speed / 60, kept in 0..1
        float* sc = reinterpret_cast<float*>(static_cast<uint8_t*>(self) + 0x1B4);
        if (Flow* f = FlowOf(self, true)) {
            for (int i = 0; i < 2; ++i) {
                float v = sc[i] + sp[i] * (1.0f / 60.0f);
                while (v > 1.0f) v -= 1.0f;
                while (v < 0.0f) v += 1.0f;
                sc[i] = v;
                f->scroll[i] = v;
            }
            f->seen = GetTickCount();
            // no flowing patch's draw recognised 15 s into this one while hi-res water was being drawn
            // (the shader or the texture lookup doesn't work out on this machine): the original
            // water for it, as before 0.30. Once one has been recognised, the others just haven't
            // been on screen yet.
            if (!f->tex && !g_anyMatch && (!g_waterVS || g_waterDraws > 0) && GetTickCount() - f->since > 15000) {
                MakeClassic(self, "a flowing texture (its hi-res draw not recognised)");
                f->patch = nullptr;
            }
        }
    }
    if (g_shadows.empty()) return;
    const double now = Seconds();
    for (size_t i = 0; i < g_shadows.size();) {
        Shadow* sh = g_shadows[i];
        if (sh->patch != self) {
            if (now - sh->last > 5.0) {  // its patch stopped updating (level gone)
                delete sh;
                g_shadows[i] = g_shadows.back();
                g_shadows.pop_back();
                continue;
            }
            ++i;
            continue;
        }
        const float dt = static_cast<float>(now - sh->last);
        sh->last = now;
        float& age = RF(sh, 0x24);
        const float life = RF(sh, 4) > 0.05f ? RF(sh, 4) : 0.05f;
        if (age < 0.0f || age > life + 0.25f || now - sh->touched > 20.0) {  // over
            delete sh;
            g_shadows[i] = g_shadows.back();
            g_shadows.pop_back();
            continue;
        }
        age += dt;
        RF(sh, 0x14) += RF(sh, 0x1C) * dt;
        RF(sh, 0x18) += RF(sh, 0x20) * dt;
        const float dx = RF(sh, 0x14) - sh->lastPos[0], dy = RF(sh, 0x18) - sh->lastPos[1];
        // a splash every half unit of travel (at most 20 a second); a still one only while its creator
        // keeps it alive (age reset), every 0.3 s; one that nobody touches fades with its age
        const bool moved = dx * dx + dy * dy > 0.25f;
        const bool kept = now - sh->touched < 0.2 && now - sh->lastEmit > 0.3;
        if ((moved || kept) && now - sh->lastEmit >= 0.05 && !Classic(self)) {
            const float pos[2] = {RF(sh, 0x14), RF(sh, 0x18)}, zero[2] = {0, 0};
            const float fade = 1.0f - age / (life + 0.25f);
            oAddRipple(self, pos, zero, sh->amp * 0.6f * (fade > 0.2f ? fade : 0.2f), 0.5f);
            sh->lastPos[0] = pos[0], sh->lastPos[1] = pos[1];
            sh->lastEmit = now;
        }
        ++i;
    }
}

uint32_t __fastcall AddRipple_H(void* self, void*, const float* pos, const float* vel, float amp, float life) {
    const uint32_t id = oAddRipple(self, pos, vel, amp, life);
    if (g_cfg.waterFix && HiResOn() && !Classic(self) && pos && id && g_shadows.size() < 512) {
        Shadow* sh = new Shadow();
        std::memset(sh->r, 0, sizeof(sh->r));
        RF(sh, 0) = 0.75f;
        RF(sh, 4) = life;
        RF(sh, 8) = amp;
        RF(sh, 0xC) = RF(sh, 0x14) = pos[0];
        RF(sh, 0x10) = RF(sh, 0x18) = pos[1];
        if (vel) RF(sh, 0x1C) = vel[0], RF(sh, 0x20) = vel[1];
        *reinterpret_cast<uint32_t*>(sh->r + 0x38) = id;
        sh->patch = self;
        sh->id = id;
        sh->amp = amp;
        sh->lastPos[0] = pos[0], sh->lastPos[1] = pos[1];
        sh->last = sh->lastEmit = Seconds();
        sh->touched = sh->last - 1.0;
        g_shadows.push_back(sh);
    }
    return id;
}

// GetRipple(id): the game's list first, then the stand-ins (the creator steering its ripple)
using GetRipple_t = void*(__thiscall*)(void*, uint32_t);
GetRipple_t oGetRipple;
void* __fastcall GetRipple_H(void* self, void*, uint32_t id) {
    if (void* r = oGetRipple(self, id)) return r;
    if (!id) return nullptr;
    for (Shadow* sh : g_shadows)
        if (sh->patch == self && sh->id == id) {
            sh->touched = Seconds();
            if (InterlockedIncrement(&g_shadowLookups) == 1) LOG("water: a ripple steered by its creator (raft, eels) follows on hi-res water");
            return sh->r;
        }
    return nullptr;
}

// ---- improved pixel shaders (same inputs and constants as the originals; c30/c31 are free)
const char kPS1[] =
    "ps_3_0\n"
    "def c8, 1, 4.5, 0, -1\n"
    "def c9, 4.5, 0.2, 1.2, 0\n"
    "def c30, 0.36, 0.48, 0.80, 0\n"   // sun direction (world, Z up)
    "def c31, 300, GLINT, 5, 0\n"      // glint power, glint strength ([Graphics] WaterGlint), Fresnel exponent
    "dcl_texcoord0 v2\n"
    "dcl_texcoord1 v3\n"
    "dcl_texcoord2 v4.xyz\n"
    "dcl_texcoord3 v5.xyz\n"
    "dcl_texcoord4 v6.xyz\n"
    "dcl_2d s0\n"
    "dcl_2d s1\n"
    "dcl_2d s2\n"
    "texld_pp r0, v2.xyxy, s0\n"
    "texld_pp r1, v2.xyxy, s1\n"
    "texld_pp r2, v2.zwzw, s2\n"
    "nrm_pp r4.xyz, v5\n"
    "nrm_pp r7.xyz, v6\n"
    // sun glint first: r4.z is reused for the Fresnel term below (0.11-0.16 computed the glint
    // after that, with a broken normal: the bright streak across some water)
    "add r8.xyz, r7, c30\n"            // half vector
    "nrm r9.xyz, r8\n"
    "dp3_sat r9.w, r4, r9\n"
    "pow r9.w, r9.w, c31.x\n"
    "mul r9.w, r9.w, c31.y\n"
    "dp3_pp r4.w, r7, r4\n"
    "add_pp r5.w, -r4_abs.w, c8.x\n"
    "pow_pp r4.z, r5.w, c31.z\n"
    "mov_pp r4.w, c8.x\n"
    "add_pp r4.w, r4.w, -c22.x\n"
    "mad_pp r5.xyz, r4.w, r4.z, c22.x\n"
    "mov_pp r5.w, c8.x\n"
    "mad_pp r6, r0, r5, r0\n"       // (the original's mul by 4.5 just before is dead: overwritten)
    "mad_pp r0, r0, r1, r6\n"
    "mul_pp r0, r0, r1\n"
    "mad_pp r0, r0, r2, r2\n"
    "add_pp r0.xyz, r0, r9.w\n"
    "mov_pp oC0.xyz, r0\n"
    "mov_pp oC0.w, c8.x\n";

const char kPS2[] =
    "ps_3_0\n"
    "def c8, 1, 4.5, 0, -1\n"
    "def c9, 4.5, 0.2, 1.2, 0\n"
    "def c30, 0.36, 0.48, 0.80, 0\n"
    "def c31, 300, GLINT, 5, 0\n"
    "dcl_texcoord0 v2\n"
    "dcl_texcoord1 v3\n"
    "dcl_texcoord2 v4.xyz\n"
    "dcl_texcoord3 v5.xyz\n"
    "dcl_texcoord4 v6.xyz\n"
    "dcl_2d s0\n"
    "dcl_2d s1\n"
    "dcl_2d s2\n"
    "dcl_2d s3\n"
    "texld_pp r0, v2.xyxy, s0\n"
    "texld_pp r1, v2.xyxy, s1\n"
    "texld_pp r2, v2.zwzw, s2\n"
    "texld_pp r3, v3.xyxy, s3\n"
    "nrm_pp r4.xyz, v5\n"
    "nrm_pp r7.xyz, v6\n"
    "add r8.xyz, r7, c30\n"
    "nrm r9.xyz, r8\n"
    "dp3_sat r9.w, r4, r9\n"
    "pow r9.w, r9.w, c31.x\n"
    "mul r9.w, r9.w, c31.y\n"
    "max_pp r8.w, r3.x, r3.y\n"
    "max_pp r8.w, r8.w, r3.z\n"     // reflection brightness: no glint where the reflection is dark
    "mul r9.w, r9.w, r8.w\n"
    "dp3_pp r4.w, r7, r4\n"
    "add_pp r5.w, -r4_abs.w, c8.x\n"
    "pow_pp r4.z, r5.w, c31.z\n"
    "mov_pp r4.w, c8.x\n"
    "add_pp r4.w, r4.w, -c22.x\n"
    "mad_pp r5.xyz, r4.w, r4.z, c22.x\n"
    "mov_pp r5.w, c8.x\n"
    "mad_pp r6, r0, r5, r0\n"       // (the original's mul by 4.5 just before is dead: overwritten)
    "mad_pp r0, r0, r1, r6\n"
    "mad_pp r1, r0, r2, r2\n"
    "mul_pp r0, r1, r3\n"
    "mad_pp r0, r1, r3, r0\n"
    "add_pp r0.xyz, r0, r9.w\n"
    "mov_pp oC0.xyz, r0\n"
    "mov_pp oC0.w, c8.x\n";

// ---- simulation detail: EIWavePatch hi-res setup (0x6810E0, thiscall(pos*, width, height), ret 0xC)
// picks the wave simulation's grid per patch from its size: 64 cells up to 64 units, 128, 256, then
// 512 (+0x150 / +0x154), sets the cell scale (+0x1E4 / +0x1E8 = (n/2 + 1) * size / n) and later sizes
// the simulation's render surface and textures (and the surface mesh) from it. [Graphics]
// WaterDetail=2 doubles the grid (up to 1024), 4 and 8 multiply it further (up to 2048): finer waves
// and ripples, more triangles and a bigger simulation (GPU cost).
using Setup_t = void(__thiscall*)(void*, const float*, float, float);
bool g_reflectionKeep512 = false;  // the viewport sites didn't match: don't enlarge the target alone
Setup_t oSetup = nullptr;
void __fastcall Setup_H(void* self, void*, const float* pos, float w, float h) {
    const bool first = *(static_cast<uint8_t*>(self) + 0x1F8) == 0;
    oSetup(self, pos, w, h);
    if (first && pos) verbose::Log("water", "patch %p at %.1f %.1f %.1f, %.0f x %.0f units", self, pos[0], pos[1], pos[2], w, h);
    // the reflection: a render target per patch, +0x158 x +0x15C (512 x 512 from the constructor,
    // 0x680B8F), created with the simulation's textures on first use (0x681340: CreateTexture(w, h,
    // 1, RENDERTARGET, X8R8G8B8) into +0x104). [Graphics] WaterReflectionSize sets it; the render
    // surface that shadows.cpp enlarges at 0x692DDC is the water's texture layer, not the reflection.
    if (first && g_cfg.waterReflectionSize >= 128 && g_cfg.rtDepthFix && !g_reflectionKeep512) {
        int* rw = reinterpret_cast<int*>(static_cast<char*>(self) + 0x158);
        if (rw[0] == 512 && rw[1] == 512) {
            rw[0] = rw[1] = g_cfg.waterReflectionSize > 4096 ? 4096 : g_cfg.waterReflectionSize;
            static int n = 0;
            if (n++ < 4) LOG("water: patch %p reflection %dx%d (originally 512x512)", self, rw[0], rw[1]);
        }
    }
    if (!first || g_cfg.waterDetail <= 1) return;
    char* p = static_cast<char*>(self);
    int& nx = *reinterpret_cast<int*>(p + 0x150);
    int& ny = *reinterpret_cast<int*>(p + 0x154);
    const int f = g_cfg.waterDetail > 8 ? 8 : g_cfg.waterDetail;
    const int cap = f >= 4 ? 2048 : 1024;  // the simulation's render targets and the surface mesh grow with it
    nx = nx * f > cap ? cap : nx * f;
    ny = ny * f > cap ? cap : ny * f;
    *reinterpret_cast<float*>(p + 0x1E4) = (nx / 2.0f + 1.0f) * *reinterpret_cast<float*>(p + 0x1DC) / nx;
    *reinterpret_cast<float*>(p + 0x1E8) = (ny / 2.0f + 1.0f) * *reinterpret_cast<float*>(p + 0x1E0) / ny;
    static int n = 0;
    if (n++ < 20) LOG("water: patch %p (%.0f x %.0f units): simulation grid %dx%d", self, w, h, nx, ny);
}

void PatchShader(uintptr_t pushSite, uintptr_t original, const char* replacement) {
    char hex[24];
    snprintf(hex, sizeof(hex), "68 %02X %02X %02X %02X", static_cast<unsigned>(original & 0xFF), static_cast<unsigned>((original >> 8) & 0xFF),
             static_cast<unsigned>((original >> 16) & 0xFF), static_cast<unsigned>(original >> 24));
    if (!patch::MatchesHex(pushSite, hex)) {
        LOG("water: shader site %06X not recognised", static_cast<unsigned>(pushSite));
        return;
    }
    const uint32_t p = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(replacement));
    patch::Write(pushSite + 1, &p, 4);
}

// ---- render thread: the water vertex shader and its draws
constexpr DWORD kMarker = 0x449A5000;  // 1234.5f: "def c67, 1234.5, ..." marks our shader's bytecode
std::string g_vsText;
using CreateVS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const DWORD*, IDirect3DVertexShader9**);
using SetVS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DVertexShader9*);
using SetTex_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using DP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
CreateVS_t oCreateVS = nullptr;
SetVS_t oSetVS = nullptr;
SetTex_t oSetTex = nullptr;
DIP_t oDIP = nullptr;
DP_t oDP = nullptr;
IDirect3DVertexShader9* g_curVS = nullptr;
IDirect3DBaseTexture9* g_vtex = nullptr;  // vertex sampler 0 (D3DVERTEXTEXTURESAMPLER0)

HRESULT STDMETHODCALLTYPE CreateVS_H(IDirect3DDevice9* d, const DWORD* fn, IDirect3DVertexShader9** out) {
    const HRESULT hr = oCreateVS(d, fn, out);
    if (SUCCEEDED(hr) && fn && out && *out) {
        for (int i = 0; i < 2048 && fn[i] != 0x0000FFFF; ++i)
            if (fn[i] == kMarker) {
                g_waterVS = *out;
                LOG("water: hi-res water vertex shader with the texture scroll in use");
                break;
            }
    }
    return hr;
}
HRESULT STDMETHODCALLTYPE SetVS_H(IDirect3DDevice9* d, IDirect3DVertexShader9* vs) {
    g_curVS = vs;
    return oSetVS(d, vs);
}
HRESULT STDMETHODCALLTYPE SetTex_H(IDirect3DDevice9* d, DWORD stage, IDirect3DBaseTexture9* t) {
    if (stage == D3DVERTEXTEXTURESAMPLER0) g_vtex = t;
    return oSetTex(d, stage, t);
}

// Is `tex` this patch's: its pointer in the patch object, or one level down (the engine's texture
// objects keep the D3D texture in their first bytes)?
bool PatchHas(const void* patch, const void* tex) {
    const uintptr_t want = reinterpret_cast<uintptr_t>(tex);
    if (IsBadReadPtr(patch, 0x800)) return false;
    const uintptr_t* p = static_cast<const uintptr_t*>(patch);
    for (int i = 0; i < 0x800 / 4; ++i) {
        if (p[i] == want) return true;
        if (p[i] < 0x10000 || (p[i] & 3) || IsBadReadPtr(reinterpret_cast<void*>(p[i]), 0x40)) continue;
        const uintptr_t* q = reinterpret_cast<const uintptr_t*>(p[i]);
        for (int k = 0; k < 0x40 / 4; ++k)
            if (q[k] == want) return true;
    }
    return false;
}
void BeforeDraw(IDirect3DDevice9* d) {
    if (!g_waterVS || g_curVS != g_waterVS) return;
    if (g_waterDraws < 1000000) ++g_waterDraws;
    float c[4] = {0, 0, 0, 0};
    if (g_vtex) {
        const LONG n = g_flowCount;
        Flow* hit = nullptr;
        for (LONG i = 0; i < n && !hit; ++i)
            if (g_flow[i].tex == g_vtex && GetTickCount() - g_flow[i].seen < 3000) hit = &g_flow[i];
        for (LONG i = 0; i < n && !hit; ++i)
            if (!g_flow[i].tex && GetTickCount() - g_flow[i].seen < 3000 && PatchHas(g_flow[i].patch, g_vtex)) {
                g_flow[i].tex = g_vtex;
                hit = &g_flow[i];
                static int logged = 0;
                if (logged++ < 8) LOG("water: flowing patch %p found by its wave texture %p", g_flow[i].patch, static_cast<void*>(g_vtex));
            }
        if (hit) c[0] = hit->scroll[0], c[1] = hit->scroll[1], g_anyMatch = true;
    }
    d->SetVertexShaderConstantF(66, c, 1);  // every draw: c66 may hold another shader's value
}
HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT base, UINT mn, UINT nv, UINT start, UINT cnt) {
    BeforeDraw(d);
    return oDIP(d, t, base, mn, nv, start, cnt);
}
HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT start, UINT cnt) {
    BeforeDraw(d);
    return oDP(d, t, start, cnt);
}

}  // namespace

void OnDevice(IDirect3DDevice9* dev) {
    if (!g_flowShader || !dev) return;
    patch::DeviceHook(dev, 91, reinterpret_cast<void*>(&CreateVS_H), &oCreateVS);
    patch::DeviceHook(dev, 92, reinterpret_cast<void*>(&SetVS_H), &oSetVS);
    patch::DeviceHook(dev, 65, reinterpret_cast<void*>(&SetTex_H), &oSetTex);
    patch::DeviceHook(dev, 82, reinterpret_cast<void*>(&DIP_H), &oDIP);
    patch::DeviceHook(dev, 81, reinterpret_cast<void*>(&DP_H), &oDP);
}

void Install() {
    if (g_cfg.waterFix) {
        oUpdate = reinterpret_cast<Update_t>(patch::Detour(kUpdate, "55 8B EC 81 EC 10 01 00 00", reinterpret_cast<void*>(&Update_H)));
        oAddRipple = reinterpret_cast<AddRipple_t>(patch::Detour(kAddRipple, "55 8B EC 83 EC 1C", reinterpret_cast<void*>(&AddRipple_H)));
        oGetRipple = reinterpret_cast<GetRipple_t>(patch::Detour(0x66C8D0, "55 8B EC 83 EC 08", reinterpret_cast<void*>(&GetRipple_H)));
        LOG("water: hi-res water fix %s", oUpdate && oAddRipple ? "hooked" : "NOT hooked (unknown code)");
    }
    const bool bigReflection = g_cfg.waterReflectionSize >= 128 && g_cfg.waterReflectionSize != 512 && g_cfg.rtDepthFix;
    if (g_cfg.waterDetail > 1 || bigReflection)
        oSetup = reinterpret_cast<Setup_t>(patch::Detour(0x6810E0, "55 8B EC 83 EC 14 89 4D FC", reinterpret_cast<void*>(&Setup_H)));
    if (bigReflection && oSetup) {
        // The reflection pass draws with a 512 x 512 viewport whatever the target's size: the render
        // thread's commands that start it (0x69D110), set its target (0x69CF40) and clear it
        // (0x699D20) write 0x200 x 0x200 into the screen table (0x920ED4, entry 0x920EDC) that the
        // viewport comes from (0x69B150). With a bigger target only its top-left 512 x 512 corner was
        // drawn and the water showed the empty rest: no reflection. The six sizes follow the setting.
        const uint32_t size = static_cast<uint32_t>(g_cfg.waterReflectionSize > 4096 ? 4096 : g_cfg.waterReflectionSize);
        struct Site {
            uintptr_t at;
            const char* hex;
            int imm;
        };
        const Site sites[] = {{0x699E17, "C7 45 E4 00 02 00 00", 3}, {0x699E1E, "C7 45 E8 00 02 00 00", 3},
                              {0x69D064, "C7 04 11 00 02 00 00", 3}, {0x69D079, "C7 44 01 04 00 02 00 00", 4},
                              {0x69D360, "C7 04 02 00 02 00 00", 3}, {0x69D376, "C7 44 0A 04 00 02 00 00", 4}};
        int ok = 0;
        for (const Site& st : sites) ok += patch::MatchesHex(st.at, st.hex);
        if (ok == 6) {
            for (const Site& st : sites) patch::Write(st.at + st.imm, &size, 4);
            LOG("water: reflection pass viewport %ux%u (6/6 sites)", static_cast<unsigned>(size), static_cast<unsigned>(size));
        } else {
            g_reflectionKeep512 = true;
            LOG("water: reflection pass viewport sites not as expected (%d/6): reflection stays 512x512", ok);
        }
    }
    if (g_cfg.waterFix && oUpdate) {
        // the water vertex shader: the texture coordinates get the scroll (c66), and a marker constant
        g_vsText = reinterpret_cast<const char*>(0x8FE3D8);
        const size_t at = g_vsText.find("mov o2.zw, v3.zwzw");
        const size_t def = g_vsText.find("def c[VS_SCALE_BIAS_CONSTANTS]");
        if (at != std::string::npos && def != std::string::npos && patch::MatchesHex(0x680F08, "68 D8 E3 8F 00")) {
            g_vsText.replace(at, std::strlen("mov o2.zw, v3.zwzw"), "add o2.zw, v3.zwzw, c66.xyxy");
            g_vsText.insert(def, "def c67, 1234.5, 0.0, 0.0, 0.0\n");
            const uint32_t p = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_vsText.c_str()));
            g_flowShader = patch::Write(0x680F09, &p, 4);
            LOG("water: flowing water stays hi-res (texture scroll in the vertex shader)%s", g_flowShader ? "" : ": NOT patched");
        } else {
            LOG("water: water vertex shader not as expected: flowing water falls back to classic water");
        }
    }
    if (g_cfg.waterShader) {
        // the sun glint's strength goes into the shader text ("GLINT")
        static std::string ps1 = kPS1, ps2 = kPS2;
        char g[16];
        std::snprintf(g, sizeof(g), "%.3f", g_cfg.waterGlint < 0 ? 0.0f : g_cfg.waterGlint > 1 ? 1.0f : g_cfg.waterGlint);
        for (std::string* t : {&ps1, &ps2}) {
            const size_t at = t->find("GLINT");
            if (at != std::string::npos) t->replace(at, 5, g);
        }
        PatchShader(0x680F23, 0x8FF0A8, ps1.c_str());
        PatchShader(0x680F3E, 0x8FF2D8, ps2.c_str());
        LOG("water: improved hi-res water shader (sun glint, Schlick Fresnel)");
    }
}

}  // namespace water
