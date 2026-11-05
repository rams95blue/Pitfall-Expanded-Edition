// Decompiled: gameplay camera defaults.
#include <windows.h>

#include <cmath>

#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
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

// The FOV offset from the menu is left out while a cinematic runs when [Display] CutsceneFov=1
// (default): cutscenes are framed for the game's own field of view. camfov::Tick re-applies the
// cameras seen here when a cinematic starts or ends, so the change shows at once.
namespace {
EGameCamera* g_cams[4] = {};
bool g_cineNow = false;
bool g_letterboxNow = false;  // the last camera applied was framed wider than 4:3 (a cutscene's)
void Remember(EGameCamera* c) {
    for (EGameCamera* k : g_cams)
        if (k == c) return;
    for (int i = 3; i > 0; --i) g_cams[i] = g_cams[i - 1];
    g_cams[0] = c;
}
}  // namespace

void __fastcall EGameCamera_ApplyPerspectiveImpl(EGameCamera* self, void* /*edx*/, bool updateChildren) {
    void* cam = reinterpret_cast<char*>(self) + 0x10;
    auto setPerspective = reinterpret_cast<SetPerspective_t>((*reinterpret_cast<void***>(cam))[9]);
    Remember(self);
    // a cinematic: the director running one (g_cineNow), or a camera framed wider than 4:3 (the game's
    // cutscene cameras blend toward a 16:9 letterbox; not every scripted scene asks the director's
    // skip query, so g_cineNow alone missed them: 0.51)
    const bool letterbox = self->aspect + self->aspectOffset > 4.0f / 3.0f + 0.01f;
    g_letterboxNow = letterbox;
    const bool original = g_cfg.cutsceneFov && (g_cineNow || self->unk5E14 || letterbox);
    static int lastOriginal = -1;
    if (g_cfg.cutsceneFov && lastOriginal != (original ? 1 : 0)) {
        lastOriginal = original ? 1 : 0;
        LOG("camfov: %s field of view (cinematic %d, camera flag %d, aspect %.3f)", original ? "the original" : "the offset",
            g_cineNow ? 1 : 0, self->unk5E14 ? 1 : 0, self->aspect + self->aspectOffset);
    }
    setPerspective(cam, self->fovDeg + self->fovOffset + (original ? 0.0f : ws::FovExtra()), self->aspect + self->aspectOffset,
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

namespace cutscenes { bool Active(); }
namespace shadows { void PauseBackdropPatch(); }
namespace camfov {
bool Letterboxed() { return g_letterboxNow; }
// the ECamera (+0x10) of one of the gameplay / cutscene cameras seen applying a perspective
bool IsGameCamera(const void* cam) {
    for (EGameCamera* c : g_cams)
        if (c && reinterpret_cast<const char*>(c) + 0x10 == cam) return true;
    return false;
}
// game thread (Present): a cinematic started or ended -> re-apply the cameras' projections
// The camera's occlusion fade (0x46D110): an object its ray to Harry hits, with flag 0x200 / 0x1000,
// is faded (to nothing for some types). [Display] CameraFade=0 turns the branch at 0x46D57D
// (je over the fade) into a jmp.
void CameraFadePatch() {
    static int applied = -1;
    const int want = g_cfg.cameraFade ? 1 : 0;
    if (want == applied) return;
    static const uint8_t kOrig[6] = {0x0F, 0x84, 0x4B, 0x01, 0x00, 0x00}, kSkip[6] = {0xE9, 0x4C, 0x01, 0x00, 0x00, 0x90};
    if (applied < 0 && std::memcmp(reinterpret_cast<const void*>(0x46D57D), kOrig, 6) != 0) {
        applied = want;  // not the expected code: leave it
        return;
    }
    patch::Write(0x46D57D, want ? kOrig : kSkip, 6);
    applied = want;
}
void Tick() {
    CameraFadePatch();
    shadows::PauseBackdropPatch();
    const bool cine = cutscenes::Active();
    static float lastExtra = 0;
    const float extra = ws::FovExtra();
    static bool lastOption = g_cfg.cutsceneFov;
    // the offset changed, or the option was switched (applies at once, in a cutscene too)
    const bool fovMoved = std::fabs(extra - lastExtra) > 0.05f || lastOption != g_cfg.cutsceneFov;
    if (cine == g_cineNow && !fovMoved) return;
    lastExtra = extra;
    lastOption = g_cfg.cutsceneFov;
    g_cineNow = cine;
    if (!fovMoved && (!g_cfg.cutsceneFov || extra == 0.0f)) return;
    for (EGameCamera*& c : g_cams) {
        if (!c) continue;
        const uintptr_t vt = IsBadReadPtr(c, 0x5E30) ? 0 : *reinterpret_cast<const uintptr_t*>(c);
        if (vt < 0x860000 || vt > 0x8C0000) {  // gone (or reused): forget it
            c = nullptr;
            continue;
        }
        EGameCamera_ApplyPerspectiveImpl(c, nullptr, false);
    }
}
}  // namespace camfov
