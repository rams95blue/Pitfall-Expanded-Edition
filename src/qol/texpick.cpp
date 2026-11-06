// Texture picker (0.63.1, F1 > Objects > Texture picker): click a spot of the game's picture and get the game's
// name for every texture drawn there, the one on top first.
//
// How: the frame after the click is a capture frame. Each of the game's draws onto the screen (callers in the
// game's code, so not ours nor the menu's) is made with a one-pixel scissor rectangle around the clicked spot and
// an occlusion query around it; the query counts the samples the draw left there after the depth and alpha tests.
// The draws that left any, in order, are what is at that spot: the last opaque one is what is seen, blended ones
// after it are on top of it. That frame is never shown (its Present is skipped: it only holds the one pixel), so
// the picture stays as it was.
//
// Names: the game's texture records carry their names; gametex::NameOf maps the content hash (textures.cpp, the
// same as the export's <CRC>_ prefix) back to them.
#include <d3d9.h>
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace textures { uint32_t HashOf(const void* tex); }
namespace gametex { const char* NameOf(uint32_t hash); }

namespace texpick {

struct Hit {
    int order = 0;           // draw number in the frame (game draws onto the screen)
    const char* call = "";   // DrawIndexedPrimitive / DrawPrimitive / DrawPrimitiveUP
    uintptr_t from = 0;      // the game's call site
    UINT prims = 0;
    DWORD samples = 0;
    uint32_t hash[2] = {};   // stages 0 and 1
    UINT w = 0, h = 0;
    D3DFORMAT fmt = D3DFMT_UNKNOWN;
    bool blend = false, zwrite = false, atest = false, shader = false;
    IDirect3DTexture9* tex = nullptr;  // stage 0, kept (AddRef) for the preview
};

namespace {
using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using DP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
using DPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
DIP_t oDIP = nullptr;
DP_t oDP = nullptr;
DPUP_t oDPUP = nullptr;

struct Pending {
    Hit hit;
    IDirect3DQuery9* q = nullptr;
};

// render thread only (the menu, the draws and Present all run there)
bool g_req = false, g_cap = false, g_in = false;
float g_reqX = 0, g_reqY = 0;   // menu coordinates
LONG g_px = 0, g_py = 0;        // back-buffer pixel
std::vector<Pending> g_pend;
int g_order = 0;
std::vector<Hit> g_hits;
bool g_have = false;
float g_shownX = 0, g_shownY = 0;
std::string g_msg;

bool InGame(uintptr_t ret) { return ret >= 0x401000 && ret < 0x860000; }

bool OnScreen(IDirect3DDevice9* d) {
    IDirect3DSurface9 *rt = nullptr, *bb = nullptr;
    bool on = false;
    if (SUCCEEDED(d->GetRenderTarget(0, &rt)) && rt && SUCCEEDED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) on = rt == bb;
    if (rt) rt->Release();
    if (bb) bb->Release();
    return on;
}

void ClearHits() {
    for (Hit& h : g_hits)
        if (h.tex) h.tex->Release();
    g_hits.clear();
}

template <class F>
HRESULT Wrap(IDirect3DDevice9* d, uintptr_t ret, const char* call, UINT prims, F draw) {
    if (!g_cap || g_in || !InGame(ret) || g_pend.size() >= 3000 || !OnScreen(d)) return draw();
    g_in = true;
    Pending p;
    Hit& h = p.hit;
    h.order = ++g_order;
    h.call = call;
    h.from = ret;
    h.prims = prims;
    for (DWORD s = 0; s < 2; ++s) {
        IDirect3DBaseTexture9* t = nullptr;
        if (FAILED(d->GetTexture(s, &t)) || !t) continue;
        h.hash[s] = textures::HashOf(t);
        if (s == 0 && t->GetType() == D3DRTYPE_TEXTURE) {
            h.tex = static_cast<IDirect3DTexture9*>(t);
            D3DSURFACE_DESC sd;
            if (SUCCEEDED(h.tex->GetLevelDesc(0, &sd))) h.w = sd.Width, h.h = sd.Height, h.fmt = sd.Format;
            continue;  // (the reference is kept)
        }
        t->Release();
    }
    DWORD v = 0;
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &v), h.blend = v != 0;
    d->GetRenderState(D3DRS_ZWRITEENABLE, &v), h.zwrite = v != 0;
    d->GetRenderState(D3DRS_ALPHATESTENABLE, &v), h.atest = v != 0;
    IDirect3DPixelShader9* ps = nullptr;
    d->GetPixelShader(&ps);
    h.shader = ps != nullptr;
    if (ps) ps->Release();
    DWORD sc = 0;
    RECT old = {};
    d->GetRenderState(D3DRS_SCISSORTESTENABLE, &sc);
    d->GetScissorRect(&old);
    const RECT one = {g_px, g_py, g_px + 1, g_py + 1};
    d->SetScissorRect(&one);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    if (FAILED(d->CreateQuery(D3DQUERYTYPE_OCCLUSION, &p.q))) p.q = nullptr;
    if (p.q) p.q->Issue(D3DISSUE_BEGIN);
    const HRESULT hr = draw();
    if (p.q) p.q->Issue(D3DISSUE_END);
    d->SetScissorRect(&old);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, sc);
    g_pend.push_back(p);
    g_in = false;
    return hr;
}

HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT base, UINT mn, UINT nv, UINT start, UINT cnt) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (!g_cap) return oDIP(d, t, base, mn, nv, start, cnt);
    return Wrap(d, ret, "DrawIndexedPrimitive", cnt, [&] { return oDIP(d, t, base, mn, nv, start, cnt); });
}
HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT start, UINT cnt) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (!g_cap) return oDP(d, t, start, cnt);
    return Wrap(d, ret, "DrawPrimitive", cnt, [&] { return oDP(d, t, start, cnt); });
}
HRESULT STDMETHODCALLTYPE DPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT cnt, const void* v, UINT stride) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (!g_cap) return oDPUP(d, t, cnt, v, stride);
    return Wrap(d, ret, "DrawPrimitiveUP", cnt, [&] { return oDPUP(d, t, cnt, v, stride); });
}

void Finish() {
    ClearHits();
    const DWORD t0 = GetTickCount();
    int unknown = 0;
    for (Pending& p : g_pend) {
        DWORD n = 0;
        bool got = false;
        if (p.q) {
            HRESULT r;
            while ((r = p.q->GetData(&n, sizeof(n), D3DGETDATA_FLUSH)) == S_FALSE && GetTickCount() - t0 < 1500) Sleep(0);
            got = r == S_OK;
            p.q->Release();
        }
        if (!got) ++unknown;
        if (got && n > 0) {
            p.hit.samples = n;
            g_hits.push_back(p.hit);
        } else if (p.hit.tex) {
            p.hit.tex->Release();
        }
    }
    LOG("texpick: (%ld, %ld): %d game draws on the screen, %d left samples there%s", g_px, g_py, static_cast<int>(g_pend.size()),
        static_cast<int>(g_hits.size()), unknown ? " (some queries gave no answer)" : "");
    for (const Hit& h : g_hits) {
        const char* n = gametex::NameOf(h.hash[0]);
        LOG("texpick:   #%d %08X %s  %ux%u  %s %u prims from %06X  %lu samples%s%s", h.order, static_cast<unsigned>(h.hash[0]),
            n ? (*n ? n : "(no name)") : "(names still being read)", h.w, h.h, h.call, h.prims, static_cast<unsigned>(h.from), h.samples,
            h.blend ? " blended" : "", h.zwrite ? "" : " no-depth-write");
    }
    g_pend.clear();
    g_have = true;
    g_msg = unknown ? "some draws gave no answer (the driver did not report them)" : "";
}

const char* FmtName(D3DFORMAT f) {
    switch (f) {
        case D3DFMT_DXT1: return "DXT1";
        case D3DFMT_DXT3: return "DXT3";
        case D3DFMT_DXT5: return "DXT5";
        case D3DFMT_A8R8G8B8: return "A8R8G8B8";
        case D3DFMT_X8R8G8B8: return "X8R8G8B8";
        case D3DFMT_A4R4G4B4: return "A4R4G4B4";
        case D3DFMT_A1R5G5B5: return "A1R5G5B5";
        case D3DFMT_R5G6B5: return "R5G6B5";
        case D3DFMT_P8: return "P8";
        case D3DFMT_L8: return "L8";
        case D3DFMT_A8: return "A8";
        default: return "?";
    }
}

std::string Line(const Hit& h, bool top) {
    char b[400];
    const char* n = gametex::NameOf(h.hash[0]);
    std::string name = !h.hash[0] ? (h.tex ? "(not a game texture: one made while playing)" : "(no texture)")
                       : !n       ? "(names still being read...)"
                       : *n       ? n
                                  : "(not in textures.arc)";
    std::snprintf(b, sizeof(b), "%s%s  [%08X]  %ux%u %s", top ? "> " : "  ", name.c_str(), static_cast<unsigned>(h.hash[0]), h.w, h.h, FmtName(h.fmt));
    std::string s = b;
    if (h.hash[1]) {
        const char* n1 = gametex::NameOf(h.hash[1]);
        std::snprintf(b, sizeof(b), "  + stage 1: %s [%08X]", !n1 ? "..." : *n1 ? n1 : "(not in textures.arc)", static_cast<unsigned>(h.hash[1]));
        s += b;
    }
    std::snprintf(b, sizeof(b), "\n      draw #%d %s, %u primitives, from %06X, %lu samples%s%s%s%s", h.order, h.call, h.prims, static_cast<unsigned>(h.from),
                  h.samples, h.blend ? ", blended" : ", opaque", h.zwrite ? "" : ", writes no depth", h.atest ? ", alpha test" : "",
                  h.shader ? ", shader" : ", fixed function");
    return s + b;
}

// which hit is seen: the last opaque one (the blended ones after it are drawn over it)
int TopOpaque() {
    for (int i = static_cast<int>(g_hits.size()) - 1; i >= 0; --i)
        if (!g_hits[i].blend) return i;
    return g_hits.empty() ? -1 : 0;
}

bool Start(IDirect3DDevice9* d, float x, float y) {
    IDirect3DSurface9* bb = nullptr;
    D3DSURFACE_DESC sd = {};
    if (SUCCEEDED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
        bb->GetDesc(&sd);
        bb->Release();
    }
    if (!sd.Width || x < 0 || y < 0 || x >= sd.Width || y >= sd.Height) return false;
    g_px = static_cast<LONG>(x), g_py = static_cast<LONG>(y);
    g_order = 0;
    g_cap = true;
    return true;
}

}  // namespace

// overlay.cpp, at the top of Present: false to present as usual, true to skip this frame (the capture frame)
bool OnPresent(IDirect3DDevice9* d) {
    if (g_cap) {
        g_cap = false;
        Finish();
        return true;
    }
    if (!oDIP) return false;
    if (g_req) {
        g_req = false;
        IDirect3DSurface9* bb = nullptr;
        D3DSURFACE_DESC sd = {};
        if (SUCCEEDED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            bb->GetDesc(&sd);
            bb->Release();
        }
        const ImVec2 ds = ImGui::GetCurrentContext() ? ImGui::GetIO().DisplaySize : ImVec2(0, 0);
        if (sd.Width && ds.x > 0 && ds.y > 0 && Start(d, g_reqX * sd.Width / ds.x, g_reqY * sd.Height / ds.y)) g_shownX = g_reqX, g_shownY = g_reqY;
    }
    return false;
}

void OnDevice(IDirect3DDevice9* dev) {
    if (!dev || oDIP) return;
    patch::DeviceHook(dev, 82, reinterpret_cast<void*>(&DIP_H), &oDIP);
    patch::DeviceHook(dev, 81, reinterpret_cast<void*>(&DP_H), &oDP);
    patch::DeviceHook(dev, 83, reinterpret_cast<void*>(&DPUP_H), &oDPUP);
    gametex::NameOf(0);  // start reading the names
}

void OnDeviceLost() {
    ClearHits();
    for (Pending& p : g_pend)
        if (p.q) p.q->Release();
    g_pend.clear();
    g_cap = false;
}

void Request(float x, float y) {
    g_req = true;
    g_reqX = x, g_reqY = y;
}
bool Busy() { return g_req || g_cap; }

// the result, for the menu (F1 > Objects > Texture picker)
void Panel(bool* armed) {
    ImGui::TextWrapped("Click \"Pick\", then click any spot of the game's picture (outside the menu). Ctrl + click picks at any time while "
                       "this tab is open. Lists every texture drawn at that spot, the one you see first; blended ones (glass, water, "
                       "effects) can be drawn over it.");
    if (ImGui::Button(*armed ? "Click the picture... (cancel)" : "Pick")) *armed = !*armed;
    if (g_have) {
        ImGui::SameLine();
        if (ImGui::Button("Copy")) {
            std::string s;
            char b[64];
            std::snprintf(b, sizeof(b), "; textures at (%ld, %ld), last drawn first\r\n", g_px, g_py);
            s = b;
            for (int i = static_cast<int>(g_hits.size()) - 1; i >= 0; --i) s += Line(g_hits[i], i == TopOpaque()) + "\r\n";
            ImGui::SetClipboardText(s.c_str());
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear")) ClearHits(), g_have = false;
    }
    if (!g_have) return;
    if (!g_msg.empty()) ImGui::TextDisabled("%s", g_msg.c_str());
    ImGui::Text("At pixel (%ld, %ld): %d draw(s)", g_px, g_py, static_cast<int>(g_hits.size()));
    if (g_hits.empty()) {
        ImGui::TextDisabled("Nothing of the game's was drawn there (sky clear colour, or the menu's own picture).");
        return;
    }
    const int top = TopOpaque();
    for (int i = static_cast<int>(g_hits.size()) - 1; i >= 0; --i) {
        const Hit& h = g_hits[i];
        ImGui::PushID(i);
        if (h.tex) {
            ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(h.tex)), ImVec2(48, 48));
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                const float sc = h.w && h.h ? 256.0f / static_cast<float>(h.w > h.h ? h.w : h.h) : 1.0f;
                ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(h.tex)), ImVec2(h.w * sc, h.h * sc));
                ImGui::EndTooltip();
            }
            ImGui::SameLine();
        }
        const std::string l = (i == top ? "SEEN  " : i > top ? "OVER IT  " : "HIDDEN  ") + Line(h, false);
        if (i >= top) ImGui::TextUnformatted(l.c_str());
        else ImGui::TextDisabled("%s", l.c_str());
        ImGui::PopID();
    }
    ImGui::TextDisabled("SEEN: the opaque draw you see there. OVER IT: blended on top of it (glass, water, effects).\n"
                        "HIDDEN: drawn earlier, then covered. Hover a picture to see the whole texture.");
}

// the clicked spot, marked on the picture while the tab is open
void DrawMarker() {
    if (!g_have && !Busy()) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 c(g_shownX, g_shownY);
    dl->AddCircle(c, 9, IM_COL32(255, 230, 60, 255), 20, 2);
    dl->AddLine(ImVec2(c.x - 14, c.y), ImVec2(c.x - 4, c.y), IM_COL32(255, 230, 60, 255), 2);
    dl->AddLine(ImVec2(c.x + 4, c.y), ImVec2(c.x + 14, c.y), IM_COL32(255, 230, 60, 255), 2);
    dl->AddLine(ImVec2(c.x, c.y - 14), ImVec2(c.x, c.y - 4), IM_COL32(255, 230, 60, 255), 2);
    dl->AddLine(ImVec2(c.x, c.y + 4), ImVec2(c.x, c.y + 14), IM_COL32(255, 230, 60, 255), 2);
    const int top = TopOpaque();
    if (top >= 0) {
        const char* n = gametex::NameOf(g_hits[top].hash[0]);
        char b[160];
        std::snprintf(b, sizeof(b), "%s", n && *n ? n : g_hits[top].hash[0] ? "?" : "(no game texture)");
        const ImVec2 ts = ImGui::CalcTextSize(b);
        const float W = ImGui::GetIO().DisplaySize.x;
        const float x = c.x + 18 + ts.x + 4 < W ? c.x + 14 : c.x - 18 - ts.x;  // (to the left near the right edge)
        const float y = c.y - ts.y - 14 > 0 ? c.y - ts.y - 14 : c.y + 14;
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + ts.x + 4, y + ts.y + 2), IM_COL32(0, 0, 0, 180), 3);
        dl->AddText(ImVec2(x + 2, y + 1), IM_COL32(255, 230, 60, 255), b);
    }
}

}  // namespace texpick
