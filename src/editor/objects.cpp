// Map Editor > Tools > Game objects: every object of every level of the game (story, unused, the Xbox
// prototype's), browsed level by level, placed in the map as a point entity that the build brings in
// with everything it needs (mapbuild.cpp PutTemplates): "ptle_object" with "template" <level>:<name or
// Class#n> and "bring" (alone / linked / a radius: what it comes with in its level - the triggers and
// cameras that name it, the crocodile's quicksand, an idol's marker - names kept so their references
// and scripts still hold).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../studio/archive.h"
#include "../studio/leveldoc.h"
#include "app.h"
#include "backdrop.h"

namespace editor {
studio::Archive* BackdropArchive();
bool g_objectsOpen = false;
float Ui() { return ImGui::GetFontSize() / 13.0f; }  // the UI scale (the font follows it)

namespace {

struct Item {
    studio::Ref ref;
    std::string cls, name, spec;
    float pos[3] = {0, 0, 0};
    bool hasPos = false;
    int linked = 0;
};
struct Opened {
    std::string key, title, err;
    std::unique_ptr<studio::LevelDoc> doc;
    std::vector<Item> items;
    std::vector<std::string> classes;
};
Opened g_lv;
int g_pick = -1;
int g_levelPick = -1;
int g_bring = 1;  // 0 alone, 1 linked, 2 linked + nearby
float g_radius = 4.0f;

void OpenLevel(const BackdropLevel& L) {
    g_lv = Opened();
    g_pick = -1;
    g_lv.key = BackdropKey(L), g_lv.title = L.title;
    studio::Archive* a = BackdropArchive();
    if (!a) {
        g_lv.err = "the game's archives can't be read";
        return;
    }
    g_lv.doc = std::make_unique<studio::LevelDoc>();
    g_lv.doc->original = true;
    if (!g_lv.doc->Open(*a, L.name, L.hash, L.proto, g_lv.err)) {
        g_lv.doc.reset();
        return;
    }
    const studio::LevelDoc& d = *g_lv.doc;
    std::map<std::string, int> seen;
    for (studio::Ref r : d.All()) {
        Item it;
        it.ref = r;
        it.cls = d.groups[static_cast<size_t>(r.group)].cls;
        it.name = d.Get(r)->name;
        // by name when it's the only one of that name, else by its place in its class
        it.spec = g_lv.key + ":" + it.cls + "#" + std::to_string(r.record);
        it.hasPos = d.Position(r, it.pos);
        it.linked = static_cast<int>(d.Linked(r).size()) - 1;
        if (!seen.count(it.cls)) g_lv.classes.push_back(it.cls);
        ++seen[it.cls];
        g_lv.items.push_back(std::move(it));
    }
    std::sort(g_lv.classes.begin(), g_lv.classes.end());
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void Place(const Item& it, bool atOwn) {
    Entity e;
    e.Set("classname", "ptle_object");
    e.Set("template", it.spec);
    char b[32];
    if (g_bring == 0) e.Set("bring", "alone");
    else if (g_bring == 1) e.Set("bring", "linked");
    else std::snprintf(b, sizeof(b), "%g", g_radius), e.Set("bring", b);
    if (!it.name.empty()) e.Set("_note", it.cls + " " + it.name + " (" + g_lv.title + ")");
    else e.Set("_note", it.cls + " (" + g_lv.title + ")");
    // where it stands in its level: game units x 12 (a map built into that level in place)
    const mapcore::Vec3 o = atOwn ? mapcore::V(it.pos[0] * 12.0, it.pos[1] * 12.0, it.pos[2] * 12.0) : PlaceAhead();
    e.SetOrigin(o);
    g_app.doc.AddEntity(e, "Add " + it.cls);
    Say("added " + it.cls + (it.name.empty() ? "" : " " + it.name) + " from " + g_lv.title + ": the build brings it in");
}

}  // namespace

// the script's "objlevel <key> [filter]": the window open on that level (tests)
void GameObjectsOpen(const std::string& key, const std::string& filter) {
    g_objectsOpen = true;
    const std::vector<BackdropLevel>& lv = BackdropLevels(g_app.gameDir);
    for (size_t i = 0; i < lv.size(); ++i)
        if (BackdropKey(lv[i]) == key) {
            g_levelPick = static_cast<int>(i);
            OpenLevel(lv[i]);
            for (size_t k = 0; k < g_lv.items.size(); ++k)
                if (!filter.empty() && (g_lv.items[k].cls.find(filter) != std::string::npos || g_lv.items[k].name.find(filter) != std::string::npos)) {
                    g_pick = static_cast<int>(k);
                    break;
                }
        }
}

void GameObjectsWindow() {
    if (!g_objectsOpen) return;
    const float s = Ui();
    ImGui::SetNextWindowSize(ImVec2(940 * s, 640 * s), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.97f);
    if (!ImGui::Begin("Game objects", &g_objectsOpen)) {
        ImGui::End();
        return;
    }
    ImGui::TextWrapped("Every object of the game: pick a level, then an object (characters, enemies, platforms, triggers, "
                       "cameras, effects, pickups...), and place it. The build (Map > Build into the level, a campaign, a slot) "
                       "brings it in with everything it needs, and with what it comes with in its level when asked.");
    const std::vector<BackdropLevel>& lv = BackdropLevels(g_app.gameDir);
    if (lv.empty()) {
        ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "The game's archives (data\\index.ind) could not be read.");
        ImGui::End();
        return;
    }
    // levels
    ImGui::BeginChild("olevels", ImVec2(220 * s, 0), true);
    static char lf[48] = "";
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##lf", "filter levels", lf, sizeof(lf));
    static const char* kinds[] = {"Story", "Unused", "Xbox prototype"};
    for (int k = 0; k < 3; ++k) {
        bool header = false;
        for (size_t i = 0; i < lv.size(); ++i) {
            if (lv[i].kind != k) continue;
            if (lf[0] && Lower(lv[i].title).find(Lower(lf)) == std::string::npos) continue;
            if (!header) ImGui::SeparatorText(kinds[k]), header = true;
            if (ImGui::Selectable((lv[i].title + "##ol" + std::to_string(i)).c_str(), g_levelPick == static_cast<int>(i))) {
                g_levelPick = static_cast<int>(i);
                OpenLevel(lv[i]);
            }
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (!g_lv.doc) {
        if (!g_lv.err.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s: %s", g_lv.title.c_str(), g_lv.err.c_str());
        else ImGui::TextDisabled("Pick a level on the left.");
        ImGui::EndGroup();
        ImGui::End();
        return;
    }
    static char of[48] = "";
    static int cls = 0;
    ImGui::Text("%s: %d objects", g_lv.title.c_str(), static_cast<int>(g_lv.items.size()));
    ImGui::SetNextItemWidth(200 * s);
    ImGui::InputTextWithHint("##of", "filter (class or name)", of, sizeof(of));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220 * s);
    if (cls > static_cast<int>(g_lv.classes.size())) cls = 0;
    if (ImGui::BeginCombo("##ocls", cls == 0 ? "every class" : g_lv.classes[static_cast<size_t>(cls - 1)].c_str())) {
        if (ImGui::Selectable("every class", cls == 0)) cls = 0;
        for (size_t i = 0; i < g_lv.classes.size(); ++i)
            if (ImGui::Selectable(g_lv.classes[i].c_str(), cls == static_cast<int>(i + 1))) cls = static_cast<int>(i + 1);
        ImGui::EndCombo();
    }
    const float listH = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 5.5f;
    ImGui::BeginChild("oitems", ImVec2(0, std::max(120.0f, listH)), true);
    const std::string f = Lower(of);
    for (size_t i = 0; i < g_lv.items.size(); ++i) {
        const Item& it = g_lv.items[i];
        if (cls > 0 && it.cls != g_lv.classes[static_cast<size_t>(cls - 1)]) continue;
        if (!f.empty() && Lower(it.cls).find(f) == std::string::npos && Lower(it.name).find(f) == std::string::npos) continue;
        char lab[200];
        if (it.hasPos)
            std::snprintf(lab, sizeof(lab), "%-26s %-24s %8.1f %8.1f %7.1f%s##oi%u", it.cls.c_str(), it.name.empty() ? "-" : it.name.c_str(), it.pos[0], it.pos[1],
                          it.pos[2], it.linked ? "  +links" : "", static_cast<unsigned>(i));
        else
            std::snprintf(lab, sizeof(lab), "%-26s %-24s%s##oi%u", it.cls.c_str(), it.name.empty() ? "-" : it.name.c_str(), it.linked ? "  +links" : "",
                          static_cast<unsigned>(i));
        if (ImGui::Selectable(lab, g_pick == static_cast<int>(i), ImGuiSelectableFlags_AllowDoubleClick)) {
            g_pick = static_cast<int>(i);
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) Place(it, false);
        }
    }
    ImGui::EndChild();
    const bool ok = g_pick >= 0 && g_pick < static_cast<int>(g_lv.items.size());
    if (ok) {
        const Item& it = g_lv.items[static_cast<size_t>(g_pick)];
        // what comes with it
        std::vector<studio::Ref> with = g_lv.doc->Linked(it.ref);
        std::string w;
        for (size_t k = 1; k < with.size() && k < 8; ++k) {
            const studio::Record* x = g_lv.doc->Get(with[k]);
            w += (w.empty() ? "" : ", ") + g_lv.doc->groups[static_cast<size_t>(with[k].group)].cls + (x->name.empty() ? "" : " " + x->name);
        }
        int nearby = 0;
        if (g_bring == 2 && it.hasPos)
            for (const Item& o : g_lv.items) {
                if (!o.hasPos || &o == &it) continue;
                const float dx = o.pos[0] - it.pos[0], dy = o.pos[1] - it.pos[1], dz = o.pos[2] - it.pos[2];
                if (dx * dx + dy * dy + dz * dz <= g_radius * g_radius) ++nearby;
            }
        ImGui::TextWrapped("%s: %s", it.spec.c_str(), with.size() > 1 ? ("linked to " + w + (with.size() > 8 ? "..." : "")).c_str() : "nothing linked to it");
        ImGui::RadioButton("alone", &g_bring, 0);
        ImGui::SameLine();
        ImGui::RadioButton("with what it's linked to", &g_bring, 1);
        ImGui::SameLine();
        ImGui::RadioButton("and what stands within", &g_bring, 2);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110 * s);
        ImGui::SliderFloat("units##orad", &g_radius, 1.0f, 30.0f, "%.0f");
        if (g_bring == 2) {
            ImGui::SameLine();
            ImGui::TextDisabled("(%d there)", nearby);
        }
        if (ImGui::Button("Place in front of the camera")) Place(it, false);
        ImGui::SameLine();
        if (!it.hasPos) ImGui::BeginDisabled();
        if (ImGui::Button("Place where it stands in its level")) Place(it, true);
        if (!it.hasPos) ImGui::EndDisabled();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Its own position (game units x 12): for a map built into that level in place.");
    } else {
        ImGui::TextDisabled("Pick an object (double-click places it in front of the camera).");
    }
    ImGui::EndGroup();
    ImGui::End();
}

}  // namespace editor
