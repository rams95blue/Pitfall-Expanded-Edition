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
// [Game] HiResWater=1, [Graphics] WaterFix=1, WaterShader=1
#include <windows.h>

#include <cstdint>
#include <cstdio>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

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

void __fastcall Update_H(void* self, void*) {
    if (g_cfg.waterFix && HiResOn() && !Classic(self)) {
        const float* sp = reinterpret_cast<const float*>(static_cast<uint8_t*>(self) + kScrollSpeed);
        if (sp[0] != 0.0f || sp[1] != 0.0f) MakeClassic(self, "a flowing texture");
    }
    oUpdate(self);
}

uint32_t __fastcall AddRipple_H(void* self, void*, const float* pos, const float* vel, float amp, float life) {
    if (g_cfg.waterFix && HiResOn() && !Classic(self) && vel && (vel[0] != 0.0f || vel[1] != 0.0f))
        MakeClassic(self, "moving ripples");
    return oAddRipple(self, pos, vel, amp, life);
}

// ---- improved pixel shaders (same inputs and constants as the originals; c30/c31 are free)
const char kPS1[] =
    "ps_3_0\n"
    "def c8, 1, 4.5, 0, -1\n"
    "def c9, 4.5, 0.2, 1.2, 0\n"
    "def c30, 0.36, 0.48, 0.80, 0\n"   // sun direction (world, Z up)
    "def c31, 140, 0.45, 5, 0\n"       // glint power, glint strength, Fresnel exponent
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
    "dp3_pp r4.w, r7, r4\n"
    "add_pp r5.w, -r4_abs.w, c8.x\n"
    "pow_pp r4.z, r5.w, c31.z\n"
    "mov_pp r4.w, c8.x\n"
    "add_pp r4.w, r4.w, -c22.x\n"
    "mad_pp r5.xyz, r4.w, r4.z, c22.x\n"
    "mov_pp r5.w, c8.x\n"
    "add r8.xyz, r7, c30\n"            // half vector
    "nrm r9.xyz, r8\n"
    "dp3_sat r9.w, r4, r9\n"
    "pow r9.w, r9.w, c31.x\n"
    "mul r9.w, r9.w, c31.y\n"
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
    "def c31, 140, 0.45, 5, 0\n"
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
    "dp3_pp r4.w, r7, r4\n"
    "add_pp r5.w, -r4_abs.w, c8.x\n"
    "pow_pp r4.z, r5.w, c31.z\n"
    "mov_pp r4.w, c8.x\n"
    "add_pp r4.w, r4.w, -c22.x\n"
    "mad_pp r5.xyz, r4.w, r4.z, c22.x\n"
    "mov_pp r5.w, c8.x\n"
    "add r8.xyz, r7, c30\n"
    "nrm r9.xyz, r8\n"
    "dp3_sat r9.w, r4, r9\n"
    "pow r9.w, r9.w, c31.x\n"
    "mul r9.w, r9.w, c31.y\n"
    "mad_pp r6, r0, r5, r0\n"       // (the original's mul by 4.5 just before is dead: overwritten)
    "mad_pp r0, r0, r1, r6\n"
    "mad_pp r1, r0, r2, r2\n"
    "mul_pp r0, r1, r3\n"
    "mad_pp r0, r1, r3, r0\n"
    "add_pp r0.xyz, r0, r9.w\n"
    "mov_pp oC0.xyz, r0\n"
    "mov_pp oC0.w, c8.x\n";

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
    if (g_cfg.waterShader) {
        PatchShader(0x680F23, 0x8FF0A8, kPS1);
        PatchShader(0x680F3E, 0x8FF2D8, kPS2);
        LOG("water: improved hi-res water shader (sun glint, Schlick Fresnel)");
    }
}

}  // namespace water
