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
#include "../game/types.h"
#include "../input/bindings.h"
#include "../input/input.h"
#include "../input/keys.h"
#include "../qol/graphics.h"
#include "menu.h"
#include "theme.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace chest { void OnPresent(); }
namespace plugins { void OnPresent(); }
namespace bhop { int Chain(); }
namespace tuning { extern float g_camDistance; }
namespace overlay {
namespace {

using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
Present_t g_origPresent = nullptr;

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

// Bare white text in the top-left corner (1 px shadow so it stays readable on bright scenes).
void OverlayText(float y, const char* text) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = theme::Plain();
    const float size = 16.0f * g_scale;
    const ImVec2 p(8 * g_scale, y);
    dl->AddText(f, size, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 160), text);
    dl->AddText(f, size, p, IM_COL32(255, 255, 255, 255), text);
}

// [Display] ShowHarryInfo: Harry's live state in the bottom-left corner (same plain white text
// as the FPS counter; the top-left belongs to the health bar). EIHarry fields:
// docs/engine-notes.md; state names come from the game's own state table.
void DrawHarryInfo() {
    const char* h = *reinterpret_cast<const char* const volatile*>(addr::g_pHarry);
    const float line = 18.0f * g_scale;
    const int lines = g_cfg.bhop ? 4 : 3;
    const float y = ImGui::GetIO().DisplaySize.y - lines * line - 8.0f * g_scale;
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

// Speed wheel / zoom note: bottom centre, fades out 1.2 s after the last change.
bool NoteActive() {
    const double now = input::Now();
    return now - input::SpeedChangedAt() < 1.2 || now - input::ZoomChangedAt() < 1.2;
}

void DrawNote() {
    const double now = input::Now();
    const double ts = input::SpeedChangedAt(), tz = input::ZoomChangedAt();
    char buf[48];
    double t;
    if (ts >= tz) {
        snprintf(buf, sizeof(buf), "Speed %.0f%%", input::SpeedLevel() * 100.0f);
        t = ts;
    } else {
        snprintf(buf, sizeof(buf), "Camera %.2fx", ::tuning::g_camDistance);
        t = tz;
    }
    const float age = static_cast<float>(now - t);
    if (age >= 1.2f) return;
    const int a = age < 0.8f ? 255 : static_cast<int>(255 * (1.2f - age) / 0.4f);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = theme::Plain();
    const float size = 20.0f * g_scale;
    const ImVec2 ts2 = f->CalcTextSizeA(size, FLT_MAX, 0, buf);
    const ImVec2 p((ImGui::GetIO().DisplaySize.x - ts2.x) * 0.5f, ImGui::GetIO().DisplaySize.y * 0.82f);
    dl->AddText(f, size, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, a * 2 / 3), buf);
    dl->AddText(f, size, p, IM_COL32(255, 255, 255, a), buf);
}

void DrawFps() {
    const float fps = ImGui::GetIO().Framerate;
    char buf[48];
    snprintf(buf, sizeof(buf), "%.0f fps  %.1f ms", fps, fps > 0 ? 1000.0f / fps : 0.0f);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = theme::Plain();
    const float size = 16.0f * g_scale;
    const ImVec2 p(8 * g_scale, 6 * g_scale);
    dl->AddText(f, size, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 160), buf);
    dl->AddText(f, size, p, IM_COL32(255, 255, 255, 255), buf);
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

HRESULT STDMETHODCALLTYPE Present_Hook(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    ::chest::OnPresent();
    ::plugins::OnPresent();
    if (dev == g_dev && g_hwnd) {
        if (!g_imguiReady) {
            InitImGui();
            if (g_cfg.debugOpenMenu) g_open = true;
        }
        UpdateToggle();
        if ((g_open || g_cfg.showFps || g_cfg.showHarry || NoteActive()) && dev->TestCooperativeLevel() == D3D_OK) {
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
                if (g_cfg.showHarry) DrawHarryInfo();
                DrawNote();
                ImGui::EndFrame();
                ImGui::Render();
            }
            IDirect3DSurface9* oldRt = nullptr;
            IDirect3DSurface9* bb = nullptr;
            dev->GetRenderTarget(0, &oldRt);
            dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
            if (bb && bb != oldRt) dev->SetRenderTarget(0, bb);
            if (SUCCEEDED(dev->BeginScene())) {
                ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
                dev->EndScene();
            }
            if (oldRt && bb && bb != oldRt) dev->SetRenderTarget(0, oldRt);
            if (bb) bb->Release();
            if (oldRt) oldRt->Release();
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
    return g_origPresent(dev, src, dst, wnd, dirty);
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

void OnDeviceCreated(IDirect3DDevice9* dev, HWND__* hwnd) {
    g_dev = dev;
    if (!g_origPresent)
        g_origPresent = reinterpret_cast<Present_t>(patch::VtableSwap(dev, 17, reinterpret_cast<void*>(&Present_Hook)));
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
    LOG("overlay: hooked Present, window %p", static_cast<void*>(hwnd));
}

void BeforeReset() {
    if (g_imguiReady) ImGui_ImplDX9_InvalidateDeviceObjects();
}

void AfterReset() {
    if (g_imguiReady) ImGui_ImplDX9_CreateDeviceObjects();
}

bool IsOpen() { return g_open; }

void DebugAttach(IDirect3DDevice9* dev, HWND hwnd, IDirect3D9* d3d, int tab) {
    gfx::DebugSetD3D(d3d);
    OnDeviceCreated(dev, hwnd);
    g_open = true;
    menu::ForceTab(tab);
}

}  // namespace overlay
