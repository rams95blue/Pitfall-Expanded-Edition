// Hor+ widescreen.
//
// The game builds every 3D projection with D3DXMatrixPerspectiveFovRH(vertical fov, aspect),
// and every aspect in the engine is seeded from a literal 4/3:
//   - ERenderer::GetAspectRatio()        (0x68BF90, reimplemented)  + constant 0x87D928
//   - EGameCamera::InitDefaults()        (0x646C30, reimplemented)
//   - ECamera ctor default               (imm @ 0x634719)
//   - UI 3D-window default               (imm @ 0x7F566D)
// Patching those seeds was not enough: level and UI cameras pass their own 4:3-designed aspect
// to ECamera::SetPerspective (0x634AA0, vslot 9), so the world and the 3D menus/HUD were still
// stretched. Since 0.5 every SetPerspective call is remapped instead (see MapAspect), which makes
// the world Hor+ and keeps the 3D book / HUD items at their designed proportions, centred.
// The ECamera / UI default seeds stay 4/3 so nothing is scaled twice. Cutscenes blend the
// camera aspect toward 16/9 and letterbox by GetAspectRatio()/(16/9); on displays wider than
// 16:9 that target is raised to the display aspect so bars never go negative, and since 0.13
// the letterbox divisions use display/target (see SetResolution), so cutscenes are not stretched.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "../game/widescreen_state.h"

namespace hud { void NoteWindow(bool isHud, float fovDeg, float aspect, float zn, float zf); }

namespace mousecam { float LookUpFov(); }

namespace ws {
namespace {
float g_displayAspect = 4.0f / 3.0f;
float g_lastWritten = 0.0f;  // settings load twice; accept our own previous value
constexpr uint32_t kFourThirdsBits = 0x3FAAAAABu;

bool HoldsOriginalOrOurs(uintptr_t a, uint32_t originalBits) {
    uint32_t cur;
    std::memcpy(&cur, reinterpret_cast<const void*>(a), 4);
    uint32_t ours;
    std::memcpy(&ours, &g_lastWritten, 4);
    return cur == originalBits || (g_lastWritten != 0.0f && cur == ours);
}

[[maybe_unused]] void PatchImmediateAspect(uintptr_t immAddr, float value, const char* what) {
    if (!HoldsOriginalOrOurs(immAddr, kFourThirdsBits)) {
        LOG("widescreen: %s imm @%08X unexpected bytes, skipped", what, static_cast<unsigned>(immAddr));
        return;
    }
    patch::WriteValue(immAddr, value);
    LOG("widescreen: %s aspect -> %.4f", what, value);
}

void PatchConstAspect(uintptr_t constAddr, uint32_t expectBits, float value, const char* what) {
    if (!HoldsOriginalOrOurs(constAddr, expectBits)) {
        LOG("widescreen: %s const @%08X unexpected, skipped", what, static_cast<unsigned>(constAddr));
        return;
    }
    patch::WriteValue(constAddr, value);
    LOG("widescreen: %s -> %.4f", what, value);
}
}  // namespace

float DisplayAspect() { return g_displayAspect; }

// Map an aspect the game designed for a 4:3 screen to the real display:
//   a <= 4/3        -> a * D/(4/3)                     (normal cameras: Hor+)
//   4/3 < a <= T    -> D .. T linearly                  (cutscene blend toward 16:9 letterbox)
//   a > T           -> a
// with D = display aspect and T = cutscene target (max(D, 16/9)), so it is continuous.
float MapAspect(float a) {
    if (!g_cfg.widescreen) return a;
    const float D = g_displayAspect, F = 4.0f / 3.0f, T = D > 16.0f / 9.0f ? D : 16.0f / 9.0f;
    if (!(a > 0.0f)) return a;
    if (a <= F) return a * D / F;
    if (a <= T) return T - F > 1e-4f ? D + (a - F) * (T - D) / (T - F) : D;
    return a;
}

namespace {
using SetPerspective_t = void(__thiscall*)(void*, float, float, float, float);
SetPerspective_t g_setPerspective = nullptr;
void __fastcall SetPerspective_Hook(void* cam, void* /*edx*/, float fov, float aspect, float zn, float zf) {
    // draw distance: only the projection's far plane (the engine's own culling distances stay)
    g_setPerspective(cam, fov, MapAspect(aspect), zn, zf * (g_cfg.drawDistance > 0.1f ? g_cfg.drawDistance : 1.0f));
    // keep the game's own (4:3-relative) value in the camera state so re-applies don't compound
    char* st = *reinterpret_cast<char**>(static_cast<char*>(cam) + 0x220);
    if (st) *reinterpret_cast<float*>(st + 0x3C) = aspect;
}
// 3D windows (menu book, HUD items, ...) set their projection through a sibling of
// SetPerspective (0x64A3B0, e_3dwindow area, virtual at 0x8A6E6C) that keeps no state.
SetPerspective_t g_windowPerspective = nullptr;
void __fastcall WindowPerspective_Hook(void* win, void* /*edx*/, float fov, float aspect, float zn, float zf) {
    const float a = MapAspect(aspect);
    // the in-game HUD's window (hearts, items, counters) is set up from 0x5D2DD5; hud.cpp moves its
    // pieces to the screen corners and needs to recognise its projection when it is uploaded
    const uintptr_t from = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (from == 0x5D2DD5 || std::fabs(aspect - 1.0f) > 1e-3f) hud::NoteWindow(from == 0x5D2DD5, fov, a, zn, zf);  // not the square shadow views
    g_windowPerspective(win, fov, a, zn, zf);
}
// The view frustum used for culling (ECamera::UpdateFrustum 0x634D00, rebuilt when SetPerspective
// marks it dirty at +0x5C70) is computed from the camera state: fov +0x38, aspect +0x3C, near +0x40,
// far +0x44 * farScale +0x48. The state keeps the game's own 4:3-based aspect (so re-applied
// cameras don't compound) and the original far plane, so objects were culled to a 4:3 frustum: at
// the sides of a wide screen, more so at a high field of view (things vanishing at the edges, water
// patches missing at some angles), and anything past the original far plane even with a longer
// draw distance. While the frustum is built, the state holds what the projection really uses.
using Frustum_t = void(__fastcall*)(void*);
Frustum_t g_frustum = nullptr;
void __fastcall Frustum_Hook(void* cam) {
    char* st = *reinterpret_cast<char**>(static_cast<char*>(cam) + 0x220);
    if (!st) return g_frustum(cam);
    float& aspect = *reinterpret_cast<float*>(st + 0x3C);
    float& farZ = *reinterpret_cast<float*>(st + 0x44);
    float& fov = *reinterpret_cast<float*>(st + 0x38);
    const float a = aspect, f = farZ, fv = fov;
    aspect = MapAspect(a);
    // The culling cone always uses the widest field of view the setting allows (the game's 50
    // degrees + 30) plus a margin, whatever the current one is: objects and characters right
    // beside the camera at the screen's edges were culled away at a high FovExtra (0.21.0 reports).
    if (fov > 1.0f && fov < 170.0f) fov = std::fmax(fov, 50.0f + 30.0f) + 8.0f;
    const float od = g_cfg.objectDistance > 0.1f ? g_cfg.objectDistance : 1.0f;
    const float dd = g_cfg.drawDistance > 0.1f ? g_cfg.drawDistance : 1.0f;
    farZ = f * (od < dd ? od : dd);  // never past the projection's own far plane
    g_frustum(cam);
    aspect = a;
    farZ = f;
    fov = fv;
}
// Distance fades follow the zoom: ECamera::UpdateLodScale (0x64A320) sets +0x210 = s^2 and +0x214 =
// 1/s with s = tan(fov/2) / tan(25 deg) (from the projection's +0x184, 1/tan(fov/2); 2.1445 = 1/tan(25)),
// and every instance's fade distance test (0x613190: distance^2 * +0x210 against its ranges; beasts
// 0x41ED70, the rest 0x613410) sees things that much farther away. At FovExtra +26 that is 1.7x:
// enemies and objects right beside Harry faded out. The scale now leaves the offset out, so the field
// of view no longer changes what fades.
using LodScale_t = void(__fastcall*)(void*);
LodScale_t g_lodScale = nullptr;
void __fastcall LodScale_Hook(void* cam) {
    g_lodScale(cam);
    // the object draw distance setting pushes the fades out too (it only moved the culling before)
    const float od = g_cfg.objectDistance > 1.0f ? g_cfg.objectDistance : 1.0f;
    const float extra = FovExtra();
    if (extra <= 0.0f && od <= 1.0f) return;
    char* c = static_cast<char*>(cam);
    const float p11 = *reinterpret_cast<float*>(c + 0x170 + 0x14);
    if (!(p11 > 1e-4f)) return;
    const float fov = 2.0f * std::atan(1.0f / p11) * 57.29578f;  // what the projection uses
    float base = extra > 0.0f ? fov - extra : fov;
    if (base < 5.0f) base = 5.0f;
    const float s = std::tan(base * 0.5f / 57.29578f) / std::tan(25.0f / 57.29578f) / od;
    *reinterpret_cast<float*>(c + 0x210) = s * s;
    *reinterpret_cast<float*>(c + 0x214) = 1.0f / s;
}
}  // namespace

void InstallPerspectiveHook() {
    if (g_setPerspective) return;
    g_setPerspective = reinterpret_cast<SetPerspective_t>(
        patch::Detour(addr::ECamera_SetPerspective, "55 8B EC 83 E4 F0", reinterpret_cast<void*>(&SetPerspective_Hook)));
    g_windowPerspective = reinterpret_cast<SetPerspective_t>(
        patch::Detour(addr::E3DWindow_SetPerspective, "55 8B EC 83 E4 F0", reinterpret_cast<void*>(&WindowPerspective_Hook)));
    g_frustum = reinterpret_cast<Frustum_t>(patch::Detour(0x634D00, "55 8B EC 81 EC 80 02 00 00", reinterpret_cast<void*>(&Frustum_Hook)));
    g_lodScale = reinterpret_cast<LodScale_t>(patch::Detour(0x64A320, "55 8B EC 83 EC 0C 89 4D F4", reinterpret_cast<void*>(&LodScale_Hook)));
    LOG("widescreen: fade distances %s", g_lodScale ? "kept from the field of view offset" : "NOT hooked");
    LOG("widescreen: SetPerspective %s, 3D window perspective %s, culling frustum %s", g_setPerspective ? "hooked" : "NOT hooked",
        g_windowPerspective ? "hooked" : "NOT hooked", g_frustum ? "hooked" : "NOT hooked");
}
float FovExtra() { return g_cfg.fovExtra + mousecam::LookUpFov(); }
float CameraAspect() { return 4.0f / 3.0f; }  // remapped centrally by MapAspect

void SetResolution(unsigned width, unsigned height) {
    if (!width || !height) return;
    g_displayAspect = static_cast<float>(width) / static_cast<float>(height);
    LOG("widescreen: resolution %ux%u, aspect %.4f, widescreen %s", width, height, g_displayAspect,
        g_cfg.widescreen ? "on" : "off");
    if (!g_cfg.widescreen) return;

    const float a = g_displayAspect;
    PatchConstAspect(addr::k_RendererAspect, kFourThirdsBits, a, "renderer aspect const");
    InstallPerspectiveHook();
    const float cine = a > 16.0f / 9.0f ? a : 16.0f / 9.0f;
    uint32_t cineCur;
    std::memcpy(&cineCur, reinterpret_cast<const void*>(addr::k_CinematicAspect), 4);
    if (cineCur == 0x3FE38E39u || g_lastWritten != 0.0f) {  // 16/9 original, or ours
        patch::WriteValue(addr::k_CinematicAspect, cine);
        LOG("widescreen: cutscene target aspect -> %.4f", cine);
    }
    // Letterbox: the cutscene code sizes its bars as GetAspectRatio() / cine, i.e. for a 4:3
    // screen (GetAspectRatio stays 4/3: it is also the camera aspect restored after a cutscene,
    // which MapAspect then widens). On a wider screen that kept 4:3-sized bars (a quarter of the
    // height on 16:9) while the picture itself was widened to the full width: cutscenes came out
    // stretched sideways. Divide by cine * (4/3) / D instead, so the visible band is D / cine
    // of the height: no bars up to 16:9, and the cutscene's own 16:9 frame on narrower screens.
    static float letterboxDiv;
    letterboxDiv = cine * (4.0f / 3.0f) / a;
    const uint32_t ours = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&letterboxDiv));
    char oursHex[24];
    snprintf(oursHex, sizeof(oursHex), "D8 35 %02X %02X %02X %02X", ours & 0xFF, (ours >> 8) & 0xFF, (ours >> 16) & 0xFF, ours >> 24);
    int n = 0;
    for (uintptr_t site : {addr::site_Letterbox_Div1, addr::site_Letterbox_Div2})
        if (patch::MatchesHex(site, "D8 35 A4 38 87 00") || patch::MatchesHex(site, oursHex))
            n += patch::Write(site + 2, &ours, 4) ? 1 : 0;
    LOG("widescreen: cutscene letterbox for %.4f (%d/2 sites)", a, n);
    g_lastWritten = a;
}

}  // namespace ws
