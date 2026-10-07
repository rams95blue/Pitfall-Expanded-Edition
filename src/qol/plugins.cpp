// Plugin loader: Game\mods\plugins\*.dll get the API in sdk/ptlefix_sdk.h.
//
// Loading happens on the game's main thread from the first settings load (GameMain, before the
// window and the D3D device exist), not from DllMain: LoadLibrary under the loader lock is unsafe,
// and at DllMain time the packed exe has not finished resolving its own imports.
// Events: OnTick from the keyboard poll (once per game update, game thread), OnPresent from the
// overlay's Present hook (render thread), menu tabs from menu::AddTabUser.
//
// [System] Plugins=1 (0 skips the folder).
#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../sdk/ptlefix_sdk.h"
#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "../ui/menu.h"

namespace plugins {
namespace {

struct Cb {
    PtleCallback fn;
    void* user;
    std::string owner;
};

struct Plugin {
    std::string name;
    HMODULE mod;
};

std::vector<Plugin> g_plugins;
std::vector<Cb> g_tick, g_present;
struct TabCb {
    std::string name, owner;
    PtleCallback fn;
    void* user;
};
std::vector<TabCb*> g_tabs;  // stable addresses: menu keeps the pointer as user data
std::string g_gameDir, g_pluginDir;
thread_local const char* t_current = nullptr;  // plugin whose code is running (for Log)
PtleApi g_api;

struct Scope {  // marks which plugin a callback belongs to
    const char* prev;
    explicit Scope(const std::string& n) : prev(t_current) { t_current = n.c_str(); }
    ~Scope() { t_current = prev; }
};

// ---- API implementation
void Api_Log(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    LOG("[%s] %s", t_current ? t_current : "plugin", buf);
}
int Api_MatchesHex(uintptr_t a, const char* hex) { return patch::MatchesHex(a, hex) ? 1 : 0; }
int Api_Write(uintptr_t a, const void* d, size_t n) { return patch::Write(a, d, n) ? 1 : 0; }
int Api_RedirectCall(uintptr_t site, const void* to) { return patch::RedirectCall(site, to) ? 1 : 0; }
void* Api_Detour(uintptr_t fn, const char* hex, const void* to) { return patch::Detour(fn, hex, to); }
void* Api_VtableSwap(void* o, size_t slot, void* r) { return patch::VtableSwap(o, slot, r); }
void Api_OnTick(PtleCallback cb, void* user) {
    if (cb) g_tick.push_back({cb, user, t_current ? t_current : "?"});
}
void Api_OnPresent(PtleCallback cb, void* user) {
    if (cb) g_present.push_back({cb, user, t_current ? t_current : "?"});
}
void DrawPluginTab(void* p) {
    auto* t = static_cast<TabCb*>(p);
    Scope s(t->owner);
    ImGui::PushID(t);
    t->fn(t->user);
    ImGui::PopID();
}
void Api_AddMenuTab(const char* name, PtleCallback draw, void* user) {
    if (!draw || !name) return;
    auto* t = new TabCb{name, t_current ? t_current : "?", draw, user};
    g_tabs.push_back(t);
    menu::AddTabUser(t->name.c_str(), DrawPluginTab, t);
}
void* Api_Harry() { return *reinterpret_cast<void* volatile*>(addr::g_pHarry); }
void* Api_Device() { return *reinterpret_cast<void* volatile*>(addr::g_pD3DDevice); }
float Api_DeltaTime() { return *reinterpret_cast<volatile float*>(addr::g_dt); }

void Api_Text(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ImGui::TextV(fmt, ap);
    va_end(ap);
}
int Api_Checkbox(const char* label, int* v) {
    bool b = *v != 0;
    const bool ch = ImGui::Checkbox(label, &b);
    *v = b ? 1 : 0;
    return ch ? 1 : 0;
}
int Api_SliderFloat(const char* label, float* v, float lo, float hi) {
    ImGui::SetNextItemWidth(220 * menu::Scale());
    return ImGui::SliderFloat(label, v, lo, hi, "%.2f") ? 1 : 0;
}
int Api_SliderInt(const char* label, int* v, int lo, int hi) {
    ImGui::SetNextItemWidth(220 * menu::Scale());
    return ImGui::SliderInt(label, v, lo, hi) ? 1 : 0;
}
int Api_Button(const char* label) { return ImGui::Button(label) ? 1 : 0; }
void Api_SameLine() { ImGui::SameLine(); }
void Api_Separator(const char* title) {
    if (title) ImGui::SeparatorText(title);
    else ImGui::Separator();
}
int Api_IniGetInt(const char* sec, const char* key, int def) { return GetPrivateProfileIntA(sec, key, def, ConfigPath()); }
float Api_IniGetFloat(const char* sec, const char* key, float def) {
    char buf[64];
    GetPrivateProfileStringA(sec, key, "", buf, sizeof(buf), ConfigPath());
    float v;
    return sscanf(buf, "%f", &v) == 1 ? v : def;
}
void Api_IniSetInt(const char* sec, const char* key, int v) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", v);
    WritePrivateProfileStringA(sec, key, buf, ConfigPath());
}
void Api_IniSetFloat(const char* sec, const char* key, float v) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%.4f", v);
    WritePrivateProfileStringA(sec, key, buf, ConfigPath());
}

void FillApi() {
    g_api = PtleApi();
    g_api.sdkVersion = PTLE_SDK_VERSION;
    g_api.size = sizeof(PtleApi);
    g_api.ptlefixVersion = PTLEFIX_VERSION;
    g_api.gameDir = g_gameDir.c_str();
    g_api.pluginDir = g_pluginDir.c_str();
    g_api.Log = Api_Log;
    g_api.MatchesHex = Api_MatchesHex;
    g_api.Write = Api_Write;
    g_api.RedirectCall = Api_RedirectCall;
    g_api.Detour = Api_Detour;
    g_api.VtableSwap = Api_VtableSwap;
    g_api.OnTick = Api_OnTick;
    g_api.OnPresent = Api_OnPresent;
    g_api.AddMenuTab = Api_AddMenuTab;
    g_api.Harry = Api_Harry;
    g_api.Device = Api_Device;
    g_api.DeltaTime = Api_DeltaTime;
    g_api.Text = Api_Text;
    g_api.Checkbox = Api_Checkbox;
    g_api.SliderFloat = Api_SliderFloat;
    g_api.SliderInt = Api_SliderInt;
    g_api.Button = Api_Button;
    g_api.SameLine = Api_SameLine;
    g_api.Separator = Api_Separator;
    g_api.IniGetInt = Api_IniGetInt;
    g_api.IniGetFloat = Api_IniGetFloat;
    g_api.IniSetInt = Api_IniSetInt;
    g_api.IniSetFloat = Api_IniSetFloat;
}

void Run(const std::vector<Cb>& v) {
    for (const auto& c : v) {
        Scope s(c.owner);
        c.fn(c.user);
    }
}

}  // namespace

void LoadAll() {
    static bool done = false;
    if (done) return;
    done = true;
    if (!g_cfg.plugins) {
        LOG("plugins: off ([System] Plugins=0)");
        return;
    }
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    g_gameDir = exe;
    g_gameDir = g_gameDir.substr(0, g_gameDir.find_last_of("\\/") + 1);
    g_pluginDir = g_gameDir + "mods\\plugins\\";
    FillApi();

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((g_pluginDir + "*.dll").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::string> files;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) files.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(files.begin(), files.end());  // deterministic load order: alphabetical
    for (const auto& f : files) {
        const std::string path = g_pluginDir + f;
        HMODULE m = LoadLibraryA(path.c_str());
        if (!m) {
            LOG("plugins: %s: LoadLibrary failed (error %lu; a 64-bit DLL, or a missing runtime DLL?)", f.c_str(), GetLastError());
            continue;
        }
        auto init = reinterpret_cast<PtlePluginInit_t>(GetProcAddress(m, "PtlePluginInit"));
        if (!init) {
            LOG("plugins: %s: no PtlePluginInit export, skipped", f.c_str());
            FreeLibrary(m);
            continue;
        }
        g_plugins.push_back({f.substr(0, f.size() - 4), m});
        int rc;
        {
            Scope s(g_plugins.back().name);
            rc = init(&g_api);
        }
        if (rc != 0) {
            LOG("plugins: %s: init returned %d, unloaded", f.c_str(), rc);
            // drop anything it registered before failing
            const std::string& n = g_plugins.back().name;
            auto drop = [&](std::vector<Cb>& v) {
                v.erase(std::remove_if(v.begin(), v.end(), [&](const Cb& c) { return c.owner == n; }), v.end());
            };
            drop(g_tick);
            drop(g_present);
            for (auto* t : g_tabs)
                if (t->owner == n) menu::RemoveTabUser(t);
            g_plugins.pop_back();
            FreeLibrary(m);
            continue;
        }
        LOG("plugins: loaded %s", f.c_str());
    }
}

void OnTick() {
    if (!g_tick.empty()) Run(g_tick);
}

void OnPresent() {
    if (!g_present.empty()) Run(g_present);
}

}  // namespace plugins
