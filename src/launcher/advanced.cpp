// Launcher > Advanced (shown with the footer's "Advanced settings" box): every setting of
// ptlefix.ini, also the ones no tab shows (tuning values, debug and test switches, per-map look
// overrides, hidden extras), grouped by section with the ini's own explanations as tooltips. An
// edit is written at once (the other tabs' changes are saved first, and the settings read back).
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../ui/menu.h"
#include "ini_keys.h"

namespace advanced {
namespace {

struct Key {
    std::string name, value, help;
    char buf[256];
};
struct Section {
    std::string name, help;
    std::vector<Key> keys;
};
std::vector<Section> g_secs;
std::string g_ini;
bool (*g_saveAll)() = nullptr;
char g_filter[64] = "";
std::string g_msg;
FILETIME g_stamp = {};

std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

FILETIME Stamp() {
    WIN32_FILE_ATTRIBUTE_DATA d = {};
    GetFileAttributesExA(g_ini.c_str(), GetFileExInfoStandard, &d);
    return d.ftLastWriteTime;
}

void Parse() {
    g_secs.clear();
    FILE* f = std::fopen(g_ini.c_str(), "rb");
    if (!f) return;
    std::string help;
    char line[2048];
    while (std::fgets(line, sizeof(line), f)) {
        const std::string t = Trim(line);
        if (t.empty()) {
            help.clear();
            continue;
        }
        if (t[0] == ';' || t[0] == '#') {
            help += (help.empty() ? "" : "\n") + Trim(t.substr(1));
            continue;
        }
        if (t[0] == '[') {
            Section s;
            s.name = t.substr(1, t.find(']') - 1);
            s.help = help;
            g_secs.push_back(s);
            help.clear();
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string::npos || g_secs.empty()) continue;
        Key k;
        k.name = Trim(t.substr(0, eq));
        k.value = Trim(t.substr(eq + 1));
        k.help = help;
        lstrcpynA(k.buf, k.value.c_str(), sizeof(k.buf));
        g_secs.back().keys.push_back(k);
        help.clear();
    }
    std::fclose(f);
    // the keys the game reads that this ini doesn't have yet: listed as not set (their default)
    for (unsigned i = 0; i < kKnownKeyCount; ++i) {
        const KnownKey& kk = kKnownKeys[i];
        Section* sec = nullptr;
        for (Section& s : g_secs)
            if (s.name == kk.section) sec = &s;
        if (!sec) {
            Section ns;
            ns.name = kk.section;
            g_secs.push_back(ns);
            sec = &g_secs.back();
        }
        bool found = false;
        for (const Key& k : sec->keys)
            if (_stricmp(k.name.c_str(), kk.key) == 0) found = true;
        if (found) continue;
        Key k;
        k.name = kk.key;
        k.help = std::string(kk.help[0] ? kk.help : "") + (kk.help[0] ? "\n" : "") + "Not set: the default applies (read in " + kk.file + ").";
        k.buf[0] = 0;
        sec->keys.push_back(k);
    }
    g_stamp = Stamp();
}

bool Is01(const std::string& v) { return v == "0" || v == "1"; }

void Write(const Section& s, Key& k, const std::string& v) {
    if (g_saveAll) g_saveAll();  // the other tabs' unsaved changes first: they are read back below
    WritePrivateProfileStringA(s.name.c_str(), k.name.c_str(), v.c_str(), g_ini.c_str());
    k.value = v;
    lstrcpynA(k.buf, v.c_str(), sizeof(k.buf));
    LoadConfig(g_ini.c_str());
    menu::Snapshot();
    g_msg = "[" + s.name + "] " + k.name + " = " + v + " (saved)";
    g_stamp = Stamp();
}

bool Match(const std::string& a, const std::string& f) {
    std::string x = a, y = f;
    std::transform(x.begin(), x.end(), x.begin(), ::tolower);
    std::transform(y.begin(), y.end(), y.begin(), ::tolower);
    return x.find(y) != std::string::npos;
}

}  // namespace

void Init(const std::string& ini, bool (*saveAll)()) {
    g_ini = ini;
    g_saveAll = saveAll;
}

namespace {
bool g_inline = true;  // the explanations shown under each setting (else as tooltips)

// one section's keys as a table (filtered); explanations inline or as tooltips
void DrawKeys(Section& s, const std::string& f) {
    if (!ImGui::BeginTable("keys", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) return;
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.45f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.55f);
    for (size_t ki = 0; ki < s.keys.size(); ++ki) {
        Key& k = s.keys[ki];
        if (!(f.empty() || Match(s.name, f) || Match(k.name, f) || Match(k.help, f))) continue;
        ImGui::PushID(static_cast<int>(ki));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(k.name.c_str());
        if (!k.help.empty()) {
            if (g_inline) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::PushTextWrapPos(0);
                ImGui::TextUnformatted(k.help.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            } else if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", k.help.c_str());
            }
        }
        ImGui::TableNextColumn();
        if (Is01(k.value)) {
            bool v = k.value == "1";
            if (ImGui::Checkbox("##v", &v)) Write(s, k, v ? "1" : "0");
        } else {
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputText("##v", k.buf, sizeof(k.buf), ImGuiInputTextFlags_EnterReturnsTrue) ||
                (ImGui::IsItemDeactivatedAfterEdit() && k.value != k.buf))
                Write(s, k, k.buf);
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
}
void Refresh() {
    const FILETIME st = Stamp();
    if (g_secs.empty() || CompareFileTime(&st, &g_stamp) != 0) Parse();
}
}  // namespace

void Tab() {
    Refresh();
    ImGui::TextWrapped("Every setting in ptlefix.ini, the ones the other tabs show and the hidden ones (tuning values, "
                       "debug and test switches, per-map overrides, extras), with exact values. An edit is saved at once. "
                       "With Advanced on, every other tab also lists the hidden settings of its own part at its end.");
    ImGui::SetNextItemWidth(260 * menu::Scale());
    ImGui::InputTextWithHint("##advf", "filter (name, section or text)", g_filter, sizeof(g_filter));
    ImGui::SameLine();
    if (ImGui::Button("Reload")) Parse();
    ImGui::SameLine();
    ImGui::Checkbox("Explanations under each", &g_inline);
    if (!g_msg.empty()) ImGui::TextDisabled("%s", g_msg.c_str());
    if (g_secs.empty()) {
        ImGui::TextDisabled("ptlefix.ini was not found or is empty: Save once to write it.");
        return;
    }
    const std::string f = g_filter;
    for (size_t si = 0; si < g_secs.size(); ++si) {
        Section& s = g_secs[si];
        int shown = 0;
        for (const Key& k : s.keys)
            if (f.empty() || Match(s.name, f) || Match(k.name, f) || Match(k.help, f)) ++shown;
        if (!shown) continue;
        ImGui::PushID(static_cast<int>(si));
        char head[96];
        std::snprintf(head, sizeof(head), "%s  (%d)", s.name.c_str(), shown);
        if (ImGui::CollapsingHeader(head, f.empty() ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) {
            if (!s.help.empty()) ImGui::TextDisabled("%s", s.help.c_str());
            DrawKeys(s, f);
        }
        ImGui::PopID();
    }
}

// the end of the other tabs, with Advanced on: their sections' settings, every one
void TabExtra(const char* tab) {
    static const struct {
        const char* tab;
        const char* secs[8];
    } kMap[] = {
        {"Display", {"Display", "Widescreen"}},
        {"HUD", {"HUD"}},
        {"Graphics", {"Graphics", "Game", "Textures", "PostFX", "Jiggle"}},
        {"Controls", {"Controls", "Movement", "Gamepad", "Keyboard"}},
        {"Audio", {"Audio", "Reverb"}},
        {"System", {"System", "Mods", "Gameplay", "Dev", "TestMap", "Debug"}},
    };
    for (const auto& m : kMap) {
        if (std::strcmp(m.tab, tab) != 0) continue;
        Refresh();
        ImGui::Spacing();
        ImGui::SeparatorText("Advanced: every setting of this part");
        ImGui::TextDisabled("Exact values, the hidden ones too, saved at once (the explanations are the ini's).");
        for (const char* sn : m.secs) {
            if (!sn) break;
            for (size_t si = 0; si < g_secs.size(); ++si) {
                if (g_secs[si].name != sn) continue;
                ImGui::PushID(sn);
                char head[96];
                std::snprintf(head, sizeof(head), "[%s]  (%d)", sn, static_cast<int>(g_secs[si].keys.size()));
                if (ImGui::CollapsingHeader(head)) DrawKeys(g_secs[si], "");
                ImGui::PopID();
            }
        }
    }
}

}  // namespace advanced
