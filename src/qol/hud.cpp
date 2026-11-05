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

namespace cutscenes { bool Active(); }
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
bool g_bookThis = false, g_bookLast = false;  // a menu book's window this / last frame

// HUD widgets. A widget (the hearts and their bar, a boss's health row, the item cross) is several
// pieces; moving each piece by where *it* is split rows apart (a long bar's far end stayed while its
// start moved). So the pieces of a frame are grouped into widgets (same row, no wide gap), and the
// next frame moves every piece of a widget by the widget's anchor: left if it starts in the left
// third of the 4:3 area and doesn't reach the right third, right in the mirror case, else stays.
//
// Size and position ([HUD] Scale, TopLeft..BottomCentre): each widget belongs to a region (its side
// and its half of the screen); the region's transform scales about the region's screen corner (the
// top-left HUD shrinks towards the top-left corner, margins included), then moves by the region's
// offset. In clip space: x' = s*x + tx*w, y' = s*y + ty*w.
struct Piece {
    float x, y;
};
struct Xf {
    float s = 1, tx = 0, ty = 0;
    bool operator!=(const Xf& o) const { return s != o.s || tx != o.tx || ty != o.ty; }
};
struct Widget {
    float x0, x1, y0, y1;
    int region;
};
Xf g_xfNow;                     // transform currently uploaded
bool g_logFrame = false;        // [Debug] HudLog: log this frame's pieces
int g_lastRegion = -1;          // the region of the last piece placed in this HUD pass
std::vector<Piece> g_pieces;    // this frame's (render thread)
std::vector<Widget> g_widgets;  // from the last frame with a HUD
bool g_hudThis = false;
DWORD g_hudSeenAt = 0;          // GetTickCount of the last frame with HUD pieces

// regions: 0 top-left, 1 top-right, 2 top-centre, 3 bottom-left, 4 bottom-right, 5 bottom-centre
int RegionOf(float x0, float x1, float yc) {
    const float half = 1.0f - SideShift();
    const int side = (x0 < -half / 3.0f && x1 < half / 3.0f) ? 0 : (x1 > half / 3.0f && x0 > -half / 3.0f) ? 1 : 2;
    return side + (yc >= 0 ? 0 : 3);
}

float Scale() { return g_cfg.hudScale > 0.05f ? g_cfg.hudScale : 1.0f; }

Xf RegionXf(int r) {
    Xf x;
    if (r < 0 || r > 5) return x;
    const float s = SideShift(), half = 1.0f - s;
    const int side = r % 3;
    const float dx = side == 0 ? -s : side == 1 ? s : 0.0f;  // corners
    const float px = side == 0 ? -half : side == 1 ? half : 0.0f, py = r < 3 ? 1.0f : -1.0f;
    const float* u = g_cfg.hudRegion[r];  // size, x %, y % (down)
    x.s = Scale() * (u[0] > 0.05f ? u[0] : 1.0f);
    x.tx = (1 - x.s) * px + dx + u[1] / 50.0f;
    x.ty = (1 - x.s) * py - u[2] / 50.0f;
    return x;
}

bool Active() {  // anything to move or resize
    if (SideShift() > 0 || Scale() != 1.0f) return true;
    for (const auto& u : g_cfg.hudRegion)
        if ((u[0] > 0.05f && u[0] != 1.0f) || u[1] != 0 || u[2] != 0) return true;
    return false;
}

void BuildWidgets() {
    std::vector<Widget> out;
    const float half = 1.0f - SideShift();  // half width of the 4:3 area in NDC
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
            w.region = RegionOf(w.x0, w.x1, (w.y0 + w.y1) * 0.5f);
            out.push_back(w);
            k = m;
        }
        i = j;
    }
    g_widgets.swap(out);
}

// the region of the widget at (x, y) (NDC of the unmoved HUD), or -1
int WidgetRegion(float x, float y, float margin) {
    for (const Widget& w : g_widgets)
        if (x >= w.x0 - margin && x <= w.x1 + margin && y >= w.y0 - margin && y <= w.y1 + margin) return w.region;
    return -1;
}

using VSC_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, const float*, UINT);
VSC_t oVSC = nullptr;

float SideShift() {  // NDC distance from the 4:3 area's edge to the screen's
    const float D = ws::DisplayAspect();
    if (!g_cfg.hudCorners || !g_cfg.widescreen || !(D > 4.0f / 3.0f + 0.01f)) return 0.0f;
    return 1.0f - (4.0f / 3.0f) / D;
}

void Apply(float* m, const Xf& x) {
    for (int k = 0; k < 4; ++k) {
        m[k] = x.s * m[k] + x.tx * m[12 + k];
        m[4 + k] = x.s * m[4 + k] + x.ty * m[12 + k];
    }
}
void Upload(IDirect3DDevice9* d, const Xf& x) {
    float m[16];
    if (g_haveP) {
        std::memcpy(m, g_p, sizeof(m));
        Apply(m, x);
        oVSC(d, 24, m, 4);
    }
    if (g_haveVp) {
        std::memcpy(m, g_vp, sizeof(m));
        Apply(m, x);
        oVSC(d, 32, m, 4);
    }
    g_xfNow = x;
}

// skinned piece (a widget's bamboo rod): the region its root projects into (a rod's root is near its
// widget's icons: the hearts' bars left of the centre, the item cross far right)
float g_boneP[3] = {0, 0, 0};
Xf BoneXf() {
    if (!g_haveVp) return RegionXf(0);
    const float* v = g_vp;
    const float cx = v[0] * g_boneP[0] + v[1] * g_boneP[1] + v[2] * g_boneP[2] + v[3];
    const float cy = v[4] * g_boneP[0] + v[5] * g_boneP[1] + v[6] * g_boneP[2] + v[7];
    const float cw = v[12] * g_boneP[0] + v[13] * g_boneP[1] + v[14] * g_boneP[2] + v[15];
    if (!(cw > 1e-4f)) return RegionXf(0);
    const float x = cx / cw, y = cy / cw;
    int r = WidgetRegion(x, y, 0.12f);
    const int found = r;
    if (r < 0) {
        // A skinning matrix's translation is only near the model when its bind pose is at the
        // origin. The canteen meter's bar (and the hearts' second bones) carry offsets that project
        // to the middle of the screen (y -0.22 .. -0.28): taken at face value that is the bottom
        // half, and the canteen meter shrank towards the bottom-left corner, landing mid-left. A root
        // in the middle band, or in the centre third, says nothing: such a piece goes with the piece
        // drawn just before it (the canteen's water drops, the previous heart).
        const float half = 1.0f - SideShift();
        const bool vague = std::fabs(y) < 0.4f || std::fabs(x) < half / 3.0f;
        if (vague && g_lastRegion >= 0) {
            r = g_lastRegion;
        } else {  // off any widget: by its side (never the centre: the rods hang off a side widget)
            r = RegionOf(x, x, y);
            if (r % 3 == 2) r -= 2;
        }
    }
    g_lastRegion = r;
    if (g_logFrame) LOG("hud: bone root %.3f %.3f (%.1f %.1f %.1f) -> widget %d region %d", x, y, g_boneP[0], g_boneP[1], g_boneP[2], found, r);
    return RegionXf(r);
}

HRESULT STDMETHODCALLTYPE VSC_H(IDirect3DDevice9* d, UINT r, const float* f, UINT n) {
    if (!f) return oVSC(d, r, f, n);
    if (r == 24 && n >= 4) {
        g_inHud = Same(g_hudProj, f);
        if (!g_inHud)
            for (int i = 0; i < g_uiCount; ++i) g_bookThis |= Same(g_uiProj[i], f);
        g_haveVp = false;
        g_xfNow = Xf();
        if (g_inHud && !g_haveP) g_lastRegion = -1;  // a new HUD pass
        if (g_inHud) {
            g_hudSeenAt = GetTickCount();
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
        if (g_bones && Active()) Upload(d, BoneXf());
        else if (g_xfNow != Xf()) Upload(d, g_xfNow);
        return hr;
    }
    if (g_bones && g_haveVp && (r == 44 || r == 50)) {
        const HRESULT hr = oVSC(d, r, f, n);
        if (Active()) {
            const Xf x = BoneXf();
            if (g_xfNow != x) Upload(d, x);
        }
        return hr;
    }
    if (r == 44 && n >= 3 && g_haveVp) {
        Xf xf;
        if (Active()) {
            const float p[4] = {f[3], f[7], f[11], 1.0f};  // the piece's origin
            const float cx = g_vp[0] * p[0] + g_vp[1] * p[1] + g_vp[2] * p[2] + g_vp[3] * p[3];
            const float cy = g_vp[4] * p[0] + g_vp[5] * p[1] + g_vp[6] * p[2] + g_vp[7] * p[3];
            const float cw = g_vp[12] * p[0] + g_vp[13] * p[1] + g_vp[14] * p[2] + g_vp[15] * p[3];
            if (cw > 1e-4f) {
                const Piece pc = {cx / cw, cy / cw};
                if (g_pieces.size() < 512) g_pieces.push_back(pc);
                g_hudThis = true;
                const int rg = WidgetRegion(pc.x, pc.y, 0.01f);
                if (g_logFrame) LOG("hud: piece %.3f %.3f n=%u -> widget region %d", pc.x, pc.y, n, rg);
                g_lastRegion = rg >= 0 ? rg : RegionOf(pc.x, pc.x, pc.y);
                xf = RegionXf(g_lastRegion);
            }
        }
        if (xf != g_xfNow) Upload(d, xf);
    }
    return oVSC(d, r, f, n);
}

}  // namespace

// a projection upload (c24..c27) of the HUD's or a menu's 3D window, not the world view's
bool IsUiProjection(const float* c24) {
    if (Same(g_hudProj, c24)) return true;
    for (int i = 0; i < g_uiCount; ++i)
        if (Same(g_uiProj[i], c24)) return true;
    return false;
}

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

bool OurCode(uintptr_t ret) {
    static uintptr_t lo = 0, hi = 0;
    if (!lo) {
        HMODULE m = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(&OurCode), &m);
        lo = reinterpret_cast<uintptr_t>(m);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(m) + dos->e_lfanew);
        hi = lo + nt->OptionalHeader.SizeOfImage;
    }
    return ret >= lo && ret < hi;
}
bool From2DLayer(uintptr_t ret) {
    return (ret >= 0x69C2A0 && ret < 0x69C760) || (ret >= 0x69C760 && ret < 0x69CC60) || (ret >= 0x69E900 && ret < 0x69EE00);
}

// is the render target the screen (the back buffer, or a target of its size: the post effects' copy)?
bool OnScreen(IDirect3DDevice9* dev) {
    IDirect3DSurface9 *rt = nullptr, *bb = nullptr;
    bool on = true;
    if (SUCCEEDED(dev->GetRenderTarget(0, &rt)) && rt) {
        if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb && bb != rt) {
            D3DSURFACE_DESC a = {}, b = {};
            rt->GetDesc(&a);
            bb->GetDesc(&b);
            on = a.Width == b.Width && a.Height == b.Height;
        }
        if (bb) bb->Release();
        rt->Release();
    }
    return on;
}

HRESULT STDMETHODCALLTYPE DIPUP_Hook(IDirect3DDevice9* dev, D3DPRIMITIVETYPE type, UINT minIdx, UINT numVerts, UINT primCount,
                                     const void* idx, D3DFORMAT idxFmt, const void* verts, UINT stride) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    // The game's render surfaces are drawn by the same 2D code: the hi-res water's texture layer is
    // a grid of 256 x 256 tiles (its own textures, tiled), so a raised layer's first tile sat where the
    // hearts are and was moved and shrunk with them (the dark L on the water, repeating with the
    // texture, whenever the HUD was out), and hiding the HUD skipped the layer. Only draws onto the
    // screen are the HUD's.
    if (From2DLayer(ret) && !OnScreen(dev)) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    if (screenshot::Hidden() && !g_bookLast && From2DLayer(ret)) return D3D_OK;  // HUD hidden (menus still show)
    // the full-screen pictures (the title and book backgrounds, movies, loading screens) come through the
    // game's sprite drawing, outside its own code (the return address is in the D3DX / d3d9 module): only
    // those are reshaped (PictureShape), with the 2D layer's vertex format
    const bool picSite = g_cfg.pictureShape != 0 && stride == 28 && !(ret >= 0x400000 && ret < 0x95B000) && !OurCode(ret) && OnScreen(dev);
    if (!verts || stride < 16 || (!From2DLayer(ret) && !picSite)) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    D3DVIEWPORT9 vp;
    if (FAILED(dev->GetViewport(&vp)) || !vp.Height) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    const float W = static_cast<float>(vp.Width), H = static_cast<float>(vp.Height);
    const float w43 = H * 4.0f / 3.0f;
    const bool squeeze = g_cfg.hud43 && g_cfg.widescreen && w43 < W - 0.5f;
    const bool move = Active() && !g_bookLast && !g_widgets.empty();
    const bool pictures = g_cfg.pictureShape != 0 && w43 < W - 0.5f;
    if (!squeeze && !move && !pictures) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    const UINT n = minIdx + numVerts;
    const auto* src = static_cast<const uint8_t*>(verts);
    float lo = 1e9f, hi = -1e9f, ylo = 1e9f, yhi = -1e9f;
    for (UINT i = minIdx; i < n; ++i) {
        const float x = *reinterpret_cast<const float*>(src + i * stride), y = *reinterpret_cast<const float*>(src + i * stride + 4);
        if (x < lo) lo = x;
        if (x > hi) hi = x;
        if (y < ylo) ylo = y;
        if (y > yhi) yhi = y;
    }
    const float x0 = static_cast<float>(vp.X), y0 = static_cast<float>(vp.Y);
    if (lo <= x0 + 1.0f && hi >= x0 + W - 1.0f) {  // full-width background / fade / movie
        // 0.54 [Display] PictureShape: a full-screen picture (the title and book backgrounds, movies, the
        // loading screens: 4:3 images) keeps its shape instead of being stretched across a wide screen:
        // 1 fills the width (top and bottom cut off), 2 shows all of it with black bars at the sides.
        // Fades (no texture) still cover everything.
        IDirect3DBaseTexture9* t = nullptr;
        const bool textured = SUCCEEDED(dev->GetTexture(0, &t)) && t;
        if (t) t->Release();
        if (!pictures || !textured || ylo > y0 + 1.0f || yhi < y0 + H - 1.0f)
            return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
        const float cx = x0 + W * 0.5f, cy = y0 + H * 0.5f;
        if (g_cfg.pictureShape == 2) {
            const float half = w43 * 0.5f;
            const D3DRECT bars[2] = {{static_cast<LONG>(x0), static_cast<LONG>(y0), static_cast<LONG>(cx - half), static_cast<LONG>(y0 + H)},
                                     {static_cast<LONG>(cx + half), static_cast<LONG>(y0), static_cast<LONG>(x0 + W), static_cast<LONG>(y0 + H)}};
            dev->Clear(2, bars, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        }
        g_buf.assign(src, src + n * stride);
        for (UINT i = minIdx; i < n; ++i) {
            float& x = *reinterpret_cast<float*>(g_buf.data() + i * stride);
            float& y = *reinterpret_cast<float*>(g_buf.data() + i * stride + 4);
            if (g_cfg.pictureShape == 2) x = cx + (x - cx) * (w43 / W);
            else y = cy + (y - cy) * (W / w43);
        }
        return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, g_buf.data(), stride);
    }
    if (!From2DLayer(ret)) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    const float k = squeeze ? w43 / W : 1.0f;  // the 2D layer's width in the HUD window's NDC
    // 2D pieces drawn on a HUD widget (its counters) move and scale with it; everything else (hint
    // boxes, prompts, menus) stays centred
    int rg = -1;
    if (move) {
        const float u = ((lo + hi) * 0.5f - x0) / W * 2.0f - 1.0f;
        const float yN = 1.0f - ((ylo + yhi) * 0.5f - y0) / H * 2.0f;
        rg = WidgetRegion(u * k, yN, 0.06f);
    }
    if (!squeeze && rg < 0) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    if (!squeeze && !move) return g_orig(dev, type, minIdx, numVerts, primCount, idx, idxFmt, verts, stride);
    const Xf xf = rg >= 0 ? RegionXf(rg) : Xf();
    g_buf.assign(src, src + n * stride);
    for (UINT i = minIdx; i < n; ++i) {
        float& x = *reinterpret_cast<float*>(g_buf.data() + i * stride);
        float& y = *reinterpret_cast<float*>(g_buf.data() + i * stride + 4);
        const float xn = ((x - x0) / W * 2.0f - 1.0f) * k, yn = 1.0f - (y - y0) / H * 2.0f;
        x = x0 + (xf.s * xn + xf.tx + 1.0f) * 0.5f * W;
        y = y0 + (1.0f - (xf.s * yn + xf.ty)) * 0.5f * H;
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

// [HUD] AutoHide / HideDelay. The game's own option (pause book, "HUD"; byte 0x912B2C, 1 = auto)
// makes each HUD widget slide out with its own animation once it has been idle for 5 s
// (fcomp [0x86B71C] = 5.0 in every widget's update) and slide back when its value changes.
// AutoHide=1/2 sets the option; the five comparisons read HideDelay instead of the shared 5.0.
namespace {
float g_hideDelay = 5.0f;
float g_scoreDelay = 1.0e9f;  // 0.53: a mini-game's score (butterflies, the native games) never idles out
bool InCinematic() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    const bool st = h >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2) && *reinterpret_cast<const int16_t*>(h + 0x3DC) == 110;
    return st || ::cutscenes::Active();
}
void AutoHideTick() {
    static int patched = 0;  // 0 not yet, 1 done, -1 unexpected code
    static int saved = -1;   // the game's option before we first changed it
    if (patched == 0) {
        static const uintptr_t kSites[] = {0x49CBE8, 0x5C7416, 0x5C743B, 0x5CF414, 0x5D0DFE};
        bool ok = true;
        for (uintptr_t a : kSites) ok &= patch::MatchesHex(a, "D8 1D 1C B7 86 00");
        if (ok) {
            const uintptr_t v = reinterpret_cast<uintptr_t>(&g_hideDelay), sv = reinterpret_cast<uintptr_t>(&g_scoreDelay);
            for (uintptr_t a : kSites) patch::Write(a + 2, a == 0x49CBE8 ? &sv : &v, 4);  // 0x49CBE8: EGamesUI3dScore::Update
        }
        patched = ok ? 1 : -1;
        LOG("hud: idle delay %s", ok ? "patched" : "not as expected, left at 5 s");
    }
    const float d = g_cfg.hudHideDelay;
    g_hideDelay = d < 0.5f ? 0.5f : d > 120.0f ? 120.0f : d;
    volatile uint8_t& opt = *reinterpret_cast<volatile uint8_t*>(0x912B2C);
    // 0.53: in a cutscene the HUD is the game's business (forcing it out there made it fade in and out)
    if (InCinematic()) return;
    // Health going down (damage) or up (healing, the canteen, a heart): the whole HUD comes out and
    // stays the hide delay ([HUD] ShowOnHealth=1). The game only brought back the hearts, and not
    // when healing slowly; the auto-hide option is switched off for that time.
    static int lastHealth = -1;
    static DWORD showUntil = 0;
    {
        const uintptr_t pl = *reinterpret_cast<const volatile uintptr_t*>(0x9170A0);
        const int hp = pl >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(pl + 0x638), 4) ? *reinterpret_cast<const volatile int32_t*>(pl + 0x638) : -1;
        if (hp >= 0 && lastHealth >= 0 && hp != lastHealth && g_cfg.hudShowOnHealth) showUntil = GetTickCount() + static_cast<DWORD>(g_hideDelay * 1000.0f) + 500;
        lastHealth = hp;
    }
    bool healthShow = showUntil && GetTickCount() < showUntil;
    if (!healthShow) showUntil = 0;
    // 0.53: a boss fight keeps the HUD out (the intro jaguar's slid away with Harry's hearts and its own
    // meter): the boss meter shown (SetBossMeterVisibility, byte 0x912C94, read by the life meter
    // 0x5CED50, which draws the boss's row) or the boss camera on (CameraSetBossZoomOn, camera manager
    // [0x90F0AC] +0x632D)
    {
        bool boss = *reinterpret_cast<const volatile uint8_t*>(0x912C94) != 0;
        const uintptr_t cm = *reinterpret_cast<const volatile uintptr_t*>(0x90F0AC);
        if (cm >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(cm + 0x632D), 1) && *reinterpret_cast<const volatile uint8_t*>(cm + 0x632D)) boss = true;
        static bool was = false;
        if (boss != was) {
            was = boss;
            LOG("hud: boss fight %s: the HUD %s", boss ? "on" : "over", boss ? "stays out" : "follows its setting again");
        }
        if (boss) healthShow = true;
    }
    if (g_cfg.hudAutoHide == 1 || g_cfg.hudAutoHide == 2 || (healthShow && opt == 1)) {
        if (saved < 0) saved = opt;
        const uint8_t want = healthShow ? 0 : g_cfg.hudAutoHide == 1 ? 1 : g_cfg.hudAutoHide == 2 ? 0 : static_cast<uint8_t>(saved);
        if (opt != want) opt = want;
    } else if (saved >= 0) {
        opt = static_cast<uint8_t>(saved);
        saved = -1;
    }
}
}  // namespace

// once per frame (overlay Present): the menu-book flag of the frame just drawn
void EndFrame() {
    AutoHideTick();
    g_bookLast = g_bookThis;
    g_bookThis = false;
    // the HUD window is the last 3D pass of a frame: its state must not leak into the next frame's
    // first passes (water reflection, character shadows and soft-body draws upload c32 / c44 before
    // their own projection, and were being shifted like HUD pieces)
    g_inHud = false;
    g_haveVp = g_haveP = false;
    g_xfNow = Xf();
    if (g_hudThis) BuildWidgets();
    else g_widgets.clear();
    if (g_logFrame)
        for (const Widget& w : g_widgets) LOG("hud: widget x %.3f..%.3f y %.3f..%.3f region %d", w.x0, w.x1, w.y0, w.y1, w.region);
    static DWORD nextLog = 0;
    g_logFrame = false;
    if (GetTickCount() >= nextLog) {  // (the ini is read every 4 s, not every frame)
        nextLog = GetTickCount() + 4000;
        g_logFrame = GetPrivateProfileIntA("Debug", "HudLog", 0, ConfigPath()) != 0;
        if (g_logFrame) LOG("hud: ---- frame");
    }
    g_pieces.clear();
    g_hudThis = false;
}

// The speed / camera notes ([HUD] Notes) sit in the top-left region below the hearts, sized and
// moved with it. Returns false outside play (no HUD window in the last half second, or a menu book).
// the bottom-centre texts may show: no menu book (main menu, pause book) on screen, and in play (the HUD
// window drawn lately, or the main game in its play mode: cutscenes included)
bool BookShown() { return g_bookLast; }
bool TextsAllowed() {
    if (g_bookLast) return false;
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    const bool playing = game && !IsBadReadPtr(reinterpret_cast<void*>(game), 0x2C) && *reinterpret_cast<const uintptr_t*>(game) == 0x888E80 &&
                         *reinterpret_cast<const volatile int32_t*>(game + 0x28) == 0;
    return playing || GetTickCount() - g_hudSeenAt <= 500;
}
bool NoteAnchor(float w, float h, float& x, float& y, float& scale) {
    if (!g_cfg.hudNotes || g_bookLast) return false;
    // in play: the HUD window was drawn lately, or the main game is in its play mode (an idle HUD
    // slid away draws nothing)
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    const bool playing = game && !IsBadReadPtr(reinterpret_cast<void*>(game), 0x2C) && *reinterpret_cast<const uintptr_t*>(game) == 0x888E80 &&
                         *reinterpret_cast<const volatile int32_t*>(game + 0x28) == 0;
    if (!playing && GetTickCount() - g_hudSeenAt > 500) return false;
    const Xf xf = RegionXf(0);
    const float half = 1.0f - SideShift();
    const float nx = -half + 0.045f, ny = 0.74f;  // the hearts' row is at y 0.80 .. 0.86
    x = (xf.s * nx + xf.tx + 1.0f) * 0.5f * w;
    y = (1.0f - (xf.s * ny + xf.ty)) * 0.5f * h;
    scale = xf.s;
    return true;
}

// The mod's own HUD pieces (status panel, FPS counter, timer) follow [HUD] Scale and the size /
// offset of the region they sit in, like the game's widgets: returns the size factor, and the
// region's offset in pixels (x right, y down) for a w x h screen.
float OverlayXf(int r, float w, float h, float* ox, float* oy) {
    if (ox) *ox = 0;
    if (oy) *oy = 0;
    if (r < 0 || r > 5) return 1.0f;
    const float* u = g_cfg.hudRegion[r];
    if (ox) *ox = u[1] / 100.0f * w;
    if (oy) *oy = u[2] / 100.0f * h;
    return RegionXf(r).s;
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
