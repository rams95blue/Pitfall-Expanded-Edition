// Hor+ widescreen.
//
// The game builds every 3D projection with D3DXMatrixPerspectiveFovRH(vertical fov, aspect),
// and every aspect in the engine is seeded from a literal 4/3:
//   - ERenderer::GetAspectRatio()        (0x68BF90, reimplemented)  + constant 0x87D928
//   - EGameCamera::InitDefaults()        (0x646C30, reimplemented)
//   - ECamera ctor default               (imm @ 0x634719)
//   - UI 3D-window default               (imm @ 0x7F566D)
// Replacing those with the back-buffer aspect keeps the vertical FOV and widens the
// horizontal one = Hor+. Cutscenes blend the camera aspect toward 16/9 and letterbox by
// GetAspectRatio()/(16/9); on displays wider than 16:9 that target is raised to the
// display aspect so bars never go negative.
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "../game/widescreen_state.h"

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

void PatchImmediateAspect(uintptr_t immAddr, float value, const char* what) {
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
float FovExtra() { return g_cfg.fovExtra; }
float CameraAspect() { return g_cfg.widescreen ? g_displayAspect : 4.0f / 3.0f; }

void SetResolution(unsigned width, unsigned height) {
    if (!width || !height) return;
    g_displayAspect = static_cast<float>(width) / static_cast<float>(height);
    LOG("widescreen: resolution %ux%u, aspect %.4f, widescreen %s", width, height, g_displayAspect,
        g_cfg.widescreen ? "on" : "off");
    if (!g_cfg.widescreen) return;

    const float a = g_displayAspect;
    PatchConstAspect(addr::k_RendererAspect, kFourThirdsBits, a, "renderer aspect const");
    PatchImmediateAspect(addr::imm_ECamera_DefaultAspect, a, "ECamera default");
    PatchImmediateAspect(addr::imm_UI3DWindow_Aspect, a, "UI 3D window default");
    const float cine = a > 16.0f / 9.0f ? a : 16.0f / 9.0f;
    uint32_t cineCur;
    std::memcpy(&cineCur, reinterpret_cast<const void*>(addr::k_CinematicAspect), 4);
    if (cineCur == 0x3FE38E39u || g_lastWritten != 0.0f) {  // 16/9 original, or ours
        patch::WriteValue(addr::k_CinematicAspect, cine);
        LOG("widescreen: cutscene target aspect -> %.4f", cine);
    }
    g_lastWritten = a;
}

}  // namespace ws
