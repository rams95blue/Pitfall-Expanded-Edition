// Screen-space ambient occlusion (and FXAA) for the 3D view.
//
// The game draws everything straight into the back buffer: the sky window (near plane 50), the
// world window (EGameCamera: near 1, far 300, a right-handed perspective whose rows go to VS
// constants c24..c27), then Clear(ZBUFFER) for the HUD's 3D window (hearts, item icons), then the
// 2D layer (pretransformed quads through DrawIndexedPrimitiveUP), then Present.
//
// D3D9 cannot read the automatic depth buffer, so it is replaced with an INTZ depth texture of the
// same size (the "INTZ" FOURCC: a D24S8 depth-stencil that can also be sampled; supported by every
// D3D10-class GPU, Wine and DXVK). Right before the HUD window clears depth (or before the 2D layer
// or Present, whichever comes first), the occlusion is computed from that depth at half resolution
// and multiplied into the back buffer over the 3D window, using the world projection captured
// from c24..c27.
//
// With MSAA the back buffer needs a multisampled depth buffer, and D3D9 cannot sample one (nor
// resolve depth into a texture). Then the game keeps its own multisampled depth buffer, and every
// opaque 3D draw (depth test and depth write on, drawn into the back buffer) is issued a second
// time into a single-sample INTZ texture with colour writes off: a depth-only copy of the scene
// that the AO pass reads. Depth clears are mirrored too. AO is then computed per pixel (not per
// sample) and multiplied into the multisampled image. That costs one extra depth-only draw per
// opaque draw call, which adds up in wide views with a long draw distance, so when the driver
// supports it the copy is done instead with the "RESZ" depth resolve (an AMD extension that DXVK
// and Wine also implement): bind the INTZ texture, draw one dummy point, then set
// D3DRS_POINTSIZE to the magic value 0x7FA05000, and the driver resolves the multisampled depth
// buffer into the texture in one step. [Graphics] AODepthCopy = 0 auto, 1 resolve, 2 redraw.
//
// The shaders are HLSL (ssao_shaders.h) compiled ahead of time (tools/shaders/build.sh) into
// ssao_shaders_bin.h, so no shader compiler is needed at runtime.
//
// [Graphics] AmbientOcclusion=1, AOStrength, AORadius, FXAA=1
#include <d3d9.h>
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "ssao_shaders_bin.h"

namespace ssao {
namespace {

constexpr D3DFORMAT kINTZ = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));

using SetVSC_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, const float*, UINT);
using Clear_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD);
using DIPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*, D3DFORMAT, const void*, UINT);
using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
using SetDS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DSurface9*);
using SetRT_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, IDirect3DSurface9*);
using DP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using DPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);

SetVSC_t oVSC;
Clear_t oClear;
DIPUP_t oDIPUP;
Present_t oPresent;
SetDS_t oSetDS;
SetRT_t oSetRT;
DP_t oDP;
DIP_t oDIP;
DPUP_t oDPUP;

IDirect3DDevice9* g_dev = nullptr;
bool g_supported = false;     // INTZ available
bool g_active = false;        // resources for this device/size exist and INTZ is the depth buffer
UINT g_w = 0, g_h = 0;
const char* g_status = "not started";
bool g_msaa = false;          // the back buffer is multisampled
bool g_mirror = false;        // MSAA: depth is copied by re-drawing opaque geometry into g_depthSurf
int g_aoDebugMode = 1;   // [Debug] AOTest view value: 1 occlusion, 2 distance stripes
bool g_resz = false;          // MSAA: depth is copied with the RESZ resolve instead (g_mirror false)
bool g_reszSupported = false;
constexpr D3DFORMAT kRESZ = static_cast<D3DFORMAT>(MAKEFOURCC('R', 'E', 'S', 'Z'));
constexpr DWORD kReszCode = 0x7FA05000;
IDirect3DSurface9* g_bb = nullptr;      // back buffer (identity only, not referenced)
IDirect3DSurface9* g_curRT = nullptr;   // current render target 0 / depth surface (tracked)
IDirect3DSurface9* g_curDS = nullptr;

// device-lifetime resources
IDirect3DVertexShader9* g_vs = nullptr;
IDirect3DPixelShader9* g_psAO = nullptr;   // the one for the current quality (one of g_psAOq)
IDirect3DPixelShader9* g_psAOq[3] = {};    // 6, 8, 12 samples
IDirect3DPixelShader9* g_psComp = nullptr;
IDirect3DPixelShader9* g_psFxaa = nullptr;
IDirect3DVertexDeclaration9* g_decl = nullptr;
IDirect3DVertexBuffer9* g_vb = nullptr;  // managed
// default-pool resources (released around Reset)
IDirect3DTexture9* g_depthTex = nullptr;
IDirect3DSurface9* g_depthSurf = nullptr;
IDirect3DSurface9* g_autoDS = nullptr;
IDirect3DTexture9* g_aoTex = nullptr;
IDirect3DSurface9* g_aoSurf = nullptr;
IDirect3DTexture9* g_colorTex = nullptr;
IDirect3DSurface9* g_colorSurf = nullptr;
IDirect3DStateBlock9* g_sb = nullptr;

// per frame
float g_proj[16];      // c24..c27 of the last perspective projection uploaded this frame
D3DVIEWPORT9 g_projVP; // the viewport it was drawn with
bool g_pending = false, g_done = false;

template <class T>
void Rel(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

void ReleaseDefault() {
    if (g_autoDS) {
        oSetDS(g_dev, g_autoDS);  // Reset needs our depth texture unbound
        g_curDS = g_autoDS;
        Rel(g_autoDS);
    }
    g_mirror = false;
    g_resz = false;
    g_msaa = false;
    g_bb = nullptr;
    Rel(g_depthSurf);
    Rel(g_depthTex);
    Rel(g_aoSurf);
    Rel(g_aoTex);
    Rel(g_colorSurf);
    Rel(g_colorTex);
    Rel(g_sb);
    g_active = false;
}

bool CreateShared() {
    if (g_vs) return true;
    if (FAILED(g_dev->CreateVertexShader(reinterpret_cast<const DWORD*>(kVS_bin), &g_vs)) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kAO6_bin), &g_psAOq[0])) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kAO8_bin), &g_psAOq[1])) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kAO_bin), &g_psAOq[2])) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kComposite_bin), &g_psComp)) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kFXAA_bin), &g_psFxaa))) {
        g_status = "the GPU rejected the shaders (needs shader model 3)";
        return false;
    }
    g_psAO = g_psAOq[2];
    const D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0}, D3DDECL_END()};
    if (FAILED(g_dev->CreateVertexDeclaration(el, &g_decl))) return false;
    if (FAILED(g_dev->CreateVertexBuffer(4 * 8, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &g_vb, nullptr))) return false;
    float* v = nullptr;
    if (FAILED(g_vb->Lock(0, 0, reinterpret_cast<void**>(&v), 0))) return false;
    const float q[8] = {-1, 1, 1, 1, -1, -1, 1, -1};  // triangle strip
    std::memcpy(v, q, sizeof(q));
    g_vb->Unlock();
    return true;
}

// Every state the passes touch, recorded once so Capture() saves exactly those and Apply()
// restores them (stream source included, without going through anyone's SetStreamSource hook).
bool CreateStateBlock() {
    if (FAILED(g_dev->BeginStateBlock())) return false;
    IDirect3DDevice9* d = g_dev;
    d->SetVertexShader(g_vs);
    d->SetPixelShader(g_psAO);
    d->SetVertexDeclaration(g_decl);
    d->SetStreamSource(0, g_vb, 0, 8);
    const float zero[4 * 5] = {};
    d->SetVertexShaderConstantF(0, zero, 2);
    d->SetPixelShaderConstantF(0, zero, 5);
    for (DWORD s = 0; s < 3; ++s) {
        d->SetTexture(s, nullptr);
        d->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        d->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        d->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        d->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        d->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        d->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, 0);
    }
    static const D3DRENDERSTATETYPE rs[] = {D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHATESTENABLE, D3DRS_ALPHABLENDENABLE,
                                            D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP, D3DRS_CULLMODE, D3DRS_FOGENABLE,
                                            D3DRS_STENCILENABLE, D3DRS_SCISSORTESTENABLE, D3DRS_COLORWRITEENABLE, D3DRS_SRGBWRITEENABLE,
                                            D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_FILLMODE, D3DRS_CLIPPLANEENABLE};
    for (D3DRENDERSTATETYPE r : rs) d->SetRenderState(r, 0);
    D3DVIEWPORT9 vp = {0, 0, 1, 1, 0, 1};
    d->SetViewport(&vp);
    return SUCCEEDED(d->EndStateBlock(&g_sb));
}

void CreateDefault() {
    if (!g_supported || !g_dev) return;
    IDirect3DSurface9* bb = nullptr;
    if (FAILED(g_dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    D3DSURFACE_DESC bd;
    bb->GetDesc(&bd);
    bb->Release();
    const bool msaa = bd.MultiSampleType != D3DMULTISAMPLE_NONE;
    IDirect3DSurface9* ds = nullptr;
    if (FAILED(g_dev->GetDepthStencilSurface(&ds)) || !ds) {
        g_status = "off: the game has no depth buffer";
        return;
    }
    g_w = bd.Width;
    g_h = bd.Height;
    const UINT aw = (g_w + 1) / 2, ah = (g_h + 1) / 2;
    if (!CreateShared() ||
        FAILED(g_dev->CreateTexture(g_w, g_h, 1, D3DUSAGE_DEPTHSTENCIL, kINTZ, D3DPOOL_DEFAULT, &g_depthTex, nullptr)) ||
        FAILED(g_depthTex->GetSurfaceLevel(0, &g_depthSurf)) ||
        FAILED(g_dev->CreateTexture(aw, ah, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &g_aoTex, nullptr)) ||
        FAILED(g_aoTex->GetSurfaceLevel(0, &g_aoSurf)) ||
        FAILED(g_dev->CreateTexture(g_w, g_h, 1, D3DUSAGE_RENDERTARGET, bd.Format, D3DPOOL_DEFAULT, &g_colorTex, nullptr)) ||
        FAILED(g_colorTex->GetSurfaceLevel(0, &g_colorSurf)) || !CreateStateBlock()) {
        if (!strstr(g_status, "shader")) g_status = "off: could not create the render targets";
        LOG("ssao: resource creation failed (%s)", g_status);
        ds->Release();
        ReleaseDefault();
        return;
    }
    g_autoDS = ds;
    g_bb = nullptr;
    if (SUCCEEDED(g_dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &g_bb))) g_bb->Release();
    g_curRT = nullptr;
    if (SUCCEEDED(g_dev->GetRenderTarget(0, &g_curRT)) && g_curRT) g_curRT->Release();
    g_msaa = msaa;
    g_resz = msaa && g_reszSupported && g_cfg.aoDepthCopy != 2;
    g_mirror = msaa && !g_resz;
    if (msaa) {
        g_curDS = ds;  // the game keeps its multisampled depth buffer
    } else {
        oSetDS(g_dev, g_depthSurf);
        g_curDS = g_depthSurf;
    }
    g_active = true;
    g_status = !msaa ? "on" : g_resz ? "on (with MSAA: depth resolve)" : "on (with MSAA: depth copy pass)";
    LOG("ssao: active, %ux%u depth texture (INTZ%s), AO buffer %ux%u", g_w, g_h,
        !msaa ? "" : g_resz ? ", resolved from the MSAA depth buffer (RESZ)" : ", redrawn from the MSAA scene", aw, ah);
}

void SetQuad(const D3DVIEWPORT9& vp, float scale) {
    // viewport in target pixels (scale 0.5 for the half-resolution AO target)
    D3DVIEWPORT9 v = vp;
    v.X = static_cast<DWORD>(vp.X * scale);
    v.Y = static_cast<DWORD>(vp.Y * scale);
    v.Width = static_cast<DWORD>(std::ceil(vp.Width * scale));
    v.Height = static_cast<DWORD>(std::ceil(vp.Height * scale));
    v.MinZ = 0;
    v.MaxZ = 1;
    g_dev->SetViewport(&v);
    const float c[8] = {-1.0f / v.Width, 1.0f / v.Height, 0, 0,
                        static_cast<float>(vp.Width) / g_w, static_cast<float>(vp.Height) / g_h,
                        static_cast<float>(vp.X) / g_w, static_cast<float>(vp.Y) / g_h};
    g_dev->SetVertexShaderConstantF(0, c, 2);
}

// 1 = auto: only without MSAA (on top of 8x MSAA it costs a full resolve and a pass for little)
bool FxaaOn() { return g_cfg.fxaa == 2 || (g_cfg.fxaa == 1 && !g_msaa); }

void Run() {
    if (!g_active || !g_pending || (!g_cfg.ao && !FxaaOn())) {
        g_done = true;
        return;
    }
    IDirect3DDevice9* d = g_dev;
    IDirect3DSurface9 *rt = nullptr, *ds = nullptr;
    if (FAILED(d->GetRenderTarget(0, &rt)) || !rt) return;
    d->GetDepthStencilSurface(&ds);
    D3DSURFACE_DESC rd;
    rt->GetDesc(&rd);
    if (ds != ((g_mirror || g_resz) ? g_autoDS : g_depthSurf) || rd.Width != g_w || rd.Height != g_h) {
        // another target (the hi-res water's reflection, a character shadow): not the main view
        // yet, so keep waiting for it (this used to end the frame's AO whenever water was in view)
        rt->Release();
        if (ds) ds->Release();
        return;
    }
    g_done = true;
    g_sb->Capture();

    if (g_resz && g_cfg.ao) {  // multisampled depth -> g_depthTex (see the header)
        DWORD ps = 0, fvf = 0;
        d->GetRenderState(D3DRS_POINTSIZE, &ps);
        d->GetFVF(&fvf);
        d->SetVertexShader(nullptr);
        d->SetPixelShader(nullptr);
        d->SetFVF(D3DFVF_XYZ);
        d->SetTexture(0, g_depthTex);
        d->SetRenderState(D3DRS_ZENABLE, FALSE);
        d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
        const float pt[3] = {0, 0, 0};
        d->DrawPrimitiveUP(D3DPT_POINTLIST, 1, pt, sizeof(pt));
        d->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
        d->SetRenderState(D3DRS_ZENABLE, TRUE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        d->SetRenderState(D3DRS_POINTSIZE, kReszCode);
        d->SetRenderState(D3DRS_POINTSIZE, ps);
        d->SetTexture(0, nullptr);
        d->SetFVF(fvf);
    }

    const D3DVIEWPORT9& vp = g_projVP;
    d->SetVertexShader(g_vs);
    d->SetVertexDeclaration(g_decl);
    d->SetStreamSource(0, g_vb, 0, 8);
    d->SetRenderState(D3DRS_ZENABLE, FALSE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    d->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    for (DWORD s = 0; s < 3; ++s) {
        d->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        d->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        d->SetSamplerState(s, D3DSAMP_MINFILTER, s == 2 ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        d->SetSamplerState(s, D3DSAMP_MAGFILTER, s == 2 ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        d->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        d->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, 0);
    }

    if (g_cfg.ao) {
        // projection: c26 = (0, 0, A, B), c24.x / c25.y = x / y scale
        const float A = g_proj[10], B = g_proj[11], px = g_proj[0], py = g_proj[5];
        const float aw = static_cast<float>((g_w + 1) / 2), ah = static_cast<float>((g_h + 1) / 2);
        const float farZ = std::fabs(1.0f + A) > 1e-6f ? B / (1.0f + A) : 1e6f;
        // AO is a close-range effect: fade it out by a fixed distance (not the far plane, which
        // the draw-distance setting moves out to 4x), where it is sub-pixel noise anyway
        const float fadeEnd = std::fmin(farZ * 0.6f, 140.0f), fadeStart = fadeEnd * 0.4f;
        const float wx = static_cast<float>(vp.Width) / g_w, wy = static_cast<float>(vp.Height) / g_h;
        const float pc[4 * 5] = {
            A, B, 1.0f / px, 1.0f / py,
            1.0f / g_w, 1.0f / g_h, g_cfg.aoRadius, 1.6f,
            fadeStart, fadeEnd, 0.12f, 0.08f,
            1.0f / aw, 1.0f / ah, g_cfg.aoStrength, g_cfg.aoDebugView ? static_cast<float>(g_aoDebugMode) : 0.0f,
            static_cast<float>(vp.X) / g_w, static_cast<float>(vp.Y) / g_h, 1.0f / wx, 1.0f / wy,
        };
        d->SetPixelShaderConstantF(0, pc, 5);
        d->SetDepthStencilSurface(nullptr);
        d->SetTexture(0, g_depthTex);

        // pass 1: occlusion at half resolution
        d->SetRenderTarget(0, g_aoSurf);
        SetQuad(vp, 0.5f);
        d->SetPixelShader(g_psAOq[g_cfg.aoQuality < 0 ? 0 : g_cfg.aoQuality > 2 ? 2 : g_cfg.aoQuality]);
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);

        // pass 2: blur + multiply into the back buffer
        d->SetRenderTarget(0, rt);
        SetQuad(vp, 1.0f);
        d->SetTexture(1, g_aoTex);
        if (!g_cfg.aoDebugView) {
            d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO);
            d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
        }
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
        d->SetPixelShader(g_psComp);
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        d->SetTexture(0, nullptr);
        d->SetTexture(1, nullptr);
    }

    if (FxaaOn()) {
        RECT r = {static_cast<LONG>(vp.X), static_cast<LONG>(vp.Y), static_cast<LONG>(vp.X + vp.Width), static_cast<LONG>(vp.Y + vp.Height)};
        d->SetRenderTarget(0, rt);
        if (SUCCEEDED(d->StretchRect(rt, &r, g_colorSurf, &r, D3DTEXF_NONE))) {
            d->SetDepthStencilSurface(nullptr);
            SetQuad(vp, 1.0f);
            const float c[4] = {1.0f / g_w, 1.0f / g_h, 0, 0};
            d->SetPixelShaderConstantF(0, c, 1);
            d->SetTexture(2, g_colorTex);
            d->SetPixelShader(g_psFxaa);
            d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
            d->SetTexture(2, nullptr);
        }
    }

    d->SetRenderTarget(0, rt);
    d->SetDepthStencilSurface(ds);
    g_sb->Apply();
    rt->Release();
    ds->Release();
}

// ---------------------------------------------------------------- hooks
HRESULT STDMETHODCALLTYPE VSC_H(IDirect3DDevice9* d, UINT r, const float* f, UINT n) {
    // the 3D windows upload their projection to c24..c27 (render 0x6A0762)
    // (only into the back buffer: the hi-res water renders its reflection into a render surface
    // with a mirrored camera, which must not replace the main view's projection)
    if (r == 24 && n >= 4 && f && !g_done && (!g_bb || g_curRT == g_bb) && std::fabs(f[14] + 1.0f) < 1e-3f && std::fabs(f[15]) < 1e-4f && f[11] < 0.0f) {
        std::memcpy(g_proj, f, sizeof(g_proj));
        d->GetViewport(&g_projVP);
        g_pending = true;
    }
    return oVSC(d, r, f, n);
}

// ---- MSAA depth copy: run a draw (or clear) again into the INTZ texture, depth only
bool Mirroring() { return g_mirror && g_active && g_cfg.ao && !g_done && g_curRT == g_bb && g_curDS == g_autoDS; }

bool DepthWriting(IDirect3DDevice9* d) {
    DWORD z = 0, zw = 0;
    d->GetRenderState(D3DRS_ZENABLE, &z);
    d->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    return z && zw;
}

struct DepthOnly {  // binds the single-sample targets for one call, then puts everything back
    IDirect3DDevice9* d;
    D3DVIEWPORT9 vp;
    DWORD cw = 0xF;
    explicit DepthOnly(IDirect3DDevice9* dev) : d(dev) {
        d->GetViewport(&vp);
        d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
        oSetRT(d, 0, g_colorSurf);  // resets the viewport, restored below
        oSetDS(d, g_depthSurf);
        d->SetViewport(&vp);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    }
    ~DepthOnly() {
        oSetRT(d, 0, g_bb);
        oSetDS(d, g_autoDS);
        d->SetViewport(&vp);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, cw);
    }
};

HRESULT STDMETHODCALLTYPE Clear_H(IDirect3DDevice9* d, DWORD n, const D3DRECT* rc, DWORD flags, D3DCOLOR c, float z, DWORD s) {
    if ((flags & D3DCLEAR_ZBUFFER) && !(flags & D3DCLEAR_TARGET) && g_pending && !g_done) Run();
    if ((flags & D3DCLEAR_ZBUFFER) && Mirroring()) {
        DepthOnly dz(d);
        oClear(d, n, rc, flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL), c, z, s);
    }
    return oClear(d, n, rc, flags, c, z, s);
}

HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT sv, UINT pc) {
    const HRESULT hr = oDP(d, t, sv, pc);
    if (Mirroring() && DepthWriting(d)) {
        DepthOnly dz(d);
        oDP(d, t, sv, pc);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT bv, UINT mi, UINT nv, UINT si, UINT pc) {
    const HRESULT hr = oDIP(d, t, bv, mi, nv, si, pc);
    if (Mirroring() && DepthWriting(d)) {
        DepthOnly dz(d);
        oDIP(d, t, bv, mi, nv, si, pc);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE DPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT pc, const void* v, UINT stride) {
    const HRESULT hr = oDPUP(d, t, pc, v, stride);
    if (stride != 28 && Mirroring() && DepthWriting(d)) {
        DepthOnly dz(d);
        oDPUP(d, t, pc, v, stride);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE SetRT_H(IDirect3DDevice9* d, DWORD i, IDirect3DSurface9* s) {
    if (i == 0) g_curRT = s;
    return oSetRT(d, i, s);
}

HRESULT STDMETHODCALLTYPE DIPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT mi, UINT nv, UINT pc, const void* idx, D3DFORMAT f,
                                  const void* v, UINT stride) {
    if (g_pending && !g_done && stride == 28) Run();  // 2D layer: FVF 0x144 (XYZRHW, DIFFUSE, TEX1)
    const HRESULT hr = oDIPUP(d, t, mi, nv, pc, idx, f, v, stride);
    if (stride != 28 && Mirroring() && DepthWriting(d)) {
        DepthOnly dz(d);
        oDIPUP(d, t, mi, nv, pc, idx, f, v, stride);
    }
    return hr;
}

// [Debug] DumpKey=1 and AOTest=strength,view[,radius,fxaa]: re-read once a second (A/B screenshots)
void DebugOverride() {
    static DWORD next = 0;
    if (!g_cfg.debugDumpKey || GetTickCount() < next) return;
    next = GetTickCount() + 1000;
    char buf[64];
    GetPrivateProfileStringA("Debug", "AOTest", "", buf, sizeof(buf), ConfigPath());
    float st = -1, view = -1, rad = -1, fx = -1;
    if (sscanf(buf, "%f,%f,%f,%f", &st, &view, &rad, &fx) < 1) return;
    if (st >= 0) g_cfg.aoStrength = st;
    if (view >= 0) g_cfg.aoDebugView = view > 0, g_aoDebugMode = static_cast<int>(view);
    if (rad > 0) g_cfg.aoRadius = rad;
    if (fx >= 0) g_cfg.fxaa = static_cast<int>(fx);
}

HRESULT STDMETHODCALLTYPE Present_H(IDirect3DDevice9* d, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    if (g_pending && !g_done && d == g_dev) {
        // the game has ended its scene by now; drawing outside one is dropped by strict drivers
        const HRESULT begin = d->BeginScene();
        Run();
        if (SUCCEEDED(begin)) d->EndScene();
    }
    DebugOverride();
    g_pending = g_done = false;
    return oPresent(d, a, b, w, r);
}

HRESULT STDMETHODCALLTYPE SetDS_H(IDirect3DDevice9* d, IDirect3DSurface9* s) {
    // the game putting its depth buffer back: without MSAA that is now our INTZ texture. With MSAA
    // (redraw or RESZ) the game keeps its own multisampled one; 0.12 swapped it in the RESZ case
    // too, which paired a single-sample depth buffer with the multisampled back buffer: draws that
    // strict drivers drop (characters, the F1 menu) or depth-test wrongly.
    if (g_active && !g_msaa && s && s == g_autoDS) s = g_depthSurf;
    g_curDS = s;
    return oSetDS(d, s);
}

}  // namespace

const char* Status() { return g_status; }

void OnDevice(IDirect3DDevice9* dev) {
    if (oPresent) {
        // a second device (the hooks are on the shared vtable already): move the resources over
        if (dev != g_dev) {
            if (g_dev) {
                ReleaseDefault();
                g_psAO = nullptr;
                Rel(g_vs), Rel(g_psAOq[0]), Rel(g_psAOq[1]), Rel(g_psAOq[2]), Rel(g_psComp), Rel(g_psFxaa), Rel(g_decl), Rel(g_vb);
            }
            g_dev = dev;
            g_pending = g_done = false;
            LOG("ssao: new device %p", static_cast<void*>(dev));
            if (g_supported && (g_cfg.ao || g_cfg.fxaa)) CreateDefault();
        }
        return;
    }
    g_dev = dev;
    IDirect3D9* d3d = nullptr;
    D3DDEVICE_CREATION_PARAMETERS cp;
    D3DDISPLAYMODE mode;
    if (SUCCEEDED(dev->GetDirect3D(&d3d)) && SUCCEEDED(dev->GetCreationParameters(&cp)) &&
        SUCCEEDED(d3d->GetAdapterDisplayMode(cp.AdapterOrdinal, &mode)))
    {
        g_supported = SUCCEEDED(d3d->CheckDeviceFormat(cp.AdapterOrdinal, cp.DeviceType, mode.Format, D3DUSAGE_DEPTHSTENCIL,
                                                       D3DRTYPE_TEXTURE, kINTZ));
        g_reszSupported = g_cfg.aoDepthCopy != 2 &&
                          SUCCEEDED(d3d->CheckDeviceFormat(cp.AdapterOrdinal, cp.DeviceType, mode.Format, D3DUSAGE_RENDERTARGET,
                                                           D3DRTYPE_SURFACE, kRESZ));
        LOG("ssao: INTZ %s, RESZ depth resolve %s", g_supported ? "yes" : "no", g_reszSupported ? "yes" : "no");
    }
    if (d3d) d3d->Release();
    oVSC = reinterpret_cast<SetVSC_t>(patch::VtableSwap(dev, 94, reinterpret_cast<void*>(&VSC_H)));
    oClear = reinterpret_cast<Clear_t>(patch::VtableSwap(dev, 43, reinterpret_cast<void*>(&Clear_H)));
    oDIPUP = reinterpret_cast<DIPUP_t>(patch::VtableSwap(dev, 84, reinterpret_cast<void*>(&DIPUP_H)));
    oPresent = reinterpret_cast<Present_t>(patch::VtableSwap(dev, 17, reinterpret_cast<void*>(&Present_H)));
    oSetDS = reinterpret_cast<SetDS_t>(patch::VtableSwap(dev, 39, reinterpret_cast<void*>(&SetDS_H)));
    oSetRT = reinterpret_cast<SetRT_t>(patch::VtableSwap(dev, 37, reinterpret_cast<void*>(&SetRT_H)));
    oDP = reinterpret_cast<DP_t>(patch::VtableSwap(dev, 81, reinterpret_cast<void*>(&DP_H)));
    oDIP = reinterpret_cast<DIP_t>(patch::VtableSwap(dev, 82, reinterpret_cast<void*>(&DIP_H)));
    oDPUP = reinterpret_cast<DPUP_t>(patch::VtableSwap(dev, 83, reinterpret_cast<void*>(&DPUP_H)));
    if (!g_supported) {
        g_status = "off: the GPU/driver has no readable depth format (INTZ)";
        LOG("ssao: INTZ depth textures not supported, ambient occlusion off");
        return;
    }
    if (g_cfg.ao || g_cfg.fxaa) CreateDefault();
}

void BeforeReset() {
    if (g_dev) ReleaseDefault();
}

void AfterReset() {
    if (g_dev && (g_cfg.ao || g_cfg.fxaa)) CreateDefault();
}

// menu toggles: create the resources on demand (they are only made when AO or FXAA is on)
void Refresh() {
    if (g_dev && !g_active && g_supported && (g_cfg.ao || g_cfg.fxaa)) CreateDefault();
}

}  // namespace ssao
