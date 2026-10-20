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
//
// HUD in the corners ([Display] HudCorners): the in-game HUD keeps its 4:3 size but each piece
// moves to the side of the screen it belongs to. Its 3D window (hearts, item icons; projection set
// up from 0x5D2DD5, fov 45) uploads the projection to c24..c27, view*projection to c32..c35 and
// each piece's world matrix to c44.. (transposed rows, translation in .w). When a piece's origin
// lands in the left or right third of the 4:3 area, its x row is offset by dx * w row so the 4:3
// area's edge meets the screen's (dx = +-(1 - 4:3 width / screen width) in NDC); the 2D layer's
// pieces (counters next to the icons...) get the same shift. Frames that show a menu book (another
// 3D UI window) leave the 2D layer centred, so menu text stays on its page.
#include <d3d9.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/widescreen_state.h"

namespace screenshot { bool Hidden(); }

namespace hud {
namespace {

// ---- projections of the 3D UI windows (set in widescreen.cpp's E3DWindow::SetPerspective hook)
struct Proj {
    float xs = 0, ys = 0, zz = 0;
};
Proj g_hudProj;
Proj g_uiProj[8];
int g_uiCount = 0;
Proj Make(float fovDeg, float aspect, float zn, float zf) {
    Proj p;
    p.ys = 1.0f / std::tan(fovDeg * 3.14159265f / 360.0f);
    p.xs = aspect > 0 ? p.ys / aspect : p.ys;
    p.zz = zf / (zn - zf);
    return p;
}
bool Same(const Proj& p, const float* c24) {
    return p.ys != 0 && std::fabs(c24[0] - p.xs) < 2e-3f && std::fabs(c24[5] - p.ys) < 2e-3f && std::fabs(c24[10] - p.zz) < 2e-3f;
}

float SideShift();

// ---- render-thread state of the current frame
bool g_inHud = false;           // the HUD window's projection is the current one
bool g_bones = false;           // the last world upload was a skinned one (bone palette)
float g_vp[16], g_p[16];        // its view*projection (c32..c35) and projection (c24..c27) as uploaded
bool g_haveVp = false, g_haveP = false;
float g_dxNow = 0;              // shift currently uploaded
bool g_bookThis = false, g_bookLast = false;  // a menu book's window this / last frame

// HUD widgets. A widget (the hearts and their bar, a boss's health row, the item cross) is several
// pieces; moving each piece by where *it* is split rows apart (a long bar's far end stayed while its
// start moved). So the pieces of a frame are grouped into widgets (same row, no wide gap), and the
// next frame moves every piece of a widget by the widget's anchor: left if it starts in the left
// third of the 4:3 area and doesn't reach the right third, right in the mirror case, else stays.
struct Piece {
    float x, y;
};
struct Widget {
    float x0, x1, y0, y1, dx;
};
std::vector<Piece> g_pieces;    // this frame's (render thread)
std::vector<Widget> g_widgets;  // from the last frame with a HUD
bool g_hudThis = false;

void BuildWidgets() {
    std::vector<Widget> out;
    const float s = SideShift(), half = 1.0f - s;  // half width of the 4:3 area in NDC
    std::vector<Piece> p = g_pieces;
    std::sort(p.begin(), p.end(), [](const Piece& a, const Piece& b) { return a.y < b.y; });
    size_t i = 0;
    while (i < p.size()) {  // rows: pieces within 0.035 of the row's first
        size_t j = i;
        while (j < p.size() && p[j].y - p[i].y < 0.035f) ++j;
        std::vector<Piece> row(p.begin() + static_cast<long>(i), p.begin() + static_cast<long>(j));
        std::sort(row.begin(), row.end(), [](const Piece& a, const Piece& b) { return a.x < b.x; });
        size_t k = 0;
        while (k < row.size()) {  // widgets: split where the gap is wider than a third of the 4:3 area
            Widget w = {row[k].x, row[k].x, row[k].y, row[k].y, 0};
            size_t m = k + 1;
            while (m < row.size() && row[m].x - row[m - 1].x < half * 0.6f) {
                w.x1 = row[m].x;
                if (row[m].y < w.y0) w.y0 = row[m].y;
                if (row[m].y > w.y1) w.y1 = row[m].y;
                ++m;
            }
            if (w.x0 < -half / 3.0f && w.x1 < half / 3.0f) w.dx = -s;
            else if (w.x1 > half / 3.0f && w.x0 > -half / 3.0f) w.dx = s;
            out.push_back(w);
            k = m;
        }
        i = j;
    }
    g_widgets.swap(out);
}

float WidgetShift(float x, float y, float margin) {
    for (const Widget& w : g_widgets)
        if (x >= w.x0 - margin && x <= w.x1 + margin && y >= w.y0 - margin && y <= w.y1 + margin) return w.dx;
    return 0;
}

using VSC_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, const float*, UINT);
VSC_t oVSC = nullptr;

float SideShift() {  // NDC distance from the 4:3 area's edge to the screen's
    const float D = ws::DisplayAspect();
    if (!g_cfg.hudCorners || !g_cfg.widescreen || !(D > 4.0f / 3.0f + 0.01f)) return 0.0f;
    return 1.0f - (4.0f / 3.0f) / D;
}

void Upload(IDirect3DDevice9* d, float dx) {
    float m[16];
    if (g_haveP) {
        std::memcpy(m, g_p, sizeof(m));
        for (int k = 0; k < 4; ++k) m[k] += dx * m[12 + k];
        oVSC(d, 24, m, 4);
    }
    if (g_haveVp) {
        std::memcpy(m, g_vp, sizeof(m));
        for (int k = 0; k < 4; ++k) m[k] += dx * m[12 + k];
        oVSC(d, 32, m, 4);
    }
    g_dxNow = dx;
}

// skinned piece: right corner when its root projects into the right third of the 4:3 area, else left
float g_boneP[3] = {0, 0, 0};
float BoneShift() {
    const float s = SideShift();
    if (!g_haveVp) return -s;
    const float* v = g_vp;
    const float cx = v[0] * g_boneP[0] + v[1] * g_boneP[1] + v[2] * g_boneP[2] + v[3];
    const float cw = v[12] * g_boneP[0] + v[13] * g_boneP[1] + v[14] * g_boneP[2] + v[15];
    if (!(cw > 1e-4f)) return -s;
    return cx / cw > (1.0f - s) / 3.0f ? s : -s;
}

HRESULT STDMETHODCALLTYPE VSC_H(IDirect3DDevice9* d, UINT r, const float* f, UINT n) {
    if (!f) return oVSC(d, r, f, n);
    if (r == 24 && n >= 4) {
        g_inHud = Same(g_hudProj, f);
        if (!g_inHud)
            for (int i = 0; i < g_uiCount; ++i) g_bookThis |= Same(g_uiProj[i], f);
        g_haveVp = false;
        g_dxNow = 0;
        if (g_inHud) {
            std::memcpy(g_p, f, sizeof(g_p));
            g_haveP = true;
        } else {
            g_haveP = false;
        }
        return oVSC(d, r, f, n);
    }
    // The HUD's bars (the bamboo rods behind the hearts and the other rows, the item cross's rods) are
    // skinned: their bone matrices go to c44 (n >= 6) and c50, often just before the window's
    // projection. A bone's translation is near the rod's root: the hearts' bars sit left of the
    // centre (x -10..-45 in the HUD's space), the item cross far right (+240), so the root's side of
    // the screen picks the corner (0.21.0 sent all of them left: the cross stayed mid-screen).
    if (r == 44 || r == 50) {
        g_bones = (r == 50) || n >= 6;
        if (g_bones) {
            g_boneP[0] = f[3];
            g_boneP[1] = f[7];
            g_boneP[2] = f[11];
        }
    }
    if (!g_inHud) return oVSC(d, r, f, n);
    if (r == 32 && n >= 4) {
        std::memcpy(g_vp, f, sizeof(g_vp));
        g_haveVp = true;
        const HRESULT hr = oVSC(d, r, f, n);
        if (g_bones && SideShift() > 0) Upload(d, BoneShift());
        else if (g_dxNow != 0) Upload(d, g_dxNow);
        return hr;
    }
    if (g_bones && g_haveVp && (r == 44 || r == 50)) {
        const HRESULT hr = oVSC(d, r, f, n);
        if (SideShift() > 0 && g_dxNow != BoneShift()) Upload(d, BoneShift());
        return hr;
    }
    if (r == 44 && n >= 3 && g_haveVp) {
        float dx = 0;
        if (SideShift() > 0) {
            const float p[4] = {f[3], f[7], f[11], 1.0f};  // the piece's origin
            const float cx = g_vp[0] * p[0] + g_vp[1] * p[1] + g_vp[2] * p[2] + g_vp[3] * p[3];
            const float cy = g_vp[4] * p[0] + g_vp[5] * p[1] + g_vp[6] * p[2] + g_vp[7] * p[3];
            const float cw = g_vp[12] * p[0] + g_vp[13] * p[1] + g_vp[14] * p[2] + g_vp[15] * p[3];
            if (cw > 1e-4f) {
                const Piece pc = {cx / cw, cy / cw};
                if (g_pieces.size() < 512) g_pieces.push_back(pc);
                g_hudThis = true;
                dx = WidgetShift(pc.x, pc.y, 0.01f);
            }
        }
        if (dx != g_dxNow) Upload(d, dx);
    }
    return oVSC(d, r, f, n);
}

}  // namespace

void NoteWindow(bool isHud, float fovDeg, float aspect, float zn, float zf) {
    const Proj p = Make(fovDeg, aspect, zn, zf);
    if (isHud) {
        g_hudProj = p;
        return;
    }
    for (int i = 0; i < g_uiCount; ++i)
        if (std::fabs(g_uiProj[i].xs - p.xs) < 1e-4f && std::fabs(g_uiProj[i].ys - p.ys) < 1e-4f && std::fabs(g_uiProj[i].zz - p.zz) < 1e-4f)
            return;
    if (g_uiCount < 8) g_uiProj[g_uiCount++] = p;
    else g_uiProj[7] = p;
}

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
    if (screenshot::Hidden() && !g_bookLast && From2DLayer(ret)) return D3D_OK;  // HUD hidden (menus still show)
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
    // corners: 2D pieces drawn on a HUD widget (its counters) move with it; everything else
    // (hint boxes, prompts, menus) stays centred
    float shift = 0;
    if (SideShift() > 0 && !g_bookLast && !g_widgets.empty()) {
        float ylo = 1e9f, yhi = -1e9f;
        for (UINT i = minIdx; i < n; ++i) {
            const float y = *reinterpret_cast<const float*>(src + i * stride + 4);
            if (y < ylo) ylo = y;
            if (y > yhi) yhi = y;
        }
        // the batch's centre in the HUD window's NDC (its 4:3 area spans +-(1 - SideShift))
        const float u = ((lo + hi) * 0.5f - x0) / W * 2.0f - 1.0f;
        const float yN = 1.0f - ((ylo + yhi) * 0.5f - static_cast<float>(vp.Y)) / H * 2.0f;
        const float dx = WidgetShift(u * (1.0f - SideShift()), yN, 0.06f);
        shift = dx * W * 0.5f;
    }
    for (UINT i = minIdx; i < n; ++i) {
        float& x = *reinterpret_cast<float*>(g_buf.data() + i * stride);
        x = cx + (x - cx) * s + shift;
    }
    return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, g_buf.data(), stride);
}

}  // namespace

// Hidden HUD: the HUD window's draws are skipped
using DP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
DP_t oDP = nullptr;
DIP_t oDIP = nullptr;
HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT a, UINT b) {
    if (g_inHud && screenshot::Hidden()) return D3D_OK;
    return oDP(d, t, a, b);
}
HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT a, UINT b, UINT c, UINT e, UINT f) {
    if (g_inHud && screenshot::Hidden()) return D3D_OK;
    return oDIP(d, t, a, b, c, e, f);
}

// once per frame (overlay Present): the menu-book flag of the frame just drawn
void EndFrame() {
    g_bookLast = g_bookThis;
    g_bookThis = false;
    // the HUD window is the last 3D pass of a frame: its state must not leak into the next frame's
    // first passes (water reflection, character shadows and soft-body draws upload c32 / c44 before
    // their own projection, and were being shifted like HUD pieces)
    g_inHud = false;
    g_haveVp = g_haveP = false;
    g_dxNow = 0;
    if (g_hudThis) BuildWidgets();
    else g_widgets.clear();
    g_pieces.clear();
    g_hudThis = false;
}

void OnDevice(IDirect3DDevice9* dev) {
    if (g_orig) return;
    patch::DeviceHook(dev, 84, reinterpret_cast<void*>(&DIPUP_Hook), &g_orig);
    patch::DeviceHook(dev, 94, reinterpret_cast<void*>(&VSC_H), &oVSC);
    patch::DeviceHook(dev, 81, reinterpret_cast<void*>(&DP_H), &oDP);
    patch::DeviceHook(dev, 82, reinterpret_cast<void*>(&DIP_H), &oDIP);
    LOG("hud: 2D layer hook %s (4:3 HUD %s)", g_orig ? "installed" : "FAILED", g_cfg.hud43 ? "on" : "off");
}

}  // namespace hud
