// Decompiled: gameplay camera defaults.
#include "../core/reimpl.h"
#include "addresses.h"
#include "types.h"
#include "widescreen_state.h"

namespace {

using ApplyPerspective_t = void(__thiscall*)(EGameCamera*, bool);
const auto EGameCamera_ApplyPerspective = reinterpret_cast<ApplyPerspective_t>(addr::EGameCamera_ApplyPerspective);

}  // namespace

// 0x646C30  EGameCamera::InitDefaults()   (vtable 0x8A6DE0 slot 1)
// Original stores the literal 4/3 as the camera aspect; we use the display aspect so
// the vertical-FOV projection (D3DXMatrixPerspectiveFovRH) becomes Hor+.
void __fastcall EGameCamera_InitDefaults(EGameCamera* self, void* /*edx*/) {
    self->nearZ = 1.0f;
    self->farZ = 300.0f;
    self->fovDeg = 50.0f;
    self->aspect = ws::CameraAspect();  // was 4.0f / 3.0f
    self->unk5D68 = 3.0f;
    self->unk5E24 = 0x2657D677u;
    self->unk5DA8 = 0;
    self->unk5DE8 = 1;
    self->unk5DAC = 0;
    self->unk5DD8 = 0;
    self->unk5DD9 = 0;
    self->unk5E0C = 0;
    self->unk5DF4 = 0.0f;
    self->fovOffset = 0.0f;
    self->unk5DFC = 0.0f;
    self->aspectOffset = 0.0f;
    self->unk5E28 = -1;
    self->unk5E14 = 0;
    self->unk5E1C = 0;
    self->unk5D9C = 1.0f;
    EGameCamera_ApplyPerspective(self, true);
}
PTLE_REIMPL(addr::EGameCamera_InitDefaults, EGameCamera_InitDefaults, "55 8B EC 51 89 4D FC 8B 45 FC C7 80 60 5D 00 00");
