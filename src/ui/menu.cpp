// Shared settings UI: see menu.h. The tab bodies were moved here from overlay.cpp (v0.2).
#include "menu.h"
#include "theme.h"

#include <d3d9.h>
#include <shellapi.h>

#include <algorithm>
#include <string>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/laa.h"
#include "../core/log.h"
#include "../game/addresses.h"
#include "../game/types.h"
#include "../input/bindings.h"
#include "../input/input.h"
#include "../input/keys.h"
#include "../input/xpad.h"
#include "../qol/graphics.h"
#include "../qol/postfx.h"
#include "../qol/ssao.h"

namespace audio { void SetMasterVolume(int percent); }
namespace overlay { bool Restart(); }
namespace dsmix {
bool Active();
int Peak();
const char* EnvName();
const char* MapName();
int EnvCount();
const char* EnvNameAt(int i);
int& Override();
bool IsUnderwater();
int HiResFound();
int HiResActive();
float HiResMB();
}

namespace menu {
namespace {

Host g_host = Host::Game;
float g_scale = 1.0f;
FixConfig g_startCfg;  // snapshot to flag "restart required" settings
char g_status[160] = "";
double g_statusUntil = 0;
int g_forceTab = -1;
std::vector<Tab> g_extraTabs;
std::vector<std::string> g_hiddenTabs;
void (*g_tabExtra)(const char*) = nullptr;

// Capture state for rebinding: target byte to write, nullptr when idle.
uint8_t* g_captureTarget = nullptr;
const char* g_captureLabel = "";
int g_captureWait = 0;               // frames to ignore after starting (the click that started it)
volatile uint8_t g_capturedMsg = 0;  // key/button seen by the WndProc while capturing (short taps)

const GameSettings& Settings();
void RestartTag(bool changed);

}  // namespace

// ---------------------------------------------------------------- widgets
void Help(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
}

void KeyButton(const char* id, uint8_t* target, const char* label) {
    char text[64];
    const bool capturing = g_captureTarget == target;
    snprintf(text, sizeof(text), "%s##%s", capturing ? "press a key..." : keys::Name(*target), id);
    if (ImGui::Button(text, ImVec2(120 * g_scale, 0))) {
        g_captureTarget = target;
        g_captureLabel = label;
        g_captureWait = 2;
        g_capturedMsg = 0;
        input::CapturePress();  // prime so the click itself is not captured
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click, then press a key or mouse button.\nRight-click to clear.");
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        *target = 0;
        bindings::ApplyToGame();
    }
}

bool TriState(const char* label, int* v, const char* firstItem) {
    const char* items[] = {g_host == Host::Game ? firstItem : "Legacy tab", "Off", "On"};
    int idx = *v < 0 ? 0 : (*v ? 2 : 1);
    ImGui::SetNextItemWidth(170 * g_scale);
    if (ImGui::Combo(label, &idx, items, 3)) {
        *v = idx == 0 ? -1 : (idx == 2 ? 1 : 0);
        return true;
    }
    return false;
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
    if (c == 0x01) {  // Esc cancels
        g_captureTarget = nullptr;
        return;
    }
    *g_captureTarget = c;
    g_captureTarget = nullptr;
    bindings::ApplyToGame();
}

bool Capturing() { return g_captureTarget != nullptr; }
const char* CaptureLabel() { return g_captureLabel; }
void CancelCapture() { g_captureTarget = nullptr; }

void FeedMessage(UINT msg, WPARAM wp, LPARAM lp) {
    if (!g_captureTarget) return;
    uint8_t c = 0;
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        c = static_cast<uint8_t>((lp >> 16) & 0x7F);
        if (lp & (1 << 24)) c |= 0x80;  // extended key -> DIK_xxx | 0x80
    } else if (msg == WM_LBUTTONDOWN) {
        c = keys::kMouse1;
    } else if (msg == WM_RBUTTONDOWN) {
        c = keys::kMouse2;
    } else if (msg == WM_MBUTTONDOWN) {
        c = keys::kMouse3;
    } else if (msg == WM_XBUTTONDOWN) {
        c = HIWORD(wp) == XBUTTON1 ? keys::kMouse4 : keys::kMouse5;
    } else if (msg == WM_MOUSEWHEEL) {
        c = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? keys::kWheelUp : keys::kWheelDown;
    }
    if (c && !g_capturedMsg) g_capturedMsg = c;
}

void SetStatus(const char* s) {
    snprintf(g_status, sizeof(g_status), "%s", s);
    g_statusUntil = ImGui::GetTime() + 5.0;
}

const char* Status() { return g_status[0] && ImGui::GetTime() < g_statusUntil ? g_status : nullptr; }

bool NeedsRestart() {
    if (g_host != Host::Game) return false;
    const FixConfig& a = g_cfg;
    const FixConfig& b = g_startCfg;
    return a.width != b.width || a.height != b.height || a.windowMode != b.windowMode ||
           a.refreshRate != b.refreshRate || a.widescreen != b.widescreen || a.msaa != b.msaa ||
           a.shadows != b.shadows || a.hiResWater != b.hiResWater || a.waterFix != b.waterFix || a.waterShader != b.waterShader || a.waterGlint != b.waterGlint || a.waterDetail != b.waterDetail || a.fog != b.fog ||
           a.particles != b.particles || a.hqModels != b.hqModels || a.distClip != b.distClip ||
           a.distance != b.distance || a.desktopFriendly != b.desktopFriendly ||
           a.backgroundAudio != b.backgroundAudio;
}

float Scale() { return g_scale; }

void Init(Host host, float scale) {
    g_host = host;
    g_scale = scale;
    g_startCfg = g_cfg;
}

void Snapshot() { g_startCfg = g_cfg; }
void ForceTab(int index) { g_forceTab = index; }
void AddTab(const char* name, void (*draw)()) { g_extraTabs.push_back({name, draw}); }
void SetTabExtra(void (*fn)(const char* tab)) { g_tabExtra = fn; }
void SetTabHidden(const char* name, bool hidden) {
    auto it = std::find(g_hiddenTabs.begin(), g_hiddenTabs.end(), std::string(name));
    if (hidden && it == g_hiddenTabs.end()) g_hiddenTabs.push_back(name);
    if (!hidden && it != g_hiddenTabs.end()) g_hiddenTabs.erase(it);
}
volatile bool g_closeRequest = false;
void (*g_resetTimer)() = nullptr;
void (*g_textPreview)() = nullptr;
void SetTextPreview(void (*fn)()) { g_textPreview = fn; }
void SetTimerReset(void (*fn)()) { g_resetTimer = fn; }
void RequestClose() { g_closeRequest = true; }
void AddTabUser(const char* name, void (*draw)(void*), void* user) {
    Tab t{name, nullptr};
    t.drawUser = draw;
    t.user = user;
    g_extraTabs.push_back(t);
}
void RemoveTabUser(void* user) {
    for (size_t i = 0; i < g_extraTabs.size(); ++i)
        if (g_extraTabs[i].user == user) {
            g_extraTabs.erase(g_extraTabs.begin() + static_cast<long>(i));
            return;
        }
}

namespace {
const GameSettings& Settings() {
    static GameSettings dummy{1, 1, 0, 0, 1, 1, 0, 0, 1920, 1080, 0, 0};
    if (g_gameAttached) return *reinterpret_cast<const GameSettings*>(addr::g_Settings);
    dummy.width = static_cast<unsigned>(GetSystemMetrics(SM_CXSCREEN));
    dummy.height = static_cast<unsigned>(GetSystemMetrics(SM_CYSCREEN));
    return dummy;
}

void RestartTag(bool changed) {
    if (!changed || g_host != Host::Game) return;
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "restart needed");
}
#define RESTART(field) RestartTag(g_cfg.field != g_startCfg.field)

// ---------------------------------------------------------------- widgets

// ---------------------------------------------------------------- tabs
void TabDisplay() {
    const auto modes = gfx::DisplayModes();
    ImGui::SeparatorText("Screen");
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
    {
        static const char* renderers[] = {"Direct3D 9", "Vulkan (DXVK)"};
        ImGui::SetNextItemWidth(220 * g_scale);
        ImGui::Combo("Renderer", &g_cfg.renderer, renderers, 2);
        Help("Vulkan (default) runs the game's Direct3D 9 through DXVK (Game\\dxvk\\d3d9.dll, included): faster\n"
             "level loads, multisampled ambient occlusion and smoother frame pacing. Needs a Vulkan driver; the\n"
             "game falls back to Direct3D 9 by itself if it cannot start.");
        RESTART(renderer);
    }
    {
        static const int caps[] = {60, 75, 90, 120, 144, 165, 240, 360};
        char cur[48];
        snprintf(cur, sizeof(cur), g_cfg.fpsLimit == 60 ? "60 fps (original)" : "%d fps", g_cfg.fpsLimit);
        ImGui::SetNextItemWidth(220 * g_scale);
        if (ImGui::BeginCombo("Frame rate limit", cur)) {
            for (int c : caps) {
                char t[48];
                snprintf(t, sizeof(t), c == 60 ? "60 fps (original)" : "%d fps", c);
                if (ImGui::Selectable(t, g_cfg.fpsLimit == c)) g_cfg.fpsLimit = c;
            }
            ImGui::EndCombo();
        }
        Help("Experimental. The game's time step follows the frame rate; set the refresh rate to match\n"
             "(or turn VSync off) to actually get more than 60 fps.");
        RESTART(fpsLimit);
        ImGui::Checkbox("VSync", &g_cfg.vsync);
        RESTART(vsync);
        if (g_cfg.vsync && g_cfg.windowMode == 1 && g_cfg.renderer == 0) {
            ImGui::SameLine();
            ImGui::Checkbox("Wait for the compositor", &g_cfg.vsyncCompositor);
            Help("Borderless window on Direct3D 9: the frame is handed to the desktop compositor at once and\n"
                 "the game waits for it afterwards. Direct3D 9's own VSync waits inside Present while holding\n"
                 "the device, which made level loads several times longer (the loader needs the device too).\n"
                 "A window never tears either way.");
            RESTART(vsyncCompositor);
        }
    }
    ImGui::SeparatorText("Camera");
    ImGui::Checkbox("Hor+ widescreen", &g_cfg.widescreen);
    RESTART(widescreen);
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Field of view offset", &g_cfg.fovExtra, -10.0f, 30.0f, "%+.0f deg");
    Help("Added to the game's 50 degree vertical FOV (gameplay and cutscene cameras). Applies live.");
    ImGui::Checkbox("Cutscenes use the original field of view", &g_cfg.cutsceneFov);
    Help("On: cutscene cameras leave the offset out and frame shots as the game was made.");
    ImGui::Checkbox("Fade objects between the camera and Harry", &g_cfg.cameraFade);
    Help("The game's own camera fade: enemies and objects its camera rays to Harry hit turn see-through or vanish.\n"
         "Off (default): they stay solid, which a wider field of view needs (they were vanishing right next to Harry).");
    ImGui::SeparatorText("View distance");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Draw distance", &g_cfg.drawDistance, 1.0f, 4.0f, "%.1fx");
    Help("Pushes the 3D view's far clip plane out (default 1x = the game's). Distant scenery the level\n"
         "already loads stops being cut off. Applies live.");
    if (g_cfg.drawDistance > 1.01f) {
        ImGui::Checkbox("Keep far smoke layers behind scenery", &g_cfg.farLayerDepth);
        Help("A few levels have see-through scenery layers (smoke and cloud bands) the game draws with no depth test,\n"
             "trusting its far plane to cut them off. With a longer draw distance they come into view and were drawn over\n"
             "everything (the black smoke dome in Twin Villages). On, they are hidden behind nearer things. Applies live.");
    }
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Object draw distance", &g_cfg.objectDistance, 1.0f, 4.0f, "%.1fx");
    Help("How far the engine keeps drawing objects, characters and enemies (its culling distance; at most the draw\n"
         "distance above). The culling also uses the real widescreen field of view now, so things no longer vanish at\n"
         "the screen edges at a wide FOV. Applies when the camera next changes (move it a little).");
    TriState("Distance clipping", &g_cfg.distClip);
    RESTART(distClip);
    Help("Hidden in the launcher: pulls the far plane in (Near..Far slider below). For slow PCs.");
    int d = g_cfg.distance < 0 ? 0 : g_cfg.distance;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::SliderInt("Clip distance", &d, 0, 100, d == 0 ? "Launcher setting" : "%d")) g_cfg.distance = d == 0 ? -1 : d;
    RESTART(distance);
}

void TabHud() {
    ImGui::SeparatorText("HUD");
    ImGui::Checkbox("4:3 HUD and menus", &g_cfg.hud43);
    Help("Draws the HUD, menu text and prompts in a centred 4:3 area instead of stretching them\nto the full width. Applies live.");
    {
        static const char* kShape[] = {"Stretched (as the game did, default)", "Fill the width (top and bottom cut)", "4:3 with black bars"};
        ImGui::SetNextItemWidth(260 * g_scale);
        ImGui::Combo("Full-screen pictures", &g_cfg.pictureShape, kShape, 3);
        Help("The title and book menu backgrounds, the movies and the loading screens are 4:3 pictures the game stretched\n"
             "across a wide screen. Fill keeps their shape and fills the width; bars shows all of them. Applies live.");
    }
    {
        static const char* kPb[] = {"256 (the game's, blocky)", "1024", "2048 (default)"};
        static const int kPbVals[] = {256, 1024, 2048};
        int pb = 2;
        for (int i = 0; i < 3; ++i)
            if (g_cfg.pauseBackdrop == kPbVals[i] || (i == 0 && g_cfg.pauseBackdrop < 512)) pb = i;
        ImGui::SetNextItemWidth(260 * g_scale);
        if (ImGui::Combo("Paused game behind the book", &pb, kPb, 3)) g_cfg.pauseBackdrop = kPbVals[pb];
        Help("When you pause, the game takes a picture of the scene for the background behind the book. It was\n"
             "256x256, stretched over the whole screen: blurry and blocky. Applies the next time you pause.");
    }
    ImGui::Checkbox("HUD in the corners", &g_cfg.hudCorners);
    Help("The hearts, items and counters keep their 4:3 size but move to the screen's corners. Menus stay centred.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("HUD size", &g_cfg.hudScale, 0.25f, 1.25f, "%.2fx");
    Help("Size of the in-game HUD (1.00 = the game's). Each piece shrinks towards its own corner. Applies live.");
    {
        static const char* kHide[] = {"Game's option", "Slides away when idle", "Always shown"};
        ImGui::SetNextItemWidth(220 * g_scale);
        ImGui::Combo("HUD visibility", &g_cfg.hudAutoHide, kHide, 3);
        Help("Slides away when idle: the game's own HUD animation (its \"HUD\" option in the pause book) takes the\n"
             "hearts and items off the screen after the delay below and brings them back on damage, pickups and\n"
             "item changes. Always shown: they stay. Game's option: the pause book decides.");
        if (g_cfg.hudAutoHide == 1) {
            ImGui::SetNextItemWidth(220 * g_scale);
            ImGui::SliderFloat("Hide after", &g_cfg.hudHideDelay, 1.0f, 15.0f, "%.1f s");
        }
        ImGui::Checkbox("Show the HUD on damage and healing", &g_cfg.hudShowOnHealth);
        Help("While the HUD slides away when idle: losing or gaining health (a hit, the canteen, a heart) brings\n"
             "the whole HUD out for the hide delay.");
    }
    if (ImGui::TreeNode("HUD layout (each corner)")) {
        static const char* kNames[6] = {"Top left (hearts)", "Top right (items)", "Top centre", "Bottom left", "Bottom right", "Bottom centre"};
        for (int r = 0; r < 6; ++r) {
            ImGui::PushID(r);
            ImGui::TextUnformatted(kNames[r]);
            ImGui::SetNextItemWidth(110 * g_scale);
            ImGui::SliderFloat("size", &g_cfg.hudRegion[r][0], 0.25f, 2.0f, "%.2fx");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(110 * g_scale);
            ImGui::SliderFloat("x", &g_cfg.hudRegion[r][1], -50.0f, 50.0f, "%.1f%%");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(110 * g_scale);
            ImGui::SliderFloat("y", &g_cfg.hudRegion[r][2], -50.0f, 50.0f, "%.1f%%");
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset")) g_cfg.hudRegion[r][0] = 1, g_cfg.hudRegion[r][1] = g_cfg.hudRegion[r][2] = 0;
            ImGui::PopID();
        }
        Help("Size multiplies the HUD size above; x and y move that corner's pieces by a percent of the screen\n"
             "(y down). Set the HUD to Always shown while arranging it.");
        ImGui::TreePop();
    }
    ImGui::SeparatorText("Counters");
    ImGui::Checkbox("Show FPS", &g_cfg.showFps);
    ImGui::Checkbox("Speedrun timer", &g_cfg.showTimer);
    Help("Total play time without loading screens (top centre), and the time in the current area under it.");
    if (g_host == Host::Game && g_cfg.showTimer) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset##timer") && g_resetTimer) g_resetTimer();
    }
    if (ImGui::Checkbox("Status panel", &g_cfg.showStatus)) g_cfg.showHarry = g_cfg.showStatus;  // one switch (0.50)
    Help("A panel in the bottom-left corner: the level you are in, Harry's state, speed (bar: the line is run\n"
         "speed, orange past it) and position, the mods in use right now (textures drawn, hi-res sounds playing,\n"
         "the music track, movies, data and resources replaced) and the frame rate. Applies live.");
    ImGui::SeparatorText("Texts on screen");
    ImGui::Checkbox("Speed and camera notes in the HUD", &g_cfg.hudNotes);
    Help("The mouse wheel's speed and camera-distance notes appear under the hearts, sized with the HUD.\nOff: in the bottom centre.");
    ImGui::Checkbox("Hints and tips as on-screen text", &g_cfg.tipsHud);
    Help("Every tip, the Expanded Edition's and the game's own hint boxes (\"Hold Crouch to roll\"), shows as text\n"
         "with the keys as you bound them, for the time set below. Off: the game's hint box.");
    {
        static const char* kPlace[] = {"Under the hearts (slides in)", "Bottom centre"};
        ImGui::SetNextItemWidth(220 * g_scale);
        ImGui::Combo("Where tips show", &g_cfg.tipPlace, kPlace, 2);
        Help("Bottom centre: with the area names, above them, in their own colour. Under the hearts: in the HUD, as 0.48-0.51.");
    }
    ImGui::Checkbox("Item and move icons beside hints", &g_cfg.tipIcons);
    Help("The icon the game's hint box shows (the raft, the sling, TNT...) beside the text, and for the moves the\n"
         "game's own unused icons (Heroic Dash's boot, Rising Strike's and Smash Strike's fists).");
    if (g_cfg.tipIcons) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120 * g_scale);
        ImGui::SliderFloat("##iconscale", &g_cfg.iconScale, 0.5f, 2.0f, "size %.2fx");
    }
    ImGui::Checkbox("New items and moves in the game's own box", &g_cfg.receivedBox);
    Help("\"You've received the Raft!\": the game's box with the item's picture and the whole text, as in the original,\n"
         "with the pickup jingle. Off: as on-screen text like the other hints.");
    ImGui::Checkbox("Pickup jingle for every new item and move", &g_cfg.pickupJingle);
    Help("The game's own \"jingle\" plays when you receive the canteen only; this plays it with every new item and move\n"
         "(raft, pickaxes, TNT, gas mask, Heroic Dash and Dive, Rising Strike, the shaman's moves).");
    if (g_textPreview) {
        if (ImGui::Button("Preview the texts")) g_textPreview();
        Help("Shows a tip, an area name, \"To <level>\" and a cinematic text at once, with the settings as they are now.");
    }
    auto color = [](const char* id, uint32_t* c) {
        float f[3] = {((*c >> 16) & 0xFF) / 255.0f, ((*c >> 8) & 0xFF) / 255.0f, (*c & 0xFF) / 255.0f};
        if (ImGui::ColorEdit3(id, f, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel))
            *c = static_cast<uint32_t>(f[0] * 255 + 0.5f) << 16 | static_cast<uint32_t>(f[1] * 255 + 0.5f) << 8 | static_cast<uint32_t>(f[2] * 255 + 0.5f);
    };
    if (ImGui::BeginTable("looks", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("Text");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Ink");
        ImGui::TableSetupColumn("Edge");
        ImGui::TableSetupColumn("Seconds");
        ImGui::TableHeadersRow();
        auto row = [&](const char* name, float* size, uint32_t* ink, uint32_t* edge, float* secs, float secLo, const char* zero) {
            ImGui::PushID(name);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(110 * g_scale);
            ImGui::SliderFloat("##size", size, 0.3f, 2.0f, "%.2fx");
            ImGui::TableNextColumn();
            color("##ink", ink);
            ImGui::TableNextColumn();
            color("##edge", edge);
            ImGui::TableNextColumn();
            if (secs) {
                ImGui::SetNextItemWidth(110 * g_scale);
                ImGui::SliderFloat("##secs", secs, secLo, 30.0f, *secs <= 0 ? zero : "%.1f s");
            }
            ImGui::PopID();
        };
        row("Tips (bottom centre)", &g_cfg.tipCenterScale, &g_cfg.tipCenterColor, &g_cfg.tipCenterEdge, nullptr, 0, "");
        row("Tips (under the hearts)", &g_cfg.tipScale, &g_cfg.tipColor, &g_cfg.tipOutline, nullptr, 0, "");
        row("Area name", &g_cfg.zoneScale, &g_cfg.zoneColor, &g_cfg.zoneEdge, &g_cfg.zoneSeconds, 1.0f, "");
        row("\"To <level>\"", &g_cfg.exitScale, &g_cfg.exitColor, &g_cfg.exitEdge, &g_cfg.exitSeconds, 1.0f, "");
        row("Cinematic text", &g_cfg.captionScale, &g_cfg.captionColor, &g_cfg.captionEdge, &g_cfg.captionSeconds, 0.0f, "the game's");
        ImGui::EndTable();
    }
    Help("Bottom centre, from the bottom up: cinematic text (\"24 hours earlier...\", anything shown during a cutscene),\n"
         "\"To <level>\" by an exit, the area's name as you enter it, and the tips; stacked so they never overlap.\n"
         "Size, ink and edge colours and time for each. Applies live.");
    if (ImGui::TreeNode("Bottom-centre layout")) {
        ImGui::SetNextItemWidth(200 * g_scale);
        ImGui::SliderFloat("Bottom text position", &g_cfg.bottomMargin, 0.5f, 0.98f, "%.2f of the height");
        ImGui::SetNextItemWidth(200 * g_scale);
        ImGui::SliderFloat("Gap between texts", &g_cfg.bottomGap, 0.0f, 1.5f, "%.2f lines");
        ImGui::SetNextItemWidth(200 * g_scale);
        ImGui::SliderFloat("Text wrap width", &g_cfg.bottomWidth, 0.3f, 0.98f, "%.2f of the width");
        static const char* kFonts[] = {"Journal hand (the game's)", "Plain"};
        ImGui::SetNextItemWidth(200 * g_scale);
        ImGui::Combo("Font", &g_cfg.bottomFont, kFonts, 2);
        ImGui::SetNextItemWidth(200 * g_scale);
        ImGui::SliderFloat("Text outline", &g_cfg.bottomEdge, 0.0f, 3.0f, g_cfg.bottomEdge <= 0.01f ? "none" : "%.1fx");
        ImGui::SetNextItemWidth(200 * g_scale);
        ImGui::SliderFloat("Dark band behind the text", &g_cfg.bottomBackdrop, 0.0f, 1.0f, g_cfg.bottomBackdrop <= 0.001f ? "none" : "%.2f");
        Help("Backdrop: a dark rounded band behind each text, for bright scenes. Applies live.");
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("How long each note stays")) {
        auto secs = [](const char* label, float* v, float lo, float hi, const char* help) {
            ImGui::SetNextItemWidth(200 * g_scale);
            ImGui::SliderFloat(label, v, lo, hi, *v <= 0 ? "the game's" : "%.1f s");
            Help(help);
        };
        ImGui::SetNextItemWidth(200 * g_scale);
        ImGui::SliderFloat("Reading time per letter", &g_cfg.tipReadSpeed, 0.0f, 0.2f, g_cfg.tipReadSpeed <= 0.001f ? "off" : "%.3f s");
        Help("A tip stays at least 2 s plus this much for each letter, so long ones stay longer than the times below.");
        secs("Expanded Edition tips", &g_cfg.tipSeconds, 2.0f, 30.0f, "The tips about the Expanded Edition's own keys and features.");
        secs("The game's hints", &g_cfg.gameTipSeconds, 0.0f, 30.0f, "The game's own hints. 0 = as long as the game asks.");
        secs("Speed note", &g_cfg.speedNoteSeconds, 0.5f, 10.0f, "Harry's speed (mouse wheel / speed keys).");
        secs("Camera zoom note", &g_cfg.cameraNoteSeconds, 0.5f, 10.0f, "The camera distance (zoom keys / wheel).");
        secs("Map notes", &g_cfg.mapNoteSeconds, 2.0f, 60.0f, "A map's note: a level's known problem, what a repair left out.");
        ImGui::TreePop();
    }
}

void TabGraphics() {
    ImGui::SeparatorText("Anti-aliasing and filtering");
    static const char* msaaItems[] = {"Launcher setting (2x)", "Off", "2x", "4x", "8x"};
    int idx = g_cfg.msaa < 0 ? 0 : g_cfg.msaa == 0 ? 1 : g_cfg.msaa == 2 ? 2 : g_cfg.msaa == 4 ? 3 : 4;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::Combo("Anti-aliasing (MSAA)", &idx, msaaItems, 5)) {
        static const int v[] = {-1, 0, 2, 4, 8};
        g_cfg.msaa = v[idx];
    }
    RESTART(msaa);
    static const char* fxItems[] = {"Off", "Auto (when MSAA is off)", "Always"};
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::Combo("Post-process anti-aliasing", &g_cfg.fxaa, fxItems, 3)) ssao::Refresh();
    Help("Smooths edges after the frame is drawn. MSAA (above) gives sharper, steadier edges and stays the default; "
         "it does not smooth see-through foliage (leaf cut-outs), so 'Always' runs this on top of MSAA for those, "
         "at the cost of a slight blur.");
    static const char* aaTypes[] = {"FXAA (fast, softer)", "SMAA (sharper)"};
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::Combo("Filter", &g_cfg.aaType, aaTypes, 2);
    static const char* afItems[] = {"Off", "2x", "4x", "8x", "16x"};
    int af = g_cfg.anisotropy <= 1 ? 0 : g_cfg.anisotropy <= 2 ? 1 : g_cfg.anisotropy <= 4 ? 2 : g_cfg.anisotropy <= 8 ? 3 : 4;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::Combo("Anisotropic filtering", &af, afItems, 5)) {
        static const int v[] = {0, 2, 4, 8, 16};
        g_cfg.anisotropy = v[af];
        gfx::RefreshAnisotropy();
    }
    ImGui::SeparatorText("Lighting and shadows");
    if (ImGui::Checkbox("Torch light and shadows", &g_cfg.torchLight)) ssao::Refresh();
    Help("The torch Harry holds lights what is near it (on top of the game's own glow) and things between\n"
         "it and a surface cast shadows, flickering with the flame. Uses the depth buffer like the AO.");
    if (g_cfg.torchLight) {
        ImGui::SetNextItemWidth(160 * g_scale);
        ImGui::SliderFloat("Torch brightness", &g_cfg.torchStrength, 0.0f, 2.0f, "%.2f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160 * g_scale);
        ImGui::SliderFloat("Torch shadows", &g_cfg.torchShadow, 0.0f, 1.0f, "%.2f");
        ImGui::SetNextItemWidth(160 * g_scale);
        ImGui::SliderFloat("Torch reach", &g_cfg.torchRadius, 6.0f, 40.0f, "%.0f");
    }
    if (ImGui::Checkbox("Ambient occlusion (SSAO)", &g_cfg.ao)) ssao::Refresh();
    Help("Contact shadows where surfaces meet: corners, under plants, around Harry. Computed from the depth buffer; "
         "with MSAA on, the depth is resolved into a readable copy (or, where the driver cannot, opaque geometry is "
         "drawn a second time, depth only, which costs more in wide views).");
    char st[160];
    snprintf(st, sizeof(st), "Status: %s", ssao::Status());
    ImGui::TextDisabled("%s", st);
    static const char* awItems[] = {"Use SMAA instead (fast)", "Keep MSAA (depth copy, slower)"};
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::Combo("AO with MSAA", &g_cfg.aoWithMsaa, awItems, 2);
    RESTART(aoWithMsaa);
    Help("AO reads the depth buffer. With MSAA that needs the driver's depth resolve (AMD, DXVK); without it (NVIDIA,\n"
         "Intel on native Direct3D 9) the whole scene has to be drawn a second time each frame, which can cost a third of\n"
         "the frame rate. 'Use SMAA instead' turns MSAA off only in that case while AO is on, and smooths edges with SMAA.");
    static const char* aqItems[] = {"Low (6 samples)", "Medium (8 samples)", "High (12 samples)"};
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::Combo("AO quality", &g_cfg.aoQuality, aqItems, 3);
    Help("Samples per pixel of the occlusion pass. Lower is faster; the blur hides most of the difference.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("AO strength", &g_cfg.aoStrength, 0.0f, 2.0f, "%.2f");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("AO radius", &g_cfg.aoRadius, 0.3f, 5.0f, "%.2f");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("AO distance", &g_cfg.aoDistance, 20.0f, 300.0f, "%.0f units");
    Help("AO fades out by this distance and pixels beyond it skip the occlusion pass entirely (faster in wide views).\n"
         "Harry is about 6 units tall. Note the bigger cost with MSAA is the depth copy (see 'AO with MSAA').");
    ImGui::Checkbox("Animation lighting fix", &g_cfg.iceBlockLit);
    Help("During some of his animations the game replaces Harry's lighting with one flat colour: frozen in ice (blue,\n"
         "the ice block too), the electric shock (cyan) and poison (green). He then shows as a single saturated shape\n"
         "with no shading. On, the level's own light is kept under a tint of that colour, so his body (and the ice\n"
         "block's faces) still shade. The red flash when he is hurt is left as it is. Applies live.");
    TriState("Detailed shadows", &g_cfg.shadows);
    RESTART(shadows);
    static const char* shItems[] = {"Original (64)", "256", "512", "1024", "2048"};
    static const int shVals[] = {0, 256, 512, 1024, 2048};
    int sh = 0;
    for (int i = 0; i < 5; ++i)
        if (g_cfg.shadowResolution == shVals[i]) sh = i;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::Combo("Character shadow resolution", &sh, shItems, 5)) g_cfg.shadowResolution = shVals[sh];
    RESTART(shadowResolution);
    Help("With Detailed shadows on, characters cast a shadow drawn into a small texture (64x64 originally, "
         "hence the soft blob). Higher values make it sharper.");
    ImGui::SeparatorText("Post-processing");
    if (ImGui::Checkbox("Bloom", &g_cfg.bloom)) ssao::Refresh();
    Help("A soft glow around bright areas (sky, water highlights, fire). Strength per map: Post FX tab.");
    if (ImGui::Checkbox("Colour grading", &g_cfg.colorGrading)) ssao::Refresh();
    Help("Contrast, saturation, colour balance and vignette, tunable per map in the Post FX tab.");
    if (ImGui::Checkbox("Sun shafts", &g_cfg.sunShafts)) ssao::Refresh();
    Help("Light shafts streaming from the sky around the sun (through the canopy, past cliffs). "
         "The sun's position is set per map in the Post FX tab.");
    if (ImGui::Checkbox("Sharpening", &g_cfg.sharpen)) ssao::Refresh();
    Help("Contrast-adaptive sharpening (after AMD's CAS): crisper textures without halos.");
    if (g_cfg.sharpen) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(140 * g_scale);
        ImGui::SliderFloat("##sharp", &g_cfg.sharpenStrength, 0.0f, 1.0f, "%.2f");
    }
    if (ImGui::Checkbox("Depth of field in cutscenes", &g_cfg.dof)) ssao::Refresh();
    Help("Blurs what is far in front of or behind the subject during cutscenes (focus on the centre of the picture).");
    ImGui::SeparatorText("Water");
    TriState("Hi-res water", &g_cfg.hiResWater);
    RESTART(hiResWater);
    ImGui::Checkbox("Fix hi-res water effects", &g_cfg.waterFix);
    RESTART(waterFix);
    Help("Hi-res water skips the original water's flowing textures and moving ripples (currents, some\n"
         "creature effects). With this on they come back on the hi-res surface: the current's texture\n"
         "scrolls in its shader, under the reflection, and moving ripples are drawn into the wave simulation\n"
         "as round splashes (the game's own were square pits: the dark squares on the water).");
    if (g_cfg.waterFix) {
        ImGui::SetNextItemWidth(160 * g_scale);
        ImGui::SliderFloat("Water splash size", &g_cfg.waterSplash, 0.0f, 4.0f, g_cfg.waterSplash > 0 ? "%.1f units" : "game's (square)");
        RESTART(waterSplash);
        Help("How wide a splash (a ripple, the raft's bow wave, Harry's wake, the eels) is on hi-res water, in world\n"
             "units; at least 12 cells of the wave grid so it stays round. 0 = the game's own: a blank square pit.");
    }
    ImGui::Checkbox("Improved water shader", &g_cfg.waterShader);
    Help("Hi-res water with a sun glint on the waves and a more physical reflection falloff.");
    RESTART(waterShader);
    if (g_cfg.waterShader) {
        ImGui::SetNextItemWidth(160 * g_scale);
        ImGui::SliderFloat("Sun glint on water", &g_cfg.waterGlint, 0.0f, 1.0f, g_cfg.waterGlint > 0 ? "%.2f" : "off");
        RESTART(waterGlint);
    }
    {
        static const char* wd[] = {"Original", "2x", "4x (experimental)", "8x (experimental)"};
        int i = g_cfg.waterDetail >= 8 ? 3 : g_cfg.waterDetail >= 4 ? 2 : g_cfg.waterDetail >= 2 ? 1 : 0;
        ImGui::SetNextItemWidth(220 * g_scale);
        if (ImGui::Combo("Water wave detail", &i, wd, 4)) g_cfg.waterDetail = 1 << i;
        RESTART(waterDetail);
        Help("Hi-res water simulates waves on a grid sized from each water patch (64 to 512 cells). 2x makes the\n"
             "grid twice as fine (up to 1024), 4x and 8x four and eight times (up to 2048): smaller ripples and more\n"
             "triangles, at a growing GPU cost.");
    }
    static const char* wrItems[] = {"Original (512)", "256", "512", "1024 (2x)", "2048 (4x)", "4096 (8x)"};
    static const int wrVals[] = {0, 256, 512, 1024, 2048, 4096};
    int wr = 0;
    for (int i = 0; i < 6; ++i)
        if (g_cfg.waterReflectionSize == wrVals[i]) wr = i;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::Combo("Water reflection resolution", &wr, wrItems, 6)) g_cfg.waterReflectionSize = wrVals[wr];
    RESTART(waterReflectionSize);
    Help("With hi-res water, the scene is mirrored into a texture that the water surface reflects: 512x512 originally,\n"
         "which is why the reflected edges are blocky at high resolutions. It is drawn a second time, so higher sizes\n"
         "cost some speed. 2048 or more keeps the edges sharp at 1080p and above.");
    {
        static const char* items[] = {"Every surface, every frame (as up to 0.52)", "Balanced (default)", "Fast (one a frame)"};
        ImGui::SetNextItemWidth(260 * g_scale);
        ImGui::Combo("Water reflections", &g_cfg.waterReflections, items, 3);
        Help("Each water surface (a pond, each piece of a river) draws the whole scene a second time for its reflection.\n"
             "Every surface: all of them, every frame, whether the water is on screen or not.\n"
             "Balanced: only water the game is drawing on screen is redrawn, and water at the same height shares one\n"
             "reflection (drawn once, copied).\n"
             "Fast: as Balanced, and only one reflection is drawn a frame; the others take turns and lag a little behind.\n"
             "Applies at once.\n"
             "(0.60: these replace Skip hidden and distant reflections, Share reflections and Water reflection updates.)");
    }
    {
        static const char* items[] = {"Original (64)", "256", "512", "1024"};
        static const int vals[] = {64, 256, 512, 1024};
        int ti = 3;  // 0 = the default, 1024
        for (int i = 0; i < 4; ++i)
            if (g_cfg.waterTextureSize == vals[i]) ti = i;
        ImGui::SetNextItemWidth(220 * g_scale);
        if (ImGui::Combo("Water texture layer", &ti, items, 4)) g_cfg.waterTextureSize = vals[ti];
        RESTART(waterTextureSize);
        Help("Hi-res water tiles the water's own textures into a small texture of its own (the game's: 64x64). Bigger is\n"
             "sharper; 1024 by default.\n"
             "Up to 0.41 a bigger one showed dark squares repeating across the water while the HUD was out: the HUD's\n"
             "own resizing caught the layer's first tile, drawn where the hearts sit. Fixed in 0.42.");
        ImGui::SetNextItemWidth(220 * g_scale);
        ImGui::SliderFloat("Water clarity", &g_cfg.waterClarity, 0.0f, 0.9f, g_cfg.waterClarity <= 0.001f ? "opaque" : "%.2f");
        Help("How see-through the hi-res water is looking down: the riverbed, fish, eels and the raft's wake under the\n"
             "surface show through it. At a glancing angle it stays a mirror. 0 = opaque, as the game drew it. Applies live.");
        if (g_cfg.waterClarity > 0.001f) {
            ImGui::SetNextItemWidth(220 * g_scale);
            ImGui::SliderFloat("Waves on clear water", &g_cfg.waterWaveStrength, 0.0f, 1.0f, g_cfg.waterWaveStrength <= 0.001f ? "off" : "%.2f");
            Help("Where the surface is stirred (waves, wakes, splashes, Harry wading) the water turns more opaque again, so\n"
                 "the waves show on see-through water; the water's constant small ripples don't count. Applies live.");
            ImGui::Checkbox("Effects under the water show through it", &g_cfg.waterShowUnder);
            Help("The see-through water writes no depth, so the effects drawn after it under the surface (the eels', the\n"
                 "raft's wake, splashes) are no longer hidden behind it.");
            ImGui::Checkbox("Soft, uneven shoreline", &g_cfg.waterShore);
            Help("Where the flat water meets the bank it used to end in a hard straight line. On, it fades out as it gets\n"
                 "shallow (from the depth of what is under each pixel), along an edge the water's texture and waves push in\n"
                 "and out, with a faint foam line. Needs a readable depth (MSAA through the Vulkan renderer, or MSAA off with\n"
                 "'Effects under the water show through it'). Applies live.");
            if (g_cfg.waterShore) {
                ImGui::SetNextItemWidth(220 * g_scale);
                ImGui::SliderFloat("Shore fade depth", &g_cfg.waterShoreWidth, 0.2f, 4.0f, "%.1f units");
                ImGui::SetNextItemWidth(220 * g_scale);
                ImGui::SliderFloat("Shore foam", &g_cfg.waterShoreFoam, 0.0f, 1.0f, g_cfg.waterShoreFoam <= 0.001f ? "off" : "%.2f");
            }
        }
        ImGui::Checkbox("Harry stirs the water", &g_cfg.waterLimbs);
        Help("His hands make ripples on hi-res water where they hit it at speed (a punch, waving them), and his feet\n"
             "in a kick (walking, the game's own splashes are kept).");
        ImGui::Checkbox("Soft mud edges", &g_cfg.mudShore);
        Help("The game's mud and quicksand ended in a hard straight line where their flat surface meets the ground. On,\n"
             "they fade into the ground where they get shallow (from the depth of what is under them), the ground along\n"
             "the edge darker and wet, the mud darker towards its rim. Needs MSAA with the depth resolve (the Vulkan\n"
             "renderer). Applies live.");
        if (g_cfg.mudShore) {
            ImGui::SetNextItemWidth(220 * g_scale);
            ImGui::SliderFloat("Mud fade depth", &g_cfg.mudShoreWidth, 0.2f, 4.0f, "%.1f units");
            ImGui::SetNextItemWidth(220 * g_scale);
            ImGui::SliderFloat("Wet ground at the edge", &g_cfg.mudShoreDark, 0.0f, 1.0f, "%.2f");
        }
        ImGui::Checkbox("Harry gets wet", &g_cfg.wetHarry);
        Help("After swimming, water drips off Harry (the drops ripple the water they fall into) and he looks wet, darker,\n"
             "drying off over the time below. Applies live.");
        if (g_cfg.wetHarry) {
            ImGui::SetNextItemWidth(220 * g_scale);
            ImGui::SliderFloat("Drying time", &g_cfg.wetDryTime, 5.0f, 120.0f, "%.0f s");
            ImGui::SetNextItemWidth(220 * g_scale);
            ImGui::SliderFloat("Drying time by the torch", &g_cfg.wetTorchDryTime, 1.0f, 60.0f, "%.0f s");
            Help("While Harry holds the torch out he dries this fast instead (from how wet he is at that moment).");
            ImGui::SetNextItemWidth(220 * g_scale);
            ImGui::SliderFloat("Wet look", &g_cfg.wetSkin, 0.0f, 2.0f, g_cfg.wetSkin <= 0.001f ? "off" : "%.2f");
            Help("How wet Harry looks: his outfit darker and deeper, his skin (told apart by its colour) with a sheen\n"
                 "where the light falls on it.");
            static const char* dropItems[] = {"Expanded Edition (bead)", "The game's droplet"};
            ImGui::SetNextItemWidth(220 * g_scale);
            ImGui::Combo("Drop style", &g_cfg.wetDropStyle, dropItems, 2);
            Help("The drops falling off Harry: a clear bead drawn by the Expanded Edition, or the game's own water droplet\n"
                 "(read from its textures, as its art draws water), landing in the game's rain splash on the ground.");
        }
        ImGui::Checkbox("Underwater look", &g_cfg.underwaterLook);
        Help("With the camera under the water (swimming, diving), the picture turns blue-green and murky: colours\n"
             "dimmed, the far blurred, a heavier vignette, as the game's own underwater areas look. Eases in and out.");
        static const char* mixItems[] = {"Off (default)", "Wave-pushed (0.43, blue on NVIDIA)", "Two scales (0.50, blue on NVIDIA)", "Two scales (works on NVIDIA)"};
        ImGui::SetNextItemWidth(260 * g_scale);
        ImGui::Combo("Less repetitive water", &g_cfg.waterLayerMix, mixItems, 4);
        RESTART(waterLayerMix);
        Help("The layer is read twice, the second time larger and shifted, so its tiles don't line up across the water.\n"
             "Two scales (works on NVIDIA, 0.52) gets both reads' coordinates from the vertex shader. The 0.43 and 0.50 versions\n"
             "worked them out in the pixel shader (a dependent texture read), which NVIDIA with the Vulkan renderer drew\n"
             "solid blue; they stay here for comparison.");
    }
    ImGui::SeparatorText("Scenery");
    TriState("Fog##opt", &g_cfg.fog);
    RESTART(fog);
    Help("Hidden in the launcher.");
    TriState("Particles", &g_cfg.particles);
    RESTART(particles);
    Help("Hidden in the launcher.");
    TriState("High quality models", &g_cfg.hqModels);
    RESTART(hqModels);
    Help("Hidden in the launcher.");
    ImGui::SeparatorText("Natural motion");
    ImGui::Checkbox("Harry looks where the camera looks", &g_cfg.headLook);
    Help("Harry turns his head and neck toward the camera's direction (up to 70 degrees, less while\n"
         "running or jumping) and tilts it up and down with the view. Cutscenes, climbing, swimming and\n"
         "attacks keep the animation's own head. Applies live.");
    if (g_cfg.headLook) {
        ImGui::SetNextItemWidth(220 * g_scale);
        ImGui::SliderFloat("Head turn", &g_cfg.headLookStrength, 0.0f, 1.0f, "%.2f");
    }

    ImGui::SeparatorText("Character physics (experimental)");
    ImGui::Checkbox("Jiggle bones (hair, backpack flap, sling)", &g_cfg.jiggle);
    Help("Adds spring motion to bones the game only animates by hand. Applies live.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Sway strength", &g_cfg.jiggleStrength, 0.0f, 3.0f, "%.2f");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Spring stiffness", &g_cfg.jiggleStiffness, 10.0f, 200.0f, "%.0f");
    Help("Higher: snappier, quicker to settle. Lower: looser, slower sway.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Spring damping", &g_cfg.jiggleDamping, 0.5f, 20.0f, "%.1f");
    Help("Higher: less bouncing.");
    if (g_host == Host::Game) {
        ImGui::Checkbox("Show the springs on screen", &g_cfg.jiggleView);
        Help("A pink line from each jiggling bone to its simulated point, live (also with the menu closed).");
    }
    ImGui::Checkbox("Soft-body chest (female models)", &g_cfg.chestJiggle);
    Help("For models without chest bones (Nicole via the cheat): the chest vertices follow a spring.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Chest strength", &g_cfg.chestStrength, 0.0f, 3.0f, "%.2f");
    ImGui::Checkbox("Soft-body glutes (female models)", &g_cfg.gluteJiggle);
    Help("The same spring on the hips/glutes, following the pelvis bone.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Glute strength", &g_cfg.gluteStrength, 0.0f, 3.0f, "%.2f");
    ImGui::Checkbox("Soft-body thighs (female models)", &g_cfg.thighJiggle);
    Help("A subtle settle on landings and footsteps; each thigh follows its own bone.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Thigh strength", &g_cfg.thighStrength, 0.0f, 3.0f, "%.2f");
    ImGui::Checkbox("Soft-body belly (female models)", &g_cfg.bellyJiggle);
    Help("A subtle spring on the belly, following the lower spine.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Belly strength", &g_cfg.bellyStrength, 0.0f, 3.0f, "%.2f");
    ImGui::SeparatorText("Texture packs");
    ImGui::TextWrapped("Replacement textures (DDS or PNG named after a dumped texture's hash, any size) load "
                       "with the other mods: textures\\replace and each mod pack's textures folder.");
    ImGui::Checkbox("Load replacements in the background", &g_cfg.texBackground);
    Help("Replacements are read while you play instead of during the loading screen: levels load as fast as\n"
         "without them, and each replacement appears a moment after its level does. Off: all of them are in\n"
         "place when the level starts.");
    RESTART(texBackground);
    ImGui::Checkbox("Compress PNG replacements (DXT)", &g_cfg.texCompress);
    RESTART(texCompress);
    Help("PNGs are converted to DXT1/DXT5 when loaded: 4-8x less memory, needed for large upscaled packs.");
    ImGui::Checkbox("Dump textures (textures\\dump)", &g_cfg.texDump);
    RESTART(texDump);
    Help("Writes each texture the game loads as a .dds, once. For making texture packs; a full play-through "
         "is a few hundred MB.");

    if (g_host != Host::Game) return;
    const GameSettings& s = Settings();
    ImGui::TextDisabled("Running with: shadows %d, water %d, fog %d, particles %d, HQ models %d, clip %d (%u)",
                        s.qualityShadows, s.hiResWater, s.fog, s.particles, s.hqModels, s.distanceClip, s.distance);
}

void TabControls() {
    int n;
    const bindings::Action* acts = bindings::Actions(&n);
    ImGui::SeparatorText("Keys");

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
                // Pause: Esc stays (greyed: it can't change, the game pauses on Esc only and uses it as
                // Back in its menus); the secondary is any key of yours, which presses Esc for it
                ImGui::TextDisabled("%s", keys::Name(b.primary));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Esc always pauses: the game checks that one key (and uses it as Back in its menus).\n"
                                      "Put your own pause key in the second column.");
                ImGui::TableNextColumn();
                snprintf(id, sizeof(id), "s%d", a.slot);
                KeyButton(id, &b.secondary, a.label);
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

    ImGui::SeparatorText("Mouse");
    ImGui::Checkbox("Mouse look", &g_cfg.mouseCamera);
    Help("Moving the mouse turns the follow camera around Harry (left/right) and up/down.\nThe cursor is kept inside the window while playing.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Sensitivity", &g_cfg.mouseSens, 0.1f, 5.0f, "%.2f");
    ImGui::SameLine();
    ImGui::Checkbox("Invert X", &g_cfg.mouseInvertX);
    ImGui::SameLine();
    ImGui::Checkbox("Invert Y", &g_cfg.mouseInvertY);
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Vertical sensitivity", &g_cfg.mouseSensY, 0.25f, 2.0f, "%.2fx");
    Help("Up/down motion relative to left/right, for everything the mouse does (camera, Look, sling, steering).");
    ImGui::Checkbox("Mouse aims the sling", &g_cfg.slingMouse);
    Help("While aiming the sling (the shoulder view with the cross-hair) the mouse turns and raises the aim\n"
         "directly, like a shooter, and the mouse buttons work it without holding the item key: hold the\n"
         "left button to charge, let go to shoot. Throwing (TNT and other items) works the same way.");
    if (g_cfg.slingMouse) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160 * g_scale);
        ImGui::SliderFloat("Sling sensitivity", &g_cfg.slingSens, 0.2f, 3.0f, "%.2fx");
        ImGui::Checkbox("Walk while aiming the sling", &g_cfg.slingWalk);
        Help("The movement keys walk while you aim (the mouse aims): the sling walk the game cut, with its own\n"
             "animations, which are still in the files. Walls stop you, edges drop you. Off: the keys turn the aim.");
        if (g_cfg.slingWalk) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(140 * g_scale);
            ImGui::SliderFloat("speed##slingwalk", &g_cfg.slingWalkSpeed, 3.0f, 18.0f, "%.0f");
            ImGui::Checkbox("Walking legs while aiming", &g_cfg.slingWalkLegs);
            Help("Harry's own walk animation plays on his legs while he walks with the sling up, paced by his\n"
                 "speed (backwards when he backs up); the upper body keeps the aim. Off: he glides.");
        }
    }
    ImGui::Checkbox("Hold a button to use the mouse for Harry's hands", &g_cfg.grabSteer);
    Help("While the key is held the camera stays still and the mouse moves Harry's hands like the item (arrow) keys:\n"
         "reach and grab in the direction you move the mouse, let go to drop the hands. On the raft it paddles (up and\n"
         "down both arms, sideways to turn). 'Movement' instead moves Harry like the movement keys. The key does\n"
         "nothing else in game.");
    if (g_cfg.grabSteer) {
        ImGui::SameLine();
        KeyButton("steer", &g_cfg.steerKey, "Steer");
        ImGui::SameLine();
        static const char* targets[] = {"Hands", "Movement"};
        ImGui::SetNextItemWidth(120 * g_scale);
        ImGui::Combo("##steertarget", &g_cfg.steerTarget, targets, 2);
        if (g_cfg.steerTarget == 0) {
            ImGui::Checkbox("Camera turns while steering the hands", &g_cfg.steerCamera);
            Help("Off (default): the camera is locked while the key is held, so the hands get all of the mouse. On: the\n"
                 "camera turns with the same motion (reaching and grabbing can go astray as the view turns).");
        }
    }
    ImGui::Checkbox("Mouse aims in Look / sling mode", &g_cfg.mouseInLook);
    Help("While the Look button is held (first person, sling aiming) the mouse turns the view.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Camera hold after mouse look", &g_cfg.mouseHold, 0.0f, 30.0f, g_cfg.mouseHold <= 0 ? "until moved" : "%.1f s");
    Help("After you turn the camera (mouse or right stick) it stays there this long, then the game's\n"
         "automatic follow camera swings back behind Harry. 0 = it stays until you move it again.");
    ImGui::Checkbox("Free camera pitch", &g_cfg.cameraFreePitch);
    Help("The camera goes up to nearly overhead (the game limits it per level); down to the level's own\n"
         "lowest, where it is level with Harry (lower, it would go through the ground).");
    ImGui::Checkbox("Look up past the lowest point", &g_cfg.cameraLookUp);
    Help("Once the camera is down at its lowest (just above Harry's feet), keep moving the mouse / stick up\n"
         "and the view rises from where the camera is, as far as keeps Harry's head and chest in the picture;\n"
         "he looks up with it. The camera does not move or come closer, and the field of view does not change.\n"
         "Moving back down levels the view first.");

    ImGui::SeparatorText("Gamepad (Xbox / XInput)");
    ImGui::Checkbox("Use XInput controllers", &g_cfg.xinput);
    Help("Xbox-style pads are read directly: analog sticks, both triggers, right stick turns the camera.\n"
         "While one is connected the game's own DirectInput pad setup (Legacy gamepad table) is ignored.");
    if (g_host == Host::Game) {
        ImGui::SameLine();
        ImGui::TextColored(xpad::Connected() ? ImVec4(0.4f, 1, 0.4f, 1) : ImVec4(0.6f, 0.6f, 0.6f, 1),
                           xpad::Connected() ? "connected" : "no pad");
    }
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Stick deadzone", &g_cfg.padDeadzone, 0.05f, 0.5f, "%.2f");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Camera speed", &g_cfg.padCameraSpeed, 0.2f, 3.0f, "%.2f");
    ImGui::SameLine();
    ImGui::Checkbox("Invert X##pad", &g_cfg.padInvertX);
    ImGui::SameLine();
    ImGui::Checkbox("Invert Y##pad", &g_cfg.padInvertY);
    if (ImGui::TreeNode("Button mapping")) {
        if (ImGui::Button("Default mapping")) xpad::DefaultMap();
        if (ImGui::BeginTable("padmap", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
            for (int r = 0; r < xpad::kButtons / 2; ++r) {
                ImGui::TableNextRow();
                for (int c = 0; c < 2; ++c) {
                    const int b = r + c * xpad::kButtons / 2;
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(xpad::ButtonName(b));
                    ImGui::TableNextColumn();
                    char id[16];
                    snprintf(id, sizeof(id), "##xb%d", b);
                    ImGui::SetNextItemWidth(130 * g_scale);
                    if (ImGui::BeginCombo(id, xpad::ActionName(xpad::g_map[b]))) {
                        for (int a = 0; a < xpad::kActions; ++a)
                            if (ImGui::Selectable(xpad::ActionName(a), xpad::g_map[b] == a)) xpad::g_map[b] = a;
                        ImGui::EndCombo();
                    }
                }
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    }

    ImGui::SeparatorText("Walk");
    ImGui::Text("Walk key");
    ImGui::SameLine(140 * g_scale);
    KeyButton("walk", &g_cfg.walkKey, "Walk");
    ImGui::SameLine();
    static const char* walkModes[] = {"Toggle", "Hold"};
    ImGui::SetNextItemWidth(100 * g_scale);
    ImGui::Combo("##walkmode", &g_cfg.walkMode, walkModes, 2);
    if (g_host == Host::Game) {
    ImGui::SameLine();
    ImGui::TextColored(input::Walking() ? ImVec4(0.4f, 1, 0.4f, 1) : ImVec4(0.6f, 0.6f, 0.6f, 1),
                       input::Walking() ? "walking" : "running");
    }
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Walk speed", &g_cfg.walkSpeed, 0.15f, 0.9f, "%.2f");
    Help("Stick deflection used while walking (1.0 = full run).");

    ImGui::SeparatorText("Movement speed and camera zoom");
    ImGui::Checkbox("Speed control keys", &g_cfg.speedWheel);
    Help("Like the old Splinter Cell games: one key (or wheel direction) makes Harry move faster, the other\n"
         "slower (20% to 100%). The movement keys then move him at that speed; a note shows the level.\n"
         "Press both keys together for full speed again (keyboard keys; the wheel cannot do both).");
    if (g_cfg.speedWheel) {
        ImGui::Text("Faster");
        ImGui::SameLine(140 * g_scale);
        KeyButton("speedup", &g_cfg.speedUpKey, "Faster");
        ImGui::SameLine();
        ImGui::Text("Slower");
        ImGui::SameLine();
        KeyButton("speeddown", &g_cfg.speedDownKey, "Slower");
        bool clash = false;
        for (int s = 0; s < bindings::kSlots; ++s)
            for (uint8_t k : {bindings::g_binds[s].primary, bindings::g_binds[s].secondary})
                clash |= k && (k == g_cfg.speedUpKey || k == g_cfg.speedDownKey);
        clash |= g_cfg.speedUpKey && (g_cfg.speedUpKey == g_cfg.zoomInKey || g_cfg.speedUpKey == g_cfg.zoomOutKey);
        clash |= g_cfg.speedDownKey && (g_cfg.speedDownKey == g_cfg.zoomInKey || g_cfg.speedDownKey == g_cfg.zoomOutKey);
        if (clash)
            ImGui::TextColored(ImVec4(0.75f, 0.25f, 0.1f, 1),
                               "A speed key is also bound to an action or to zoom: speed control takes it over.");
        ImGui::SetNextItemWidth(220 * g_scale);
        ImGui::SliderFloat("Step per press", &g_cfg.speedWheelStep, 0.05f, 0.25f, "%.2f");
        if (g_host == Host::Game) {
            ImGui::SameLine();
            ImGui::Text("now %.0f%%", input::SpeedLevel() * 100.0f);
        }
    }
    ImGui::Text("Zoom in");
    ImGui::SameLine(140 * g_scale);
    KeyButton("zoomin", &g_cfg.zoomInKey, "Zoom in");
    ImGui::SameLine();
    ImGui::Text("Zoom out");
    ImGui::SameLine();
    KeyButton("zoomout", &g_cfg.zoomOutKey, "Zoom out");
    Help("Moves the camera closer / farther (0.5x to 2.5x of the game's distance). Press both keys together\n"
         "to go back to 1.0x. Same setting as Gameplay > Camera distance.");
    static const char* zsItems[] = {"Smooth (hold)", "Steps of 0.10x", "Steps of 0.25x", "Steps of 0.50x"};
    static const float zsVals[] = {0.0f, 0.1f, 0.25f, 0.5f};
    int zs = 0;
    for (int i = 0; i < 4; ++i)
        if (std::fabs(g_cfg.zoomStep - zsVals[i]) < 0.001f) zs = i;
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::Combo("Zoom steps", &zs, zsItems, 4)) g_cfg.zoomStep = zsVals[zs];
    Help("Smooth: the camera moves while the key is held (a wheel notch is a 12% step).\n"
         "Steps: each press (or wheel notch) moves it by that much; holding a key repeats.");

    ImGui::SeparatorText("Special moves");
    ImGui::Text("Breakdance strike");
    ImGui::SameLine(160 * g_scale);
    KeyButton("breakdance", &g_cfg.breakdanceKey, "Breakdance strike");
    ImGui::SameLine();
    ImGui::Text("Rising kick");
    ImGui::SameLine();
    KeyButton("risingkick", &g_cfg.risingKickKey, "Rising kick");
    Help("One key for each heroic move the game does as a combination: the breakdance strike is Crouch + Run\n"
         "(crouch, then the heroic button), the rising kick is a charged Strike + Jump. The key crouches or\n"
         "charges, waits for Harry, then adds the second button. Both need the heroic from the shaman.");

    ImGui::Text("Heroic dive");
    ImGui::SameLine(160 * g_scale);
    KeyButton("herodive", &g_cfg.heroicDiveKey, "Heroic dive");
    Help("The heroic dive on one key, from standing or running, without sprinting. Otherwise the dive is the\n"
         "game's own: Jump while sprinting (the Super Run). Jumping while just running is a plain jump.\n"
         "Needs the heroic from the shaman.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Hold Jump for the heroic dive", &g_cfg.heroicHold, 0.0f, 0.6f, g_cfg.heroicHold > 0 ? "%.2f s" : "off");
    Help("While sprinting, hold Jump this long and the jump turns into the heroic dive (the leap the game does\n"
         "with Run + Jump); a tap stays a plain jump. Needs the heroic from the shaman. 0 = off.");

    ImGui::SeparatorText("Vines");
    ImGui::Checkbox("Climb vines with a key held", &g_cfg.ropeKeys);
    Help("Vines are climbed with Harry's hands (the item keys / right stick). Holding the climb key, the up / down\n"
         "keys climb instead: up and down the vine, and on a swinging vine it stops the swing first. The game\n"
         "doesn't see the climb key's own action while Harry is on a vine (Ctrl doesn't crouch there).\n"
         "Climb key \"none\": the up / down keys always climb on a hanging vine.");
    if (g_cfg.ropeKeys) {
        ImGui::Text("Climb key");
        ImGui::SameLine(140 * g_scale);
        KeyButton("ropemod", &g_cfg.ropeModKey, "Climb key");
        ImGui::SameLine();
        ImGui::Text("Up");
        ImGui::SameLine();
        KeyButton("ropeup", &g_cfg.ropeUpKey, "Climb up");
        ImGui::SameLine();
        ImGui::Text("Down");
        ImGui::SameLine();
        KeyButton("ropedown", &g_cfg.ropeDownKey, "Climb down");
    }

    ImGui::SeparatorText("Items with the mouse");
    ImGui::Checkbox("Hold a key: mouse buttons use the item", &g_cfg.itemMouse);
    Help("While the key is held, a mouse button works Harry's hands like an item key: hold it to aim, let go to\n"
         "throw (dynamite), drink from the canteen, swing the torch... Without the key the buttons do their usual job.");
    if (g_cfg.itemMouse) {
        ImGui::SameLine();
        KeyButton("itemmod", &g_cfg.itemMouseKey, "Item modifier");
        static const char* dirs[] = {"nothing", "hands up (use / throw)", "hands down", "hands left", "hands right", "hands in a circle (spin)"};
        static const char* btns[] = {"Left button", "Right button", "Middle button", "Button 4", "Button 5"};
        for (int i = 0; i < 5; ++i) {
            ImGui::SetNextItemWidth(220 * g_scale);
            char id[32];
            snprintf(id, sizeof(id), "%s##im%d", btns[i], i);
            ImGui::Combo(id, &g_cfg.itemMouseDir[i], dirs, 6);
        }
    }

    ImGui::SeparatorText("Item wheel");
    ImGui::Checkbox("Toggle Item + these keys pick items", &g_cfg.itemWheelKeys);
    Help("While Toggle Item (Tab) is held, these keys are the item directions, like the arrow keys:\n"
         "tap one to take out the item in that slot, hold it half a second to open the item wheel\n"
         "(\"Map which item to...\"), then move with them and confirm with Jump. Harry does not walk\n"
         "with them while Toggle Item is held.");
    {
        static const char* kDir[4] = {"Up", "Down", "Left", "Right"};
        for (int i = 0; i < 4; ++i) {
            char id[16];
            snprintf(id, sizeof(id), "iw%d", i);
            if (i) ImGui::SameLine();
            ImGui::TextUnformatted(kDir[i]);
            ImGui::SameLine();
            KeyButton(id, &g_cfg.itemWheelKey[i], "Item wheel");
        }
    }

    ImGui::SeparatorText("Quick items");
    ImGui::Checkbox("Number keys select items", &g_cfg.quickItems);
    Help("Each key presses Toggle Item + a direction for you (1 = up, 2 = right, 3 = down, 4 = left).");
    for (int i = 0; i < 4; ++i) {
        char id[16];
        snprintf(id, sizeof(id), "qi%d", i);
        if (i) ImGui::SameLine();
        KeyButton(id, &g_cfg.quickItemKeys[i], "Quick item");
    }

    ImGui::SeparatorText("Menus and swimming");
    ImGui::Checkbox("Esc goes Back in the book menus", &g_cfg.escBack);
    Help("In the main menu and the pause book, Esc turns the page back (the game used the Run key, LShift).\n"
         "In the pause book the Run key then closes the book (the game's EXIT). The prompts at the bottom of\n"
         "the page show the keys as they are.");

    ImGui::Checkbox("Plane-like swimming (forward dives)", &g_cfg.swimInvert);
    Help("Under water the game steers like a plane: forward points Harry's nose down. Off (default), forward\n"
         "swims up and back swims down.");

    if (g_host == Host::Game && ImGui::CollapsingHeader("Input monitor")) {
        const auto& m = input::GetMonitor();
        ImGui::Text("buttons %08X   L(%+.2f %+.2f)  R(%+.2f %+.2f)  pad %s", m.buttons, m.lx, m.ly, m.rx, m.ry,
                    m.padPresent ? "yes" : "no");
        ImGui::TextDisabled("Tip: close the menu, hold a key, reopen: the bit is still shown from the last frame.");
        ImGui::TextDisabled("0x40 jump 0x10 crouch 0x80 strike 0x20 run 0x01 look 0x02 sneak 0x04/0x08 look L/R");
        ImGui::TextDisabled("0x200 toggle item 0x800 pause 0x100/0x400 unknown (please report what they do!)");
    }
}


// Large Address Aware: a flag in the game exe, not a setting in the ini (see core/laa.h)
void LargeAddressAware() {
    static int flag = -2;
    if (flag == -2) flag = laa::FileFlag(laa::GameExe());
    if (flag < 0) {
        ImGui::BeginDisabled();
        bool off = false;
        ImGui::Checkbox("Large Address Aware (4 GB of memory)", &off);
        ImGui::EndDisabled();
        Help("The game exe was not found or could not be read.");
        return;
    }
    bool on = flag == 1;
    if (ImGui::Checkbox("Large Address Aware (4 GB of memory)", &on)) {
        char err[256] = "";
        if (laa::Set(laa::GameExe(), on, err, sizeof(err))) {
            SetStatus(on ? "Large Address Aware is on: the game can use up to 4 GB from its next start."
                         : "Large Address Aware is off from the game's next start.");
        } else if (g_host == Host::Launcher && strstr(err, "access denied")) {
            // a protected install folder: do it in an elevated copy of the launcher
            char self[MAX_PATH];
            GetModuleFileNameA(nullptr, self, MAX_PATH);
            SHELLEXECUTEINFOA se = {};
            se.cbSize = sizeof(se);
            se.fMask = SEE_MASK_NOCLOSEPROCESS;
            se.lpVerb = "runas";
            se.lpFile = self;
            se.lpParameters = on ? "--set-laa=1" : "--set-laa=0";
            se.nShow = SW_HIDE;
            DWORD code = 1;
            if (ShellExecuteExA(&se) && se.hProcess) {
                WaitForSingleObject(se.hProcess, 30000);
                GetExitCodeProcess(se.hProcess, &code);
                CloseHandle(se.hProcess);
            }
            SetStatus(code == 0 ? "Large Address Aware changed (as administrator)." : "Could not change Large Address Aware (administrator rights refused).");
        } else {
            char msg[320];
            snprintf(msg, sizeof(msg), "Large Address Aware: %s", err);
            SetStatus(msg);
            LOG("laa: %s", err);
        }
        flag = laa::FileFlag(laa::GameExe());
    }
    char tip[700];
    snprintf(tip, sizeof(tip),
             "Lets the 32-bit game use up to 4 GB of memory on 64-bit Windows instead of 2 GB: more room for HD texture packs,\n"
             "big mods and the Expanded Edition's extras, fewer out-of-memory crashes. Sets a flag in the game's exe (the\n"
             "same as the popular \"4GB patch\"); a copy of the original is kept as \"%s.bak\". Takes effect the next time the\n"
             "game starts.%s",
             "PITFALL The Lost Expedition.exe",
             g_host == Host::Game ? (laa::Active() ? "\n\nRight now: on (this session can use 4 GB)." : "\n\nRight now: off (this session has 2 GB).") : "");
    Help(tip);
    if (g_host == Host::Game && on != laa::Active()) {
        ImGui::SameLine();
        ImGui::TextDisabled("(next start)");
    }
}

void TabAudio() {
    ImGui::SetNextItemWidth(220 * g_scale);
    if (ImGui::SliderInt("Master volume", &g_cfg.masterVolume, 0, 100, "%d%%")) audio::SetMasterVolume(g_cfg.masterVolume);
    Help("Everything the game plays: effects, music and movies (the game's own Options set the mix between them).\n"
         "It is the game's slider in the Windows volume mixer, so it applies on top of the system volume.");
    ImGui::Checkbox("Keep audio playing when the window loses focus", &g_cfg.backgroundAudio);
    RESTART(backgroundAudio);
    ImGui::SeparatorText("Sound");
    ImGui::Checkbox("Stereo sound effects", &g_cfg.stereoPan);
    Help("The game works out where each sound is (left or right of Harry and the camera), but the PC port\n"
         "mixed that down to the middle and turned side sounds down. On: they come from their side again.");
    ImGui::Checkbox("Sound mixer (needed for reverb and underwater)", &g_cfg.audioMixer);
    RESTART(audioMixer);
    Help("ptlefix mixes the game's sound effects itself (48 kHz) instead of handing each one to DirectSound.\n"
         "Music and movies stay DirectSound's. Turn off if effects misbehave.");
    ImGui::BeginDisabled(!g_cfg.audioMixer);
    ImGui::Checkbox("Environment reverb", &g_cfg.reverb);
    ImGui::SameLine();
    ImGui::Checkbox("Less reverb under the open sky", &g_cfg.reverbOpen);
    if (g_host == Host::Game && ssao::Openness() >= 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("(open now: %d%%)", static_cast<int>(ssao::Openness() * 100 + 0.5f));
    }
    Help("A room for every map, like the EAX games of the time: caves and temples ring, the jungle barely\n"
         "does. Distant sounds carry more reverb than near ones. [Reverb] <map>=<room> in ptlefix.ini overrides.");
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::SliderFloat("Reverb amount", &g_cfg.reverbLevel, 0.0f, 2.0f, "%.2fx");
    ImGui::Checkbox("Underwater muffle", &g_cfg.underwaterFilter);
    Help("While Harry dives, the world sounds muffled and boomy.");
    ImGui::Checkbox("Hi-res sound effects", &g_cfg.hiresSounds);
    Help("Effects in Game\\mods\\sounds (or a mod pack's sounds folder), named <hash>.wav, play instead of the game's\n"
         "own 16 kHz ADPCM copies, at their own quality. The launcher's Mods > Import puts upscaled effects there.");
    ImGui::EndDisabled();
    ImGui::Checkbox("Music muffled underwater", &g_cfg.underwaterMusic);
    Help("While Harry dives, the music goes through the same underwater filter as the effects (the game's own\n"
         "tracks and replacement music alike; works without the sound mixer too). Applies to music that\n"
         "starts after the change.");
    if (g_host == Host::Game && dsmix::Active()) {
        const char* m = dsmix::MapName();
        ImGui::TextDisabled("Now: %s%s%s%s, %d sounds at most at once so far", m[0] ? m : "menu", m[0] ? " - " : "", m[0] ? dsmix::EnvName() : "",
                            dsmix::IsUnderwater() ? " (underwater)" : "", dsmix::Peak());
        if (dsmix::HiResFound())
            ImGui::TextDisabled("Hi-res effects: %d found, %d in use, %.0f MB loaded", dsmix::HiResFound(), dsmix::HiResActive(), dsmix::HiResMB());
        if (g_cfg.devFeatures) {
            int& o = dsmix::Override();
            const char* cur = o < 0 ? "the map's" : dsmix::EnvNameAt(o);
            ImGui::SetNextItemWidth(220 * g_scale);
            if (ImGui::BeginCombo("Preview a reverb room", cur)) {
                if (ImGui::Selectable("the map's", o < 0)) o = -1;
                for (int i = 0; i < dsmix::EnvCount(); ++i)
                    if (ImGui::Selectable(dsmix::EnvNameAt(i), o == i)) o = i;
                ImGui::EndCombo();
            }
            Help("Debug: hear another room here. To keep one for this map, add  <map>=<room>  under [Reverb] in ptlefix.ini.");
        }
    }
}

void TabSystem() {
    ImGui::SeparatorText("Startup");
    ImGui::Checkbox("Skip the logo movies at startup", &g_cfg.skipIntros);
    Help("Aspyr, Activision, NVIDIA and Edge of Reality logos. The title screen and story movies still play.");
    RESTART(skipIntros);
    ImGui::Checkbox("Skip all intros: straight to the book menu", &g_cfg.skipToBook);
    Help("At startup the intro reel, the title movie and the \"Press ... to begin\" screen are passed by themselves\n"
         "(Esc pressed for you) and the game opens on the book menu.");
    {
        static const char* kTitles[] = {"The PC's own", "Xbox prototype (\"Pitfall Harry\")", "PlayStation demo (\"Pitfall Harry\", parrot)",
                                        "Wii version", "Your own picture"};
        ImGui::SetNextItemWidth(260 * g_scale);
        ImGui::Combo("Title screen", &g_cfg.titleScreen, kTitles, 5);
        Help("The \"Press ... to begin\" screen at startup:\n"
             "- Xbox prototype: the November 2003 build's intro reel, title movie and still, with the earlier \"Pitfall Harry\"\n"
             "  logo. Needs the prototype imported once (Launcher > Mods > From the Xbox prototype).\n"
             "- PlayStation demo: the same \"Pitfall Harry\" title with a parrot, left unused in the PC's own files.\n"
             "- Wii version: its title still (Launcher > Mods > From the Wii version imports it).\n"
             "- Your own picture: Game\\mods\\ports\\title_custom.png (any size; 2:1 fits best). title_custom.mp4 / .avi\n"
             "  and intro_custom.mp4 / .avi there replace the title movie and the intro reel too.");
        RESTART(titleScreen);
    }
    {
        static const char* kSplash[] = {"The PC's own", "Xbox prototype's title", "PlayStation demo's title", "Wii version's title", "Your own picture"};
        ImGui::SetNextItemWidth(260 * g_scale);
        ImGui::Combo("Splash at launch", &g_cfg.splash, kSplash, 5);
        Help("The picture shown while the game starts. Xbox and Wii need them imported (Launcher > Mods); your own picture:\n"
             "Game\\mods\\ports\\splash_custom.png.");
        RESTART(splash);
    }
    ImGui::Checkbox("\"Expanded Edition\" on the main menu", &g_cfg.branding);
    Help("Written onto the game's own main-menu book, in the game's own handwriting font.");
    RESTART(branding);
    ImGui::Checkbox("Skip the \"Load successful\" message", &g_cfg.skipLoadMessage);
    Help("Goes straight into the game after loading a save.");
    RESTART(skipLoadMessage);
    ImGui::SeparatorText("Window, menu and keys");
    ImGui::Checkbox("Desktop friendly (no Kbhook, Alt+Tab/Win keys work, taskbar stays)", &g_cfg.desktopFriendly);
    RESTART(desktopFriendly);
    ImGui::Checkbox("Alt+F4 quits", &g_cfg.altF4Quits);
    Help("Uses the game's own quit path. Progress is only kept at the game's save points.");
    ImGui::Checkbox("Pause when the window loses focus", &g_cfg.pauseOnFocusLoss);
    Help("Presses Esc for you on Alt+Tab. (The original game simply quit when it lost focus.)");
    static const char* styles[] = {"Journal (game look)", "Dark"};
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::Combo("Menu style", &g_cfg.menuTheme, styles, 2);
    ImGui::Text("In-game menu key");
    ImGui::SameLine(160 * g_scale);
    KeyButton("menukey", &g_cfg.menuKey, "Menu");
    ImGui::Text("Screenshot key");
    ImGui::SameLine(160 * g_scale);
    KeyButton("shotkey", &g_cfg.screenshotKey, "Screenshot");
    Help("Saves the picture as a PNG in Game\\screenshots (without this menu, the FPS counter or notes).");
    ImGui::Text("Hide HUD key");
    ImGui::SameLine(160 * g_scale);
    KeyButton("hidehud", &g_cfg.hideHudKey, "Hide HUD");
    Help("Hides / shows the HUD (hearts, items, prompts and hint boxes) for clean pictures. Menus still show.");
    ImGui::SeparatorText("Cutscenes");
    {
        const char* cut[] = {"Play them", "Skip in-engine cutscenes", "Skip cutscenes and story movies"};
        ImGui::SetNextItemWidth(260 * g_scale);
        ImGui::Combo("Cutscenes", &g_cfg.skipCutscenes, cut, 3);
        Help("Skip uses the game's own cutscene skip (the scene jumps to its end, its script still runs).\n"
             "Applies live. The skip key below skips the one playing whatever this is set to.");
        ImGui::Text("Skip cutscene key");
        ImGui::SameLine(160 * g_scale);
        KeyButton("skipkey", &g_cfg.skipCutsceneKey, "Skip");
    }
    ImGui::SeparatorText("Mods");
    ImGui::Checkbox("Load mods", &g_cfg.mods);
    Help("Everything in Game\\mods, Game\\textures\\replace and the mod packs: replaced data files,\n"
         "resources, music, movies, voices, sound effects and textures. Untick it to play the original\n"
         "game; single packs are switched on and off in the launcher's Mods tab.");
    RESTART(mods);
    ImGui::SeparatorText("Memory, logs and developer tools");
    LargeAddressAware();
    ImGui::Checkbox("Write ptlefix.log", &g_cfg.log);
    RESTART(log);
    ImGui::Checkbox("Diagnostic trace (ptlefix_trace.log)", &g_cfg.debugTrace);
    Help("Records what the game and the mod do while you play: frame rate, Harry's states and animations, map loads,\n"
         "cutscenes, controller input, what the graphics effects did, Direct3D hook health. Send it together with\n"
         "ptlefix.log when reporting a problem. Starts and stops right away; a few MB per hour of play.");
    ImGui::Checkbox("Verbose debug log (ptlefix_verbose.log)", &g_cfg.verbose);
    Help("Everything the mod sees the game do: level loads and their times, each resource read from the archives,\n"
         "textures and their replacements, sound buffers, movies, Harry's state changes, the script natives the\n"
         "levels call (counted), and the engine's own messages. For troubleshooting and for finding what to\n"
         "decompile next. Grows quickly (tens of MB per hour).");
    RESTART(verbose);
    if (g_host == Host::Launcher) {
        ImGui::Checkbox("Debug and cheat features", &g_cfg.devFeatures);
        Help("Unlocks the Cheats tab, noclip and the other developer keys, the object editor and the command file.\n"
             "They can break a save game (objects moved, flags set), so they are off unless turned on here.");
    } else if (!g_cfg.devFeatures) {
        ImGui::TextDisabled("Cheats and developer tools are locked (launcher > System > Debug and cheat features).");
    }
    ImGui::Separator();
    ImGui::TextDisabled("Settings file: %s", ConfigPath());
}

void TabAbout() {
    ImGui::Text("Pitfall: The Lost Expedition - Expanded Edition %s", PTLEFIX_VERSION);
    ImGui::TextWrapped(
        "Fixes, graphics, controls and gameplay additions for the PC port of Pitfall: The Lost Expedition, built on "
        "ptlefix and the ptle-pc decompilation project. Unofficial fan project, not affiliated with Activision or Aspyr.");
    ImGui::Spacing();
    ImGui::TextWrapped(g_host == Host::Game
                           ? "Everything here is also in the launcher (PTLE Launcher.exe), which additionally edits the original launcher's "
                             "settings (Legacy tab)."
                           : "Every setting except the Legacy tab is also available in game: press the menu key (F1 by "
                             "default). The game can be started from here or directly from its exe.");
    ImGui::Spacing();
    ImGui::TextDisabled("UI: Dear ImGui %s (MIT)", IMGUI_VERSION);
}


}  // namespace

void DrawTabs(float footer) {
    // 0.52: sorted by what they are about: the screen, the HUD and texts on it, the picture, input, sound, the rest
    std::vector<Tab> tabs = {{"Display", TabDisplay}, {"HUD", TabHud},     {"Graphics", TabGraphics},
                             {"Controls", TabControls}, {"Audio", TabAudio}, {"System", TabSystem}};
    if (g_host == Host::Game) tabs.insert(tabs.begin() + 3, {"Post FX", postfx::DrawDebugTab});
    for (const Tab& t : g_extraTabs)
        if (std::find(g_hiddenTabs.begin(), g_hiddenTabs.end(), std::string(t.name)) == g_hiddenTabs.end()) tabs.push_back(t);
    tabs.push_back({"About", TabAbout});
    if (ImGui::BeginTabBar("tabs")) {
        for (int i = 0; i < static_cast<int>(tabs.size()); ++i) {
            if (ImGui::BeginTabItem(tabs[i].name, nullptr, g_forceTab == i ? ImGuiTabItemFlags_SetSelected : 0)) {
                char id[48];
                snprintf(id, sizeof(id), "c%s", tabs[i].name);
                ImGui::BeginChild(id, ImVec2(0, -footer));
                if (tabs[i].drawUser) tabs[i].drawUser(tabs[i].user);
                else tabs[i].draw();
                if (g_tabExtra) g_tabExtra(tabs[i].name);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
        g_forceTab = -1;
    }
}

bool DrawGameWindow() {
    ImGuiIO& io = ImGui::GetIO();
    // Centred the first time it opens; afterwards it can be dragged and resized and keeps its
    // place for the rest of the session.
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(760 * g_scale, 600 * g_scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(520 * g_scale, 360 * g_scale), io.DisplaySize);
    bool open = true;
    char title[64];
    snprintf(title, sizeof(title), "Expanded Edition %s  -  %s closes###ptlefix", PTLEFIX_VERSION, keys::Name(g_cfg.menuKey));
    static int appliedTheme = -1;
    if (appliedTheme != g_cfg.menuTheme) {
        if (appliedTheme != -1) theme::Apply(g_cfg.menuTheme, g_scale);
        appliedTheme = g_cfg.menuTheme;
    }
    if (ImGui::Begin(title, &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        theme::Decorate();
        const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2;
        DrawTabs(footer);
        ImGui::Separator();
        if (ImGui::Button("Save", ImVec2(110 * g_scale, 0))) {
            SetStatus(SaveConfig() ? (NeedsRestart() ? "Saved. Restart the game for (restart) settings." : "Saved.")
                                   : "Could not write ptlefix.ini!");
            LOG("menu: settings saved");
        }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(110 * g_scale, 0))) open = false;
        if (g_host == Host::Game) {
            ImGui::SameLine();
            if (ImGui::Button("Restart the game", ImVec2(150 * g_scale, 0))) {
                const bool saved = SaveConfig();
                LOG("menu: restart asked for (settings %s)", saved ? "saved" : "NOT saved");
                if (!overlay::Restart()) SetStatus("Could not start the game again (see ptlefix.log).");
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Saves the settings, closes the game and opens it again at once (for the (restart) settings).\n"
                                  "Progress is only kept at the game's save points.");
        }
        if (g_captureTarget) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Rebinding '%s': press a key or mouse button (Esc cancels)", g_captureLabel);
        } else if (const char* st = Status()) {
            ImGui::SameLine();
            ImGui::TextUnformatted(st);
        } else if (NeedsRestart()) {
            ImGui::SameLine();
            ImGui::TextDisabled("Some changes need a restart.");
        }
    }
    ImGui::End();
    if (g_closeRequest) open = false, g_closeRequest = false;
    if (!open) g_captureTarget = nullptr;
    return open;
}

}  // namespace menu
