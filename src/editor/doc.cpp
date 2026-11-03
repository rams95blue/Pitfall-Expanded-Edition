#include "doc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace editor {
namespace {
constexpr size_t kMaxUndo = 400;
constexpr size_t kMaxUndoBytes = 256u << 20;

bool BrushEnt(const Entity& e) { return mapcore::BrushClass(e.Class()); }
bool PointEnt(const Entity& e) { return !BrushEnt(e) && e.Class() != "worldspawn"; }
}  // namespace

Map EmptyRoom() {
    using mapcore::MakeBox;
    using mapcore::V;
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

// the empty room with a pond: a pit in the floor holding water (func_water) Harry can swim in, to try
// the water (hi-res water, ripples, the reflection) in a map of one's own
Map PondRoom() {
    using mapcore::MakeBox;
    using mapcore::V;
    Map m = EmptyRoom();
    Entity& w = m.ents[0];
    w.brushes.erase(w.brushes.begin());  // the floor, made again around the pit
    const double W = 1024, x0 = 128, x1 = 640, y0 = -256, y1 = 256, bottom = -192;
    w.brushes.push_back(MakeBox(V(-W, -W, -32), V(x0, W, 0), "gym_dirt"));
    w.brushes.push_back(MakeBox(V(x1, -W, -32), V(W, W, 0), "gym_dirt"));
    w.brushes.push_back(MakeBox(V(x0, -W, -32), V(x1, y0, 0), "gym_dirt"));
    w.brushes.push_back(MakeBox(V(x0, y1, -32), V(x1, W, 0), "gym_dirt"));
    // the pit: its walls and bottom
    w.brushes.push_back(MakeBox(V(x0 - 32, y0 - 32, bottom), V(x0, y1 + 32, -32), "c00_ws_rockwall"));
    w.brushes.push_back(MakeBox(V(x1, y0 - 32, bottom), V(x1 + 32, y1 + 32, -32), "c00_ws_rockwall"));
    w.brushes.push_back(MakeBox(V(x0, y0 - 32, bottom), V(x1, y0, -32), "c00_ws_rockwall"));
    w.brushes.push_back(MakeBox(V(x0, y1, bottom), V(x1, y1 + 32, -32), "c00_ws_rockwall"));
    w.brushes.push_back(MakeBox(V(x0, y0, bottom - 32), V(x1, y1, bottom), "gym_dirt"));
    Entity water;
    water.Set("classname", "func_water");
    water.Set("type", "6");
    water.brushes.push_back(MakeBox(V(x0, y0, bottom), V(x1, y1, -16), "gym_dirt"));
    m.ents.push_back(water);
    return m;
}

// ---------------------------------------------------------------- undo
Doc::Snap Doc::Take(const std::string& label) const {
    Snap s;
    s.label = label;
    s.text = mapcore::Write(map);
    for (const Entity& e : map.ents) {
        s.flags.push_back(e.ed);
        for (const Brush& b : e.brushes) {
            s.flags.push_back(b.ed);
            for (const Face& f : b.faces) s.flags.push_back(f.ed);
        }
    }
    return s;
}

void Doc::Apply(const Snap& s) {
    Map m;
    std::string err;
    std::vector<std::string> warn;
    if (!mapcore::Parse(s.text, m, err, &warn)) return;  // (can't happen: our own text)
    size_t k = 0;
    bool ok = true;
    for (Entity& e : m.ents) {
        if (k >= s.flags.size()) ok = false;
        if (!ok) break;
        e.ed = s.flags[k++];
        for (Brush& b : e.brushes) {
            if (k >= s.flags.size()) {
                ok = false;
                break;
            }
            b.ed = s.flags[k++];
            for (Face& f : b.faces) {
                if (k >= s.flags.size()) {
                    ok = false;
                    break;
                }
                f.ed = s.flags[k++];
            }
        }
    }
    if (!ok)  // the shapes changed under us: drop the flags rather than put them on the wrong things
        for (Entity& e : m.ents) {
            e.ed = 0;
            for (Brush& b : e.brushes) {
                b.ed = 0;
                for (Face& f : b.faces) f.ed = 0;
            }
        }
    map = std::move(m);
    ++changes;
    ++edits;
}

void Doc::Begin(const std::string& label) {
    Snap s = Take(label);
    undoBytes_ += s.text.size() + s.flags.size();
    undo_.push_back(std::move(s));
    while (undo_.size() > kMaxUndo || (undoBytes_ > kMaxUndoBytes && undo_.size() > 1)) {
        undoBytes_ -= undo_.front().text.size() + undo_.front().flags.size();
        undo_.erase(undo_.begin());
    }
    redo_.clear();
    dirty = true;
    ++changes;
    ++edits;
}

bool Doc::Undo() {
    if (undo_.empty()) return false;
    Snap cur = Take(undo_.back().label);
    Snap prev = std::move(undo_.back());
    undo_.pop_back();
    undoBytes_ -= prev.text.size() + prev.flags.size();
    Apply(prev);
    redo_.push_back(std::move(cur));
    dirty = true;
    return true;
}

bool Doc::Redo() {
    if (redo_.empty()) return false;
    Snap cur = Take(redo_.back().label);
    Snap next = std::move(redo_.back());
    redo_.pop_back();
    Apply(next);
    undoBytes_ += cur.text.size() + cur.flags.size();
    undo_.push_back(std::move(cur));
    dirty = true;
    return true;
}

const std::vector<std::string> Doc::History() const {
    std::vector<std::string> h;
    for (const Snap& s : undo_) h.push_back(s.label);
    return h;
}

// ---------------------------------------------------------------- selection
int Doc::GroupOf(int ent) const {
    if (ent < 0 || ent >= static_cast<int>(map.ents.size())) return -1;
    const Entity& e = map.ents[static_cast<size_t>(ent)];
    return BrushEnt(e) && e.Class() != "worldspawn" ? ent : -1;
}

void Doc::ClearSelection() {
    for (Entity& e : map.ents) {
        e.ed &= static_cast<uint8_t>(~kSel);
        for (Brush& b : e.brushes) {
            b.ed &= static_cast<uint8_t>(~kSel);
            for (Face& f : b.faces) f.ed = 0;
        }
    }
    ++changes;
}

void Doc::ClearFaceSelection() {
    for (Entity& e : map.ents)
        for (Brush& b : e.brushes)
            for (Face& f : b.faces) f.ed = 0;
    ++changes;
}

void Doc::SelectBrush(int ent, int brush, bool toggle) {
    if (ent < 0 || ent >= static_cast<int>(map.ents.size())) return;
    Entity& e = map.ents[static_cast<size_t>(ent)];
    if (brush < 0 || brush >= static_cast<int>(e.brushes.size())) return;
    const bool on = toggle ? !(e.brushes[static_cast<size_t>(brush)].ed & kSel) : true;
    if (!toggle) ClearSelection();
    if (groupSelect && GroupOf(ent) >= 0) {
        for (Brush& b : e.brushes) b.ed = on ? (b.ed | kSel) : (b.ed & ~kSel);
    } else {
        Brush& b = e.brushes[static_cast<size_t>(brush)];
        b.ed = on ? (b.ed | kSel) : (b.ed & ~kSel);
    }
    ++changes;
}

void Doc::SelectEntity(int ent, bool toggle) {
    if (ent < 0 || ent >= static_cast<int>(map.ents.size())) return;
    Entity& e = map.ents[static_cast<size_t>(ent)];
    const bool on = toggle ? !(e.ed & kSel) : true;
    if (!toggle) ClearSelection();
    if (BrushEnt(e)) {
        for (Brush& b : e.brushes) b.ed = on ? (b.ed | kSel) : (b.ed & ~kSel);
    } else {
        e.ed = on ? (e.ed | kSel) : (e.ed & ~kSel);
    }
    ++changes;
}

void Doc::SelectAll() {
    for (size_t ei = 0; ei < map.ents.size(); ++ei) {
        Entity& e = map.ents[ei];
        if (e.ed & kHidden) continue;
        if (PointEnt(e)) e.ed |= kSel;
        for (Brush& b : e.brushes)
            if (!(b.ed & kHidden)) b.ed |= kSel;
    }
    ++changes;
}

void Doc::InvertSelection() {
    for (Entity& e : map.ents) {
        if (e.ed & kHidden) continue;
        if (PointEnt(e)) e.ed ^= kSel;
        for (Brush& b : e.brushes)
            if (!(b.ed & kHidden)) b.ed ^= kSel;
    }
    ++changes;
}

int Doc::SelectedBrushes() const {
    int n = 0;
    for (const Entity& e : map.ents)
        for (const Brush& b : e.brushes) n += (b.ed & kSel) ? 1 : 0;
    return n;
}
int Doc::SelectedPoints() const {
    int n = 0;
    for (const Entity& e : map.ents) n += (PointEnt(e) && (e.ed & kSel)) ? 1 : 0;
    return n;
}
int Doc::SelectedFaces() const {
    int n = 0;
    for (const Entity& e : map.ents)
        for (const Brush& b : e.brushes)
            for (const Face& f : b.faces) n += (f.ed & kSel) ? 1 : 0;
    return n;
}

bool Doc::SelectionBounds(Vec3& lo, Vec3& hi) const {
    bool any = false;
    auto grow = [&](Vec3 l, Vec3 h) {
        if (!any) lo = l, hi = h, any = true;
        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], l[k]), hi[k] = std::max(hi[k], h[k]);
    };
    for (const Entity& e : map.ents) {
        if (PointEnt(e) && (e.ed & kSel)) {
            Vec3 o;
            e.Origin(o);
            grow(o - mapcore::V(8, 8, 8), o + mapcore::V(8, 8, 8));
        }
        for (const Brush& b : e.brushes)
            if (b.ed & kSel) {
                Vec3 l, h;
                if (b.Bounds(l, h)) grow(l, h);
            }
    }
    return any;
}

void Doc::ForSelectedBrushes(const std::function<void(int, int, Brush&)>& fn) {
    for (size_t ei = 0; ei < map.ents.size(); ++ei)
        for (size_t bi = 0; bi < map.ents[ei].brushes.size(); ++bi)
            if (map.ents[ei].brushes[bi].ed & kSel) fn(static_cast<int>(ei), static_cast<int>(bi), map.ents[ei].brushes[bi]);
}

void Doc::SelectFace(int ent, int brush, int face, bool toggle) {
    if (!toggle) ClearFaceSelection();
    if (ent < 0 || ent >= static_cast<int>(map.ents.size())) return;
    Entity& e = map.ents[static_cast<size_t>(ent)];
    if (brush < 0 || brush >= static_cast<int>(e.brushes.size())) return;
    Brush& b = e.brushes[static_cast<size_t>(brush)];
    if (face < 0 || face >= static_cast<int>(b.faces.size())) return;
    Face& f = b.faces[static_cast<size_t>(face)];
    f.ed = toggle ? (f.ed ^ kSel) : kSel;
    ++changes;
}

bool Doc::Visible(int ent, int brush) const {
    if (ent < 0 || ent >= static_cast<int>(map.ents.size())) return false;
    const Entity& e = map.ents[static_cast<size_t>(ent)];
    if (e.ed & kHidden) return false;
    if (brush < 0) return true;
    return brush < static_cast<int>(e.brushes.size()) && !(e.brushes[static_cast<size_t>(brush)].ed & kHidden);
}

// ---------------------------------------------------------------- changes
namespace {
bool TransformIn(Map& m, const mapcore::Xform& x, bool texLock) {
    bool ok = true;
    for (Entity& e : m.ents) {
        for (Brush& b : e.brushes)
            if ((b.ed & kSel) && !mapcore::TransformBrush(b, x, texLock)) ok = false;
        if (PointEnt(e) && (e.ed & kSel)) {
            Vec3 o;
            e.Origin(o);
            e.SetOrigin(x.Apply(o));
            // a facing turns with a rotation about the vertical (angle: degrees from +x)
            if (const char* a = e.Get("angle")) {
                const double r = std::atof(a) * 3.14159265358979 / 180;
                const Vec3 d = x.ApplyDir(mapcore::V(std::cos(r), std::sin(r), 0));
                if (std::fabs(d.x) + std::fabs(d.y) > 1e-6) {
                    double deg = std::atan2(d.y, d.x) * 180 / 3.14159265358979;
                    if (deg < 0) deg += 360;
                    char b[32];
                    std::snprintf(b, sizeof(b), "%.0f", deg);
                    e.Set("angle", b);
                }
            }
        }
    }
    return ok;
}
}  // namespace

bool Doc::TransformSelection(const mapcore::Xform& x, const std::string& label) {
    Map m = map;
    if (!TransformIn(m, x, texLock)) return false;
    Begin(label);
    map = std::move(m);
    return true;
}

bool Doc::PreviewTransform(const Map& base, const mapcore::Xform& x) {
    Map m = base;
    if (!TransformIn(m, x, texLock)) return false;
    map = std::move(m);
    ++changes;
    return true;
}

void Doc::Nudge(Vec3 d) { TransformSelection(mapcore::Translation(d), "Nudge"); }

void Doc::DeleteSelection() {
    if (!HasSelection()) return;
    Begin("Delete");
    for (size_t ei = map.ents.size(); ei-- > 0;) {
        Entity& e = map.ents[ei];
        if (PointEnt(e) && (e.ed & kSel)) {
            map.ents.erase(map.ents.begin() + static_cast<long>(ei));
            continue;
        }
        const size_t before = e.brushes.size();
        e.brushes.erase(std::remove_if(e.brushes.begin(), e.brushes.end(), [](const Brush& b) { return (b.ed & kSel) != 0; }), e.brushes.end());
        if (before && e.brushes.empty() && e.Class() != "worldspawn") map.ents.erase(map.ents.begin() + static_cast<long>(ei));
    }
}

void Doc::DuplicateSelection(Vec3 off) {
    if (!HasSelection()) return;
    Begin("Duplicate");
    const mapcore::Xform x = mapcore::Translation(off);
    const size_t n = map.ents.size();
    for (size_t ei = 0; ei < n; ++ei) {
        Entity& e = map.ents[ei];
        if (PointEnt(e) && (e.ed & kSel)) {
            Entity c = e;
            Vec3 o;
            c.Origin(o);
            c.SetOrigin(o + off);
            e.ed &= static_cast<uint8_t>(~kSel);
            map.ents.push_back(c);
            continue;
        }
        const size_t nb = map.ents[ei].brushes.size();
        for (size_t bi = 0; bi < nb; ++bi) {
            Brush& b = map.ents[ei].brushes[bi];
            if (!(b.ed & kSel)) continue;
            Brush c = b;
            mapcore::TransformBrush(c, x, texLock);
            b.ed &= static_cast<uint8_t>(~kSel);
            map.ents[ei].brushes.push_back(c);
        }
    }
}

std::string Doc::CopySelection() const {
    Map out;
    Entity w;
    w.Set("classname", "worldspawn");
    w.Set("mapversion", "220");
    for (const Entity& e : map.ents) {
        if (e.Class() == "worldspawn") {
            for (const Brush& b : e.brushes)
                if (b.ed & kSel) w.brushes.push_back(b);
        } else if (BrushEnt(e)) {
            Entity c = e;
            c.brushes.clear();
            for (const Brush& b : e.brushes)
                if (b.ed & kSel) c.brushes.push_back(b);
            if (!c.brushes.empty()) out.ents.push_back(c);
        } else if (e.ed & kSel) {
            out.ents.push_back(e);
        }
    }
    out.ents.insert(out.ents.begin(), w);
    return mapcore::Write(out);
}

bool Doc::Paste(const std::string& text, Vec3 off, std::string& msg) {
    Map m;
    std::string err;
    std::vector<std::string> warn;
    if (!mapcore::Parse(text, m, err, &warn)) {
        msg = "the clipboard has no map in it (" + err + ")";
        return false;
    }
    int brushes = 0, points = 0;
    for (const Entity& e : m.ents) {
        brushes += static_cast<int>(e.brushes.size());
        points += PointEnt(e) ? 1 : 0;
    }
    if (!brushes && !points) {
        msg = "the clipboard's map is empty";
        return false;
    }
    Begin("Paste");
    ClearSelection();
    const mapcore::Xform x = mapcore::Translation(off);
    Entity* world = map.World();
    std::vector<Brush> toWorld;
    std::vector<Entity> toAdd;
    for (Entity& e : m.ents) {
        for (Brush& b : e.brushes) {
            mapcore::TransformBrush(b, x, true);
            b.ed = kSel;
        }
        if (e.Class() == "worldspawn") {
            for (Brush& b : e.brushes) toWorld.push_back(b);
            continue;
        }
        if (PointEnt(e)) {
            Vec3 o;
            e.Origin(o);
            e.SetOrigin(o + off);
            e.ed = kSel;
        }
        toAdd.push_back(e);
    }
    for (Brush& b : toWorld) world->brushes.push_back(b);
    for (Entity& e : toAdd) map.ents.push_back(e);
    char b[160];
    std::snprintf(b, sizeof(b), "pasted %d brush(es), %d entit%s%s", brushes, points, points == 1 ? "y" : "ies",
                  warn.empty() ? "" : " (some brushes in it were broken and left out)");
    msg = b;
    return true;
}

int Doc::Carve() {
    std::vector<Brush> carvers;
    for (const Entity& e : map.ents)
        for (const Brush& b : e.brushes)
            if (b.ed & kSel) carvers.push_back(b);
    if (carvers.empty()) return 0;
    Map m = map;
    int changed = 0;
    for (Entity& e : m.ents) {
        if (!BrushEnt(e) || (e.ed & kHidden)) continue;
        std::vector<Brush> out;
        for (Brush& b : e.brushes) {
            if ((b.ed & kSel) || (b.ed & kHidden)) {
                out.push_back(b);
                continue;
            }
            std::vector<Brush> pieces = {b};
            bool any = false;
            for (const Brush& c : carvers) {
                std::vector<Brush> next;
                for (const Brush& p : pieces) {
                    bool cut = false;
                    std::vector<Brush> r = mapcore::Subtract(p, c, &cut);
                    any |= cut;
                    next.insert(next.end(), r.begin(), r.end());
                }
                pieces.swap(next);
            }
            if (any) ++changed;
            for (Brush& p : pieces) {
                p.ed = 0;
                out.push_back(p);
            }
        }
        e.brushes.swap(out);
    }
    if (!changed) return 0;
    Begin("Carve");
    map = std::move(m);
    return changed;
}

int Doc::HollowSelection(double wall) {
    Map m = map;
    int done = 0;
    for (Entity& e : m.ents) {
        std::vector<Brush> out;
        for (Brush& b : e.brushes) {
            if (!(b.ed & kSel)) {
                out.push_back(b);
                continue;
            }
            std::vector<Brush> walls = mapcore::Hollow(b, wall);
            if (walls.empty()) {
                out.push_back(b);
                continue;
            }
            for (Brush& w : walls) {
                w.ed = kSel;
                out.push_back(w);
            }
            ++done;
        }
        e.brushes.swap(out);
    }
    if (!done) return 0;
    Begin("Hollow");
    map = std::move(m);
    return done;
}

int Doc::ClipSelection(Vec3 n, double d, int keep) {
    Map m = map;
    int done = 0;
    for (Entity& e : m.ents) {
        std::vector<Brush> out;
        for (Brush& b : e.brushes) {
            if (!(b.ed & kSel)) {
                out.push_back(b);
                continue;
            }
            std::string cap = b.faces.empty() ? "gym_grass" : b.faces.front().tex;
            Brush fr, bk;
            const int r = mapcore::Split(b, n, d, cap, fr, bk);
            if (r != 2) {
                // wholly on one side: kept unless that side is the one thrown away
                if ((r == 1 && keep == 2) || (r == 0 && keep == 1)) {
                    ++done;
                    continue;
                }
                out.push_back(b);
                continue;
            }
            ++done;
            fr.ed = bk.ed = kSel;
            if (keep != 2) out.push_back(fr);
            if (keep != 1) out.push_back(bk);
        }
        e.brushes.swap(out);
    }
    if (!done) return 0;
    Begin("Clip");
    map = std::move(m);
    return done;
}

void Doc::GroupSelection(const std::string& cls) {
    if (!SelectedBrushes()) return;
    Begin(cls == "func_detail" ? "Make detail" : cls == "func_water" ? "Make water" : "Group");
    Entity g;
    g.Set("classname", cls);
    for (size_t ei = map.ents.size(); ei-- > 0;) {
        Entity& e = map.ents[ei];
        if (!BrushEnt(e)) continue;
        for (size_t bi = 0; bi < e.brushes.size();) {
            if (e.brushes[bi].ed & kSel) {
                g.brushes.insert(g.brushes.begin(), e.brushes[bi]);
                e.brushes.erase(e.brushes.begin() + static_cast<long>(bi));
            } else {
                ++bi;
            }
        }
        if (e.brushes.empty() && e.Class() != "worldspawn") map.ents.erase(map.ents.begin() + static_cast<long>(ei));
    }
    map.ents.push_back(g);
}

void Doc::UngroupSelection() {
    bool any = false;
    for (const Entity& e : map.ents)
        if (BrushEnt(e) && e.Class() != "worldspawn")
            for (const Brush& b : e.brushes) any |= (b.ed & kSel) != 0;
    if (!any) return;
    Begin("Move to world");
    std::vector<Brush> moved;
    for (size_t ei = map.ents.size(); ei-- > 0;) {
        Entity& e = map.ents[ei];
        if (!BrushEnt(e) || e.Class() == "worldspawn") continue;
        for (size_t bi = 0; bi < e.brushes.size();) {
            if (e.brushes[bi].ed & kSel) {
                moved.push_back(e.brushes[bi]);
                e.brushes.erase(e.brushes.begin() + static_cast<long>(bi));
            } else {
                ++bi;
            }
        }
        if (e.brushes.empty()) map.ents.erase(map.ents.begin() + static_cast<long>(ei));
    }
    Entity* w = map.World();
    for (Brush& b : moved) w->brushes.push_back(b);
}

void Doc::HideSelection() {
    for (Entity& e : map.ents) {
        if (PointEnt(e) && (e.ed & kSel)) e.ed = kHidden;
        for (Brush& b : e.brushes)
            if (b.ed & kSel) b.ed = kHidden;
    }
    ++changes;
}
void Doc::HideUnselected() {
    for (Entity& e : map.ents) {
        if (PointEnt(e) && !(e.ed & kSel)) e.ed |= kHidden;
        for (Brush& b : e.brushes)
            if (!(b.ed & kSel)) b.ed |= kHidden;
    }
    ++changes;
}
void Doc::UnhideAll() {
    for (Entity& e : map.ents) {
        e.ed &= static_cast<uint8_t>(~kHidden);
        for (Brush& b : e.brushes) b.ed &= static_cast<uint8_t>(~kHidden);
    }
    ++changes;
}

void Doc::SetMaterial(const std::string& tex) {
    const bool faces = SelectedFaces() > 0;
    if (!faces && !SelectedBrushes()) return;
    Begin("Material " + tex);
    for (Entity& e : map.ents)
        for (Brush& b : e.brushes)
            for (Face& f : b.faces)
                if (faces ? (f.ed & kSel) : (b.ed & kSel)) f.tex = tex;
}

void Doc::AddBrush(const Brush& b, const std::string& label) {
    Begin(label);
    ClearSelection();
    Brush c = b;
    c.ed = kSel;
    map.World()->brushes.push_back(c);
}

void Doc::AddBrushes(const std::vector<Brush>& bs, const std::string& label) {
    if (bs.empty()) return;
    Begin(label);
    ClearSelection();
    Entity* w = map.World();
    for (const Brush& b : bs) {
        Brush c = b;
        c.ed = kSel;
        w->brushes.push_back(c);
    }
}

int Doc::SelectByMaterial(const std::string& tex, bool add) {
    if (!add) ClearSelection();
    int n = 0;
    for (Entity& e : map.ents) {
        if (e.ed & kHidden) continue;
        for (Brush& b : e.brushes) {
            if (b.ed & kHidden) continue;
            for (const Face& f : b.faces)
                if (f.tex == tex) {
                    b.ed |= kSel;
                    ++n;
                    break;
                }
        }
    }
    ++changes;
    return n;
}

int Doc::SelectByClass(const std::string& cls, bool add) {
    if (!add) ClearSelection();
    int n = 0;
    for (Entity& e : map.ents) {
        if ((e.ed & kHidden) || e.Class() != cls) continue;
        if (PointEnt(e)) e.ed |= kSel, ++n;
        for (Brush& b : e.brushes)
            if (!(b.ed & kHidden)) b.ed |= kSel, ++n;
    }
    ++changes;
    return n;
}

void Doc::AddEntity(const Entity& e, const std::string& label) {
    Begin(label);
    ClearSelection();
    Entity c = e;
    c.ed = kSel;
    map.ents.push_back(c);
}

void Doc::ReplaceMap(Map m, const std::string& label) {
    Begin(label);
    map = std::move(m);
}

int Doc::FixAll(const std::vector<mapcore::Problem>& problems) {
    Map m = map;
    int n = 0;
    // from the last: deleting renumbers what comes after
    std::vector<mapcore::Problem> ps = problems;
    std::sort(ps.begin(), ps.end(), [](const mapcore::Problem& a, const mapcore::Problem& b) {
        return a.ent != b.ent ? a.ent > b.ent : a.brush > b.brush;
    });
    for (const mapcore::Problem& p : ps) n += mapcore::FixProblem(m, p) ? 1 : 0;
    if (!n) return 0;
    Begin("Fix problems");
    map = std::move(m);
    return n;
}

// ---------------------------------------------------------------- files
bool Doc::Open(const std::string& p, std::string& msg, std::vector<std::string>* warnings) {
    Map m;
    std::string err;
    if (!mapcore::Load(p, m, err, warnings)) {
        msg = err;
        return false;
    }
    map = std::move(m);
    path = p;
    dirty = false;
    ClearHistory();
    ++changes;
    ++edits;
    return true;
}

bool Doc::SaveTo(const std::string& p, std::string& msg) {
    std::string err;
    if (!mapcore::Save(p, map, err)) {
        msg = err;
        return false;
    }
    path = p;
    dirty = false;
    return true;
}

void Doc::New(Map m) {
    map = std::move(m);
    path.clear();
    dirty = false;
    ClearHistory();
    ++changes;
    ++edits;
}

}  // namespace editor
