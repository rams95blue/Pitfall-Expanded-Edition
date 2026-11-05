// Far see-through layers with the longer draw distance (0.55). Some levels have world geometry the
// game draws see-through and without a depth test, late in the frame (b52's black smoke band: a
// scrolling 128x64 texture on a world mesh, ZENABLE off, alpha blend on). With the game's far plane
// it lies past the clip distance and never shows; with [Display] DrawDistance above 1 it comes into
// range and, with no depth test, is drawn over everything in front of it (a dark dome over the river
// and Harry). [Display] FarLayerDepth=1 (default) gives those draws the depth test, so nearer scenery
// hides them. The sky (drawn first, its model scaled 1500) and everything drawn without the game's
// shaders (HUD, overlay, our own passes) are left as they are.
#include <d3d9.h>
#include <windows.h>

#include <cmath>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace ssao { bool InOwnPass(); }
namespace water { bool DrawingWater(); }
namespace farlayers {
namespace {

using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
DIP_t oDIP = nullptr;

bool Wanted(IDirect3DDevice9* d) {
    if (!g_cfg.farLayerDepth || !(g_cfg.drawDistance > 1.01f) || ssao::InOwnPass() || water::DrawingWater()) return false;
    DWORD z = 1, blend = 0;
    if (FAILED(d->GetRenderState(D3DRS_ZENABLE, &z)) || z != D3DZB_FALSE) return false;
    if (FAILED(d->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend)) || !blend) return false;
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    d->GetVertexShader(&vs);
    d->GetPixelShader(&ps);
    const bool shaders = vs && ps;
    if (vs) vs->Release();
    if (ps) ps->Release();
    if (!shaders) return false;  // (the HUD, movies and the overlay draw with the fixed pipeline)
    float m[4] = {};
    if (FAILED(d->GetVertexShaderConstantF(44, m, 1))) return false;
    const float scale = std::fabs(m[0]) + std::fabs(m[1]) + std::fabs(m[2]);
    return scale > 0.1f && scale < 50.0f;  // the game's model matrix; the sky dome's is scaled 1500
}

HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT b, UINT mn, UINT nv, UINT st, UINT n) {
    if (!Wanted(d)) return oDIP(d, t, b, mn, nv, st, n);
    static int logged = 0;
    if (logged < 3) ++logged, LOG("farlayers: a see-through world draw without depth test (%u triangles): depth test on", n);
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
    const HRESULT hr = oDIP(d, t, b, mn, nv, st, n);
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    return hr;
}

}  // namespace

void OnDevice(IDirect3DDevice9* dev) {
    if (dev) patch::DeviceHook(dev, 82, reinterpret_cast<void*>(&DIP_H), &oDIP);
}

}  // namespace farlayers
