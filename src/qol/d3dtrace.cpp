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
    T("  DrawIndexedPrimitiveUP type %d verts %u count %u stride %u fvf %08lX from %p", t, nv, c, s, g_fvf, __builtin_return_address(0));
    Verts(v, s, nv);
    return oDIPUP(d, t, mi, nv, c, idx, f, v, s);
}
HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT sv, UINT c) {
    T("  DrawPrimitive type %d start %u count %u fvf %08lX from %p", t, sv, c, g_fvf, __builtin_return_address(0));
    return oDP(d, t, sv, c);
}
HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT bv, UINT mi, UINT nv, UINT si, UINT c) {
    T("  DrawIndexedPrimitive type %d verts %u count %u fvf %08lX from %p", t, nv, c, g_fvf, __builtin_return_address(0));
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
    if (f && n) T("  SetVSConstantF c%u x%u: %.3f %.3f %.3f %.3f", r, n, f[0], f[1], f[2], f[3]);
    return oSetVSC(d, r, f, n);
}
HRESULT STDMETHODCALLTYPE SetVP_H(IDirect3DDevice9* d, const D3DVIEWPORT9* v) {
    if (v) T("  SetViewport %lu %lu %lu %lu", v->X, v->Y, v->Width, v->Height);
    return oSetVP(d, v);
}
HRESULT STDMETHODCALLTYPE Clear_H(IDirect3DDevice9* d, DWORD n, const D3DRECT* r, DWORD f, D3DCOLOR c, float z, DWORD s) {
    T("  Clear flags %lX color %08lX", f, c);
    return oClear(d, n, r, f, c, z, s);
}

template <typename Fn>
void Swap(IDirect3DDevice9* dev, int slot, Fn hook, Fn* orig) {
    *orig = reinterpret_cast<Fn>(patch::VtableSwap(dev, slot, reinterpret_cast<void*>(hook)));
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
    LOG("trace: armed for %u frame(s)", static_cast<unsigned>(g_frames.size()));
}

}  // namespace d3dtrace
