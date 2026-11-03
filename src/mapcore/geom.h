// Brush geometry for the map editor (PTLE Map Editor.exe, and the shared ImGui editor): transforms
// with texture lock, splitting by a plane (the clip tool), subtracting one brush from another
// (carve), hollowing, primitives (cylinder, pyramid), ray picking, and the map check. Portable C++
// (no Windows): tests/editor_tests.cpp runs it natively.
//
// Convex brushes are kept as planes (Face::p, Quake winding) like the .map file; every operation
// works on planes and rebuilds the polygons (Brush::Build), so what is saved is what is shown.
#pragma once
#include <string>
#include <vector>

#include "mapfile.h"

namespace mapcore {

// affine transform, column vectors: p' = A p + t
struct Xform {
    double a[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Vec3 t;
    Vec3 Apply(Vec3 p) const;
    Vec3 ApplyDir(Vec3 v) const;
    double Det() const;
    bool Inverse(Xform& out) const;
};
Xform Translation(Vec3 d);
Xform RotationAbout(int axis, double degrees, Vec3 centre);  // axis 0 x, 1 y, 2 z; counter-clockwise looking down the axis
Xform ScaleAbout(Vec3 s, Vec3 centre);                       // s may be negative (a mirror)
Xform Compose(const Xform& second, const Xform& first);      // first, then second

// Moves the brush's planes; with texLock the textures stay where they were on the surface
// (rotated, moved and stretched with it). Mirrors keep the planes facing out. False if the brush
// came out degenerate (it is left as it was).
bool TransformBrush(Brush& b, const Xform& x, bool texLock);

// a face on the plane n . p = d, facing out along n, with world-aligned texture axes
Face FaceOnPlane(Vec3 n, double d, const std::string& tex);

// Splits by the plane n . p = d: `front` gets the part with n . p >= d, `back` the rest; the cut
// faces get `capTex`. Returns 0 if the brush lies wholly behind, 1 wholly in front, 2 if it was cut.
int Split(const Brush& b, Vec3 n, double d, const std::string& capTex, Brush& front, Brush& back);

// a minus b: the pieces of a outside b (a itself when they don't overlap: `cut` false)
std::vector<Brush> Subtract(const Brush& a, const Brush& b, bool* cut = nullptr);

// a room from a solid: walls `wall` thick inside each face (overlapping at the edges, as Hammer's)
std::vector<Brush> Hollow(const Brush& b, double wall);

// primitives inside the box lo..hi, standing along z
Brush MakeCylinder(Vec3 lo, Vec3 hi, int sides, const std::string& tex, const std::string& top = "");
Brush MakePyramid(Vec3 lo, Vec3 hi, const std::string& tex);

// the convex hull of points as a brush (the vertex tool, arches); each face takes its texture from
// `like`'s face facing the most the same way (or `tex`). False if the points span no volume.
bool BrushFromPoints(const std::vector<Vec3>& pts, const Brush* like, const std::string& tex, Brush& out);

// several brushes in the box lo..hi: stairs rising towards `dir` (0 +x, 1 -x, 2 +y, 3 -y) in `steps`
// solid steps; an arch (a half ellipse of `segments` blocks, `thick` thick) across the box's longer
// horizontal side, standing on lo.z and reaching hi.z
std::vector<Brush> MakeStairs(Vec3 lo, Vec3 hi, int dir, int steps, const std::string& tex, const std::string& top);
std::vector<Brush> MakeArch(Vec3 lo, Vec3 hi, int segments, double thick, const std::string& tex);

// the brush's corners (each once)
std::vector<Vec3> Corners(const Brush& b);
bool Contains(const Brush& b, Vec3 p, double eps = 0.01);       // inside or on the surface
bool Overlap(const Brush& a, const Brush& b);                    // their volumes intersect
bool RayHit(const Brush& b, Vec3 origin, Vec3 dir, double& t, int& face);  // nearest hit in front

// the map check (Hammer's "Check for problems")
struct Problem {
    enum Severity { Error = 0, Warning = 1, Info = 2 } severity = Warning;
    std::string text;
    int ent = -1, brush = -1;  // what it is about (-1 = the map)
    enum Fix { NoFix, DeleteBrush, DeleteEntity, DefaultMaterial, AddStart, RemoveDuplicate } fix = NoFix;
};
std::vector<Problem> CheckMap(const Map& m);
bool FixProblem(Map& m, const Problem& p);  // what Fix says; false if it no longer applies

// is this a material the compiler knows (the game's, a tool texture, or ptle_XXXXXXXX)?
bool KnownMaterial(const std::string& tex);
bool ToolMaterial(const std::string& tex);  // clip / nodraw / skip / trigger...: not drawn
bool BrushClass(const std::string& cls);    // worldspawn, func_group, func_detail...

}  // namespace mapcore
