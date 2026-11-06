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
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include <cstdarg>

#include "../core/loadprof.h"
#include "../core/config.h"
#include "../core/log.h"
#include "runway.h"
#include "../core/patch.h"
#include "diag.h"
#include "graphics.h"
#include "postfx.h"
#include "ssao_shaders_bin.h"
#include "ssao.h"
namespace levels { std::string CurrentTitle(); bool InLevel(); }

namespace headlook { bool Grip(float* pos, float* dir); }
namespace wet {
bool Visible();
void Draw(IDirect3DDevice9* d, const float* view, const float* proj);
}  // namespace wet
namespace hud { bool IsUiProjection(const float* c24); bool BookShown(); }

namespace water { void ReleaseQueries(); bool DrawingWater(); }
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
float g_curNear = 1;    // the near plane of the world projection in use (the sky is drawn with 33)
int g_probeErase = 0;
int g_debugView = -1;   // Debug mode view (DebugView), -1 = not read yet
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
IDirect3DPixelShader9* g_psTorch = nullptr;
IDirect3DPixelShader9* g_psFxaa = nullptr;
IDirect3DPixelShader9* g_psProbe = nullptr;
IDirect3DPixelShader9* g_psDump = nullptr;
bool g_reszChecked = false;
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
IDirect3DTexture9* g_maskTex = nullptr;   // see-through coverage of the frame (AO skips it)
IDirect3DSurface9* g_maskSurf = nullptr;
IDirect3DSurface9* g_maskMS = nullptr;     // with MSAA + resolve: the mask drawn multisampled, with the game's depth
bool g_maskUsed = false;                  // drawn into this frame (cleared on first use)
IDirect3DStateBlock9* g_sb = nullptr;
// water reflection update rate (see ReflectionRate)
bool g_inRefl = false, g_reflSkip = false, g_reflHalf = false;
bool g_reflDecide = false;            // a reflection pass begun: decide at its first draw (sharing, budget)
IDirect3DSurface9* g_reflCur = nullptr;
int g_reflCurSlot = 0;
long g_statReflShared = 0, g_statReflBudget = 0;
bool g_bookMode = false;   // the main menu's book is up (no level): the AO pass waits for its 3D draws
int g_bookZDraws = 0;      // depth-writing draws since the book's projection
unsigned g_frameNo = 0;
double g_reflLastSeen = -10;
long g_statReflDraws = 0, g_statReflSkipped = 0;
int g_statReflPasses = 0;
// render-target depth fix (see FixDepthFor)
IDirect3DSurface9* g_rtDepth = nullptr;  // D24S8, single-sample, grown to the largest target seen
UINT g_rtDepthW = 0, g_rtDepthH = 0;
IDirect3DSurface9* g_savedDS = nullptr;  // the game's, while ours stands in (not referenced)
bool g_dsSwapped = false;
bool g_inRun = false;                    // our own passes: leave them alone
IDirect3DSurface9* g_bbId = nullptr;     // back buffer identity (not referenced)

// per frame
float g_proj[16];      // c24..c27 of the last perspective projection uploaded this frame
float g_view[16];      // c36..c39 (view matrix rows) uploaded with it
bool g_viewOk = false;
struct ProjView {
    float proj[16], view[16];
};
ProjView g_pairs[4];  // this frame's projections that came with their view
int g_pairCount = 0;
D3DVIEWPORT9 g_projVP; // the viewport it was drawn with
bool g_pending = false, g_done = false;
int g_statRuns = 0;          // diagnostics: passes run / depth-copy draws since the last Stats()
long g_statMirror = 0;

template <class T>
void Rel(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

// ---- how open the view is (dsmix.cpp: less reverb under the open sky). Two occlusion queries on the
// main view's depth, a few times a second: a quad over the top two thirds of the view at 90% of
// the far distance, counting the pixels where nothing nearer was drawn (sky, the far distance), and
// the same quad with the depth test off (all its pixels). Results are picked up frames later, so
// nothing waits on the GPU.
IDirect3DQuery9* g_skyQ[2] = {};
bool g_skyBusy = false;
DWORD g_skyIssued = 0;
volatile float g_openness = -1;   // 0..1, -1 = not measured
volatile DWORD g_opennessTick = 0;

void SkyQuery(IDirect3DDevice9* d, const D3DVIEWPORT9& vp) {
    if (!g_skyQ[0]) {
        if (FAILED(d->CreateQuery(D3DQUERYTYPE_OCCLUSION, &g_skyQ[0])) || FAILED(d->CreateQuery(D3DQUERYTYPE_OCCLUSION, &g_skyQ[1]))) {
            Rel(g_skyQ[0]);
            Rel(g_skyQ[1]);
            return;
        }
    }
    if (g_skyBusy) {
        DWORD a = 0, b = 0;
        if (g_skyQ[0]->GetData(&a, sizeof(a), 0) != S_OK || g_skyQ[1]->GetData(&b, sizeof(b), 0) != S_OK) {
            if (GetTickCount() - g_skyIssued > 2000) g_skyBusy = false;  // lost: ask again
            return;
        }
        g_skyBusy = false;
        if (b) g_openness = static_cast<float>(a) / b, g_opennessTick = GetTickCount();
    }
    if (GetTickCount() - g_skyIssued < 250) return;
    // the depth of 90% of the far distance: view distance = B / (depth + A)
    const float A = g_proj[10], B = g_proj[11];
    const float farDist = std::fabs(1.0f + A) > 1e-6f ? B / (1.0f + A) : 0.0f;
    if (farDist <= 0) return;
    const float z = B / (0.9f * farDist) - A;
    if (!(z > 0 && z < 1)) return;
    struct V {
        float x, y, z, w;
    };
    const float x0 = static_cast<float>(vp.X) - 0.5f, x1 = static_cast<float>(vp.X + vp.Width) - 0.5f;
    const float y0 = static_cast<float>(vp.Y) - 0.5f, y1 = static_cast<float>(vp.Y) + vp.Height * 0.66f - 0.5f;
    const V q[4] = {{x0, y0, z, 1}, {x1, y0, z, 1}, {x0, y1, z, 1}, {x1, y1, z, 1}};
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetFVF(D3DFVF_XYZRHW);
    d->SetTexture(0, nullptr);
    d->SetRenderState(D3DRS_ZENABLE, TRUE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESS);
    g_skyQ[0]->Issue(D3DISSUE_BEGIN);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V));
    g_skyQ[0]->Issue(D3DISSUE_END);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
    g_skyQ[1]->Issue(D3DISSUE_BEGIN);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V));
    g_skyQ[1]->Issue(D3DISSUE_END);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    d->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    g_skyBusy = true;
    g_skyIssued = GetTickCount();
}

void ReleaseDefault() {
    Rel(g_skyQ[0]);
    Rel(g_skyQ[1]);
    g_skyBusy = false;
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
    Rel(g_maskSurf);
    Rel(g_maskTex);
    Rel(g_maskMS);
    g_maskUsed = false;
    Rel(g_sb);
    Rel(g_rtDepth);
    g_rtDepthW = g_rtDepthH = 0;
    g_dsSwapped = false;
    g_bbId = nullptr;
    postfx::ReleaseDefault();
    g_active = false;
}

bool CreateShared() {
    if (g_vs) return true;
    if (FAILED(g_dev->CreateVertexShader(reinterpret_cast<const DWORD*>(kVS_bin), &g_vs)) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kAO6_bin), &g_psAOq[0])) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kAO8_bin), &g_psAOq[1])) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kAO_bin), &g_psAOq[2])) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kComposite_bin), &g_psComp)) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kTorch_bin), &g_psTorch)) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kFXAA_bin), &g_psFxaa)) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kProbe_bin), &g_psProbe)) ||
        FAILED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(kDump_bin), &g_psDump))) {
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
    for (DWORD s = 0; s < 4; ++s) {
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
        FAILED(g_colorTex->GetSurfaceLevel(0, &g_colorSurf)) ||
        FAILED(g_dev->CreateTexture(g_w, g_h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_maskTex, nullptr)) ||
        FAILED(g_maskTex->GetSurfaceLevel(0, &g_maskSurf)) || !CreateStateBlock()) {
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
    // With MSAA and the depth resolve there is no single-sample depth to test the see-through mask
    // against while the scene is drawn: it was drawn untested, and the sky and clouds behind
    // characters took their occlusion away above the horizon (the "transparent" seam, 0.33..0.37).
    // A multisampled mask target uses the game's own depth buffer, and is resolved before the pass.
    if (g_resz && FAILED(g_dev->CreateRenderTarget(g_w, g_h, D3DFMT_A8R8G8B8, bd.MultiSampleType, bd.MultiSampleQuality, FALSE, &g_maskMS, nullptr)))
        g_maskMS = nullptr;
    if (msaa) {
        g_curDS = ds;  // the game keeps its multisampled depth buffer
    } else {
        oSetDS(g_dev, g_depthSurf);
        g_curDS = g_depthSurf;
    }
    g_active = true;
    g_status = !msaa ? (gfx::MsaaDroppedForAo() ? "on (MSAA swapped for SMAA: this driver cannot resolve MSAA depth)" : "on")
                     : g_resz ? "on (with MSAA: depth resolve)" : "on (with MSAA: depth copy pass, slower)";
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

// Once per device: did the RESZ resolve really fill the texture? Wine (and maybe some drivers)
// accept it and leave the texture empty, which silently turns AO, shafts and DOF off. Draw the
// largest depth at a few points into a 1x1 target, read it back; zero = fall back to the redraw copy.
void CheckResolve(IDirect3DDevice9* d) {
    g_reszChecked = true;
    IDirect3DTexture9* t = nullptr;
    IDirect3DSurface9 *rt = nullptr, *sys = nullptr, *oldRt = nullptr;
    float v = -1;
    if (g_psProbe && SUCCEEDED(d->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr)) &&
        SUCCEEDED(t->GetSurfaceLevel(0, &rt)) &&
        SUCCEEDED(d->CreateOffscreenPlainSurface(1, 1, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr))) {
        IDirect3DSurface9* oldDs = nullptr;
        d->GetRenderTarget(0, &oldRt);
        d->GetDepthStencilSurface(&oldDs);
        IDirect3DPixelShader9* oldPs = nullptr;
        IDirect3DVertexShader9* oldVs = nullptr;
        IDirect3DVertexDeclaration9* oldDecl = nullptr;
        d->GetPixelShader(&oldPs);
        d->GetVertexShader(&oldVs);
        d->GetVertexDeclaration(&oldDecl);
        D3DVIEWPORT9 oldVp;
        d->GetViewport(&oldVp);
        DWORD z = 0, cw = 0, ab = 0;
        d->GetRenderState(D3DRS_ZENABLE, &z);
        d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
        d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
        d->SetDepthStencilSurface(nullptr);
        d->SetRenderTarget(0, rt);
        d->SetRenderState(D3DRS_ZENABLE, FALSE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        d->SetVertexShader(g_vs);
        d->SetVertexDeclaration(g_decl);
        d->SetStreamSource(0, g_vb, 0, 8);
        const float c[8] = {-1.0f, 1.0f, 0, 0, 1, 1, 0, 0};
        d->SetVertexShaderConstantF(0, c, 2);
        d->SetPixelShader(g_psProbe);
        d->SetTexture(0, g_depthTex);
        d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
        d->SetTexture(0, nullptr);
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(d->GetRenderTargetData(rt, sys)) && SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            v = static_cast<const uint8_t*>(lr.pBits)[2] / 255.0f;
            sys->UnlockRect();
        }
        d->SetRenderTarget(0, oldRt);
        d->SetDepthStencilSurface(oldDs);
        d->SetViewport(&oldVp);
        d->SetPixelShader(oldPs);
        d->SetVertexShader(oldVs);
        d->SetVertexDeclaration(oldDecl);
        d->SetRenderState(D3DRS_ZENABLE, z);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, cw);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, ab);
        for (IUnknown* u : {static_cast<IUnknown*>(oldDs), static_cast<IUnknown*>(oldPs), static_cast<IUnknown*>(oldVs),
                            static_cast<IUnknown*>(oldDecl), static_cast<IUnknown*>(oldRt)})
            if (u) u->Release();
    }
    if (sys) sys->Release();
    if (rt) rt->Release();
    if (t) t->Release();
    if (v == 0.0f) {
        g_resz = false;
        g_mirror = true;
        g_status = "on (with MSAA: depth copy pass; the driver's depth resolve does nothing)";
        LOG("ssao: the RESZ depth resolve left the texture empty: using the redraw copy instead");
    } else {
        LOG("ssao: RESZ depth resolve checked (%s)", v < 0 ? "could not read back" : "works");
    }
}

// passes that read the scene depth (MSAA: they need the resolve / the redraw copy)
bool DepthUsers() { return g_cfg.ao || g_cfg.sunShafts || g_cfg.dof || g_cfg.torchLight; }
bool Wanted() { return g_cfg.ao || g_cfg.torchLight || postfx::AnyOn(); }

// ---- torch light ([Graphics] TorchLight): Harry holds the torch (the item in his hand is the item
// table's second entry, 0x8EEB94 + 0x1C) -> the flame's position, in the main view's terms
// the item Harry has in hand is the item table's entry named `name` (0x8EEB94, 9 x 0x1C: +0 item,
// +4 name: sling, torch, pickaxe, tnt, shield, raft, gasmask, canteen, grenade)
bool HoldingItem(const char* name) {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x93C), 4)) return false;
    const uintptr_t inv = *reinterpret_cast<const uintptr_t*>(h + 0x93C);
    if (inv < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(inv + 0x10), 4)) return false;
    const uintptr_t cur = *reinterpret_cast<const uintptr_t*>(inv + 0x10);
    if (!cur) return false;
    for (int i = 0; i < 9; ++i) {
        const char* n = *reinterpret_cast<const char* const*>(0x8EEB94 + i * 0x1C + 4);
        if (n && !IsBadReadPtr(n, 8) && !std::strcmp(n, name)) return cur == *reinterpret_cast<const uintptr_t*>(0x8EEB94 + i * 0x1C);
    }
    return false;
}
bool TorchHeld() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x93C), 4)) return false;
    const uintptr_t inv = *reinterpret_cast<const uintptr_t*>(h + 0x93C);
    if (inv < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(inv + 0x10), 4)) return false;
    const uintptr_t cur = *reinterpret_cast<const uintptr_t*>(inv + 0x10);
    return cur && cur == *reinterpret_cast<const uintptr_t*>(0x8EEB94 + 0x1C);
}
void DrawTorch(IDirect3DDevice9* d, const D3DVIEWPORT9& vp, bool sparks);


// ---- AO probe (F1 > Gameplay > Testing "Probe the AO", [Debug] AOProbe=1): one frame recorded. The
// log gets every event of that frame that bears on the pass (projections uploaded, render targets
// and depth buffers set, clears, draws counted between them, see-through draws, where the pass ran
// and with what), and the values along the screen's centre column; ptlefix_probe_*.bmp get what the
// pass read: the depth as distance, the see-through mask, the occlusion before the blur.
volatile LONG g_probeArm = 0;   // a probe asked for: the next frame is recorded
bool g_probeRec = false;        // recording this frame
int g_probeDraws = 0, g_probeMaskDraws = 0;
std::string g_probeLog;
void ProbeNote(const char* fmt, ...) {
    if (!g_probeRec) return;
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (g_probeDraws) {
        char c[48];
        std::snprintf(c, sizeof(c), "  ... %d draw(s)\n", g_probeDraws);
        g_probeLog += c;
        g_probeDraws = 0;
    }
    if (g_probeLog.size() < 60000) g_probeLog += std::string("  ") + b + "\n";
}
std::string ProbePath(const char* name) {
    std::string p = ConfigPath();
    return p.substr(0, p.find_last_of("\\/") + 1) + name;
}
void SaveBmp(const std::string& path, const uint8_t* rgb, int w, int h) {  // rgb rows top-down, 3 bytes per pixel
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    const int row = (w * 3 + 3) & ~3;
    const uint32_t size = 54 + static_cast<uint32_t>(row * h);
    uint8_t hd[54] = {'B', 'M'};
    std::memcpy(hd + 2, &size, 4);
    hd[10] = 54;
    hd[14] = 40;
    std::memcpy(hd + 18, &w, 4);
    std::memcpy(hd + 22, &h, 4);
    hd[26] = 1;
    hd[28] = 24;
    std::fwrite(hd, 1, 54, f);
    std::vector<uint8_t> line(static_cast<size_t>(row), 0);
    for (int y = h - 1; y >= 0; --y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = rgb + (static_cast<size_t>(y) * w + x) * 3;
            line[x * 3] = p[2], line[x * 3 + 1] = p[1], line[x * 3 + 2] = p[0];
        }
        std::fwrite(line.data(), 1, line.size(), f);
    }
    std::fclose(f);
}
// draws the dump shader into a full-size A8R8G8B8 target and writes the three images
void ProbeDump(IDirect3DDevice9* d, const D3DVIEWPORT9& vp) {
    if (!g_psDump) return;
    IDirect3DTexture9* t = nullptr;
    IDirect3DSurface9 *ts = nullptr, *sys = nullptr;
    if (FAILED(d->CreateTexture(g_w, g_h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr)) || FAILED(t->GetSurfaceLevel(0, &ts)) ||
        FAILED(d->CreateOffscreenPlainSurface(g_w, g_h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr))) {
        if (ts) ts->Release();
        if (t) t->Release();
        LOG("aoprobe: could not create the dump target");
        return;
    }
    IDirect3DSurface9* rt = nullptr;
    d->GetRenderTarget(0, &rt);
    if (g_maskUsed && g_maskMS) d->StretchRect(g_maskMS, nullptr, g_maskSurf, nullptr, D3DTEXF_NONE);
    d->SetRenderTarget(0, ts);
    d->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
    SetQuad(vp, 1.0f);
    d->SetTexture(0, g_depthTex);
    d->SetTexture(1, g_aoTex);
    d->SetTexture(3, g_maskUsed ? g_maskTex : nullptr);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    d->SetPixelShader(g_psDump);
    d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
    d->SetRenderTarget(0, rt);
    if (rt) rt->Release();
    if (SUCCEEDED(d->GetRenderTargetData(ts, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            const int w = static_cast<int>(g_w), h = static_cast<int>(g_h);
            std::vector<uint8_t> img[3];
            for (auto& v : img) v.resize(static_cast<size_t>(w) * h * 3);
            for (int y = 0; y < h; ++y) {
                const uint32_t* px = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch);
                for (int x = 0; x < w; ++x) {
                    const uint32_t c = px[x];
                    const uint8_t ch[3] = {static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c)};
                    for (int k = 0; k < 3; ++k) {
                        uint8_t* o = &img[k][(static_cast<size_t>(y) * w + x) * 3];
                        o[0] = o[1] = o[2] = ch[k];
                    }
                }
            }
            // the centre column, every 40 px: distance, mask, occlusion
            std::string col;
            for (int y = static_cast<int>(vp.Y) + 20; y < static_cast<int>(vp.Y + vp.Height); y += 40) {
                const uint32_t c = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch)[w / 2];
                const float r = ((c >> 16) & 255) / 255.0f;
                char b[96];
                std::snprintf(b, sizeof(b), "  y %4d: distance %7.1f  mask %.2f  occlusion %.2f\n", y, r > 0.004f ? 20.0f * (1.0f / r - 1.0f) : -1.0f,
                              ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f);
                col += b;
            }
            sys->UnlockRect();
            SaveBmp(ProbePath("ptlefix_probe_depth.bmp"), img[0].data(), w, h);
            SaveBmp(ProbePath("ptlefix_probe_mask.bmp"), img[1].data(), w, h);
            SaveBmp(ProbePath("ptlefix_probe_ao.bmp"), img[2].data(), w, h);
            g_probeLog += "  centre column (x " + std::to_string(w / 2) + "):\n" + col;
            g_probeLog += "  images: ptlefix_probe_depth.bmp (white near .. dark far), ptlefix_probe_mask.bmp (white = see-through),\n"
                          "          ptlefix_probe_ao.bmp (dark = occluded, before the blur)\n";
        }
    }
    sys->Release();
    ts->Release();
    t->Release();
}

bool AODebug() { return g_cfg.aoDebugView || g_debugView == kViewAO || g_debugView == kViewDistance; }
int AODebugMode() { return g_debugView == kViewDistance ? 2 : g_debugView == kViewAO ? 1 : g_aoDebugMode; }
void RunBody();
void Run() {
    g_inRun = true;
    RunBody();
    g_inRun = false;
}
// the main view for postfx::WorldToScreen (labels, the texture picker's mud look-up), also on frames with no
// effect to draw (0.63.1: it was only noted when some effect was on)
void NoteViewOnly() {
    if (!g_viewOk) return;
    postfx::Frame f = {};
    f.vp = reinterpret_cast<const _D3DVIEWPORT9*>(&g_projVP);
    f.w = g_w;
    f.h = g_h;
    f.proj = g_proj;
    f.view = g_view;
    postfx::NoteView(f);
}
void RunBody() {
    if (!g_active || !g_pending || (!Wanted() && !runway::Visible() && !wet::Visible())) {
        if (g_active && g_pending) NoteViewOnly();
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
    ++g_statRuns;
    g_sb->Capture();
    if (g_cfg.reverb && g_cfg.audioMixer) {
        SkyQuery(d, g_projVP);
        g_sb->Apply();
    }
    if (runway::Visible()) runway::Draw(d, g_viewOk ? g_view : nullptr, g_proj);  // the test map's bhop runway
    wet::Draw(d, g_viewOk ? g_view : nullptr, g_proj);  // drops off a wet Harry (wet.cpp)
    if (!Wanted()) {
        NoteViewOnly();
        g_sb->Apply();
        rt->Release();
        if (ds) ds->Release();
        return;
    }

    if (g_resz && DepthUsers()) {  // multisampled depth -> g_depthTex (see the header)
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
        if (!g_reszChecked) CheckResolve(d);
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
    for (DWORD s = 0; s < 4; ++s) {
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
        const float fadeEnd = std::fmin(farZ * 0.6f, g_cfg.aoDistance > 5.0f ? g_cfg.aoDistance : 140.0f), fadeStart = fadeEnd * 0.4f;
        const float wx = static_cast<float>(vp.Width) / g_w, wy = static_cast<float>(vp.Height) / g_h;
        const float pc[4 * 5] = {
            A, B, 1.0f / px, 1.0f / py,
            1.0f / g_w, 1.0f / g_h, g_cfg.aoRadius * (g_bookMode ? 0.3f : 1.0f), 1.6f,  // (the book is a few units across)
            fadeStart, fadeEnd, 0.12f, 0.08f,
            1.0f / aw, 1.0f / ah, g_cfg.aoStrength, AODebug() ? static_cast<float>(AODebugMode()) : 0.0f,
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

        if (g_probeRec) {
            ProbeNote("AO PASS: projection near %.3f (A %.5f B %.4f) x %.3f y %.3f, viewport %lu,%lu %lux%lu of %ux%u, depth from %s, "
                      "view %s, see-through mask %s (%d draws, erased by %d opaque draws after them), fade %.0f..%.0f, radius %.2f strength %.2f",
                      std::fabs(B / A), A, B, px, py, vp.X, vp.Y, vp.Width, vp.Height, g_w, g_h,
                      !g_msaa ? "the scene's depth buffer" : g_resz ? "the MSAA resolve (RESZ)" : "the redraw copy", g_viewOk ? "known" : "MISSING",
                      g_maskUsed ? "used" : "empty", g_probeMaskDraws, g_probeErase, fadeStart, fadeEnd, g_cfg.aoRadius, g_cfg.aoStrength);
        }
        // pass 2: blur + multiply into the back buffer
        d->SetRenderTarget(0, rt);
        SetQuad(vp, 1.0f);
        d->SetTexture(1, g_aoTex);
        if (g_maskUsed && g_maskMS) d->StretchRect(g_maskMS, nullptr, g_maskSurf, nullptr, D3DTEXF_NONE);
        d->SetTexture(3, g_maskUsed ? g_maskTex : nullptr);
        const float maskOn[4] = {g_maskUsed ? 1.0f : 0.0f, 0, 0, 0};
        d->SetPixelShaderConstantF(5, maskOn, 1);
        if (!AODebug()) {
            d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO);
            d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
        }
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
        d->SetPixelShader(g_psComp);
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        if (g_probeRec) ProbeDump(d, vp);
        d->SetTexture(0, nullptr);
        d->SetTexture(1, nullptr);
        d->SetTexture(3, nullptr);
    }

    // the torch, and the burning fuse of the dynamite in Harry's hand (a faint, crackling spark light)
    // Not in cutscenes: the torch is still the selected item, but the light is placed at the hand of
    // Harry's game model, not the one the cutscene shows (often holding nothing), and its shadows
    // cut across the characters.
    const bool scene = !postfx::InCutscene();
    const bool torch = scene && g_cfg.torchLight && TorchHeld(), sparks = scene && g_cfg.torchLight && !torch && HoldingItem("tnt");
    if (torch || sparks) {
        if (g_viewOk) DrawTorch(d, vp, sparks);
        static int warn = 0;
        if (!g_viewOk && warn++ == 0) LOG("ssao: torch held but no view matrix this frame");
    }

    // anti-aliasing, bloom, shafts, grading... (postfx.cpp), on the finished 3D view
    if (postfx::AnyOn()) {
        d->SetRenderTarget(0, rt);
        postfx::Frame f = {};
        f.dev = d;
        f.rt = rt;
        f.vp = reinterpret_cast<const _D3DVIEWPORT9*>(&g_projVP);
        f.w = g_w;
        f.h = g_h;
        f.msaa = g_msaa;
        // readable depth this frame: our INTZ buffer itself (no MSAA), the RESZ resolve above, or
        // the redraw copy (only kept while AO or DOF asks for it: it costs a draw per draw)
        f.depthValid = !g_msaa || g_resz || (g_mirror && (g_cfg.ao || g_cfg.dof || g_cfg.torchLight));
        f.depth = f.depthValid ? g_depthTex : nullptr;
        f.A = g_proj[10];
        f.B = g_proj[11];
        f.proj = g_proj;
        f.view = g_viewOk ? g_view : nullptr;
        postfx::Apply(f);
    } else if (g_viewOk) {
        postfx::Frame f = {};
        f.vp = reinterpret_cast<const _D3DVIEWPORT9*>(&g_projVP);
        f.w = g_w;
        f.h = g_h;
        f.proj = g_proj;
        f.view = g_view;
        postfx::NoteView(f);
    }

    d->SetRenderTarget(0, rt);
    d->SetDepthStencilSurface(ds);
    g_sb->Apply();
    rt->Release();
    ds->Release();
}

// sparks: the dynamite's fuse instead of the torch's flame: closer to the hand, smaller, fainter,
// yellow-white, crackling (fast, uneven flicker), no shadows
void DrawTorch(IDirect3DDevice9* d, const D3DVIEWPORT9& vp, bool sparks) {
    float grip[3], dir[3];
    if (!g_psTorch || !headlook::Grip(grip, dir)) {
        static int warn = 0;
        if (warn++ == 0) LOG("ssao: torch held, but %s", g_psTorch ? "no grip position from the skeleton" : "no torch shader");
        return;
    }
    // the flame: above the grip along the torch (the hand -> grip line), at least upwards
    float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    float up[3] = {0, 0, 1};
    if (len > 1e-4f)
        for (int k = 0; k < 3; ++k) up[k] = 0.5f * dir[k] / len + (k == 2 ? 0.5f : 0.0f);
    float fl[3];
    for (int k = 0; k < 3; ++k) fl[k] = grip[k] + up[k] * (sparks ? 0.9f : 1.4f);
    // world -> view (c36..c39 rows: v = R p + t), then the Pos() convention (z = distance ahead)
    const float* v = g_view;
    const float vx = v[0] * fl[0] + v[1] * fl[1] + v[2] * fl[2] + v[3];
    const float vy = v[4] * fl[0] + v[5] * fl[1] + v[6] * fl[2] + v[7];
    const float vz = v[8] * fl[0] + v[9] * fl[1] + v[10] * fl[2] + v[11];
    const float A = g_proj[10], B = g_proj[11], px = g_proj[0], py = g_proj[5];
    const float farZ = std::fabs(1.0f + A) > 1e-6f ? B / (1.0f + A) : 1e6f;
    const float wx = static_cast<float>(vp.Width) / g_w, wy = static_cast<float>(vp.Height) / g_h;
    const float t = static_cast<float>(GetTickCount() % 100000) * 0.001f;
    float flicker = 0.88f + 0.07f * std::sin(t * 13.0f) + 0.05f * std::sin(t * 31.0f + 1.3f);
    float radius = g_cfg.torchRadius > 1.0f ? g_cfg.torchRadius : 18.0f;
    float col[3] = {1.0f, 0.62f, 0.28f}, strength = g_cfg.torchStrength, shadow = g_cfg.torchShadow;
    if (sparks) {
        // crackle: a fast uneven flutter plus a random pop now and then
        static uint32_t rng = 0x9E3779B9u;
        rng = rng * 1664525u + 1013904223u;
        const float pop = (rng >> 24) < 40 ? 0.25f : 0.0f;
        flicker = 0.7f + 0.15f * std::sin(t * 41.0f) + 0.1f * std::sin(t * 67.0f + 2.1f) + pop;
        radius *= 0.65f;    // (0.45 and 0.4 up to 0.42: too faint to notice next to the torch)
        strength *= 0.75f;
        shadow = 0.0f;
        col[0] = 1.0f, col[1] = 0.82f, col[2] = 0.5f;
    }
    const float pc[4 * 8] = {
        A, B, 1.0f / px, 1.0f / py,
        1.0f / g_w, 1.0f / g_h, 0, 0,
        0, farZ * 0.95f, 0, 0,
        0, 0, 0, 0,
        static_cast<float>(vp.X) / g_w, static_cast<float>(vp.Y) / g_h, 1.0f / wx, 1.0f / wy,
        vx, vy, -vz, radius,
        col[0], col[1], col[2], strength,
        shadow, 10, 4.0f, flicker,
    };
    d->SetPixelShaderConstantF(0, pc, 8);
    d->SetDepthStencilSurface(nullptr);
    d->SetTexture(0, g_depthTex);
    SetQuad(vp, 1.0f);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_DESTCOLOR);  // dest * rgb + dest * a
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
    d->SetPixelShader(g_psTorch);
    d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    d->SetTexture(0, nullptr);
    static bool once = false;
    static bool onceSparks = false;
    if (!sparks && !once) once = true, LOG("ssao: torch light on (flame at %.1f %.1f %.1f)", fl[0], fl[1], fl[2]);
    if (sparks && !onceSparks) onceSparks = true, LOG("ssao: dynamite fuse light on (at %.1f %.1f %.1f)", fl[0], fl[1], fl[2]);
}

// ---------------------------------------------------------------- the main camera, for other threads
CRITICAL_SECTION g_camCs;
struct CamCsInit { CamCsInit() { InitializeCriticalSection(&g_camCs); } } g_camCsInit;
float g_cam[6] = {};
DWORD g_camTick = 0;

// ---------------------------------------------------------------- hooks
HRESULT STDMETHODCALLTYPE VSC_H(IDirect3DDevice9* d, UINT r, const float* f, UINT n) {
    if (g_probeRec && r == 24 && n >= 4 && f)
        ProbeNote("projection: near %.3f (A %.5f B %.4f) x %.3f y %.3f, into %s%s%s", std::fabs(f[11] / f[10]), f[10], f[11], f[0], f[5],
                  g_curRT == g_bb ? "the back buffer" : "another target", hud::IsUiProjection(f) ? ", HUD/menu (ignored)" : "",
                  g_done ? ", after the pass" : "");
    if (r == 24 && n >= 4 && f && std::fabs(f[14] + 1.0f) < 1e-3f && f[10] != 0 && (!g_bb || g_curRT == g_bb) && !hud::IsUiProjection(f))
        g_curNear = std::fabs(f[11] / f[10]);
    if (g_probeRec && r == 36 && n >= 4 && f) ProbeNote("view matrix%s", g_done ? " (after the pass)" : "");
    // the 3D windows upload their projection to c24..c27 (render 0x6A0762)
    // (only into the back buffer: the hi-res water renders its reflection into a render surface
    // with a mirrored camera, which must not replace the main view's projection)
    // (not the HUD's or a menu's 3D window: drawn after the world into the same back buffer, its
    // projection took the world's place, and the frame's view matrix was then counted as missing,
    // so the torch light never drew while the HUD showed)
    // (0.55: in the main menu, outside a level, the book's own 3D window is the view: the AO pass runs on
    // the book once it is drawn, at the menu text's first quad)
    if (r == 24 && n >= 4 && f && !g_done && (!g_bb || g_curRT == g_bb) && std::fabs(f[14] + 1.0f) < 1e-3f && std::fabs(f[15]) < 1e-4f && f[11] < 0.0f &&
        (!hud::IsUiProjection(f) || (hud::BookShown() && !levels::InLevel()))) {
        // The world's projection comes several times a frame (the world, a pass with another near
        // plane, then the world's again right before the depth clear this pass runs at, with its
        // view only after that). A projection seen earlier this frame with its view gets that view
        // back: resetting it there meant the view was always missing when the pass ran, and the
        // torch light (and the fuse light, the spring and label views with post effects off) never drew.
        std::memcpy(g_proj, f, sizeof(g_proj));
        d->GetViewport(&g_projVP);
        g_pending = true;
        g_bookZDraws = 0;
        g_viewOk = false;
        for (int p = g_pairCount; p-- > 0 && !g_viewOk;) {
            bool eq = true;
            for (int i = 0; i < 16 && eq; ++i) eq = std::fabs(g_pairs[p].proj[i] - f[i]) <= 1e-4f * (1.0f + std::fabs(f[i]));
            if (eq) g_viewOk = true, std::memcpy(g_view, g_pairs[p].view, sizeof(g_view));
        }
    }
    // ... followed by the view matrix (c36..c39, 0x6A08E9): the sun shafts project the sun with it
    if (r == 36 && n >= 4 && f && g_pending && !g_done && (!g_bb || g_curRT == g_bb)) {
        std::memcpy(g_view, f, sizeof(g_view));
        g_viewOk = true;
        ProjView& pv = g_pairs[g_pairCount < 4 ? g_pairCount++ : 3];
        std::memcpy(pv.proj, g_proj, sizeof(pv.proj));
        std::memcpy(pv.view, f, sizeof(pv.view));
        // the main camera, kept for the game thread (headlook.cpp): position = -R^T t, forward = -row 2
        float cam[6];
        for (int j = 0; j < 3; ++j) cam[j] = -(f[0 * 4 + j] * f[3] + f[1 * 4 + j] * f[7] + f[2 * 4 + j] * f[11]);
        cam[3] = -f[8], cam[4] = -f[9], cam[5] = -f[10];
        EnterCriticalSection(&g_camCs);
        std::memcpy(g_cam, cam, sizeof(g_cam));
        g_camTick = GetTickCount();
        LeaveCriticalSection(&g_camCs);
    }
    return oVSC(d, r, f, n);
}

// ---- MSAA depth copy: run a draw (or clear) again into the INTZ texture, depth only
bool Mirroring() { return g_mirror && g_active && (g_cfg.ao || g_cfg.dof || g_cfg.torchLight) && !g_done && g_curRT == g_bb && g_curDS == g_autoDS; }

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

// ---- see-through coverage. Waterfalls, smoke, glass and other blended draws write no depth, so the
// AO computed from the depth behind them was multiplied over them (dark patches through a
// waterfall, 0.31 report). Each blended world draw is run a second time into g_maskTex, adding up
// the light it adds to the picture (see MaskDraw), depth-tested against the scene where the depth
// is available. The composite fades the AO out by that coverage.
bool MaskWanted(IDirect3DDevice9* d) {
    static int on = 1;  // [Debug] AOMask=0: test switch, re-read every 2 s
    static DWORD next = 0;
    if (GetTickCount() >= next) next = GetTickCount() + 2000, on = GetPrivateProfileIntA("Debug", "AOMask", 1, ConfigPath());
    if (!on) return false;
    if (!g_active || !g_cfg.ao || !g_pending || g_done || g_inRun || !g_maskSurf || g_curRT != g_bb) return false;
    // the sky and its clouds (drawn first, with the far projection) are behind everything: they were
    // drawn before the characters, so the depth test let them through, and the sky behind a
    // character took its occlusion away (the "see-through" characters)
    if (g_curNear > 10.0f) return false;
    // (0.59: not the see-through hi-res water. With "Effects under the water show through it" it is blended
    // and writes no depth, so it counted as see-through and was drawn a third time into the mask, with its
    // whole shaders at full resolution and MSAA: 75 -> 41 fps over Jungle Valley's river with AO on. Its
    // depth is written in a pass of its own right after (water.cpp), so the AO is worked out on its
    // surface, not through it, and the mask has nothing to do there.)
    if (water::DrawingWater()) return false;
    DWORD ab = 0, zw = 0;
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
    if (!ab) return false;
    d->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    if (zw) return false;
    // darkening blends (shadows: Harry's projected shadow, blob shadows) are not see-through: a
    // shadow drawn on the ground before a character is drawn over it marked the character's legs
    // and cut the occlusion off along the shadow's edges
    DWORD src = 0, dst = 0;
    d->GetRenderState(D3DRS_SRCBLEND, &src);
    d->GetRenderState(D3DRS_DESTBLEND, &dst);
    if (src == D3DBLEND_ZERO || src == D3DBLEND_DESTCOLOR || dst == D3DBLEND_SRCCOLOR) return false;
    return true;
}
// An opaque surface drawn after a see-through one, in front of it, hides it: the mask is erased
// where an opaque draw lands after the first see-through draw (drawn again into the mask, writing
// nothing but zero, with the game's depth test, which passes where it is the nearest surface).
// Smoke drawn before a character in front of it no longer takes the character's occlusion away.
bool MaskEraseWanted(IDirect3DDevice9* d) {
    if (!g_maskUsed || !g_active || !g_cfg.ao || !g_pending || g_done || g_inRun || g_curRT != g_bb || g_curNear > 10.0f) return false;
    if (!DepthWriting(d)) return false;
    DWORD ab = 0;
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
    return !ab;
}
struct MaskDraw {
    IDirect3DDevice9* d;
    D3DVIEWPORT9 vp;
    DWORD cw = 0xF, op = D3DBLENDOP_ADD, src = D3DBLEND_ONE, dst = D3DBLEND_ZERO, sep = 0, z = 1, bias = 0, slope = 0, abl = 0, zf = 4, zwr = 1;
    IDirect3DSurface9* ds = nullptr;
    bool erase;
    explicit MaskDraw(IDirect3DDevice9* dev, bool er = false) : d(dev), erase(er) {
        if (erase) ++g_probeErase;
        if (g_probeRec && !erase) {
            DWORD sb = 0, db = 0, zf = 0, ze = 0;
            dev->GetRenderState(D3DRS_SRCBLEND, &sb);
            dev->GetRenderState(D3DRS_DESTBLEND, &db);
            dev->GetRenderState(D3DRS_ZFUNC, &zf);
            dev->GetRenderState(D3DRS_ZENABLE, &ze);
            ++g_probeMaskDraws;
            ProbeNote("see-through draw into the mask (blend %lu/%lu, z test %lu func %lu, mask %s)", sb, db, ze, zf,
                      g_maskMS ? "multisampled with the game's depth" : g_msaa ? (g_mirror ? "with the depth copy" : "WITHOUT depth") : "with the scene depth");
        }
        d->GetRenderState(D3DRS_DEPTHBIAS, &bias);
        d->GetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, &slope);
        d->GetViewport(&vp);
        d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
        d->GetRenderState(D3DRS_BLENDOP, &op);
        d->GetRenderState(D3DRS_SRCBLEND, &src);
        d->GetRenderState(D3DRS_DESTBLEND, &dst);
        d->GetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, &sep);
        d->GetRenderState(D3DRS_ZENABLE, &z);
        d->GetRenderState(D3DRS_ALPHABLENDENABLE, &abl);
        d->GetRenderState(D3DRS_ZFUNC, &zf);
        d->GetRenderState(D3DRS_ZWRITEENABLE, &zwr);
        ds = g_curDS;
        oSetRT(d, 0, g_maskMS ? g_maskMS : g_maskSurf);
        // depth: the scene's own (no MSAA, or MSAA with the multisampled mask), the per-draw copy
        // (MSAA, redraw), none (MSAA, resolve, no multisampled mask)
        IDirect3DSurface9* want = g_msaa ? (g_maskMS ? g_autoDS : g_mirror ? g_depthSurf : nullptr) : g_depthSurf;
        if (want != ds) oSetDS(d, want);
        if (!want) d->SetRenderState(D3DRS_ZENABLE, FALSE);
        if (!g_maskUsed) {
            static bool logged = false;
            if (!logged) LOG("ssao: see-through draws found, AO kept off them"), logged = true;
            g_maskUsed = true;
            oClear(d, 0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
        }
        d->SetViewport(&vp);
        if (erase) {
            d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
            d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
            d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
            d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO);
            d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ZERO);
            d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
            d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
            return;
        }
        // what the draw adds to the picture, summed: alpha-blended ones their colour times their
        // alpha, additive ones what they add. A dark blended draw (a shadow: Harry's is drawn with
        // plain alpha blending, before he is) adds next to nothing and keeps the occlusion; it
        // used to count by its alpha alone and cut the occlusion off over his legs in its shape.
        const bool additive = dst == D3DBLEND_ONE;
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
        d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
        d->SetRenderState(D3DRS_SRCBLEND, additive ? src : static_cast<DWORD>(D3DBLEND_SRCALPHA));
        d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
        // only what is in front of the scene counts: a blended pass drawn onto a surface (the
        // extra passes characters are drawn with, decals, Harry's shadow) lies at that surface's
        // depth and is pushed just behind it, so the surface keeps its occlusion (it was cut off
        // along those passes' edges: the seams across characters)
        float b, sl;
        std::memcpy(&b, &bias, 4);
        std::memcpy(&sl, &slope, 4);
        b += 0.00002f, sl += 1.0f;
        DWORD bv, sv;
        std::memcpy(&bv, &b, 4);
        std::memcpy(&sv, &sl, 4);
        d->SetRenderState(D3DRS_DEPTHBIAS, bv);
        d->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, sv);
    }
    ~MaskDraw() {
        oSetRT(d, 0, g_bb);
        oSetDS(d, ds);
        d->SetViewport(&vp);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, cw);
        d->SetRenderState(D3DRS_BLENDOP, op);
        d->SetRenderState(D3DRS_SRCBLEND, src);
        d->SetRenderState(D3DRS_DESTBLEND, dst);
        d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, sep);
        d->SetRenderState(D3DRS_ZENABLE, z);
        d->SetRenderState(D3DRS_DEPTHBIAS, bias);
        d->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, slope);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, abl);
        d->SetRenderState(D3DRS_ZFUNC, zf);
        d->SetRenderState(D3DRS_ZWRITEENABLE, zwr);
    }
};

HRESULT STDMETHODCALLTYPE Clear_H(IDirect3DDevice9* d, DWORD n, const D3DRECT* rc, DWORD flags, D3DCOLOR c, float z, DWORD s) {
    if (g_reflSkip && !g_inRun) return D3D_OK;  // the reflection kept from its last frame
    ProbeNote("clear%s%s%s z %.3f on %s%s", flags & D3DCLEAR_TARGET ? " colour" : "", flags & D3DCLEAR_ZBUFFER ? " depth" : "",
              flags & D3DCLEAR_STENCIL ? " stencil" : "", z, g_curRT == g_bb ? "the back buffer" : "another target",
              (flags & D3DCLEAR_ZBUFFER) && !(flags & D3DCLEAR_TARGET) && g_pending && !g_done ? " -> the AO pass runs here" : "");
    if ((flags & D3DCLEAR_ZBUFFER) && !(flags & D3DCLEAR_TARGET) && g_pending && !g_done) Run();
    if ((flags & D3DCLEAR_ZBUFFER) && Mirroring()) {
        DepthOnly dz(d);
        oClear(d, n, rc, flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL), c, z, s);
    }
    return oClear(d, n, rc, flags, c, z, s);
}


// ---- debug views: the world drawn plain grey (the textures off, the baked light kept: what the
// ambient occlusion does shows clearly), or as wireframe. Only the world's draws, between its
// projection and the AO pass (the HUD and menus keep their looks).
IDirect3DTexture9* g_greyTex = nullptr;  // debug grey world: 4x4 mid grey
IDirect3DTexture9* GreyTex(IDirect3DDevice9* d) {
    if (g_greyTex) return g_greyTex;
    if (FAILED(d->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_greyTex, nullptr))) return g_greyTex = nullptr;
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(g_greyTex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(lr.pBits) + y * lr.Pitch)[x] = 0xFFA0A0A0;
        g_greyTex->UnlockRect(0);
    }
    return g_greyTex;
}
struct DebugDraw {
    IDirect3DDevice9* d;
    bool wire = false;
    IDirect3DBaseTexture9* old = nullptr;
    bool swapped = false;
    DWORD fill = 0;
    explicit DebugDraw(IDirect3DDevice9* dev) : d(dev) {
        if (g_debugView != kViewGrey && g_debugView != kViewAOGrey && g_debugView != kViewWire) return;
        if (!g_pending || g_done || g_inRun || (g_bb && g_curRT != g_bb)) return;
        if (g_debugView == kViewWire) {
            wire = true;
            d->GetRenderState(D3DRS_FILLMODE, &fill);
            d->SetRenderState(D3DRS_FILLMODE, D3DFILL_WIREFRAME);
            return;
        }
        // cut-outs and see-through draws (leaves, fences, water, smoke) keep their texture: its alpha
        // is their shape
        DWORD at = 0, ab = 0;
        d->GetRenderState(D3DRS_ALPHATESTENABLE, &at);
        d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
        if (at || ab) return;
        IDirect3DTexture9* g = GreyTex(d);
        if (!g || FAILED(d->GetTexture(0, &old)) || !old) {
            if (old) old->Release(), old = nullptr;
            return;
        }
        d->SetTexture(0, g);
        swapped = true;
    }
    ~DebugDraw() {
        if (wire) d->SetRenderState(D3DRS_FILLMODE, fill);
        if (swapped) d->SetTexture(0, old);
        if (old) old->Release();
    }
};
// 0.56: reflections at one height are one picture. Every water patch had its own reflection pass,
// each drawing the whole scene again mirrored about its own surface; patches at the same height (a
// river in pieces, ponds side by side) drew the same picture several times a frame (Jungle Valley:
// four passes a frame, 5000 draws, 43 fps on an RTX 3060). At a pass's first draw its mirrored camera
// (projection c24..c27, view c36..c39) is compared with the passes already drawn this frame: the same
// camera means the same picture, so it is copied (StretchRect) and the pass's draws are dropped. And
// with [Graphics] WaterReflectionCull, past two drawn reflections a frame the others take turns
// (every other frame).
int ReflRank(IDirect3DSurface9* s);  // (below, with the visibility records)
struct ReflDone {
    IDirect3DSurface9* s;
    float cam[32];
};
ReflDone g_reflDone[8];
int g_reflDoneN = 0;
unsigned g_reflDoneFrame = ~0u;
void DecideReflection(IDirect3DDevice9* d) {
    if (g_reflDoneFrame != g_frameNo) g_reflDoneFrame = g_frameNo, g_reflDoneN = 0;
    float cam[32];
    if (FAILED(d->GetVertexShaderConstantF(24, cam, 4)) || FAILED(d->GetVertexShaderConstantF(36, cam + 16, 4))) return;
    if (g_cfg.waterReflections >= 1) {
        for (int i = 0; i < g_reflDoneN; ++i) {
            if (g_reflDone[i].s == g_reflCur) continue;
            bool eq = true;
            for (int k = 0; k < 32 && eq; ++k) eq = std::fabs(g_reflDone[i].cam[k] - cam[k]) <= 1e-4f * (1.0f + std::fabs(cam[k]));
            if (!eq) continue;
            D3DSURFACE_DESC a = {}, b = {};
            g_reflDone[i].s->GetDesc(&a);
            g_reflCur->GetDesc(&b);
            if (a.Width != b.Width || a.Height != b.Height || a.Format != b.Format) continue;
            if (SUCCEEDED(d->StretchRect(g_reflDone[i].s, nullptr, g_reflCur, nullptr, D3DTEXF_NONE))) {
                g_reflSkip = true;
                ++g_statReflShared;
                static int logs = 0;
                if (logs++ < 3) LOG("water: a reflection at the same height as another drawn this frame: copied (%ux%u)", b.Width, b.Height);
                return;
            }
        }
    }
    // 0.57: a budget of reflections drawn per frame, the biggest on screen first: two, or one while
    // frames drop with Auto updates (the default). The others take turns, the smaller the rarer, each
    // keeping its last picture in between. (0.56 halved them only past two, and only with the culling on.)
    if (g_cfg.waterReflections == 2) {
        const int budget = 1;
        const int rank = ReflRank(g_reflCur);  // reflections in view with more of the screen than this one
        if (rank >= budget || g_reflDoneN >= budget) {
            const unsigned every = 2u + static_cast<unsigned>(rank > budget ? rank - budget : 0);
            if ((g_frameNo + static_cast<unsigned>(g_reflCurSlot)) % every != 0) {
                g_reflSkip = true;  // over the budget: kept from the last frame it was drawn
                ++g_statReflBudget;
                return;
            }
        }
    }
    if (g_reflDoneN < 8) {
        g_reflDone[g_reflDoneN].s = g_reflCur;
        std::memcpy(g_reflDone[g_reflDoneN].cam, cam, sizeof(cam));
        ++g_reflDoneN;
    }
}
// a draw in a reflection pass: true = dropped (the pass is kept, shared or over the budget)
bool ReflSkipDraw(IDirect3DDevice9* d) {
    if (!g_inRefl || g_inRun) return false;
    if (g_reflDecide) {
        g_reflDecide = false;
        if (!g_reflSkip) DecideReflection(d);
    }
    if (g_reflSkip) {
        ++g_statReflSkipped;
        return true;
    }
    ++g_statReflDraws;
    return false;
}

HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT sv, UINT pc) {
    if (ReflSkipDraw(d)) return D3D_OK;
    HRESULT hr;
    {
        DebugDraw dd(d);
        hr = oDP(d, t, sv, pc);
    }
    if (g_probeRec) ++g_probeDraws;
    if (g_bookMode && g_pending && !g_done && g_curRT == g_bb && DepthWriting(d)) ++g_bookZDraws;
    if (diag::On()) diag::CountDraw();
    if (MaskWanted(d)) {
        MaskDraw md(d);
        oDP(d, t, sv, pc);
    } else if (MaskEraseWanted(d)) {
        MaskDraw md(d, true);
        oDP(d, t, sv, pc);
    }
    if (Mirroring() && DepthWriting(d)) {
        ++g_statMirror;
        DepthOnly dz(d);
        oDP(d, t, sv, pc);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT bv, UINT mi, UINT nv, UINT si, UINT pc) {
    if (ReflSkipDraw(d)) return D3D_OK;
    HRESULT hr;
    {
        DebugDraw dd(d);
        hr = oDIP(d, t, bv, mi, nv, si, pc);
    }
    if (g_probeRec) ++g_probeDraws;
    if (g_bookMode && g_pending && !g_done && g_curRT == g_bb && DepthWriting(d)) ++g_bookZDraws;
    if (diag::On()) diag::CountDraw();
    if (MaskWanted(d)) {
        MaskDraw md(d);
        oDIP(d, t, bv, mi, nv, si, pc);
    } else if (MaskEraseWanted(d)) {
        MaskDraw md(d, true);
        oDIP(d, t, bv, mi, nv, si, pc);
    }
    if (Mirroring() && DepthWriting(d)) {
        ++g_statMirror;
        DepthOnly dz(d);
        oDIP(d, t, bv, mi, nv, si, pc);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE DPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT pc, const void* v, UINT stride) {
    if (ReflSkipDraw(d)) return D3D_OK;
    HRESULT hr;
    {
        DebugDraw dd(d);
        hr = oDPUP(d, t, pc, v, stride);
    }
    if (g_probeRec) ++g_probeDraws;
    if (diag::On()) diag::CountDraw();
    if (stride != 28 && MaskWanted(d)) {
        MaskDraw md(d);
        oDPUP(d, t, pc, v, stride);
    } else if (stride != 28 && MaskEraseWanted(d)) {
        MaskDraw md(d, true);
        oDPUP(d, t, pc, v, stride);
    }
    if (stride != 28 && Mirroring() && DepthWriting(d)) {
        ++g_statMirror;
        DepthOnly dz(d);
        oDPUP(d, t, pc, v, stride);
    }
    return hr;
}

// ---- depth buffer for the game's own render targets
// The game renders into small render surfaces (character shadows, the hi-res water's reflection)
// with whatever depth buffer is bound: the back buffer's. That is only valid while the depth
// buffer is at least as big and has the same sample count; with MSAA (multisampled depth, single-
// sample surface) or a raised surface size (shadows at 1024 on a 960x540 screen) Direct3D 9
// drops or mis-tests those draws, which is how the water reflection showed for a moment and then
// vanished. So a matching single-sample depth buffer of our own is bound for such a target and
// the game's is put back when it returns to the back buffer.

// a single-sample depth buffer at least as big as the target (ours, grown as needed)
bool EnsureRtDepth(IDirect3DDevice9* d, const D3DSURFACE_DESC& rd, const D3DSURFACE_DESC& dd) {
    if (g_rtDepth && g_rtDepthW >= rd.Width && g_rtDepthH >= rd.Height) return true;
    Rel(g_rtDepth);
    const UINT w = rd.Width > g_rtDepthW ? rd.Width : g_rtDepthW, h = rd.Height > g_rtDepthH ? rd.Height : g_rtDepthH;
    if (FAILED(d->CreateDepthStencilSurface(w, h, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &g_rtDepth, nullptr))) {
        g_rtDepth = nullptr;
        static bool once = false;
        if (!once) LOG("ssao: could not create a %ux%u depth buffer for render targets", w, h);
        once = true;
        return false;
    }
    g_rtDepthW = w;
    g_rtDepthH = h;
    LOG("ssao: depth buffer for the game's render targets: %ux%u (the back buffer's is %ux%u ms %d)", w, h, dd.Width, dd.Height,
        static_cast<int>(dd.MultiSampleType));
    return true;
}

// ---- how often the hi-res water's reflections are redrawn ([Graphics] WaterReflectionRate)
// Each water surface in view renders the scene again into its reflection target (X8R8G8B8, square,
// 512 or WaterReflectionSize): the Underground River drew 15,000-22,000 draws a frame with five or six
// in view, which native Direct3D 9 pays for in driver time (35-45 fps there, DXVK much less). Every
// other frame a reflection's clear and draws are dropped and the last one stays on the water; with
// several surfaces they take turns, so each frame draws about half of them.
struct RtKind {
    IDirect3DSurface9* s;
    bool refl;
};
RtKind g_rtKinds[32] = {};
int g_rtKindNext = 0;
bool IsRenderSurface(IDirect3DSurface9* s);
int ReflSlot(IDirect3DSurface9* s) {  // the reflection target's slot (its turn), -1 = not one
    for (int i = 0; i < 32; ++i)
        if (g_rtKinds[i].s == s) return g_rtKinds[i].refl ? i : -1;
    D3DSURFACE_DESC dd = {};
    bool refl = false;
    if (s && s != g_bb && s != g_bbId && SUCCEEDED(s->GetDesc(&dd)) && dd.Format == D3DFMT_X8R8G8B8 && (dd.Usage & D3DUSAGE_RENDERTARGET) &&
        dd.Width == dd.Height && dd.MultiSampleType == D3DMULTISAMPLE_NONE && !IsRenderSurface(s)) {
        const UINT want = g_cfg.waterReflectionSize >= 128 ? static_cast<UINT>(g_cfg.waterReflectionSize > 4096 ? 4096 : g_cfg.waterReflectionSize) : 512;
        refl = dd.Width == 512 || dd.Width == want;
    }
    const int i = g_rtKindNext;
    g_rtKinds[i] = {s, refl};
    g_rtKindNext = (g_rtKindNext + 1) % 32;
    return refl ? i : -1;
}
// 0.53: [Graphics] WaterReflectionCull: a reflection is redrawn only while the water that shows it is
// on screen. water.cpp reports, for each reflection target, the frame its water surface was last drawn and
// how many pixels of it passed the depth test (an occlusion query, a frame or two late): water not drawn
// for 3 frames, or drawn but fully hidden behind other geometry, keeps its last reflection; water far away
// (under 0.2% of the screen) redraws it every 4th frame. The Underground River's ponds each drew the
// whole scene again every frame, hidden or not.
struct ReflVis {
    IDirect3DSurface9* s = nullptr;
    unsigned drawn = 0, pixFrame = 0;
    DWORD pixels = 0;
    bool known = false;
};
ReflVis g_reflVis[16];
ReflVis* VisOf(IDirect3DSurface9* s, bool add) {
    for (ReflVis& v : g_reflVis)
        if (v.s == s) return &v;
    if (!add) return nullptr;
    for (ReflVis& v : g_reflVis)
        if (!v.s) return &(v = ReflVis{}, v.s = s, v);
    return nullptr;
}
int ReflRank(IDirect3DSurface9* s) {
    const ReflVis* me = VisOf(s, false);
    const DWORD mine = me && me->known ? me->pixels : 0;
    int rank = 0;
    for (const ReflVis& v : g_reflVis)
        if (v.s && v.s != s && v.known && g_frameNo - v.drawn <= 3 && v.pixels > mine) ++rank;
    return rank;
}
long g_statReflCulled = 0;
bool ReflWanted(IDirect3DSurface9* s, int slot) {
    if (g_cfg.waterReflections < 1) return true;
    const ReflVis* v = VisOf(s, false);
    if (!v) return true;
    if (g_frameNo - v->drawn > 3) return false;  // its water is not being drawn
    if (!v->known || g_frameNo - v->pixFrame > 8) return true;
    if (v->pixels == 0) return false;  // drawn, but all of it hidden
    D3DSURFACE_DESC bd = {};
    if (g_bb) g_bb->GetDesc(&bd);
    const double screen = static_cast<double>(bd.Width) * bd.Height;
    if (screen > 0 && v->pixels < screen * 0.002) return ((g_frameNo + static_cast<unsigned>(slot)) & 3u) == 0;  // far away
    return true;
}
void ForgetRtKinds() {
    for (ReflVis& v : g_reflVis) v = ReflVis{};
    for (RtKind& k : g_rtKinds) k = {};
    g_inRefl = g_reflSkip = false;
}
double NowS() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / static_cast<double>(f.QuadPart);
}
// once a frame (Present): the frame's time, and whether the reflections take turns from now on
void ReflectionRate() {
    {  // the culling's count, every 2 minutes while it skips
        static double logAt = 0;
        static long logged = 0;
        if (g_statReflCulled + g_statReflShared + g_statReflBudget != logged && NowS() - logAt > 120.0) {
            logAt = NowS();
            LOG("water: reflection passes so far: %ld skipped (water hidden, off screen or far), %ld copied (same height), %ld taking turns",
                g_statReflCulled, g_statReflShared, g_statReflBudget);
            logged = g_statReflCulled + g_statReflShared + g_statReflBudget;
        }
    }
    static double last = 0;
    static uint32_t slow = 0;  // the last 32 frames, a bit each: over the budget
    const double now = NowS(), dt = last > 0 ? now - last : 0;
    last = now;
    ++g_frameNo;
    const int lim = g_cfg.fpsLimit >= 30 ? g_cfg.fpsLimit : 60;
    const double budget = 1.0 / lim;
    slow = (slow << 1) | (dt > budget * 1.15 ? 1u : 0u);
    const bool active = now - g_reflLastSeen < 1.0;  // a reflection drawn within the last second
    const bool was = g_reflHalf;
    (void)active;
    g_reflHalf = false;  // (0.60: the every-other-frame modes are gone: WaterReflections=2 takes turns instead)
    if (g_reflHalf != was) {
        static int logs = 0;
        if (logs++ < 20) LOG("water: reflections %s", g_reflHalf ? "redrawn every other frame (frames over the budget)" : "redrawn every frame again");
    }
}

// The game's render surfaces (RenderSurface: the character shadows, the hi-res water's texture
// layer) were made for a 64x64 target without a depth buffer of their own: they are drawn with the
// back buffer's, in the middle of the frame, so their draws were depth-tested against whatever the
// scene had left in its top-left corner. At 64x64 that corner is mostly sky; a raised surface
// (WaterTextureSize, ShadowResolution) reaches into the scene's depth, and its draws failed where
// rocks and trees were: the dark rectangles repeating across the water (native Direct3D 9 on
// NVIDIA; on DXVK depending on what the depth held). Such a surface gets our depth buffer, cleared
// each time the surface is bound.
IDirect3DSurface9* g_rsSurf[16] = {};
int g_rsNext = 0;
bool IsRenderSurface(IDirect3DSurface9* s) {
    for (IDirect3DSurface9* r : g_rsSurf)
        if (r && r == s) return true;
    return false;
}

void FixDepthFor(IDirect3DDevice9* d, IDirect3DSurface9* rt) {
    if (rt == g_bbId || (g_bb && rt == g_bb)) {
        if (g_dsSwapped) {
            oSetDS(d, g_savedDS);
            g_curDS = g_savedDS;
            g_dsSwapped = false;
        }
        return;
    }
    IDirect3DSurface9* ds = nullptr;
    if (FAILED(d->GetDepthStencilSurface(&ds)) || !ds) return;  // no depth buffer: nothing to match
    D3DSURFACE_DESC rd, dd;
    rt->GetDesc(&rd);
    ds->GetDesc(&dd);
    ds->Release();
    const bool own = rd.MultiSampleType == D3DMULTISAMPLE_NONE && IsRenderSurface(rt);
    if (own) {
        if (!EnsureRtDepth(d, rd, dd)) return;
        if (!g_dsSwapped) {
            g_savedDS = g_curDS ? g_curDS : nullptr;
            if (!g_savedDS) {
                IDirect3DSurface9* cur = nullptr;
                if (SUCCEEDED(d->GetDepthStencilSurface(&cur)) && cur) {
                    g_savedDS = cur;
                    cur->Release();
                }
            }
            g_dsSwapped = true;
        }
        oSetDS(d, g_rtDepth);
        g_curDS = g_rtDepth;
        oClear(d, 0, nullptr, D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0, 1.0f, 0);  // (the viewport is the surface's now)
        static int n = 0;
        if (n++ < 3) LOG("ssao: render surface %ux%u drawn with a cleared depth buffer of its own", rd.Width, rd.Height);
        return;
    }
    if (dd.Width >= rd.Width && dd.Height >= rd.Height && dd.MultiSampleType == rd.MultiSampleType) return;
    if (rd.MultiSampleType != D3DMULTISAMPLE_NONE) return;  // (the game has no multisampled targets of its own)
    if (!EnsureRtDepth(d, rd, dd)) return;
    if (!g_dsSwapped) {
        g_savedDS = g_curDS ? g_curDS : nullptr;
        if (!g_savedDS) {  // not tracked yet: ask (the game's auto depth buffer outlives this)
            IDirect3DSurface9* cur = nullptr;
            if (SUCCEEDED(d->GetDepthStencilSurface(&cur)) && cur) {
                g_savedDS = cur;
                cur->Release();
            }
        }
        g_dsSwapped = true;
    }
    oSetDS(d, g_rtDepth);
    g_curDS = g_rtDepth;
}

HRESULT STDMETHODCALLTYPE SetRT_H(IDirect3DDevice9* d, DWORD i, IDirect3DSurface9* s) {
    if (g_probeRec && i == 0 && !g_inRun) {
        D3DSURFACE_DESC sd = {};
        if (s) s->GetDesc(&sd);
        ProbeNote("render target: %s %ux%u ms %d", s == g_bb ? "back buffer" : s ? "surface" : "none", sd.Width, sd.Height, static_cast<int>(sd.MultiSampleType));
    }
    if (i == 0) g_curRT = s;
    if (i == 0 && !g_inRun) {
        const int slot = s ? ReflSlot(s) : -1;
        g_inRefl = slot >= 0;
        g_reflSkip = false;
        if (g_inRefl && !g_reflSkip && !ReflWanted(s, slot)) g_reflSkip = true, ++g_statReflCulled;
        g_reflDecide = g_inRefl && !g_reflSkip;
        g_reflCur = s, g_reflCurSlot = slot;
        if (g_inRefl) {
            ++g_statReflPasses;
            g_reflLastSeen = NowS();
        }
    }
    const HRESULT hr = oSetRT(d, i, s);
    if (i == 0 && s && !g_inRun && g_cfg.rtDepthFix && SUCCEEDED(hr)) FixDepthFor(d, s);
    return hr;
}

HRESULT STDMETHODCALLTYPE DIPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT mi, UINT nv, UINT pc, const void* idx, D3DFORMAT f,
                                  const void* v, UINT stride) {
    if (ReflSkipDraw(d)) return D3D_OK;
    if (g_pending && !g_done && stride == 28 && (!g_bookMode || g_bookZDraws > 0)) Run();  // (the book: after its pages, not at the picture behind it)  // 2D layer: FVF 0x144 (XYZRHW, DIFFUSE, TEX1)
    const HRESULT hr = oDIPUP(d, t, mi, nv, pc, idx, f, v, stride);
    if (g_probeRec) ++g_probeDraws;
    if (diag::On()) diag::CountDraw();
    if (stride != 28 && Mirroring() && DepthWriting(d)) {
        ++g_statMirror;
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
    loadprof::NotePresentThread();
    ReflectionRate();
    g_bookMode = hud::BookShown() && !levels::InLevel();
    if (g_cfg.debugTrace != diag::On()) g_cfg.debugTrace ? diag::Start() : diag::Stop();
    if (diag::On()) diag::OnPresent(d);
    if (g_pending && !g_done && d == g_dev) {
        // the game has ended its scene by now; drawing outside one is dropped by strict drivers
        const HRESULT begin = d->BeginScene();
        Run();
        if (SUCCEEDED(begin)) d->EndScene();
    }
    DebugOverride();
    if (g_probeRec) {
        ProbeNote("present");
        LOG("aoprobe: one frame, %s:\n%s", levels::CurrentTitle().c_str(), g_probeLog.c_str());
        g_probeRec = false;
        g_probeLog.clear();
    }
    {
        static DWORD next = 0;
        if (GetTickCount() >= next) {
            next = GetTickCount() + 1500;
            if (GetPrivateProfileIntA("Debug", "AOProbe", 0, ConfigPath())) {
                WritePrivateProfileStringA("Debug", "AOProbe", "0", ConfigPath());
                InterlockedExchange(&g_probeArm, 1);
            }
        }
    }
    if (InterlockedExchange(&g_probeArm, 0)) {
        g_probeRec = true;
        g_probeDraws = g_probeMaskDraws = g_probeErase = 0;
        g_probeLog.clear();
        D3DSURFACE_DESC bd = {};
        if (g_bb) g_bb->GetDesc(&bd);
        char b[200];
        std::snprintf(b, sizeof(b), "  setup: %ux%u ms %d, AO %s, %s, renderer %s, debug view %d\n", bd.Width, bd.Height, static_cast<int>(bd.MultiSampleType),
                      g_cfg.ao ? "on" : "off", g_status, g_cfg.renderer ? "Vulkan (DXVK)" : "Direct3D 9", g_debugView);
        g_probeLog = b;
    }
    g_pending = g_done = false;
    g_pairCount = 0;
    g_maskUsed = false;
    g_probeErase = 0;

    if (!diag::On()) return oPresent(d, a, b, w, r);
    const double t0 = NowS();
    const HRESULT hr = oPresent(d, a, b, w, r);
    diag::NotePresentWait(NowS() - t0);
    return hr;
}

HRESULT STDMETHODCALLTYPE SetDS_H(IDirect3DDevice9* d, IDirect3DSurface9* s) {
    if (g_probeRec && !g_inRun) {
        D3DSURFACE_DESC sd = {};
        if (s) s->GetDesc(&sd);
        ProbeNote("depth buffer: %s %ux%u ms %d", s == g_autoDS ? "the game's main one" : s == g_depthSurf ? "the AO's INTZ" : s ? "another" : "none", sd.Width,
                  sd.Height, static_cast<int>(sd.MultiSampleType));
    }
    // the game putting its depth buffer back: without MSAA that is now our INTZ texture. With MSAA
    // (redraw or RESZ) the game keeps its own multisampled one; 0.12 swapped it in the RESZ case
    // too, which paired a single-sample depth buffer with the multisampled back buffer: draws that
    // strict drivers drop (characters, the F1 menu) or depth-test wrongly.
    if (g_active && !g_msaa && s && s == g_autoDS) s = g_depthSurf;
    if (!g_inRun) g_dsSwapped = false;  // the game chose a depth buffer itself
    // ... but while a render surface of the game's is bound (the water reflection, a shadow), a
    // depth buffer that doesn't fit it (multisampled, or smaller) makes strict drivers drop every
    // draw into it: the reflection came out empty on native Direct3D 9 with MSAA, although Wine
    // and DXVK forgive it. (0.16 only fixed this when the game set the target, not when it set the
    // depth buffer after the target.)
    if (!g_inRun && g_cfg.rtDepthFix && s && g_curRT && g_curRT != g_bbId && g_curRT != g_bb) {
        IDirect3DSurface9* cur = nullptr;
        if (SUCCEEDED(d->GetRenderTarget(0, &cur)) && cur) {
            D3DSURFACE_DESC rd, dd;
            if (cur != g_bbId && SUCCEEDED(cur->GetDesc(&rd)) && SUCCEEDED(s->GetDesc(&dd)) && rd.MultiSampleType == D3DMULTISAMPLE_NONE &&
                (dd.Width < rd.Width || dd.Height < rd.Height || dd.MultiSampleType != rd.MultiSampleType || (IsRenderSurface(cur) && s != g_rtDepth)) &&
                EnsureRtDepth(d, rd, dd)) {
                g_savedDS = s;
                g_dsSwapped = true;
                s = g_rtDepth;
            }
            cur->Release();
        }
    }
    g_curDS = s;
    return oSetDS(d, s);
}

}  // namespace

// water.cpp: is `s` a reflection target, and its water surface drawn this frame (pixels from a query of an
// earlier frame, when `havePixels`)
bool IsReflectionSurface(void* s) {
    for (const RtKind& k : g_rtKinds)
        if (k.s == s) return k.refl;
    return false;
}
void ReflectionDrawn(void* s, unsigned long pixels, bool havePixels, unsigned frame) {
    ReflVis* v = VisOf(static_cast<IDirect3DSurface9*>(s), true);
    if (!v) return;
    if (!havePixels) {
        v->drawn = g_frameNo;
        return;
    }
    if (v->known && v->pixFrame == frame) v->pixels += pixels;  // another draw of the same water that frame
    else v->pixels = pixels, v->pixFrame = frame;
    v->known = true;
}
unsigned FrameNo() { return g_frameNo; }
// 0.62: the scene's depth so far this frame, for the hi-res water's shoreline (water.cpp): a texture of the
// back buffer's size, or null. With MSAA and the RESZ resolve it is resolved here (once a frame, before the
// first water draw: the land under the water is all drawn by then); with the redraw copy it is current;
// without MSAA it is the depth buffer itself, readable only while the draw writes no depth (zwriteOff).
// copyOnly: a copy of the depth as it is now, never the depth buffer itself (water.cpp's mud pass: the mud has
// written its depth by the time it is read); again: resolve again even if this frame's is done (once per caller)
IDirect3DTexture9* SceneDepth(IDirect3DDevice9* d, bool zwriteOff, float* size, bool copyOnly, bool again) {
    if (!g_active || !g_depthTex || d != g_dev || g_inRun || g_done || (g_bb && g_curRT != g_bb)) return nullptr;
    size[0] = static_cast<float>(g_w), size[1] = static_cast<float>(g_h);
    if (!g_msaa) return !copyOnly && zwriteOff && g_curDS == g_depthSurf ? g_depthTex : nullptr;
    if (g_mirror) return !copyOnly && (g_cfg.ao || g_cfg.dof || g_cfg.torchLight) ? g_depthTex : nullptr;
    if (!g_resz || !g_reszChecked) return nullptr;
    static unsigned resolved = ~0u;
    if (resolved == g_frameNo && !again) return g_depthTex;
    resolved = g_frameNo;
    // the same resolve as RunBody's, with everything it touches put back (this is mid-frame)
    DWORD ps = 0, fvf = 0, ze = 0, zw = 0, cw = 0;
    d->GetRenderState(D3DRS_POINTSIZE, &ps);
    d->GetRenderState(D3DRS_ZENABLE, &ze);
    d->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
    d->GetFVF(&fvf);
    IDirect3DVertexDeclaration9* decl = nullptr;
    d->GetVertexDeclaration(&decl);
    IDirect3DVertexBuffer9* vb = nullptr;
    UINT off = 0, stride = 0;
    d->GetStreamSource(0, &vb, &off, &stride);
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* pxs = nullptr;
    d->GetVertexShader(&vs);
    d->GetPixelShader(&pxs);
    IDirect3DBaseTexture9* t0 = nullptr;
    d->GetTexture(0, &t0);
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetFVF(D3DFVF_XYZ);
    d->SetTexture(0, g_depthTex);
    d->SetRenderState(D3DRS_ZENABLE, FALSE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    const float pt[3] = {0, 0, 0};
    d->DrawPrimitiveUP(D3DPT_POINTLIST, 1, pt, sizeof(pt));
    d->SetRenderState(D3DRS_POINTSIZE, kReszCode);
    d->SetRenderState(D3DRS_POINTSIZE, ps);
    d->SetRenderState(D3DRS_ZENABLE, ze);
    d->SetRenderState(D3DRS_ZWRITEENABLE, zw);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, cw);
    d->SetTexture(0, t0);
    d->SetStreamSource(0, vb, off, stride);
    if (decl) d->SetVertexDeclaration(decl);
    else d->SetFVF(fvf);
    d->SetVertexShader(vs);
    d->SetPixelShader(pxs);
    if (t0) t0->Release();
    if (vb) vb->Release();
    if (decl) decl->Release();
    if (vs) vs->Release();
    if (pxs) pxs->Release();
    return g_depthTex;
}
// drawing into the screen's back buffer (not a reflection, shadow or simulation target)
// the readable depth is the depth buffer itself (no MSAA): a draw may read it only while it writes none
bool DepthIsBuffer() { return !g_msaa; }
bool IsBackBufferTarget(IDirect3DDevice9* d) { return g_active && d == g_dev && g_bb && g_curRT == g_bb && !g_inRun; }
// Harry has the torch out (wet.cpp: he dries faster by it)
bool TorchInHand() { return TorchHeld(); }
bool InOwnPass() { return g_inRun; }
long ReflectionsCulled() { return g_statReflCulled; }
void NoteRenderSurface(void* surface) {
    if (!surface) return;
    IDirect3DSurface9* s = static_cast<IDirect3DSurface9*>(surface);
    if (IsRenderSurface(s)) return;
    ForgetRtKinds();
    g_rsSurf[g_rsNext] = s;
    g_rsNext = (g_rsNext + 1) % 16;
}

const char* DebugViewName(int v) {
    static const char* const k[] = {"Off", "Grey world (textures off, light kept)", "Ambient occlusion only",
                                    "Grey world with ambient occlusion", "AO distance stripes (depth check)", "Wireframe"};
    return v >= 0 && v < kViewCount ? k[v] : "?";
}
// The debug view lasts one session: 0.38 kept it in the ini, and a grey world left on (its textures
// swapped for plain grey on every opaque draw) looked like a broken game in the next ones.
int GetDebugView() {
    if (g_debugView < 0) g_debugView = 0;
    if (g_debugView < 0 || g_debugView >= kViewCount) g_debugView = 0;
    return g_debugView;
}
void SetDebugView(int v) {
    g_debugView = v >= 0 && v < kViewCount ? v : 0;
    WritePrivateProfileStringA("Debug", "DebugView", nullptr, ConfigPath());  // (an old saved one goes)
}

void Probe() { InterlockedExchange(&g_probeArm, 1); }

const char* Status() { return g_status; }
void Stats(diag::RenderStats& out) {
    out.runs = g_statRuns;
    out.mirrorDraws = g_statMirror;
    out.projX = g_proj[0];
    out.projY = g_proj[5];
    out.reflDraws = g_statReflDraws;
    out.reflSkipped = g_statReflSkipped;
    out.reflPasses = g_statReflPasses;
    out.reflHalf = g_reflHalf;
    g_statReflDraws = g_statReflSkipped = 0;
    g_statReflPasses = 0;
    g_statRuns = 0;
    g_statMirror = 0;
}
void* PresentEntry() { return oPresent ? reinterpret_cast<void*>(&Present_H) : nullptr; }
void ChainPresent(void* next) { oPresent = reinterpret_cast<Present_t>(next); }
void RememberBackBuffer();

void OnDevice(IDirect3DDevice9* dev) {
    GetDebugView();
    if (oPresent) {
        // a second device (the hooks are on the shared vtable already): move the resources over
        if (dev != g_dev) {
            if (g_dev) {
                ReleaseDefault();
                g_psAO = nullptr;
                Rel(g_vs), Rel(g_psAOq[0]), Rel(g_psAOq[1]), Rel(g_psAOq[2]), Rel(g_psComp), Rel(g_psTorch), Rel(g_psFxaa), Rel(g_psProbe), Rel(g_decl), Rel(g_vb);
                g_reszChecked = false;
            }
            g_dev = dev;
            postfx::OnDevice(dev);
            RememberBackBuffer();
            g_pending = g_done = false;
            LOG("ssao: new device %p", static_cast<void*>(dev));
            if (g_supported && Wanted()) CreateDefault();
        }
        return;
    }
    g_dev = dev;
    postfx::OnDevice(dev);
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
    patch::DeviceHook(dev, 94, reinterpret_cast<void*>(&VSC_H), &oVSC);
    patch::DeviceHook(dev, 43, reinterpret_cast<void*>(&Clear_H), &oClear);
    patch::DeviceHook(dev, 84, reinterpret_cast<void*>(&DIPUP_H), &oDIPUP);
    patch::DeviceHook(dev, 17, reinterpret_cast<void*>(&Present_H), &oPresent);
    patch::DeviceHook(dev, 39, reinterpret_cast<void*>(&SetDS_H), &oSetDS);
    patch::DeviceHook(dev, 37, reinterpret_cast<void*>(&SetRT_H), &oSetRT);
    patch::DeviceHook(dev, 81, reinterpret_cast<void*>(&DP_H), &oDP);
    patch::DeviceHook(dev, 82, reinterpret_cast<void*>(&DIP_H), &oDIP);
    patch::DeviceHook(dev, 83, reinterpret_cast<void*>(&DPUP_H), &oDPUP);
    RememberBackBuffer();
    if (!g_supported) {
        g_status = "off: the GPU/driver has no readable depth format (INTZ)";
        LOG("ssao: INTZ depth textures not supported, ambient occlusion off");
        return;
    }
    if (Wanted()) CreateDefault();
}

void BeforeReset() {
    water::ReleaseQueries();
    ForgetRtKinds();
    if (g_dev) ReleaseDefault();
}

void RememberBackBuffer() {
    IDirect3DSurface9* bb = nullptr;
    if (g_dev && SUCCEEDED(g_dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
        g_bbId = bb;
        bb->Release();
    }
}

void AfterReset() {
    RememberBackBuffer();
    if (g_dev && Wanted()) CreateDefault();
}

// menu toggles: create the resources on demand (they are only made when AO or FXAA is on)
void Refresh() {
    if (g_dev && !g_active && g_supported && Wanted()) CreateDefault();
}

bool MainCamera(float* pos, float* fwd) {
    EnterCriticalSection(&g_camCs);
    const bool ok = g_camTick && GetTickCount() - g_camTick < 500;
    if (ok) std::memcpy(pos, g_cam, 12), std::memcpy(fwd, g_cam + 3, 12);
    LeaveCriticalSection(&g_camCs);
    return ok;
}

float Openness() { return GetTickCount() - g_opennessTick < 2000 ? g_openness : -1.0f; }

}  // namespace ssao
