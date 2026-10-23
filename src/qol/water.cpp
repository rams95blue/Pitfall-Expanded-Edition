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
// well. ptlefix flips it for any patch that uses a flowing texture or gets a moving ripple, the
// first time it does: those patches get the original water back, still water keeps hi-res.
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

#include <cstdint>
#include <cstdio>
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

// Moving ripples on hi-res water (0.24.1). Up to 0.24 a patch that got one was switched to classic
// water for good, and Harry makes them as soon as he touches the water (his wake), so the reflection
// layer vanished the moment he got in. Now the patch stays hi-res and a moving ripple is redrawn as a
// trail of the simulation's own splashes along its path for its lifetime.
struct Moving {
    void* patch;
    float pos[2], vel[2];
    float amp, life;
    double born, last;
};
std::vector<Moving> g_moving;
double Seconds() {
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

void __fastcall Update_H(void* self, void*) {
    if (g_cfg.waterFix && HiResOn() && !Classic(self)) {
        const float* sp = reinterpret_cast<const float*>(static_cast<uint8_t*>(self) + kScrollSpeed);
        if (sp[0] != 0.0f || sp[1] != 0.0f) MakeClassic(self, "a flowing texture");
    }
    oUpdate(self);
    if (g_moving.empty()) return;
    const double now = Seconds();
    for (size_t i = 0; i < g_moving.size();) {
        Moving& m = g_moving[i];
        const double age = now - m.born;
        if (age > m.life || age > 10.0 || age < 0) {  // over (also forgets patches that went away)
            g_moving[i] = g_moving.back();
            g_moving.pop_back();
            continue;
        }
        if (m.patch == self && now - m.last >= 0.05) {
            const float step = static_cast<float>(now - m.last);
            m.pos[0] += m.vel[0] * step;
            m.pos[1] += m.vel[1] * step;
            m.last = now;
            const float zero[2] = {0, 0};
            const float fade = 1.0f - static_cast<float>(age / m.life);
            if (!Classic(self)) oAddRipple(self, m.pos, zero, m.amp * 0.6f * fade, 0.5f);
        }
        ++i;
    }
}

uint32_t __fastcall AddRipple_H(void* self, void*, const float* pos, const float* vel, float amp, float life) {
    if (g_cfg.waterFix && HiResOn() && !Classic(self) && pos && vel && (vel[0] != 0.0f || vel[1] != 0.0f) && g_moving.size() < 256) {
        const double now = Seconds();
        g_moving.push_back({self, {pos[0], pos[1]}, {vel[0], vel[1]}, amp, life > 0.05f ? life : 0.05f, now, now});
    }
    return oAddRipple(self, pos, vel, amp, life);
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

}  // namespace

void Install() {
    if (g_cfg.waterFix) {
        oUpdate = reinterpret_cast<Update_t>(patch::Detour(kUpdate, "55 8B EC 81 EC 10 01 00 00", reinterpret_cast<void*>(&Update_H)));
        oAddRipple = reinterpret_cast<AddRipple_t>(patch::Detour(kAddRipple, "55 8B EC 83 EC 1C", reinterpret_cast<void*>(&AddRipple_H)));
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
