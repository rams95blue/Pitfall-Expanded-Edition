// Decompiled: renderer virtuals.
#include "../core/reimpl.h"
#include "addresses.h"
#include "types.h"
#include "widescreen_state.h"

// 0x68BF90  float ERenderer::GetAspectRatio() const   (vtable 0x8AC0C0 slot 31)
// Original: return 4.0f / 3.0f (constant at 0x87D928). Used by the cutscene letterbox
// (aspect / (16/9)) and to restore the camera aspect after a cutscene.
float __fastcall ERenderer_GetAspectRatio(void* /*self*/, void* /*edx*/) {
    return ws::CameraAspect();  // 4/3 unless widescreen is enabled
}
PTLE_REIMPL(addr::ERenderer_GetAspectRatio, ERenderer_GetAspectRatio, "55 8B EC 51 89 4D FC D9 05 28 D9 87 00");

// 0x68BF70  float ERenderer::GetFovScale() const   (slot 30) -- returns 1.0 (0x87D930).
float __fastcall ERenderer_GetFovScale(void* /*self*/, void* /*edx*/) {
    return 1.0f;
}
PTLE_REIMPL(addr::ERenderer_GetFov, ERenderer_GetFovScale, "55 8B EC 51 89 4D FC D9 05 30 D9 87 00");
