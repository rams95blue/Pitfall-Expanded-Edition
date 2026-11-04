// PTLE Map Editor: the views. Three 2D views (top x/y, front y/z, side x/z) drawn with ImGui as
// wireframes, where the tools work (select, move, scale, block, entity, clip), and a 3D view drawn
// by Direct3D 9 into a texture (solid, coloured by material, shaded by direction) with a free
// camera, where brushes, faces and entities are picked.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

#include "../mapcore/compile.h"
#include "app.h"
#include "backdrop.h"
#include "gametex.h"

namespace editor {

using mapcore::V;
using mapcore::Xform;

const double kGrids[] = {1, 2, 4, 8, 16, 32, 64, 128, 256};
const int kGridCount = 9;
double Grid() { return kGrids[std::max(0, std::min(kGridCount - 1, g_app.set.gridIdx))]; }
double Snap(double v) { return g_app.set.snap ? std::nearbyint(v / Grid()) * Grid() : std::nearbyint(v); }

ImU32 MaterialColor(const std::string& tex, float shade, int alpha) {
    std::string t = tex;
    for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    float r = 0.5f, gg = 0.5f, b = 0.5f;
    auto has = [&](const char* s) { return t.find(s) != std::string::npos; };
    if (mapcore::ToolMaterial(tex) || has("collision")) r = 0.6f, gg = 0.3f, b = 0.8f, alpha = std::min(alpha, 120);
    else if (has("crystal")) r = 0.4f, gg = 0.85f, b = 0.95f;
    else if (has("snow") || has("ice") || has("frost")) r = 0.82f, gg = 0.9f, b = 0.98f;
    else if (has("grass") || has("leaf") || has("vine")) r = 0.35f, gg = 0.62f, b = 0.25f;
    else if (has("dirt") || has("path") || has("sand")) r = 0.62f, gg = 0.48f, b = 0.3f;
    else if (has("walkway") || has("ladder") || has("bone")) r = 0.78f, gg = 0.68f, b = 0.48f;
    else if (has("tnt") || has("fire")) r = 0.85f, gg = 0.3f, b = 0.2f;
    else if (has("rock") || has("wall") || has("cave") || has("stone") || has("glyph") || has("gym") || has("tower")) r = 0.55f, gg = 0.53f, b = 0.5f;
    else if (!mapcore::KnownMaterial(tex)) r = 1.0f, gg = 0.2f, b = 0.8f;  // unknown: loud
    else {
        const uint32_t h = mapcore::Crc32Upper(t.c_str());
        r = 0.35f + (h & 0xFF) / 640.0f, gg = 0.35f + ((h >> 8) & 0xFF) / 640.0f, b = 0.35f + ((h >> 16) & 0xFF) / 640.0f;
    }
    shade = std::max(0.2f, std::min(1.3f, shade));
    return IM_COL32(static_cast<int>(std::min(1.0f, r * shade) * 255), static_cast<int>(std::min(1.0f, gg * shade) * 255),
                    static_cast<int>(std::min(1.0f, b * shade) * 255), alpha);
}

const char* const kPrimNames[] = {"box", "ramp", "cylinder", "pyramid", "stairs", "arch"};

namespace {

bool IsPoint(const Entity& e) { return !mapcore::BrushClass(e.Class()) && e.Class() != "worldspawn"; }
ImU32 PointColor(const std::string& cls) {
    if (cls.compare(0, 5, "light") == 0) return IM_COL32(255, 220, 90, 255);
    if (cls == "info_player_start" || cls == "info_player_deathmatch") return IM_COL32(80, 230, 110, 255);
    if (cls == "info_teleport_destination") return IM_COL32(255, 140, 60, 255);
    return IM_COL32(200, 120, 255, 255);
}

// ================================================================ 2D views
struct View2D {
    int u, v, d;
    const char* name;
    double pan[2] = {0, 0};
    double zoom = 0.25;  // pixels per unit
    bool fit = true;
    bool fitBd = false;  // the fit takes the game level's bounds
};
View2D g_v2[3] = {{0, 1, 2, "Top (x / y)"}, {1, 2, 0, "Front (y / z)"}, {0, 2, 1, "Side (x / z)"}};

struct Drag {
    int view = -1;
    int kind = 0;  // 1 move, 2 scale, 3 marquee, 4 block, 5 clip line, 6 pan, 7 vertices
    double start[2] = {0, 0}, cur[2] = {0, 0};
    ImVec2 startPx;
    Vec3 lo, hi;  // the selection's bounds when it started
    int handle = 0;
    bool active = false;  // past the threshold
    Map base;
    struct VRef {
        int ent, brush, corner;
        Vec3 at;
    };
    std::vector<VRef> verts;  // the vertices being dragged (stacked in depth: one handle)
};
Drag g_drag;
// the clip tool's line (in a view)
struct ClipLine {
    int view = -1;
    double a[2] = {0, 0}, b[2] = {0, 0};
    double depth = 0;
} g_clip;
// cycling through stacked brushes with repeated clicks on the same spot
ImVec2 g_lastClick(-1e9f, -1e9f);
int g_cycle = 0;

struct Canvas {
    const View2D* v;
    ImVec2 p0, size;
    ImVec2 S(double a, double b) const {
        return ImVec2(static_cast<float>(p0.x + size.x * 0.5 + (a - v->pan[0]) * v->zoom), static_cast<float>(p0.y + size.y * 0.5 - (b - v->pan[1]) * v->zoom));
    }
    void W(ImVec2 s, double& a, double& b) const {
        a = (s.x - p0.x - size.x * 0.5) / v->zoom + v->pan[0];
        b = -(s.y - p0.y - size.y * 0.5) / v->zoom + v->pan[1];
    }
};

bool MapBounds(Vec3& lo, Vec3& hi) {
    bool any = false;
    for (const Entity& e : g_app.doc.map.ents) {
        for (const Brush& b : e.brushes) {
            Vec3 l, h;
            if (!b.Bounds(l, h)) continue;
            if (!any) lo = l, hi = h, any = true;
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], l[k]), hi[k] = std::max(hi[k], h[k]);
        }
        if (IsPoint(e)) {
            Vec3 o;
            e.Origin(o);
            if (!any) lo = hi = o, any = true;
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], o[k]), hi[k] = std::max(hi[k], o[k]);
        }
    }
    return any;
}

void Fit2D(View2D& v, ImVec2 size, Vec3 lo, Vec3 hi) {
    v.pan[0] = (lo[v.u] + hi[v.u]) / 2, v.pan[1] = (lo[v.v] + hi[v.v]) / 2;
    const double w = std::max(64.0, hi[v.u] - lo[v.u]), h = std::max(64.0, hi[v.v] - lo[v.v]);
    v.zoom = std::max(0.005, std::min(16.0, 0.9 * std::min(size.x / w, size.y / h)));
}

// screen bounds and hull of a brush in a view
struct Shot {
    int ent, brush;
    ImVec2 lo, hi;
    float area;
};

void SelBoundsHandles(const Canvas& c, Vec3 lo, Vec3 hi, ImVec2* out) {
    const View2D& v = *c.v;
    const double us[3] = {lo[v.u], (lo[v.u] + hi[v.u]) / 2, hi[v.u]}, vs[3] = {lo[v.v], (lo[v.v] + hi[v.v]) / 2, hi[v.v]};
    int n = 0;
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) {
            if (i == 1 && j == 1) continue;
            out[n++] = c.S(us[i], vs[j]);
        }
}
void HandleSides(int h, int& iu, int& iv) {  // -1 low, 0 none, 1 high (h 1..8)
    static const int m[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
    iu = m[h - 1][0], iv = m[h - 1][1];
}

bool PointInPoly(const std::vector<ImVec2>& p, ImVec2 q) {
    bool in = false;
    for (size_t i = 0, j = p.size() - 1; i < p.size(); j = i++)
        if (((p[i].y > q.y) != (p[j].y > q.y)) && q.x < (p[j].x - p[i].x) * (q.y - p[i].y) / (p[j].y - p[i].y + 1e-12f) + p[i].x) in = !in;
    return in;
}

// what is under the mouse in a 2D view: candidates (smallest first)
struct Hit {
    int ent, brush;  // brush -1: a point entity
    float area;
};
std::vector<Hit> HitsAt(const Canvas& c, ImVec2 m) {
    std::vector<Hit> hits;
    const View2D& v = *c.v;
    const Map& map = g_app.doc.map;
    for (size_t ei = 0; ei < map.ents.size(); ++ei) {
        const Entity& e = map.ents[ei];
        if (e.ed & kHidden) continue;
        if (IsPoint(e)) {
            Vec3 o;
            e.Origin(o);
            const ImVec2 s = c.S(o[v.u], o[v.v]);
            const float r = std::max(5.0f, static_cast<float>(8 * v.zoom));
            if (std::fabs(m.x - s.x) <= r && std::fabs(m.y - s.y) <= r) hits.push_back({static_cast<int>(ei), -1, 0});
            continue;
        }
        for (size_t bi = 0; bi < e.brushes.size(); ++bi) {
            const Brush& b = e.brushes[bi];
            if (b.ed & kHidden) continue;
            Vec3 lo, hi;
            if (!b.Bounds(lo, hi)) continue;
            const ImVec2 a = c.S(lo[v.u], hi[v.v]), z = c.S(hi[v.u], lo[v.v]);
            if (m.x < a.x - 3 || m.x > z.x + 3 || m.y < a.y - 3 || m.y > z.y + 3) continue;
            // inside any face's projection (a convex brush's outline is the union of its faces)
            bool in = false;
            for (const Face& f : b.faces) {
                if (f.poly.size() < 3) continue;
                std::vector<ImVec2> p;
                for (const Vec3& q : f.poly) p.push_back(c.S(q[v.u], q[v.v]));
                if (PointInPoly(p, m)) {
                    in = true;
                    break;
                }
            }
            // or within 3 px of the outline (thin brushes seen edge-on)
            if (!in && (z.x - a.x < 6 || z.y - a.y < 6)) in = true;
            if (in) hits.push_back({static_cast<int>(ei), static_cast<int>(bi), std::max(1.0f, (z.x - a.x) * (z.y - a.y))});
        }
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.area < b.area; });
    return hits;
}

void SelectHit(const Hit& h, bool toggle) {
    if (h.brush < 0) g_app.doc.SelectEntity(h.ent, toggle);
    else g_app.doc.SelectBrush(h.ent, h.brush, toggle);
}

bool OnSelection(const Canvas& c, ImVec2 m) {
    for (const Hit& h : HitsAt(c, m)) {
        const Entity& e = g_app.doc.map.ents[static_cast<size_t>(h.ent)];
        if (h.brush < 0 ? (e.ed & kSel) != 0 : (e.brushes[static_cast<size_t>(h.brush)].ed & kSel) != 0) return true;
    }
    return false;
}

std::vector<Brush> MakePrims(Vec3 lo, Vec3 hi) {
    const Settings& s = g_app.set;
    for (int k = 0; k < 3; ++k)
        if (hi[k] - lo[k] < 1) hi[k] = lo[k] + 1;
    switch (s.prim) {
        case PrimRamp: return {mapcore::MakeRamp(lo, hi, s.rampDir, s.material, s.topMaterial)};
        case PrimCylinder: return {mapcore::MakeCylinder(lo, hi, s.cylinderSides, s.material, s.topMaterial)};
        case PrimPyramid: return {mapcore::MakePyramid(lo, hi, s.material)};
        case PrimStairs: {
            const int steps = std::max(1, static_cast<int>(std::nearbyint((hi.z - lo.z) / std::max(1, s.stairStep))));
            return mapcore::MakeStairs(lo, hi, s.rampDir, steps, s.material, s.topMaterial);
        }
        case PrimArch: return mapcore::MakeArch(lo, hi, s.archSegments, s.archThick, s.material);
        default: return {mapcore::MakeBox(lo, hi, s.material, s.topMaterial)};
    }
}

// the vertex tool's handles in a view: every corner of the selected brushes, those on one spot of
// the screen (stacked in depth) moved together
struct VHandle {
    ImVec2 s;
    std::vector<Drag::VRef> refs;
};
std::vector<VHandle> VertexHandles(const Canvas& c) {
    std::vector<VHandle> hs;
    const View2D& v = *c.v;
    const Map& map = g_app.doc.map;
    for (size_t ei = 0; ei < map.ents.size(); ++ei)
        for (size_t bi = 0; bi < map.ents[ei].brushes.size(); ++bi) {
            const Brush& b = map.ents[ei].brushes[bi];
            if (!(b.ed & kSel) || (b.ed & kHidden)) continue;
            const std::vector<Vec3> cs = mapcore::Corners(b);
            for (size_t k = 0; k < cs.size(); ++k) {
                const ImVec2 s = c.S(cs[k][v.u], cs[k][v.v]);
                VHandle* h = nullptr;
                for (VHandle& x : hs)
                    if (std::fabs(x.s.x - s.x) < 2 && std::fabs(x.s.y - s.y) < 2) h = &x;
                if (!h) hs.push_back({s, {}}), h = &hs.back();
                h->refs.push_back({static_cast<int>(ei), static_cast<int>(bi), static_cast<int>(k), cs[k]});
            }
        }
    return hs;
}

void PlaceEntity(Vec3 o) {
    Entity e;
    const std::string& cls = g_app.set.entityClass;
    e.Set("classname", cls);
    e.SetOrigin(o);
    if (cls == "light") e.Set("light", "255 240 220 500");
    if (cls == "light_environment") e.Set("_light", "255 250 235 200"), e.Set("angles", "0 45 0"), e.Set("pitch", "-50");
    if (cls == "info_player_start") {
        e.Set("angle", "90");
        // only one: the old one goes
        for (size_t i = 0; i < g_app.doc.map.ents.size(); ++i)
            if (g_app.doc.map.ents[i].Class() == "info_player_start") {
                g_app.doc.Begin("Move start");
                g_app.doc.ClearSelection();
                g_app.doc.map.ents[i].SetOrigin(o);
                g_app.doc.map.ents[i].ed = kSel;
                Say("the start point moved (a map has one)");
                return;
            }
    }
    g_app.doc.AddEntity(e, "Add " + cls);
}

// the plane through a line drawn in a view, along the view's depth: n . p = d, n to the line's left
bool ClipPlane(const ClipLine& cl, Vec3& n, double& d) {
    const View2D& v = g_v2[cl.view];
    Vec3 a, b;
    a[v.u] = cl.a[0], a[v.v] = cl.a[1], b[v.u] = cl.b[0], b[v.v] = cl.b[1];
    a[v.d] = b[v.d] = cl.depth;
    Vec3 depth;
    depth[v.d] = 1;
    const Vec3 dir = b - a;
    if (mapcore::Length(dir) < 1e-6) return false;
    n = mapcore::Norm(mapcore::Cross(depth, dir));
    // the view's handedness: "left of the line on screen" is +n for every view
    Vec3 left;
    left[v.u] = -(cl.b[1] - cl.a[1]), left[v.v] = cl.b[0] - cl.a[0];
    if (mapcore::Dot(left, n) < 0) n = n * -1.0;
    d = mapcore::Dot(n, a);
    return true;
}

}  // namespace

void CenterViewsOn(Vec3 lo, Vec3 hi) {
    for (View2D& v : g_v2) {
        v.pan[0] = (lo[v.u] + hi[v.u]) / 2, v.pan[1] = (lo[v.v] + hi[v.v]) / 2;
    }
}
void Look3DAt(Vec3 lo, Vec3 hi);
void FrameBackdrop() {
    if (!g_backdrop.loaded) return;
    for (View2D& v : g_v2) v.fit = v.fitBd = true;
    extern void SetCamAngles(double yaw, double pitch);
    // the 3D view on the level's start (where Harry comes in), else on all of it
    for (const BackdropMarker& m : g_backdrop.markers)
        if (m.label.find("PlayerStart") != std::string::npos) {
            SetCamAngles(45, -25);
            Look3DAt(m.at - V(200, 200, 100), m.at + V(200, 200, 300));
            return;
        }
    SetCamAngles(45, -35);
    Look3DAt(g_backdrop.lo, g_backdrop.hi);
}
void FrameAll() {
    // a map that is little more than its start point, over a game level: show the level
    Vec3 lo, hi;
    if (g_backdrop.loaded && (!MapBounds(lo, hi) || mapcore::Length(hi - lo) < 768)) {
        FrameBackdrop();
        return;
    }
    for (View2D& v : g_v2) v.fit = true;
    extern void Frame3D();
    Frame3D();
}

void ApplyClip() {
    Vec3 n;
    double d;
    if (g_clip.view < 0 || !ClipPlane(g_clip, n, d)) {
        Say("draw the clip line in a 2D view first");
        return;
    }
    const int k = g_app.doc.ClipSelection(n, d, g_app.set.clipKeep);
    Say(k ? "clipped " + std::to_string(k) + " brush(es)" : "the line doesn't cut the selection");
    if (k) g_clip.view = -1;
}

void Draw2DView(int which, ImVec2 size) {
    View2D& v = g_v2[which];
    ImGui::InvisibleButton("view2d", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    Canvas c{&v, ImGui::GetItemRectMin(), size};
    if (v.fit) {
        Vec3 lo, hi;
        if (v.fitBd && g_backdrop.loaded) Fit2D(v, size, g_backdrop.lo, g_backdrop.hi);
        else if (MapBounds(lo, hi)) Fit2D(v, size, lo, hi);
        v.fit = v.fitBd = false;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(c.p0.x + size.x, c.p0.y + size.y);
    dl->PushClipRect(c.p0, p1, true);
    dl->AddRectFilled(c.p0, p1, IM_COL32(0, 0, 0, 255));
    Doc& doc = g_app.doc;
    const Map& map = doc.map;
    // ---- grid
    {
        double step = Grid();
        while (step * v.zoom < 6) step *= 2;
        double u0, v0, u1, v1;
        c.W(c.p0, u0, v1);
        c.W(p1, u1, v0);
        for (double x = std::floor(u0 / step) * step; x <= u1; x += step) {
            const bool axis = std::fabs(x) < 1e-6, major = std::fabs(std::fmod(x, 1024.0)) < 1e-6, mid = std::fabs(std::fmod(x, 64.0)) < 1e-6;
            dl->AddLine(c.S(x, v0), c.S(x, v1),
                        axis ? IM_COL32(0, 100, 100, 255) : major ? IM_COL32(100, 46, 0, 255) : mid ? IM_COL32(68, 68, 68, 255) : IM_COL32(40, 40, 40, 255));
        }
        for (double y = std::floor(v0 / step) * step; y <= v1; y += step) {
            const bool axis = std::fabs(y) < 1e-6, major = std::fabs(std::fmod(y, 1024.0)) < 1e-6, mid = std::fabs(std::fmod(y, 64.0)) < 1e-6;
            dl->AddLine(c.S(u0, y), c.S(u1, y),
                        axis ? IM_COL32(0, 100, 100, 255) : major ? IM_COL32(100, 46, 0, 255) : mid ? IM_COL32(68, 68, 68, 255) : IM_COL32(40, 40, 40, 255));
        }
    }
    // ---- the game level under the map (its outline; lines too small to see are left out)
    if (g_backdrop.loaded && g_backdrop.in2d) {
        double u0, v0, u1, v1;
        c.W(c.p0, u0, v1);
        c.W(p1, u1, v0);
        const float* e = g_backdrop.edges.data();
        const size_t n = g_backdrop.edges.size() / 6;
        const double minLen = 2.0 / v.zoom;
        int drawn = 0;
        for (size_t i = 0; i < n && drawn < 120000; ++i, e += 6) {
            const double au = e[v.u], av = e[v.v], bu = e[3 + v.u], bv = e[3 + v.v];
            if (std::max(au, bu) < u0 || std::min(au, bu) > u1 || std::max(av, bv) < v0 || std::min(av, bv) > v1) continue;
            if (std::fabs(au - bu) + std::fabs(av - bv) < minLen) continue;
            dl->AddLine(c.S(au, av), c.S(bu, bv), IM_COL32(60, 140, 80, 110));
            ++drawn;
        }
        if (g_backdrop.objects && v.zoom > 0.02) {
            const ImVec2 mp = ImGui::GetIO().MousePos;
            const BackdropMarker* hot = nullptr;
            for (const BackdropMarker& m : g_backdrop.markers) {
                if (m.at[v.u] < u0 || m.at[v.u] > u1 || m.at[v.v] < v0 || m.at[v.v] > v1) continue;
                const ImVec2 sp = c.S(m.at[v.u], m.at[v.v]);
                dl->AddCircleFilled(sp, 2.5f, IM_COL32(200, 160, 255, 200));
                if (hovered && std::fabs(mp.x - sp.x) < 5 && std::fabs(mp.y - sp.y) < 5) hot = &m;
            }
            if (hot) {
                char b[64];
                std::snprintf(b, sizeof(b), "  %.0f %.0f %.0f", hot->at.x, hot->at.y, hot->at.z);
                const std::string t = hot->label + b;
                const ImVec2 sp = c.S(hot->at[v.u], hot->at[v.v]);
                const ImVec2 ts = ImGui::CalcTextSize(t.c_str());
                dl->AddRectFilled(ImVec2(sp.x + 6, sp.y - ts.y - 6), ImVec2(sp.x + 10 + ts.x, sp.y - 2), IM_COL32(0, 0, 0, 200));
                dl->AddText(ImVec2(sp.x + 8, sp.y - ts.y - 4), IM_COL32(220, 190, 255, 255), t.c_str());
            }
        }
    }
    // ---- brushes (wireframe, selected last)
    for (int pass = 0; pass < 2; ++pass)
        for (size_t ei = 0; ei < map.ents.size(); ++ei) {
            const Entity& e = map.ents[ei];
            if (e.ed & kHidden) continue;
            const std::string cls = e.Class();
            const ImU32 base = cls == "worldspawn" ? IM_COL32(225, 225, 225, 255) : cls == "func_detail" ? IM_COL32(255, 170, 80, 255)
                               : cls == "func_water"  ? IM_COL32(60, 140, 255, 255)
                               : cls == "trigger_changelevel" ? IM_COL32(255, 110, 60, 255)
                                                      : IM_COL32(110, 200, 255, 255);
            for (const Brush& b : e.brushes) {
                if (b.ed & kHidden) continue;
                const bool sel = (b.ed & kSel) != 0;
                if (sel != (pass == 1)) continue;
                const ImU32 col = sel ? IM_COL32(255, 40, 40, 255) : base;
                for (const Face& f : b.faces) {
                    const size_t n = f.poly.size();
                    for (size_t i = 0; i < n; ++i) {
                        const Vec3 a = f.poly[i], z = f.poly[(i + 1) % n];
                        dl->AddLine(c.S(a[v.u], a[v.v]), c.S(z[v.u], z[v.v]), col);
                    }
                }
                // ramps: their slope's direction (top view)
                if (which == 0) {
                    Vec3 lo, hi;
                    const int sh = mapcore::Shape(b, lo, hi);
                    if (sh >= 1) {
                        const double cx = (lo.x + hi.x) / 2, cy = (lo.y + hi.y) / 2;
                        const double dx = sh == 1 ? 1 : sh == 2 ? -1 : 0, dy = sh == 3 ? 1 : sh == 4 ? -1 : 0;
                        const double len = 0.3 * (dx != 0 ? hi.x - lo.x : hi.y - lo.y);
                        const ImVec2 a = c.S(cx - dx * len, cy - dy * len), z = c.S(cx + dx * len, cy + dy * len);
                        dl->AddLine(a, z, col, 1.5f);
                        dl->AddCircleFilled(z, 3, col);
                    }
                }
            }
        }
    // ---- point entities
    for (size_t ei = 0; ei < map.ents.size(); ++ei) {
        const Entity& e = map.ents[ei];
        if (!IsPoint(e) || (e.ed & kHidden)) continue;
        Vec3 o;
        e.Origin(o);
        const ImVec2 s = c.S(o[v.u], o[v.v]);
        const float r = std::max(4.0f, static_cast<float>(8 * v.zoom));
        const std::string cls = e.Class();
        const bool sel = (e.ed & kSel) != 0;
        const ImU32 col = sel ? IM_COL32(255, 40, 40, 255) : PointColor(cls);
        dl->AddRect(ImVec2(s.x - r, s.y - r), ImVec2(s.x + r, s.y + r), col, 0, 0, sel ? 2.0f : 1.0f);
        if (cls.compare(0, 5, "light") == 0 && cls != "light_environment") {
            const char* l = e.Get("_light") ? e.Get("_light") : e.Get("light");
            double a[4] = {255, 255, 255, 300};
            const int nn = l ? std::sscanf(l, "%lf %lf %lf %lf", &a[0], &a[1], &a[2], &a[3]) : 0;
            const double rad = nn == 1 ? a[0] : a[3];
            dl->AddCircle(s, static_cast<float>(rad * v.zoom), IM_COL32(255, 220, 90, sel ? 90 : 40), 48);
        }
        if (cls == "info_player_start" || cls == "info_player_deathmatch") {
            // Harry: about 66 tall, 32 wide; his feet 24 below the marker
            const ImVec2 a = c.S(o[v.u] - 16, o[v.v] + (which == 0 ? 16 : 42)), z = c.S(o[v.u] + 16, o[v.v] - (which == 0 ? 16 : 24));
            dl->AddRect(a, z, IM_COL32(80, 230, 110, 120));
            if (which == 0) {
                const double ang = (e.Get("angle") ? std::atof(e.Get("angle")) : 0) * 3.14159265358979 / 180;
                dl->AddLine(s, c.S(o.x + std::cos(ang) * 40, o.y + std::sin(ang) * 40), col, 2);
            }
        }
        if (v.zoom > 0.15) dl->AddText(ImVec2(s.x + r + 3, s.y - r), col, cls.c_str());
    }
    // ---- the selection's box and handles (select tool)
    Vec3 slo, shi;
    const bool hasSel = doc.SelectionBounds(slo, shi);
    ImVec2 handles[8];
    if (hasSel) {
        const ImVec2 a = c.S(slo[v.u], shi[v.v]), z = c.S(shi[v.u], slo[v.v]);
        dl->AddRect(a, z, IM_COL32(255, 255, 0, 110));
        if (g_app.tool == ToolSelect && doc.SelectedBrushes()) {
            SelBoundsHandles(c, slo, shi, handles);
            for (const ImVec2& h : handles) {
                dl->AddRectFilled(ImVec2(h.x - 3, h.y - 3), ImVec2(h.x + 4, h.y + 4), IM_COL32(255, 255, 255, 255));
                dl->AddRect(ImVec2(h.x - 4, h.y - 4), ImVec2(h.x + 5, h.y + 5), IM_COL32(0, 0, 0, 255));
            }
        }
        if (v.zoom * (shi[v.u] - slo[v.u]) > 40) {
            char b[48];
            std::snprintf(b, sizeof(b), "%g", shi[v.u] - slo[v.u]);
            dl->AddText(ImVec2((a.x + z.x) / 2 - ImGui::CalcTextSize(b).x / 2, a.y - 16), IM_COL32(255, 255, 255, 200), b);
            std::snprintf(b, sizeof(b), "%g", shi[v.v] - slo[v.v]);
            dl->AddText(ImVec2(z.x + 4, (a.y + z.y) / 2 - 7), IM_COL32(255, 255, 255, 200), b);
        }
    }
    // ---- the vertex tool's handles
    std::vector<VHandle> vhs;
    if (g_app.tool == ToolVertex) {
        vhs = VertexHandles(c);
        for (const VHandle& h : vhs) {
            const bool hot = std::fabs(ImGui::GetIO().MousePos.x - h.s.x) <= 5 && std::fabs(ImGui::GetIO().MousePos.y - h.s.y) <= 5;
            dl->AddRectFilled(ImVec2(h.s.x - 3, h.s.y - 3), ImVec2(h.s.x + 4, h.s.y + 4), hot ? IM_COL32(255, 255, 0, 255) : IM_COL32(255, 255, 255, 255));
            dl->AddRect(ImVec2(h.s.x - 4, h.s.y - 4), ImVec2(h.s.x + 5, h.s.y + 5), IM_COL32(0, 0, 0, 255));
            if (h.refs.size() > 1 && hot) {
                char n[16];
                std::snprintf(n, sizeof(n), "x%zu", h.refs.size());
                dl->AddText(ImVec2(h.s.x + 7, h.s.y - 16), IM_COL32(255, 255, 0, 255), n);
            }
        }
    }
    // ---- input
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 m = io.MousePos;
    double mu, mv;
    c.W(m, mu, mv);
    if (hovered) {
        g_app.lastView = which + 1;
        char b[96];
        std::snprintf(b, sizeof(b), "%s  %g, %g", v.name, Snap(mu), Snap(mv));
        g_app.status = b;
        g_app.statusAt = -1;  // the mouse readout replaces it while over a view
    }
    if (hovered && io.MouseWheel != 0) {
        const double f = io.MouseWheel > 0 ? 1.2 : 1 / 1.2;
        const double nz = std::max(0.005, std::min(16.0, v.zoom * f));
        v.pan[0] = mu - (mu - v.pan[0]) * v.zoom / nz;
        v.pan[1] = mv - (mv - v.pan[1]) * v.zoom / nz;
        v.zoom = nz;
    }
    const bool space = ImGui::IsKeyDown(ImGuiKey_Space);
    if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || (space && ImGui::IsMouseClicked(ImGuiMouseButton_Left)))) {
        g_drag = Drag();
        g_drag.view = which, g_drag.kind = 6;
    }
    if (g_drag.view == which && g_drag.kind == 6) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Middle) || ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            v.pan[0] -= io.MouseDelta.x / v.zoom;
            v.pan[1] += io.MouseDelta.y / v.zoom;
        } else {
            g_drag = Drag();
        }
    }
    // right click: the context menu
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).x == 0 &&
        ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).y == 0) {
        // a click on something unselected selects it first
        if (!OnSelection(c, m)) {
            const std::vector<Hit> hits = HitsAt(c, m);
            if (!hits.empty()) SelectHit(hits.front(), false);
        }
        ImGui::OpenPopup("ctx2d");
    }
    if (ImGui::BeginPopup("ctx2d")) {
        const bool sel = doc.HasSelection();
        if (ImGui::MenuItem("Cut", "Ctrl+X", false, sel)) CmdCopy(true);
        if (ImGui::MenuItem("Copy", "Ctrl+C", false, sel)) CmdCopy(false);
        if (ImGui::MenuItem("Paste", "Ctrl+V")) CmdPaste(false);
        if (ImGui::MenuItem("Delete", "Del", false, sel)) CmdDelete();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, sel)) CmdDuplicate();
        ImGui::Separator();
        if (ImGui::MenuItem("Rotate 90 right", "Ctrl+R", false, sel)) CmdRotate(-90);
        if (ImGui::MenuItem("Rotate 90 left", "Ctrl+Shift+R", false, sel)) CmdRotate(90);
        if (ImGui::MenuItem("Flip horizontally", "Ctrl+L", false, sel)) CmdFlip(false);
        if (ImGui::MenuItem("Flip vertically", "Ctrl+I", false, sel)) CmdFlip(true);
        if (ImGui::MenuItem("Snap to grid", "Ctrl+B", false, sel)) CmdSnapToGrid();
        ImGui::Separator();
        if (ImGui::MenuItem("Carve others with it", "Ctrl+Shift+C", false, doc.SelectedBrushes() > 0)) CmdCarve();
        if (ImGui::MenuItem("Hollow", "Ctrl+H", false, doc.SelectedBrushes() > 0)) CmdHollow();
        if (ImGui::MenuItem("Group (func_group)", "Ctrl+G", false, doc.SelectedBrushes() > 0)) doc.GroupSelection("func_group");
        if (ImGui::MenuItem("Make detail (func_detail)", "Ctrl+T", false, doc.SelectedBrushes() > 0)) doc.GroupSelection("func_detail");
        if (ImGui::MenuItem("Make water (func_water)", nullptr, false, doc.SelectedBrushes() > 0)) doc.GroupSelection("func_water");
        if (ImGui::MenuItem("Move to the world", "Ctrl+W", false, doc.SelectedBrushes() > 0)) doc.UngroupSelection();
        ImGui::Separator();
        if (ImGui::MenuItem("Hide", "H", false, sel)) doc.HideSelection();
        if (ImGui::MenuItem("Unhide all", "U")) doc.UnhideAll();
        if (ImGui::MenuItem("Center the views here", "Ctrl+E", false, sel)) CmdCenterOnSelection();
        ImGui::EndPopup();
    }
    // left button: the tools
    if (hovered && !space && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        g_drag = Drag();
        g_drag.view = which;
        g_drag.start[0] = mu, g_drag.start[1] = mv;
        g_drag.cur[0] = mu, g_drag.cur[1] = mv;
        g_drag.startPx = m;
        // the vertex tool: a handle under the mouse drags its vertices; elsewhere it picks like Select
        if (g_app.tool == ToolVertex)
            for (const VHandle& h : vhs)
                if (std::fabs(m.x - h.s.x) <= 5 && std::fabs(m.y - h.s.y) <= 5) {
                    g_drag.kind = 7;
                    g_drag.verts = h.refs;
                    break;
                }
        if (g_drag.kind == 7) {
        } else switch (g_app.tool) {
            case ToolVertex:
            case ToolSelect:
            case ToolFaces: {
                int h = 0;
                if (hasSel && g_app.tool == ToolSelect && doc.SelectedBrushes())
                    for (int i = 0; i < 8; ++i)
                        if (std::fabs(m.x - handles[i].x) <= 6 && std::fabs(m.y - handles[i].y) <= 6) h = i + 1;
                if (h) {
                    g_drag.kind = 2, g_drag.handle = h, g_drag.lo = slo, g_drag.hi = shi;
                } else if (!io.KeyCtrl && OnSelection(c, m)) {
                    g_drag.kind = 1;
                } else {
                    std::vector<Hit> hits = HitsAt(c, m);
                    if (!hits.empty()) {
                        // the same spot again: the next one down
                        const bool same = std::fabs(m.x - g_lastClick.x) < 3 && std::fabs(m.y - g_lastClick.y) < 3;
                        g_cycle = same ? (g_cycle + 1) % static_cast<int>(hits.size()) : 0;
                        g_lastClick = m;
                        SelectHit(hits[static_cast<size_t>(g_cycle)], io.KeyCtrl);
                        g_drag.kind = io.KeyCtrl ? 0 : 1;
                    } else {
                        if (!io.KeyCtrl) doc.ClearSelection();
                        g_drag.kind = 3;
                    }
                }
                if (g_drag.kind == 1) doc.SelectionBounds(g_drag.lo, g_drag.hi);
                break;
            }
            case ToolBlock: g_drag.kind = 4; break;
            case ToolEntity: {
                Vec3 o;
                o[v.u] = Snap(mu), o[v.v] = Snap(mv);
                o[v.d] = (g_app.depthLo[which] + g_app.depthHi[which]) / 2;
                if (hasSel) o[v.d] = (slo[v.d] + shi[v.d]) / 2;
                PlaceEntity(o);
                break;
            }
            case ToolClip: {
                g_drag.kind = 5;
                g_clip.view = which;
                g_clip.a[0] = g_clip.b[0] = Snap(mu), g_clip.a[1] = g_clip.b[1] = Snap(mv);
                g_clip.depth = hasSel ? (slo[v.d] + shi[v.d]) / 2 : 0;
                break;
            }
            default: break;
        }
    }
    if (g_drag.view == which && ((g_drag.kind >= 1 && g_drag.kind <= 5) || g_drag.kind == 7)) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            g_drag.cur[0] = mu, g_drag.cur[1] = mv;
            if (!g_drag.active && (std::fabs(m.x - g_drag.startPx.x) > 3 || std::fabs(m.y - g_drag.startPx.y) > 3)) {
                g_drag.active = true;
                if (g_drag.kind == 7) {
                    doc.Begin("Move vertices");
                    g_drag.base = doc.map;
                }
                if (g_drag.kind == 1 || g_drag.kind == 2) {
                    if (g_drag.kind == 1 && io.KeyShift) {  // Shift+drag: a copy moves (Hammer's clone)
                        doc.DuplicateSelection(V(0, 0, 0));
                        doc.SelectionBounds(g_drag.lo, g_drag.hi);
                    }
                    doc.Begin(g_drag.kind == 1 ? "Move" : "Scale");
                    g_drag.base = doc.map;
                }
            }
            if (g_drag.active) {
                if (g_drag.kind == 1) {
                    // the selection's corner lands on the grid
                    Vec3 dvec;
                    dvec[v.u] = Snap(g_drag.lo[v.u] + mu - g_drag.start[0]) - g_drag.lo[v.u];
                    dvec[v.v] = Snap(g_drag.lo[v.v] + mv - g_drag.start[1]) - g_drag.lo[v.v];
                    doc.PreviewTransform(g_drag.base, mapcore::Translation(dvec));
                } else if (g_drag.kind == 2) {
                    Vec3 lo = g_drag.lo, hi = g_drag.hi;
                    int iu, iv;
                    HandleSides(g_drag.handle, iu, iv);
                    const double g = std::max(1.0, Grid());
                    if (iu < 0) lo[v.u] = std::min(Snap(g_drag.lo[v.u] + mu - g_drag.start[0]), hi[v.u] - g);
                    if (iu > 0) hi[v.u] = std::max(Snap(g_drag.hi[v.u] + mu - g_drag.start[0]), lo[v.u] + g);
                    if (iv < 0) lo[v.v] = std::min(Snap(g_drag.lo[v.v] + mv - g_drag.start[1]), hi[v.v] - g);
                    if (iv > 0) hi[v.v] = std::max(Snap(g_drag.hi[v.v] + mv - g_drag.start[1]), lo[v.v] + g);
                    Xform x;
                    for (int k = 0; k < 3; ++k) {
                        const double w0 = g_drag.hi[k] - g_drag.lo[k];
                        const double s = w0 > 1e-9 ? (hi[k] - lo[k]) / w0 : 1;
                        x.a[k][k] = s;
                        x.t[k] = lo[k] - g_drag.lo[k] * s;
                    }
                    doc.PreviewTransform(g_drag.base, x);
                } else if (g_drag.kind == 7) {
                    // each brush with a dragged corner: the hull of its corners with those moved
                    const Vec3 at = g_drag.verts.front().at;
                    const double du = Snap(at[v.u] + mu - g_drag.start[0]) - at[v.u], dv = Snap(at[v.v] + mv - g_drag.start[1]) - at[v.v];
                    doc.map = g_drag.base;
                    std::vector<std::pair<int, int>> done;
                    for (const Drag::VRef& r : g_drag.verts) {
                        if (std::find(done.begin(), done.end(), std::make_pair(r.ent, r.brush)) != done.end()) continue;
                        done.push_back({r.ent, r.brush});
                        const Brush& b0 = g_drag.base.ents[static_cast<size_t>(r.ent)].brushes[static_cast<size_t>(r.brush)];
                        std::vector<Vec3> cs = mapcore::Corners(b0);
                        for (const Drag::VRef& q : g_drag.verts)
                            if (q.ent == r.ent && q.brush == r.brush && q.corner < static_cast<int>(cs.size())) {
                                cs[static_cast<size_t>(q.corner)][v.u] += du;
                                cs[static_cast<size_t>(q.corner)][v.v] += dv;
                            }
                        Brush nb;
                        if (mapcore::BrushFromPoints(cs, &b0, g_app.set.material, nb)) {
                            nb.ed = b0.ed;
                            doc.map.ents[static_cast<size_t>(r.ent)].brushes[static_cast<size_t>(r.brush)] = nb;
                        }
                    }
                    doc.Touch();
                } else if (g_drag.kind == 5) {
                    g_clip.b[0] = Snap(mu), g_clip.b[1] = Snap(mv);
                }
            }
        } else {
            // released
            if (g_drag.kind == 3 && g_drag.active) {  // marquee: what lies wholly inside
                const double ulo = std::min(g_drag.start[0], mu), uhi = std::max(g_drag.start[0], mu);
                const double vlo = std::min(g_drag.start[1], mv), vhi = std::max(g_drag.start[1], mv);
                for (size_t ei = 0; ei < map.ents.size(); ++ei) {
                    Entity& e = doc.map.ents[ei];
                    if (e.ed & kHidden) continue;
                    if (IsPoint(e)) {
                        Vec3 o;
                        e.Origin(o);
                        if (o[v.u] >= ulo && o[v.u] <= uhi && o[v.v] >= vlo && o[v.v] <= vhi) e.ed |= kSel;
                        continue;
                    }
                    for (Brush& b : e.brushes) {
                        Vec3 lo, hi;
                        if ((b.ed & kHidden) || !b.Bounds(lo, hi)) continue;
                        if (lo[v.u] >= ulo && hi[v.u] <= uhi && lo[v.v] >= vlo && hi[v.v] <= vhi) b.ed |= kSel;
                    }
                }
                doc.Touch();
            } else if (g_drag.kind == 4 && g_drag.active) {  // a new brush
                Vec3 lo, hi;
                lo[v.u] = Snap(std::min(g_drag.start[0], mu)), hi[v.u] = Snap(std::max(g_drag.start[0], mu));
                lo[v.v] = Snap(std::min(g_drag.start[1], mv)), hi[v.v] = Snap(std::max(g_drag.start[1], mv));
                if (hi[v.u] - lo[v.u] < Grid()) hi[v.u] = lo[v.u] + Grid();
                if (hi[v.v] - lo[v.v] < Grid()) hi[v.v] = lo[v.v] + Grid();
                // its depth: the selection's, else the last block's in this view
                lo[v.d] = g_app.depthLo[which], hi[v.d] = g_app.depthHi[which];
                if (hasSel && shi[v.d] - slo[v.d] >= 1) lo[v.d] = slo[v.d], hi[v.d] = shi[v.d];
                // the other views keep this block's extent for their depth
                for (int k = 0; k < 3; ++k) {
                    g_app.depthLo[k] = lo[g_v2[k].d];
                    g_app.depthHi[k] = hi[g_v2[k].d];
                }
                const std::vector<Brush> made = MakePrims(lo, hi);
                if (made.size() == 1) g_app.doc.AddBrush(made.front(), "Add block");
                else g_app.doc.AddBrushes(made, std::string("Add ") + kPrimNames[g_app.set.prim]);
                char b[96];
                std::snprintf(b, sizeof(b), "block %g x %g x %g", hi.x - lo.x, hi.y - lo.y, hi.z - lo.z);
                Say(b);
            }
            g_drag.kind = 0;
            g_drag.view = -1;
        }
    }
    // drag feedback
    if (g_drag.view == which && g_drag.active && (g_drag.kind == 3 || g_drag.kind == 4)) {
        double a0 = g_drag.start[0], b0 = g_drag.start[1], a1 = mu, b1 = mv;
        if (g_drag.kind == 4) a0 = Snap(a0), b0 = Snap(b0), a1 = Snap(a1), b1 = Snap(b1);
        const ImVec2 a = c.S(std::min(a0, a1), std::max(b0, b1)), z = c.S(std::max(a0, a1), std::min(b0, b1));
        dl->AddRect(a, z, g_drag.kind == 3 ? IM_COL32(255, 255, 255, 200) : IM_COL32(255, 255, 0, 255), 0, 0, 1.5f);
        if (g_drag.kind == 4) {
            char b[64];
            std::snprintf(b, sizeof(b), "%g x %g", std::fabs(a1 - a0), std::fabs(b1 - b0));
            dl->AddText(ImVec2(z.x + 6, z.y + 2), IM_COL32(255, 255, 0, 255), b);
        }
    }
    // the clip line
    if (g_clip.view == which && g_app.tool == ToolClip) {
        const ImVec2 a = c.S(g_clip.a[0], g_clip.a[1]), z = c.S(g_clip.b[0], g_clip.b[1]);
        dl->AddLine(a, z, IM_COL32(255, 255, 255, 255), 2);
        dl->AddCircleFilled(a, 4, IM_COL32(255, 255, 255, 255));
        dl->AddCircleFilled(z, 4, IM_COL32(255, 255, 255, 255));
        Vec3 n;
        double d;
        if (ClipPlane(g_clip, n, d)) {
            const ImVec2 mid((a.x + z.x) / 2, (a.y + z.y) / 2);
            const float nx = static_cast<float>(n[v.u]), ny = static_cast<float>(-n[v.v]);
            dl->AddLine(mid, ImVec2(mid.x + nx * 24, mid.y + ny * 24), IM_COL32(120, 255, 120, 255), 2);
            dl->AddText(ImVec2(mid.x + nx * 28, mid.y + ny * 28), IM_COL32(120, 255, 120, 255), "front");
        }
    }
    // the view's name
    {
        char lab[96];
        std::snprintf(lab, sizeof(lab), "%s   grid %g%s", v.name, Grid(), g_app.set.snap ? "" : " (off)");
        dl->AddRectFilled(c.p0, ImVec2(c.p0.x + ImGui::CalcTextSize(lab).x + 10, c.p0.y + ImGui::GetTextLineHeight() + 4), IM_COL32(0, 0, 0, 180));
        dl->AddText(ImVec2(c.p0.x + 5, c.p0.y + 2), hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(170, 170, 170, 255), lab);
    }
    // keys while over this view: nudge in its plane (Shift: one unit)
    if (hovered && !io.KeyCtrl && doc.HasSelection()) {
        const double step = io.KeyShift ? 1 : Grid();
        Vec3 dv;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) dv[v.u] = -step;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) dv[v.u] = step;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) dv[v.v] = step;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) dv[v.v] = -step;
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) dv[v.d] = step;
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) dv[v.d] = -step;
        if (dv.x != 0 || dv.y != 0 || dv.z != 0) doc.Nudge(dv);
    }
    dl->PopClipRect();
}

// ================================================================ the 3D view
namespace {
IDirect3DDevice9* g_dev = nullptr;
IDirect3DTexture9* g_rt = nullptr;
IDirect3DSurface9 *g_rts = nullptr, *g_ds = nullptr;
UINT g_rtW = 0, g_rtH = 0;

struct Cam {
    Vec3 pos = V(-700, -700, 500);
    double yaw = 45, pitch = -30;  // degrees; yaw from +x towards +y
    double fov = 75;
} g_cam;

struct Vtx {
    float x, y, z;
    D3DCOLOR c;
};
std::vector<Vtx> g_tris, g_lines, g_selTris, g_selLines, g_alphaTris;
int g_built = -1;
std::vector<Vtx> g_bdTris;  // the game level (backdrop)
// textured: the game's own textures (gametex.h), one batch per texture
struct TVtx {
    float x, y, z;
    D3DCOLOR c;
    float u, v;
};
struct TBatch {
    IDirect3DTexture9* tex = nullptr;
    bool alpha = false;
    std::vector<TVtx> v;
};
std::vector<TBatch> g_bdBatches, g_brushBatches;
int g_bdTexBuilt = -1;
void BuildBackdropTextured() {
    g_bdBatches.clear();
    std::map<uint32_t, size_t> at;
    const leveldata::Dataset* ds = BackdropDataset();
    for (const BackdropTri& t : g_backdrop.tris) {
        auto it = at.find(t.shader);
        if (it == at.end()) {
            const GameTex& gt = GameTextureOfShader(t.shader, ds);
            TBatch b;
            b.tex = gt.tex, b.alpha = gt.alpha;
            it = at.emplace(t.shader, g_bdBatches.size()).first;
            g_bdBatches.push_back(std::move(b));
        }
        TBatch& b = g_bdBatches[it->second];
        for (int j = 0; j < 3; ++j) {
            // textured: the model's own baked light; untextured surfaces keep the shaded colour
            D3DCOLOR c = b.tex ? (t.lit[j] & 0xFFFFFF ? t.lit[j] | 0xFF000000u : 0xFF808080u) : t.c[j];
            b.v.push_back({t.p[j][0], t.p[j][1], t.p[j][2], c, t.uv[j][0], t.uv[j][1]});
        }
    }
    g_bdTexBuilt = g_backdrop.stamp;
}
void DrawT(const std::vector<TVtx>& v) {
    const size_t chunk = 3 * 20000;
    for (size_t at = 0; at < v.size(); at += chunk) {
        const size_t n = std::min(chunk, v.size() - at);
        g_dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(n / 3), &v[at], sizeof(TVtx));
    }
}
// draws batches: textured ones modulated by their colour (x2 for half-scale baked light), cut-outs
// alpha-tested; untextured ones by colour alone
void DrawBatches(const std::vector<TBatch>& bs, bool light2x) {
    g_dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    for (DWORD k = D3DSAMP_ADDRESSU; k <= D3DSAMP_ADDRESSV; ++k) g_dev->SetSamplerState(0, static_cast<D3DSAMPLERSTATETYPE>(k), D3DTADDRESS_WRAP);
    g_dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    g_dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    g_dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    g_dev->SetRenderState(D3DRS_ALPHAREF, 96);
    g_dev->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    for (const TBatch& b : bs) {
        if (b.v.empty()) continue;
        if (b.tex) {
            g_dev->SetTexture(0, b.tex);
            g_dev->SetTextureStageState(0, D3DTSS_COLOROP, light2x ? D3DTOP_MODULATE2X : D3DTOP_MODULATE);
            g_dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            g_dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
            g_dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            g_dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            g_dev->SetRenderState(D3DRS_ALPHATESTENABLE, b.alpha ? TRUE : FALSE);
        } else {
            g_dev->SetTexture(0, nullptr);
            g_dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            g_dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            g_dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            g_dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
            g_dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        }
        DrawT(b.v);
    }
    g_dev->SetTexture(0, nullptr);
    g_dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    g_dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    g_dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    g_dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    g_dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    g_dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
}
#ifndef BD_CULL
#define BD_CULL D3DCULL_CW
#endif
int g_bdBuilt = -1;
float g_bdOpacity = -1;
void BuildBackdrop3D() {
    g_bdTris.clear();
    const DWORD a = static_cast<DWORD>(std::max(0.0f, std::min(1.0f, g_backdrop.opacity)) * 255) << 24;
    for (const BackdropTri& t : g_backdrop.tris)
        for (int j = 0; j < 3; ++j) g_bdTris.push_back({t.p[j][0], t.p[j][1], t.p[j][2], (t.c[j] & 0xFFFFFF) | a});
    g_bdBuilt = g_backdrop.stamp, g_bdOpacity = g_backdrop.opacity;
}

Vec3 Fwd() {
    const double y = g_cam.yaw * 3.14159265358979 / 180, p = g_cam.pitch * 3.14159265358979 / 180;
    return V(std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), std::sin(p));
}
Vec3 Right() { return mapcore::Norm(mapcore::Cross(Fwd(), V(0, 0, 1))); }
Vec3 Up() { return mapcore::Cross(Right(), Fwd()); }

D3DCOLOR ToD3D(ImU32 c) {  // ImGui ABGR -> D3D ARGB
    return D3DCOLOR_ARGB((c >> 24) & 0xFF, c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF);
}

void AddPoly(std::vector<Vtx>& out, const std::vector<Vec3>& poly, D3DCOLOR col) {
    for (size_t i = 1; i + 1 < poly.size(); ++i) {
        const Vec3* p[3] = {&poly[0], &poly[i], &poly[i + 1]};
        for (const Vec3* q : p) out.push_back({static_cast<float>(q->x), static_cast<float>(q->y), static_cast<float>(q->z), col});
    }
}
void AddEdges(std::vector<Vtx>& out, const std::vector<Vec3>& poly, D3DCOLOR col) {
    for (size_t i = 0; i < poly.size(); ++i) {
        const Vec3 a = poly[i], b = poly[(i + 1) % poly.size()];
        out.push_back({static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z), col});
        out.push_back({static_cast<float>(b.x), static_cast<float>(b.y), static_cast<float>(b.z), col});
    }
}
std::vector<Vec3> BoxPoly(Vec3 lo, Vec3 hi, int face) {  // the 6 faces of a box
    const Vec3 c[8] = {V(lo.x, lo.y, lo.z), V(hi.x, lo.y, lo.z), V(hi.x, hi.y, lo.z), V(lo.x, hi.y, lo.z),
                       V(lo.x, lo.y, hi.z), V(hi.x, lo.y, hi.z), V(hi.x, hi.y, hi.z), V(lo.x, hi.y, hi.z)};
    static const int f[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
    return {c[f[face][0]], c[f[face][1]], c[f[face][2]], c[f[face][3]]};
}

void Build3D() {
    g_tris.clear(), g_lines.clear(), g_selTris.clear(), g_selLines.clear(), g_alphaTris.clear();
    g_brushBatches.clear();
    std::map<IDirect3DTexture9*, size_t> batchOf;
    const Vec3 light = mapcore::Norm(V(0.35, 0.5, 0.8));
    for (const Entity& e : g_app.doc.map.ents) {
        if (e.ed & kHidden) continue;
        for (const Brush& b : e.brushes) {
            if (b.ed & kHidden) continue;
            const bool sel = (b.ed & kSel) != 0;
            const bool water = e.Class() == "func_water";
            for (const Face& f : b.faces) {
                const float shade = static_cast<float>(0.55 + 0.45 * std::max(0.0, mapcore::Dot(f.n, light)) + 0.1 * f.n.z);
                const ImU32 ic = water ? IM_COL32(40, 120, 220, 110) : MaterialColor(f.tex, shade);
                const bool alpha = ((ic >> 24) & 0xFF) < 255;
                D3DCOLOR col = ToD3D(ic);
                const GameTex& gt = g_app.set.tex3d && !alpha && !water ? GameTextureOfMaterial(f.tex) : GameTex();
                if (gt.tex) {
                    auto it = batchOf.find(gt.tex);
                    if (it == batchOf.end()) {
                        TBatch nb;
                        nb.tex = gt.tex, nb.alpha = gt.alpha;
                        it = batchOf.emplace(gt.tex, g_brushBatches.size()).first;
                        g_brushBatches.push_back(std::move(nb));
                    }
                    const int g = static_cast<int>(std::min(1.0f, shade * 0.9f) * 255);
                    const D3DCOLOR lc = D3DCOLOR_ARGB(255, g, g, g);
                    for (size_t i = 1; i + 1 < f.poly.size(); ++i) {
                        const Vec3* q[3] = {&f.poly[0], &f.poly[i], &f.poly[i + 1]};
                        for (const Vec3* pq : q) {
                            double u = 0, vv = 0;
                            f.Uv(*pq, gt.w, gt.h, u, vv);
                            g_brushBatches[it->second].v.push_back(
                                {static_cast<float>(pq->x), static_cast<float>(pq->y), static_cast<float>(pq->z), lc, static_cast<float>(u), static_cast<float>(vv)});
                        }
                    }
                } else {
                    AddPoly(alpha ? g_alphaTris : g_tris, f.poly, col);
                }
                AddEdges(sel ? g_selLines : g_lines, f.poly, sel ? D3DCOLOR_ARGB(255, 255, 40, 40) : D3DCOLOR_ARGB(110, 0, 0, 0));
                if (sel || (f.ed & kSel)) AddPoly(g_selTris, f.poly, (f.ed & kSel) ? D3DCOLOR_ARGB(140, 255, 40, 40) : D3DCOLOR_ARGB(70, 255, 0, 0));
            }
        }
        if (!mapcore::BrushClass(e.Class()) && e.Class() != "worldspawn") {
            Vec3 o;
            e.Origin(o);
            const std::string cls = e.Class();
            const double r = cls == "info_player_start" ? 16 : 8;
            const Vec3 lo = cls == "info_player_start" ? o + V(-16, -16, -24) : o - V(r, r, r);
            const Vec3 hi = cls == "info_player_start" ? o + V(16, 16, 42) : o + V(r, r, r);
            const bool sel = (e.ed & kSel) != 0;
            const D3DCOLOR col = ToD3D(PointColor(cls));
            for (int k = 0; k < 6; ++k) {
                const std::vector<Vec3> p = BoxPoly(lo, hi, k);
                AddPoly(g_tris, p, col);
                AddEdges(sel ? g_selLines : g_lines, p, sel ? D3DCOLOR_ARGB(255, 255, 40, 40) : D3DCOLOR_ARGB(160, 0, 0, 0));
            }
        }
    }
    // a faint floor grid at z = 0
    for (int i = -16; i <= 16; ++i) {
        const float a = static_cast<float>(i * 256), e = 4096;
        const D3DCOLOR c = i == 0 ? D3DCOLOR_ARGB(120, 0, 140, 140) : D3DCOLOR_ARGB(50, 120, 120, 120);
        g_lines.push_back({a, -e, 0, c}), g_lines.push_back({a, e, 0, c});
        g_lines.push_back({-e, a, 0, c}), g_lines.push_back({e, a, 0, c});
    }
    g_built = g_app.doc.changes;
}

bool Ensure(UINT w, UINT h) {
    if (!g_dev) return false;
    if (g_rt && g_rtW == w && g_rtH == h) return true;
    Views3DDeviceLost();
    if (FAILED(g_dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &g_rt, nullptr))) return false;
    g_rt->GetSurfaceLevel(0, &g_rts);
    if (FAILED(g_dev->CreateDepthStencilSurface(w, h, D3DFMT_D24X8, D3DMULTISAMPLE_NONE, 0, TRUE, &g_ds, nullptr)) &&
        FAILED(g_dev->CreateDepthStencilSurface(w, h, D3DFMT_D16, D3DMULTISAMPLE_NONE, 0, TRUE, &g_ds, nullptr))) {
        Views3DDeviceLost();
        return false;
    }
    g_rtW = w, g_rtH = h;
    return true;
}

void DrawList(D3DPRIMITIVETYPE t, const std::vector<Vtx>& v, int per) {
    const size_t chunk = static_cast<size_t>(per) * 20000;
    for (size_t at = 0; at < v.size(); at += chunk) {
        const size_t n = std::min(chunk, v.size() - at);
        g_dev->DrawPrimitiveUP(t, static_cast<UINT>(n / static_cast<size_t>(per)), &v[at], sizeof(Vtx));
    }
}

void Render(UINT w, UINT h) {
    IDirect3DSurface9 *oldRt = nullptr, *oldDs = nullptr;
    g_dev->GetRenderTarget(0, &oldRt);
    g_dev->GetDepthStencilSurface(&oldDs);
    IDirect3DStateBlock9* sb = nullptr;
    g_dev->CreateStateBlock(D3DSBT_ALL, &sb);
    g_dev->SetRenderTarget(0, g_rts);
    g_dev->SetDepthStencilSurface(g_ds);
    D3DVIEWPORT9 vp = {0, 0, w, h, 0, 1};
    g_dev->SetViewport(&vp);
    g_dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, D3DCOLOR_XRGB(30, 34, 40), 1.0f, 0);
    // view: x right, y up, z forward (left-handed for Direct3D) from the map's z-up world
    const Vec3 f = Fwd(), r = Right(), u = Up(), e = g_cam.pos;
    D3DMATRIX view = {};
    view._11 = static_cast<float>(r.x), view._12 = static_cast<float>(u.x), view._13 = static_cast<float>(f.x);
    view._21 = static_cast<float>(r.y), view._22 = static_cast<float>(u.y), view._23 = static_cast<float>(f.y);
    view._31 = static_cast<float>(r.z), view._32 = static_cast<float>(u.z), view._33 = static_cast<float>(f.z);
    view._41 = static_cast<float>(-mapcore::Dot(r, e)), view._42 = static_cast<float>(-mapcore::Dot(u, e)), view._43 = static_cast<float>(-mapcore::Dot(f, e));
    view._44 = 1;
    const float zn = 4, zf = 262144, ys = static_cast<float>(1 / std::tan(g_cam.fov * 3.14159265358979 / 360)), xs = ys * h / w;
    D3DMATRIX proj = {};
    proj._11 = xs, proj._22 = ys, proj._33 = zf / (zf - zn), proj._34 = 1, proj._43 = -zn * zf / (zf - zn);
    D3DMATRIX ident = {};
    ident._11 = ident._22 = ident._33 = ident._44 = 1;
    g_dev->SetTransform(D3DTS_WORLD, &ident);
    g_dev->SetTransform(D3DTS_VIEW, &view);
    g_dev->SetTransform(D3DTS_PROJECTION, &proj);
    g_dev->SetVertexShader(nullptr);
    g_dev->SetPixelShader(nullptr);
    g_dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    g_dev->SetTexture(0, nullptr);
    g_dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    g_dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    g_dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    g_dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    g_dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    g_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    g_dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    g_dev->SetRenderState(D3DRS_FILLMODE, g_app.set.wire3d ? D3DFILL_WIREFRAME : D3DFILL_SOLID);
    g_dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    g_dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    g_dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    g_dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    if (g_bdBuilt != g_backdrop.stamp || g_bdOpacity != g_backdrop.opacity) BuildBackdrop3D();
    const bool bd = g_backdrop.loaded && g_backdrop.in3d && !g_bdTris.empty();
    const bool bdSolid = g_backdrop.opacity >= 0.99f;
    if (SUCCEEDED(g_dev->BeginScene())) {
        if (bd && bdSolid) {
            g_dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
            // the level's back faces left out: its outer shell (cliffs, the sky dome) is see-through from outside
            g_dev->SetRenderState(D3DRS_CULLMODE, g_backdrop.cull ? BD_CULL : D3DCULL_NONE);
            // a hair behind: where the map lies on the level's ground, the map's surface shows (no stripes)
            const float bdBias = 0.00004f, bdSlope = 1.5f;
            DWORD bb, bs;
            std::memcpy(&bb, &bdBias, 4);
            std::memcpy(&bs, &bdSlope, 4);
            g_dev->SetRenderState(D3DRS_DEPTHBIAS, bb);
            g_dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, bs);
            if (g_app.set.tex3d) {
                if (g_bdTexBuilt != g_backdrop.stamp) BuildBackdropTextured();
                DrawBatches(g_bdBatches, g_backdrop.light2x);
            } else {
                DrawList(D3DPT_TRIANGLELIST, g_bdTris, 3);
            }
            g_dev->SetRenderState(D3DRS_DEPTHBIAS, 0);
            g_dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
            g_dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            g_dev->SetRenderState(D3DRS_FILLMODE, g_app.set.wire3d ? D3DFILL_WIREFRAME : D3DFILL_SOLID);
        }
        DrawList(D3DPT_TRIANGLELIST, g_tris, 3);
        if (!g_brushBatches.empty()) DrawBatches(g_brushBatches, false);
        g_dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
        g_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        g_dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        g_dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        // edges a hair in front of their faces
        const float bias = -0.00002f;
        DWORD biasBits;
        std::memcpy(&biasBits, &bias, 4);
        g_dev->SetRenderState(D3DRS_DEPTHBIAS, biasBits);
        DrawList(D3DPT_LINELIST, g_lines, 2);
        g_dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        if (bd && !bdSolid) {
            g_dev->SetRenderState(D3DRS_DEPTHBIAS, 0);
            DrawList(D3DPT_TRIANGLELIST, g_bdTris, 3);
            g_dev->SetRenderState(D3DRS_DEPTHBIAS, biasBits);
        }
        DrawList(D3DPT_TRIANGLELIST, g_alphaTris, 3);
        DrawList(D3DPT_TRIANGLELIST, g_selTris, 3);
        // the selection's edges show through everything, faintly
        DrawList(D3DPT_LINELIST, g_selLines, 2);
        g_dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_GREATER);
        std::vector<Vtx> faint = g_selLines;
        for (Vtx& v : faint) v.c = D3DCOLOR_ARGB(70, 255, 40, 40);
        DrawList(D3DPT_LINELIST, faint, 2);
        g_dev->EndScene();
    }
    if (sb) {
        sb->Apply();
        sb->Release();
    }
    g_dev->SetRenderTarget(0, oldRt);
    g_dev->SetDepthStencilSurface(oldDs);
    if (oldRt) oldRt->Release();
    if (oldDs) oldDs->Release();
}

bool Project(Vec3 p, ImVec2 p0, ImVec2 size, ImVec2& out) {
    const Vec3 d = p - g_cam.pos;
    const double z = mapcore::Dot(d, Fwd());
    if (z < 4) return false;
    const double t = std::tan(g_cam.fov * 3.14159265358979 / 360);
    const double x = mapcore::Dot(d, Right()) / (z * t * size.x / size.y), y = mapcore::Dot(d, Up()) / (z * t);
    out = ImVec2(static_cast<float>(p0.x + (x + 1) * 0.5 * size.x), static_cast<float>(p0.y + (1 - y) * 0.5 * size.y));
    return true;
}
Vec3 Ray(ImVec2 m, ImVec2 p0, ImVec2 size) {
    const double t = std::tan(g_cam.fov * 3.14159265358979 / 360);
    const double x = ((m.x - p0.x) / size.x * 2 - 1) * t * size.x / size.y, y = (1 - (m.y - p0.y) / size.y * 2) * t;
    return mapcore::Norm(Fwd() + Right() * x + Up() * y);
}

struct Pick3 {
    int ent = -1, brush = -1, face = -1;
    double t = 1e30;
};
// a move dragged in the 3D view
struct Drag3 {
    bool armed = false, moving = false;
    ImVec2 startPx;
    Vec3 hit, n, lo, hi, camAt;
    double dist = 0;
    Map base;
} g_drag3;
Pick3 Pick(Vec3 o, Vec3 dir) {
    Pick3 best;
    const Map& map = g_app.doc.map;
    for (size_t ei = 0; ei < map.ents.size(); ++ei) {
        const Entity& e = map.ents[ei];
        if (e.ed & kHidden) continue;
        for (size_t bi = 0; bi < e.brushes.size(); ++bi) {
            const Brush& b = e.brushes[bi];
            if (b.ed & kHidden) continue;
            double t = 0;
            int f = -1;
            if (mapcore::RayHit(b, o, dir, t, f) && t < best.t) best = {static_cast<int>(ei), static_cast<int>(bi), f, t};
        }
        if (!mapcore::BrushClass(e.Class()) && e.Class() != "worldspawn") {
            Vec3 c;
            e.Origin(c);
            const Brush box = mapcore::MakeBox(c - V(10, 10, 10), c + V(10, 10, 10), "x");
            double t = 0;
            int f = -1;
            if (mapcore::RayHit(box, o, dir, t, f) && t < best.t) best = {static_cast<int>(ei), -1, -1, t};
        }
    }
    return best;
}
}  // namespace

void Views3DSetDevice(IDirect3DDevice9* dev) {
    g_dev = dev;
    GameTexSetDevice(dev);
}
void Views3DDeviceLost() {
    if (g_rts) g_rts->Release(), g_rts = nullptr;
    if (g_rt) g_rt->Release(), g_rt = nullptr;
    if (g_ds) g_ds->Release(), g_ds = nullptr;
    g_rtW = g_rtH = 0;
}

void Frame3D() {
    Vec3 lo, hi;
    if (!MapBounds(lo, hi)) lo = V(-256, -256, 0), hi = V(256, 256, 128);
    const Vec3 c = (lo + hi) * 0.5;
    const double r = std::max(256.0, mapcore::Length(hi - lo) * 0.6);
    g_cam.yaw = 45, g_cam.pitch = -30;
    g_cam.pos = c - Fwd() * (r / std::tan(g_cam.fov * 3.14159265358979 / 360));
}

void SetCamAngles(double yaw, double pitch) { g_cam.yaw = yaw, g_cam.pitch = pitch; }
// a point to put something new: in front of the 3D camera (on a game level's surface there when the
// look hits it within 1024 units, else 256 ahead), on the grid
Vec3 PlaceAhead() {
    Vec3 p = g_cam.pos + Fwd() * 256.0;
    double t = 0;
    Vec3 n;
    if (g_backdrop.loaded && BackdropRay(g_cam.pos, Fwd(), t, n) && t < 1024) p = g_cam.pos + Fwd() * t;
    const double g = Grid() > 0 ? Grid() : 8;
    return V(std::round(p.x / g) * g, std::round(p.y / g) * g, std::round(p.z / g) * g);
}
void SetCam(double x, double y, double z, double yaw, double pitch) { g_cam.pos = V(x, y, z), g_cam.yaw = yaw, g_cam.pitch = pitch; }
std::vector<Brush> MakePrimsAt(Vec3 lo, Vec3 hi) { return MakePrims(lo, hi); }
void Look3DAt(Vec3 lo, Vec3 hi) {
    const Vec3 c = (lo + hi) * 0.5;
    const double r = std::max(96.0, mapcore::Length(hi - lo) * 0.7);
    g_cam.pos = c - Fwd() * (r / std::tan(g_cam.fov * 3.14159265358979 / 360));
}

void Draw3DView(ImVec2 size, bool) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const UINT w = static_cast<UINT>(std::max(16.0f, size.x)), h = static_cast<UINT>(std::max(16.0f, size.y));
    if (g_built != g_app.doc.changes) Build3D();
    const bool ok = Ensure(w, h);
    if (ok) Render(w, h);
    ImGui::InvisibleButton("view3d", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    // a mouse button held on the view makes it the active item: flying and dragging go on then (only
    // another active item, a text field, stops the keys)
    const bool active = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, ImVec2(p0.x + size.x, p0.y + size.y), true);
    if (ok) dl->AddImage(reinterpret_cast<ImTextureID>(g_rt), p0, ImVec2(p0.x + size.x, p0.y + size.y));
    else dl->AddText(ImVec2(p0.x + 8, p0.y + 24), IM_COL32(255, 120, 120, 255), "the 3D view could not get a render target");
    // labels of point entities
    for (const Entity& e : g_app.doc.map.ents) {
        if (mapcore::BrushClass(e.Class()) || e.Class() == "worldspawn" || (e.ed & kHidden)) continue;
        Vec3 o;
        e.Origin(o);
        ImVec2 s;
        if (Project(o + V(0, 0, 20), p0, size, s) && mapcore::Length(o - g_cam.pos) < 3000)
            dl->AddText(ImVec2(s.x - ImGui::CalcTextSize(e.Class().c_str()).x / 2, s.y - 14), PointColor(e.Class()), e.Class().c_str());
    }
    if (g_backdrop.loaded && g_backdrop.objects) {
        // dots for the level's objects; names for the near ones and the one under the mouse
        const ImVec2 mp = ImGui::GetIO().MousePos;
        int named = 0;
        for (const BackdropMarker& m : g_backdrop.markers) {
            const double dist = mapcore::Length(m.at - g_cam.pos);
            if (dist > 4000) continue;
            ImVec2 s;
            if (!Project(m.at, p0, size, s)) continue;
            dl->AddCircleFilled(s, 3, IM_COL32(200, 160, 255, 220));
            const bool hot = hovered && std::fabs(mp.x - s.x) < 5 && std::fabs(mp.y - s.y) < 5;
            if (hot || (dist < 700 && named < 30)) {
                dl->AddText(ImVec2(s.x + 5, s.y - 7), hot ? IM_COL32(255, 255, 255, 255) : IM_COL32(220, 190, 255, 200), m.label.c_str());
                ++named;
            }
        }
    }
    ImGuiIO& io = ImGui::GetIO();
    // camera: right drag looks, WASD (+ Q / E down, up) flies while over the view, Shift faster,
    // wheel moves along the view, middle drag slides
    static bool looking = false;
    // Alt+click: the face's material becomes the current one; Alt+right click puts the current one on it
    if (hovered && io.KeyAlt && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        const Pick3 p = Pick(g_cam.pos, Ray(io.MousePos, p0, size));
        if (p.brush >= 0) {
            Face& f = g_app.doc.map.ents[static_cast<size_t>(p.ent)].brushes[static_cast<size_t>(p.brush)].faces[static_cast<size_t>(p.face)];
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                g_app.set.material = f.tex;
                Say("current material: " + f.tex);
            } else if (f.tex != g_app.set.material) {
                g_app.doc.Begin("Material " + g_app.set.material);
                g_app.doc.map.ents[static_cast<size_t>(p.ent)].brushes[static_cast<size_t>(p.brush)].faces[static_cast<size_t>(p.face)].tex =
                    g_app.set.material;
            }
        }
    }
    const bool wasLooking = looking;
    if (hovered && !io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) looking = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) looking = false;
    if (looking && wasLooking) {  // (not the press's own frame: the mouse may have jumped onto the view)
        g_cam.yaw -= io.MouseDelta.x * 0.25;
        g_cam.pitch = std::max(-89.0, std::min(89.0, g_cam.pitch - io.MouseDelta.y * 0.25));
    }
    if ((hovered || looking || active) && !io.KeyCtrl && (active || !ImGui::IsAnyItemActive()) && !io.WantTextInput) {
        const double sp = (io.KeyShift ? 2400.0 : 700.0) * io.DeltaTime;
        if (ImGui::IsKeyDown(ImGuiKey_W)) g_cam.pos = g_cam.pos + Fwd() * sp;
        if (ImGui::IsKeyDown(ImGuiKey_S)) g_cam.pos = g_cam.pos - Fwd() * sp;
        if (ImGui::IsKeyDown(ImGuiKey_A)) g_cam.pos = g_cam.pos - Right() * sp;
        if (ImGui::IsKeyDown(ImGuiKey_D)) g_cam.pos = g_cam.pos + Right() * sp;
        if (ImGui::IsKeyDown(ImGuiKey_Q)) g_cam.pos = g_cam.pos - V(0, 0, sp);
        if (ImGui::IsKeyDown(ImGuiKey_E)) g_cam.pos = g_cam.pos + V(0, 0, sp);
    }
    if (hovered && io.MouseWheel != 0) g_cam.pos = g_cam.pos + Fwd() * (io.MouseWheel * (io.KeyShift ? 512.0 : 128.0));
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        g_cam.pos = g_cam.pos - Right() * (io.MouseDelta.x * 2.0) + Up() * (io.MouseDelta.y * 2.0);
    }
    if (hovered) {
        g_app.lastView = 0;
        char b[128];
        std::snprintf(b, sizeof(b), "3D view  camera %.0f %.0f %.0f", g_cam.pos.x, g_cam.pos.y, g_cam.pos.z);
        g_app.status = b;
        g_app.statusAt = -1;
    }
    // picking
    if (hovered && !io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const Pick3 p = Pick(g_cam.pos, Ray(io.MousePos, p0, size));
        Doc& doc = g_app.doc;
        g_drag3 = Drag3();
        double bt = 0;
        Vec3 bn;
        const bool onBackdrop = g_backdrop.loaded && g_backdrop.in3d && g_app.tool == ToolEntity &&
                                BackdropRay(g_cam.pos, Ray(io.MousePos, p0, size), bt, bn) && bt < p.t;
        if (onBackdrop) {
            const double lift = g_app.set.entityClass == "info_player_start" ? 24 : g_app.set.entityClass.compare(0, 5, "light") == 0 ? 64 : 16;
            const Vec3 o = g_cam.pos + Ray(io.MousePos, p0, size) * bt + bn * lift;
            PlaceEntity(V(Snap(o.x), Snap(o.y), Snap(o.z)));
        } else if (g_app.tool == ToolEntity) {
            if (p.ent >= 0) {
                const Vec3 hit = g_cam.pos + Ray(io.MousePos, p0, size) * p.t;
                Vec3 n = V(0, 0, 1);
                if (p.brush >= 0) n = doc.map.ents[static_cast<size_t>(p.ent)].brushes[static_cast<size_t>(p.brush)].faces[static_cast<size_t>(p.face)].n;
                const double lift = g_app.set.entityClass == "info_player_start" ? 24 : g_app.set.entityClass.compare(0, 5, "light") == 0 ? 64 : 16;
                const Vec3 o = hit + n * lift;
                PlaceEntity(V(Snap(o.x), Snap(o.y), Snap(o.z)));
            }
        } else if (g_app.tool == ToolFaces) {
            if (p.brush >= 0) doc.SelectFace(p.ent, p.brush, p.face, io.KeyCtrl);
            else if (!io.KeyCtrl) doc.ClearFaceSelection();
        } else {
            if (p.ent < 0) {
                if (!io.KeyCtrl) doc.ClearSelection();
            } else if (p.brush < 0) {
                doc.SelectEntity(p.ent, io.KeyCtrl);
            } else {
                doc.SelectBrush(p.ent, p.brush, io.KeyCtrl);
            }
            // pressed on what is selected now: a drag moves it (WASD keep flying meanwhile, carrying it)
            if (p.ent >= 0 && !io.KeyCtrl && (g_app.tool == ToolSelect || g_app.tool == ToolVertex)) {
                const Entity& e = doc.map.ents[static_cast<size_t>(p.ent)];
                const bool sel = p.brush >= 0 ? (e.brushes[static_cast<size_t>(p.brush)].ed & kSel) != 0 : (e.ed & kSel) != 0;
                if (sel) {
                    g_drag3.armed = true;
                    g_drag3.startPx = io.MousePos;
                    g_drag3.hit = g_cam.pos + Ray(io.MousePos, p0, size) * p.t;
                    // a floor or a ceiling: slide over the floor; a wall: in the wall's plane facing the camera
                    g_drag3.n = V(0, 0, 1);
                    if (p.brush >= 0) {
                        const Vec3 fn = e.brushes[static_cast<size_t>(p.brush)].faces[static_cast<size_t>(p.face)].n;
                        if (std::fabs(fn.z) < 0.7) {
                            const Vec3 f = Fwd();
                            if (std::fabs(f.x) + std::fabs(f.y) > 1e-3) g_drag3.n = mapcore::Norm(V(f.x, f.y, 0));
                        }
                    }
                    doc.SelectionBounds(g_drag3.lo, g_drag3.hi);
                }
            }
        }
    }
    if (g_drag3.armed) {
        Doc& doc = g_app.doc;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (g_drag3.moving) Say("moved");
            g_drag3 = Drag3();
        } else {
            const ImVec2 dd = ImVec2(io.MousePos.x - g_drag3.startPx.x, io.MousePos.y - g_drag3.startPx.y);
            const bool flying = ImGui::IsKeyDown(ImGuiKey_W) || ImGui::IsKeyDown(ImGuiKey_A) || ImGui::IsKeyDown(ImGuiKey_S) ||
                                ImGui::IsKeyDown(ImGuiKey_D) || ImGui::IsKeyDown(ImGuiKey_Q) || ImGui::IsKeyDown(ImGuiKey_E);
            if (!g_drag3.moving && (dd.x * dd.x + dd.y * dd.y > 16 || flying)) {
                g_drag3.moving = true;
                if (io.KeyShift && !flying) {  // Shift+drag: a copy moves
                    doc.DuplicateSelection(V(0, 0, 0));
                }
                doc.Begin("Move");
                g_drag3.base = doc.map;
                // the grab point keeps its distance to the camera while flying
                g_drag3.dist = mapcore::Length(g_drag3.hit - g_cam.pos);
                g_drag3.camAt = g_cam.pos;
            }
            if (g_drag3.moving) {
                const Vec3 dir = Ray(io.MousePos, p0, size);
                // where the mouse ray meets the drag plane (moved with the camera when flying)
                const Vec3 planeAt = g_drag3.hit + (g_cam.pos - g_drag3.camAt);
                const double den = mapcore::Dot(dir, g_drag3.n);
                Vec3 to;
                if (std::fabs(den) > 1e-4) {
                    double t = mapcore::Dot(planeAt - g_cam.pos, g_drag3.n) / den;
                    t = std::max(0.0, std::min(t, g_drag3.dist * 4 + 4096));
                    to = g_cam.pos + dir * t;
                } else {
                    to = g_cam.pos + dir * g_drag3.dist;
                }
                Vec3 d = to - g_drag3.hit;
                if (g_drag3.n.z > 0.5) d.z = (g_cam.pos - g_drag3.camAt).z;  // the floor plane: up and down only by flying (Q / E)
                // the selection's corner lands on the grid
                for (int k = 0; k < 3; ++k) d[k] = Snap(g_drag3.lo[k] + d[k]) - g_drag3.lo[k];
                doc.PreviewTransform(g_drag3.base, mapcore::Translation(d));
                char b[96];
                std::snprintf(b, sizeof(b), "moving %.0f %.0f %.0f", d.x, d.y, d.z);
                g_app.status = b;
                g_app.statusAt = -1;
            }
        }
    }
    {
        const char* lab = g_app.set.wire3d ? "3D (wireframe)   right drag look, WASD/QE fly, wheel" : "3D   right drag look, WASD/QE fly, wheel, drag the selection (fly to carry it)";
        dl->AddRectFilled(p0, ImVec2(p0.x + ImGui::CalcTextSize(lab).x + 10, p0.y + ImGui::GetTextLineHeight() + 4), IM_COL32(0, 0, 0, 160));
        dl->AddText(ImVec2(p0.x + 5, p0.y + 2), hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(170, 170, 170, 255), lab);
    }
    dl->PopClipRect();
}

}  // namespace editor
