#include "geom.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "compile.h"

namespace mapcore {
namespace {
constexpr double kPi = 3.14159265358979323846;

double SnapTiny(double v) {  // clean numbers after a rotation by 90 degrees and the like
    const double k = std::nearbyint(v * 1024.0);
    return std::fabs(v * 1024.0 - k) < 1e-4 ? k / 1024.0 : v;
}
Vec3 SnapTiny(Vec3 p) { return V(SnapTiny(p.x), SnapTiny(p.y), SnapTiny(p.z)); }

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// axis-aligned texture axes for a normal (the dominant axis), as MakeBox writes them
void WorldAxes(Vec3 n, Face& f) {
    int ax = 0;
    for (int k = 1; k < 3; ++k)
        if (std::fabs(n[k]) > std::fabs(n[ax])) ax = k;
    const double U[3][3] = {{0, 1, 0}, {1, 0, 0}, {1, 0, 0}}, W[3][3] = {{0, 0, -1}, {0, 0, -1}, {0, -1, 0}};
    for (int k = 0; k < 3; ++k) f.ua[k] = U[ax][k], f.va[k] = W[ax][k];
    f.ua[3] = f.va[3] = 0;
    f.rot = 0, f.sx = f.sy = 1;
}
}  // namespace

// ---------------------------------------------------------------- transforms
Vec3 Xform::Apply(Vec3 p) const { return ApplyDir(p) + t; }
Vec3 Xform::ApplyDir(Vec3 v) const {
    return V(a[0][0] * v.x + a[0][1] * v.y + a[0][2] * v.z, a[1][0] * v.x + a[1][1] * v.y + a[1][2] * v.z,
             a[2][0] * v.x + a[2][1] * v.y + a[2][2] * v.z);
}
double Xform::Det() const {
    return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
           a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
}
bool Xform::Inverse(Xform& o) const {
    const double det = Det();
    if (std::fabs(det) < 1e-12) return false;
    o.a[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det;
    o.a[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det;
    o.a[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det;
    o.a[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det;
    o.a[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det;
    o.a[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det;
    o.a[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det;
    o.a[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det;
    o.a[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det;
    o.t = o.ApplyDir(t) * -1.0;
    return true;
}
Xform Translation(Vec3 d) {
    Xform x;
    x.t = d;
    return x;
}
Xform RotationAbout(int axis, double degrees, Vec3 c) {
    Xform r;
    const double q = degrees * kPi / 180.0;
    double cs = std::cos(q), sn = std::sin(q);
    // exact for multiples of 90 degrees
    if (std::fabs(cs) < 1e-12) cs = 0;
    if (std::fabs(sn) < 1e-12) sn = 0;
    if (std::fabs(std::fabs(cs) - 1) < 1e-12) cs = cs > 0 ? 1 : -1;
    if (std::fabs(std::fabs(sn) - 1) < 1e-12) sn = sn > 0 ? 1 : -1;
    const int i = (axis + 1) % 3, j = (axis + 2) % 3;
    r.a[i][i] = cs, r.a[i][j] = -sn;
    r.a[j][i] = sn, r.a[j][j] = cs;
    r.t = c - r.ApplyDir(c);
    return r;
}
Xform ScaleAbout(Vec3 s, Vec3 c) {
    Xform r;
    for (int k = 0; k < 3; ++k) r.a[k][k] = s[k];
    r.t = c - r.ApplyDir(c);
    return r;
}
Xform Compose(const Xform& s, const Xform& f) {
    Xform r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.a[i][j] = s.a[i][0] * f.a[0][j] + s.a[i][1] * f.a[1][j] + s.a[i][2] * f.a[2][j];
    r.t = s.Apply(f.t);
    return r;
}

bool TransformBrush(Brush& b, const Xform& x, bool texLock) {
    Xform inv;
    if (!x.Inverse(inv)) return false;
    Brush out = b;
    const bool mirror = x.Det() < 0;
    for (Face& f : out.faces) {
        for (Vec3& p : f.p) p = SnapTiny(x.Apply(p));
        if (mirror) std::swap(f.p[1], f.p[2]);
        if (texLock) {
            // u(q) = (q . a) / s + off must give the same value at q' = A q + t:
            // a' = A^-T a (renormalised into the scale), off' = off - (A^-1 t) . a / s
            for (int k = 0; k < 2; ++k) {
                double* ax = k == 0 ? f.ua : f.va;
                double& sc = k == 0 ? f.sx : f.sy;
                const double s = sc ? sc : 1;
                const Vec3 a0 = V(ax[0], ax[1], ax[2]);
                Vec3 a1 = V(inv.a[0][0] * a0.x + inv.a[1][0] * a0.y + inv.a[2][0] * a0.z,
                            inv.a[0][1] * a0.x + inv.a[1][1] * a0.y + inv.a[2][1] * a0.z,
                            inv.a[0][2] * a0.x + inv.a[1][2] * a0.y + inv.a[2][2] * a0.z);
                ax[3] = SnapTiny(ax[3] + Dot(inv.t, a0) / s);
                const double len = Length(a1);
                if (len > 1e-9) {
                    a1 = a1 * (1.0 / len);
                    sc = s / len;
                }
                ax[0] = SnapTiny(a1.x), ax[1] = SnapTiny(a1.y), ax[2] = SnapTiny(a1.z);
            }
        }
    }
    if (!out.Build() || out.faces.size() < 4) return false;
    if (!texLock)  // world-aligned again, as new brushes are
        for (Face& f : out.faces) {
            const double sx = f.sx, sy = f.sy;
            WorldAxes(f.n, f);
            f.sx = sx, f.sy = sy;
        }
    b = std::move(out);
    return true;
}

Face FaceOnPlane(Vec3 n, double d, const std::string& tex) {
    n = Norm(n);
    Face f;
    const Vec3 p = SnapTiny(n * d);
    const Vec3 up = std::fabs(n.z) < 0.9 ? V(0, 0, 1) : V(1, 0, 0);
    const Vec3 a = Norm(Cross(up, n)), bb = Cross(a, n);
    f.p[0] = p;
    f.p[1] = SnapTiny(p + a * 64.0);
    f.p[2] = SnapTiny(p + bb * 64.0);
    f.tex = tex;
    WorldAxes(n, f);
    f.Plane();
    return f;
}

// ---------------------------------------------------------------- split, subtract, hollow
std::vector<Vec3> Corners(const Brush& b) {
    std::vector<Vec3> out;
    for (const Face& f : b.faces)
        for (const Vec3& p : f.poly) {
            bool dup = false;
            for (const Vec3& q : out)
                if (Length(p - q) < 1e-3) {
                    dup = true;
                    break;
                }
            if (!dup) out.push_back(p);
        }
    return out;
}

bool Contains(const Brush& b, Vec3 p, double eps) {
    if (b.faces.empty()) return false;
    for (const Face& f : b.faces)
        if (Dot(f.n, p) - f.d > eps) return false;
    return true;
}

int Split(const Brush& b, Vec3 n, double d, const std::string& capTex, Brush& front, Brush& back) {
    const double l = Length(n);
    if (l < 1e-12) {
        back = b;
        return 0;
    }
    n = n * (1.0 / l), d /= l;
    double lo = 1e30, hi = -1e30;
    for (const Vec3& c : Corners(b)) {
        const double s = Dot(n, c) - d;
        lo = std::min(lo, s), hi = std::max(hi, s);
    }
    if (hi <= 0.01) {
        back = b;
        return 0;
    }
    if (lo >= -0.01) {
        front = b;
        return 1;
    }
    front = b;
    front.faces.push_back(FaceOnPlane(n * -1.0, -d, capTex));
    back = b;
    back.faces.push_back(FaceOnPlane(n, d, capTex));
    const bool fo = front.Build(), bo = back.Build();
    if (!fo) {
        back = b;
        return 0;
    }
    if (!bo) {
        front = b;
        return 1;
    }
    return 2;
}

bool Overlap(const Brush& a, const Brush& b) {
    const std::vector<Vec3> ca = Corners(a), cb = Corners(b);
    if (ca.empty() || cb.empty()) return false;
    auto separated = [&](Vec3 n) {
        double amin = 1e30, amax = -1e30, bmin = 1e30, bmax = -1e30;
        for (const Vec3& p : ca) amin = std::min(amin, Dot(n, p)), amax = std::max(amax, Dot(n, p));
        for (const Vec3& p : cb) bmin = std::min(bmin, Dot(n, p)), bmax = std::max(bmax, Dot(n, p));
        return amax <= bmin + 0.01 || bmax <= amin + 0.01;
    };
    for (const Face& f : a.faces)
        if (separated(f.n)) return false;
    for (const Face& f : b.faces)
        if (separated(f.n)) return false;
    // edge x edge axes (exact for convex solids)
    auto edges = [](const Brush& br) {
        std::vector<Vec3> e;
        for (const Face& f : br.faces)
            for (size_t i = 0; i < f.poly.size(); ++i) {
                const Vec3 d = Norm(f.poly[(i + 1) % f.poly.size()] - f.poly[i]);
                bool dup = false;
                for (const Vec3& q : e)
                    if (Length(Cross(q, d)) < 1e-6) {
                        dup = true;
                        break;
                    }
                if (!dup) e.push_back(d);
            }
        return e;
    };
    const std::vector<Vec3> ea = edges(a), eb = edges(b);
    for (const Vec3& x : ea)
        for (const Vec3& y : eb) {
            const Vec3 n = Cross(x, y);
            if (Length(n) < 1e-6) continue;
            if (separated(Norm(n))) return false;
        }
    return true;
}

std::vector<Brush> Subtract(const Brush& a, const Brush& b, bool* cut) {
    if (cut) *cut = false;
    if (!Overlap(a, b)) return {a};
    std::vector<Brush> pieces;
    Brush rest = a;
    for (const Face& f : b.faces) {
        Brush fr, bk;
        const int r = Split(rest, f.n, f.d, f.tex, fr, bk);
        if (r == 1) return {a};  // wholly outside after all
        if (r == 2) {
            pieces.push_back(std::move(fr));
            rest = std::move(bk);
        }
    }
    if (cut) *cut = true;
    return pieces;  // what was left (rest) is inside b
}

std::vector<Brush> Hollow(const Brush& b, double wall) {
    std::vector<Brush> out;
    if (wall <= 0) return out;
    for (const Face& f : b.faces) {
        Brush fr, bk;
        const int r = Split(b, f.n, f.d - wall, f.tex, fr, bk);
        if (r == 2) out.push_back(std::move(fr));
        else if (r == 1) return {};  // thinner than the wall: nothing to hollow
    }
    return out;
}

Brush MakeCylinder(Vec3 lo, Vec3 hi, int sides, const std::string& tex, const std::string& top) {
    sides = std::max(3, std::min(64, sides));
    const double cx = (lo.x + hi.x) / 2, cy = (lo.y + hi.y) / 2, rx = (hi.x - lo.x) / 2, ry = (hi.y - lo.y) / 2;
    std::vector<Vec3> pts;
    for (int i = 0; i < sides; ++i) {
        const double q = 2 * kPi * (i + 0.5) / sides;
        pts.push_back(SnapTiny(V(cx + rx * std::cos(q), cy + ry * std::sin(q), 0)));
    }
    Brush b;
    b.faces.push_back(FaceOnPlane(V(0, 0, 1), hi.z, top.empty() ? tex : top));
    b.faces.push_back(FaceOnPlane(V(0, 0, -1), -lo.z, tex));
    for (int i = 0; i < sides; ++i) {
        const Vec3 p = pts[static_cast<size_t>(i)], q = pts[static_cast<size_t>((i + 1) % sides)];
        const Vec3 e = q - p;
        const Vec3 n = Norm(V(e.y, -e.x, 0));
        b.faces.push_back(FaceOnPlane(n, Dot(n, p), tex));
    }
    b.Build();
    return b;
}

Brush MakePyramid(Vec3 lo, Vec3 hi, const std::string& tex) {
    const Vec3 apex = V((lo.x + hi.x) / 2, (lo.y + hi.y) / 2, hi.z), c = V(apex.x, apex.y, (lo.z + hi.z) / 2);
    const Vec3 base[4] = {V(lo.x, lo.y, lo.z), V(hi.x, lo.y, lo.z), V(hi.x, hi.y, lo.z), V(lo.x, hi.y, lo.z)};
    Brush b;
    b.faces.push_back(FaceOnPlane(V(0, 0, -1), -lo.z, tex));
    for (int i = 0; i < 4; ++i) {
        const Vec3 p = base[i], q = base[(i + 1) % 4];
        Vec3 n = Norm(Cross(q - p, apex - p));
        if (Dot(n, c) - Dot(n, p) > 0) n = n * -1.0;
        b.faces.push_back(FaceOnPlane(n, Dot(n, p), tex));
    }
    b.Build();
    return b;
}

bool BrushFromPoints(const std::vector<Vec3>& in, const Brush* like, const std::string& tex, Brush& out) {
    FpuDouble fpu;
    // unique points
    std::vector<Vec3> p;
    for (const Vec3& q : in) {
        bool dup = false;
        for (const Vec3& r : p)
            if (Length(q - r) < 1e-3) {
                dup = true;
                break;
            }
        if (!dup) p.push_back(q);
    }
    if (p.size() < 4 || p.size() > 160) return false;
    struct Pl {
        Vec3 n;
        double d;
        Vec3 a, b, c;
    };
    std::vector<Pl> planes;
    const size_t n = p.size();
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j)
            for (size_t k = j + 1; k < n; ++k) {
                Vec3 nn = Cross(p[j] - p[i], p[k] - p[i]);
                const double len = Length(nn);
                if (len < 1e-6) continue;
                nn = nn * (1.0 / len);
                const double d = Dot(nn, p[i]);
                bool above = false, below = false;
                for (size_t m = 0; m < n && !(above && below); ++m) {
                    const double s = Dot(nn, p[m]) - d;
                    if (s > 1e-4) above = true;
                    if (s < -1e-4) below = true;
                }
                if (above && below) continue;
                if (!below && !above) return false;  // all in one plane: no volume
                Pl pl{above ? nn * -1.0 : nn, above ? -d : d, p[i], p[j], p[k]};
                bool dup = false;
                for (const Pl& q : planes)
                    if (Length(q.n - pl.n) < 1e-6 && std::fabs(q.d - pl.d) < 1e-4) {
                        dup = true;
                        break;
                    }
                if (!dup) planes.push_back(pl);
            }
    if (planes.size() < 4) return false;
    Brush b;
    for (const Pl& pl : planes) {
        const Face* src = nullptr;
        if (like)
            for (const Face& f : like->faces)
                if (!src || Dot(f.n, pl.n) > Dot(src->n, pl.n)) src = &f;
        Face f = src ? *src : FaceOnPlane(pl.n, pl.d, tex);
        // the hull's own corners as the plane points (exact on a grid), wound to face out
        f.p[0] = pl.a, f.p[1] = pl.b, f.p[2] = pl.c;
        if (Dot(Cross(f.p[2] - f.p[0], f.p[1] - f.p[0]), pl.n) < 0) std::swap(f.p[1], f.p[2]);
        if (!src) f.tex = tex;
        f.ed = 0;
        f.Plane();
        b.faces.push_back(f);
    }
    if (!b.Build()) return false;
    out = std::move(b);
    return true;
}

std::vector<Brush> MakeStairs(Vec3 lo, Vec3 hi, int dir, int steps, const std::string& tex, const std::string& top) {
    std::vector<Brush> out;
    steps = std::max(1, std::min(64, steps));
    const int ax = dir < 2 ? 0 : 1;
    const bool up = dir == 0 || dir == 2;  // rising towards +
    const double run = hi[ax] - lo[ax], h = hi.z - lo.z;
    for (int i = 0; i < steps; ++i) {
        Vec3 a = lo, b = hi;
        const int k = up ? i : steps - 1 - i;  // the i-th from the low end
        a[ax] = lo[ax] + run * k / steps;
        b[ax] = lo[ax] + run * (k + 1) / steps;
        b.z = lo.z + h * (i + 1) / steps;
        a[ax] = std::nearbyint(a[ax]), b[ax] = std::nearbyint(b[ax]), b.z = std::nearbyint(b.z);
        if (b[ax] - a[ax] < 1 || b.z - a.z < 1) continue;
        out.push_back(MakeBox(a, b, tex, top));
    }
    return out;
}

std::vector<Brush> MakeArch(Vec3 lo, Vec3 hi, int segments, double thick, const std::string& tex) {
    std::vector<Brush> out;
    segments = std::max(2, std::min(32, segments));
    const int u = (hi.x - lo.x) >= (hi.y - lo.y) ? 0 : 1, w = 1 - u;
    const double cu = (lo[u] + hi[u]) / 2, ru = (hi[u] - lo[u]) / 2, rz = hi.z - lo.z;
    thick = std::max(1.0, std::min(thick, std::min(ru, rz) - 1));
    for (int i = 0; i < segments; ++i) {
        const double a0 = kPi * i / segments, a1 = kPi * (i + 1) / segments;
        std::vector<Vec3> pts;
        for (double a : {a0, a1})
            for (double r : {0.0, thick})
                for (double side : {lo[w], hi[w]}) {
                    Vec3 q;
                    q[u] = std::nearbyint(cu + (ru - r) * std::cos(a));
                    q.z = std::nearbyint(lo.z + (rz - r) * std::sin(a));
                    q[w] = side;
                    pts.push_back(q);
                }
        Brush b;
        if (BrushFromPoints(pts, nullptr, tex, b)) out.push_back(b);
    }
    return out;
}

bool RayHit(const Brush& b, Vec3 o, Vec3 dir, double& t, int& face) {
    bool hit = false;
    for (size_t i = 0; i < b.faces.size(); ++i) {
        const Face& f = b.faces[i];
        const double den = Dot(f.n, dir);
        if (den >= -1e-9) continue;
        const double tt = (f.d - Dot(f.n, o)) / den;
        if (tt <= 0 || (hit && tt >= t)) continue;
        if (!Contains(b, o + dir * tt, 0.05)) continue;
        t = tt, face = static_cast<int>(i), hit = true;
    }
    return hit;
}

// ---------------------------------------------------------------- materials, classes
bool ToolMaterial(const std::string& tex) {
    const std::string t = Lower(tex);
    static const char* tools[] = {"sky",          "skip",           "hint",         "trigger",        "origin",      "clip",
                                  "playerclip",   "nodraw",         "caulk",        "tools/",         "common/"};
    for (const char* s : tools)
        if (t.compare(0, std::strlen(s), s) == 0) return true;
    const std::string base = t.substr(t.find_last_of('/') == std::string::npos ? 0 : t.find_last_of('/') + 1);
    return base.find("clip") != std::string::npos;
}
bool KnownMaterial(const std::string& tex) {
    bool known = false;
    ShaderOf(tex, 0, &known);
    return known || ToolMaterial(tex);
}
bool BrushClass(const std::string& c) {
    return c == "worldspawn" || c == "func_group" || c == "func_detail" || c == "func_detail_illusionary" || c == "func_wall" ||
           c == "func_water" || c == "trigger_changelevel";
}

// ---------------------------------------------------------------- the map check
std::vector<Problem> CheckMap(const Map& m) {
    std::vector<Problem> out;
    auto add = [&](Problem::Severity s, int e, int b, Problem::Fix fix, const char* fmt, auto... args) {
        Problem p;
        p.severity = s, p.ent = e, p.brush = b, p.fix = fix;
        char buf[256];
        std::snprintf(buf, sizeof(buf), fmt, args...);
        p.text = buf;
        out.push_back(std::move(p));
    };
    int starts = 0, worldBrushes = 0;
    std::map<std::string, std::pair<int, int>> seen;  // brush planes -> first brush with them
    std::vector<std::pair<const Brush*, std::pair<int, int>>> solids;
    for (size_t ei = 0; ei < m.ents.size(); ++ei) {
        const Entity& e = m.ents[ei];
        const int E = static_cast<int>(ei);
        const std::string cls = e.Class();
        if (cls.empty()) {
            add(Problem::Error, E, -1, Problem::DeleteEntity, "entity %d has no classname", E);
            continue;
        }
        if (cls == "info_player_start" || cls == "info_player_deathmatch") ++starts;
        const bool brushEnt = BrushClass(cls);
        if (!brushEnt && !e.brushes.empty())
            add(Problem::Warning, E, -1, Problem::NoFix, "%s (entity %d) has brushes: the game only uses brushes of the world and of func_group / func_detail",
                cls.c_str(), E);
        if (brushEnt && cls != "worldspawn" && e.brushes.empty())
            add(Problem::Warning, E, -1, Problem::DeleteEntity, "%s (entity %d) has no brushes", cls.c_str(), E);
        if (!brushEnt) {
            Vec3 o;
            if (!e.Origin(o)) add(Problem::Warning, E, -1, Problem::NoFix, "%s (entity %d) has no origin: it sits at 0 0 0", cls.c_str(), E);
            for (int k = 0; k < 3; ++k)
                if (std::fabs(o[k]) > 32768) {
                    add(Problem::Warning, E, -1, Problem::NoFix, "%s (entity %d) is very far out (%.0f %.0f %.0f)", cls.c_str(), E, o.x, o.y, o.z);
                    break;
                }
            if (cls.compare(0, 5, "light") == 0 && cls != "light_environment") {
                const char* s = e.Get("_light");
                if (!s) s = e.Get("light");
                double v[4] = {255, 255, 255, 300};
                const int n = s ? std::sscanf(s, "%lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3]) : 0;
                const double r = n == 1 ? v[0] : v[3];
                if (s && r <= 0) add(Problem::Warning, E, -1, Problem::NoFix, "light (entity %d) has no brightness (radius %.0f)", E, r);
            }
            if (cls != "worldspawn" && cls.compare(0, 5, "light") != 0 && cls != "info_player_start" && cls != "info_player_deathmatch" &&
                cls != "light_environment" && cls != "info_null" && cls != "info_notnull")
                add(Problem::Info, E, -1, Problem::NoFix, "%s (entity %d): the game's builder doesn't use this class (it is kept in the file)", cls.c_str(),
                    E);
        }
        for (size_t bi = 0; bi < e.brushes.size(); ++bi) {
            const Brush& b = e.brushes[bi];
            const int B = static_cast<int>(bi);
            if (brushEnt) ++worldBrushes;
            Brush copy = b;
            bool badPlane = false;
            for (const Face& f : b.faces)
                if (Length(Cross(f.p[2] - f.p[0], f.p[1] - f.p[0])) < 1e-6) badPlane = true;
            if (badPlane) add(Problem::Error, E, B, Problem::DeleteBrush, "brush %d of entity %d has a face whose three points are in a line", B, E);
            if (!copy.Build() || copy.faces.size() < 4) {
                add(Problem::Error, E, B, Problem::DeleteBrush, "brush %d of entity %d is not a solid (its planes enclose nothing)", B, E);
                continue;
            }
            Vec3 lo, hi;
            copy.Bounds(lo, hi);
            const Vec3 sz = hi - lo;
            if (std::min(sz.x, std::min(sz.y, sz.z)) < 0.5)
                add(Problem::Warning, E, B, Problem::DeleteBrush, "brush %d of entity %d is paper thin (%.2f x %.2f x %.2f)", B, E, sz.x, sz.y, sz.z);
            for (int k = 0; k < 3; ++k)
                if (std::fabs(lo[k]) > 32768 || std::fabs(hi[k]) > 32768) {
                    add(Problem::Warning, E, B, Problem::NoFix, "brush %d of entity %d is very far out (beyond 32768 units)", B, E);
                    break;
                }
            bool unknown = false;
            std::string which;
            for (const Face& f : b.faces)
                if (!KnownMaterial(f.tex)) unknown = true, which = f.tex;
            if (unknown)
                add(Problem::Warning, E, B, Problem::DefaultMaterial, "brush %d of entity %d uses \"%s\", which the game doesn't have: it would be grass",
                    B, E, which.c_str());
            // duplicates: the same planes
            std::vector<std::string> planes;
            for (const Face& f : copy.faces) {
                char k[128];
                std::snprintf(k, sizeof(k), "%.3f %.3f %.3f %.2f", f.n.x, f.n.y, f.n.z, f.d);
                planes.push_back(k);
            }
            std::sort(planes.begin(), planes.end());
            std::string key;
            for (const std::string& s : planes) key += s + "|";
            auto it = seen.find(key);
            if (it != seen.end())
                add(Problem::Warning, E, B, Problem::RemoveDuplicate, "brush %d of entity %d is a copy of brush %d of entity %d, in the same place", B, E,
                    it->second.second, it->second.first);
            else
                seen[key] = {E, B};
            if (brushEnt) solids.push_back({&b, {E, B}});
        }
    }
    if (!worldBrushes) add(Problem::Error, -1, -1, Problem::NoFix, "the map has no world brushes: nothing to stand on");
    if (starts == 0) add(Problem::Error, -1, -1, Problem::AddStart, "no info_player_start: the game needs one to place Harry (and the map)");
    if (starts > 1) add(Problem::Warning, -1, -1, Problem::NoFix, "%d start points: the first one is used", starts);
    // the start: not inside a solid, something below it
    for (size_t ei = 0; ei < m.ents.size(); ++ei) {
        const Entity& e = m.ents[ei];
        if (e.Class() != "info_player_start" && e.Class() != "info_player_deathmatch") continue;
        Vec3 o;
        e.Origin(o);
        bool inside = false, floor = false;
        for (const auto& s : solids) {
            if (Contains(*s.first, o, -0.5) || Contains(*s.first, o - V(0, 0, 20), -0.5)) inside = true;
            double t = 0;
            int f = 0;
            if (RayHit(*s.first, o, V(0, 0, -1), t, f) && t < 2048) floor = true;
        }
        if (inside) add(Problem::Warning, static_cast<int>(ei), -1, Problem::NoFix, "the start point (entity %d) is inside a brush: Harry would be stuck",
                        static_cast<int>(ei));
        else if (!floor)
            add(Problem::Warning, static_cast<int>(ei), -1, Problem::NoFix, "nothing under the start point (entity %d): Harry would fall",
                static_cast<int>(ei));
        break;
    }
    return out;
}

bool FixProblem(Map& m, const Problem& p) {
    switch (p.fix) {
        case Problem::DeleteBrush:
        case Problem::RemoveDuplicate:
            if (p.ent < 0 || p.ent >= static_cast<int>(m.ents.size())) return false;
            if (p.brush < 0 || p.brush >= static_cast<int>(m.ents[static_cast<size_t>(p.ent)].brushes.size())) return false;
            m.ents[static_cast<size_t>(p.ent)].brushes.erase(m.ents[static_cast<size_t>(p.ent)].brushes.begin() + p.brush);
            return true;
        case Problem::DeleteEntity:
            if (p.ent < 0 || p.ent >= static_cast<int>(m.ents.size())) return false;
            if (m.ents[static_cast<size_t>(p.ent)].Class() == "worldspawn") return false;
            m.ents.erase(m.ents.begin() + p.ent);
            return true;
        case Problem::DefaultMaterial: {
            if (p.ent < 0 || p.ent >= static_cast<int>(m.ents.size())) return false;
            auto& bs = m.ents[static_cast<size_t>(p.ent)].brushes;
            if (p.brush < 0 || p.brush >= static_cast<int>(bs.size())) return false;
            bool any = false;
            for (Face& f : bs[static_cast<size_t>(p.brush)].faces)
                if (!KnownMaterial(f.tex)) f.tex = "gym_grass", any = true;
            return any;
        }
        case Problem::AddStart: {
            Vec3 lo = V(-64, -64, 0), hi = V(64, 64, 0);
            bool any = false;
            for (const Entity& e : m.ents)
                if (BrushClass(e.Class()))
                    for (const Brush& b : e.brushes) {
                        Vec3 l, h;
                        if (!b.Bounds(l, h)) continue;
                        if (!any) lo = l, hi = h, any = true;
                        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], l[k]), hi[k] = std::max(hi[k], h[k]);
                    }
            Entity s;
            s.Set("classname", "info_player_start");
            Vec3 o = V(std::nearbyint((lo.x + hi.x) / 2), std::nearbyint((lo.y + hi.y) / 2), hi.z + 24);
            // on top of whatever is under the middle
            double best = -1e30;
            for (const Entity& e : m.ents)
                if (BrushClass(e.Class()))
                    for (const Brush& b : e.brushes) {
                        double t = 0;
                        int f = 0;
                        if (RayHit(b, V(o.x, o.y, hi.z + 1000), V(0, 0, -1), t, f)) best = std::max(best, hi.z + 1000 - t);
                    }
            if (best > -1e29) o.z = best + 24;
            s.SetOrigin(o);
            s.Set("angle", "90");
            m.ents.push_back(s);
            return true;
        }
        default:
            return false;
    }
}

}  // namespace mapcore
