// Debug: log the Direct3D 9 calls of selected frames ([Debug] TraceFrames=N,M,... frame numbers
// counted in Presents). Used to find how the game draws its 2D layer (HUD, menus, fades).
#include <d3d9.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace d3dtrace {
namespace {

std::set<int> g_frames;
int g_frame = 0;
bool g_on = false;
int g_lines = 0;

#define T(...)                                  \
    do {                                        \
        if (g_on && g_lines < 40000) {           \
            ++g_lines;                          \
            LOG(__VA_ARGS__);                   \
        }                                       \
    } while (0)

using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
using DPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
using DIPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*, D3DFORMAT, const void*, UINT);
using DP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using SetFVF_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD);
using SetTransform_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DTRANSFORMSTATETYPE, const D3DMATRIX*);
using SetVS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DVertexShader9*);
using SetVSC_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, const float*, UINT);
using SetVP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const D3DVIEWPORT9*);
using SetDecl_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DVertexDeclaration9*);
using Clear_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD);
using SetRT_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, IDirect3DSurface9*);
using SetDS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DSurface9*);
using SetRS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DRENDERSTATETYPE, DWORD);
using SetPS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DPixelShader9*);

Present_t oPresent;
DPUP_t oDPUP;
DIPUP_t oDIPUP;
DP_t oDP;
DIP_t oDIP;
SetFVF_t oSetFVF;
SetTransform_t oSetTransform;
SetVS_t oSetVS;
SetVSC_t oSetVSC;
SetVP_t oSetVP;
SetDecl_t oSetDecl;
Clear_t oClear;
SetRT_t oSetRT;
SetDS_t oSetDS;
SetRS_t oSetRS;
SetPS_t oSetPS;
DWORD g_fvf = 0;

void Verts(const void* v, UINT stride, UINT n) {
    if (!g_on) return;
    const float* f = static_cast<const float*>(v);
    for (UINT i = 0; i < n && i < 4; ++i) {
        const float* p = reinterpret_cast<const float*>(reinterpret_cast<const char*>(f) + i * stride);
        T("      v%u: %.1f %.1f %.3f %.3f", i, p[0], p[1], p[2], p[3]);
    }
}

std::string g_req;

HRESULT STDMETHODCALLTYPE Present_H(IDirect3DDevice9* d, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    if (g_on) T("trace: ---- end of frame %d", g_frame);
    ++g_frame;
    g_on = g_frames.count(g_frame) != 0;
    if (!g_req.empty() && GetFileAttributesA(g_req.c_str()) != INVALID_FILE_ATTRIBUTES) {  // "trace.req" next to the ini
        DeleteFileA(g_req.c_str());
        g_on = true;
    }
    if (g_on) T("trace: ---- frame %d", g_frame);
    return oPresent(d, a, b, w, r);
}
HRESULT STDMETHODCALLTYPE DPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT c, const void* v, UINT s) {
    T("  DrawPrimitiveUP type %d count %u stride %u fvf %08lX from %p", t, c, s, g_fvf, __builtin_return_address(0));
    Verts(v, s, c + 2);
    return oDPUP(d, t, c, v, s);
}
HRESULT STDMETHODCALLTYPE DIPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT mi, UINT nv, UINT c, const void* idx, D3DFORMAT f,
                                  const void* v, UINT s) {
    T("  DrawIndexedPrimitiveUP type %d verts %u count %u stride %u fvf %08lX from %p screen %d", t, nv, c, s, g_fvf, __builtin_return_address(0), *reinterpret_cast<int*>(0x920EDC));
    Verts(v, s, nv);
    return oDIPUP(d, t, mi, nv, c, idx, f, v, s);
}
HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT sv, UINT c) {
    T("  DrawPrimitive type %d start %u count %u fvf %08lX from %p screen %d", t, sv, c, g_fvf, __builtin_return_address(0), *reinterpret_cast<int*>(0x920EDC));
    return oDP(d, t, sv, c);
}
HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT bv, UINT mi, UINT nv, UINT si, UINT c) {
    T("  DrawIndexedPrimitive type %d verts %u count %u fvf %08lX from %p screen %d", t, nv, c, g_fvf, __builtin_return_address(0), *reinterpret_cast<int*>(0x920EDC));
    return oDIP(d, t, bv, mi, nv, si, c);
}
HRESULT STDMETHODCALLTYPE SetFVF_H(IDirect3DDevice9* d, DWORD f) {
    g_fvf = f;
    T("  SetFVF %08lX", f);
    return oSetFVF(d, f);
}
HRESULT STDMETHODCALLTYPE SetDecl_H(IDirect3DDevice9* d, IDirect3DVertexDeclaration9* p) {
    g_fvf = 0;
    T("  SetVertexDeclaration %p", static_cast<void*>(p));
    return oSetDecl(d, p);
}
HRESULT STDMETHODCALLTYPE SetTransform_H(IDirect3DDevice9* d, D3DTRANSFORMSTATETYPE s, const D3DMATRIX* m) {
    if (m) T("  SetTransform %d [%.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | .. | %.3f %.3f %.3f %.3f]", s, m->_11, m->_12, m->_13,
             m->_14, m->_21, m->_22, m->_23, m->_24, m->_41, m->_42, m->_43, m->_44);
    return oSetTransform(d, s, m);
}
HRESULT STDMETHODCALLTYPE SetVS_H(IDirect3DDevice9* d, IDirect3DVertexShader9* p) {
    T("  SetVertexShader %p", static_cast<void*>(p));
    return oSetVS(d, p);
}
HRESULT STDMETHODCALLTYPE SetVSC_H(IDirect3DDevice9* d, UINT r, const float* f, UINT n) {
    if (f && n) {
        T("  SetVSConstantF c%u n %u from %p", r, n, __builtin_return_address(0));
        for (UINT i = 0; i < n && i < 3; ++i)
            T("    c%u: %.3f %.3f %.3f %.3f", r + i, f[i * 4], f[i * 4 + 1], f[i * 4 + 2], f[i * 4 + 3]);
    }
    return oSetVSC(d, r, f, n);
}
HRESULT STDMETHODCALLTYPE SetVP_H(IDirect3DDevice9* d, const D3DVIEWPORT9* v) {
    if (v) {
        const int idx = *reinterpret_cast<int*>(0x920EDC);
        const float* tab = *reinterpret_cast<float**>(0x920ED4);
        T("  SetViewport %lu %lu %lu %lu from %p screen %d [%.1f %.1f %.3f %.3f]", v->X, v->Y, v->Width, v->Height,
          __builtin_return_address(0), idx, tab ? tab[idx * 4] : 0.f, tab ? tab[idx * 4 + 1] : 0.f, tab ? tab[idx * 4 + 2] : 0.f,
          tab ? tab[idx * 4 + 3] : 0.f);
    }
    return oSetVP(d, v);
}
HRESULT STDMETHODCALLTYPE Clear_H(IDirect3DDevice9* d, DWORD n, const D3DRECT* r, DWORD f, D3DCOLOR c, float z, DWORD s) {
    if (g_on) {
        D3DVIEWPORT9 vp = {};
        d->GetViewport(&vp);
        DWORD sc = 0;
        d->GetRenderState(D3DRS_SCISSORTESTENABLE, &sc);
        T("  Clear flags %lX color %08lX z %.3f rects %lu [%ld %ld %ld %ld] viewport %lu %lu %lu %lu scissor %lu from %p", f, c, z, n, r && n ? r[0].x1 : 0,
          r && n ? r[0].y1 : 0, r && n ? r[0].x2 : 0, r && n ? r[0].y2 : 0, vp.X, vp.Y, vp.Width, vp.Height, sc, __builtin_return_address(0));
    }
    return oClear(d, n, r, f, c, z, s);
}

void Surf(const char* what, DWORD i, IDirect3DSurface9* s, void* ret) {
    D3DSURFACE_DESC d = {};
    if (s) s->GetDesc(&d);
    T("  %s %lu %p (%ux%u fmt %d usage %lX ms %d) from %p", what, i, static_cast<void*>(s), d.Width, d.Height, d.Format, d.Usage,
      d.MultiSampleType, ret);
}
HRESULT STDMETHODCALLTYPE SetRT_H(IDirect3DDevice9* d, DWORD i, IDirect3DSurface9* s) {
    if (g_on) Surf("SetRenderTarget", i, s, __builtin_return_address(0));
    return oSetRT(d, i, s);
}
HRESULT STDMETHODCALLTYPE SetDS_H(IDirect3DDevice9* d, IDirect3DSurface9* s) {
    if (g_on) Surf("SetDepthStencilSurface", 0, s, __builtin_return_address(0));
    return oSetDS(d, s);
}
HRESULT STDMETHODCALLTYPE SetRS_H(IDirect3DDevice9* d, D3DRENDERSTATETYPE t, DWORD v) {
    if (t == D3DRS_ZENABLE || t == D3DRS_ZWRITEENABLE || t == D3DRS_ALPHABLENDENABLE || t == D3DRS_ALPHATESTENABLE || t == D3DRS_FOGENABLE)
        T("  SetRenderState %d = %lu", t, v);
    return oSetRS(d, t, v);
}
HRESULT STDMETHODCALLTYPE SetPS_H(IDirect3DDevice9* d, IDirect3DPixelShader9* p) {
    T("  SetPixelShader %p", static_cast<void*>(p));
    return oSetPS(d, p);
}

using SetTex_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
using SetSS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, D3DSAMPLERSTATETYPE, DWORD);
using Stretch_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*, const RECT*, D3DTEXTUREFILTERTYPE);
SetTex_t oSetTex = nullptr;
SetSS_t oSetSS = nullptr;
Stretch_t oStretch = nullptr;
HRESULT STDMETHODCALLTYPE SetTex_H(IDirect3DDevice9* d, DWORD st, IDirect3DBaseTexture9* t) {
    if (g_on) {
        if (t && t->GetType() == D3DRTYPE_TEXTURE) {
            D3DSURFACE_DESC sd = {};
            static_cast<IDirect3DTexture9*>(t)->GetLevelDesc(0, &sd);
            T("  SetTexture %lu %p (%ux%u fmt %d usage %lX levels %lu)", st, static_cast<void*>(t), sd.Width, sd.Height, sd.Format, sd.Usage,
              static_cast<unsigned long>(t->GetLevelCount()));
        } else {
            T("  SetTexture %lu %p", st, static_cast<void*>(t));
        }
    }
    return oSetTex(d, st, t);
}
HRESULT STDMETHODCALLTYPE SetSS_H(IDirect3DDevice9* d, DWORD st, D3DSAMPLERSTATETYPE t, DWORD v) {
    if (t == D3DSAMP_MAGFILTER || t == D3DSAMP_MINFILTER || t == D3DSAMP_MIPFILTER || t == D3DSAMP_ADDRESSU) T("  SetSamplerState %lu %d = %lu", st, t, v);
    return oSetSS(d, st, t, v);
}
HRESULT STDMETHODCALLTYPE Stretch_H(IDirect3DDevice9* d, IDirect3DSurface9* a, const RECT* ra, IDirect3DSurface9* b, const RECT* rb, D3DTEXTUREFILTERTYPE f) {
    if (g_on) {
        Surf("StretchRect from", 0, a, __builtin_return_address(0));
        Surf("StretchRect to", f, b, __builtin_return_address(0));
    }
    return oStretch(d, a, ra, b, rb, f);
}

// render command 4 (0x69B150, table 0x8FFF94[4]): set the viewport for a 3D window
using Cmd_t = void(__thiscall*)(void*, void*);
Cmd_t oCmd4 = nullptr;
void __fastcall Cmd4_H(void* self, void*, void* cmd) {
    if (g_on) {
        void* obj = *reinterpret_cast<void**>(static_cast<char*>(cmd) + 4);
        const uint32_t* o = static_cast<const uint32_t*>(obj);
        const float* f = static_cast<const float*>(obj);
        T("  cmd4 cmd %p obj %p vt %08X | %08X %08X | f4 %.3f f8 %.3f fC %.3f f10 %.3f f14 %.3f f18 %.3f f1C %.3f f20 %.3f f24 %.3f f28 %.3f f2C %.3f f30 %.3f f34 %.3f f38 %.3f f3C %.3f",
          cmd, obj, o ? o[0] : 0, *static_cast<uint32_t*>(cmd), *(static_cast<uint32_t*>(cmd) + 2), f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
    }
    oCmd4(self, cmd);
}

template <typename Fn>
void Swap(IDirect3DDevice9* dev, int slot, Fn hook, Fn* orig) {
    patch::DeviceHook(dev, slot, reinterpret_cast<void*>(hook), orig);
}

}  // namespace

void OnDevice(IDirect3DDevice9* dev) {
    char buf[256];
    GetPrivateProfileStringA("Debug", "TraceFrames", "", buf, sizeof(buf), ConfigPath());
    if ((!buf[0] && !g_cfg.debugDumpKey) || oPresent) return;
    g_req = ConfigPath();
    g_req = g_req.substr(0, g_req.find_last_of("\\/") + 1) + "trace.req";
    for (char* p = strtok(buf, ", "); p; p = strtok(nullptr, ", ")) g_frames.insert(atoi(p));
    Swap(dev, 17, &Present_H, &oPresent);
    Swap(dev, 83, &DPUP_H, &oDPUP);
    Swap(dev, 84, &DIPUP_H, &oDIPUP);
    Swap(dev, 81, &DP_H, &oDP);
    Swap(dev, 82, &DIP_H, &oDIP);
    Swap(dev, 89, &SetFVF_H, &oSetFVF);
    Swap(dev, 87, &SetDecl_H, &oSetDecl);
    Swap(dev, 44, &SetTransform_H, &oSetTransform);
    Swap(dev, 92, &SetVS_H, &oSetVS);
    Swap(dev, 94, &SetVSC_H, &oSetVSC);
    Swap(dev, 47, &SetVP_H, &oSetVP);
    Swap(dev, 43, &Clear_H, &oClear);
    Swap(dev, 37, &SetRT_H, &oSetRT);
    Swap(dev, 39, &SetDS_H, &oSetDS);
    Swap(dev, 65, &SetTex_H, &oSetTex);
    Swap(dev, 69, &SetSS_H, &oSetSS);
    Swap(dev, 34, &Stretch_H, &oStretch);
    Swap(dev, 57, &SetRS_H, &oSetRS);
    Swap(dev, 107, &SetPS_H, &oSetPS);
    if (!oCmd4) {
        oCmd4 = *reinterpret_cast<Cmd_t*>(0x8FFFA4);
        const uintptr_t h = reinterpret_cast<uintptr_t>(&Cmd4_H);
        patch::Write(0x8FFFA4, &h, 4);
    }
    LOG("trace: armed for %u frame(s)", static_cast<unsigned>(g_frames.size()));
}

}  // namespace d3dtrace
