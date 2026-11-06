// In-game configuration menu (Dear ImGui, widgets in menu.cpp) drawn on IDirect3DDevice9::Present.
//
// - F1 (configurable) opens/closes it; while open the game gets no keyboard/pad input
//   (input::SetBlocked) and a software cursor is drawn.
// - The game window is subclassed for ImGui input, raw mouse deltas (mouse camera),
//   Alt+F4 and WM_CLOSE.
// - Everything edits g_cfg / the bindings directly. Live settings apply immediately,
//   the rest is marked "restart" and takes effect on next launch. Save writes ptlefix.ini.
#include "overlay.h"

#include <d3d9.h>
#include <windows.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../third_party/imgui/backends/imgui_impl_dx9.h"
#include "../../third_party/imgui/backends/imgui_impl_win32.h"
#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "../qol/graphics.h"
#include "../game/types.h"
#include "../input/bindings.h"
#include "../input/input.h"

namespace dsmix { void Shutdown(); }
namespace objedit {
bool LabelsWanted();
void DrawClosedLabels();
}  // namespace objedit
#include "../input/keys.h"
#include "../qol/graphics.h"
#include "../qol/ssao.h"
#include "../game/widescreen_state.h"
#include "menu.h"
#include "icons.h"
#include "theme.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace chest { void OnPresent(); }
namespace plugins { void OnPresent(); }
namespace hud { void EndFrame(); }
namespace cinema { void OnFrame(); }
namespace dev { void FrameTick(); }
namespace camfov { void Tick(); }
namespace fullbright { void Suspend(bool s); }
namespace hud { bool TextsAllowed(); bool NoteAnchor(float w, float h, float& x, float& y, float& scale); float OverlayXf(int r, float w, float h, float* ox, float* oy); }
namespace mousecam { float PitchDeg(); float LookUpDeg(); }
namespace levels { bool InLevel(); std::string CurrentTitle(); std::string CurrentKind(int* kind); }
namespace modcheck { std::vector<std::pair<std::string, std::string>> Live(); }
namespace textures { void Counts(int& available, int& replaced); }
namespace dsmix { int HiResFound(); int HiResActive(); }
namespace screenshot { void OnPresent(IDirect3DDevice9* dev); }
namespace texpick { bool OnPresent(IDirect3DDevice9* dev); }
namespace bhop { int Chain(); }
namespace tuning { extern float g_camDistance; }
namespace overlay {
namespace {

using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
Present_t g_origPresent = nullptr;
volatile LONG g_presentCalls = 0;  // Present_Hook calls since the watchdog's last look

IDirect3DDevice9* g_dev = nullptr;
HWND g_hwnd = nullptr;
WNDPROC g_origWndProc = nullptr;
bool g_imguiReady = false;
bool g_open = false;
bool g_releaseWait = false;  // keep input blocked until keys/mouse are released after closing
bool g_menuKeyPrev = false;
float g_scale = 1.0f;

// WndProc runs on the game's main thread, Present on its render thread (e_thread.cpp), so
// ImGui's input queue is touched from two threads. One lock around both.
CRITICAL_SECTION g_lock;
struct Lock {
    Lock() { EnterCriticalSection(&g_lock); }
    ~Lock() { LeaveCriticalSection(&g_lock); }
};

void Quit();

// ---------------------------------------------------------------- debug
volatile LONG g_dbgMouseMoves = 0, g_dbgClicks = 0, g_dbgMsgs = 0;
DWORD g_dbgWndThread = 0;
int g_frame = 0, g_dumps = 0;

void WriteBmp(const char* path, const void* bits, int pitch, UINT w, UINT h) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = {};
    ih.biSize = sizeof(ih);
    ih.biWidth = static_cast<LONG>(w);
    ih.biHeight = -static_cast<LONG>(h);
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + w * h * 4;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    for (UINT y = 0; y < h; ++y) fwrite(static_cast<const char*>(bits) + y * pitch, 4, w, f);
    fclose(f);
}

// Resolve the (possibly multisampled) back buffer into system memory and save it.
void DumpFrame(IDirect3DDevice9* dev) {
    IDirect3DSurface9 *bb = nullptr, *rt = nullptr, *sys = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    if (SUCCEEDED(dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)) &&
        SUCCEEDED(dev->StretchRect(bb, nullptr, rt, nullptr, D3DTEXF_NONE)) &&
        SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
        SUCCEEDED(dev->GetRenderTargetData(rt, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            char path[MAX_PATH];
            snprintf(path, sizeof(path), "%sptlefix_frame_%05d.bmp", ConfigPath() , g_frame);
            // ConfigPath() is the ini path; put the dump next to it
            char* slash = strrchr(path, '\\');
            char name[64];
            snprintf(name, sizeof(name), "ptlefix_frame_%05d.bmp", g_frame);
            if (slash) strcpy(slash + 1, name);
            WriteBmp(path, lr.pBits, lr.Pitch, d.Width, d.Height);
            sys->UnlockRect();
            LOG("debug: dumped frame %d", g_frame);
        }
    }
    if (sys) sys->Release();
    if (rt) rt->Release();
    bb->Release();
    // the hi-res water patches' reflection targets (array 0x9233A8, texture at +0x104)
    for (int k = 0; k < 16; ++k) {
        const uintptr_t wp = reinterpret_cast<const volatile uintptr_t*>(0x9233A8)[k];
        if (wp < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(wp), 0x160)) continue;
        IDirect3DTexture9* t = *reinterpret_cast<IDirect3DTexture9* const*>(wp + 0x104);
        if (!t || IsBadReadPtr(t, 4)) continue;
        IDirect3DSurface9* ws = nullptr;
        if (FAILED(t->GetSurfaceLevel(0, &ws)) || !ws) continue;
        D3DSURFACE_DESC wd;
        ws->GetDesc(&wd);
        IDirect3DSurface9* w2 = nullptr;
        if (SUCCEEDED(dev->CreateOffscreenPlainSurface(wd.Width, wd.Height, wd.Format, D3DPOOL_SYSTEMMEM, &w2, nullptr)) && SUCCEEDED(dev->GetRenderTargetData(ws, w2))) {
            D3DLOCKED_RECT lr;
            if (SUCCEEDED(w2->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
                char path[MAX_PATH];
                lstrcpynA(path, ConfigPath(), MAX_PATH);
                char* slash = strrchr(path, '\\');
                if (slash) snprintf(slash + 1, MAX_PATH - (slash + 1 - path), "ptlefix_waterrefl%d_%05d.bmp", k, g_frame);
                WriteBmp(path, lr.pBits, lr.Pitch, wd.Width, wd.Height);
                w2->UnlockRect();
                LOG("debug: dumped water patch %d's reflection %ux%u", k, wd.Width, wd.Height);
            }
        }
        if (w2) w2->Release();
        ws->Release();
    }
    // and the hi-res water's texture layer (debug: at its real size)
    const uintptr_t rs = *reinterpret_cast<const volatile uintptr_t*>(0x923C28);
    if (rs < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(rs), 0x34)) return;
    IDirect3DResource9* res = *reinterpret_cast<IDirect3DResource9* const*>(rs + 0x2C);
    if (!res || IsBadReadPtr(res, 4)) return;
    IDirect3DSurface9* surf = nullptr;
    if (res->GetType() == D3DRTYPE_TEXTURE) static_cast<IDirect3DTexture9*>(static_cast<IDirect3DBaseTexture9*>(res))->GetSurfaceLevel(0, &surf);
    else if (res->GetType() == D3DRTYPE_SURFACE) surf = static_cast<IDirect3DSurface9*>(res), surf->AddRef();
    if (!surf) return;
    D3DSURFACE_DESC sd;
    surf->GetDesc(&sd);
    IDirect3DSurface9* s2 = nullptr;
    if (SUCCEEDED(dev->CreateOffscreenPlainSurface(sd.Width, sd.Height, sd.Format, D3DPOOL_SYSTEMMEM, &s2, nullptr)) && SUCCEEDED(dev->GetRenderTargetData(surf, s2))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(s2->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            char path[MAX_PATH];
            lstrcpynA(path, ConfigPath(), MAX_PATH);
            char* slash = strrchr(path, '\\');
            if (slash) snprintf(slash + 1, MAX_PATH - (slash + 1 - path), "ptlefix_reflection_%05d.bmp", g_frame);
            WriteBmp(path, lr.pBits, lr.Pitch, sd.Width, sd.Height);
            s2->UnlockRect();
            LOG("debug: dumped the water reflection %ux%u fmt %d levels %lu", sd.Width, sd.Height, static_cast<int>(sd.Format),
                res->GetType() == D3DRTYPE_TEXTURE ? static_cast<unsigned long>(static_cast<IDirect3DTexture9*>(static_cast<IDirect3DBaseTexture9*>(res))->GetLevelCount()) : 0ul);
        }
    }
    if (s2) s2->Release();
    surf->Release();
}

void DebugInputTick() {
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (now - last < 1000) return;
    last = now;
    const ImGuiIO& io = ImGui::GetIO();
    POINT cp;
    GetCursorPos(&cp);
    LOG("debug: wndproc msgs %ld moves %ld clicks %ld | io.MousePos %.0f,%.0f down %d wantMouse %d | cursor %ld,%ld | "
        "threads present %lu wndproc %lu | fg %p ours %p",
        InterlockedExchange(&g_dbgMsgs, 0), InterlockedExchange(&g_dbgMouseMoves, 0), InterlockedExchange(&g_dbgClicks, 0),
        io.MousePos.x, io.MousePos.y, io.MouseDown[0], io.WantCaptureMouse, cp.x, cp.y,
        static_cast<unsigned long>(GetCurrentThreadId()), static_cast<unsigned long>(g_dbgWndThread),
        static_cast<void*>(GetForegroundWindow()), static_cast<void*>(g_hwnd));
}

// The mod's HUD pieces follow [HUD] Scale and their region's size / offset (hud::OverlayXf), like
// the game's own widgets: the panel and Harry's lines bottom-left (region 3), the FPS counter
// top-left (0), the timer top-centre (2). Text never gets smaller than 9 px.
struct HudK {
    float k, ox, oy;
};
HudK HudFor(int region) {
    const ImVec2 d = ImGui::GetIO().DisplaySize;
    HudK h;
    h.k = ::hud::OverlayXf(region, d.x, d.y, &h.ox, &h.oy) * g_scale;
    return h;
}
float TextPx(float px) { return std::max(9.0f, px); }

// Bare white text in the bottom-left corner (1 px shadow so it stays readable on bright scenes).
void OverlayText(float y, const char* text) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = theme::Plain();
    const HudK hk = HudFor(3);
    const float size = TextPx(16.0f * hk.k);
    const ImVec2 p(8 * hk.k + hk.ox, y);
    dl->AddText(f, size, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 160), text);
    dl->AddText(f, size, p, IM_COL32(255, 255, 255, 255), text);
}

// [Display] ShowHarryInfo: Harry's live state in the bottom-left corner (same plain white text
// as the FPS counter; the top-left belongs to the health bar). EIHarry fields:
// docs/engine-notes.md; state names come from the game's own state table.
void DrawHarryInfo() {
    const char* h = *reinterpret_cast<const char* const volatile*>(addr::g_pHarry);
    const HudK hk = HudFor(3);
    const float line = std::max(11.0f, 18.0f * hk.k);
    const int lines = g_cfg.bhop ? 4 : 3;
    const float y = ImGui::GetIO().DisplaySize.y - lines * line - 8.0f * hk.k + hk.oy;
    if (!h) {
        OverlayText(y, "Harry: -");
        return;
    }
    auto F = [h](int o) { return *reinterpret_cast<const volatile float*>(h + o); };
    const int state = *reinterpret_cast<const volatile int16_t*>(h + 0x3DC);
    // While a level loads the object exists but is not set up yet (debug-heap fill 0xCDCD...)
    if (state < 0 || state >= 146) {
        OverlayText(y, "Harry: -");
        return;
    }
    const char* name = "?";  // state table 0x8EAB38, 0x30 per state, name pointer at +4
    const char* n = *reinterpret_cast<const char* const*>(0x8EAB38 + state * 0x30 + 4);
    if (n && reinterpret_cast<uintptr_t>(n) >= 0x400000 && reinterpret_cast<uintptr_t>(n) < 0x969000) name = n;
    const float vx = F(0x330), vy = F(0x334);
    const float speed = std::sqrt(vx * vx + vy * vy);
    const float run = *reinterpret_cast<const volatile float*>(0x8EDF9C);  // _maxGroundSpeed
    static float peak = 0;
    static double peakAt = 0;
    const double now = ImGui::GetTime();
    if (speed >= peak || now - peakAt > 2.0) {
        peak = speed;
        peakAt = now;
    }
    char buf[160];
    snprintf(buf, sizeof(buf), "%s (%d)  %.2f s", name, state, F(0x3D0));
    OverlayText(y, buf);
    snprintf(buf, sizeof(buf), "speed %.1f  (%.0f%% run)  peak %.1f", speed, run > 0 ? 100.0f * speed / run : 0.0f, peak);
    OverlayText(y + line, buf);
    snprintf(buf, sizeof(buf), "pos %.1f  %.1f  %.1f", F(0x870), F(0x874), F(0x878));
    OverlayText(y + 2 * line, buf);
    if (g_cfg.bhop) {
        snprintf(buf, sizeof(buf), "hops %d", ::bhop::Chain());
        OverlayText(y + 3 * line, buf);
    }
}

// [Display] ShowStatus: one panel in the bottom-left corner with the level, Harry, the mods in use
// and the frame rate, in labelled rows (replaces the plain Harry lines while on).
void DrawStatus() {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = theme::Plain();
    const HudK hk = HudFor(3);
    const float u = TextPx(15.0f * hk.k) / 15.0f;  // the panel's unit (pixels per design pixel)
    const float sz = 15.0f * u, line = 19.0f * u, pad = 9.0f * u, labelW = 64.0f * u;
    const ImU32 cLabel = IM_COL32(242, 196, 92, 255), cText = IM_COL32(240, 240, 240, 255), cDim = IM_COL32(170, 170, 170, 255);
    struct Row {
        std::string label, text;
        float bar;  // < 0: none, else 0..1+ (speed)
        ImU32 color;
    };
    std::vector<Row> rows;
    const std::string title = ::levels::CurrentTitle();
    rows.push_back({"MAP", title.empty() ? "menu / loading" : title, -1, title.empty() ? cDim : cText});
    if (!title.empty()) {
        // where the level comes from: retail, unused, the Xbox prototype's, a new map; a modded copy
        int kind = 4;
        const std::string what = ::levels::CurrentKind(&kind);
        static const ImU32 kc[] = {IM_COL32(150, 215, 140, 255), IM_COL32(255, 190, 90, 255), IM_COL32(110, 200, 255, 255),
                                   IM_COL32(210, 150, 255, 255), IM_COL32(170, 170, 170, 255)};
        if (!what.empty()) rows.push_back({"", what, -1, kc[kind >= 0 && kind <= 4 ? kind : 4]});
    }
    char buf[200];
    const char* h = *reinterpret_cast<const char* const volatile*>(addr::g_pHarry);
    const int state = h ? *reinterpret_cast<const volatile int16_t*>(h + 0x3DC) : -1;
    if (h && state >= 0 && state < 146 && g_cfg.showHarry) {
        auto F = [h](int o) { return *reinterpret_cast<const volatile float*>(h + o); };
        const char* name = "?";
        const char* n = *reinterpret_cast<const char* const*>(0x8EAB38 + state * 0x30 + 4);
        if (n && reinterpret_cast<uintptr_t>(n) >= 0x400000 && reinterpret_cast<uintptr_t>(n) < 0x969000) name = n;
        snprintf(buf, sizeof(buf), "%s  (state %d, %.1f s)", name, state, F(0x3D0));
        rows.push_back({"HARRY", buf, -1, cText});
        const float vx = F(0x330), vy = F(0x334), speed = std::sqrt(vx * vx + vy * vy);
        const float run = *reinterpret_cast<const volatile float*>(0x8EDF9C);
        static float peak = 0;
        static double peakAt = 0;
        if (speed >= peak || ImGui::GetTime() - peakAt > 2.0) peak = speed, peakAt = ImGui::GetTime();
        if (g_cfg.bhop) snprintf(buf, sizeof(buf), "%.1f  %.0f%% run   peak %.1f   hops %d", speed, run > 0 ? 100 * speed / run : 0.0f, peak, ::bhop::Chain());
        else snprintf(buf, sizeof(buf), "%.1f  %.0f%% run   peak %.1f", speed, run > 0 ? 100 * speed / run : 0.0f, peak);
        rows.push_back({"SPEED", buf, run > 0 ? speed / run : 0.0f, cText});
        snprintf(buf, sizeof(buf), "%.1f   %.1f   %.1f", F(0x870), F(0x874), F(0x878));
        rows.push_back({"POS", buf, -1, cDim});
    }
    // mods in use this session
    {
        int avail = 0, drawn = 0;
        ::textures::Counts(avail, drawn);
        std::string m;
        if (avail) m += "textures " + std::to_string(drawn) + " / " + std::to_string(avail) + " drawn";
        const int hf = ::dsmix::HiResFound();
        if (hf) m += std::string(m.empty() ? "" : "   ") + "hi-res sounds " + std::to_string(::dsmix::HiResActive()) + " playing (" + std::to_string(hf) + ")";
        rows.push_back({"MODS", m.empty() ? "none in use" : m, -1, m.empty() ? cDim : cText});
        for (const auto& kv : ::modcheck::Live()) {
            if (kv.first == "Sounds (hi-res)" || kv.first == "Textures") continue;  // counted above
            rows.push_back({"", kv.first + ": " + kv.second, -1, cDim});
        }
    }
    {
        const float pd = ::mousecam::PitchDeg();
        const float lu = ::mousecam::LookUpDeg();
        if (pd > -900 && lu > 0.5f) snprintf(buf, sizeof(buf), "pitch %.0f deg   looking up %.0f deg   FOV +%.1f", pd, lu, ::ws::FovExtra());
        else if (pd > -900) snprintf(buf, sizeof(buf), "pitch %.0f deg   FOV +%.1f", pd, ::ws::FovExtra());
        else snprintf(buf, sizeof(buf), "fixed / scripted   FOV +%.1f", ::ws::FovExtra());
        rows.push_back({"CAMERA", buf, -1, cDim});
    }
    const float fps = ImGui::GetIO().Framerate;
    snprintf(buf, sizeof(buf), "%.0f fps   %.1f ms", fps, fps > 0 ? 1000.0f / fps : 0.0f);
    rows.push_back({"FRAME", buf, -1, fps >= 55 ? IM_COL32(150, 230, 150, 255) : fps >= 30 ? IM_COL32(240, 220, 120, 255) : IM_COL32(240, 120, 110, 255)});
    rows.push_back({"BUILD", "Expanded Edition " PTLEFIX_VERSION, -1, cDim});  // (which version a screenshot or report is from)
    // size
    float w = 0;
    for (const Row& r : rows) {
        const ImVec2 t = f->CalcTextSizeA(sz, FLT_MAX, 0, r.text.c_str());
        w = std::max(w, t.x + (r.bar >= 0 ? 90 * u : 0));
    }
    w += labelW + 2 * pad;
    w = std::min(w, ImGui::GetIO().DisplaySize.x * 0.6f);
    const float hgt = rows.size() * line + 2 * pad - 4 * u;
    const ImVec2 p0(8 * hk.k + hk.ox, ImGui::GetIO().DisplaySize.y - hgt - 8 * hk.k + hk.oy);
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + hgt), IM_COL32(12, 14, 18, 175), 7 * u);
    dl->AddRect(p0, ImVec2(p0.x + w, p0.y + hgt), IM_COL32(242, 196, 92, 70), 7 * u);
    float y = p0.y + pad;
    for (const Row& r : rows) {
        if (!r.label.empty()) dl->AddText(f, sz * 0.82f, ImVec2(p0.x + pad, y + sz * 0.1f), cLabel, r.label.c_str());
        float x = p0.x + pad + labelW;
        if (r.bar >= 0) {
            const float bw = 80 * u, bh = 7 * u, by = y + (sz - bh) * 0.5f + 1;
            dl->AddRectFilled(ImVec2(x, by), ImVec2(x + bw, by + bh), IM_COL32(255, 255, 255, 40), 3);
            const float k = std::min(r.bar, 2.0f) / 2.0f;  // the bar's full width = twice run speed
            const ImU32 c = r.bar <= 1.0f ? IM_COL32(120, 200, 255, 230) : IM_COL32(255, 170, 70, 240);
            dl->AddRectFilled(ImVec2(x, by), ImVec2(x + bw * k, by + bh), c, 3);
            dl->AddLine(ImVec2(x + bw * 0.5f, by - 2), ImVec2(x + bw * 0.5f, by + bh + 2), IM_COL32(255, 255, 255, 120));  // run speed
            x += bw + 10 * u;
        }
        dl->PushClipRect(ImVec2(p0.x, p0.y), ImVec2(p0.x + w - pad * 0.5f, p0.y + hgt), true);
        dl->AddText(f, sz, ImVec2(x + 1, y + 1), IM_COL32(0, 0, 0, 150), r.text.c_str());
        dl->AddText(f, sz, ImVec2(x, y), r.color, r.text.c_str());
        dl->PopClipRect();
        y += line;
    }
}

// Notes in the HUD. Two channels:
// - quick notes: the speed (mouse wheel / speed keys) and camera-zoom notes and short messages
//   (screenshot saved), one line, the latest wins; [HUD] SpeedNoteSeconds / CameraNoteSeconds
// - tips (0.48): the Expanded Edition's tips and, with [HUD] TipsInHud, the game's own hint boxes,
//   and a map's notes; a few lines under the quick note, one after the other from a queue, each for
//   its own time ([HUD] TipSeconds, GameTipSeconds, MapNoteSeconds)
// [HUD] Notes: part of the HUD, below the hearts, in the journal hand, sliding in from the left edge
// like the game's HUD widgets and out again; off, in the bottom centre.
char g_noteText[256] = "";
volatile double g_noteAt = -10;
volatile double g_noteDur = 2.0;  // seconds shown
struct TipNote {
    std::string text;
    double seconds;
    std::string icon;  // the game's icon texture shown beside it (0.52), or empty
};
CRITICAL_SECTION g_tipLock;
bool g_tipLockInit = false;
std::vector<TipNote> g_tipQueue;
TipNote g_tip;
double g_tipAt = -100;
// a level's or area's name as you enter it (the game's "name <level>" hint): bottom centre, its own
// colour and time
std::string g_zone;
double g_zoneAt = -100, g_zoneDur = 4;
// "To <level>" by an exit (the game's "enter <level>" hint): under the area name's line, smaller
std::string g_exit;
double g_exitAt = -100, g_exitDur = 4;
// cinematic text (0.52: "24 hours earlier...", "To be continued...", any hint queued in a cutscene):
// the lowest of the bottom-centre texts, its own colour
std::string g_caption;
double g_captionAt = -100, g_captionDur = 4;
// tips shown lately, by text: the same one again within 30 s is dropped (a hint the game queues over and
// over while you stand in its zone stayed on the screen for good)
std::vector<std::pair<std::string, double>> g_tipRecent;
void TipLock() {
    if (!g_tipLockInit) InitializeCriticalSection(&g_tipLock), g_tipLockInit = true;
    EnterCriticalSection(&g_tipLock);
}
void TipUnlock() { LeaveCriticalSection(&g_tipLock); }
double SpeedDur() { return g_cfg.speedNoteSeconds > 0.3 ? g_cfg.speedNoteSeconds : 0.3; }
double ZoomDur() { return g_cfg.cameraNoteSeconds > 0.3 ? g_cfg.cameraNoteSeconds : 0.3; }
// the tip showing now (the next from the queue when one is over); false if none
bool CurrentTip(std::string& text, double& start, double& dur, std::string* icon = nullptr) {
    const double now = input::Now();
    bool any = false;
    TipLock();
    if (now - g_tipAt >= g_tip.seconds && !g_tipQueue.empty()) {
        g_tip = g_tipQueue.front();
        g_tipQueue.erase(g_tipQueue.begin());
        g_tipAt = now;
    }
    if (now - g_tipAt < g_tip.seconds) {
        text = g_tip.text, start = g_tipAt, dur = g_tip.seconds, any = true;
        if (icon) *icon = g_tip.icon;
    }
    TipUnlock();
    return any;
}
bool NoteActive() {
    const double now = input::Now();
    if (now - input::SpeedChangedAt() < SpeedDur() || now - input::ZoomChangedAt() < ZoomDur() || now - g_noteAt < g_noteDur) return true;
    if (now - g_zoneAt < g_zoneDur || now - g_exitAt < g_exitDur || now - g_captionAt < g_captionDur) return true;
    TipLock();
    const bool tip = now - g_tipAt < g_tip.seconds || !g_tipQueue.empty();
    TipUnlock();
    return tip;
}

ImU32 Rgb(uint32_t c, float a) {
    return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, static_cast<int>(255 * (a < 0 ? 0 : a > 1 ? 1 : a)));
}
// one note: `text` (lines split by \n) at p, sliding in from the left (HUD) or fading (plain)
void NoteText(ImDrawList* dl, ImFont* f, float size, ImVec2 p, const char* text, float alpha, float wrap, uint32_t fillRgb = 0xFFECBE,
              uint32_t inkRgb = 0x281608, float edgeK = 1.0f) {
    const ImU32 ink = Rgb(inkRgb, 0.9f * alpha), fill = Rgb(fillRgb, alpha);
    const float o = std::max(1.0f, size / 14.0f) * edgeK;
    if (edgeK > 0.01f)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (dx || dy) dl->AddText(f, size, ImVec2(p.x + dx * o, p.y + dy * o), ink, text, nullptr, wrap);
    dl->AddText(f, size, p, fill, text, nullptr, wrap);
}
// how far a note has slid in (0 hidden .. 1 in place) for its age and length
float Slide(double age, double dur) {
    if (age < 0 || age >= dur) return 0.0f;
    const float in = std::min(1.0f, static_cast<float>(age) / 0.18f);
    const float ease = 1.0f - (1.0f - in) * (1.0f - in) * (1.0f - in);
    const float outT = static_cast<float>(age - (dur - 0.3));
    const float out = outT > 0 ? outT / 0.3f : 0.0f;
    return std::max(0.0f, ease - out * out);
}

// ---- the bottom-centre texts (0.52): from the bottom up the cinematic text, "To <level>", the area's
// name and (TipPlace 1) the tips, stacked so they never overlap, each easing to its place as the others
// come and go; each with its own size, ink, edge and time ([HUD] Caption*, Exit*, Zone*, TipCenter*),
// the stack's place, gap, width, font, edge and backdrop shared ([HUD] BottomText*)
std::vector<std::string> WrapLines(ImFont* f, float size, const std::string& text, float width) {
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= text.size()) {
        const size_t nl = text.find('\n', at);
        const std::string para = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        const char* s = para.c_str();
        const char* e = s + para.size();
        // (an empty line: the game's <br> around an icon it drew there; left out)
        while (s < e) {
            const char* w = f->CalcWordWrapPosition(size, s, e, width);
            if (w <= s) w = s + 1;
            std::string line(s, w);
            while (!line.empty() && line.back() == ' ') line.pop_back();
            out.push_back(line);
            s = w;
            while (s < e && *s == ' ') ++s;
        }
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    return out;
}
struct BottomItem {
    std::string text, icon;
    float size = 0, alpha = 0;
    uint32_t ink = 0, edge = 0;
};
float g_bottomY[4] = {-1, -1, -1, -1};
double g_bottomT = -1;
void DrawBottom(ImDrawList* dl, ImVec2 disp, BottomItem (&it)[4]) {
    const double now = input::Now();
    const float dt = g_bottomT < 0 ? 1.0f : static_cast<float>(std::min(0.25, now - g_bottomT));
    g_bottomT = now;
    ImFont* f = g_cfg.bottomFont == 1 ? theme::Plain() : theme::Heading();
    const float wrap = disp.x * std::max(0.2f, std::min(0.98f, g_cfg.bottomWidth));
    float bottom = disp.y * std::max(0.5f, std::min(0.98f, g_cfg.bottomMargin));
    for (int k = 0; k < 4; ++k) {
        BottomItem& b = it[k];
        if (b.alpha <= 0.0f || b.text.empty()) {
            g_bottomY[k] = -1;  // comes in at its place next time
            continue;
        }
        const std::vector<std::string> lines = WrapLines(f, b.size, b.text, wrap);
        const float lineH = b.size * 0.95f;
        float blockW = 0;
        for (const std::string& l : lines) blockW = std::max(blockW, f->CalcTextSizeA(b.size, FLT_MAX, 0, l.c_str()).x);
        const float blockH = lineH * static_cast<float>(lines.size());
        float aspect = 1.0f;
        void* tex = g_cfg.tipIcons && !b.icon.empty() ? icons::Get(g_dev, b.icon.c_str(), &aspect) : nullptr;
        const float iconH = tex ? b.size * 1.3f * g_cfg.iconScale : 0.0f;
        const float iconW = iconH * aspect, pad = tex ? b.size * 0.3f : 0.0f;
        const float h = std::max(blockH, iconH);
        const float target = bottom - h;
        float& y = g_bottomY[k];
        y = y < 0 ? target : y + (target - y) * std::min(1.0f, dt * 10.0f);
        const float total = iconW + pad + blockW, x0 = (disp.x - total) * 0.5f;
        if (g_cfg.bottomBackdrop > 0.001f) {
            const float m = b.size * 0.35f;
            dl->AddRectFilled(ImVec2(x0 - m * 1.5f, y - m), ImVec2(x0 + total + m * 1.5f, y + h + m), Rgb(0x000000, b.alpha * std::min(1.0f, g_cfg.bottomBackdrop)), m);
        }
        if (tex) {  // centred on the text's ink (the journal hand sits low in its line)
            const float iy = y + (h - iconH) * 0.5f + b.size * 0.08f;
            dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(tex)), ImVec2(x0, iy), ImVec2(x0 + iconW, iy + iconH), ImVec2(0, 0), ImVec2(1, 1),
                         IM_COL32(255, 255, 255, static_cast<int>(255 * b.alpha)));
        }
        const float tx = x0 + iconW + pad;
        float ly = y + (h - blockH) * 0.5f;
        for (const std::string& l : lines) {
            const float lw = f->CalcTextSizeA(b.size, FLT_MAX, 0, l.c_str()).x;
            NoteText(dl, f, b.size, ImVec2(tx + (blockW - lw) * 0.5f, ly), l.c_str(), b.alpha, 0, b.ink, b.edge, g_cfg.bottomEdge);
            ly += lineH;
        }
        bottom = y - b.size * std::max(0.0f, g_cfg.bottomGap);
    }
}
float FadeAlpha(double now, double at, double dur) {
    const float age = static_cast<float>(now - at), left = static_cast<float>(dur) - age;
    if (age < 0 || left <= 0) return 0.0f;
    return std::min(1.0f, std::min(age / 0.3f, left / 0.6f));
}

void DrawNote() {
    const double now = input::Now();
    const double ts = input::SpeedChangedAt(), tz = input::ZoomChangedAt();
    char buf[48];
    double start = -100, dur = 1;
    char nb[256];
    const char* text = nullptr;
    if (g_noteAt >= ts && g_noteAt >= tz && now - g_noteAt < g_noteDur) {  // a message (screenshot saved...)
        lstrcpynA(nb, g_noteText, sizeof(nb));
        text = nb, start = g_noteAt, dur = g_noteDur;
    } else if (ts >= tz && now - ts < SpeedDur()) {
        snprintf(buf, sizeof(buf), "Speed %.0f%%", input::SpeedLevel() * 100.0f);
        text = buf, start = ts, dur = SpeedDur();
    } else if (tz > ts && now - tz < ZoomDur()) {
        snprintf(buf, sizeof(buf), "Camera %.2fx", ::tuning::g_camDistance);
        text = buf, start = tz, dur = ZoomDur();
    }
    std::string tip, tipIcon;
    double tipStart = 0, tipDur = 1;
    const bool hasTip = CurrentTip(tip, tipStart, tipDur, &tipIcon);
    // under ImGui's windows (0.53: the F1 menu was drawn over by them)
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    float hx, hy, hs;
    const bool anchored = ::hud::NoteAnchor(disp.x, disp.y, hx, hy, hs);
    const bool tipCentre = g_cfg.tipPlace == 1;
    // the bottom-centre texts: not with a menu book (main menu, pause book) on screen (0.53: they showed
    // over it with the HUD notes off)
    if (::hud::TextsAllowed()) {
        BottomItem it[4];
        const float base = disp.y * 0.06f;
        TipLock();
        it[0].text = g_caption, it[0].alpha = FadeAlpha(now, g_captionAt, g_captionDur);
        it[1].text = g_exit, it[1].alpha = FadeAlpha(now, g_exitAt, g_exitDur);
        it[2].text = g_zone, it[2].alpha = FadeAlpha(now, g_zoneAt, g_zoneDur);
        TipUnlock();
        it[0].size = std::max(12.0f, base * g_cfg.captionScale), it[0].ink = g_cfg.captionColor, it[0].edge = g_cfg.captionEdge;
        it[1].size = std::max(12.0f, base * g_cfg.exitScale), it[1].ink = g_cfg.exitColor, it[1].edge = g_cfg.exitEdge;
        it[2].size = std::max(14.0f, base * g_cfg.zoneScale), it[2].ink = g_cfg.zoneColor, it[2].edge = g_cfg.zoneEdge;
        if (hasTip && tipCentre) {
            it[3].text = tip, it[3].icon = tipIcon, it[3].alpha = FadeAlpha(now, tipStart, tipDur);
            it[3].size = std::max(12.0f, base * g_cfg.tipCenterScale), it[3].ink = g_cfg.tipCenterColor, it[3].edge = g_cfg.tipCenterEdge;
        }
        DrawBottom(dl, disp, it);
    }
    // a menu or the book open (the HUD's place gone): nothing, rather than the plain white copy (it showed
    // over the pause book as a second, white text)
    if (!anchored && g_cfg.hudNotes) return;
    if (anchored) {
        ImFont* hf = theme::Heading();
        const float size = std::max(13.0f, disp.y * 0.075f * hs);
        float y = hy + disp.y * 0.037f;  // 0.53: 40 px lower at 1080p (it met the canteen's gauge under the hearts)
        if (text) {
            const float k = Slide(now - start, dur);
            const ImVec2 tsz = hf->CalcTextSizeA(size, FLT_MAX, 0, text);
            if (k > 0) NoteText(dl, hf, size, ImVec2(hx - (tsz.x + hx + 8.0f) * (1.0f - k), y), text, 1.0f, 0);
            y += size * 1.05f;
        }
        if (hasTip && !tipCentre) {
            const float ts2 = std::max(12.0f, disp.y * 0.058f * hs * g_cfg.tipScale);
            const float wrap = disp.x * 0.5f;
            const float k = Slide(now - tipStart, tipDur);
            float aspect = 1.0f;
            void* tex = g_cfg.tipIcons && !tipIcon.empty() ? icons::Get(g_dev, tipIcon.c_str(), &aspect) : nullptr;
            const float iconH = tex ? ts2 * 1.2f * g_cfg.iconScale : 0.0f, iconW = iconH * aspect, pad = tex ? ts2 * 0.25f : 0.0f;
            const ImVec2 tsz = hf->CalcTextSizeA(ts2, FLT_MAX, wrap, tip.c_str());
            const float x = hx - (tsz.x + iconW + pad + hx + 8.0f) * (1.0f - k);
            const float iy = y + (ts2 - iconH) * 0.5f + ts2 * 0.08f;  // centred on the first line
            if (k > 0 && tex)
                dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(tex)), ImVec2(x, iy), ImVec2(x + iconW, iy + iconH));
            if (k > 0) NoteText(dl, hf, ts2, ImVec2(x + iconW + pad, y), tip.c_str(), 1.0f, wrap, g_cfg.tipColor, g_cfg.tipOutline);
        }
        return;
    }
    ImFont* f = theme::Plain();
    auto plain = [&](const char* t, double st, double du, float size, float yAt, float wrap) {
        const float age = static_cast<float>(now - st), left = static_cast<float>(du) - age;
        if (age < 0 || left <= 0) return;
        const int a = left > 0.4f ? 255 : static_cast<int>(255 * left / 0.4f);
        const ImVec2 sz = f->CalcTextSizeA(size, FLT_MAX, wrap, t);
        const ImVec2 p((disp.x - sz.x) * 0.5f, yAt);
        dl->AddText(f, size, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, a * 2 / 3), t, nullptr, wrap);
        dl->AddText(f, size, p, IM_COL32(255, 255, 255, a), t, nullptr, wrap);
    };
    if (text) plain(text, start, dur, 20.0f * g_scale, disp.y * 0.82f, 0);
    if (hasTip && !tipCentre) plain(tip.c_str(), tipStart, tipDur, 19.0f * g_scale, disp.y * 0.66f, disp.x * 0.6f);
}

void DrawFps() {
    const float fps = ImGui::GetIO().Framerate;
    char buf[48];
    snprintf(buf, sizeof(buf), "%.0f fps  %.1f ms", fps, fps > 0 ? 1000.0f / fps : 0.0f);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = theme::Plain();
    const HudK hk = HudFor(0);
    const float size = TextPx(16.0f * hk.k);
    const ImVec2 p(8 * hk.k + hk.ox, 6 * hk.k + hk.oy);
    dl->AddText(f, size, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 160), buf);
    dl->AddText(f, size, p, IM_COL32(255, 255, 255, 255), buf);
}

// [Display] ShowTimer: a speedrun-style timer at the top centre. The total leaves out loading screens
// (the game's isLoading byte 0x923735, the one the LiveSplit autosplitter uses); the second line is
// the time in the current area (zone hash 0x917088). Reset from F1 > Display.
double g_timerTotal = 0, g_timerZone = 0, g_timerLast = -1;
uint32_t g_timerZoneHash = 0;
void TimerTick() {
    const double now = input::Now();
    const bool loading = *reinterpret_cast<const volatile uint8_t*>(0x923735) != 0;
    const uint32_t zone = *reinterpret_cast<const volatile uint32_t*>(0x917088);
    if (zone != g_timerZoneHash) g_timerZoneHash = zone, g_timerZone = 0;
    if (g_timerLast >= 0 && !loading && ::levels::InLevel()) {
        double dt = now - g_timerLast;
        if (dt > 0.5) dt = 0;  // a stall (breakpoint, window dragged): not counted
        g_timerTotal += dt;
        g_timerZone += dt;
    }
    g_timerLast = now;
}
void FormatTime(char* out, size_t n, double t) {
    const int ms = static_cast<int>(t * 100) % 100, sec = static_cast<int>(t) % 60, min = static_cast<int>(t / 60) % 60, h = static_cast<int>(t / 3600);
    if (h) snprintf(out, n, "%d:%02d:%02d.%02d", h, min, sec, ms);
    else snprintf(out, n, "%d:%02d.%02d", min, sec, ms);
}
void DrawTimer() {
    char a[32], b[32], line[80];
    FormatTime(a, sizeof(a), g_timerTotal);
    FormatTime(b, sizeof(b), g_timerZone);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = theme::Plain();
    const HudK hk = HudFor(2);
    const float big = TextPx(24.0f * hk.k), little = TextPx(15.0f * hk.k);
    const float W = ImGui::GetIO().DisplaySize.x + 2 * hk.ox;
    ImVec2 sz = f->CalcTextSizeA(big, FLT_MAX, 0, a);
    ImVec2 p((W - sz.x) * 0.5f, 6 * hk.k + hk.oy);
    dl->AddText(f, big, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 170), a);
    dl->AddText(f, big, p, IM_COL32(255, 255, 255, 255), a);
    snprintf(line, sizeof(line), "area %s", b);
    sz = f->CalcTextSizeA(little, FLT_MAX, 0, line);
    p = ImVec2((W - sz.x) * 0.5f, 6 * hk.k + hk.oy + big);
    dl->AddText(f, little, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 170), line);
    dl->AddText(f, little, p, IM_COL32(230, 230, 230, 255), line);
}

// ---------------------------------------------------------------- plumbing
bool AnyInputHeld() {
    for (int vk : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_ESCAPE, VK_RETURN, VK_SPACE})
        if (GetAsyncKeyState(vk) & 0x8000) return true;
    const int mk = keys::ToVk(g_cfg.menuKey);
    return mk && (GetAsyncKeyState(mk) & 0x8000);
}

void UpdateToggle() {
    const bool focus = GetForegroundWindow() == g_hwnd || !g_gameAttached;
    const int vk = keys::ToVk(g_cfg.menuKey);
    const bool down = focus && vk && (GetAsyncKeyState(vk) & 0x8000);
    if (down && !g_menuKeyPrev && !menu::Capturing()) {
        g_open = !g_open;
        if (!g_open) g_releaseWait = true;
        LOG("menu: %s", g_open ? "open" : "closed");
    }
    g_menuKeyPrev = down;
    if (focus && g_cfg.altF4Quits && (GetAsyncKeyState(VK_MENU) & 0x8000) && (GetAsyncKeyState(VK_F4) & 0x8000)) Quit();
    if (g_releaseWait && !AnyInputHeld()) g_releaseWait = false;
    input::SetBlocked(g_open || g_releaseWait);
    if (g_imguiReady) ImGui::GetIO().MouseDrawCursor = g_open;

    // Mouse camera: keep the (hidden) cursor inside the window while playing.
    static bool clipped = false;
    const bool wantClip = g_cfg.mouseCamera && focus && !g_open;
    if (wantClip) {
        RECT r;
        GetClientRect(g_hwnd, &r);
        POINT tl = {r.left, r.top}, br = {r.right, r.bottom};
        ClientToScreen(g_hwnd, &tl);
        ClientToScreen(g_hwnd, &br);
        RECT c = {tl.x, tl.y, br.x, br.y};
        ClipCursor(&c);
        clipped = true;
    } else if (clipped) {
        ClipCursor(nullptr);
        clipped = false;
    }
}

void InitImGui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    RECT r;
    GetClientRect(g_hwnd, &r);
    const float h = static_cast<float>(r.bottom - r.top);
    g_scale = h > 0 ? std::max(1.0f, h / 760.0f) : 1.0f;
    theme::LoadFonts();
    theme::Apply(g_cfg.menuTheme, g_scale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX9_Init(g_dev);
    menu::Init(menu::Host::Game, g_scale);
    g_imguiReady = true;
    LOG("overlay: ImGui %s ready, scale %.2f, menu key %s", IMGUI_VERSION, g_scale, keys::Name(g_cfg.menuKey));
}

// Draw ImGui's frame into the back buffer from a known state. The DX9 backend sets most of
// what it needs, but not everything: whatever the game left behind in the states it skips
// (colour write mask, sRGB write, user clip planes, texture coordinate transforms, instancing,
// extra render targets, a depth buffer of another size or sample count) can make every overlay
// draw a no-op on a strict driver while Vulkan or Wine still show it. So the whole device state
// is saved in a state block, the overlay draws onto the back buffer with no depth buffer and
// those states reset, and everything is put back for the game.
IDirect3DStateBlock9* g_sb = nullptr;
IDirect3DDevice9* g_backendDev = nullptr;  // the device ImGui's DX9 backend was set up with

void RenderOverlay(IDirect3DDevice9* dev) {
    if (!g_sb) {
        if (FAILED(dev->CreateStateBlock(D3DSBT_ALL, &g_sb))) g_sb = nullptr;
    } else {
        g_sb->Capture();
    }
    IDirect3DSurface9 *oldRt[4] = {}, *oldDs = nullptr, *bb = nullptr;
    for (DWORD i = 0; i < 4; ++i) dev->GetRenderTarget(i, &oldRt[i]);  // (fails harmlessly for unused slots)
    dev->GetDepthStencilSurface(&oldDs);
    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (bb) dev->SetRenderTarget(0, bb);
    for (DWORD i = 1; i < 4; ++i)
        if (oldRt[i]) dev->SetRenderTarget(i, nullptr);
    dev->SetDepthStencilSurface(nullptr);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    dev->SetRenderState(D3DRS_MULTISAMPLEMASK, 0xFFFFFFFF);
    dev->SetRenderState(D3DRS_VERTEXBLEND, D3DVBF_DISABLE);
    dev->SetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_POINTSPRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_WRAP0, 0);
    dev->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFFFFFFFF);
    dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, 0);
    dev->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);
    dev->SetStreamSourceFreq(0, 1);
    dev->SetStreamSourceFreq(1, 1);

    const HRESULT begin = dev->BeginScene();
    // a scene still open (the game presenting from inside BeginScene) is fine: draw into it
    if (SUCCEEDED(begin) || begin == D3DERR_INVALIDCALL) {
        ::fullbright::Suspend(true);
        ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
        ::fullbright::Suspend(false);
    }
    if (SUCCEEDED(begin)) dev->EndScene();

    static int logged = 0;
    if (logged < 1 || (FAILED(begin) && logged < 4)) {
        ++logged;
        D3DSURFACE_DESC bd = {}, dd = {};
        if (bb) bb->GetDesc(&bd);
        if (oldDs) oldDs->GetDesc(&dd);
        LOG("overlay: drawing: back buffer %ux%u fmt %d ms %d, game depth %ux%u ms %d, BeginScene %08lX, %d draw lists",
            bd.Width, bd.Height, static_cast<int>(bd.Format), static_cast<int>(bd.MultiSampleType), dd.Width, dd.Height,
            static_cast<int>(dd.MultiSampleType), static_cast<unsigned long>(begin),
            ImGui::GetDrawData() ? ImGui::GetDrawData()->CmdListsCount : -1);
    }

    for (DWORD i = 0; i < 4; ++i)
        if (oldRt[i]) dev->SetRenderTarget(i, oldRt[i]);
    dev->SetDepthStencilSurface(oldDs);
    if (g_sb) g_sb->Apply();  // after the render targets: SetRenderTarget resets the viewport
    for (auto* s : oldRt)
        if (s) s->Release();
    if (oldDs) oldDs->Release();
    if (bb) bb->Release();
}

HRESULT STDMETHODCALLTYPE Present_Hook(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    InterlockedIncrement(&g_presentCalls);
    if (::texpick::OnPresent(dev)) return D3D_OK;  // the texture picker's capture frame: one pixel, never shown
    {  // native d3d9 rewrites entries of the device's table after creation: put our hooks back quickly
        static unsigned k = 0;
        if ((++k & 15) == 0) {
            const int n = patch::RehookDevice(dev);
            static int told = 0;
            if (n > 0 && told++ < 10) LOG("overlay: %d device hook(s) had been undone by the runtime, applied again", n);
        }
    }
    static bool first = true;
    if (first) {
        first = false;
        LOG("overlay: first Present (device %p, created %p, window %p)", static_cast<void*>(dev), static_cast<void*>(g_dev), static_cast<void*>(g_hwnd));
    }
    ::chest::OnPresent();
    ::plugins::OnPresent();
    ::hud::EndFrame();
    ::cinema::OnFrame();
    ::camfov::Tick();
    ::dev::FrameTick();
    ::screenshot::OnPresent(dev);
    if (dev != g_dev && g_hwnd && dev) {
        // a wrapper (or a recreated device) presents with another object than the one CreateDevice
        // returned: draw on the one that presents
        LOG("overlay: Present on device %p (was %p), following it", static_cast<void*>(dev), static_cast<void*>(g_dev));
        g_dev = dev;
    }
    if (dev == g_dev && g_hwnd) {
        if (!g_imguiReady) {
            InitImGui();
            g_backendDev = dev;
            menu::SetTimerReset(&ResetTimer);
            menu::SetTextPreview(&PreviewTexts);
            if (g_cfg.debugOpenMenu) g_open = true;
        } else if (g_backendDev != dev) {
            // the game made a new device (some drivers make it recreate instead of Reset): move
            // ImGui's renderer over, or it keeps drawing into the old one and nothing shows
            Lock lock;
            if (g_sb) g_sb->Release();
            g_sb = nullptr;
            ImGui_ImplDX9_Shutdown();
            ImGui_ImplDX9_Init(dev);
            g_backendDev = dev;
            LOG("overlay: device changed, menu renderer moved to %p", static_cast<void*>(dev));
        }
        UpdateToggle();
        TimerTick();
        if ((g_open || g_cfg.showFps || g_cfg.showTimer || g_cfg.showHarry || g_cfg.showStatus || NoteActive() || objedit::LabelsWanted()) && dev->TestCooperativeLevel() == D3D_OK) {
            if (g_open) menu::UpdateCapture();
            {
                Lock lock;
                ImGui_ImplDX9_NewFrame();
                ImGui_ImplWin32_NewFrame();
                ImGui::NewFrame();
                if (g_open && !menu::DrawGameWindow()) {
                    g_open = false;
                    g_releaseWait = true;
                }
                if (g_cfg.showFps) DrawFps();
                if (g_cfg.showTimer) DrawTimer();
                if (g_cfg.showStatus) DrawStatus();
                else if (g_cfg.showHarry) DrawHarryInfo();
                if (!g_open && objedit::LabelsWanted()) objedit::DrawClosedLabels();
                DrawNote();
                if (ssao::GetDebugView() != ssao::kViewOff) {  // never mistaken for the game's own look
                    char b[96];
                    std::snprintf(b, sizeof(b), "DEBUG VIEW: %s  (F1 > Gameplay > Testing)", ssao::DebugViewName(ssao::GetDebugView()));
                    const ImVec2 sz = ImGui::CalcTextSize(b);
                    ImDrawList* fg = ImGui::GetForegroundDrawList();
                    const float x = (ImGui::GetIO().DisplaySize.x - sz.x) * 0.5f, y = 6;
                    fg->AddRectFilled(ImVec2(x - 6, y - 2), ImVec2(x + sz.x + 6, y + sz.y + 2), IM_COL32(120, 0, 0, 200), 3);
                    fg->AddText(ImVec2(x, y), IM_COL32(255, 255, 255, 255), b);
                }
                ImGui::EndFrame();
                ImGui::Render();
            }
            RenderOverlay(dev);
            if (g_cfg.debugInputLog) DebugInputTick();
        }
        ++g_frame;
        if (g_cfg.debugDumpEvery > 0 && g_frame > g_cfg.debugDumpStart && g_dumps < g_cfg.debugDumpMax &&
            g_frame % g_cfg.debugDumpEvery == 0) {
            DumpFrame(dev);
            ++g_dumps;
        }
        // [Debug] DumpKey=1: F11 saves the current frame (also counted in DumpMax-free mode).
        static bool f11Prev = false;
        const bool f11 = g_cfg.debugDumpKey && (GetAsyncKeyState(VK_F11) & 0x8000);
        if (f11 && !f11Prev) DumpFrame(dev);
        f11Prev = f11;
        if (g_cfg.debugDumpKey) {  // automation: an empty "dump.req" file next to the ini requests a dump
            static std::string req;
            if (req.empty()) {
                req = ConfigPath();
                req = req.substr(0, req.find_last_of("\\/") + 1) + "dump.req";
            }
            if (GetFileAttributesA(req.c_str()) != INVALID_FILE_ATTRIBUTES) {
                DeleteFileA(req.c_str());
                DumpFrame(dev);
            }
        }
    }
    const HRESULT hr = g_origPresent(dev, src, dst, wnd, dirty);
    gfx::WaitCompositor();  // windowed VSync, outside the device's lock (graphics.cpp)
    return hr;
}

// The game's own WM_CLOSE handler (0x60CF30) quits cleanly (flags + PostQuitMessage),
// but its WndProc swallows WM_SYSKEYDOWN/WM_SYSCOMMAND, so Alt+F4 never produced one.
void Quit() {
    static bool sent = false;
    if (sent) return;
    sent = true;
    LOG("quit requested (Alt+F4)");
    PostMessageA(g_hwnd, WM_CLOSE, 0, 0);
}

// F1 > Restart the game: a new copy started with the same command line and folder (it waits in
// dllmain.cpp until this one is gone: the game lets one copy run), then this one quits the game's way;
// if it hangs, it is ended after 15 s
DWORD WINAPI RestartWatchdog(LPVOID) {
    Sleep(15000);
    LOG("restart: the game did not quit in 15 s: ended");
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
bool RestartImpl() {
    char exe[MAX_PATH] = {}, cwd[MAX_PATH] = {}, pid[16];
    if (!GetModuleFileNameA(nullptr, exe, MAX_PATH)) return false;
    GetCurrentDirectoryA(MAX_PATH, cwd);
    std::snprintf(pid, sizeof(pid), "%lu", static_cast<unsigned long>(GetCurrentProcessId()));
    SetEnvironmentVariableA("PTLEFIX_RESTART_FROM", pid);
    std::string cmd = GetCommandLineA();
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    const BOOL ok = CreateProcessA(exe, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, cwd, &si, &pi);
    SetEnvironmentVariableA("PTLEFIX_RESTART_FROM", nullptr);
    if (!ok) {
        LOG("restart: could not start the game again (error %lu)", static_cast<unsigned long>(GetLastError()));
        return false;
    }
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    LOG("restart: new copy started (pid %lu); quitting this one", static_cast<unsigned long>(pi.dwProcessId));
    CreateThread(nullptr, 0, RestartWatchdog, nullptr, 0, nullptr);
    PostMessageA(g_hwnd, WM_CLOSE, 0, 0);
    return true;
}

LRESULT CALLBACK WndProc_Hook(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_cfg.debugInputLog) {
        g_dbgWndThread = GetCurrentThreadId();
        InterlockedIncrement(&g_dbgMsgs);
        if (msg == WM_MOUSEMOVE) InterlockedIncrement(&g_dbgMouseMoves);
        if (msg == WM_LBUTTONDOWN) InterlockedIncrement(&g_dbgClicks);
    }
    switch (msg) {
        case WM_INPUT: {
            RAWINPUT ri;
            UINT size = sizeof(ri);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
                ri.header.dwType == RIM_TYPEMOUSE && !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
                input::AddMouseDelta(ri.data.mouse.lLastX, ri.data.mouse.lLastY);
            break;
        }
        case WM_MOUSEWHEEL:
            if (!g_open) input::AddWheel(GET_WHEEL_DELTA_WPARAM(wp));
            break;
        case WM_SYSKEYDOWN:
            if (wp == VK_F4 && g_cfg.altF4Quits) Quit();
            break;
        case WM_DESTROY:
            dsmix::Shutdown();  // the game is quitting: DirectSound goes away with it
            break;
        case WM_ACTIVATE:
            // Original: deactivation posts WM_CLOSE to itself, i.e. Alt+Tab quits the game.
            // That was hidden by the kiosk lockdown; with Alt+Tab allowed we must stop it.
            if (LOWORD(wp) == WA_INACTIVE && g_cfg.desktopFriendly) {
                LOG("window deactivated (game's quit-on-deactivate suppressed)");
                if (g_cfg.pauseOnFocusLoss) input::PulsePause();
                return DefWindowProcA(hwnd, msg, wp, lp);
            }
            break;
        default:
            break;
    }
    if (g_open) menu::FeedMessage(msg, wp, lp);
    if (g_open && g_imguiReady) {
        {
            Lock lock;
            ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp);
        }
        switch (msg) {
            case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK: case WM_MBUTTONDOWN: case WM_MBUTTONUP:
            case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case WM_XBUTTONDOWN: case WM_XBUTTONUP:
            case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR:
                return 0;
            case WM_SETCURSOR:
                SetCursor(nullptr);
                return TRUE;
            default:
                break;
        }
    }
    return CallWindowProcA(g_origWndProc, hwnd, msg, wp, lp);
}

}  // namespace

// Present watchdog. Some programs that draw their own overlay (FPS counters, recorders) hook the
// device's Present by rewriting its vtable entry some time after the device was made, keeping the
// original function: ptlefix's hooks (the F1 menu, the end-of-frame effects) then never run. Once a
// second, check the entry of the device the game really uses (*0x941080) and put our chain back in
// front, calling whatever is there now (so the other program keeps working).
std::string ModuleOf(const void* p) {
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(p), &m) && m)
        GetModuleFileNameA(m, name, sizeof(name));
    const char* b = std::strrchr(name, '\\');
    return b ? b + 1 : name;
}
DWORD WINAPI PresentWatchdog(void*) {
    int fixes = 0, idle = 0;
    for (;;) {
        Sleep(500);
        IDirect3DDevice9* dev = *reinterpret_cast<IDirect3DDevice9* volatile*>(0x941080);
        if (!dev || IsBadReadPtr(dev, 4)) continue;
        void** vt = *reinterpret_cast<void***>(dev);
        if (IsBadReadPtr(vt + 17, 4)) continue;
        if (dev != g_dev) {
            static IDirect3DDevice9* warned = nullptr;
            if (warned != dev) {
                warned = dev;
                LOG("overlay: the game draws with device %p, not the one created (%p)", static_cast<void*>(dev), static_cast<void*>(g_dev));
            }
        }
        {  // test aid: [Debug] SimulateHookLoss=1 undoes the hooks once, 3 s in (as native d3d9 does)
            static int ticks = 0;
            if (++ticks == 6 && GetPrivateProfileIntA("Debug", "SimulateHookLoss", 0, ConfigPath()))
                LOG("overlay: test: %d device hook(s) undone", patch::DebugResetTable(dev));
        }
        // the device switched to another vtable (native d3d9 does this): every hook of ours is gone
        // at once (AO, post-processing, the 4:3 HUD, textures...), so put them all back
        {
            void* before = patch::HookedVtable();
            const int n = patch::RehookDevice(dev);
            if (n > 0) {
                static int told = 0;
                if (told++ < 10)
                    LOG("overlay: device hooks undone (table %p in %s, was %p): %d slot(s) applied again", static_cast<void*>(vt),
                        ModuleOf(vt).c_str(), before, n);
                vt = *reinterpret_cast<void***>(dev);
            }
        }
        void* head = ssao::PresentEntry() ? ssao::PresentEntry() : reinterpret_cast<void*>(&Present_Hook);
        void* cur = vt[17];
        const LONG calls = InterlockedExchange(&g_presentCalls, 0);
        static bool everReached = false;
        if (calls > 0) everReached = true;
        if (cur == head) {
            // our entry is in place. Frames stop during loads, so only a menu hook never reached at
            // all after a while is worth telling (the DX9 menu problem)
            static bool told = false;
            if (!everReached && ++idle == 10 && !told) {
                told = true;
                LOG("overlay: 10 s with our Present entry in place (%p in %s) and no frame through the menu hook", cur,
                    ModuleOf(cur).c_str());
            }
            continue;
        }
        if (fixes >= 20) continue;
        ++fixes;
        LOG("overlay: Present hook replaced by %p (%s); putting the menu back in front", cur, ModuleOf(cur).c_str());
        if (ssao::PresentEntry()) {
            ssao::ChainPresent(reinterpret_cast<void*>(&Present_Hook));
            g_origPresent = reinterpret_cast<Present_t>(cur);
        } else {
            g_origPresent = reinterpret_cast<Present_t>(cur);
        }
        DWORD old;
        if (VirtualProtect(vt + 17, 4, PAGE_EXECUTE_READWRITE, &old)) {
            InterlockedExchangePointer(vt + 17, head);
            VirtualProtect(vt + 17, 4, old, &old);
        }
        if (dev != g_dev) g_dev = dev;
    }
    return 0;
}

void OnDeviceCreated(IDirect3DDevice9* dev, HWND__* hwnd) {
    g_dev = dev;
    static bool watchdog = false;
    if (!watchdog) {
        watchdog = true;
        CloseHandle(CreateThread(nullptr, 0, PresentWatchdog, nullptr, 0, nullptr));
    }
    if (!g_origPresent)
        patch::DeviceHook(dev, 17, reinterpret_cast<void*>(&Present_Hook), &g_origPresent);
    static bool lockInit = false;
    if (!lockInit) {
        InitializeCriticalSection(&g_lock);
        lockInit = true;
    }
    if (hwnd && hwnd != g_hwnd) {
        g_hwnd = hwnd;
        g_origWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrA(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProc_Hook)));
        RAWINPUTDEVICE rid = {0x01, 0x02, 0, hwnd};  // generic desktop / mouse
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
    }
    LOG("overlay: hooked Present, window %p (Present was %p in %s)", static_cast<void*>(hwnd), reinterpret_cast<void*>(g_origPresent),
        ModuleOf(reinterpret_cast<void*>(g_origPresent)).c_str());
}

void BeforeReset() {
    if (g_imguiReady) ImGui_ImplDX9_InvalidateDeviceObjects();
    if (g_sb) g_sb->Release();
    g_sb = nullptr;
}

void AfterReset() {
    if (g_imguiReady) ImGui_ImplDX9_CreateDeviceObjects();
}

bool IsOpen() { return g_open; }
void ResetTimer() {
    g_timerTotal = g_timerZone = 0;
}
void ShowNoteFor(const char* text, double seconds) { ShowTip(text, seconds); }
void ShowQuickNote(const char* text, double seconds) {
    lstrcpynA(g_noteText, text, sizeof(g_noteText));
    g_noteDur = seconds;
    g_noteAt = input::Now();
}
void ShowNote(const char* text) { ShowQuickNote(text, 2.0); }
void ShowZone(const char* text, double seconds) {
    if (!text || !*text) return;
    TipLock();
    if (!(g_zone == text && input::Now() - g_zoneAt < g_zoneDur + 10)) {  // not asked again for the same area
        g_zone = text;
        g_zoneDur = seconds > 0.5 ? seconds : 0.5;
        g_zoneAt = input::Now();
    }
    TipUnlock();
}
void ShowCaption(const char* text, double seconds) {
    if (!text || !*text) return;
    TipLock();
    if (g_caption == text && input::Now() - g_captionAt < g_captionDur) {
        g_captionAt = input::Now() - std::min(0.3, input::Now() - g_captionAt);
    } else {
        g_caption = text;
        g_captionDur = seconds > 0.5 ? seconds : 0.5;
        g_captionAt = input::Now();
    }
    TipUnlock();
}
bool Restart() { return RestartImpl(); }
// F1 > HUD > Preview the texts: one of each kind at once
void PreviewTexts() {
    ShowCaption("24 hours earlier...", 6.0);
    ShowExit("To Flooded Courtyard", 6.0);
    TipLock();
    g_zone.clear();  // shown even if it was the last area's name
    TipUnlock();
    ShowZone("Mama-Oullo Tower", 6.0);
    ClearTips();
    TipLock();
    g_tipRecent.clear();
    TipUnlock();
    ShowTipIcon("Rising Strike needed", 6.0, "icon_inv_risingstrike");
}
void ShowExit(const char* text, double seconds) {
    if (!text || !*text) return;
    TipLock();
    if (g_exit == text && input::Now() - g_exitAt < g_exitDur) {  // asked again while it shows: keep it up
        g_exitAt = input::Now() - std::min(0.3, input::Now() - g_exitAt);
    } else {
        g_exit = text;
        g_exitDur = seconds > 0.5 ? seconds : 0.5;
        g_exitAt = input::Now();
    }
    TipUnlock();
}
void ShowTip(const char* text, double seconds) { ShowTipIcon(text, seconds, nullptr); }
void ShowTipIcon(const char* text, double seconds, const char* icon) {
    if (!text || !*text) return;
    TipLock();
    const double now = input::Now();
    for (size_t i = 0; i < g_tipRecent.size();)
        if (now - g_tipRecent[i].second > 30) g_tipRecent.erase(g_tipRecent.begin() + static_cast<long>(i));
        else if (g_tipRecent[i].first == text) {
            TipUnlock();
            return;
        } else ++i;
    g_tipRecent.push_back({text, now});
    // 0.53: a long tip stays longer: at least 2 s plus [HUD] TipReadSpeed seconds a character
    const double read = 2.0 + std::strlen(text) * (g_cfg.tipReadSpeed > 0 ? g_cfg.tipReadSpeed : 0.0);
    seconds = std::max(seconds, read);
    if (g_tipQueue.size() < 8) g_tipQueue.push_back({text, seconds > 0.5 ? seconds : 0.5, icon ? icon : ""});
    TipUnlock();
}
void ClearTips() {
    TipLock();
    g_tipQueue.clear();
    g_tipAt = -100;
    TipUnlock();
}

void DebugAttach(IDirect3DDevice9* dev, HWND hwnd, IDirect3D9* d3d, int tab) {
    gfx::DebugSetD3D(d3d);
    OnDeviceCreated(dev, hwnd);
    g_open = true;
    menu::ForceTab(tab);
}

}  // namespace overlay
