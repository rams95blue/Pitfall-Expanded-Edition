#include "studio.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../game/levellist.h"
#include "../ui/menu.h"
#include "analysis.h"
#include "archive.h"
#include "campaign.h"
#include "extended.h"
#include "leveldoc.h"
#include "mesh.h"
#include "script.h"
#include "viewport.h"

namespace studio {
namespace {

std::string g_game;
IDirect3DDevice9* g_dev = nullptr;
std::function<void()> g_play;
Archive g_arc;
bool g_arcTried = false;

struct LevelEntry {
    std::string name, title;
    uint32_t hash;
    bool proto;
    int kind;  // 0 story, 1 unused, 2 prototype
};
std::vector<LevelEntry> g_levels;

std::unique_ptr<LevelDoc> g_doc;
Mesh g_mesh;
bool g_meshOk = false;
std::string g_meshErr;
Viewport g_view;
Ref g_sel;
std::string g_msg;
std::vector<Finding> g_findings;
bool g_findingsStale = true;

// palette: another level to take objects from
std::unique_ptr<LevelDoc> g_src;
int g_srcIdx = -1;
int g_cat = 0;
char g_filter[64] = "", g_srcFilter[64] = "", g_levelFilter[64] = "";

// scripts
int g_script = -1;
std::vector<char> g_scriptBuf;
std::string g_scriptErr;

float S() { return menu::Scale(); }

uint32_t HashOfName(const char* n) {
    if (n[0] == '#') return static_cast<uint32_t>(std::strtoul(n + 1, nullptr, 16));
    return Crc32Upper(n);
}

void BuildList() {
    g_levels.clear();
    for (int i = 0; i < levels::kKnownCount; ++i) g_levels.push_back({levels::kKnown[i], levels::kTitle[i], HashOfName(levels::kKnown[i]), false, 0});
    for (int i = 0; i < levels::kUnusedCount; ++i) g_levels.push_back({levels::kUnused[i], levels::kUnusedTitle[i], HashOfName(levels::kUnused[i]), false, 1});
    for (uint32_t h : g_arc.ProtoLevels()) {
        std::string nm, title;
        for (int i = 0; i < levels::kKnownCount; ++i)
            if (HashOfName(levels::kKnown[i]) == h) nm = levels::kKnown[i], title = levels::kTitle[i];
        for (int i = 0; nm.empty() && i < levels::kUnusedCount; ++i)
            if (HashOfName(levels::kUnused[i]) == h) nm = levels::kUnused[i], title = levels::kUnusedTitle[i];
        if (nm.empty()) {
            char b[12];
            std::snprintf(b, sizeof(b), "#%08x", static_cast<unsigned>(h));
            nm = title = b;
            if (const char* t = levels::DescTitle(h)) title = std::string(b) + "  " + t;
        }
        g_levels.push_back({nm, title + "  (Xbox prototype)", h, true, 2});
    }
}

bool EnsureArchive() {
    if (g_arc.IsOpen()) return true;
    if (g_arcTried) return false;
    g_arcTried = true;
    if (!g_arc.Open(g_game)) return false;
    BuildList();
    return true;
}

const char* Category(const std::string& c) {
    auto has = [&](const char* s) { return c.find(s) != std::string::npos; };
    if (has("Light") || has("Sun") || has("beam") || has("Glow")) return "Lights";
    if (has("Camera") || has("Lookat")) return "Cameras";
    if (has("Platform") || has("Ladder") || has("Vine") || has("Breakable") || has("Lever") || has("Door") || has("Swing") || has("Rope")) return "Platforms";
    if (has("Particle") || has("Effector") || has("Water") || has("Emit") || has("Sound") || has("Gas") || has("Fog") || has("Quicksand") || has("Cloth") ||
        has("Plant"))
        return "Effects & scenery";
    if (has("AreaBox") || has("Marker") || has("Reset") || has("Trigger") || has("Cinematic") || has("PlayerStart") || has("Well") || has("DatasetHelper") ||
        has("Treasure") || has("ProxAnim"))
        return "Logic & pickups";
    return "Characters";
}
const char* const kCats[] = {"All", "Characters", "Platforms", "Lights", "Effects & scenery", "Logic & pickups", "Cameras"};
ImU32 CatColor(const char* c) {
    if (!std::strcmp(c, "Characters")) return IM_COL32(240, 90, 80, 255);
    if (!std::strcmp(c, "Platforms")) return IM_COL32(90, 150, 255, 255);
    if (!std::strcmp(c, "Lights")) return IM_COL32(255, 230, 90, 255);
    if (!std::strcmp(c, "Cameras")) return IM_COL32(190, 190, 190, 255);
    if (!std::strcmp(c, "Logic & pickups")) return IM_COL32(220, 120, 255, 255);
    return IM_COL32(110, 220, 120, 255);
}

std::string Label(const LevelDoc& d, Ref r) {
    const Record* x = d.Get(r);
    char b[96];
    if (x && !x->name.empty()) return x->name;
    std::snprintf(b, sizeof(b), "#%08x", static_cast<unsigned>(d.HashOf(r)));
    return b;
}

void LoadScript(int i) {
    g_script = i;
    g_scriptErr.clear();
    g_scriptBuf.clear();
    leveldata::DsSection* s = g_doc ? g_doc->ds.Section("Scripts") : nullptr;
    if (!s || i < 0 || i >= static_cast<int>(s->entries.size())) return;
    std::string text, err;
    if (!Disassemble(s->entries[static_cast<size_t>(i)].data, text, err)) text = "; " + err + "\n";
    g_scriptBuf.assign(text.begin(), text.end());
    g_scriptBuf.resize(text.size() + 65536, 0);
}

void Open(const LevelEntry& e) {
    auto d = std::make_unique<LevelDoc>();
    std::string err;
    if (!d->Open(g_arc, e.name, e.hash, e.proto, err)) {
        g_msg = e.title + ": " + err;
        return;
    }
    d->title = e.title;
    g_doc = std::move(d);
    g_sel = {};
    g_script = -1;
    g_findingsStale = true;
    Bytes mb;
    g_meshErr.clear();
    if (!g_doc->WorldModel(mb)) g_arc.Read("Models", g_doc->hash, mb);  // a level without a dataset of its own
    g_meshOk = !mb.empty() && g_mesh.Read(mb.data(), mb.size(), g_meshErr);
    if (!g_meshOk && g_meshErr.empty()) g_meshErr = "no world model in the dataset";
    g_view.SetMesh(g_meshOk ? &g_mesh : nullptr);
    g_msg = "Opened " + e.title + " from " + g_doc->source + ".";
}

void WriteIni(const char* key, const std::string& v) { WritePrivateProfileStringA("Debug", key, v.c_str(), (g_game + "ptlefix.ini").c_str()); }

std::string BootName(const LevelDoc& d) { return d.proto ? "proto:" + d.name : d.name; }

// ---------------------------------------------------------------- panels
void LevelList(float h) {
    ImGui::BeginChild("levels", ImVec2(std::min(270 * S(), ImGui::GetContentRegionAvail().x * 0.28f), h), true);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##lf", "filter levels", g_levelFilter, sizeof(g_levelFilter));
    static const char* const kKinds[] = {"Story levels", "Unused levels", "Xbox prototype"};
    for (int k = 0; k < 3; ++k) {
        ImGui::SeparatorText(kKinds[k]);
        int shown = 0;
        for (const LevelEntry& e : g_levels) {
            if (e.kind != k) continue;
            if (g_levelFilter[0]) {
                std::string a = e.title, f = g_levelFilter;
                std::transform(a.begin(), a.end(), a.begin(), ::tolower);
                std::transform(f.begin(), f.end(), f.begin(), ::tolower);
                if (a.find(f) == std::string::npos) continue;
            }
            ++shown;
            const bool cur = g_doc && g_doc->hash == e.hash && g_doc->proto == e.proto;
            if (ImGui::Selectable((e.title + "##" + std::to_string(e.hash) + (e.proto ? "p" : "")).c_str(), cur)) Open(e);
        }
        if (!shown && k == 2) ImGui::TextDisabled("Import them: Mods > From the Xbox prototype.");
    }
    // ptfextended: the cut-content debug map (extended.h)
    ImGui::SeparatorText("New levels");
    static int built = -1;
    if (built < 0) built = ExtendedBuilt(g_arc) ? 1 : 0;
    if (ImGui::Button(built ? "Build ptfextended again" : "Build ptfextended")) {
        std::string log;
        built = BuildExtended(g_arc, log) ? 1 : built;
        g_msg = log;
    }
    menu::Help("ptfextended: a debug map of its own with what the game cut, made from your game files on the ruins of the\n"
               "developers' test level \"0 - justin\": the mole (an enemy that throws dynamite, only in the unused Sled Run\n"
               "variant, with his voice lines), the save point object (only in \"0 - jacobm\") and effects only the Xbox\n"
               "prototype uses, around the start point. Saved as the mod pack \"PTF Extended\"; in the game: F1 > Tuning >\n"
               "Maps > Play ptfextended (start the game after building it).");
    if (built == 1) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Remove##ext")) {
            std::string m;
            RemoveExtended(g_arc, m);
            g_msg = m, built = 0;
        }
    }
    ImGui::EndChild();
}

void Inspector() {
    LevelDoc& d = *g_doc;
    const Record* r = d.Get(g_sel);
    if (!r) {
        ImGui::TextDisabled("Pick an object in the view or the list.");
        return;
    }
    const Group& g = d.groups[static_cast<size_t>(g_sel.group)];
    ImGui::Text("%s", Label(d, g_sel).c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s v%d   hash %08x   %u bytes", g.cls.c_str(), g.version, static_cast<unsigned>(d.HashOf(g_sel)), static_cast<unsigned>(r->data.size()));
    ImGui::PopStyleColor();
    float p[3];
    if (d.Position(g_sel, p)) {
        ImGui::TextUnformatted(r->posOff >= 0 ? "Position (drag or type)" : "Position (read only: its place in the record is not known)");
        ImGui::SetNextItemWidth(-1);
        if (r->posOff >= 0) {
            if (ImGui::DragFloat3("##pos", p, 0.1f, 0, 0, "%.2f")) d.SetPosition(g_sel, p);
        } else {
            ImGui::InputFloat3("##pos", p, "%.2f", ImGuiInputTextFlags_ReadOnly);
        }
        if (ImGui::Button("Look at it")) g_view.FrameOn(p, 4);
        ImGui::SameLine();
    }
    if (ImGui::Button("Duplicate")) {
        float at[3];
        const bool hp = d.Position(g_sel, at);
        if (hp) at[0] += 3;
        g_sel = d.Duplicate(g_sel, hp ? at : nullptr);
        g_findingsStale = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Remove")) {
        d.Remove(g_sel);
        g_sel = {};
        g_findingsStale = true;
        return;
    }
    if (ImGui::TreeNode("Record bytes")) {
        std::string hex;
        char b[8];
        for (size_t i = 0; i < r->data.size() && i < 512; ++i) {
            std::snprintf(b, sizeof(b), "%02X%s", r->data[i], (i % 16 == 15) ? "\n" : " ");
            hex += b;
        }
        ImGui::TextUnformatted(hex.c_str());
        ImGui::TreePop();
    }
}

void ObjectList(float h) {
    LevelDoc& d = *g_doc;
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##of", "filter objects (name or kind)", g_filter, sizeof(g_filter));
    ImGui::BeginChild("objs", ImVec2(0, h), true);
    std::string f = g_filter;
    std::transform(f.begin(), f.end(), f.begin(), ::tolower);
    for (Ref r : d.All()) {
        const std::string cls = d.groups[static_cast<size_t>(r.group)].cls;
        const std::string lab = Label(d, r);
        if (!f.empty()) {
            std::string a = lab + " " + cls;
            std::transform(a.begin(), a.end(), a.begin(), ::tolower);
            if (a.find(f) == std::string::npos) continue;
        }
        const bool sel = g_sel.group == r.group && g_sel.record == r.record;
        ImGui::PushStyleColor(ImGuiCol_Text, CatColor(Category(cls)));
        ImGui::TextUnformatted("*");
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Selectable((lab + "  (" + cls + ")##" + std::to_string(r.group) + "_" + std::to_string(r.record)).c_str(), sel)) {
            g_sel = r;
            float p[3];
            if (d.Position(r, p)) g_view.FrameOn(p, 4);
        }
    }
    ImGui::EndChild();
}

void ViewTab() {
    LevelDoc& d = *g_doc;
    const float avail = ImGui::GetContentRegionAvail().x, h = ImGui::GetContentRegionAvail().y;
    const float side = std::min(340 * S(), avail * 0.42f);
    std::vector<Marker> markers;
    std::vector<std::string> labels;
    std::vector<Ref> refs = d.All();
    labels.reserve(refs.size());
    for (size_t i = 0; i < refs.size(); ++i) {
        Marker m;
        if (!d.Position(refs[i], m.pos)) continue;
        const std::string& cls = d.groups[static_cast<size_t>(refs[i].group)].cls;
        if (g_cat && std::strcmp(Category(cls), kCats[g_cat])) continue;
        labels.push_back(Label(d, refs[i]) + "  (" + cls + ")");
        m.color = CatColor(Category(cls));
        m.id = static_cast<int>(i);
        m.label = nullptr;
        markers.push_back(m);
    }
    for (size_t i = 0, j = 0; i < markers.size(); ++i) markers[i].label = labels[j++].c_str();
    int selId = -1;
    for (size_t i = 0; i < refs.size(); ++i)
        if (refs[i].group == g_sel.group && refs[i].record == g_sel.record) selId = static_cast<int>(i);
    ImGui::BeginGroup();
    ImGui::SetNextItemWidth(160 * S());
    ImGui::Combo("show", &g_cat, kCats, IM_ARRAYSIZE(kCats));
    ImGui::SameLine();
    if (ImGui::SmallButton("Whole level")) g_view.Frame();
    ImGui::SameLine();
    menu::Help("Drag: turn around.  Right drag: pan.  Wheel: zoom.\nClick a marker to pick it; Ctrl+drag moves the picked object (at its height).\n"
               "Marker colours: red characters, blue platforms, yellow lights, green effects and scenery,\npurple logic and pickups, grey cameras.");
    if (!g_meshOk) ImGui::TextColored(ImVec4(0.62f, 0.38f, 0.02f, 1), "No world model shown: %s", g_meshErr.c_str());
    const int hit = g_view.Draw(avail - side - 12 * S(), ImGui::GetContentRegionAvail().y, markers, selId, [&](int id, const float* p) {
        d.SetPosition(refs[static_cast<size_t>(id)], p);
    });
    if (hit >= 0) g_sel = refs[static_cast<size_t>(hit)];
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::BeginChild("insp", ImVec2(side, std::min(210 * S(), h * 0.45f)), true);
    Inspector();
    ImGui::EndChild();
    ImGui::SetNextItemWidth(side);
    ObjectList(std::max(60.f, ImGui::GetContentRegionAvail().y - 30 * S()));
    ImGui::EndGroup();
}

void AddTab() {
    LevelDoc& d = *g_doc;
    ImGui::TextWrapped("Bring objects in from any level (story, unused or the prototype's): each comes with every resource it needs "
                       "from its level (models, animations, scripts, sounds). They are placed at the centre of the 3D view.");
    ImGui::SetNextItemWidth(360 * S());
    const char* cur = g_srcIdx >= 0 && g_srcIdx < static_cast<int>(g_levels.size()) ? g_levels[static_cast<size_t>(g_srcIdx)].title.c_str() : "pick a level";
    if (ImGui::BeginCombo("from", cur)) {
        for (size_t i = 0; i < g_levels.size(); ++i)
            if (ImGui::Selectable(g_levels[i].title.c_str(), static_cast<int>(i) == g_srcIdx)) {
                g_srcIdx = static_cast<int>(i);
                auto s = std::make_unique<LevelDoc>();
                std::string err;
                if (s->Open(g_arc, g_levels[i].name, g_levels[i].hash, g_levels[i].proto, err)) g_src = std::move(s);
                else g_msg = err, g_src.reset();
            }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160 * S());
    ImGui::Combo("kind", &g_cat, kCats, IM_ARRAYSIZE(kCats));
    ImGui::SetNextItemWidth(360 * S());
    ImGui::InputTextWithHint("##sf", "filter", g_srcFilter, sizeof(g_srcFilter));
    if (!g_src) return;
    ImGui::BeginChild("pal", ImVec2(0, ImGui::GetContentRegionAvail().y), true);
    std::string f = g_srcFilter;
    std::transform(f.begin(), f.end(), f.begin(), ::tolower);
    for (Ref r : g_src->All()) {
        const std::string& cls = g_src->groups[static_cast<size_t>(r.group)].cls;
        if (g_cat && std::strcmp(Category(cls), kCats[g_cat])) continue;
        const std::string lab = Label(*g_src, r);
        if (!f.empty()) {
            std::string a = lab + " " + cls;
            std::transform(a.begin(), a.end(), a.begin(), ::tolower);
            if (a.find(f) == std::string::npos) continue;
        }
        ImGui::PushID(r.group * 100000 + r.record);
        if (ImGui::SmallButton("Add")) {
            float at[3];
            g_view.Target(at);
            std::string log;
            const Ref n = d.Import(*g_src, r, at, log);
            g_msg = log;
            if (n.group >= 0) g_sel = n, g_findingsStale = true;
        }
        ImGui::SameLine();
        ImGui::TextColored(ImColor(CatColor(Category(cls))), "%s", lab.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", cls.c_str());
        ImGui::PopID();
    }
    ImGui::EndChild();
}

int TextResize(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* v = static_cast<std::vector<char>*>(data->UserData);
        v->resize(static_cast<size_t>(data->BufTextLen) + 1);
        data->Buf = v->data();
    }
    return 0;
}

void ScriptsTab() {
    LevelDoc& d = *g_doc;
    leveldata::DsSection* s = d.ds.Section("Scripts");
    if (!s || s->entries.empty()) {
        ImGui::TextDisabled("This level's dataset has no scripts.");
        return;
    }
    ImGui::BeginChild("slist", ImVec2(230 * S(), 0), true);
    for (size_t i = 0; i < s->entries.size(); ++i) {
        std::string n = ScriptName(s->entries[i].data);
        if (n.empty()) {
            char b[12];
            std::snprintf(b, sizeof(b), "%08x", static_cast<unsigned>(s->entries[i].hash));
            n = b;
        }
        if (ImGui::Selectable((n + "##" + std::to_string(i)).c_str(), static_cast<int>(i) == g_script)) LoadScript(static_cast<int>(i));
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (g_script < 0 || g_script >= static_cast<int>(s->entries.size())) {
        ImGui::TextWrapped("Pick a script. They are the level's logic (doors, cutscenes, enemies' triggers, where Harry starts...), compiled: "
                           "shown here as the game's commands, editable, and put back together when applied. Calls name the game's "
                           "functions (1043 of them; write CALL Name or CALL table:index).");
    } else {
        if (ImGui::Button("Apply to the level")) {
            Bytes out;
            std::string err;
            const std::string text(g_scriptBuf.data());
            if (Assemble(text, s->entries[static_cast<size_t>(g_script)].data, out, err)) {
                s->entries[static_cast<size_t>(g_script)].data = out;
                d.dirty = true;
                g_scriptErr = "Applied (" + std::to_string(out.size()) + " bytes). Save the copy to keep it.";
            } else {
                g_scriptErr = err;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload")) LoadScript(g_script);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", g_scriptErr.c_str());
        static char fn[64] = "";
        ImGui::SetNextItemWidth(200 * S());
        ImGui::InputTextWithHint("##fn", "find a game function", fn, sizeof(fn));
        if (fn[0]) {
            ImGui::SameLine();
            std::string list;
            for (uint32_t id : FindFuncs(fn, 6)) list += FuncSignature(id) + "   ";
            ImGui::TextDisabled("%s", list.c_str());
        }
        ImGui::InputTextMultiline("##src", g_scriptBuf.data(), g_scriptBuf.size(), ImVec2(-1, ImGui::GetContentRegionAvail().y),
                                  ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_AllowTabInput, TextResize, &g_scriptBuf);
    }
    ImGui::EndGroup();
}

void CheckTab() {
    LevelDoc& d = *g_doc;
    if (g_findingsStale) {
        float c[3];
        g_view.Target(c);
        g_findings = Check(g_arc, d, c);
        g_findingsStale = false;
    }
    if (ImGui::Button("Check again")) g_findingsStale = true;
    ImGui::SameLine();
    if (ImGui::Button("Repair in the game")) {
        WriteIni("BootOnce", BootName(d));
        WriteIni("RepairMap", BootName(d));
        WriteIni("RepairTries", "0");
        if (g_play) g_play();
        g_msg = "The game starts in " + d.name + "; when it crashes, the object it crashed in is left out and it starts again (12 tries at most). "
                "Come back here and check again afterwards.";
    }
    menu::Help("Brute force: the game loads the level; on a crash it notes the object being read or run, leaves it out (mods\\repair),\n"
               "and starts itself again straight into the level, until it loads and stays up a minute. The edited copy is used when there is one.");
    if (g_findings.empty()) ImGui::TextColored(ImVec4(0.15f, 0.5f, 0.15f, 1), "Nothing found.");
    for (size_t i = 0; i < g_findings.size(); ++i) {
        Finding& f = g_findings[i];
        const ImVec4 col = f.severity == 2 ? ImVec4(0.72f, 0.12f, 0.08f, 1) : f.severity == 1 ? ImVec4(0.62f, 0.38f, 0.02f, 1) : ImGui::GetStyleColorVec4(ImGuiCol_Text);
        ImGui::PushID(static_cast<int>(i));
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextWrapped("%s", f.text.c_str());
        ImGui::PopStyleColor();
        if (f.fix) {
            ImGui::Indent();
            if (ImGui::Button(f.fixLabel.c_str())) {
                std::string m;
                f.fix(d, m);
                g_msg = m;
                g_findingsStale = true;
            }
            ImGui::Unindent();
        }
        ImGui::Spacing();
        ImGui::PopID();
    }
}

}  // namespace

void SetGameDir(const std::string& dir) { g_game = dir; }
void SetDevice(IDirect3DDevice9* dev) {
    g_dev = dev;
    g_view.SetDevice(dev);
}
void OnDeviceLost() { g_view.ReleaseDeviceObjects(); }
void SetPlay(std::function<void()> play) { g_play = std::move(play); }

void Tab() {
    if (!EnsureArchive()) {
        ImGui::TextWrapped("The game's archives (Game\\data\\index.ind) were not found next to the launcher.");
        return;
    }
    // test hook: PTLEFIX_STUDIO=<level>[,<tab 0-3>[,proto]] opens a level at the start
    static int autoTab = -1;
    static bool autoDone = false;
    if (!autoDone) {
        autoDone = true;
        char v[64];
        if (GetEnvironmentVariableA("PTLEFIX_STUDIO", v, sizeof(v))) {
            std::string a = v;
            const bool proto = a.find(",proto") != std::string::npos;
            const size_t c = a.find(',');
            if (c != std::string::npos) autoTab = std::atoi(a.c_str() + c + 1), a = a.substr(0, c);
            for (const LevelEntry& e : g_levels)
                if (e.name == a && e.proto == proto) Open(e);
            // ",import=<level>:<object name>": that object brought in next to the start point, the copy saved
            const size_t im = std::string(v).find(",import=");
            if (g_doc && im != std::string::npos) {
                const std::string spec = std::string(v).substr(im + 8);
                const size_t colon = spec.find(':');
                const std::string lv = spec.substr(0, colon), on = spec.substr(colon + 1);
                float at[3] = {0, 0, 0};
                for (Ref r : g_doc->All())
                    if (g_doc->groups[static_cast<size_t>(r.group)].cls == "EIPlayerStart") g_doc->Position(r, at);
                at[0] += 3;
                LevelDoc src;
                std::string err;
                for (const LevelEntry& e : g_levels)
                    if (e.name == lv && !e.proto && src.Open(g_arc, e.name, e.hash, false, err))
                        for (Ref r : src.All())
                            if (Label(src, r) == on) {
                                g_sel = g_doc->Import(src, r, at, g_msg);
                                std::string m;
                                g_doc->SaveCopy(g_arc, m);
                                g_msg += " " + m;
                                break;
                            }
                FILE* f = std::fopen((g_game + "studio_test.txt").c_str(), "w");
                if (f) std::fprintf(f, "%s\n", g_msg.c_str()), std::fclose(f);
            }
            if (g_doc && std::string(v).find(",sel") != std::string::npos)
                for (Ref r : g_doc->All()) {
                    float p[3];
                    if (!std::strcmp(Category(g_doc->groups[static_cast<size_t>(r.group)].cls), "Characters") && g_doc->Position(r, p)) {
                        g_sel = r;
                        g_view.FrameOn(p, 6);
                        break;
                    }
                }
            if (g_doc && std::string(v).find(",script") != std::string::npos) LoadScript(1);
            // ",bring": the missing resources brought in and the copy saved
            if (g_doc && std::string(v).find(",bring") != std::string::npos) {
                float c[3] = {0, 0, 0};
                for (Finding& f : Check(g_arc, *g_doc, c))
                    if (f.fix && f.fixLabel == "Bring them in") f.fix(*g_doc, g_msg);
                std::string m;
                g_doc->SaveCopy(g_arc, m);
                g_msg += " " + m;
            }
        }
    }
    const float h = ImGui::GetContentRegionAvail().y;
    LevelList(h);
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (!g_doc) {
        ImGui::TextWrapped("Pick a level on the left: every level of the game can be opened here, the unused ones and the Xbox "
                           "prototype's too. Changes are saved to a copy (a mod pack, Mods > Edited <level>); the game's files "
                           "are never written.");
        if (!g_msg.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", g_msg.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::EndGroup();
        return;
    }
    LevelDoc& d = *g_doc;
    ImGui::Text("%s%s", d.title.c_str(), d.dirty ? "  (changed)" : "");
    ImGui::SameLine();
    ImGui::TextDisabled("from %s", d.source.c_str());
    if (ImGui::Button("Save the copy")) {
        std::string m;
        d.SaveCopy(g_arc, m);
        g_msg = m;
    }
    menu::Help("Writes the edited level to a copy the game loads instead of its own: Game\\mods\\packs\\Edited <level> (on and off in Mods),\n"
               "or for the prototype's levels mods\\ports\\proto\\<hash>-edit. The game's files are never written.");
    ImGui::SameLine();
    if (ImGui::Button("Play it")) {
        if (d.dirty) {
            std::string m;
            d.SaveCopy(g_arc, m);
        }
        WriteIni("BootOnce", BootName(d));
        if (g_play) g_play();
        g_msg = "The game starts straight in " + d.name + ".";
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!d.fromCopy);
    if (ImGui::Button("Back to the game's own")) {
        std::string m;
        d.DeleteCopy(g_arc, m);
        g_msg = m;
        for (const LevelEntry& e : g_levels)
            if (e.hash == d.hash && e.proto == d.proto) {
                const std::string keep = g_msg;
                Open(e);
                g_msg = keep;
                break;
            }
    }
    ImGui::EndDisabled();
    if (!g_msg.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", g_msg.c_str());
        ImGui::PopStyleColor();
    }
    if (!g_doc) {
        ImGui::EndGroup();
        return;
    }
    if (ImGui::BeginTabBar("studio")) {
        if (ImGui::BeginTabItem("3D view and objects", nullptr, autoTab == 0 ? ImGuiTabItemFlags_SetSelected : 0)) {
            ViewTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Add objects", nullptr, autoTab == 1 ? ImGuiTabItemFlags_SetSelected : 0)) {
            AddTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Scripts", nullptr, autoTab == 2 ? ImGuiTabItemFlags_SetSelected : 0)) {
            ScriptsTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Check and repair", nullptr, autoTab == 3 ? ImGuiTabItemFlags_SetSelected : 0)) {
            CheckTab();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
        autoTab = -1;
    }
    ImGui::EndGroup();
}


// ---------------------------------------------------------------- campaigns
void CampaignTab() {
    static std::vector<Campaign> list;
    static bool listed = false;
    static int sel = 0;
    static std::vector<std::string> check;
    static int checkFor = -1, problems = 0;
    static std::string msg;
    static char newName[64] = "My campaign";
    static int mapPick = 0;
    if (!listed) list = Campaigns(g_game), listed = true, checkFor = -1;
    ImGui::TextWrapped("A campaign is your own maps linked by level exits: Game\\mods\\campaigns\\<name>\\ holds its .map files "
                       "(made in the Map Editor) and campaign.ini (title, start map, order). In a map, a level exit is a "
                       "trigger_changelevel brush (Map Editor: Tools > Make level exit) whose \"map\" key names the map it goes to "
                       "and \"spawn\" the arrival point there (an info_teleport_destination with that targetname). Play builds "
                       "every map and starts the game in the first; your own slots u01..u08 are left alone.");
    const std::string playing = PlayingCampaign(g_game);
    if (!playing.empty()) {
        ImGui::TextColored(ImVec4(0.15f, 0.5f, 0.15f, 1), "Set up to play: %s", playing.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Stop playing it")) StopCampaign(g_game, msg);
        menu::Help("Takes the built campaign out (Game\\mods\\packs\\Campaign): the game starts as usual again.\n"
                   "The campaign's own folder and maps stay.");
    }
    ImGui::Separator();
    const float h = ImGui::GetContentRegionAvail().y - 2 * ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("camps", ImVec2(std::min(260 * S(), ImGui::GetContentRegionAvail().x * 0.3f), h), true);
    for (size_t i = 0; i < list.size(); ++i)
        if (ImGui::Selectable((list[i].title + "##" + list[i].name).c_str(), sel == static_cast<int>(i))) sel = static_cast<int>(i), checkFor = -1, mapPick = 0;
    if (list.empty()) ImGui::TextDisabled("No campaigns yet: make one below.");
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("camp", ImVec2(0, h), true);
    if (sel >= 0 && sel < static_cast<int>(list.size())) {
        const Campaign& c = list[static_cast<size_t>(sel)];
        if (checkFor != sel) check = CheckCampaign(c, &problems), checkFor = sel;
        ImGui::Text("%s", c.title.c_str());
        if (!c.description.empty()) ImGui::TextWrapped("%s", c.description.c_str());
        ImGui::TextDisabled("%s  -  %zu map(s), starts in %s", c.dir.c_str(), c.maps.size(), c.start.c_str());
        ImGui::BeginDisabled(problems > 0 || c.maps.empty());
        if (ImGui::Button("Play")) {
            std::string boot, log;
            if (!EnsureArchive()) {
                msg = "The game's archives can't be read.";
            } else if (BuildCampaign(g_arc, c, boot, log)) {
                WriteIni("BootOnce", boot);
                msg = log + "Starting the game in " + c.start + ".";
                if (g_play) g_play();
            } else {
                msg = log;
            }
        }
        ImGui::EndDisabled();
        menu::Help("Builds every map of the campaign (Game\\mods\\packs\\Campaign) and starts the game in its first map.\n"
                   "Exits take you from map to map. The campaign stays set up (the game's map list: camp01..) until\n"
                   "\"Stop playing it\" or another campaign is played.");
        ImGui::SameLine();
        if (ImGui::Button("Check again")) checkFor = -1, list = Campaigns(g_game);
        ImGui::SameLine();
        if (ImGui::Button("Open its folder")) ShellExecuteA(nullptr, "open", c.dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (!c.maps.empty()) {
            ImGui::SetNextItemWidth(200 * S());
            if (mapPick >= static_cast<int>(c.maps.size())) mapPick = 0;
            if (ImGui::BeginCombo("##cmap", c.maps[static_cast<size_t>(mapPick)].c_str())) {
                for (size_t i = 0; i < c.maps.size(); ++i)
                    if (ImGui::Selectable(c.maps[i].c_str(), mapPick == static_cast<int>(i))) mapPick = static_cast<int>(i);
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Edit in the Map Editor")) {
                char self[MAX_PATH] = "";
                GetModuleFileNameA(nullptr, self, MAX_PATH);
                std::string dir = self;
                dir = dir.substr(0, dir.find_last_of("\\/") + 1);
                std::string exe = dir + "PTLE Map Editor.exe";
                if (GetFileAttributesA(exe.c_str()) == INVALID_FILE_ATTRIBUTES) exe = g_game + "PTLE Map Editor.exe";
                const std::string arg = "\"" + c.dir + c.maps[static_cast<size_t>(mapPick)] + ".map\"";
                if (reinterpret_cast<INT_PTR>(ShellExecuteA(nullptr, "open", exe.c_str(), arg.c_str(), nullptr, SW_SHOWNORMAL)) <= 32)
                    msg = "The Map Editor (PTLE Map Editor.exe) wasn't found next to the launcher or in the Game folder.";
            }
        }
        ImGui::Separator();
        ImGui::Text(problems ? "Problems: %d" : "Links", problems);
        for (const std::string& l : check) {
            if (!l.empty() && l[0] == '!') ImGui::TextColored(ImVec4(0.72f, 0.12f, 0.08f, 1), "%s", l.c_str());
            else ImGui::TextUnformatted(l.c_str());
        }
    }
    ImGui::EndChild();
    ImGui::SetNextItemWidth(220 * S());
    ImGui::InputText("##newcamp", newName, sizeof(newName));
    ImGui::SameLine();
    if (ImGui::Button("New campaign")) {
        NewCampaign(g_game, newName, msg);
        listed = false;
    }
    menu::Help("Makes Game\\mods\\campaigns\\<name>\\ with two small rooms whose gates lead to each other, ready to play\n"
               "and to change in the Map Editor (more maps: save them in that folder).");
    if (!msg.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", msg.c_str());
        ImGui::PopStyleColor();
    }
}

}  // namespace studio
