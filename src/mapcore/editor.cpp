// The map editor: a 2D view (top, front or side) of the map's brushes, lights and start point,
// where blocks and ramps are added, moved and resized on a grid, and a panel for numbers and
// materials. Units are inches (the .map's own; 12 = one game unit, Harry is about 66 tall).
#include "editor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "compile.h"
#include "imgui.h"
#include "materials.h"

namespace mapcore {
namespace {

// ---------------------------------------------------------------- state
struct Sel {
    int kind = 0;  // 0 none, 1 brush, 2 entity (point)
    int ent = -1, brush = -1;
};

struct State {
    Map map;
    int slot = -1;       // the slot the map belongs to
    int pickSlot = 0;    // the slot combo
    bool loaded = false, dirty = false;
    Sel sel;
    int view = 0;        // 0 top (x, y), 1 front (x, z), 2 side (y, z)
    double pan[2] = {0, 0};
    double zoom = 0.25;  // pixels per inch
    int gridIdx = 3;
    std::vector<std::string> undo, redo;
    std::string msg;
    // dragging
    int drag = 0;  // 0 none, 1 move, 2 resize, 3 pan
    int handle = 0;
    double dragStart[2] = {0, 0};
    Vec3 dragLo, dragHi, dragOrigin;
    Brush dragBrush;
    bool dragMoved = false;
    // the start point the map had when it was last put into the game (Harry's marker)
    bool appliedStart = false;
    Vec3 appliedFeet;
    std::string sideMat = "gym_grass", topMat = "kg_walkway";
    bool fit = true;  // frame the whole map on the next draw
};
State g;

const double kGrids[] = {1, 2, 4, 8, 16, 32, 64, 128};
double Grid() { return kGrids[g.gridIdx]; }
double Snap(double v) { return std::nearbyint(v / Grid()) * Grid(); }

// view axes: u, v (screen right, screen up) and depth (towards the viewer)
void Axes(int& u, int& v, int& d) {
    if (g.view == 0) u = 0, v = 1, d = 2;
    else if (g.view == 1) u = 0, v = 2, d = 1;
    else u = 1, v = 2, d = 0;
}
// depth sign: the top view looks down (+z towards the viewer), the front view looks along +y (so -y
// is towards the viewer), the side view looks along -x (+x towards the viewer)
double DepthSign() { return g.view == 1 ? -1 : 1; }

bool IsWorldClass(const std::string& c) {
    return c == "worldspawn" || c == "func_group" || c == "func_detail" || c == "func_detail_illusionary" || c == "func_wall" ||
           c == "func_water";
}

void Push() {
    g.undo.push_back(Write(g.map));
    if (g.undo.size() > 100) g.undo.erase(g.undo.begin());
    g.redo.clear();
    g.dirty = true;
}
void Restore(const std::string& text) {
    std::string err;
    Map m;
    if (Parse(text, m, err)) g.map = std::move(m);
    g.sel = Sel{};
}

ImU32 MatColor(const std::string& tex, float shade, int alpha = 255) {
    std::string t = tex;
    for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    float r = 0.5f, gg = 0.5f, b = 0.5f;
    auto has = [&](const char* s) { return t.find(s) != std::string::npos; };
    if (has("clip") || has("collision") || has("nodraw")) r = 0.6f, gg = 0.3f, b = 0.8f, alpha = std::min(alpha, 110);
    else if (has("crystal")) r = 0.4f, gg = 0.85f, b = 0.95f;
    else if (has("snow") || has("ice") || has("frost")) r = 0.82f, gg = 0.9f, b = 0.98f;
    else if (has("grass") || has("leaf") || has("vine")) r = 0.35f, gg = 0.62f, b = 0.25f;
    else if (has("dirt") || has("path") || has("sand")) r = 0.62f, gg = 0.48f, b = 0.3f;
    else if (has("walkway") || has("ladder") || has("bone")) r = 0.78f, gg = 0.68f, b = 0.48f;
    else if (has("tnt") || has("fire")) r = 0.85f, gg = 0.3f, b = 0.2f;
    else if (has("rock") || has("wall") || has("cave") || has("stone") || has("glyph") || has("gym")) r = 0.55f, gg = 0.53f, b = 0.5f;
    else {
        const uint32_t h = Crc32Upper(t.c_str());
        r = 0.35f + (h & 0xFF) / 640.0f, gg = 0.35f + ((h >> 8) & 0xFF) / 640.0f, b = 0.35f + ((h >> 16) & 0xFF) / 640.0f;
    }
    shade = std::max(0.25f, std::min(1.25f, shade));
    return IM_COL32(static_cast<int>(std::min(1.0f, r * shade) * 255), static_cast<int>(std::min(1.0f, gg * shade) * 255),
                    static_cast<int>(std::min(1.0f, b * shade) * 255), alpha);
}

// a brush's materials: top = the face most facing up, sides = the first other face
void Materials(const Brush& b, std::string& side, std::string& top) {
    const Face* t = nullptr;
    for (const Face& f : b.faces)
        if (!t || f.n.z > t->n.z) t = &f;
    top = t ? t->tex : "";
    side = top;
    for (const Face& f : b.faces)
        if (&f != t) {
            side = f.tex;
            if (std::fabs(f.n.z) < 0.5) break;
        }
}

Brush* SelBrush() {
    if (g.sel.kind != 1 || g.sel.ent < 0 || g.sel.ent >= static_cast<int>(g.map.ents.size())) return nullptr;
    Entity& e = g.map.ents[static_cast<size_t>(g.sel.ent)];
    if (g.sel.brush < 0 || g.sel.brush >= static_cast<int>(e.brushes.size())) return nullptr;
    return &e.brushes[static_cast<size_t>(g.sel.brush)];
}
Entity* SelEnt() {
    if (g.sel.kind != 2 || g.sel.ent < 0 || g.sel.ent >= static_cast<int>(g.map.ents.size())) return nullptr;
    return &g.map.ents[static_cast<size_t>(g.sel.ent)];
}

Brush Reshape(const Brush& b, int shape, Vec3 lo, Vec3 hi) {
    std::string side, top;
    Materials(b, side, top);
    for (int k = 0; k < 3; ++k)
        if (hi[k] - lo[k] < 1) hi[k] = lo[k] + 1;
    if (shape == 0) return MakeBox(lo, hi, side, top);
    return MakeRamp(lo, hi, shape - 1, side, top);
}

Map EmptyRoom() {
    Map m;
    Entity w;
    w.Set("classname", "worldspawn");
    w.Set("mapversion", "220");
    w.Set("_ambient", "90 90 95");
    const double W = 1024, H = 160;
    w.brushes.push_back(MakeBox(V(-W, -W, -32), V(W, W, 0), "gym_dirt"));
    w.brushes.push_back(MakeBox(V(-W - 32, -W - 32, 0), V(-W, W + 32, H), "c00_ws_rockwall"));
    w.brushes.push_back(MakeBox(V(W, -W - 32, 0), V(W + 32, W + 32, H), "c00_ws_rockwall"));
    w.brushes.push_back(MakeBox(V(-W, -W - 32, 0), V(W, -W, H), "c00_ws_rockwall"));
    w.brushes.push_back(MakeBox(V(-W, W, 0), V(W, W + 32, H), "c00_ws_rockwall"));
    m.ents.push_back(w);
    Entity s;
    s.Set("classname", "info_player_start");
    s.Set("origin", "0 0 24");
    s.Set("angle", "90");
    m.ents.push_back(s);
    Entity l;
    l.Set("classname", "light");
    l.Set("origin", "0 0 320");
    l.Set("light", "255 245 230 900");
    m.ents.push_back(l);
    return m;
}

bool StartFeet(const Map& m, Vec3& feet) {
    for (const Entity& e : m.ents)
        if (e.Class() == "info_player_start" || e.Class() == "info_player_deathmatch") {
            e.Origin(feet);
            feet.z -= 24;
            return true;
        }
    return false;
}

void LoadSlot(EditorHost& host, int slot) {
    Map m;
    std::string err;
    if (host.load && host.load(slot, m, err)) {
        g.map = std::move(m);
        g.msg = host.name(slot) + " opened";
    } else {
        g.map = EmptyRoom();
        g.msg = host.name(slot) + ": new map (an empty room)";
        if (err != "no world yet") g.msg += " - " + err;
    }
    g.slot = slot;
    g.loaded = true;
    g.dirty = false;
    g.undo.clear(), g.redo.clear();
    g.sel = Sel{};
    g.appliedStart = StartFeet(g.map, g.appliedFeet);
    Vec3 lo, hi;
    bool any = false;
    for (const Entity& e : g.map.ents)
        for (const Brush& b : e.brushes) {
            Vec3 l, h;
            if (!b.Bounds(l, h)) continue;
            if (!any) lo = l, hi = h, any = true;
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], l[k]), hi[k] = std::max(hi[k], h[k]);
        }
    (void)any;
    g.fit = true;
}

void Fit(ImVec2 size) {
    int u, v, d;
    Axes(u, v, d);
    Vec3 lo, hi;
    bool any = false;
    for (const Entity& e : g.map.ents)
        for (const Brush& b : e.brushes) {
            Vec3 l, h;
            if (!b.Bounds(l, h)) continue;
            if (!any) lo = l, hi = h, any = true;
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], l[k]), hi[k] = std::max(hi[k], h[k]);
        }
    if (!any) return;
    g.pan[0] = (lo[u] + hi[u]) / 2, g.pan[1] = (lo[v] + hi[v]) / 2;
    const double w = std::max(64.0, hi[u] - lo[u]), h = std::max(64.0, hi[v] - lo[v]);
    g.zoom = std::max(0.01, std::min(8.0, 0.92 * std::min(size.x / w, size.y / h)));
}

// ---------------------------------------------------------------- canvas
struct Canvas {
    ImVec2 p0, size;
    ImVec2 ToScreen(double u, double v) const {
        return ImVec2(static_cast<float>(p0.x + size.x * 0.5 + (u - g.pan[0]) * g.zoom),
                      static_cast<float>(p0.y + size.y * 0.5 - (v - g.pan[1]) * g.zoom));
    }
    void ToWorld(ImVec2 s, double& u, double& v) const {
        u = (s.x - p0.x - size.x * 0.5) / g.zoom + g.pan[0];
        v = -(s.y - p0.y - size.y * 0.5) / g.zoom + g.pan[1];
    }
};

// 2D convex hull (monotone chain) of projected points
std::vector<ImVec2> Hull(std::vector<ImVec2> p) {
    std::sort(p.begin(), p.end(), [](const ImVec2& a, const ImVec2& b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    p.erase(std::unique(p.begin(), p.end(), [](const ImVec2& a, const ImVec2& b) { return std::fabs(a.x - b.x) < 0.01f && std::fabs(a.y - b.y) < 0.01f; }),
            p.end());
    if (p.size() < 3) return p;
    auto cross = [](ImVec2 o, ImVec2 a, ImVec2 b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); };
    std::vector<ImVec2> h(2 * p.size());
    size_t k = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        while (k >= 2 && cross(h[k - 2], h[k - 1], p[i]) <= 0) --k;
        h[k++] = p[i];
    }
    for (size_t i = p.size() - 1, t = k + 1; i > 0; --i) {
        while (k >= t && cross(h[k - 2], h[k - 1], p[i - 1]) <= 0) --k;
        h[k++] = p[i - 1];
    }
    h.resize(k - 1);
    return h;
}

struct Item {
    int ent, brush;
    double depth;   // nearest to the viewer
    float area;
    ImVec2 lo, hi;  // screen bounds
    std::vector<ImVec2> hull;
};

void BrushScreen(const Canvas& c, const Brush& b, Item& it) {
    int u, v, d;
    Axes(u, v, d);
    std::vector<ImVec2> pts;
    double dep = -1e30;
    for (const Face& f : b.faces)
        for (const Vec3& p : f.poly) {
            pts.push_back(c.ToScreen(p[u], p[v]));
            dep = std::max(dep, p[d] * DepthSign());
        }
    it.hull = Hull(pts);
    it.depth = dep;
    it.lo = ImVec2(1e9f, 1e9f), it.hi = ImVec2(-1e9f, -1e9f);
    for (const ImVec2& q : it.hull) it.lo.x = std::min(it.lo.x, q.x), it.lo.y = std::min(it.lo.y, q.y), it.hi.x = std::max(it.hi.x, q.x), it.hi.y = std::max(it.hi.y, q.y);
    it.area = (it.hi.x - it.lo.x) * (it.hi.y - it.lo.y);
}

bool InHull(const std::vector<ImVec2>& h, ImVec2 p) {
    if (h.size() < 3) return false;
    for (size_t i = 0; i < h.size(); ++i) {
        const ImVec2 a = h[i], b = h[(i + 1) % h.size()];
        if ((b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x) < 0) return false;
    }
    return true;
}

// resize handles of the selected box / ramp in this view: 1..8 (corners and edge middles)
int HandleAt(const Canvas& c, Vec3 lo, Vec3 hi, ImVec2 m, ImVec2* where = nullptr) {
    int u, v, d;
    Axes(u, v, d);
    const double us[3] = {lo[u], (lo[u] + hi[u]) / 2, hi[u]}, vs[3] = {lo[v], (lo[v] + hi[v]) / 2, hi[v]};
    int n = 0;
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) {
            if (i == 1 && j == 1) continue;
            ++n;
            const ImVec2 s = c.ToScreen(us[i], vs[j]);
            if (where) where[n - 1] = s;
            if (std::fabs(m.x - s.x) <= 6 && std::fabs(m.y - s.y) <= 6) return n;
        }
    return 0;
}
void HandleSides(int h, int& iu, int& iv) {  // -1 low, 0 none, 1 high
    static const int map[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
    iu = map[h - 1][0], iv = map[h - 1][1];
}

void DrawCanvas(EditorHost& host, ImVec2 size) {
    ImGui::InvisibleButton("canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    Canvas c{ImGui::GetItemRectMin(), size};
    if (g.fit) {
        Fit(size);
        g.fit = false;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(c.p0, ImVec2(c.p0.x + size.x, c.p0.y + size.y), true);
    dl->AddRectFilled(c.p0, ImVec2(c.p0.x + size.x, c.p0.y + size.y), IM_COL32(24, 26, 30, 255));
    int u, v, d;
    Axes(u, v, d);
    // grid
    {
        double step = Grid();
        while (step * g.zoom < 8) step *= 2;
        double u0, v0, u1, v1;
        c.ToWorld(c.p0, u0, v1);
        c.ToWorld(ImVec2(c.p0.x + size.x, c.p0.y + size.y), u1, v0);
        for (double x = std::floor(u0 / step) * step; x <= u1; x += step) {
            const bool major = std::fabs(std::fmod(x, step * 8)) < 1e-6, axis = std::fabs(x) < 1e-6;
            const ImVec2 a = c.ToScreen(x, v0), b = c.ToScreen(x, v1);
            dl->AddLine(a, b, axis ? IM_COL32(120, 60, 60, 255) : major ? IM_COL32(58, 62, 70, 255) : IM_COL32(38, 41, 46, 255));
        }
        for (double y = std::floor(v0 / step) * step; y <= v1; y += step) {
            const bool major = std::fabs(std::fmod(y, step * 8)) < 1e-6, axis = std::fabs(y) < 1e-6;
            const ImVec2 a = c.ToScreen(u0, y), b = c.ToScreen(u1, y);
            dl->AddLine(a, b, axis ? IM_COL32(60, 120, 60, 255) : major ? IM_COL32(58, 62, 70, 255) : IM_COL32(38, 41, 46, 255));
        }
    }
    // brushes, far to near
    std::vector<Item> items;
    double dmin = 1e30, dmax = -1e30;
    for (size_t ei = 0; ei < g.map.ents.size(); ++ei) {
        const Entity& e = g.map.ents[ei];
        if (!IsWorldClass(e.Class())) continue;
        for (size_t bi = 0; bi < e.brushes.size(); ++bi) {
            Item it;
            it.ent = static_cast<int>(ei), it.brush = static_cast<int>(bi);
            BrushScreen(c, e.brushes[bi], it);
            if (it.hull.size() < 3) continue;
            dmin = std::min(dmin, it.depth), dmax = std::max(dmax, it.depth);
            items.push_back(std::move(it));
        }
    }
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.depth < b.depth; });
    for (const Item& it : items) {
        const Brush& b = g.map.ents[static_cast<size_t>(it.ent)].brushes[static_cast<size_t>(it.brush)];
        std::string side, top;
        Materials(b, side, top);
        const float t = dmax > dmin ? static_cast<float>((it.depth - dmin) / (dmax - dmin)) : 1.0f;
        const bool selected = g.sel.kind == 1 && g.sel.ent == it.ent && g.sel.brush == it.brush;
        dl->AddConvexPolyFilled(it.hull.data(), static_cast<int>(it.hull.size()), MatColor(g.view == 0 ? top : side, 0.55f + 0.6f * t, 235));
        dl->AddPolyline(it.hull.data(), static_cast<int>(it.hull.size()), selected ? IM_COL32(255, 210, 60, 255) : IM_COL32(10, 10, 12, 200),
                        ImDrawFlags_Closed, selected ? 2.5f : 1.0f);
        // ramps: an arrow up the slope (top view)
        Vec3 lo, hi;
        const int sh = Shape(b, lo, hi);
        if (sh >= 1 && g.view == 0) {
            const double cx = (lo.x + hi.x) / 2, cy = (lo.y + hi.y) / 2;
            const double dx = sh == 1 ? 1 : sh == 2 ? -1 : 0, dy = sh == 3 ? 1 : sh == 4 ? -1 : 0;
            const double len = 0.35 * (dx ? hi.x - lo.x : hi.y - lo.y);
            const ImVec2 a = c.ToScreen(cx - dx * len, cy - dy * len), e = c.ToScreen(cx + dx * len, cy + dy * len);
            dl->AddLine(a, e, IM_COL32(20, 20, 20, 220), 2);
            dl->AddCircleFilled(e, 4, IM_COL32(20, 20, 20, 220));
        }
    }
    // point entities
    struct Pt {
        int ent;
        ImVec2 s;
    };
    std::vector<Pt> pts;
    for (size_t ei = 0; ei < g.map.ents.size(); ++ei) {
        const Entity& e = g.map.ents[ei];
        if (!e.brushes.empty() || e.Class() == "worldspawn") continue;
        Vec3 o;
        e.Origin(o);
        const ImVec2 s = c.ToScreen(o[u], o[v]);
        const bool selected = g.sel.kind == 2 && g.sel.ent == static_cast<int>(ei);
        const std::string cls = e.Class();
        if (cls.compare(0, 5, "light") == 0) {
            const auto nums = [&](const char* k) {
                std::vector<double> r;
                double a[4] = {255, 255, 255, 300};
                const int n = e.Get(k) ? std::sscanf(e.Get(k), "%lf %lf %lf %lf", &a[0], &a[1], &a[2], &a[3]) : 0;
                for (int i = 0; i < 4; ++i) r.push_back(a[i]);
                if (n == 1) r = {255, 255, 255, a[0]};
                return r;
            };
            const auto l = nums(e.Get("_light") ? "_light" : "light");
            const ImU32 col = IM_COL32(static_cast<int>(l[0]), static_cast<int>(l[1]), static_cast<int>(l[2]), 255);
            dl->AddCircle(s, static_cast<float>(l[3] * g.zoom), IM_COL32(255, 230, 120, 50), 48);
            dl->AddCircleFilled(s, 6, col);
            dl->AddCircle(s, 7, selected ? IM_COL32(255, 210, 60, 255) : IM_COL32(0, 0, 0, 255), 0, selected ? 2.5f : 1.0f);
        } else if (cls == "info_player_start" || cls == "info_player_deathmatch") {
            const double ang = (e.Get("angle") ? std::atof(e.Get("angle")) : 0) * 3.14159265358979 / 180;
            dl->AddCircleFilled(s, 7, IM_COL32(60, 200, 90, 255));
            if (g.view == 0) {
                const ImVec2 t = c.ToScreen(o.x + std::cos(ang) * 40, o.y + std::sin(ang) * 40);
                dl->AddLine(s, t, IM_COL32(60, 200, 90, 255), 2);
            }
            dl->AddCircle(s, 8, selected ? IM_COL32(255, 210, 60, 255) : IM_COL32(0, 0, 0, 255), 0, selected ? 2.5f : 1.0f);
            dl->AddText(ImVec2(s.x + 9, s.y - 8), IM_COL32(160, 230, 170, 255), "start");
        } else {
            dl->AddRectFilled(ImVec2(s.x - 5, s.y - 5), ImVec2(s.x + 5, s.y + 5), IM_COL32(120, 160, 255, 255));
            dl->AddText(ImVec2(s.x + 7, s.y - 8), IM_COL32(170, 190, 255, 255), cls.c_str());
            if (selected) dl->AddRect(ImVec2(s.x - 7, s.y - 7), ImVec2(s.x + 7, s.y + 7), IM_COL32(255, 210, 60, 255), 0.0f, 0, 2.0f);
        }
        pts.push_back({static_cast<int>(ei), s});
    }
    // Harry (in game): his feet, from game units back into the map's
    double hp[3];
    if (host.harry && host.current && g.appliedStart && host.current() == g.slot && host.harry(hp)) {
        const Options o;
        Vec3 e;
        for (int k = 0; k < 3; ++k) e[k] = hp[k] / o.scale - o.spawn[k] / o.scale + g.appliedFeet[k];
        const ImVec2 s = c.ToScreen(e[u], e[v]);
        dl->AddCircleFilled(s, 6, IM_COL32(230, 80, 220, 255));
        dl->AddText(ImVec2(s.x + 8, s.y - 8), IM_COL32(240, 150, 235, 255), "Harry");
    }
    // handles of the selection
    Brush* sb = SelBrush();
    Vec3 slo, shi;
    const int sshape = sb ? Shape(*sb, slo, shi) : -1;
    if (sb && sshape >= 0) {
        ImVec2 hs[8];
        HandleAt(c, slo, shi, ImVec2(-1e9f, -1e9f), hs);
        for (const ImVec2& h : hs) dl->AddRectFilled(ImVec2(h.x - 4, h.y - 4), ImVec2(h.x + 4, h.y + 4), IM_COL32(255, 210, 60, 255));
    }
    // ---- input
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 m = io.MousePos;
    double mu, mv;
    c.ToWorld(m, mu, mv);
    if (hovered && io.MouseWheel != 0) {
        const double f = io.MouseWheel > 0 ? 1.25 : 0.8;
        const double nz = std::max(0.01, std::min(8.0, g.zoom * f));
        // keep the point under the mouse
        g.pan[0] = mu - (mu - g.pan[0]) * g.zoom / nz;
        g.pan[1] = mv - (mv - g.pan[1]) * g.zoom / nz;
        g.zoom = nz;
    }
    if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle))) g.drag = 3;
    if (g.drag == 3) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
            g.pan[0] -= io.MouseDelta.x / g.zoom;
            g.pan[1] += io.MouseDelta.y / g.zoom;
        } else {
            g.drag = 0;
        }
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        g.dragStart[0] = mu, g.dragStart[1] = mv;
        g.dragMoved = false;
        int h = 0;
        if (sb && sshape >= 0) h = HandleAt(c, slo, shi, m);
        if (h) {
            g.drag = 2, g.handle = h, g.dragLo = slo, g.dragHi = shi;
        } else {
            // pick: points first, then the nearest brush under the mouse (smaller first on ties)
            Sel pick;
            for (const Pt& p : pts)
                if (std::fabs(m.x - p.s.x) <= 8 && std::fabs(m.y - p.s.y) <= 8) pick = {2, p.ent, -1};
            if (!pick.kind) {
                const Item* best = nullptr;
                for (const Item& it : items)
                    if (InHull(it.hull, m) &&
                        (!best || it.depth > best->depth + 0.5 || (std::fabs(it.depth - best->depth) <= 0.5 && it.area < best->area)))
                        best = &it;
                if (best) pick = {1, best->ent, best->brush};
            }
            g.sel = pick;
            if (pick.kind == 1) {
                g.drag = 1;
                g.dragBrush = *SelBrush();
            } else if (pick.kind == 2) {
                g.drag = 1;
                SelEnt()->Origin(g.dragOrigin);
            } else {
                g.drag = 0;
            }
        }
    }
    if ((g.drag == 1 || g.drag == 2) && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const double du = Snap(mu - g.dragStart[0]), dv = Snap(mv - g.dragStart[1]);
        if (!g.dragMoved && (du != 0 || dv != 0)) {
            Push();  // the map is still as it was before the drag
            g.dragMoved = true;
        }
        if (g.dragMoved) {
            Vec3 dvec;
            dvec[u] = du, dvec[v] = dv;
            if (g.drag == 1) {
                if (Brush* b = SelBrush()) {
                    *b = g.dragBrush;
                    b->Translate(dvec);
                } else if (Entity* e = SelEnt()) {
                    e->SetOrigin(g.dragOrigin + dvec);
                }
            } else if (Brush* b = SelBrush()) {
                Vec3 lo = g.dragLo, hi = g.dragHi;
                int iu, iv;
                HandleSides(g.handle, iu, iv);
                if (iu < 0) lo[u] = std::min(Snap(lo[u] + du), hi[u] - Grid());
                if (iu > 0) hi[u] = std::max(Snap(hi[u] + du), lo[u] + Grid());
                if (iv < 0) lo[v] = std::min(Snap(lo[v] + dv), hi[v] - Grid());
                if (iv > 0) hi[v] = std::max(Snap(hi[v] + dv), lo[v] + Grid());
                Vec3 l0, h0;
                *b = Reshape(*b, Shape(*b, l0, h0), lo, hi);
            }
        }
    } else if (g.drag == 1 || g.drag == 2) {
        g.drag = 0;
    }
    // keys over the canvas
    if (hovered || ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
        const bool ctrl = io.KeyCtrl;
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z, false) && !g.undo.empty()) {
            g.redo.push_back(Write(g.map));
            Restore(g.undo.back());
            g.undo.pop_back();
            g.dirty = true;
        } else if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false) && !g.redo.empty()) {
            g.undo.push_back(Write(g.map));
            Restore(g.redo.back());
            g.redo.pop_back();
            g.dirty = true;
        }
        if (hovered && g.sel.kind) {
            Vec3 dvec;
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) dvec[u] = -Grid();
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) dvec[u] = Grid();
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) dvec[v] = Grid();
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) dvec[v] = -Grid();
            if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) dvec[d] = Grid() * DepthSign();
            if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) dvec[d] = -Grid() * DepthSign();
            if (dvec.x != 0 || dvec.y != 0 || dvec.z != 0) {
                Push();
                if (Brush* b = SelBrush()) b->Translate(dvec);
                else if (Entity* e = SelEnt()) {
                    Vec3 o;
                    e->Origin(o);
                    e->SetOrigin(o + dvec);
                }
            }
        }
    }
    // view label
    static const char* names[] = {"Top (x right, y up)", "Front (x right, z up)", "Side (y right, z up)"};
    char lab[160];
    std::snprintf(lab, sizeof(lab), "%s   grid %g   mouse %.0f, %.0f", names[g.view], Grid(), mu, mv);
    dl->AddText(ImVec2(c.p0.x + 6, c.p0.y + 4), IM_COL32(200, 200, 200, 255), lab);
    dl->PopClipRect();
}


// ---------------------------------------------------------------- panel
bool MaterialCombo(const char* label, std::string& tex) {
    bool changed = false;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo(label, tex.empty() ? "(mixed)" : tex.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (const Material& m : kMaterials) {
            const bool cur = tex == m.name;
            ImGui::PushID(m.name);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + 12, p.y + ImGui::GetTextLineHeight()), MatColor(m.name, 1.0f));
            ImGui::Dummy(ImVec2(14, 0));
            ImGui::SameLine();
            const char* note = m.collision == 0x02 ? "  (climbable)" : m.collision == 0x05 ? "  (invisible wall)" : m.collision == 0x00 ? "  (no collision)" : "";
            char lab[96];
            std::snprintf(lab, sizeof(lab), "%s%s", m.name, note);
            if (ImGui::Selectable(lab, cur)) {
                tex = m.name;
                changed = true;
            }
            if (cur) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    return changed;
}

bool DragV3(const char* label, Vec3& v, double speed) {
    double a[3] = {v.x, v.y, v.z};
    ImGui::SetNextItemWidth(-60);
    const bool ch = ImGui::DragScalarN(label, ImGuiDataType_Double, a, 3, static_cast<float>(speed), nullptr, nullptr, "%.0f");
    if (ImGui::IsItemActivated()) Push();
    if (ch) v = V(a[0], a[1], a[2]);
    return ch;
}

void SetMaterials(Brush& b, const std::string* side, const std::string* top) {
    std::string s0, t0;
    Materials(b, s0, t0);
    const Face* tf = nullptr;
    for (const Face& f : b.faces)
        if (!tf || f.n.z > tf->n.z) tf = &f;
    for (Face& f : b.faces) {
        const bool isTop = &f == tf || f.n.z > 0.3;
        if (isTop && top) f.tex = *top;
        if (!isTop && side) f.tex = *side;
    }
}

void AddBrush(int shape, const double* at) {
    int u, v, d;
    Axes(u, v, d);
    Vec3 lo, hi;
    // at Harry: next to him (a block's width to the right in this view), not on him
    const double cu = Snap(at ? at[u] + 128 : g.pan[0]), cv = Snap(at ? at[v] : g.pan[1]);
    lo[u] = cu - 64, hi[u] = cu + 64;
    if (g.view == 0) {
        lo[v] = cv - 64, hi[v] = cv + 64;
        lo[d] = at ? Snap(at[d]) : 0, hi[d] = lo[d] + 64;
    } else {
        lo[v] = std::max(0.0, cv - 32), hi[v] = lo[v] + 64;
        lo[d] = (at ? Snap(at[d]) : 0) - 64, hi[d] = lo[d] + 128;
    }
    Push();
    Entity* w = g.map.World();
    w->brushes.push_back(shape == 0 ? MakeBox(lo, hi, g.sideMat, g.topMat) : MakeRamp(lo, hi, shape - 1, g.sideMat, g.topMat));
    for (size_t i = 0; i < g.map.ents.size(); ++i)
        if (&g.map.ents[i] == w) g.sel = {1, static_cast<int>(i), static_cast<int>(w->brushes.size() - 1)};
}

void AddPoint(const char* cls, const double* at) {
    int u, v, d;
    Axes(u, v, d);
    Vec3 o;
    o[u] = Snap(at ? at[u] : g.pan[0]), o[v] = Snap(at ? at[v] : g.pan[1]);
    o[d] = at ? at[d] : (g.view == 0 ? 160 : 0);
    if (g.view != 0 && !at) o[v] = std::max(o[v], 32.0);
    Push();
    Entity e;
    e.Set("classname", cls);
    e.SetOrigin(o);
    if (!std::strcmp(cls, "light")) e.Set("light", "255 240 220 500");
    g.map.ents.push_back(e);
    g.sel = {2, static_cast<int>(g.map.ents.size() - 1), -1};
}

void DeleteSel() {
    if (g.sel.kind == 1 && SelBrush()) {
        Push();
        auto& bs = g.map.ents[static_cast<size_t>(g.sel.ent)].brushes;
        bs.erase(bs.begin() + g.sel.brush);
    } else if (Entity* e = SelEnt()) {
        if (e->Class() == "info_player_start") {
            g.msg = "the start point can be moved, not deleted";
            return;
        }
        Push();
        g.map.ents.erase(g.map.ents.begin() + g.sel.ent);
    }
    g.sel = Sel{};
}

void Duplicate() {
    int u, v, d;
    Axes(u, v, d);
    Vec3 dv;
    dv[u] = std::max(Grid(), 32.0);
    if (Brush* b = SelBrush()) {
        Push();
        Brush c = *b;
        c.Translate(dv);
        auto& bs = g.map.ents[static_cast<size_t>(g.sel.ent)].brushes;
        bs.push_back(c);
        g.sel.brush = static_cast<int>(bs.size() - 1);
    } else if (Entity* e = SelEnt()) {
        if (e->Class() == "info_player_start") return;
        Push();
        Entity c = *e;
        Vec3 o;
        c.Origin(o);
        c.SetOrigin(o + dv);
        g.map.ents.push_back(c);
        g.sel.ent = static_cast<int>(g.map.ents.size() - 1);
    }
}

std::vector<double> LightValues(const Entity& e) {
    const char* key = e.Get("_light") ? "_light" : "light";
    double a[4] = {255, 255, 255, 300};
    const int n = e.Get(key) ? std::sscanf(e.Get(key), "%lf %lf %lf %lf", &a[0], &a[1], &a[2], &a[3]) : 0;
    if (n == 1) return {255, 255, 255, a[0]};
    return {a[0], a[1], a[2], a[3]};
}

void Inspector() {
    if (Brush* b = SelBrush()) {
        Vec3 lo, hi;
        const int shape = Shape(*b, lo, hi);
        static const char* kinds[] = {"Box", "Ramp rising to +x", "Ramp rising to -x", "Ramp rising to +y", "Ramp rising to -y"};
        ImGui::Text("%s", shape >= 0 ? kinds[shape] : "Brush (other shape: move only)");
        if (shape >= 0) {
            Vec3 l2 = lo, h2 = hi;
            bool ch = DragV3("Min", l2, Grid() / 4);
            ch |= DragV3("Max", h2, Grid() / 4);
            Vec3 sz = hi - lo;
            ImGui::TextDisabled("size %.0f x %.0f x %.0f  (%.1f x %.1f x %.1f ft)", sz.x, sz.y, sz.z, sz.x / 12, sz.y / 12, sz.z / 12);
            if (ch) *b = Reshape(*b, shape, l2, h2);
            int kind = shape;
            ImGui::SetNextItemWidth(-1);
            if (ImGui::Combo("##shape", &kind, kinds, 5) && kind != shape) {
                Push();
                *b = Reshape(*b, kind, lo, hi);
            }
        } else {
            ImGui::TextDisabled("bounds %.0f %.0f %.0f .. %.0f %.0f %.0f", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
            if (ImGui::Button("Replace with a box of these bounds")) {
                Push();
                *b = Reshape(*b, 0, lo, hi);
            }
        }
        std::string side, top;
        Materials(*b, side, top);
        ImGui::TextUnformatted("Top");
        if (MaterialCombo("##top", top)) {
            Push();
            SetMaterials(*b, nullptr, &top);
        }
        ImGui::TextUnformatted("Sides and bottom");
        if (MaterialCombo("##side", side)) {
            Push();
            SetMaterials(*b, &side, nullptr);
        }
        if (ImGui::Button("Duplicate (Ctrl+D)")) Duplicate();
        ImGui::SameLine();
        if (ImGui::Button("Delete (Del)")) DeleteSel();
        return;
    }
    if (Entity* e = SelEnt()) {
        const std::string cls = e->Class();
        ImGui::Text("%s", cls.c_str());
        Vec3 o;
        e->Origin(o);
        if (DragV3("Origin", o, Grid() / 4)) e->SetOrigin(o);
        if (cls.compare(0, 5, "light") == 0) {
            auto l = LightValues(*e);
            float col[3] = {static_cast<float>(l[0] / 255), static_cast<float>(l[1] / 255), static_cast<float>(l[2] / 255)};
            float rad = static_cast<float>(l[3]);
            bool ch = ImGui::ColorEdit3("Colour", col);
            if (ImGui::IsItemActivated()) Push();
            ImGui::SetNextItemWidth(-60);
            ch |= ImGui::DragFloat("Radius", &rad, 4, 16, 8000, "%.0f");
            if (ImGui::IsItemActivated()) Push();
            if (ch) {
                char b[96];
                std::snprintf(b, sizeof(b), "%.0f %.0f %.0f %.0f", col[0] * 255, col[1] * 255, col[2] * 255, rad);
                e->Erase("_light");
                e->Set("light", b);
            }
        } else if (cls == "info_player_start") {
            ImGui::TextWrapped("Where Harry appears (the marker is his middle: feet 24 below). He faces the way the test map's script turns him.");
        }
        if (cls != "info_player_start") {
            if (ImGui::Button("Duplicate (Ctrl+D)")) Duplicate();
            ImGui::SameLine();
            if (ImGui::Button("Delete (Del)")) DeleteSel();
        }
        return;
    }
    ImGui::TextDisabled("Nothing selected: click a block, light or the start point.");
}

void WorldSettings() {
    Entity* w = g.map.World();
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
        g.dirty = true;
    }
    if (ImGui::IsItemActivated()) Push();
    bool sun = !(w->Get("_nosun") && std::strcmp(w->Get("_nosun"), "0") != 0);
    if (ImGui::Checkbox("Sun (soft light from above)", &sun)) {
        Push();
        if (sun) w->Erase("_nosun");
        else w->Set("_nosun", "1");
    }
}

}  // namespace

void DrawEditor(EditorHost& host) {
    if (!g.loaded) {
        int s = host.current ? host.current() : -1;
        if (s < 0) s = 0;
        g.pickSlot = s;
        LoadSlot(host, s);
    }
    ImGuiIO& io = ImGui::GetIO();
    const float panelW = std::min(330 * ImGui::GetFontSize() / 15.0f, ImGui::GetContentRegionAvail().x * 0.38f);
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::BeginChild("mapcanvas", ImVec2(std::max(200.0f, avail.x - panelW - 8), avail.y), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    DrawCanvas(host, ImGui::GetContentRegionAvail());
    const bool canvasHot = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    ImGui::EndChild();
    if (canvasHot) {
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) DeleteSel();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) Duplicate();
    }
    ImGui::SameLine();
    ImGui::BeginChild("mappanel", ImVec2(0, avail.y));
    // ---- the map
    ImGui::SeparatorText("Map");
    auto label = [&](int i) {
        std::string s = host.name(i);
        if (i == host.slots - 1 && s == "box") s += "  (debug box)";
        if (host.hasFile && host.hasFile(i)) s += "  *";
        return s;
    };
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##slot", label(g.pickSlot).c_str())) {
        for (int i = 0; i < host.slots; ++i)
            if (ImGui::Selectable(label(i).c_str(), i == g.pickSlot)) g.pickSlot = i;
        ImGui::EndCombo();
    }
    if (g.pickSlot != g.slot) {
        if (ImGui::Button(g.dirty ? "Open (drops your changes)" : "Open")) LoadSlot(host, g.pickSlot);
    } else {
        const bool save = ImGui::Button(host.inGame ? "Save and build" : "Save") || (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false));
        if (save) {
            std::string msg;
            if (host.save(g.slot, g.map, msg)) {
                g.dirty = false;
                g.appliedStart = StartFeet(g.map, g.appliedFeet);
            }
            g.msg = msg;
        }
        if (host.inGame && host.play) {
            ImGui::SameLine();
            const bool here = host.current && host.current() == g.slot;
            if (ImGui::Button(here ? "Reload (Harry stays)" : "Play it")) {
                std::string msg = "";
                bool ok = true;
                if (g.dirty) {
                    ok = host.save(g.slot, g.map, msg);
                    if (ok) g.dirty = false, g.appliedStart = StartFeet(g.map, g.appliedFeet);
                    g.msg = msg;
                }
                if (ok) host.play(g.slot, here);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Revert")) LoadSlot(host, g.slot);
    }
    if (ImGui::Button("New empty room")) {
        Push();
        g.map = EmptyRoom();
        g.sel = Sel{};
        g.msg = "an empty room: save to keep it as " + host.name(g.slot);
    }
    ImGui::SameLine();
    if (host.builtinBox && ImGui::Button("Copy the debug box")) {
        Map m;
        std::string err;
        if (host.builtinBox(m, err)) {
            Push();
            g.map = std::move(m);
            g.sel = Sel{};
            g.msg = "the debug box's layout: save to keep it as " + host.name(g.slot);
        } else {
            g.msg = err;
        }
    }
    if (host.remove && host.hasFile && host.hasFile(g.slot)) {
        ImGui::SameLine();
        if (ImGui::Button("Delete")) ImGui::OpenPopup("delmap");
        if (ImGui::BeginPopup("delmap")) {
            ImGui::Text("Delete %s's map file%s?", host.name(g.slot).c_str(), g.slot == host.slots - 1 ? " (the built-in box comes back)" : " and its objects");
            if (ImGui::Button("Delete it")) {
                std::string msg;
                host.remove(g.slot, msg);
                g.msg = msg;
                LoadSlot(host, g.slot);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }
    if (g.dirty) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "unsaved changes");
    if (!g.msg.empty()) ImGui::TextWrapped("%s", g.msg.c_str());
    if (host.status) {
        const std::string st = host.status(g.slot);
        if (!st.empty()) ImGui::TextDisabled("%s", st.c_str());
    }
    // ---- view
    ImGui::SeparatorText("View");
    if (ImGui::RadioButton("Top", &g.view, 0)) g.fit = true;
    ImGui::SameLine();
    if (ImGui::RadioButton("Front", &g.view, 1)) g.fit = true;
    ImGui::SameLine();
    if (ImGui::RadioButton("Side", &g.view, 2)) g.fit = true;
    ImGui::SameLine();
    if (ImGui::SmallButton("Fit")) g.fit = true;
    static const char* grids[] = {"1", "2", "4", "8", "16", "32", "64", "128"};
    ImGui::SetNextItemWidth(70);
    ImGui::Combo("Grid (inches)", &g.gridIdx, grids, 8);
    // ---- add
    ImGui::SeparatorText("Add");
    double hp[3], at[3];
    bool atHarry = false;
    if (host.harry && host.current && host.current() == g.slot && g.appliedStart && host.harry(hp)) {
        const Options o;
        for (int k = 0; k < 3; ++k) at[k] = hp[k] / o.scale - o.spawn[k] / o.scale + g.appliedFeet[k];
        atHarry = true;
    }
    static bool useHarry = false;
    if (atHarry) ImGui::Checkbox("Next to Harry (else the middle of the view)", &useHarry);
    const double* where = atHarry && useHarry ? at : nullptr;
    if (ImGui::Button("Box")) AddBrush(0, where);
    ImGui::SameLine();
    if (ImGui::Button("Ramp")) AddBrush(1, where);
    ImGui::SameLine();
    if (ImGui::Button("Light")) AddPoint("light", where);
    ImGui::TextUnformatted("New blocks: top");
    MaterialCombo("##ntop", g.topMat);
    ImGui::TextUnformatted("sides");
    MaterialCombo("##nside", g.sideMat);
    // ---- selection
    ImGui::SeparatorText("Selected");
    Inspector();
    ImGui::SeparatorText("Light");
    WorldSettings();
    ImGui::SeparatorText("Help");
    ImGui::TextWrapped(
        "Left drag: move (snapped to the grid); yellow squares resize. Right or middle drag: pan; wheel: zoom. Arrows nudge, "
        "Page Up / Down move along the view's depth. Ctrl+Z / Ctrl+Y undo / redo, Ctrl+D duplicate, Del delete, Ctrl+S save. "
        "Units are inches (Harry is about 66 tall, a jump clears about 40). Files: Game\\mods\\maps\\<map>.map, which TrenchBroom "
        "(Valve 220) opens too.");
    ImGui::EndChild();
}

}  // namespace mapcore
