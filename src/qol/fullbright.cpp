// Debug: full bright (0.53, like the Source engine's mat_fullbright 1). Every draw of the fixed-function
// pixel pipeline (the world, characters, objects: the game's vertex shaders feed it) shows its texture
// alone: no baked vertex light, no light map stage, no shading.
// Draws with a pixel shader get a texture-only one of ours; untextured draws are left as they are. F1 > Developer, or the
// command file's "fullbright".
#include <d3d9.h>
#include <windows.h>

#include "../core/log.h"
#include "../core/patch.h"

namespace ssao { bool InOwnPass(); }
namespace water { bool DrawingWater(); }
namespace fullbright {
namespace {

volatile bool g_on = false;
bool g_suspended = false;  // render thread
using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using DP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
using DIPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*, D3DFORMAT, const void*, UINT);
using DPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
DIP_t oDIP = nullptr;
DP_t oDP = nullptr;
DIPUP_t oDIPUP = nullptr;
DPUP_t oDPUP = nullptr;

struct Saved {
    bool on = false;
    DWORD op0 = 0, a10 = 0, op1 = 0, aop0 = 0, aa10 = 0;
    IDirect3DPixelShader9* ps = nullptr;  // a shader-coloured draw: its shader, swapped for ours
};
// texture 0 alone, hand-assembled: ps_2_0 (fixed-function and vs_1/2 vertex shaders: t0) and ps_3_0
// (vs_3_0 ones: texcoord0)
const DWORD kPs20[] = {0xFFFF0200, 0x0200001F, 0x80000000, 0xB0030000, 0x0200001F, 0x90000000, 0xA00F0800,
                       0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800, 0x02000001, 0x800F0800, 0x80E40000, 0x0000FFFF};
const DWORD kPs30[] = {0xFFFF0300, 0x0200001F, 0x80000005, 0x90030000, 0x0200001F, 0x90000000, 0xA00F0800,
                       0x03000042, 0x800F0000, 0x90E40000, 0xA0E40800, 0x02000001, 0x800F0800, 0x80E40000, 0x0000FFFF};
IDirect3DPixelShader9 *g_ps20 = nullptr, *g_ps30 = nullptr;
IDirect3DDevice9* g_psDev = nullptr;
bool Vs30(IDirect3DDevice9* d) {
    IDirect3DVertexShader9* vs = nullptr;
    if (FAILED(d->GetVertexShader(&vs)) || !vs) return false;
    UINT size = 0;  // (GetFunction wants the whole size: asked first)
    bool v3 = false;
    if (SUCCEEDED(vs->GetFunction(nullptr, &size)) && size >= 4) {
        DWORD* buf = new DWORD[size / 4 + 1];
        if (SUCCEEDED(vs->GetFunction(buf, &size))) v3 = (buf[0] & 0xFFFF) >= 0x0300;
        delete[] buf;
    }
    vs->Release();
    return v3;
}
Saved Begin(IDirect3DDevice9* d) {
    Saved s;
    if (!g_on || g_suspended || ssao::InOwnPass() || water::DrawingWater()) return s;  // (nor the hi-res water)  // (and not the post effects' own passes)  // (the overlay's own drawing: ImGui colours its text by vertex colour)
    IDirect3DBaseTexture9* t = nullptr;  // untextured draws (fades, flat colour) stay as they are
    const bool tex = SUCCEEDED(d->GetTexture(0, &t)) && t;
    if (t) t->Release();
    if (!tex) return s;
    IDirect3DPixelShader9* ps = nullptr;
    if (SUCCEEDED(d->GetPixelShader(&ps)) && ps) {
        // a shader-coloured draw (the world's light maps): texture 0 alone through our shader
        if (d != g_psDev) g_ps20 = g_ps30 = nullptr, g_psDev = d;
        if (!g_ps20) d->CreatePixelShader(kPs20, &g_ps20);
        if (!g_ps30) d->CreatePixelShader(kPs30, &g_ps30);
        IDirect3DPixelShader9* mine = Vs30(d) ? g_ps30 : g_ps20;
        if (!mine) {
            ps->Release();
            return s;
        }
        s.on = true;
        s.ps = ps;  // (the reference is released in End)
        d->SetPixelShader(mine);
        return s;
    }
    s.on = true;
    d->GetTextureStageState(0, D3DTSS_COLOROP, &s.op0);
    d->GetTextureStageState(0, D3DTSS_COLORARG1, &s.a10);
    d->GetTextureStageState(1, D3DTSS_COLOROP, &s.op1);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    return s;
}
void End(IDirect3DDevice9* d, const Saved& s) {
    if (!s.on) return;
    if (s.ps) {
        d->SetPixelShader(s.ps);
        s.ps->Release();
        return;
    }
    d->SetTextureStageState(0, D3DTSS_COLOROP, s.op0);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, s.a10);
    d->SetTextureStageState(1, D3DTSS_COLOROP, s.op1);
}

HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT b, UINT mn, UINT nv, UINT st, UINT n) {
    const Saved s = Begin(d);
    const HRESULT hr = oDIP(d, t, b, mn, nv, st, n);
    End(d, s);
    return hr;
}
HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT st, UINT n) {
    const Saved s = Begin(d);
    const HRESULT hr = oDP(d, t, st, n);
    End(d, s);
    return hr;
}
HRESULT STDMETHODCALLTYPE DIPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT mn, UINT nv, UINT n, const void* i, D3DFORMAT f, const void* v, UINT sv) {
    const Saved s = Begin(d);
    const HRESULT hr = oDIPUP(d, t, mn, nv, n, i, f, v, sv);
    End(d, s);
    return hr;
}
HRESULT STDMETHODCALLTYPE DPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT n, const void* v, UINT sv) {
    const Saved s = Begin(d);
    const HRESULT hr = oDPUP(d, t, n, v, sv);
    End(d, s);
    return hr;
}

}  // namespace

void OnDevice(IDirect3DDevice9* dev) {
    if (!dev) return;
    patch::DeviceHook(dev, 82, reinterpret_cast<void*>(&DIP_H), &oDIP);
    patch::DeviceHook(dev, 81, reinterpret_cast<void*>(&DP_H), &oDP);
    patch::DeviceHook(dev, 84, reinterpret_cast<void*>(&DIPUP_H), &oDIPUP);
    patch::DeviceHook(dev, 83, reinterpret_cast<void*>(&DPUP_H), &oDPUP);
}
bool On() { return g_on; }
void Suspend(bool s) { g_suspended = s; }
void Set(bool on) {
    if (on == g_on) return;
    g_on = on;
    LOG("fullbright: %s", on ? "on (textures only, no lighting)" : "off");
}

}  // namespace fullbright
