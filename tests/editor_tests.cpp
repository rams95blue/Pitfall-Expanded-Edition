// Native tests for the map editor's core (geometry, the document, the parser).
//   g++ -D_strnicmp=strncasecmp -std=c++17 -O1 -I src tests/editor_tests.cpp src/editor/doc.cpp src/mapcore/geom.cpp
//       src/mapcore/mapfile.cpp src/mapcore/compile.cpp src/qol/leveldata.cpp -o /tmp/edtest && /tmp/edtest
#include <cmath>
#include <cstdio>
#include <string>

#include "editor/doc.h"
#include "mapcore/compile.h"
#include "mapcore/geom.h"

using namespace mapcore;

static int g_fail = 0, g_pass = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (c) ++g_pass;                                                 \
        else {                                                           \
            ++g_fail;                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
        }                                                                \
    } while (0)

static bool Near(double a, double b, double e = 1e-3) { return std::fabs(a - b) < e; }
static double Volume(const Brush& b) {  // divergence theorem over the polygons
    double v = 0;
    for (const Face& f : b.faces)
        for (size_t i = 1; i + 1 < f.poly.size(); ++i) v += Dot(f.poly[0], Cross(f.poly[i], f.poly[i + 1])) / 6.0;
    return std::fabs(v);
}
static double Volume(const std::vector<Brush>& bs) {
    double v = 0;
    for (const Brush& b : bs) v += Volume(b);
    return v;
}

int main() {
    // ---- boxes and volumes
    Brush box = MakeBox(V(0, 0, 0), V(64, 32, 16), "gym_grass");
    CHECK(box.faces.size() == 6);
    CHECK(Near(Volume(box), 64 * 32 * 16));

    // ---- transforms: move, rotate 90 (exact), mirror keeps it solid, scale
    {
        Brush b = box;
        CHECK(TransformBrush(b, Translation(V(10, 0, 0)), true));
        Vec3 lo, hi;
        b.Bounds(lo, hi);
        CHECK(Near(lo.x, 10) && Near(hi.x, 74));
        Brush r = box;
        CHECK(TransformBrush(r, RotationAbout(2, 90, V(0, 0, 0)), true));
        r.Bounds(lo, hi);
        CHECK(Near(lo.x, -32) && Near(hi.x, 0) && Near(lo.y, 0) && Near(hi.y, 64));
        CHECK(Near(Volume(r), Volume(box)));
        for (const Face& f : r.faces)
            for (const Vec3& p : f.p) CHECK(Near(p.x, std::nearbyint(p.x), 1e-9));  // exact integers after 90 degrees
        Brush m = box;
        CHECK(TransformBrush(m, ScaleAbout(V(-1, 1, 1), V(0, 0, 0)), true));
        m.Bounds(lo, hi);
        CHECK(Near(lo.x, -64) && Near(hi.x, 0));
        CHECK(Near(Volume(m), Volume(box)));
        CHECK(Shape(m, lo, hi) == 0);  // still a box: the planes face out
        Brush s = box;
        CHECK(TransformBrush(s, ScaleAbout(V(2, 1, 0.5), V(0, 0, 0)), true));
        CHECK(Near(Volume(s), Volume(box)));
    }
    // ---- texture lock: a point's texture coordinate survives a move and a rotation
    {
        Brush b = box;
        const Face f0 = b.faces[5];  // the top
        double u0, v0;
        f0.Uv(V(10, 5, 16), 64, 64, u0, v0);
        CHECK(TransformBrush(b, Compose(RotationAbout(2, 90, V(0, 0, 0)), Translation(V(7, 3, 0))), true));
        // the point moved with the brush
        const Vec3 q = RotationAbout(2, 90, V(0, 0, 0)).Apply(V(17, 8, 16));
        const Face* top = nullptr;
        for (const Face& f : b.faces)
            if (f.n.z > 0.9) top = &f;
        CHECK(top != nullptr);
        double u1, v1;
        top->Uv(q, 64, 64, u1, v1);
        double u2, v2;
        f0.Uv(V(17, 8, 16), 64, 64, u2, v2);
        CHECK(Near(u1, u0) && Near(v1, v0));  // the same spot of the texture, where the point went
        (void)u2, (void)v2;
    }
    // ---- split, subtract, hollow
    {
        Brush fr, bk;
        CHECK(Split(box, V(1, 0, 0), 16, "clip", fr, bk) == 2);
        CHECK(Near(Volume(fr) + Volume(bk), Volume(box)));
        CHECK(Near(Volume(bk), 16 * 32 * 16));
        CHECK(Split(box, V(1, 0, 0), 100, "clip", fr, bk) == 0);
        CHECK(Split(box, V(1, 0, 0), -5, "clip", fr, bk) == 1);
        // a diagonal cut
        CHECK(Split(box, Norm(V(1, 1, 0)), Dot(Norm(V(1, 1, 0)), V(32, 16, 0)), "clip", fr, bk) == 2);
        CHECK(Near(Volume(fr) + Volume(bk), Volume(box), 0.5));

        Brush big = MakeBox(V(0, 0, 0), V(128, 128, 128), "gym_grass");
        Brush hole = MakeBox(V(32, 32, -10), V(96, 96, 200), "c00_ws_rockwall");
        bool cut = false;
        std::vector<Brush> pieces = Subtract(big, hole, &cut);
        CHECK(cut);
        CHECK(Near(Volume(pieces), 128.0 * 128 * 128 - 64.0 * 64 * 128, 1));
        Brush apart = MakeBox(V(500, 500, 500), V(600, 600, 600), "gym_grass");
        pieces = Subtract(big, apart, &cut);
        CHECK(!cut && pieces.size() == 1);
        Brush touching = MakeBox(V(128, 0, 0), V(200, 128, 128), "gym_grass");
        CHECK(!Overlap(big, touching));
        CHECK(Overlap(big, hole));

        std::vector<Brush> walls = Hollow(big, 16);
        CHECK(walls.size() == 6);
        for (const Brush& w : walls) CHECK(w.faces.size() == 6);
        CHECK(Hollow(MakeBox(V(0, 0, 0), V(16, 16, 16), "x"), 16).empty());
    }
    // ---- primitives, picking
    {
        Brush c = MakeCylinder(V(-64, -64, 0), V(64, 64, 128), 16, "gym_grass");
        CHECK(c.faces.size() == 18);
        CHECK(Volume(c) > 0.9 * 3.14159 * 64 * 64 * 128 && Volume(c) < 3.14159 * 64 * 64 * 128 * 1.01);
        Brush p = MakePyramid(V(0, 0, 0), V(64, 64, 64), "gym_grass");
        CHECK(p.faces.size() == 5);
        CHECK(Near(Volume(p), 64.0 * 64 * 64 / 3, 1));
        double t = 0;
        int f = -1;
        CHECK(RayHit(box, V(10, 10, 100), V(0, 0, -1), t, f));
        CHECK(Near(t, 84) && box.faces[static_cast<size_t>(f)].n.z > 0.9);
        CHECK(!RayHit(box, V(100, 100, 100), V(0, 0, -1), t, f));
        CHECK(Contains(box, V(1, 1, 1)) && !Contains(box, V(-1, 1, 1)));
    }
    // ---- the parser: lenient mode skips a broken brush and a patch, strict mode fails
    {
        // a good box (standard format), a broken brush, a patch, then a start point
        const std::string text =
            "{\n\"classname\" \"worldspawn\"\n"
            "{\n( 0 0 0 ) ( 1 0 0 ) ( 0 1 0 ) gym_grass 0 0 0 1 1\n( 0 0 64 ) ( 0 1 64 ) ( 1 0 64 ) gym_grass 0 0 0 1 1\n"
            "( 0 0 0 ) ( 0 1 0 ) ( 0 0 1 ) gym_grass 0 0 0 1 1\n( 64 0 0 ) ( 64 0 1 ) ( 64 1 0 ) gym_grass 0 0 0 1 1\n"
            "( 0 0 0 ) ( 0 0 1 ) ( 1 0 0 ) gym_grass 0 0 0 1 1\n( 0 64 0 ) ( 1 64 0 ) ( 0 64 1 ) gym_grass 0 0 0 1 1\n}\n"
            "{\n( 0 0 0 ) ( 0 BROKEN\n}\n"
            "{\npatchDef2\n{\nfoo\n( 3 3 0 0 0 )\n(\n( ( 0 0 0 0 0 ) )\n)\n}\n}\n"
            "}\n{\n\"classname\" \"info_player_start\"\n\"origin\" \"32 32 88\"\n}\n";
        Map m;
        std::string err;
        CHECK(!Parse(text, m, err));
        std::vector<std::string> warn;
        CHECK(Parse(text, m, err, &warn));
        CHECK(warn.size() == 2);
        CHECK(m.ents.size() == 2 && m.ents[0].brushes.size() == 1 && Near(Volume(m.ents[0].brushes[0]), 64.0 * 64 * 64));
        // round trip
        Map m2;
        CHECK(Parse(Write(m), m2, err));
        CHECK(m2.ents.size() == 2 && m2.ents[0].brushes.size() == 1 && Near(Volume(m2.ents[0].brushes[0]), 64.0 * 64 * 64));
    }
    // ---- the map check
    {
        Map m;
        Entity w;
        w.Set("classname", "worldspawn");
        w.brushes.push_back(MakeBox(V(0, 0, -16), V(256, 256, 0), "gym_grass"));
        w.brushes.push_back(MakeBox(V(0, 0, -16), V(256, 256, 0), "gym_grass"));  // a duplicate
        w.brushes.push_back(MakeBox(V(300, 0, 0), V(364, 64, 64), "no_such_material"));
        m.ents.push_back(w);
        std::vector<Problem> ps = CheckMap(m);
        bool noStart = false, dup = false, mat = false;
        for (const Problem& p : ps) {
            noStart |= p.fix == Problem::AddStart;
            dup |= p.fix == Problem::RemoveDuplicate;
            mat |= p.fix == Problem::DefaultMaterial;
        }
        CHECK(noStart && dup && mat);
        editor::Doc d;
        d.New(m);
        CHECK(d.FixAll(ps) == 3);
        ps = CheckMap(d.map);
        int errors = 0;
        for (const Problem& p : ps) errors += p.severity == Problem::Error;
        CHECK(errors == 0);
        // the added start stands on the floor
        Vec3 o;
        for (const Entity& e : d.map.ents)
            if (e.Class() == "info_player_start") e.Origin(o);
        CHECK(Near(o.z, 24));
        // and the result compiles
        Model md;
        std::string err;
        CHECK(CompileModel(d.map, "u01", Options(), md, err));
    }
    // ---- the document: select, move, undo keeps the selection, copy / paste, carve, clip, group
    {
        editor::Doc d;
        d.New(editor::EmptyRoom());
        const int floors = 0;
        d.SelectBrush(0, floors, false);
        CHECK(d.SelectedBrushes() == 1);
        CHECK(d.TransformSelection(Translation(V(0, 0, 8)), "Move"));
        Vec3 lo, hi;
        d.SelectionBounds(lo, hi);
        CHECK(Near(lo.z, -24));
        CHECK(d.Undo());
        CHECK(d.SelectedBrushes() == 1);  // the selection came back with the undo
        d.SelectionBounds(lo, hi);
        CHECK(Near(lo.z, -32));
        CHECK(d.Redo());
        d.SelectionBounds(lo, hi);
        CHECK(Near(lo.z, -24));
        // copy / paste
        const std::string clip = d.CopySelection();
        std::string msg;
        const size_t before = d.map.World()->brushes.size();
        CHECK(d.Paste(clip, V(0, 0, 64), msg));
        CHECK(d.map.World()->brushes.size() == before + 1);
        CHECK(d.SelectedBrushes() == 1);
        CHECK(!d.Paste("not a map at all {", V(0, 0, 0), msg));
        // carve a doorway into a wall
        d.AddBrush(MakeBox(V(-1100, -64, 0), V(-1000, 64, 96), "gym_grass"), "Block");
        const size_t n0 = d.map.World()->brushes.size();
        CHECK(d.Carve() >= 1);  // the wall (and the floors it dips into)
        CHECK(d.map.World()->brushes.size() > n0);
        // clip the carver in two, keep both
        CHECK(d.ClipSelection(V(0, 1, 0), 0, 0) == 1);
        CHECK(d.SelectedBrushes() == 2);
        // group, ungroup
        d.GroupSelection("func_detail");
        CHECK(d.map.Find("func_detail") && d.map.Find("func_detail")->brushes.size() == 2);
        d.ClearSelection();
        int det = -1;
        for (size_t i = 0; i < d.map.ents.size(); ++i)
            if (d.map.ents[i].Class() == "func_detail") det = static_cast<int>(i);
        d.SelectBrush(det, 0, false);
        CHECK(d.SelectedBrushes() == 2);  // the whole group
        d.UngroupSelection();
        CHECK(!d.map.Find("func_detail"));
        // hollow, delete, hide
        d.ClearSelection();
        d.AddBrush(MakeBox(V(0, 0, 200), V(256, 256, 456), "gym_grass"), "Block");
        CHECK(d.HollowSelection(16) == 1);
        CHECK(d.SelectedBrushes() == 6);
        d.HideSelection();
        CHECK(d.SelectedBrushes() == 0);
        d.SelectAll();
        const int visible = d.SelectedBrushes();
        d.UnhideAll();
        d.SelectAll();
        CHECK(d.SelectedBrushes() == visible + 6);
        // undo all the way back
        int undos = 0;
        while (d.Undo()) ++undos;
        CHECK(undos >= 8);
        CHECK(d.map.World()->brushes.size() == 5);
        // a point entity turns with a rotation
        d.ClearSelection();
        int start = -1;
        for (size_t i = 0; i < d.map.ents.size(); ++i)
            if (d.map.ents[i].Class() == "info_player_start") start = static_cast<int>(i);
        d.SelectEntity(start, false);
        CHECK(d.TransformSelection(RotationAbout(2, 90, V(0, 0, 0)), "Rotate"));
        CHECK(std::string(d.map.ents[static_cast<size_t>(start)].Get("angle")) == "180");
    }
    // ---- hulls (the vertex tool), stairs, arches
    {
        Brush box = MakeBox(V(0, 0, 0), V(64, 64, 64), "gym_grass", "kg_walkway");
        std::vector<Vec3> c = Corners(box);
        CHECK(c.size() == 8);
        Brush same;
        CHECK(BrushFromPoints(c, &box, "x", same));
        CHECK(same.faces.size() == 6 && Near(Volume(same), Volume(box)));
        // the top keeps its material
        bool topWalk = false;
        for (const Face& f : same.faces)
            if (f.n.z > 0.9) topWalk = f.tex == "kg_walkway";
        CHECK(topWalk);
        // raise one top corner: a sloped, still convex brush
        for (Vec3& p : c)
            if (Near(p.x, 64) && Near(p.y, 64) && Near(p.z, 64)) p.z = 96;
        Brush moved;
        CHECK(BrushFromPoints(c, &box, "x", moved));
        Vec3 lo, hi;
        moved.Bounds(lo, hi);
        CHECK(Near(hi.z, 96));
        for (const Face& f : moved.faces)
            for (const Vec3& p : f.p) CHECK(Near(p.x, std::nearbyint(p.x), 1e-9));  // plane points stay on the grid
        // a flat set has no volume
        CHECK(!BrushFromPoints({V(0, 0, 0), V(1, 0, 0), V(0, 1, 0), V(1, 1, 0)}, nullptr, "x", moved));
        std::vector<Brush> st = MakeStairs(V(0, 0, 0), V(128, 64, 64), 0, 4, "gym_grass", "kg_walkway");
        CHECK(st.size() == 4);
        CHECK(Near(Volume(st), 32.0 * 64 * (16 + 32 + 48 + 64)));
        st.back().Bounds(lo, hi);
        CHECK(Near(lo.x, 96) && Near(hi.z, 64));  // the highest step at +x
        std::vector<Brush> arch = MakeArch(V(0, 0, 0), V(256, 32, 128), 8, 32, "c00_ws_rockwall");
        CHECK(arch.size() == 8);
        double minz = 1e9, maxz = -1e9;
        for (const Brush& b : arch) {
            b.Bounds(lo, hi);
            minz = std::min(minz, lo.z), maxz = std::max(maxz, hi.z);
        }
        CHECK(Near(minz, 0) && Near(maxz, 128));
    }
    {
        // the pond template: one func_water, in game units, moved with the start point to the spawn
        const Map pond = editor::PondRoom();
        const mapcore::Options o;
        const std::vector<mapcore::Water> ws = mapcore::WatersOf(pond, o);
        CHECK(ws.size() == 1);
        if (!ws.empty()) {
            CHECK(Near(ws[0].size[0], 512 / 12.0, 1e-3) && Near(ws[0].size[1], 512 / 12.0, 1e-3) && Near(ws[0].size[2], 176 / 12.0, 1e-3));
            // the start (0 0 24, feet at 0) goes to the spawn: the surface is 16 units below the floor
            CHECK(Near(ws[0].pos[0], o.spawn[0] + 384 / 12.0, 1e-3) && Near(ws[0].pos[2], o.spawn[2] - 16 / 12.0, 1e-3));
            mapcore::Bytes donor(102, 0), rec;
            CHECK(mapcore::WaterRecord(donor, ws[0], rec) && rec.size() == 102 && rec[45] == 6);
        }
        std::string err;
        mapcore::Model md;
        CHECK(mapcore::CompileModel(pond, "u01", o, md, err));  // func_water adds no geometry, the rest compiles
        CHECK(mapcore::CheckMap(pond).empty() || mapcore::CheckMap(pond)[0].severity != mapcore::Problem::Error);
    }
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
