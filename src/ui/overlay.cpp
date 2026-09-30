// In-game configuration menu (Dear ImGui) drawn on IDirect3DDevice9::Present.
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
#include <cstdio>
#include <cstring>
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

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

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

// Capture state for rebinding: target byte to write, nullptr when idle.
uint8_t* g_captureTarget = nullptr;
const char* g_captureLabel = "";
int g_captureWait = 0;  // frames to ignore after starting (the click that started it)
volatile uint8_t g_capturedMsg = 0;  // key/button seen by WndProc while capturing (catches short taps)

void Quit();
int g_forceTab = -1;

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
  // test host: select this tab on first frame

const GameSettings& Settings() {
    static GameSettings dummy{1, 1, 0, 0, 1, 1, 0, 0, 1920, 1080, 0, 0};
    return g_gameAttached ? *reinterpret_cast<const GameSettings*>(addr::g_Settings) : dummy;
}

FixConfig g_startCfg;  // snapshot to flag "restart required" settings
char g_status[128] = "";
double g_statusUntil = 0;

void SetStatus(const char* s) {
    snprintf(g_status, sizeof(g_status), "%s", s);
    g_statusUntil = ImGui::GetTime() + 4.0;
}

bool NeedsRestart() {
    const FixConfig& a = g_cfg;
    const FixConfig& b = g_startCfg;
    return a.width != b.width || a.height != b.height || a.windowMode != b.windowMode ||
           a.refreshRate != b.refreshRate || a.widescreen != b.widescreen || a.msaa != b.msaa ||
           a.shadows != b.shadows || a.hiResWater != b.hiResWater || a.fog != b.fog ||
           a.particles != b.particles || a.hqModels != b.hqModels || a.distClip != b.distClip ||
           a.distance != b.distance || a.desktopFriendly != b.desktopFriendly ||
           a.backgroundAudio != b.backgroundAudio;
}

void RestartTag(bool changed) {
    if (!changed) return;
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "restart needed");
}
#define RESTART(field) RestartTag(g_cfg.field != g_startCfg.field)

void Help(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
}

// ---------------------------------------------------------------- widgets
void KeyButton(const char* id, uint8_t* target, const char* label) {
    char text[64];
    const bool capturing = g_captureTarget == target;
    snprintf(text, sizeof(text), "%s##%s", capturing ? "press a key..." : keys::Name(*target), id);
    if (ImGui::Button(text, ImVec2(120 * g_scale, 0))) {
        g_captureTarget = target;
        g_captureLabel = label;
        g_captureWait = 2;
        input::CapturePress();  // prime so the click itself is not captured
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click, then press a key or mouse button.\nRight-click to clear.");
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        *target = 0;
        bindings::ApplyToGame();
    }
}

void UpdateCapture() {
    if (!g_captureTarget) return;
    const uint8_t code = input::CapturePress();
    if (g_captureWait > 0) {
        --g_captureWait;
        g_capturedMsg = 0;
        return;
    }
    uint8_t c = code;
    if (!c && g_capturedMsg) c = g_capturedMsg;
    g_capturedMsg = 0;
    if (!c) return;
    const uint8_t code2 = c;
    if (code2 == 0x01) {  // Esc cancels
        g_captureTarget = nullptr;
        return;
    }
    *g_captureTarget = code2;
    g_captureTarget = nullptr;
    bindings::ApplyToGame();
}

bool TriState(const char* label, int* v) {
    static const char* items[] = {"Launcher setting", "Off", "On"};
    int idx = *v < 0 ? 0 : (*v ? 2 : 1);
    ImGui::SetNextItemWidth(170 * g_scale);
    if (ImGui::Combo(label, &idx, items, 3)) {
        *v = idx == 0 ? -1 : (idx == 2 ? 1 : 0);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- tabs
void TabDisplay() {
    const auto modes = gfx::DisplayModes();
    // unique resolutions
    std::vector<std::pair<unsigned, unsigned>> res;
    for (const auto& m : modes)
        if (std::find(res.begin(), res.end(), std::make_pair(m.width, m.height)) == res.end())
            res.push_back({m.width, m.height});
    std::sort(res.begin(), res.end());

    char cur[48];
    if (g_cfg.width == 0 || g_cfg.height == 0)
        snprintf(cur, sizeof(cur), "Desktop resolution");
    else
        snprintf(cur, sizeof(cur), "%d x %d", g_cfg.width, g_cfg.height);
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::BeginCombo("Resolution", cur)) {
        if (ImGui::Selectable("Desktop resolution", g_cfg.width == 0)) g_cfg.width = g_cfg.height = 0;
        for (auto& r : res) {
            char t[32];
            snprintf(t, sizeof(t), "%u x %u", r.first, r.second);
            if (ImGui::Selectable(t, static_cast<unsigned>(g_cfg.width) == r.first && static_cast<unsigned>(g_cfg.height) == r.second)) {
                g_cfg.width = static_cast<int>(r.first);
                g_cfg.height = static_cast<int>(r.second);
            }
        }
        ImGui::EndCombo();
    }
    RestartTag(g_cfg.width != g_startCfg.width || g_cfg.height != g_startCfg.height);

    static const char* winModes[] = {"Fullscreen", "Borderless window"};
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::Combo("Window mode", &g_cfg.windowMode, winModes, 2);
    RESTART(windowMode);

    // refresh rates available for the chosen (or current) resolution
    const GameSettings& s = Settings();
    const unsigned w = g_cfg.width ? static_cast<unsigned>(g_cfg.width) : s.width;
    const unsigned h = g_cfg.height ? static_cast<unsigned>(g_cfg.height) : s.height;
    std::vector<unsigned> rates;
    for (const auto& m : modes)
        if (m.width == w && m.height == h && std::find(rates.begin(), rates.end(), m.refresh) == rates.end())
            rates.push_back(m.refresh);
    std::sort(rates.begin(), rates.end());
    char rcur[32];
    if (g_cfg.refreshRate <= 0)
        snprintf(rcur, sizeof(rcur), "Driver default");
    else
        snprintf(rcur, sizeof(rcur), "%d Hz", g_cfg.refreshRate);
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::BeginCombo("Refresh rate", rcur)) {
        if (ImGui::Selectable("Driver default", g_cfg.refreshRate <= 0)) g_cfg.refreshRate = 0;
        for (unsigned r : rates) {
            char t[32];
            snprintf(t, sizeof(t), r == 60 ? "%u Hz (what the game was made for)" : "%u Hz", r);
            if (ImGui::Selectable(t, static_cast<unsigned>(g_cfg.refreshRate) == r)) g_cfg.refreshRate = static_cast<int>(r);
        }
        ImGui::EndCombo();
    }
    RESTART(refreshRate);

    ImGui::Checkbox("Hor+ widescreen", &g_cfg.widescreen);
    RESTART(widescreen);
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Field of view offset", &g_cfg.fovExtra, -10.0f, 30.0f, "%+.0f deg");
    Help("Added to the game's 50 degree vertical FOV (gameplay and cutscene cameras). Applies live.");
    ImGui::Checkbox("Show FPS", &g_cfg.showFps);
}

void TabGraphics() {
    static const char* msaaItems[] = {"Launcher setting (2x)", "Off", "2x", "4x", "8x"};
    int idx = g_cfg.msaa < 0 ? 0 : g_cfg.msaa == 0 ? 1 : g_cfg.msaa == 2 ? 2 : g_cfg.msaa == 4 ? 3 : 4;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::Combo("Anti-aliasing (MSAA)", &idx, msaaItems, 5)) {
        static const int v[] = {-1, 0, 2, 4, 8};
        g_cfg.msaa = v[idx];
    }
    RESTART(msaa);

    static const char* afItems[] = {"Off", "2x", "4x", "8x", "16x"};
    int af = g_cfg.anisotropy <= 1 ? 0 : g_cfg.anisotropy <= 2 ? 1 : g_cfg.anisotropy <= 4 ? 2 : g_cfg.anisotropy <= 8 ? 3 : 4;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::Combo("Anisotropic filtering", &af, afItems, 5)) {
        static const int v[] = {0, 2, 4, 8, 16};
        g_cfg.anisotropy = v[af];
        gfx::RefreshAnisotropy();
    }

    ImGui::SeparatorText("Game options (from the launcher, incl. hidden ones)");
    TriState("Detailed shadows", &g_cfg.shadows);
    RESTART(shadows);
    TriState("Hi-res water", &g_cfg.hiResWater);
    RESTART(hiResWater);
    Help("Known issue: breaks some water effects (electric eels, raft bowling current).");
    TriState("Fog##opt", &g_cfg.fog);
    RESTART(fog);
    Help("Hidden in the launcher.");
    TriState("Particles", &g_cfg.particles);
    RESTART(particles);
    Help("Hidden in the launcher.");
    TriState("High quality models", &g_cfg.hqModels);
    RESTART(hqModels);
    Help("Hidden in the launcher.");
    TriState("Distance clipping", &g_cfg.distClip);
    RESTART(distClip);
    Help("Hidden in the launcher: pulls the far plane in (Near..Far slider below). For slow PCs.");
    int d = g_cfg.distance < 0 ? 0 : g_cfg.distance;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::SliderInt("Clip distance", &d, 0, 100, d == 0 ? "Launcher setting" : "%d")) g_cfg.distance = d == 0 ? -1 : d;
    RESTART(distance);

    const GameSettings& s = Settings();
    ImGui::TextDisabled("Running with: shadows %d, water %d, fog %d, particles %d, HQ models %d, clip %d (%u)",
                        s.qualityShadows, s.hiResWater, s.fog, s.particles, s.hqModels, s.distanceClip, s.distance);
}

void TabControls() {
    int n;
    const bindings::Action* acts = bindings::Actions(&n);

    if (ImGui::Button("Modern preset")) {
        bindings::ApplyPreset(bindings::Preset::Modern);
        bindings::ApplyToGame();
    }
    ImGui::SameLine();
    if (ImGui::Button("Original preset")) {
        bindings::ApplyPreset(bindings::Preset::Original);
        bindings::ApplyToGame();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Use these bindings", &g_cfg.overrideBindings);
    Help("Off = use the launcher's keyboard settings (restart).");

    if (ImGui::BeginTable("binds", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Action");
        ImGui::TableSetupColumn("Primary", ImGuiTableColumnFlags_WidthFixed, 125 * g_scale);
        ImGui::TableSetupColumn("Secondary", ImGuiTableColumnFlags_WidthFixed, 125 * g_scale);
        ImGui::TableHeadersRow();
        for (int i = 0; i < n; ++i) {
            const auto& a = acts[i];
            auto& b = bindings::g_binds[a.slot];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(a.label);
            ImGui::TableNextColumn();
            char id[32];
            if (a.locked) {
                ImGui::TextDisabled("%s", keys::Name(b.primary));
                ImGui::TableNextColumn();
                continue;
            }
            snprintf(id, sizeof(id), "p%d", a.slot);
            KeyButton(id, &b.primary, a.label);
            ImGui::TableNextColumn();
            snprintf(id, sizeof(id), "s%d", a.slot);
            KeyButton(id, &b.secondary, a.label);
        }
        ImGui::EndTable();
    }

    ImGui::SeparatorText("Walk");
    ImGui::Text("Walk key");
    ImGui::SameLine(140 * g_scale);
    KeyButton("walk", &g_cfg.walkKey, "Walk");
    ImGui::SameLine();
    static const char* walkModes[] = {"Toggle", "Hold"};
    ImGui::SetNextItemWidth(100 * g_scale);
    ImGui::Combo("##walkmode", &g_cfg.walkMode, walkModes, 2);
    ImGui::SameLine();
    ImGui::TextColored(input::Walking() ? ImVec4(0.4f, 1, 0.4f, 1) : ImVec4(0.6f, 0.6f, 0.6f, 1),
                       input::Walking() ? "walking" : "running");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Walk speed", &g_cfg.walkSpeed, 0.15f, 0.9f, "%.2f");
    Help("Stick deflection used while walking (1.0 = full run).");

    ImGui::SeparatorText("Quick items");
    ImGui::Checkbox("Number keys select items", &g_cfg.quickItems);
    Help("Each key presses Toggle Item + a direction for you (1 = up, 2 = right, 3 = down, 4 = left).");
    for (int i = 0; i < 4; ++i) {
        char id[16];
        snprintf(id, sizeof(id), "qi%d", i);
        if (i) ImGui::SameLine();
        KeyButton(id, &g_cfg.quickItemKeys[i], "Quick item");
    }

    ImGui::SeparatorText("Mouse");
    ImGui::Checkbox("Mouse moves the camera (experimental)", &g_cfg.mouseCamera);
    Help("Mouse movement is added to the right stick (the Item/camera arrows).");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Sensitivity", &g_cfg.mouseSens, 0.1f, 5.0f, "%.2f");
    ImGui::SameLine();
    ImGui::Checkbox("Invert Y", &g_cfg.mouseInvertY);

    if (ImGui::CollapsingHeader("Input monitor")) {
        const auto& m = input::GetMonitor();
        ImGui::Text("buttons %08X   L(%+.2f %+.2f)  R(%+.2f %+.2f)  pad %s", m.buttons, m.lx, m.ly, m.rx, m.ry,
                    m.padPresent ? "yes" : "no");
        ImGui::TextDisabled("Tip: close the menu, hold a key, reopen: the bit is still shown from the last frame.");
        ImGui::TextDisabled("0x40 jump 0x10 crouch 0x80 strike 0x20 run 0x01 look 0x02 sneak 0x04/0x08 look L/R");
        ImGui::TextDisabled("0x200 toggle item 0x800 pause 0x100/0x400 unknown (please report what they do!)");
    }
}

void TabSystem() {
    ImGui::Text("Menu key");
    ImGui::SameLine(140 * g_scale);
    KeyButton("menukey", &g_cfg.menuKey, "Menu");
    ImGui::Checkbox("Desktop friendly (no Kbhook, Alt+Tab/Win keys work, taskbar stays)", &g_cfg.desktopFriendly);
    RESTART(desktopFriendly);
    ImGui::Checkbox("Keep audio playing when the window loses focus", &g_cfg.backgroundAudio);
    RESTART(backgroundAudio);
    ImGui::Checkbox("Alt+F4 quits", &g_cfg.altF4Quits);
    Help("Uses the game's own quit path. Progress is only kept at the game's save points.");
    ImGui::Checkbox("Pause when the window loses focus", &g_cfg.pauseOnFocusLoss);
    Help("Presses Esc for you on Alt+Tab. (The original game simply quit when it lost focus.)");
    ImGui::Checkbox("Write ptlefix.log", &g_cfg.log);
    RESTART(log);
    ImGui::Separator();
    ImGui::TextDisabled("Settings file: %s", ConfigPath());
}

void TabAbout() {
    ImGui::Text("ptlefix %s", PTLEFIX_VERSION);
    ImGui::TextWrapped(
        "Fixes and quality-of-life for the PC port of Pitfall: The Lost Expedition, part of the ptle-pc decompilation "
        "project. The launcher (Start.exe) is no longer needed: run the game exe directly and configure everything here.");
    ImGui::Spacing();
    ImGui::TextDisabled("UI: Dear ImGui %s (MIT)", IMGUI_VERSION);
}

void DrawMenu() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(760 * g_scale, 600 * g_scale), ImGuiCond_Appearing);
    bool open = true;
    char title[64];
    snprintf(title, sizeof(title), "ptlefix %s  -  %s closes###ptlefix", PTLEFIX_VERSION, keys::Name(g_cfg.menuKey));
    if (ImGui::Begin(title, &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2;
        if (ImGui::BeginTabBar("tabs")) {
            if (ImGui::BeginTabItem("Display", nullptr, g_forceTab == 0 ? ImGuiTabItemFlags_SetSelected : 0)) { ImGui::BeginChild("cDisplay", ImVec2(0, -footer)); TabDisplay(); ImGui::EndChild(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Graphics", nullptr, g_forceTab == 1 ? ImGuiTabItemFlags_SetSelected : 0)) { ImGui::BeginChild("cGraphics", ImVec2(0, -footer)); TabGraphics(); ImGui::EndChild(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Controls", nullptr, g_forceTab == 2 ? ImGuiTabItemFlags_SetSelected : 0)) { ImGui::BeginChild("cControls", ImVec2(0, -footer)); TabControls(); ImGui::EndChild(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("System", nullptr, g_forceTab == 3 ? ImGuiTabItemFlags_SetSelected : 0)) { ImGui::BeginChild("cSystem", ImVec2(0, -footer)); TabSystem(); ImGui::EndChild(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("About", nullptr, g_forceTab == 4 ? ImGuiTabItemFlags_SetSelected : 0)) { ImGui::BeginChild("cAbout", ImVec2(0, -footer)); TabAbout(); ImGui::EndChild(); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
            g_forceTab = -1;
        }
        ImGui::Separator();
        if (ImGui::Button("Save", ImVec2(110 * g_scale, 0))) {
            SetStatus(SaveConfig() ? (NeedsRestart() ? "Saved. Restart the game for (restart) settings."
                                                    : "Saved.")
                                  : "Could not write ptlefix.ini!");
            LOG("menu: settings saved");
        }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(110 * g_scale, 0))) open = false;
        if (g_captureTarget) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Rebinding '%s': press a key or mouse button (Esc cancels)", g_captureLabel);
        } else if (g_status[0] && ImGui::GetTime() < g_statusUntil) {
            ImGui::SameLine();
            ImGui::TextUnformatted(g_status);
        } else if (NeedsRestart()) {
            ImGui::SameLine();
            ImGui::TextDisabled("Some changes need a restart.");
        }
    }
    ImGui::End();
    if (!open) {
        g_open = false;
        g_releaseWait = true;
        g_captureTarget = nullptr;
    }
}

void DrawFps() {
    ImGui::SetNextWindowPos(ImVec2(8, 8), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.35f);
    if (ImGui::Begin("##fps", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
        const float fps = ImGui::GetIO().Framerate;
        ImGui::Text("%.0f fps  %.2f ms", fps, fps > 0 ? 1000.0f / fps : 0.0f);
    }
    ImGui::End();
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
    if (down && !g_menuKeyPrev && !g_captureTarget) {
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
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.94f;
    RECT r;
    GetClientRect(g_hwnd, &r);
    const float h = static_cast<float>(r.bottom - r.top);
    g_scale = h > 0 ? std::max(1.0f, h / 760.0f) : 1.0f;
    style.ScaleAllSizes(g_scale);
    style.FontScaleDpi = g_scale;
    char font[MAX_PATH];
    GetWindowsDirectoryA(font, MAX_PATH);
    strcat(font, "\\Fonts\\segoeui.ttf");
    if (GetFileAttributesA(font) != INVALID_FILE_ATTRIBUTES && io.Fonts->AddFontFromFileTTF(font, 16.0f))
        LOG("overlay: using %s", font);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX9_Init(g_dev);
    g_imguiReady = true;
    LOG("overlay: ImGui %s ready, scale %.2f, menu key %s", IMGUI_VERSION, g_scale, keys::Name(g_cfg.menuKey));
}

HRESULT STDMETHODCALLTYPE Present_Hook(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    if (dev == g_dev && g_hwnd) {
        if (!g_imguiReady) {
            InitImGui();
            if (g_cfg.debugOpenMenu) g_open = true;
        }
        UpdateToggle();
        if ((g_open || g_cfg.showFps) && dev->TestCooperativeLevel() == D3D_OK) {
            if (g_open) UpdateCapture();
            {
                Lock lock;
                ImGui_ImplDX9_NewFrame();
                ImGui_ImplWin32_NewFrame();
                ImGui::NewFrame();
                if (g_open) DrawMenu();
                if (g_cfg.showFps) DrawFps();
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
    if (g_open && g_captureTarget) {
        uint8_t c = 0;
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            c = static_cast<uint8_t>((lp >> 16) & 0x7F);
            if (lp & (1 << 24)) c |= 0x80;  // extended key -> DIK_xxx | 0x80
            if (wp == VK_SHIFT && c == 0x36) c = 0x36;  // right shift keeps its own scan code
        } else if (msg == WM_LBUTTONDOWN) c = keys::kMouse1;
        else if (msg == WM_RBUTTONDOWN) c = keys::kMouse2;
        else if (msg == WM_MBUTTONDOWN) c = keys::kMouse3;
        else if (msg == WM_XBUTTONDOWN) c = HIWORD(wp) == XBUTTON1 ? keys::kMouse4 : keys::kMouse5;
        if (c && !g_capturedMsg) g_capturedMsg = c;
    }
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
    g_startCfg = g_cfg;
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
    g_forceTab = tab;
}

}  // namespace overlay
