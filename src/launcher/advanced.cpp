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

void Tab() {
    const FILETIME st = Stamp();
    if (g_secs.empty() || CompareFileTime(&st, &g_stamp) != 0) Parse();
    ImGui::TextWrapped("Every setting in ptlefix.ini, the ones the other tabs show and the hidden ones (tuning values, "
                       "debug and test switches, per-map overrides, extras). An edit is saved at once. Hover a name for "
                       "what it does.");
    ImGui::SetNextItemWidth(260 * menu::Scale());
    ImGui::InputTextWithHint("##advf", "filter (name, section or text)", g_filter, sizeof(g_filter));
    ImGui::SameLine();
    if (ImGui::Button("Reload")) Parse();
    if (!g_msg.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", g_msg.c_str());
    }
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
            if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.45f);
                ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.55f);
                for (size_t ki = 0; ki < s.keys.size(); ++ki) {
                    Key& k = s.keys[ki];
                    if (!(f.empty() || Match(s.name, f) || Match(k.name, f) || Match(k.help, f))) continue;
                    ImGui::PushID(static_cast<int>(ki));
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(k.name.c_str());
                    if (!k.help.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", k.help.c_str());
                    ImGui::TableNextColumn();
                    if (Is01(k.value)) {
                        bool b = k.value == "1";
                        if (ImGui::Checkbox("##v", &b)) Write(s, k, b ? "1" : "0");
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
        }
        ImGui::PopID();
    }
}

}  // namespace advanced
