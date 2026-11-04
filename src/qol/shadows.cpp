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
#include "ssao.h"

namespace shadows {
namespace {

constexpr uintptr_t kSetSize = 0x6CA900;
constexpr uintptr_t kSiteInit = 0x6CA70A;  // call RenderSurface::SetSize in RenderSurface::Init

using SetSize_t = uint32_t(__thiscall*)(void* self, int w, int h, int fmt);
const auto SetSize_Orig = reinterpret_cast<SetSize_t>(kSetSize);

constexpr uintptr_t kReflectionCreate = 0x692DDC;  // return address: the water reflection surface (see below)

uint32_t __fastcall SetSize_Hook(void* self, void* /*edx*/, int w, int h, int fmt) {
    // who asked (two frames up from RenderSurface::Init): the shadows come through 0x57F790, the
    // hi-res water's reflection (also 64x64, global 0x923C28, rendered from the mirrored camera
    // at 0x923C40, cleared to sky blue) through 0x691EB0 / 0x692B90. Raising it in 0.12 made it vanish:
    // it is drawn with the back buffer's depth buffer, which no longer fit it.
    void* const* fp = static_cast<void* const*>(__builtin_frame_address(0));
    void* const* initFp = static_cast<void* const*>(fp[0]);
    void* r1 = initFp ? initFp[1] : nullptr;
    void* const* upFp = initFp ? static_cast<void* const*>(initFp[0]) : nullptr;
    void* r2 = upFp ? upFp[1] : nullptr;
    const bool reflection = reinterpret_cast<uintptr_t>(r2) == kReflectionCreate;
    int nw = w, nh = h;
    // the reflection has its own setting ([Graphics] WaterReflectionSize, 0 = original): it renders
    // the whole scene a second time, so it costs more than a shadow, and it needs the matching
    // depth buffer that ssao.cpp binds for render surfaces (RenderTargetDepthFix)
    // The water's texture layer (the water's own textures tiled into it) was raised with the
    // reflection's setting up to 0.38: on some machines (DXVK) parts of the bigger layer were never
    // drawn and the water showed dark rectangles repeating across it (0.38.4 report, Underground
    // Dam). It keeps the game's size now unless [Graphics] WaterTextureSize asks for more.
    // 0.44: 0 (every ini written before) means the default, 1024 (the dark squares are gone: 0.42);
    // 64 keeps the game's own
    // 0.48.1: 0 is the game's 64 again: with 1024 (the 0.45-0.48 default) the water came out solid blue on
    // an RTX 3060 with DXVK (0.44, at 64, was fine there); 1024 stays a choice
    // 0 = 1024 again (0.50): the solid blue water came from the 0.43 double read of the layer (its
    // wave-pushed coordinates), not from the size
    const int wts = g_cfg.waterTextureSize <= 0 ? 1024 : g_cfg.waterTextureSize;
    const int want = reflection ? (g_cfg.rtDepthFix ? (wts > 1024 ? 1024 : wts) : 0) : g_cfg.shadowResolution;
    if (want >= 128 && w == h && w <= 128 && want > w) nw = nh = want;
    const uint32_t ok = SetSize_Orig(self, nw, nh, fmt);
    if ((ok & 0xFF) == 0 && nw != w) {  // the GPU refused the bigger one: fall back to the original
        LOG("shadows: %dx%d surface failed, using %dx%d", nw, nh, w, h);
        return SetSize_Orig(self, w, h, fmt);
    }
    LOG("shadows: render surface %p %dx%d -> %dx%d fmt %d (from %p < %p)%s", self, w, h, nw, nh, fmt, r1, r2,
        reflection ? " (water texture layer)" : "");
    // its Direct3D surface (SetSize: texture->GetSurfaceLevel(0, this + 0x2C)) gets a cleared depth
    // buffer of its own when drawn (ssao.cpp NoteRenderSurface)
    if ((ok & 0xFF) && g_cfg.rtDepthFix && !IsBadReadPtr(static_cast<char*>(self) + 0x2C, 4))
        ssao::NoteRenderSurface(*reinterpret_cast<void**>(static_cast<char*>(self) + 0x2C));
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
