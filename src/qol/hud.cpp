// 4:3 HUD / menu layer on widescreen displays.
//
// The 2D layer (text, menu overlays, prompts, map markers) is drawn by three render-command
// handlers as pretransformed quads (FVF 0x144 = XYZRHW|DIFFUSE|TEX1) with DrawIndexedPrimitiveUP,
// at normalised 0..1 positions times the screen width, i.e. stretched to the full width:
//   cmd 1  0x69C2A0 (DIPUP at 0x69C752)   cmd 9  0x69C760 (0x69CC3B)   cmd 27  0x69E900 (0x69EDD4)
// Here every such quad is squeezed horizontally into the centred 4:3 area. Quads that span the
// whole width (backgrounds, fades, movies) are left alone. The 3D parts of menus and the HUD
// (book, collectible icons) are proper cameras and get their 4:3 look from the SetPerspective
// remap in widescreen.cpp, so text and book line up again.
#include <d3d9.h>
#include <windows.h>

#include <cstring>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/widescreen_state.h"

namespace hud {
namespace {

using DIPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*, D3DFORMAT, const void*, UINT);
DIPUP_t g_orig = nullptr;
std::vector<uint8_t> g_buf;

bool From2DLayer(uintptr_t ret) {
    return (ret >= 0x69C2A0 && ret < 0x69C760) || (ret >= 0x69C760 && ret < 0x69CC60) || (ret >= 0x69E900 && ret < 0x69EE00);
}

HRESULT STDMETHODCALLTYPE DIPUP_Hook(IDirect3DDevice9* dev, D3DPRIMITIVETYPE type, UINT minIdx, UINT numVerts, UINT primCount,
                                     const void* idx, D3DFORMAT idxFmt, const void* verts, UINT stride) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (!g_cfg.hud43 || !g_cfg.widescreen || !verts || stride < 16 || !From2DLayer(ret))
        return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    D3DVIEWPORT9 vp;
    if (FAILED(dev->GetViewport(&vp)) || !vp.Height) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    const float W = static_cast<float>(vp.Width), H = static_cast<float>(vp.Height);
    const float w43 = H * 4.0f / 3.0f;
    if (w43 >= W - 0.5f) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    const UINT n = minIdx + numVerts;
    const auto* src = static_cast<const uint8_t*>(verts);
    float lo = 1e9f, hi = -1e9f;
    for (UINT i = minIdx; i < n; ++i) {
        const float x = *reinterpret_cast<const float*>(src + i * stride);
        if (x < lo) lo = x;
        if (x > hi) hi = x;
    }
    const float x0 = static_cast<float>(vp.X);
    if (lo <= x0 + 1.0f && hi >= x0 + W - 1.0f)  // full-width background / fade / movie
        return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    g_buf.assign(src, src + n * stride);
    const float cx = x0 + W * 0.5f, s = w43 / W;
    for (UINT i = minIdx; i < n; ++i) {
        float& x = *reinterpret_cast<float*>(g_buf.data() + i * stride);
        x = cx + (x - cx) * s;
    }
    return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, g_buf.data(), stride);
}

}  // namespace

void OnDevice(IDirect3DDevice9* dev) {
    if (g_orig) return;
    g_orig = reinterpret_cast<DIPUP_t>(patch::VtableSwap(dev, 84, reinterpret_cast<void*>(&DIPUP_Hook)));
    LOG("hud: 2D layer hook %s (4:3 HUD %s)", g_orig ? "installed" : "FAILED", g_cfg.hud43 ? "on" : "off");
}

}  // namespace hud
