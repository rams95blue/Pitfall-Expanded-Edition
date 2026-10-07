// Sharper character shadows: bigger render-to-texture surfaces.
//
// "Detailed shadows" draws the character (skinned, from the light's direction) into a small
// render surface (xbox\e_xboxrendersurface.cpp, a 64x64 A8R8G8B8 texture, no depth) every frame
// and projects that texture onto the ground under them. 64x64 is why the shadow is a soft blob.
// Every render surface is sized by RenderSurface::SetSize(width, height, format) (0x6CA900,
// __thiscall), called from RenderSurface::Init (0x6CA6E0) with the size from its descriptor. The
// viewport (0x69B23D) and the projection scale (c20, 0x69B7C0) are taken from the surface
// afterwards, so a bigger surface needs nothing else.
//
// [Graphics] ShadowResolution = 0 (original) or 128..2048: square surfaces up to 128 px are
// raised to this size.
#include <windows.h>

#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace shadows {
namespace {

constexpr uintptr_t kSetSize = 0x6CA900;
constexpr uintptr_t kSiteInit = 0x6CA70A;  // call RenderSurface::SetSize in RenderSurface::Init

using SetSize_t = uint32_t(__thiscall*)(void* self, int w, int h, int fmt);
const auto SetSize_Orig = reinterpret_cast<SetSize_t>(kSetSize);

uint32_t __fastcall SetSize_Hook(void* self, void* /*edx*/, int w, int h, int fmt) {
    int nw = w, nh = h;
    const int want = g_cfg.shadowResolution;
    if (want >= 128 && w == h && w <= 128 && want > w) nw = nh = want;
    const uint32_t ok = SetSize_Orig(self, nw, nh, fmt);
    if ((ok & 0xFF) == 0 && nw != w) {  // the GPU refused the bigger one: fall back to the original
        LOG("shadows: %dx%d surface failed, using %dx%d", nw, nh, w, h);
        return SetSize_Orig(self, w, h, fmt);
    }
    LOG("shadows: render surface %p %dx%d fmt %d%s", self, nw, nh, fmt, nw != w ? " (raised)" : "");
    return ok;
}

}  // namespace

void Install() {
    if (!patch::MatchesHex(kSetSize, "55 8B EC 6A FF 68")) {
        LOG("shadows: RenderSurface::SetSize not recognised, not hooked");
        return;
    }
    if (patch::RedirectCall(kSiteInit, reinterpret_cast<void*>(&SetSize_Hook)))
        LOG("shadows: hooked (shadow resolution %d)", g_cfg.shadowResolution);
}

}  // namespace shadows
