// ptlefix launcher: a modern replacement for Start.exe.
//
// Shows the same settings as the in-game F1 menu (shared code in src/ui/menu.cpp, saved to
// Game\ptlefix.ini) plus a Legacy tab with everything the original launcher stored in the
// registry (resolution preset, option bits incl. the hidden ones, clip distance, keyboard and
// gamepad tables, gamepad device). Save writes both, Play saves and starts the game.
//
// Put it next to Start.exe (install root) or inside the Game folder; it finds the game either way.
#define DIRECTINPUT_VERSION 0x0800
#include <d3d9.h>
#include <dinput.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "exporter.h"
#include "../../third_party/imgui/backends/imgui_impl_dx9.h"
#include "../../third_party/imgui/backends/imgui_impl_win32.h"
#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/laa.h"
#include "../input/bindings.h"
#include "../input/keys.h"
#include "../ui/menu.h"
#include "../ui/theme.h"
#include "legacy.h"
#include "../studio/studio.h"

namespace builder {
void SetGameDir(const std::string& dir);
void Tab();
int MakeBlocking(const std::string& out, const std::string& wii, const std::string& xbox);
}  // namespace builder

namespace maps {
void SetGameDir(const std::string& dir);
void Tab();
}  // namespace maps

namespace advanced {
void Init(const std::string& ini, bool (*saveAll)());
void Tab();
void TabExtra(const char* tab);
}  // namespace advanced

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace launcher {
extern IDirect3D9* g_d3d;
}

namespace {

const char* kGameExe = "PITFALL The Lost Expedition.exe";

HWND g_hwnd = nullptr;
IDirect3DDevice9* g_dev = nullptr;
D3DPRESENT_PARAMETERS g_pp = {};
bool g_resetPending = false;
UINT g_newW = 0, g_newH = 0;
float g_scale = 1.0f;

std::string g_rootDir;   // folder with the launcher
std::string g_gameDir;   // folder with the game exe (trailing backslash)
std::string g_ini;
bool g_gameFound = false;
std::string g_ptlefixInfo;  // "ptlefix 0.2.1" or empty
bool g_legacyExisted = false;
bool g_quit = false;

IDirect3DTexture9* g_banner = nullptr;
int g_bannerW = 0, g_bannerH = 0;

struct PadDevice {
    std::string name;
    std::string guid;
};
std::vector<PadDevice> g_pads;

// ---------------------------------------------------------------- paths
bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::string Dir(const std::string& path) {
    const size_t s = path.find_last_of("\\/");
    return s == std::string::npos ? std::string() : path.substr(0, s + 1);
}

void FindGame() {
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    g_rootDir = Dir(self);
    std::vector<std::string> cands = {g_rootDir, g_rootDir + "Game\\"};
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Software\\Aspyr Media\\PITFALL The Lost Expedition\\Install", 0, KEY_READ, &k) ==
        ERROR_SUCCESS) {
        char path[MAX_PATH] = {};
        DWORD size = sizeof(path) - 1, type = 0;
        if (RegQueryValueExA(k, "path", nullptr, &type, reinterpret_cast<BYTE*>(path), &size) == ERROR_SUCCESS && path[0]) {
            std::string p = path;
            if (p.back() != '\\') p += '\\';
            cands.push_back(p + "Game\\");
        }
        RegCloseKey(k);
    }
    for (const auto& c : cands)
        if (Exists(c + kGameExe)) {
            g_gameDir = c;
            g_gameFound = true;
            break;
        }
    if (!g_gameFound) g_gameDir = Exists(g_rootDir + "Game") ? g_rootDir + "Game\\" : g_rootDir;
    g_ini = g_gameDir + "ptlefix.ini";

    // ptlefix present? (dinput8.dll that contains our version banner)
    const std::string dll = g_gameDir + "dinput8.dll";
    if (FILE* f = fopen(dll.c_str(), "rb")) {
        std::vector<char> buf(4 << 20);
        const size_t n = fread(buf.data(), 1, buf.size(), f);
        fclose(f);
        const std::string s(buf.data(), n);
        if (s.find("ptlefix %s loaded") != std::string::npos) g_ptlefixInfo = "ptlefix found";
    }
}

// ---------------------------------------------------------------- icon from the original Start.exe
// The original launcher's icon (group 128), read from the player's own Start.exe at run time like
// the banner below, so the window and taskbar show it without shipping the game's art.
bool LoadStartIcon(HICON* icoBig, HICON* icoSmall) {
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    const std::string up = g_gameDir.size() > 5 ? Dir(g_gameDir.substr(0, g_gameDir.size() - 1)) : g_rootDir;
    for (const std::string& c : {g_rootDir + "Start.exe", g_rootDir + "Start.orig.exe", up + "Start.exe", up + "Start.orig.exe"}) {
        if (!Exists(c) || _stricmp(c.c_str(), self) == 0) continue;
        HMODULE m = LoadLibraryExA(c.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
        if (!m) continue;
        *icoBig = static_cast<HICON>(LoadImageA(m, MAKEINTRESOURCEA(128), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
        *icoSmall = static_cast<HICON>(LoadImageA(m, MAKEINTRESOURCEA(128), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        FreeLibrary(m);  // LoadImage copies the icons
        if (*icoBig) return true;
    }
    return false;
}

// ---------------------------------------------------------------- banner from the original Start.exe
void LoadBanner() {
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    const std::string up = g_gameDir.size() > 5 ? Dir(g_gameDir.substr(0, g_gameDir.size() - 1)) : g_rootDir;
    for (const std::string& c : {g_rootDir + "Start.exe", g_rootDir + "Start.orig.exe", up + "Start.exe", up + "Start.orig.exe"}) {
        if (!Exists(c) || _stricmp(c.c_str(), self) == 0) continue;
        HMODULE m = LoadLibraryExA(c.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
        if (!m) continue;
        HBITMAP bmp = static_cast<HBITMAP>(LoadImageA(m, MAKEINTRESOURCEA(130), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
        if (bmp) {
            DIBSECTION ds = {};
            if (GetObjectA(bmp, sizeof(ds), &ds) == sizeof(ds) && ds.dsBm.bmBits &&
                (ds.dsBm.bmBitsPixel == 24 || ds.dsBm.bmBitsPixel == 32) && ds.dsBm.bmWidth > 100) {
                const int w = ds.dsBm.bmWidth, h = std::abs(ds.dsBm.bmHeight);
                if (SUCCEEDED(g_dev->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_banner, nullptr))) {
                    D3DLOCKED_RECT lr;
                    if (SUCCEEDED(g_banner->LockRect(0, &lr, nullptr, 0))) {
                        const int bpp = ds.dsBm.bmBitsPixel / 8;
                        const bool bottomUp = ds.dsBmih.biHeight > 0;
                        for (int y = 0; y < h; ++y) {
                            const auto* src = static_cast<const uint8_t*>(ds.dsBm.bmBits) +
                                              static_cast<size_t>(bottomUp ? h - 1 - y : y) * ds.dsBm.bmWidthBytes;
                            auto* dst = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch);
                            for (int x = 0; x < w; ++x)
                                dst[x] = 0xFF000000u | (src[x * bpp + 2] << 16) | (src[x * bpp + 1] << 8) | src[x * bpp];
                        }
                        g_banner->UnlockRect(0);
                        g_bannerW = w;
                        g_bannerH = h;
                    }
                }
            }
            DeleteObject(bmp);
        }
        FreeLibrary(m);
        if (g_banner) return;
    }
}

// ---------------------------------------------------------------- gamepads (system dinput8, not the ptlefix proxy)
BOOL CALLBACK EnumPad(LPCDIDEVICEINSTANCEA d, LPVOID) {
    char g[64];
    const GUID& u = d->guidInstance;
    snprintf(g, sizeof(g), "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", static_cast<unsigned long>(u.Data1), u.Data2,
             u.Data3, u.Data4[0], u.Data4[1], u.Data4[2], u.Data4[3], u.Data4[4], u.Data4[5], u.Data4[6], u.Data4[7]);
    g_pads.push_back({d->tszInstanceName, g});
    return DIENUM_CONTINUE;
}

void EnumPads() {
    char sys[MAX_PATH];
    GetSystemDirectoryA(sys, MAX_PATH);
    HMODULE di = LoadLibraryA((std::string(sys) + "\\dinput8.dll").c_str());
    if (!di) return;
    using Create_t = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    auto create = reinterpret_cast<Create_t>(GetProcAddress(di, "DirectInput8Create"));
    IDirectInput8A* dinput = nullptr;
    if (create && SUCCEEDED(create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8A,
                                   reinterpret_cast<void**>(&dinput), nullptr))) {
        dinput->EnumDevices(DI8DEVCLASS_GAMECTRL, EnumPad, nullptr, DIEDFL_ATTACHEDONLY);
        dinput->Release();
    }
}

// ---------------------------------------------------------------- legacy tab
void LegacyOptionBit(const char* label, uint32_t bit, const char* help = nullptr) {
    bool v = (legacy::g_legacy.options & bit) != 0;
    if (ImGui::Checkbox(label, &v)) legacy::g_legacy.options = v ? (legacy::g_legacy.options | bit) : (legacy::g_legacy.options & ~bit);
    if (help) menu::Help(help);
}

void TabLegacy() {
    auto& L = legacy::g_legacy;
    const float s = menu::Scale();
    ImGui::TextWrapped(
        "The original launcher's settings, stored in the registry. The game reads these first; anything set in the other "
        "tabs (ptlefix.ini) takes priority when ptlefix is installed.");
    if (!g_legacyExisted) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "No saved launcher settings yet: showing the defaults.");

    ImGui::SeparatorText("Options");
    static const char* res[] = {"Low (640 x 480)", "Medium (800 x 600)", "High (1024 x 768)", "Very High (1280 x 1024)",
                                "Extreme (1600 x 1200)"};
    ImGui::SetNextItemWidth(220 * s);
    ImGui::Combo("Screen resolution", &L.resolution, res, 5);
    menu::Help("Only used without ptlefix: ptlefix always sets the resolution from the Display tab.");
    LegacyOptionBit("Full screen anti-aliasing", 0x20, "2x MSAA. ptlefix's Anti-aliasing setting replaces this.");
    LegacyOptionBit("Detailed shadows", 0x02);
    LegacyOptionBit("Enable hi-res water", 0x10, "Needs Shader Model 3.0. Breaks some water effects (eels, raft current).");
    ImGui::TextDisabled("Hidden in the original launcher:");
    LegacyOptionBit("Enable fog", 0x01);
    LegacyOptionBit("Particles", 0x04);
    LegacyOptionBit("High quality models", 0x08);
    LegacyOptionBit("Enable distance clipping", 0x100, "Pulls the far plane in, for slow PCs.");
    ImGui::SetNextItemWidth(220 * s);
    ImGui::SliderInt("Clip distance (Near..Far)", &L.distance, 1, 100);

    ImGui::SeparatorText("Keyboard");
    ImGui::TextDisabled(g_cfg.overrideBindings ? "Not used right now: Controls > 'Use these bindings' is on."
                                               : "In use: Controls > 'Use these bindings' is off.");
    if (ImGui::BeginTable("lkeys", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Action");
        ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 125 * s);
        ImGui::TableSetupColumn("Action##2");
        ImGui::TableSetupColumn("Key##2", ImGuiTableColumnFlags_WidthFixed, 125 * s);
        ImGui::TableHeadersRow();
        for (int r = 0; r < legacy::kSlots / 2; ++r) {
            ImGui::TableNextRow();
            for (int c = 0; c < 2; ++c) {
                const int slot = r + c * legacy::kSlots / 2;
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(legacy::SlotLabel(slot));
                ImGui::TableNextColumn();
                char id[16];
                snprintf(id, sizeof(id), "lk%d", slot);
                menu::KeyButton(id, &L.keys[slot], legacy::SlotLabel(slot));
            }
        }
        ImGui::EndTable();
    }
    for (auto& k : L.keys)
        if (keys::IsMouse(k)) {
            k = 0;
            menu::SetStatus("The original key table has no mouse buttons: use the Controls tab for those.");
        }

    ImGui::SeparatorText("Gamepad");
    std::string cur = "(none)";
    for (const auto& p : g_pads)
        if (p.guid == L.padGuid) cur = p.name;
    if (cur == "(none)" && !L.padGuid.empty()) cur = "Not connected (" + L.padGuid.substr(0, 8) + "...)";
    ImGui::SetNextItemWidth(320 * s);
    if (ImGui::BeginCombo("Device", cur.c_str())) {
        if (ImGui::Selectable("(none)", L.padGuid.empty())) L.padGuid.clear();
        for (const auto& p : g_pads)
            if (ImGui::Selectable(p.name.c_str(), p.guid == L.padGuid)) L.padGuid = p.guid;
        ImGui::EndCombo();
    }
    if (g_pads.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("no gamepad detected");
    }
    if (ImGui::BeginTable("lpad", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Action");
        ImGui::TableSetupColumn("Input", ImGuiTableColumnFlags_WidthFixed, 125 * s);
        ImGui::TableSetupColumn("Action##2");
        ImGui::TableSetupColumn("Input##2", ImGuiTableColumnFlags_WidthFixed, 125 * s);
        ImGui::TableHeadersRow();
        for (int r = 0; r < legacy::kSlots / 2; ++r) {
            ImGui::TableNextRow();
            for (int c = 0; c < 2; ++c) {
                const int slot = r + c * legacy::kSlots / 2;
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(legacy::SlotLabel(slot));
                ImGui::TableNextColumn();
                char id[16];
                snprintf(id, sizeof(id), "##lp%d", slot);
                ImGui::SetNextItemWidth(120 * s);
                if (ImGui::BeginCombo(id, legacy::PadCodeName(L.pad[slot]))) {
                    for (int code = 0; code < legacy::kPadCodes; ++code)
                        if (ImGui::Selectable(legacy::PadCodeName(code), L.pad[slot] == code)) L.pad[slot] = code;
                    ImGui::EndCombo();
                }
            }
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Axes: the same axis on both directions of a pair (e.g. Forward/Back = Axis Y).");
}

// ---------------------------------------------------------------- actions
bool g_advanced = false;  // [Launcher] Advanced: the Advanced tab (every ini setting)
void SetAdvanced(bool on) {
    g_advanced = on;
    menu::SetTabHidden("Advanced", !on);
    menu::SetTabHidden("Legacy", !on && !g_ptlefixInfo.empty());  // the original launcher's raw settings: with the Advanced tab (always without ptlefix)
    menu::SetTabExtra(on ? advanced::TabExtra : nullptr);
    WritePrivateProfileStringA("Launcher", "Advanced", on ? "1" : "0", g_ini.c_str());
}

bool SaveAll() {
    bool ok = SaveConfig();
    ok &= legacy::Save();
    menu::Snapshot();
    return ok;
}

void Play(bool quit = true) {
    if (!SaveAll()) {
        menu::SetStatus("Could not save the settings!");
        return;
    }
    const std::string exe = g_gameDir + kGameExe;
    std::string cmd = "\"" + exe + "\"";
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessA(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, g_gameDir.c_str(), &si, &pi)) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Could not start the game (error %lu).", GetLastError());
        menu::SetStatus(msg);
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (quit) g_quit = true;
    else menu::SetStatus("The game is starting.");
}

void RevertDefaults() {
    g_cfg = FixConfig{};
    bindings::ApplyPreset(bindings::Preset::Modern);
    legacy::g_legacy = legacy::Defaults();
    if (!g_pads.empty()) legacy::g_legacy.padGuid = g_pads[0].guid;
    menu::SetStatus("Defaults restored (not saved yet).");
}

// ---------------------------------------------------------------- frame
void ApplyStyle() { theme::Apply(g_cfg.menuTheme, g_scale); }

void DrawUi() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##launcher", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    static int appliedTheme = g_cfg.menuTheme;
    if (appliedTheme != g_cfg.menuTheme) {
        appliedTheme = g_cfg.menuTheme;
        ApplyStyle();
    }
    theme::Decorate();
    const float s = g_scale;
    if (g_banner) {
        const float maxH = 120 * s;
        float h = std::min(maxH, static_cast<float>(g_bannerH) * s);
        float w = h * g_bannerW / g_bannerH;
        ImGui::SetCursorPosX((io.DisplaySize.x - w) * 0.5f);
        ImGui::Image(reinterpret_cast<ImTextureID>(g_banner), ImVec2(w, h));
        // the edition, centred under the game's own banner
        const bool journal = g_cfg.menuTheme == theme::Journal;
        ImGui::PushStyleColor(ImGuiCol_Text, journal ? ImVec4(0.56f, 0.18f, 0.11f, 1) : ImVec4(0.95f, 0.72f, 0.25f, 1));
        ImFont* hf = theme::Heading();
        if (hf) ImGui::PushFont(hf, hf->LegacySize * 1.35f);
        const char* ed = "Expanded Edition";
        ImGui::SetCursorPosX((io.DisplaySize.x - ImGui::CalcTextSize(ed).x) * 0.5f);
        ImGui::TextUnformatted(ed);
        if (hf) ImGui::PopFont();
        ImGui::PopStyleColor();
    } else {
        const bool journal = g_cfg.menuTheme == theme::Journal;
        ImGui::PushStyleColor(ImGuiCol_Text, journal ? ImVec4(0.36f, 0.17f, 0.08f, 1) : ImVec4(0.95f, 0.72f, 0.25f, 1));
        if (ImFont* h = theme::Heading()) ImGui::PushFont(h, h->LegacySize * 1.6f);
        else ImGui::SetWindowFontScale(1.6f);
        ImGui::TextUnformatted("PITFALL: The Lost Expedition - Expanded Edition");
        if (theme::Heading()) ImGui::PopFont();
        else ImGui::SetWindowFontScale(1.0f);
        ImGui::PopStyleColor();
    }
    if (!g_gameFound)
        ImGui::TextColored(ImVec4(1, 0.45f, 0.35f, 1), "Game not found: put the launcher next to Start.exe or in the Game folder.");
    else if (g_ptlefixInfo.empty())
        ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1),
                           "ptlefix (dinput8.dll) is not in the Game folder: only the Legacy tab has an effect.");

    const float footer = ImGui::GetFrameHeight() * 1.4f + ImGui::GetStyle().ItemSpacing.y * 3;
    menu::DrawTabs(footer);
    const float sepY = ImGui::GetCursorScreenPos().y;  // the status line goes just above the separator
    ImGui::Separator();

    // five buttons and the Advanced box share the width (narrower buttons in a narrow window)
    const float advW = ImGui::CalcTextSize("Advanced (?)").x + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x * 3;
    const float fit = (io.DisplaySize.x - ImGui::GetStyle().WindowPadding.x * 2 - advW - ImGui::GetStyle().ItemSpacing.x * 5) / 5;
    const ImVec2 bsz(std::min(150 * s, fit), ImGui::GetFrameHeight() * 1.4f);
    if (ImGui::Button("Quit", bsz)) g_quit = true;
    ImGui::SameLine();
    if (ImGui::Button("Save", bsz)) {
        if (SaveAll())
            menu::SetStatus("Settings saved.");
        else
            menu::SetStatus("Could not save the settings!");
    }
    ImGui::SameLine();
    if (ImGui::Button("Save and Quit", bsz)) {
        if (SaveAll())
            g_quit = true;
        else
            menu::SetStatus("Could not save the settings!");
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert to Defaults", bsz)) ImGui::OpenPopup("Revert to defaults?");
    if (ImGui::BeginPopupModal("Revert to defaults?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Reset all options, key and gamepad bindings to their defaults?");
        if (ImGui::Button("Revert", ImVec2(120 * s, 0))) {
            RevertDefaults();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120 * s, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    {
        bool adv = g_advanced;
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (bsz.y - ImGui::GetFrameHeight()) * 0.5f);
        if (ImGui::Checkbox("Advanced", &adv)) SetAdvanced(adv);
        menu::Help("Advanced: the Advanced tab (every setting of ptlefix.ini, the hidden ones too: tuning values,\n"
                   "debug and test switches, per-map overrides, extras, with what each does), and at the end of the\n"
                   "Display, Graphics, Controls and System tabs every setting of their part, with exact values.\n"
                   "It also shows the Legacy tab: the original launcher's own settings (Start.exe's resolution preset,\n"
                   "every option bit including the hidden ones, clip distance, the original keyboard and gamepad\n"
                   "tables, the gamepad device). With ptlefix those are mostly replaced by the other tabs, so Legacy\n"
                   "stays hidden until Advanced is on.");
    }
    ImGui::SameLine();
    ImGui::SetCursorPosX(io.DisplaySize.x - bsz.x - ImGui::GetStyle().WindowPadding.x);
    const bool journal = g_cfg.menuTheme == theme::Journal;
    ImGui::PushStyleColor(ImGuiCol_Button, journal ? ImVec4(0.56f, 0.18f, 0.11f, 1) : ImVec4(0.80f, 0.55f, 0.12f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, journal ? ImVec4(0.66f, 0.25f, 0.16f, 1) : ImVec4(0.92f, 0.66f, 0.20f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, journal ? ImVec4(0.47f, 0.14f, 0.08f, 1) : ImVec4(0.70f, 0.46f, 0.08f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, journal ? ImVec4(0.95f, 0.90f, 0.78f, 1) : ImVec4(0.08f, 0.06f, 0.02f, 1));
    ImGui::BeginDisabled(!g_gameFound);
    if (ImGui::Button("Play!", bsz)) Play();
    ImGui::EndDisabled();
    ImGui::PopStyleColor(4);

    // status line above the footer buttons' right edge
    const char* st = menu::Status();
    char cap[96];
    if (menu::Capturing()) {
        snprintf(cap, sizeof(cap), "Rebinding '%s': press a key (Esc cancels)", menu::CaptureLabel());
        st = cap;
    }
    if (st) {
        const ImVec2 pos(ImGui::GetWindowPos().x + ImGui::GetStyle().WindowPadding.x,
                         sepY - ImGui::GetTextLineHeight() - ImGui::GetStyle().ItemSpacing.y);
        const ImU32 col = journal ? IM_COL32(143, 46, 28, 255) : IM_COL32(255, 204, 77, 255);
        ImGui::GetWindowDrawList()->AddText(pos, col, st);
    }
    ImGui::End();
}

// ---------------------------------------------------------------- window / device
LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    menu::FeedMessage(m, w, l);
    if (menu::Capturing() && (m == WM_KEYDOWN || m == WM_SYSKEYDOWN || m == WM_SYSKEYUP || m == WM_KEYUP || m == WM_CHAR ||
                              m == WM_SYSCHAR))
        return 0;  // keep the key away from ImGui (no Esc/Enter navigation while rebinding)
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
        case WM_SIZE:
            if (w != SIZE_MINIMIZED) {
                g_newW = LOWORD(l);
                g_newH = HIWORD(l);
                g_resetPending = true;
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((w & 0xFFF0) == SC_KEYMENU) return 0;  // Alt alone must not open the system menu
            break;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(l);
            mm->ptMinTrackSize.x = static_cast<LONG>(720 * g_scale);
            mm->ptMinTrackSize.y = static_cast<LONG>(560 * g_scale);
            return 0;
        }
        case WM_DROPFILES: {  // folders and files dropped on the window: the Mods tab's import
            HDROP d = reinterpret_cast<HDROP>(w);
            char path[MAX_PATH];
            const UINT n = DragQueryFileA(d, 0xFFFFFFFF, nullptr, 0);
            if (n && DragQueryFileA(d, 0, path, MAX_PATH)) exporter::Drop(path);  // the first one (one job at a time)
            DragFinish(d);
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcA(h, m, w, l);
}

bool CreateDevice() {
    launcher::g_d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!launcher::g_d3d) return false;
    g_pp.Windowed = TRUE;
    g_pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    g_pp.BackBufferFormat = D3DFMT_UNKNOWN;
    g_pp.EnableAutoDepthStencil = FALSE;
    g_pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    return SUCCEEDED(launcher::g_d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_hwnd,
                                                   D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &g_pp, &g_dev));
}

void ResetDevice() {
    ImGui_ImplDX9_InvalidateDeviceObjects();
    studio::OnDeviceLost();
    if (g_dev->Reset(&g_pp) == D3DERR_INVALIDCALL) return;
    ImGui_ImplDX9_CreateDeviceObjects();
}

// Maps and levels in one tab: the level studio (every level of the game), the new-map editor, campaigns
int g_forceSubTab = -1;  // the --shot test hook's sub-tab
void TabMapsLevels() {
    if (ImGui::BeginTabBar("mapslevels")) {
        auto sel = [](int i) { return g_forceSubTab == i ? ImGuiTabItemFlags_SetSelected : 0; };
        if (ImGui::BeginTabItem("Levels of the game (studio)", nullptr, sel(0))) {
            ImGui::BeginChild("studio");
            studio::Tab();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("New maps (editor)", nullptr, sel(1))) {
            ImGui::BeginChild("mapedit");
            maps::Tab();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Campaigns", nullptr, sel(2))) {
            ImGui::BeginChild("campaigns");
            studio::CampaignTab();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}


// First start: the refresh rate set to the most the monitor offers at the desktop's resolution
// (the default was 60 Hz, a 144 Hz monitor then ran the game at 60)
void FirstRefresh() {
    if (GetPrivateProfileIntA("Launcher", "RefreshChecked", 0, g_ini.c_str())) return;
    DEVMODEA cur = {};
    cur.dmSize = sizeof(cur);
    if (!EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &cur)) return;
    DWORD best = cur.dmDisplayFrequency;
    DEVMODEA m = {};
    m.dmSize = sizeof(m);
    for (DWORD i = 0; EnumDisplaySettingsA(nullptr, i, &m); ++i)
        if (m.dmPelsWidth == cur.dmPelsWidth && m.dmPelsHeight == cur.dmPelsHeight && m.dmDisplayFrequency > best && m.dmDisplayFrequency < 1000)
            best = m.dmDisplayFrequency;
    if (best > 1) {
        g_cfg.refreshRate = static_cast<int>(best);
        char b[16];
        snprintf(b, sizeof(b), "%lu", best);
        WritePrivateProfileStringA("Display", "RefreshRate", b, g_ini.c_str());
    }
    WritePrivateProfileStringA("Launcher", "RefreshChecked", "1", g_ini.c_str());
}

}  // namespace

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    SetProcessDPIAware();
    HDC dc = GetDC(nullptr);
    g_scale = std::max(1.0f, GetDeviceCaps(dc, LOGPIXELSY) / 96.0f);
    ReleaseDC(nullptr, dc);

    FindGame();
    if (g_gameFound) laa::SetGameExe((g_gameDir + kGameExe).c_str());
    // elevated re-run from the Large Address Aware checkbox: patch and quit
    if (strstr(GetCommandLineA(), "--set-laa=")) {
        char err[256] = "";
        const bool on = strstr(GetCommandLineA(), "--set-laa=1") != nullptr;
        return laa::Set(laa::GameExe(), on, err, sizeof(err)) ? 0 : 1;
    }
    // "--export [--raw] [--only=music,movies,voices,sounds,textures,models] [--no-sort]": the Export
    // tab's export without a window (result in Game\export\export.log)
    if (strstr(GetCommandLineA(), "--export")) {
        exporter::SetGameDir(g_gameDir);
        std::string only;
        if (const char* o = strstr(GetCommandLineA(), "--only=")) only = std::string(o + 7).substr(0, std::string(o + 7).find(' '));
        exporter::RunBlocking(strstr(GetCommandLineA(), "--raw") != nullptr, only.c_str(), strstr(GetCommandLineA(), "--no-sort") == nullptr);
        return 0;
    }
    // "--make-installer <out> [--wii <file>] [--xbox <file>]": the Installer tab with its defaults
    if (const char* mi = strstr(GetCommandLineA(), "--make-installer ")) {
        auto arg = [](const char* at) {
            std::string v = at;
            if (!v.empty() && v[0] == '"') return v.substr(1, v.find('"', 1) - 1);
            return v.substr(0, v.find(" --"));
        };
        const char* w = strstr(GetCommandLineA(), "--wii ");
        const char* x = strstr(GetCommandLineA(), "--xbox ");
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        builder::SetGameDir(g_gameDir);
        return builder::MakeBlocking(arg(mi + 17), w ? arg(w + 6) : "", x ? arg(x + 7) : "");
    }
    // "--xbox-levels <proto.zip or default.xbe>": the Xbox prototype's levels (the installer runs it)
    if (const char* xl = strstr(GetCommandLineA(), "--xbox-levels ")) {
        std::string p = xl + 14;
        if (!p.empty() && p[0] == '"') p = p.substr(1, p.find('"', 1) - 1);
        else p = p.substr(0, p.find(" --"));
        exporter::SetGameDir(g_gameDir);
        exporter::XboxLevelsBlocking(p);
        return 0;
    }
    // "--import <folder> [--keep-rates] [--pack <name>]": the Export tab's import (result in Game\mods\import.log)
    if (const char* imp = strstr(GetCommandLineA(), "--import ")) {
        std::string dir = imp + 9;
        if (!dir.empty() && dir[0] == '"') dir = dir.substr(1, dir.find('"', 1) - 1);
        else dir = dir.substr(0, dir.find(" --"));
        exporter::SetGameDir(g_gameDir);
        std::string pack;
        if (const char* pk = strstr(GetCommandLineA(), "--pack ")) {
            pack = pk + 7;
            if (!pack.empty() && pack[0] == '"') pack = pack.substr(1, pack.find('"', 1) - 1);
            else pack = pack.substr(0, pack.find(' '));
        }
        LoadConfig(g_ini.c_str());
        exporter::ImportBlocking(dir, strstr(GetCommandLineA(), "--keep-rates") != nullptr, pack);
        return 0;
    }
    LoadConfig(g_ini.c_str());
    FirstRefresh();
    g_legacyExisted = legacy::Load();
    EnumPads();
    if (!g_legacyExisted && !g_pads.empty()) legacy::g_legacy.padGuid = g_pads[0].guid;

    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = "ptlefixLauncher";
    wc.hIcon = static_cast<HICON>(LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                             GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    wc.hIconSm = static_cast<HICON>(LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                               GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    {
        HICON icoBig = nullptr, icoSmall = nullptr;
        if (LoadStartIcon(&icoBig, &icoSmall)) {
            wc.hIcon = icoBig;
            if (icoSmall) wc.hIconSm = icoSmall;
        }
    }
    if (!wc.hIcon) wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    RegisterClassExA(&wc);

    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT r = {0, 0, static_cast<LONG>(860 * g_scale), static_cast<LONG>(700 * g_scale)};
    AdjustWindowRect(&r, style, FALSE);
    const int w = r.right - r.left, h = r.bottom - r.top;
    RECT work;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    const int x = work.left + std::max(0L, (work.right - work.left - w) / 2);
    const int y = work.top + std::max(0L, (work.bottom - work.top - h) / 2);
    char title[96];
    snprintf(title, sizeof(title), "PITFALL: The Lost Expedition - Expanded Edition %s", PTLEFIX_VERSION);
    g_hwnd = CreateWindowA(wc.lpszClassName, title, style, x, y, w, std::min<int>(h, work.bottom - work.top), nullptr,
                           nullptr, inst, nullptr);
    if (!CreateDevice()) {
        MessageBoxA(g_hwnd, "Direct3D 9 could not be initialised. Install the DirectX 9.0c runtime.", "Expanded Edition launcher",
                    MB_ICONERROR);
        return 1;
    }
    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    theme::LoadFonts();
    ApplyStyle();
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX9_Init(g_dev);
    menu::Init(menu::Host::Launcher, g_scale);
    menu::AddTab("Legacy", TabLegacy);
    exporter::SetGameDir(g_gameDir);
    menu::AddTab("Mods", exporter::Tab);
    maps::SetGameDir(g_gameDir);
    studio::SetGameDir(g_gameDir);
    studio::SetDevice(g_dev);
    studio::SetPlay([] { Play(false); });
    menu::AddTab("Maps and levels", TabMapsLevels);
    builder::SetGameDir(g_gameDir);
    menu::AddTab("Installer", builder::Tab);
    advanced::Init(g_ini, SaveAll);
    menu::AddTab("Advanced", advanced::Tab);
    SetAdvanced(GetPrivateProfileIntA("Launcher", "Advanced", 0, g_ini.c_str()) != 0);
    DragAcceptFiles(g_hwnd, TRUE);
    LoadBanner();

    // test hook: "--shot N file.bmp [sub]" selects tab N (and its sub-tab), renders a few frames, saves the back
    // buffer, exits
    int shotTab = -1, frame = 0;
    std::string shotPath;
    if (__argc >= 4 && strcmp(__argv[1], "--shot") == 0) {
        shotTab = atoi(__argv[2]);
        shotPath = __argv[3];
        menu::ForceTab(shotTab);
        if (__argc >= 5) g_forceSubTab = atoi(__argv[4]);
    }

    while (!g_quit) {
        MSG msg;
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
            if (msg.message == WM_QUIT) g_quit = true;
        }
        if (g_quit) break;
        if (g_resetPending && g_newW && g_newH) {
            g_pp.BackBufferWidth = g_newW;
            g_pp.BackBufferHeight = g_newH;
            g_resetPending = false;
            ResetDevice();
        }
        menu::UpdateCapture();
        ImGui_ImplDX9_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawUi();
        ImGui::EndFrame();
        g_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
        g_dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(19, 23, 19), 1.0f, 0);
        if (SUCCEEDED(g_dev->BeginScene())) {
            ImGui::Render();
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            g_dev->EndScene();
        }
        if (!shotPath.empty() && ++frame == 20) {
            IDirect3DSurface9 *bb = nullptr, *sys = nullptr;
            D3DSURFACE_DESC d;
            g_dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
            bb->GetDesc(&d);
            g_dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr);
            if (SUCCEEDED(g_dev->GetRenderTargetData(bb, sys))) {
                D3DLOCKED_RECT lr;
                sys->LockRect(&lr, nullptr, D3DLOCK_READONLY);
                if (FILE* f = fopen(shotPath.c_str(), "wb")) {
                    BITMAPFILEHEADER fh = {};
                    BITMAPINFOHEADER ih = {};
                    ih.biSize = sizeof(ih);
                    ih.biWidth = static_cast<LONG>(d.Width);
                    ih.biHeight = -static_cast<LONG>(d.Height);
                    ih.biPlanes = 1;
                    ih.biBitCount = 32;
                    fh.bfType = 0x4D42;
                    fh.bfOffBits = sizeof(fh) + sizeof(ih);
                    fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
                    fwrite(&fh, sizeof(fh), 1, f);
                    fwrite(&ih, sizeof(ih), 1, f);
                    for (UINT yy = 0; yy < d.Height; ++yy) fwrite(static_cast<char*>(lr.pBits) + yy * lr.Pitch, 4, d.Width, f);
                    fclose(f);
                }
                sys->UnlockRect();
            }
            if (sys) sys->Release();
            if (bb) bb->Release();
            g_quit = true;
        }
        const HRESULT hr = g_dev->Present(nullptr, nullptr, nullptr, nullptr);
        if (hr == D3DERR_DEVICELOST && g_dev->TestCooperativeLevel() == D3DERR_DEVICENOTRESET) ResetDevice();
    }

    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (g_banner) g_banner->Release();
    g_dev->Release();
    launcher::g_d3d->Release();
    DestroyWindow(g_hwnd);
    return 0;
}
