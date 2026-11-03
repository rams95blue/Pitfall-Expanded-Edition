// Brush maps: the Quake / Valve 220 .map text format (TrenchBroom, J.A.C.K., Hammer's export), read
// and written. Shared by the dll's in-game map editor, the launcher's and the compiler (compile.h).
// The Python twin is tools/mapc/mapfile.py; files written here open in TrenchBroom unchanged.
//
// A brush is a list of faces (planes through three points, a texture and its axes); Build() turns
// it into convex polygons. Entities are key/value lists (in file order) plus brushes.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mapcore {

struct Vec3 {
    double x = 0, y = 0, z = 0;
    double& operator[](int i) { return i == 0 ? x : i == 1 ? y : z; }
    double operator[](int i) const { return i == 0 ? x : i == 1 ? y : z; }
};
inline Vec3 V(double x, double y, double z) { return Vec3{x, y, z}; }
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double Length(Vec3 a);
Vec3 Norm(Vec3 a);

// Direct3D 9 puts the x87 FPU into single precision unless a device asks otherwise (the game's
// does not): brush geometry computed in a game or a window with such a device came out up to 1/32
// of a unit off (planes are clipped from 1e6-sized polygons). This guard keeps double precision
// for as long as it lives (32-bit Windows; nothing elsewhere).
struct FpuDouble {
    unsigned old = 0;
    FpuDouble();
    ~FpuDouble();
};

struct Face {
    Vec3 p[3];           // plane points as written (Quake winding: n = (p2-p0) x (p1-p0) points out)
    std::string tex;
    double ua[4] = {1, 0, 0, 0}, va[4] = {0, -1, 0, 0};  // texture axes and offsets, as written
    double rot = 0, sx = 1, sy = 1;
    uint8_t ed = 0;  // the editor's flags (selected), not in the file
    // derived by Brush::Build
    Vec3 n;
    double d = 0;
    std::vector<Vec3> poly;  // counter-clockwise seen from outside
    void Plane();            // n, d from p
    // texture coordinates of a point (texture size tw x th)
    void Uv(Vec3 q, double tw, double th, double& u, double& v) const;
};

struct Brush {
    std::vector<Face> faces;
    uint8_t ed = 0;  // the editor's flags (1 selected, 2 hidden), not in the file
    bool Build();  // polygons; false if the brush is degenerate (fewer than 4 faces left)
    bool Bounds(Vec3& lo, Vec3& hi) const;
    void Translate(Vec3 d);  // planes, polygons and texture offsets (the texture stays on the face)
};

struct Entity {
    std::vector<std::pair<std::string, std::string>> props;
    uint8_t ed = 0;  // the editor's flags (1 selected, 2 hidden), not in the file
    std::vector<Brush> brushes;
    const char* Get(const char* key, const char* def = nullptr) const;
    void Set(const char* key, const std::string& value);
    void Erase(const char* key);
    std::string Class() const { return Get("classname", ""); }
    bool Origin(Vec3& o) const;
    void SetOrigin(Vec3 o);
};

struct Map {
    std::vector<Entity> ents;
    Entity* World();  // worldspawn (made if missing)
    Entity* Find(const char* classname);
};

// Parse .map text; on failure returns false with a message (line number). With `warnings`, the
// parse goes on past a bad brush (it is left out, with a warning naming its line), and patches and
// brushDef brushes (Quake 3 / Doom 3) are skipped the same way: a damaged or foreign file still opens.
bool Parse(const std::string& text, Map& out, std::string& err, std::vector<std::string>* warnings = nullptr);
std::string Write(const Map& m);
bool Load(const std::string& path, Map& out, std::string& err, std::vector<std::string>* warnings = nullptr);
// written to <path>.tmp, flushed, then swapped in for the old file in one step (a crash or a full
// disk never leaves a half-written map)
bool Save(const std::string& path, const Map& m, std::string& err);
bool WriteTextAtomic(const std::string& path, const std::string& text, std::string& err);

// Brush helpers for the editors: an axis-aligned box, and a wedge on the box's floor rising to its
// full height towards `dir` (0 +x, 1 -x, 2 +y, 3 -y). `top` is the texture of the upper face(s).
Brush MakeBox(Vec3 lo, Vec3 hi, const std::string& tex, const std::string& top = "");
Brush MakeRamp(Vec3 lo, Vec3 hi, int dir, const std::string& tex, const std::string& top = "");
// What an editor can say about a brush: 0 box, 1..4 a ramp (dir + 1), -1 anything else
int Shape(const Brush& b, Vec3& lo, Vec3& hi);

}  // namespace mapcore
