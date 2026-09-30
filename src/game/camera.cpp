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

// 0x647280  EGameCamera::ApplyPerspective(bool updateChildren)   thiscall, ret 4
// Pushes fov/aspect/near/far into the embedded ECamera (+0x10) through its vslot 9
// (ECamera::SetPerspective -> D3DXMatrixPerspectiveFovRH), then copies nearZ into every
// attached object (+0x120) and refreshes it. 21 callers (gameplay + cutscene cameras), so
// the FOV offset from the menu applies live.
namespace {
using SetPerspective_t = void(__thiscall*)(void*, float, float, float, float);
using Refresh_t = void(__thiscall*)(void*);
const auto EObj_RefreshNearPlane = reinterpret_cast<Refresh_t>(0x677870);
struct CameraChildNode {
    void* object;  // +0
    void* unk4;    // +4
    CameraChildNode* next;  // +8
};
}  // namespace

void __fastcall EGameCamera_ApplyPerspectiveImpl(EGameCamera* self, void* /*edx*/, bool updateChildren) {
    void* cam = reinterpret_cast<char*>(self) + 0x10;
    auto setPerspective = reinterpret_cast<SetPerspective_t>((*reinterpret_cast<void***>(cam))[9]);
    setPerspective(cam, self->fovDeg + self->fovOffset + ws::FovExtra(), self->aspect + self->aspectOffset,
                   self->nearZ, self->farZ);
    if (!updateChildren) return;
    auto* node = *reinterpret_cast<CameraChildNode**>(reinterpret_cast<char*>(self) + 0x5CD0);
    while (node) {
        CameraChildNode* next = node->next;
        *reinterpret_cast<float*>(static_cast<char*>(node->object) + 0x120) = self->nearZ;
        EObj_RefreshNearPlane(node->object);
        node = next;
    }
}
PTLE_REIMPL(addr::EGameCamera_ApplyPerspective, EGameCamera_ApplyPerspectiveImpl,
            "55 8B EC 83 EC 14 89 4D EC 8B 45 EC 8B 88 64 5D 00 00");
