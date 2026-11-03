#include "mapfile.h"

#ifdef _WIN32
#include <float.h>
#include <windows.h>
#endif

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace mapcore {

double Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
Vec3 Norm(Vec3 a) {
    const double l = Length(a);
    return l > 0 ? Vec3{a.x / l, a.y / l, a.z / l} : a;
}

namespace {
constexpr double kEps = 1e-4;

std::vector<Vec3> Clip(const std::vector<Vec3>& poly, Vec3 n, double d) {
    std::vector<Vec3> out;
    const size_t k = poly.size();
    for (size_t i = 0; i < k; ++i) {
        const Vec3 a = poly[i], b = poly[(i + 1) % k];
        const double da = Dot(n, a) - d, db = Dot(n, b) - d;
        if (da <= kEps) out.push_back(a);
        if ((da < -kEps && db > kEps) || (da > kEps && db < -kEps)) {
            const double t = da / (da - db);
            out.push_back(a + (b - a) * t);
        }
    }
    return out;
}

std::vector<Vec3> Dedupe(const std::vector<Vec3>& poly) {
    std::vector<Vec3> out;
    for (Vec3 p : poly) {
        // snap to 1/1024: shared corners match exactly (round half to even, like Python's round)
        p = {std::nearbyint(p.x * 1024) / 1024, std::nearbyint(p.y * 1024) / 1024, std::nearbyint(p.z * 1024) / 1024};
        if (out.empty() || Length(p - out.back()) > 1e-3) out.push_back(p);
    }
    while (out.size() > 1 && Length(out.front() - out.back()) <= 1e-3) out.pop_back();
    return out;
}

void QuakeAxes(Vec3 n, Vec3& u, Vec3& v) {
    static const double base[6][9] = {{0, 0, 1, 1, 0, 0, 0, -1, 0},  {0, 0, -1, 1, 0, 0, 0, -1, 0}, {1, 0, 0, 0, 1, 0, 0, 0, -1},
                                      {-1, 0, 0, 0, 1, 0, 0, 0, -1}, {0, 1, 0, 1, 0, 0, 0, 0, -1},  {0, -1, 0, 1, 0, 0, 0, 0, -1}};
    int best = 0;
    double bd = -1e30;
    for (int i = 0; i < 6; ++i) {
        const double d = Dot(V(base[i][0], base[i][1], base[i][2]), n);
        if (d > bd) bd = d, best = i;  // first maximum, like Python's max()
    }
    u = V(base[best][3], base[best][4], base[best][5]);
    v = V(base[best][6], base[best][7], base[best][8]);
}

// ---------------------------------------------------------------- tokens
struct Tok {
    std::string s;
    int line;
};
std::vector<Tok> Tokens(const std::string& t) {
    std::vector<Tok> out;
    int line = 1;
    size_t i = 0;
    const size_t n = t.size();
    while (i < n) {
        const char c = t[i];
        if (c == '\n') {
            ++line, ++i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && t[i + 1] == '/') {
            while (i < n && t[i] != '\n') ++i;
            continue;
        }
        if (c == '"') {
            size_t e = t.find('"', i + 1);
            if (e == std::string::npos) e = n;
            out.push_back({t.substr(i, e + 1 - i), line});
            for (size_t k = i; k < e && k < n; ++k)
                if (t[k] == '\n') ++line;
            i = e + 1;
            continue;
        }
        if (std::strchr("{}()[]", c)) {
            out.push_back({std::string(1, c), line});
            ++i;
            continue;
        }
        size_t e = i;
        while (e < n && !std::strchr(" \t\r\n{}()[]\"", t[e])) ++e;
        out.push_back({t.substr(i, e - i), line});
        i = e;
    }
    return out;
}
std::string Unquote(const std::string& s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') return s.substr(1, s.size() - 2);
    return s;
}
bool IsNum(const std::string& s) {
    if (s.empty()) return false;
    char* e = nullptr;
    std::strtod(s.c_str(), &e);
    return e && !*e;
}

std::string Num(double v) {
    if (std::fabs(v - std::nearbyint(v)) < 1e-9) {
        char b[32];
        std::snprintf(b, sizeof(b), "%.0f", std::nearbyint(v) == 0 ? 0.0 : std::nearbyint(v));
        return b;
    }
    char b[48];
    std::snprintf(b, sizeof(b), "%.6f", v);
    std::string s = b;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}
}  // namespace

#if defined(_WIN32) && !defined(_WIN64)
FpuDouble::FpuDouble() {
    old = _controlfp(0, 0);
    _controlfp(_PC_53, _MCW_PC);
}
FpuDouble::~FpuDouble() { _controlfp(old & _MCW_PC, _MCW_PC); }
#else
FpuDouble::FpuDouble() {}
FpuDouble::~FpuDouble() {}
#endif

void Face::Plane() {
    n = Norm(Cross(p[2] - p[0], p[1] - p[0]));
    d = Dot(n, p[0]);
}

void Face::Uv(Vec3 q, double tw, double th, double& u, double& v) const {
    const double fx = sx ? sx : 1, fy = sy ? sy : 1;
    u = (Dot(q, V(ua[0] / fx, ua[1] / fx, ua[2] / fx)) + ua[3]) / tw;
    v = (Dot(q, V(va[0] / fy, va[1] / fy, va[2] / fy)) + va[3]) / th;
}

bool Brush::Build() {
    FpuDouble fpu;
    for (Face& f : faces) f.Plane();
    for (Face& f : faces) {
        const Vec3 n = f.n;
        const Vec3 up = std::fabs(n.z) < 0.9 ? V(0, 0, 1) : V(1, 0, 0);
        const Vec3 r = Norm(Cross(up, n));
        const Vec3 u = Cross(n, r);
        const Vec3 c = n * f.d;
        const double s = 1e6;
        std::vector<Vec3> poly = {c + (r * -s + u * -s), c + (r * s + u * -s), c + (r * s + u * s), c + (r * -s + u * s)};
        if (Dot(Cross(poly[1] - poly[0], poly[2] - poly[0]), n) < 0) std::swap(poly[0], poly[3]), std::swap(poly[1], poly[2]);
        for (const Face& g : faces) {
            if (&g == &f) continue;
            poly = Clip(poly, g.n, g.d);
            if (poly.empty()) break;
        }
        f.poly = Dedupe(poly);
    }
    size_t k = 0;
    for (size_t i = 0; i < faces.size(); ++i)
        if (faces[i].poly.size() >= 3) {
            if (k != i) faces[k] = faces[i];
            ++k;
        }
    faces.resize(k);
    return faces.size() >= 4;
}

bool Brush::Bounds(Vec3& lo, Vec3& hi) const {
    bool any = false;
    for (const Face& f : faces)
        for (const Vec3& p : f.poly) {
            if (!any) lo = hi = p, any = true;
            for (int k = 0; k < 3; ++k) lo[k] = std::fmin(lo[k], p[k]), hi[k] = std::fmax(hi[k], p[k]);
        }
    return any;
}

void Brush::Translate(Vec3 d) {
    for (Face& f : faces) {
        for (Vec3& p : f.p) p = p + d;
        for (Vec3& p : f.poly) p = p + d;
        const double fx = f.sx ? f.sx : 1, fy = f.sy ? f.sy : 1;
        f.ua[3] -= Dot(d, V(f.ua[0], f.ua[1], f.ua[2])) / fx;
        f.va[3] -= Dot(d, V(f.va[0], f.va[1], f.va[2])) / fy;
        f.Plane();
    }
}

const char* Entity::Get(const char* key, const char* def) const {
    for (const auto& kv : props)
        if (kv.first == key) return kv.second.c_str();
    return def;
}
void Entity::Set(const char* key, const std::string& value) {
    for (auto& kv : props)
        if (kv.first == key) {
            kv.second = value;
            return;
        }
    props.emplace_back(key, value);
}
void Entity::Erase(const char* key) {
    for (size_t i = 0; i < props.size(); ++i)
        if (props[i].first == key) {
            props.erase(props.begin() + static_cast<long>(i));
            return;
        }
}
bool Entity::Origin(Vec3& o) const {
    const char* s = Get("origin");
    if (!s) {
        o = Vec3{};
        return false;
    }
    o = Vec3{};
    std::sscanf(s, "%lf %lf %lf", &o.x, &o.y, &o.z);
    return true;
}
void Entity::SetOrigin(Vec3 o) { Set("origin", Num(o.x) + " " + Num(o.y) + " " + Num(o.z)); }

Entity* Map::World() {
    for (Entity& e : ents)
        if (e.Class() == "worldspawn") return &e;
    Entity w;
    w.Set("classname", "worldspawn");
    w.Set("mapversion", "220");
    ents.insert(ents.begin(), w);
    return &ents.front();
}
Entity* Map::Find(const char* cls) {
    for (Entity& e : ents)
        if (e.Class() == cls) return &e;
    return nullptr;
}

bool Parse(const std::string& text, Map& out, std::string& err, std::vector<std::string>* warnings) {
    out.ents.clear();
    const std::vector<Tok> t = Tokens(text);
    size_t i = 0;
    auto fail = [&](const char* what) {
        char b[160];
        std::snprintf(b, sizeof(b), "line %d: %s", i < t.size() ? t[i].line : (t.empty() ? 0 : t.back().line), what);
        err = b;
        return false;
    };
    auto num = [&](double& v) {
        if (i >= t.size() || !IsNum(t[i].s)) return false;
        v = std::strtod(t[i].s.c_str(), nullptr);
        ++i;
        return true;
    };
    auto expect = [&](const char* s) {
        if (i >= t.size() || t[i].s != s) return false;
        ++i;
        return true;
    };
    while (i < t.size()) {
        if (!expect("{")) return fail("expected {");
        Entity e;
        while (true) {
            if (i >= t.size()) return fail("unexpected end of file");
            if (t[i].s == "}") {
                ++i;
                break;
            }
            if (t[i].s == "{") {  // a brush
                const size_t brushAt = i;
                ++i;
                std::string why;
                Brush b;
                auto brush = [&]() -> bool {
                    if (i < t.size() && (t[i].s == "brushDef" || t[i].s == "brushDef3" || t[i].s == "patchDef2" || t[i].s == "patchDef3")) {
                        why = "a " + t[i].s + " (Quake 3 / Doom 3 brush or patch) is not supported: save as Valve 220 or Standard";
                        return false;
                    }
                    while (i < t.size() && t[i].s != "}") {
                        Face f;
                        for (int k = 0; k < 3; ++k) {
                            if (!expect("(") || !num(f.p[k].x) || !num(f.p[k].y) || !num(f.p[k].z) || !expect(")")) {
                                why = "bad plane point";
                                return false;
                            }
                        }
                        if (i >= t.size()) {
                            why = "unexpected end of file";
                            return false;
                        }
                        f.tex = Unquote(t[i].s);
                        ++i;
                        if (i < t.size() && t[i].s == "[") {  // Valve 220
                            ++i;
                            if (!num(f.ua[0]) || !num(f.ua[1]) || !num(f.ua[2]) || !num(f.ua[3]) || !expect("]") || !expect("[") || !num(f.va[0]) ||
                                !num(f.va[1]) || !num(f.va[2]) || !num(f.va[3]) || !expect("]") || !num(f.rot) || !num(f.sx) || !num(f.sy)) {
                                why = "bad texture axes";
                                return false;
                            }
                            if (!f.sx) f.sx = 1;
                            if (!f.sy) f.sy = 1;
                        } else {  // standard: xoff yoff rot sx sy -> Valve axes
                            double xo, yo;
                            if (!num(xo) || !num(yo) || !num(f.rot) || !num(f.sx) || !num(f.sy)) {
                                why = "bad texture values";
                                return false;
                            }
                            if (!f.sx) f.sx = 1;
                            if (!f.sy) f.sy = 1;
                            f.Plane();
                            Vec3 u, v;
                            QuakeAxes(f.n, u, v);
                            const double a = f.rot * 3.14159265358979323846 / 180.0, c = std::cos(a), s = std::sin(a);
                            const Vec3 u2 = u * c - v * s, v2 = u * s + v * c;
                            f.ua[0] = u2.x, f.ua[1] = u2.y, f.ua[2] = u2.z, f.ua[3] = xo;
                            f.va[0] = v2.x, f.va[1] = v2.y, f.va[2] = v2.z, f.va[3] = yo;
                        }
                        // Quake 3 extra flags on the same face
                        while (i < t.size() && t[i].s != "(" && t[i].s != "}" && IsNum(t[i].s)) ++i;
                        b.faces.push_back(f);
                    }
                    if (!expect("}")) {
                        why = "unterminated brush";
                        return false;
                    }
                    return true;
                };
                if (!brush()) {
                    if (!warnings) return fail(why.c_str());
                    // skip to this brush's closing brace (patches nest braces)
                    i = brushAt + 1;
                    int depth = 1;
                    while (i < t.size() && depth > 0) {
                        if (t[i].s == "{") ++depth;
                        else if (t[i].s == "}") --depth;
                        ++i;
                    }
                    char wb[200];
                    std::snprintf(wb, sizeof(wb), "line %d: brush left out (%s)", t[brushAt].line, why.c_str());
                    warnings->push_back(wb);
                    if (depth > 0) return fail("unterminated brush");
                    continue;
                }
                b.Build();
                e.brushes.push_back(std::move(b));
                continue;
            }
            if (i + 1 >= t.size()) return fail("key without value");
            e.props.emplace_back(Unquote(t[i].s), Unquote(t[i + 1].s));
            i += 2;
        }
        out.ents.push_back(std::move(e));
    }
    return true;
}

std::string Write(const Map& m) {
    std::string o = "// Game: Generic\n// Format: Valve\n";
    for (size_t ei = 0; ei < m.ents.size(); ++ei) {
        const Entity& e = m.ents[ei];
        o += "// entity " + std::to_string(ei) + "\n{\n";
        for (const auto& kv : e.props) o += "\"" + kv.first + "\" \"" + kv.second + "\"\n";
        for (size_t bi = 0; bi < e.brushes.size(); ++bi) {
            o += "// brush " + std::to_string(bi) + "\n{\n";
            for (const Face& f : e.brushes[bi].faces) {
                for (int k = 0; k < 3; ++k) o += "( " + Num(f.p[k].x) + " " + Num(f.p[k].y) + " " + Num(f.p[k].z) + " ) ";
                o += f.tex.find(' ') != std::string::npos ? "\"" + f.tex + "\"" : f.tex;
                o += " [ " + Num(f.ua[0]) + " " + Num(f.ua[1]) + " " + Num(f.ua[2]) + " " + Num(f.ua[3]) + " ]";
                o += " [ " + Num(f.va[0]) + " " + Num(f.va[1]) + " " + Num(f.va[2]) + " " + Num(f.va[3]) + " ]";
                o += " " + Num(f.rot) + " " + Num(f.sx) + " " + Num(f.sy) + "\n";
            }
            o += "}\n";
        }
        o += "}\n";
    }
    return o;
}

bool Load(const std::string& path, Map& out, std::string& err, std::vector<std::string>* warnings) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = "can't open " + path;
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return Parse(ss.str(), out, err, warnings);
}

bool WriteTextAtomic(const std::string& path, const std::string& text, std::string& err) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            err = "can't write " + tmp;
            return false;
        }
        f << text;
        f.flush();
        if (!f) {
            err = "can't write " + tmp + " (disk full?)";
            f.close();
            std::remove(tmp.c_str());
            return false;
        }
    }
#ifdef _WIN32
    if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        err = "can't replace " + path + " (open in another program?)";
        DeleteFileA(tmp.c_str());
        return false;
    }
#else
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        err = "can't replace " + path;
        std::remove(tmp.c_str());
        return false;
    }
#endif
    return true;
}

bool Save(const std::string& path, const Map& m, std::string& err) { return WriteTextAtomic(path, Write(m), err); }

// ---------------------------------------------------------------- editor shapes
namespace {
// a face with outward normal n through point p (integer-friendly points, like make_box.py)
Face MakeFace(Vec3 n, Vec3 p, const std::string& tex) {
    Face f;
    const Vec3 a = (n.x == 0 && n.y == 0) ? V(1, 0, 0) : V(-n.y, n.x, 0);
    const Vec3 b = Cross(a, n);
    f.p[0] = p, f.p[1] = p + a, f.p[2] = p + b;
    f.tex = tex;
    int ax = 0;
    for (int k = 1; k < 3; ++k)
        if (std::fabs(n[k]) > std::fabs(n[ax])) ax = k;
    const double U[3][3] = {{0, 1, 0}, {1, 0, 0}, {1, 0, 0}}, W[3][3] = {{0, 0, -1}, {0, 0, -1}, {0, -1, 0}};
    for (int k = 0; k < 3; ++k) f.ua[k] = U[ax][k], f.va[k] = W[ax][k];
    f.ua[3] = f.va[3] = 0;
    f.Plane();
    return f;
}
}  // namespace

Brush MakeBox(Vec3 lo, Vec3 hi, const std::string& tex, const std::string& top) {
    Brush b;
    b.faces = {MakeFace(V(-1, 0, 0), lo, tex), MakeFace(V(0, -1, 0), lo, tex), MakeFace(V(0, 0, -1), lo, tex),
               MakeFace(V(1, 0, 0), hi, tex),  MakeFace(V(0, 1, 0), hi, tex),  MakeFace(V(0, 0, 1), hi, top.empty() ? tex : top)};
    b.Build();
    return b;
}

Brush MakeRamp(Vec3 lo, Vec3 hi, int dir, const std::string& tex, const std::string& top) {
    const std::string tt = top.empty() ? tex : top;
    const double h = hi.z - lo.z;
    Brush b;
    b.faces.push_back(MakeFace(V(0, 0, -1), lo, tex));
    if (dir == 0 || dir == 1) {  // runs along x
        const double run = hi.x - lo.x;
        b.faces.push_back(MakeFace(V(0, -1, 0), lo, tex));
        b.faces.push_back(MakeFace(V(0, 1, 0), hi, tex));
        if (dir == 0) {  // tall at +x
            b.faces.push_back(MakeFace(V(1, 0, 0), hi, tex));
            b.faces.push_back(MakeFace(V(-h, 0, run), V(lo.x, lo.y, lo.z), tt));
        } else {
            b.faces.push_back(MakeFace(V(-1, 0, 0), lo, tex));
            b.faces.push_back(MakeFace(V(h, 0, run), V(hi.x, lo.y, lo.z), tt));
        }
    } else {
        const double run = hi.y - lo.y;
        b.faces.push_back(MakeFace(V(-1, 0, 0), lo, tex));
        b.faces.push_back(MakeFace(V(1, 0, 0), hi, tex));
        if (dir == 2) {
            b.faces.push_back(MakeFace(V(0, 1, 0), hi, tex));
            b.faces.push_back(MakeFace(V(0, -h, run), V(lo.x, lo.y, lo.z), tt));
        } else {
            b.faces.push_back(MakeFace(V(0, -1, 0), lo, tex));
            b.faces.push_back(MakeFace(V(0, h, run), V(lo.x, hi.y, lo.z), tt));
        }
    }
    b.Build();
    return b;
}

int Shape(const Brush& b, Vec3& lo, Vec3& hi) {
    if (!b.Bounds(lo, hi)) return -1;
    int axisFaces = 0, slope = -1, dirs = 0;
    for (const Face& f : b.faces) {
        const Vec3 n = f.n;
        const int nz = (std::fabs(n.x) > 1e-6) + (std::fabs(n.y) > 1e-6) + (std::fabs(n.z) > 1e-6);
        if (nz == 1) {
            ++axisFaces;
            for (int k = 0; k < 3; ++k)
                if (std::fabs(n[k]) > 0.5) dirs |= 1 << (k * 2 + (n[k] > 0 ? 0 : 1));
        } else if (nz == 2 && n.z > 1e-6 && (std::fabs(n.x) < 1e-6 || std::fabs(n.y) < 1e-6)) {
            if (slope >= 0) return -1;
            slope = std::fabs(n.x) > 1e-6 ? (n.x < 0 ? 0 : 1) : (n.y < 0 ? 2 : 3);  // rises towards -n
        } else {
            return -1;
        }
    }
    if (axisFaces == 6 && b.faces.size() == 6 && dirs == 63) return 0;
    if (slope >= 0 && axisFaces == 4 && b.faces.size() == 5) return slope + 1;
    return -1;
}

}  // namespace mapcore
