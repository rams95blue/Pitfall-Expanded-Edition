// PTLE Map Editor: the side panel. Properties of the selection (brushes, faces, entities and their
// keys), the materials, the list of entities, the map check, the undo history and the map's own
// settings (light).
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../mapcore/compile.h"
#include "../mapcore/materials.h"
#include "app.h"

namespace editor {

void Look3DAt(Vec3 lo, Vec3 hi);
void CmdBuild();

namespace {

using mapcore::V;

bool IsPoint(const Entity& e) { return !mapcore::BrushClass(e.Class()) && e.Class() != "worldspawn"; }

const char* const kClasses[] = {"light", "light_environment", "info_player_start", "info_teleport_destination", "info_null"};
const char* const kClassHelp[] = {
    "a point light: colour and brightness (the radius it reaches, in units)",
    "the sun: a light from a direction (pitch, angles), with the ambient light",
    "where Harry starts (one per map)",
    "an arrival point: a level exit (trigger_changelevel) of another map names it in its \"spawn\" key (give it a targetname)",
    "a marker (kept in the file, not used by the game)"};
const int kClassCount = 5;

void KeysTable(int idx);

bool MaterialPicker(const char* id, std::string& tex, float height) {
    bool chosen = false;
    static char filter[64] = "";
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "filter materials", filter, sizeof(filter));
    ImGui::BeginChild(id, ImVec2(0, height), ImGuiChildFlags_Borders);
    std::string f = filter;
    for (char& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto row = [&](const char* name, const char* note) {
        std::string n = name;
        for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (!f.empty() && n.find(f) == std::string::npos) return;
        ImGui::PushID(name);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetTextLineHeight();
        ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + h * 1.6f, p.y + h), MaterialColor(name, 1.0f));
        ImGui::Dummy(ImVec2(h * 1.7f, h));
        ImGui::SameLine();
        char lab[128];
        std::snprintf(lab, sizeof(lab), "%s%s", name, note);
        if (ImGui::Selectable(lab, tex == name, ImGuiSelectableFlags_AllowDoubleClick)) {
            tex = name;
            chosen = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            if (!chosen) chosen = true;
        }
        ImGui::PopID();
    };
    for (const mapcore::Material& m : mapcore::kMaterials) {
        const char* note = m.collision == 0x02 ? "  (climbable)" : m.collision == 0x05 ? "  (invisible wall)" : m.collision == 0x00 ? "  (no collision)" : "";
        row(m.name, note);
    }
    row("clip", "  (tool: collides, never drawn)");
    row("nodraw", "  (tool: not drawn)");
    row("skip", "  (tool: left out)");
    ImGui::EndChild();
    return chosen;
}

bool DragV3(const char* label, Vec3& v, float speed) {
    double a[3] = {v.x, v.y, v.z};
    ImGui::SetNextItemWidth(-70);
    const bool ch = ImGui::DragScalarN(label, ImGuiDataType_Double, a, 3, speed, nullptr, nullptr, "%.0f");
    if (ch) v = V(a[0], a[1], a[2]);
    return ch;
}

// ---------------------------------------------------------------- properties
void BrushProps() {
    Doc& doc = g_app.doc;
    const int nb = doc.SelectedBrushes();
    Vec3 lo, hi;
    doc.SelectionBounds(lo, hi);
    ImGui::Text("%d brush%s selected", nb, nb == 1 ? "" : "es");
    ImGui::TextDisabled("%g x %g x %g  (%.1f x %.1f x %.1f game units)", hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, (hi.x - lo.x) / 12, (hi.y - lo.y) / 12,
                        (hi.z - lo.z) / 12);
    // bounds as numbers: the selection is scaled / moved to them
    static Vec3 eLo, eHi;
    static bool editing = false;
    if (!editing) eLo = lo, eHi = hi;
    bool ch = DragV3("Min", eLo, static_cast<float>(Grid() / 4));
    const bool a1 = ImGui::IsItemActive();
    ch |= DragV3("Max", eHi, static_cast<float>(Grid() / 4));
    const bool a2 = ImGui::IsItemActive();
    if (ch && !editing) {
        editing = true;
        doc.Begin("Resize");
    }
    static Map base;
    static Vec3 baseLo, baseHi;
    if (ch) {
        if (base.ents.empty()) base = doc.map, baseLo = lo, baseHi = hi;
        mapcore::Xform x;
        for (int k = 0; k < 3; ++k) {
            if (eHi[k] - eLo[k] < 1) eHi[k] = eLo[k] + 1;
            const double w0 = baseHi[k] - baseLo[k];
            const double s = w0 > 1e-9 ? (eHi[k] - eLo[k]) / w0 : 1;
            x.a[k][k] = s;
            x.t[k] = eLo[k] - baseLo[k] * s;
        }
        doc.PreviewTransform(base, x);
    }
    if (editing && !a1 && !a2) editing = false, base = Map();
    // the shape of one box / ramp
    if (nb == 1) {
        Brush* one = nullptr;
        doc.ForSelectedBrushes([&](int, int, Brush& b) { one = &b; });
        Vec3 l, h;
        const int shape = one ? mapcore::Shape(*one, l, h) : -1;
        static const char* kinds[] = {"box", "ramp up to +x", "ramp up to -x", "ramp up to +y", "ramp up to -y"};
        ImGui::TextDisabled("shape: %s, %d faces", shape >= 0 ? kinds[shape] : "other", one ? static_cast<int>(one->faces.size()) : 0);
    }
    ImGui::Checkbox("Texture lock", &doc.texLock);
    ImGui::SameLine();
    ImGui::TextDisabled("(textures move with the brushes)");
    if (ImGui::Button("Carve")) CmdCarve();
    ImGui::SameLine();
    if (ImGui::Button("Hollow")) CmdHollow();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    double wall = g_app.set.hollowWall;
    if (ImGui::InputDouble("wall", &wall, 0, 0, "%.0f")) g_app.set.hollowWall = std::max(1.0, wall);
    if (ImGui::Button("Group")) doc.GroupSelection("func_group");
    ImGui::SameLine();
    if (ImGui::Button("Detail")) doc.GroupSelection("func_detail");
    ImGui::SameLine();
    if (ImGui::Button("To world")) doc.UngroupSelection();
    ImGui::SameLine();
    if (ImGui::Button("Level exit")) {
        doc.GroupSelection("trigger_changelevel");
        int ent = -1;
        doc.ForSelectedBrushes([&](int ei, int, Brush&) { ent = ei; });
        if (ent >= 0 && !doc.map.ents[static_cast<size_t>(ent)].Get("map")) doc.map.ents[static_cast<size_t>(ent)].Set("map", "");
    }
    ImGui::SameLine();
    if (ImGui::Button("Snap")) CmdSnapToGrid();
    if (ImGui::Button("Rotate 90 R")) CmdRotate(-90);
    ImGui::SameLine();
    if (ImGui::Button("Rotate 90 L")) CmdRotate(90);
    ImGui::SameLine();
    if (ImGui::Button("Flip H")) CmdFlip(false);
    ImGui::SameLine();
    if (ImGui::Button("Flip V")) CmdFlip(true);
    ImGui::TextDisabled("(rotate and flip in the 2D view last used)");
    {
        // the brushes' entity, when they are all of one that isn't the world: its keys
        int ent = -1;
        bool one = true;
        doc.ForSelectedBrushes([&](int ei, int, Brush&) { one = one && (ent < 0 || ent == ei), ent = ei; });
        if (one && ent >= 0 && doc.map.ents[static_cast<size_t>(ent)].Class() != "worldspawn") {
            const std::string c = doc.map.ents[static_cast<size_t>(ent)].Class();
            ImGui::SeparatorText((c + " (entity " + std::to_string(ent) + ")").c_str());
            if (c == "trigger_changelevel")
                ImGui::TextDisabled("A level exit: Harry stepping in goes to the map \"map\" names (another map of the campaign by its\n"
                                    "file name, a slot u01.., or a game level a04), at the arrival point \"spawn\" names there.\n"
                                    "Not drawn, not solid.");
            else if (c == "func_water")
                ImGui::TextDisabled("The game's water: \"type\" 0..9 (waterdata.qdp; 6 the jungle river's).");
            KeysTable(ent);
        }
    }
    ImGui::SeparatorText("Material (every face)");
    std::string cur;
    doc.ForSelectedBrushes([&](int, int, Brush& b) {
        for (const Face& f : b.faces) cur = cur.empty() || cur == f.tex ? f.tex : "(mixed)";
    });
    ImGui::TextUnformatted(cur.c_str());
    static std::string pick;
    if (MaterialPicker("##bm", pick, 160) && !pick.empty()) doc.SetMaterial(pick);
}

void FaceProps() {
    Doc& doc = g_app.doc;
    const int nf = doc.SelectedFaces();
    ImGui::Text("%d face%s selected", nf, nf == 1 ? "" : "s");
    ImGui::TextDisabled("Ctrl+click in the 3D view adds faces");
    Face* f0 = nullptr;
    for (Entity& e : doc.map.ents)
        for (Brush& b : e.brushes)
            for (Face& f : b.faces)
                if ((f.ed & kSel) && !f0) f0 = &f;
    if (!f0) return;
    ImGui::Text("material: %s", f0->tex.c_str());
    // shift, scale, rotation of every selected face (as the first one has them)
    double shift[2] = {f0->ua[3], f0->va[3]}, scale[2] = {f0->sx, f0->sy};
    double rot = f0->rot;
    bool ch = false, act = false;
    ImGui::SetNextItemWidth(-70);
    ch |= ImGui::DragScalarN("Shift", ImGuiDataType_Double, shift, 2, 1.0f, nullptr, nullptr, "%.0f");
    act |= ImGui::IsItemActivated();
    ImGui::SetNextItemWidth(-70);
    ch |= ImGui::DragScalarN("Scale", ImGuiDataType_Double, scale, 2, 0.01f, nullptr, nullptr, "%.2f");
    act |= ImGui::IsItemActivated();
    ImGui::SetNextItemWidth(-70);
    ch |= ImGui::DragScalar("Rotation", ImGuiDataType_Double, &rot, 1.0f, nullptr, nullptr, "%.0f");
    act |= ImGui::IsItemActivated();
    if (act) doc.Begin("Texture");
    if (ch) {
        const double drot = (rot - f0->rot) * 3.14159265358979 / 180;
        for (Entity& e : doc.map.ents)
            for (Brush& b : e.brushes)
                for (Face& f : b.faces) {
                    if (!(f.ed & kSel)) continue;
                    f.ua[3] = shift[0], f.va[3] = shift[1];
                    f.sx = std::fabs(scale[0]) < 0.01 ? 0.01 : scale[0];
                    f.sy = std::fabs(scale[1]) < 0.01 ? 0.01 : scale[1];
                    if (drot != 0) {  // turn the axes about the face's normal
                        const Vec3 n = f.n, u = V(f.ua[0], f.ua[1], f.ua[2]), w = V(f.va[0], f.va[1], f.va[2]);
                        const double c = std::cos(drot), s = std::sin(drot);
                        const Vec3 u2 = u * c + mapcore::Cross(n, u) * s, w2 = w * c + mapcore::Cross(n, w) * s;
                        f.ua[0] = u2.x, f.ua[1] = u2.y, f.ua[2] = u2.z, f.va[0] = w2.x, f.va[1] = w2.y, f.va[2] = w2.z;
                        f.rot = rot;
                    }
                }
        doc.Touch();
    }
    if (ImGui::Button("Align to the world")) {
        doc.Begin("Align texture");
        for (Entity& e : doc.map.ents)
            for (Brush& b : e.brushes)
                for (Face& f : b.faces)
                    if (f.ed & kSel) {
                        const Face g = mapcore::FaceOnPlane(f.n, f.d, f.tex);
                        for (int k = 0; k < 4; ++k) f.ua[k] = g.ua[k], f.va[k] = g.va[k];
                        f.rot = 0, f.sx = f.sy = 1;
                    }
    }
    ImGui::SameLine();
    if (ImGui::Button("Select none")) doc.ClearFaceSelection();
    ImGui::SeparatorText("Material (selected faces)");
    static std::string pick;
    if (MaterialPicker("##fm", pick, 180) && !pick.empty()) doc.SetMaterial(pick);
}

// every key of entity `idx`, editable (point entities, and brush entities: exits, water)
void KeysTable(int idx) {
    Doc& doc = g_app.doc;
    Entity& e = doc.map.ents[static_cast<size_t>(idx)];
    ImGui::SeparatorText("Keys");
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        int remove = -1;
        for (size_t i = 0; i < e.props.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(e.props[i].first.c_str());
            ImGui::TableNextColumn();
            char buf[256];
            std::snprintf(buf, sizeof(buf), "%s", e.props[i].second.c_str());
            ImGui::SetNextItemWidth(-1);
            if (e.props[i].first == "classname") {
                ImGui::TextUnformatted(buf);
            } else if (ImGui::InputText("##v", buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                doc.Begin("Key " + e.props[i].first);
                doc.map.ents[static_cast<size_t>(idx)].props[i].second = buf;
            }
            ImGui::TableNextColumn();
            if (e.props[i].first != "classname" && ImGui::SmallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (remove >= 0) {
            doc.Begin("Remove key");
            doc.map.ents[static_cast<size_t>(idx)].props.erase(doc.map.ents[static_cast<size_t>(idx)].props.begin() + remove);
        }
    }
    static char nk[64] = "", nv[128] = "";
    ImGui::SetNextItemWidth(100);
    ImGui::InputTextWithHint("##nk", "key", nk, sizeof(nk));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-60);
    ImGui::InputTextWithHint("##nv", "value", nv, sizeof(nv));
    ImGui::SameLine();
    if (ImGui::Button("Add") && nk[0]) {
        doc.Begin("Add key");
        doc.map.ents[static_cast<size_t>(idx)].Set(nk, nv);
        nk[0] = nv[0] = 0;
    }
}

void EntityProps() {
    Doc& doc = g_app.doc;
    int idx = -1, n = 0;
    for (size_t i = 0; i < doc.map.ents.size(); ++i)
        if (IsPoint(doc.map.ents[i]) && (doc.map.ents[i].ed & kSel)) idx = static_cast<int>(i), ++n;
    if (n != 1) {
        ImGui::Text("%d entities selected", n);
        return;
    }
    Entity& e = doc.map.ents[static_cast<size_t>(idx)];
    const std::string cls = e.Class();
    ImGui::Text("%s (entity %d)", cls.c_str(), idx);
    for (int i = 0; i < kClassCount; ++i)
        if (cls == kClasses[i]) ImGui::TextDisabled("%s", kClassHelp[i]);
    for (const mapcore::PaletteEntry& p : mapcore::EntityPalette())
        if (cls == p.cls) ImGui::TextDisabled("%s: a game object copied from %s (feet at the origin)", p.what, p.spec);
    Vec3 o;
    e.Origin(o);
    static bool editing = false;
    if (DragV3("Origin", o, static_cast<float>(Grid() / 4))) {
        if (!editing) doc.Begin("Move entity"), editing = true;
        e.SetOrigin(o);
        doc.Touch();
    }
    if (editing && !ImGui::IsItemActive()) editing = false;
    if (cls.compare(0, 5, "light") == 0) {
        const char* key = e.Get("_light") ? "_light" : "light";
        double a[4] = {255, 255, 255, 300};
        const int nn = e.Get(key) ? std::sscanf(e.Get(key), "%lf %lf %lf %lf", &a[0], &a[1], &a[2], &a[3]) : 0;
        if (nn == 1) a[3] = a[0], a[0] = a[1] = a[2] = 255;
        float col[3] = {static_cast<float>(a[0] / 255), static_cast<float>(a[1] / 255), static_cast<float>(a[2] / 255)};
        float rad = static_cast<float>(a[3]);
        bool ch = ImGui::ColorEdit3("Colour", col);
        bool act = ImGui::IsItemActivated();
        ImGui::SetNextItemWidth(-70);
        ch |= ImGui::DragFloat(cls == "light_environment" ? "Brightness" : "Radius", &rad, 4, 1, 8000, "%.0f");
        act |= ImGui::IsItemActivated();
        if (act) doc.Begin("Light");
        if (ch) {
            char b[96];
            std::snprintf(b, sizeof(b), "%.0f %.0f %.0f %.0f", col[0] * 255, col[1] * 255, col[2] * 255, rad);
            e.Set(key, b);
            doc.Touch();
        }
    }
    if (cls == "info_player_start" || cls == "info_player_deathmatch") {
        float ang = e.Get("angle") ? static_cast<float>(std::atof(e.Get("angle"))) : 0;
        ImGui::SetNextItemWidth(-70);
        if (ImGui::SliderFloat("Facing", &ang, 0, 359, "%.0f deg")) {
            char b[16];
            std::snprintf(b, sizeof(b), "%.0f", ang);
            e.Set("angle", b);
            doc.Touch();
        }
        if (ImGui::IsItemActivated()) doc.Begin("Facing");
    }
    KeysTable(idx);
}

void Properties() {
    Doc& doc = g_app.doc;
    if (g_app.tool == ToolFaces || doc.SelectedFaces()) {
        FaceProps();
        return;
    }
    if (doc.SelectedBrushes()) {
        BrushProps();
        if (doc.SelectedPoints()) ImGui::TextDisabled("(and %d entities)", doc.SelectedPoints());
        return;
    }
    if (doc.SelectedPoints()) {
        EntityProps();
        return;
    }
    ImGui::TextWrapped("Nothing selected. Click a brush or an entity in a view (Ctrl adds, drag a box in a 2D view to take "
                       "several), or pick a tool above.");
    // the tool's options
    ImGui::SeparatorText("New blocks");
    ImGui::SetNextItemWidth(140);
    ImGui::Combo("Shape", &g_app.set.prim, kPrimNames, PrimCount);
    if (g_app.set.prim == PrimStairs) {
        static const char* dirs[] = {"up to +x", "up to -x", "up to +y", "up to -y"};
        ImGui::SetNextItemWidth(140);
        ImGui::Combo("Climbs", &g_app.set.rampDir, dirs, 4);
        ImGui::SetNextItemWidth(140);
        ImGui::InputInt("Step height", &g_app.set.stairStep);
        g_app.set.stairStep = std::max(1, std::min(256, g_app.set.stairStep));
    }
    if (g_app.set.prim == PrimArch) {
        ImGui::SetNextItemWidth(140);
        ImGui::SliderInt("Pieces", &g_app.set.archSegments, 2, 24);
        ImGui::SetNextItemWidth(140);
        ImGui::InputDouble("Thickness", &g_app.set.archThick, 8, 32, "%.0f");
        g_app.set.archThick = std::max(1.0, g_app.set.archThick);
    }
    if (g_app.set.prim == PrimRamp) {
        static const char* dirs[] = {"rising to +x", "rising to -x", "rising to +y", "rising to -y"};
        ImGui::SetNextItemWidth(140);
        ImGui::Combo("Slope", &g_app.set.rampDir, dirs, 4);
    }
    if (g_app.set.prim == PrimCylinder) {
        ImGui::SetNextItemWidth(140);
        ImGui::SliderInt("Sides", &g_app.set.cylinderSides, 3, 32);
    }
    ImGui::Text("Sides: %s", g_app.set.material.c_str());
    ImGui::Text("Top: %s", g_app.set.topMaterial.c_str());
    ImGui::TextDisabled("(set them in Materials)");
    ImGui::SeparatorText("New entities");
    ImGui::SetNextItemWidth(200);
    if (ImGui::BeginCombo("Class", g_app.set.entityClass.c_str())) {
        for (const char* c : kClasses)
            if (ImGui::Selectable(c, g_app.set.entityClass == c)) g_app.set.entityClass = c;
        ImGui::SeparatorText("game objects");
        for (const mapcore::PaletteEntry& p : mapcore::EntityPalette())
            if (ImGui::Selectable((std::string(p.cls) + "  " + p.what).c_str(), g_app.set.entityClass == p.cls)) g_app.set.entityClass = p.cls;
        ImGui::EndCombo();
    }
}

// ---------------------------------------------------------------- materials
void Materials() {
    ImGui::TextWrapped("Click: the material for new blocks. The buttons put it on the selection (faces when faces are picked).");
    static std::string pick = g_app.set.material;
    MaterialPicker("##mats", pick, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 3.2f);
    if (ImGui::Button("New blocks' sides")) g_app.set.material = pick;
    ImGui::SameLine();
    if (ImGui::Button("New blocks' top")) g_app.set.topMaterial = pick;
    const bool can = g_app.doc.SelectedBrushes() || g_app.doc.SelectedFaces();
    ImGui::BeginDisabled(!can);
    if (ImGui::Button("Put on the selection")) g_app.doc.SetMaterial(pick);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("sides %s, top %s", g_app.set.material.c_str(), g_app.set.topMaterial.c_str());
}

// ---------------------------------------------------------------- entities
void Entities() {
    Doc& doc = g_app.doc;
    static char filter[64] = "";
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##ef", "filter (class or key)", filter, sizeof(filter));
    ImGui::BeginChild("ents", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (size_t i = 0; i < doc.map.ents.size(); ++i) {
        const Entity& e = doc.map.ents[i];
        const std::string cls = e.Class();
        if (filter[0]) {
            bool m = cls.find(filter) != std::string::npos;
            for (const auto& kv : e.props) m |= kv.second.find(filter) != std::string::npos;
            if (!m) continue;
        }
        char lab[160];
        if (IsPoint(e)) {
            Vec3 o;
            e.Origin(o);
            std::snprintf(lab, sizeof(lab), "%3zu  %s  (%.0f %.0f %.0f)%s##%zu", i, cls.c_str(), o.x, o.y, o.z, (e.ed & kHidden) ? "  hidden" : "", i);
        } else {
            std::snprintf(lab, sizeof(lab), "%3zu  %s  (%zu brushes)##%zu", i, cls.c_str(), e.brushes.size(), i);
        }
        bool sel = IsPoint(e) ? (e.ed & kSel) != 0 : false;
        if (!IsPoint(e))
            for (const Brush& b : e.brushes) sel |= (b.ed & kSel) != 0;
        if (ImGui::Selectable(lab, sel)) {
            doc.SelectEntity(static_cast<int>(i), ImGui::GetIO().KeyCtrl);
            CmdCenterOnSelection();
        }
    }
    ImGui::EndChild();
}

// ---------------------------------------------------------------- problems
void Problems() {
    Doc& doc = g_app.doc;
    if (ImGui::Button("Check the map (Alt+P)")) RunCheck();
    ImGui::SameLine();
    int fixable = 0;
    for (const mapcore::Problem& p : g_app.problems) fixable += p.fix != mapcore::Problem::NoFix;
    ImGui::BeginDisabled(!fixable || g_app.problemsStale);
    if (ImGui::Button("Fix all")) {
        const int n = doc.FixAll(g_app.problems);
        Say("fixed " + std::to_string(n));
        RunCheck();
    }
    ImGui::EndDisabled();
    if (g_app.problemsStale && !g_app.problems.empty()) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "the map changed since: check again");
    if (!g_app.problemsStale && g_app.problems.empty()) ImGui::TextColored(ImVec4(0.5f, 1, 0.5f, 1), "no problems found");
    ImGui::BeginChild("probs", ImVec2(0, ImGui::GetContentRegionAvail().y * 0.6f), ImGuiChildFlags_Borders);
    int fix = -1;
    for (size_t i = 0; i < g_app.problems.size(); ++i) {
        const mapcore::Problem& p = g_app.problems[i];
        ImGui::PushID(static_cast<int>(i));
        const ImVec4 col = p.severity == mapcore::Problem::Error ? ImVec4(1, 0.4f, 0.4f, 1) : p.severity == mapcore::Problem::Warning ? ImVec4(1, 0.8f, 0.3f, 1) : ImVec4(0.7f, 0.7f, 0.7f, 1);
        ImGui::TextColored(col, "%s", p.severity == mapcore::Problem::Error ? "error" : p.severity == mapcore::Problem::Warning ? "warning" : "note");
        ImGui::SameLine();
        ImGui::TextWrapped("%s", p.text.c_str());
        if (p.ent >= 0 && !g_app.problemsStale) {
            if (ImGui::SmallButton("Go to")) {
                if (p.brush >= 0) doc.SelectBrush(p.ent, p.brush, false);
                else doc.SelectEntity(p.ent, false);
                CmdCenterOnSelection();
            }
            ImGui::SameLine();
        }
        if (p.fix != mapcore::Problem::NoFix && !g_app.problemsStale) {
            static const char* fixes[] = {"", "Delete the brush", "Delete the entity", "Use gym_grass", "Add a start point", "Delete the copy"};
            if (ImGui::SmallButton(fixes[p.fix])) fix = static_cast<int>(i);
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    ImGui::EndChild();
    if (fix >= 0) {
        mapcore::Map m = doc.map;
        if (mapcore::FixProblem(m, g_app.problems[static_cast<size_t>(fix)])) doc.ReplaceMap(m, "Fix a problem");
        RunCheck();
    }
    ImGui::SeparatorText("Build check");
    if (ImGui::Button("Build the world model (F7)")) CmdBuild();
    if (!g_app.buildLog.empty()) ImGui::TextWrapped("%s", g_app.buildLog.c_str());
    if (!g_app.openWarnings.empty()) {
        ImGui::SeparatorText("Left out when the file was opened");
        for (const std::string& w : g_app.openWarnings) ImGui::TextWrapped("%s", w.c_str());
    }
}

// ---------------------------------------------------------------- history
void History() {
    Doc& doc = g_app.doc;
    const std::vector<std::string> h = doc.History();
    ImGui::TextDisabled("Click a step to go back to just before it.");
    ImGui::BeginChild("hist", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::TextDisabled("(opened)");
    int back = -1;
    for (size_t i = 0; i < h.size(); ++i) {
        char lab[128];
        std::snprintf(lab, sizeof(lab), "%zu  %s", i + 1, h[i].c_str());
        if (ImGui::Selectable(lab, false)) back = static_cast<int>(h.size() - i);
    }
    if (!doc.RedoLabel().empty()) ImGui::TextDisabled("(redo: %s)", doc.RedoLabel().c_str());
    ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    for (int i = 0; i < back; ++i) doc.Undo();
}

// ---------------------------------------------------------------- the map's settings
void MapSettings() {
    Doc& doc = g_app.doc;
    Entity* w = doc.map.World();
    double a[3] = {89, 89, 89};
    if (const char* s = w->Get("_ambient")) {
        const int n = std::sscanf(s, "%lf %lf %lf", &a[0], &a[1], &a[2]);
        if (n == 1) a[1] = a[2] = a[0];
    }
    float col[3] = {static_cast<float>(a[0] / 255), static_cast<float>(a[1] / 255), static_cast<float>(a[2] / 255)};
    if (ImGui::ColorEdit3("Ambient light", col)) {
        char b[64];
        std::snprintf(b, sizeof(b), "%.0f %.0f %.0f", col[0] * 255, col[1] * 255, col[2] * 255);
        w->Set("_ambient", b);
        doc.Touch();
        doc.dirty = true;
    }
    if (ImGui::IsItemActivated()) doc.Begin("Ambient light");
    bool sun = !(w->Get("_nosun") && std::strcmp(w->Get("_nosun"), "0") != 0);
    if (ImGui::Checkbox("Sun (soft light from above, unless a light_environment says otherwise)", &sun)) {
        doc.Begin("Sun");
        w = doc.map.World();
        if (sun) w->Erase("_nosun");
        else w->Set("_nosun", "1");
    }
    {
        // the sky: one of the game's (levels.qdp LevelDescription +0x14 / +0x18 / +0x1C: the sky
        // models), copied with what it needs from that level when the game builds the map
        static const char* const keys[] = {"", "a02", "a03", "a62", "b63", "s58", "none"};
        static const char* const names[] = {"The jungle's (the test map's, most levels)", "Ruins of El Dorado (a02)", "Crash Site (a03)",
                                            "Ancient El Dorado (a62)", "b63 (unused)", "Mountain Sled Run (s58)", "None (black: caves)"};
        const char* cur = w->Get("ptle_sky");
        int sel = 0;
        for (int i = 0; i < 7; ++i)
            if (cur && std::strcmp(cur, keys[i]) == 0) sel = i;
        ImGui::SetNextItemWidth(260);
        if (ImGui::Combo("Sky", &sel, names, 7)) {
            doc.Begin("Sky");
            w = doc.map.World();
            if (sel) w->Set("ptle_sky", keys[sel]);
            else w->Erase("ptle_sky");
        }
        ImGui::TextDisabled("(takes effect when the game starts: F9 Run starts it)");
    }
    int brushes = 0, faces = 0, points = 0;
    for (const Entity& e : doc.map.ents) {
        points += IsPoint(e) ? 1 : 0;
        for (const Brush& b : e.brushes) ++brushes, faces += static_cast<int>(b.faces.size());
    }
    ImGui::TextDisabled("%d brushes, %d faces, %d entities", brushes, faces, points);
}

}  // namespace

void RunCheck() {
    g_app.problems = mapcore::CheckMap(g_app.doc.map);
    g_app.problemsStale = false;
    g_app.checkedEdits = g_app.doc.edits;
    int e = 0, w = 0;
    for (const mapcore::Problem& p : g_app.problems) e += p.severity == mapcore::Problem::Error, w += p.severity == mapcore::Problem::Warning;
    char b[96];
    std::snprintf(b, sizeof(b), "map check: %d error(s), %d warning(s)", e, w);
    Say(b);
}

void DrawSidebar() {
    g_app.problemsStale = g_app.checkedEdits != g_app.doc.edits;
    if (ImGui::BeginTabBar("side")) {
        if (ImGui::BeginTabItem("Properties")) {
            ImGui::BeginChild("p");
            Properties();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Materials")) {
            Materials();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Entities")) {
            Entities();
            ImGui::EndTabItem();
        }
        char pl[48];
        std::snprintf(pl, sizeof(pl), "Problems%s###problems", g_app.problems.empty() ? "" : " (!)");
        if (ImGui::BeginTabItem(pl)) {
            ImGui::BeginChild("pr");
            Problems();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("History")) {
            History();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Map")) {
            MapSettings();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

}  // namespace editor
