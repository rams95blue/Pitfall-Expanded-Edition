#include "compile.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <map>

#include "../qol/leveldata.h"
#include "materials.h"

namespace mapcore {

uint32_t Crc32Upper(const char* s) { return leveldata::Crc32Upper(s); }

namespace {

// ---------------------------------------------------------------- little writers
void P8(Bytes& o, uint8_t v) { o.push_back(v); }
void P16(Bytes& o, uint16_t v) { o.push_back(static_cast<uint8_t>(v)), o.push_back(static_cast<uint8_t>(v >> 8)); }
void P32(Bytes& o, uint32_t v) {
    for (int k = 0; k < 4; ++k) o.push_back(static_cast<uint8_t>(v >> (8 * k)));
}
void PF(Bytes& o, double v) {
    const float f = static_cast<float>(v);
    uint32_t u;
    std::memcpy(&u, &f, 4);
    P32(o, u);
}
uint32_t FBits(double v) {
    const float f = static_cast<float>(v);
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
float BitsF(uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// what a face is: 0 normal, 1 collision only, 2 dropped
int Kind(const std::string& texture) {
    const std::string t = Lower(texture);
    static const char* skip[] = {"sky", "skip", "hint", "trigger", "origin", "tools/toolsskybox", "tools/toolstrigger", "tools/toolsskip",
                                 "tools/toolshint", "common/sky", "common/skip", "common/hint", "common/trigger", "common/origin"};
    for (const char* s : skip)
        if (t.compare(0, std::strlen(s), s) == 0) return 2;
    static const char* nodraw[] = {"clip",          "playerclip",   "nodraw",     "tools/toolsclip", "tools/toolsplayerclip", "tools/toolsnodraw",
                                   "common/clip",   "common/nodraw", "common/caulk", "caulk"};
    for (const char* s : nodraw)
        if (t == s) return 1;
    const std::string base = t.substr(t.find_last_of('/') == std::string::npos ? 0 : t.find_last_of('/') + 1);
    if (base.find("clip") != std::string::npos) return 1;
    return 0;
}

constexpr uint32_t kClipShader = 0x1F0F3D51;  // "collision": collides, never drawn

const Material* MaterialNamed(const std::string& name) {
    const std::string k = Lower(name);
    for (const Material& m : kMaterials)
        if (k == m.name) return &m;
    const size_t s = k.find_last_of('/');
    if (s != std::string::npos)
        for (const Material& m : kMaterials)
            if (k.substr(s + 1) == m.name) return &m;
    return nullptr;
}

// ---------------------------------------------------------------- lights
struct Light {
    Vec3 pos, col;
    double radius;
};
struct Lighting {
    Vec3 ambient{0.35, 0.35, 0.35};
    bool hasSun = false;
    Vec3 sunDir, sunCol;
    std::vector<Light> lights;
};

std::vector<double> Nums(const char* s) {
    std::vector<double> v;
    if (!s) return v;
    const char* p = s;
    while (*p) {
        char* e = nullptr;
        const double d = std::strtod(p, &e);
        if (e == p) {
            ++p;
            continue;
        }
        v.push_back(d);
        p = e;
    }
    return v;
}

Lighting LightsOf(const Map& m, double scale) {
    Lighting L;
    const double r255 = 1 / 255.0;
    const double deg = 3.14159265358979323846 / 180.0;
    for (const Entity& e : m.ents) {
        const std::string cls = e.Class();
        if (cls == "worldspawn") {
            if (const char* a = e.Get("_ambient")) {
                const auto v = Nums(a);
                if (v.size() >= 3)
                    L.ambient = {v[0] / 255.0, v[1] / 255.0, v[2] / 255.0};
                else if (!v.empty())
                    L.ambient = {v[0] / 255.0, v[0] / 255.0, v[0] / 255.0};
            }
            if (const char* s = e.Get("_sunlight")) {
                const auto v = Nums(s);
                if (v.size() >= 2) {
                    const double pitch = v[0] * deg, yaw = v[1] * deg;
                    L.hasSun = true;
                    L.sunDir = Norm(V(std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)));
                    L.sunCol = v.size() >= 5 ? V(v[2] / 255.0, v[3] / 255.0, v[4] / 255.0) : V(1, 1, 1);
                }
            }
        } else if (cls.compare(0, 5, "light") == 0 && cls != "light_environment") {
            Vec3 o;
            e.Origin(o);
            o = o * scale;
            const char* s = e.Get("_light");
            if (!s) s = e.Get("light");
            auto v = Nums(s ? s : "255 255 255 300");
            Vec3 col;
            double inten;
            if (v.size() == 1) {
                col = V(1, 1, 1), inten = v[0];
            } else {
                while (v.size() < 3) v.push_back(255);
                col = V(v[0] * r255, v[1] * r255, v[2] * r255);
                col = V(v[0] / 255.0, v[1] / 255.0, v[2] / 255.0);
                inten = v.size() > 3 ? v[3] : 300;
            }
            L.lights.push_back({o, col, inten * scale});
        } else if (cls == "light_environment") {
            auto v = Nums(e.Get("_light", "255 255 255 200"));
            while (v.size() < 3) v.push_back(255);
            auto ang = Nums(e.Get("angles", "0 0 0"));
            while (ang.size() < 2) ang.push_back(0);
            const char* ps = e.Get("pitch");
            const double pitch = -(ps ? std::strtod(ps, nullptr) : ang[0]);
            const double yaw = ang[1] * deg, pr = pitch * deg;
            L.hasSun = true;
            L.sunDir = Norm(V(std::cos(pr) * std::cos(yaw), std::cos(pr) * std::sin(yaw), std::sin(pr)));
            L.sunCol = V(v[0] / 255.0, v[1] / 255.0, v[2] / 255.0);
            if (const char* a = e.Get("_ambient")) {
                const auto av = Nums(a);
                if (av.size() >= 3) L.ambient = {av[0] / 255.0, av[1] / 255.0, av[2] / 255.0};
            }
        }
    }
    const Entity* w = nullptr;
    for (const Entity& e : m.ents)
        if (e.Class() == "worldspawn") {
            w = &e;
            break;
        }
    const char* ns = w ? w->Get("_nosun") : nullptr;
    const bool nosun = ns && std::strcmp(ns, "0") != 0 && *ns;
    if (!L.hasSun && !nosun) {  // a default sky light from above
        L.hasSun = true;
        L.sunDir = Norm(V(0.4, 0.3, 1.0));
        L.sunCol = V(0.75, 0.72, 0.65);
    }
    return L;
}

std::array<uint8_t, 4> Shade(Vec3 p, Vec3 n, const Lighting& L) {
    double c[3] = {L.ambient.x, L.ambient.y, L.ambient.z};
    if (L.hasSun) {
        const double d = std::max(0.0, Dot(n, L.sunDir));
        for (int k = 0; k < 3; ++k) c[k] += L.sunCol[k] * d;
    }
    for (const Light& l : L.lights) {
        const Vec3 v = l.pos - p;
        const double dist = Length(v);
        if (dist >= l.radius || dist < 1e-6) continue;
        const double a = std::max(0.0, Dot(n, v * (1 / dist))) * (1 - dist / l.radius);
        for (int k = 0; k < 3; ++k) c[k] += l.col[k] * a;
    }
    std::array<uint8_t, 4> o{};
    for (int k = 0; k < 3; ++k) {
        const int v = static_cast<int>(c[k] * 255 / 2 + 0.5);  // int(): towards zero, like Python
        o[k] = static_cast<uint8_t>(std::max(0, std::min(255, v)));
    }
    o[3] = 255;
    return o;
}

// ---------------------------------------------------------------- model writer (model.py)
struct Vert {
    Vec3 pos;
    double u, v;
    std::array<uint8_t, 4> col;
    Vec3 n;
};
struct Prim {
    uint32_t shader;
    std::vector<Vert> verts;
    std::vector<std::vector<int>> polys;
    uint32_t flags = 0x2000002E;
};
struct Group {
    uint32_t node = 0xFFFFFFFF;
    std::vector<Prim> prims;
};

int PyRound(double x) { return static_cast<int>(std::nearbyint(x)); }  // round half to even

uint32_t PackNormal(Vec3 n) {
    const uint32_t x = static_cast<uint32_t>(std::max(-1023, std::min(1023, PyRound(n.x * 511)))) & 0x7FF;
    const uint32_t y = static_cast<uint32_t>(std::max(-1023, std::min(1023, PyRound(n.y * 511)))) & 0x7FF;
    const uint32_t z = static_cast<uint32_t>(std::max(-511, std::min(511, PyRound(n.z * 1023)))) & 0x3FF;
    return x | y << 11 | z << 22;
}

void EncodePoly(Bytes& o, const std::vector<int>& idx) {
    int mx = 0;
    for (int i : idx) mx = std::max(mx, i);
    if (mx < 0x10000) {
        o.push_back(0), o.push_back(0), o.push_back(static_cast<uint8_t>(idx.size() << 3 | 3));
        for (int i : idx) o.push_back(static_cast<uint8_t>(i >> 8)), o.push_back(static_cast<uint8_t>(i));
    } else {
        o.push_back(0), o.push_back(0), o.push_back(static_cast<uint8_t>(idx.size() << 3 | 5));
        for (int i : idx) o.push_back(static_cast<uint8_t>(i >> 16)), o.push_back(static_cast<uint8_t>(i >> 8)), o.push_back(static_cast<uint8_t>(i));
    }
}

bool BuildOctree(const std::vector<Vec3>& verts, const std::vector<std::vector<int>>& polys, Bytes& out, std::vector<uint32_t>& offs,
                 std::string& err) {
    const int maxPolys = 8, maxDepth = 8;
    Bytes blob;
    offs.clear();
    for (const auto& p : polys) {
        offs.push_back(static_cast<uint32_t>(blob.size()));
        EncodePoly(blob, p);
    }
    const size_t np = polys.size();
    std::vector<std::array<double, 3>> bmin(np), bmax(np);
    for (size_t i = 0; i < np; ++i) {
        for (int k = 0; k < 3; ++k) bmin[i][k] = bmax[i][k] = verts[polys[i][0]][k];
        for (int vi : polys[i])
            for (int k = 0; k < 3; ++k) bmin[i][k] = std::min(bmin[i][k], verts[vi][k]), bmax[i][k] = std::max(bmax[i][k], verts[vi][k]);
    }
    double lo[3], hi[3];
    for (int k = 0; k < 3; ++k) {
        lo[k] = bmin[0][k], hi[k] = bmax[0][k];
        for (size_t i = 1; i < np; ++i) lo[k] = std::min(lo[k], bmin[i][k]), hi[k] = std::max(hi[k], bmax[i][k]);
    }
    const double size = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]}) * 1.001 + 0.01;
    const double cube[6] = {lo[0], lo[1], lo[2], lo[0] + size, lo[1] + size, lo[2] + size};

    // child: -1 none, node index, or leaf (stored as -(2 + leaf id) while building)
    std::vector<std::array<long, 8>> nodes;
    std::vector<std::vector<int>> leafSets;
    std::function<long(const std::vector<int>&, std::array<double, 3>, std::array<double, 3>, int)> build =
        [&](const std::vector<int>& ids, std::array<double, 3> mn, std::array<double, 3> mx, int depth) -> long {
        if (ids.empty()) return -1;
        if (static_cast<int>(ids.size()) <= maxPolys || depth >= maxDepth) {
            leafSets.push_back(ids);
            return -2 - static_cast<long>(leafSets.size() - 1);
        }
        const long ni = static_cast<long>(nodes.size());
        nodes.push_back({});
        nodes[ni].fill(-1);
        std::array<double, 3> mid;
        for (int k = 0; k < 3; ++k) mid[k] = (mn[k] + mx[k]) / 2;
        for (int c = 0; c < 8; ++c) {
            std::array<double, 3> cmn = {c & 4 ? mid[0] : mn[0], c & 2 ? mid[1] : mn[1], c & 1 ? mid[2] : mn[2]};
            std::array<double, 3> cmx = {c & 4 ? mx[0] : mid[0], c & 2 ? mx[1] : mid[1], c & 1 ? mx[2] : mid[2]};
            std::vector<int> sub;
            for (int i : ids) {
                bool keep = true;
                for (int k = 0; k < 3 && keep; ++k) keep = bmin[i][k] <= cmx[k] + 1e-3 && bmax[i][k] >= cmn[k] - 1e-3;
                if (keep) sub.push_back(i);
            }
            const long ch = build(sub, cmn, cmx, sub.size() < ids.size() ? depth + 1 : maxDepth);
            nodes[ni][c] = ch;
        }
        return ni;
    };
    std::vector<int> all(np);
    for (size_t i = 0; i < np; ++i) all[i] = static_cast<int>(i);
    const long root = build(all, {cube[0], cube[1], cube[2]}, {cube[3], cube[4], cube[5]}, 0);
    if (root < 0) {  // the root must be a node
        nodes.push_back({});
        nodes.back().fill(-1);
        nodes.back()[0] = root;
    }
    // leaves numbered in the order they are met walking the nodes (as model.py patches them)
    std::vector<std::pair<uint32_t, uint32_t>> leaves;
    std::vector<uint32_t> leafList;
    std::vector<std::array<uint16_t, 8>> outNodes(nodes.size());
    const size_t nn = nodes.size();
    for (size_t i = 0; i < nn; ++i)
        for (int c = 0; c < 8; ++c) {
            const long ch = nodes[i][c];
            uint32_t v;
            if (ch == -1) {
                v = 0;
            } else if (ch >= 0) {
                v = static_cast<uint32_t>(ch);
            } else {
                const std::vector<int>& ids = leafSets[static_cast<size_t>(-2 - ch)];
                if (ids.size() == 1) {
                    leaves.push_back({offs[ids[0]], 1});
                } else {
                    leaves.push_back({static_cast<uint32_t>(leafList.size()), static_cast<uint32_t>(ids.size())});
                    for (int id : ids) leafList.push_back(offs[id]);
                }
                v = static_cast<uint32_t>(nn + leaves.size() - 1);
            }
            if (v > 0xFFFF) {
                err = "collision octree too big";
                return false;
            }
            outNodes[i][c] = static_cast<uint16_t>(v);
        }
    if (nn + leaves.size() > 0xFFFF) {
        err = "collision octree too big";
        return false;
    }
    P32(out, static_cast<uint32_t>(blob.size()));
    out.insert(out.end(), blob.begin(), blob.end());
    P32(out, static_cast<uint32_t>(leafList.size()));
    for (uint32_t v : leafList) P32(out, v);
    P32(out, static_cast<uint32_t>(nn));
    for (const auto& n : outNodes)
        for (uint16_t v : n) P16(out, v);
    P32(out, static_cast<uint32_t>(leaves.size()));
    for (const auto& l : leaves) P32(out, l.first), P32(out, l.second);
    for (double v : cube) PF(out, v);
    return true;
}

std::vector<int> StripFromPolys(const std::vector<std::vector<int>>& polys) {
    std::vector<int> s;
    for (const auto& p : polys) {
        std::vector<int> seq = {p[0]};
        size_t i = 1, j = p.size() - 1;
        bool front = true;
        while (i <= j) {
            if (front)
                seq.push_back(p[i++]);
            else
                seq.push_back(p[j--]);
            front = !front;
        }
        if (!s.empty()) {
            const int last = s.back();
            s.push_back(last);
            s.push_back(seq[0]);
            if (s.size() % 2) s.push_back(seq[0]);
        }
        s.insert(s.end(), seq.begin(), seq.end());
    }
    return s;
}

bool WriteModel(const char* name, const std::vector<Group>& groups, const std::vector<std::vector<int>>& colpolys,
                const std::vector<std::array<uint32_t, 3>>& surfaces, Bytes& out, std::string& err) {
    out.assign(6, 0);
    for (const char* p = name; *p; ++p) out.push_back(static_cast<uint8_t>(*p));
    out.push_back(0);
    P8(out, 0);
    PF(out, 1.0);
    P32(out, static_cast<uint32_t>(groups.size()));
    std::vector<Vec3> allpos;
    std::vector<std::array<uint32_t, 5>> vr;
    for (size_t gi = 0; gi < groups.size(); ++gi) {
        const Group& g = groups[gi];
        P32(out, g.node), P32(out, static_cast<uint32_t>(g.prims.size()));
        for (size_t pi = 0; pi < g.prims.size(); ++pi) {
            const Prim& p = g.prims[pi];
            if (p.verts.size() > 0xFFFF) {
                err = "more than 65535 vertices in one batch";
                return false;
            }
            P32(out, p.shader), P32(out, p.flags), P32(out, 1), P8(out, 0), P32(out, static_cast<uint32_t>(p.verts.size()));
            for (const Vert& v : p.verts) PF(out, v.pos.x), PF(out, v.pos.y), PF(out, v.pos.z), PF(out, 0.0);
            if (p.flags & 2)
                for (const Vert& v : p.verts) PF(out, v.u), PF(out, v.v);
            if (p.flags & 4)
                for (const Vert& v : p.verts) out.insert(out.end(), v.col.begin(), v.col.end());
            if (p.flags & 8)
                for (const Vert& v : p.verts) P32(out, PackNormal(v.n));
            std::vector<int> strip = StripFromPolys(p.polys);
            if (strip.empty()) strip = {0, 0, 0};
            P32(out, static_cast<uint32_t>(strip.size()));
            for (int i : strip) P16(out, static_cast<uint16_t>(i));
            P8(out, 6);
            vr.push_back({static_cast<uint32_t>(allpos.size() + p.verts.size() - 1), static_cast<uint32_t>(allpos.size()), 0,
                          static_cast<uint32_t>(gi), static_cast<uint32_t>(pi)});
            for (const Vert& v : p.verts) allpos.push_back(v.pos);
        }
    }
    if (allpos.empty()) {
        err = "nothing to draw";
        return false;
    }
    double lo[3], hi[3];
    for (int k = 0; k < 3; ++k) {
        lo[k] = hi[k] = allpos[0][k];
        for (const Vec3& p : allpos) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
    }
    const double c[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
    double r2 = 0;
    for (const Vec3& p : allpos) r2 = std::max(r2, (p.x - c[0]) * (p.x - c[0]) + (p.y - c[1]) * (p.y - c[1]) + (p.z - c[2]) * (p.z - c[2]));
    PF(out, c[0]), PF(out, c[1]), PF(out, c[2]), PF(out, std::pow(r2, 0.5));
    for (int t = 0; t < 2; ++t) {
        for (int k = 0; k < 3; ++k) PF(out, lo[k]);
        for (int k = 0; k < 3; ++k) PF(out, hi[k]);
    }
    P32(out, 0), P32(out, 0x2048113F), P32(out, 0);
    P32(out, static_cast<uint32_t>(vr.size()));
    for (const auto& e : vr)
        for (uint32_t v : e) P32(out, v);
    if (!colpolys.empty()) {
        P32(out, 1);
        P32(out, 1);
        P32(out, 0xF76B628F), P16(out, 0), P32(out, 0);
        P32(out, 0x8F3D3B32), P16(out, 0), P32(out, 1);
        Bytes body;
        std::vector<uint32_t> offs;
        if (!BuildOctree(allpos, colpolys, body, offs, err)) return false;
        out.insert(out.end(), body.begin(), body.end());
        P8(out, 0xB7), P32(out, 0);  // the end-of-storable mark the game checks (0x6EB03B)
        P32(out, static_cast<uint32_t>(surfaces.size()));
        for (const auto& s : surfaces) P32(out, offs[s[0]]), P32(out, offs[s[1]]), P32(out, s[2]);
        P32(out, 0x6F697369);
    } else {
        P32(out, 0);
    }
    return true;
}

// ---------------------------------------------------------------- level head (levelhead.py)
enum K { U8, U16, U32, REF, F32, VEC3, SPHERE, AABB, CSTR, VEC3LIST, REFLIST, U16X8LIST, REFLISTLIST, LIST0, SECTIONS };
struct FieldSpec {
    K kind;
    const char* name;
};
struct ClassSpec {
    uint32_t crc;
    const char* name;
    std::vector<FieldSpec> fields;
};
const std::vector<FieldSpec> kInstance = {{U32, "a"}, {U32, "b"}, {REF, "owner"}, {U32, "flags"}, {AABB, "box"}, {U32, "c"}, {U32, "d"}};
std::vector<FieldSpec> Cat(std::vector<FieldSpec> a, const std::vector<FieldSpec>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
const std::vector<ClassSpec>& Specs() {
    static const std::vector<FieldSpec> light =
        Cat(kInstance, {{U8, "l0"}, {U8, "l1"}, {U8, "l2"}, {F32, "intensity"}, {VEC3, "colour"}, {REF, "lref"}});
    static const std::vector<FieldSpec> sub = Cat(kInstance, {{U32, "model"}, {U32, "group"}, {SPHERE, "sphere"}, {U32, "e"}, {U32, "f"}});
    static const std::vector<ClassSpec> s = {
        {0x751BEF95, "EBoundTreeNode", {{AABB, "box"}, {REF, "parent"}, {REF, "a"}, {REF, "b"}}},
        {0x6091680A, "EIStaticSubModel", sub},
        {0xBDADC915, "EIStaticSubModelShader", sub},
        {0xA2ADD402, "EIBezierSpline", Cat(kInstance, {{U32, "s0"}, {U32, "s1"}, {VEC3LIST, "points"}})},
        {0xACB9AEC9, "EIPointLight", Cat(light, {{VEC3, "pos"}, {F32, "inner"}, {F32, "outer"}, {U8, "p0"}})},
        {0xC80C333D, "EISpotLight", Cat(light, {{VEC3, "pos"}, {VEC3, "dir"}, {F32, "f0"}, {F32, "f1"}, {F32, "f2"}, {F32, "f3"}, {U8, "p0"}})},
        {0xCFBBD427, "EIAmbLight", light},
        {0x70C2FCCB, "EIDirLight", Cat(light, {{VEC3, "dir"}})},
        {0x88F000E5, "ELightOctreeSmall", {{U16X8LIST, "nodes"}, {REFLISTLIST, "leaves"}, {AABB, "box"}}},
        {0x57103856, "ERLevel", {{CSTR, "name"}, {LIST0, "list0"}, {REFLIST, "lights"}, {SECTIONS, "sections"}, {REF, "lightOctree"}}},
    };
    return s;
}
const ClassSpec* SpecOf(uint32_t crc) {
    for (const ClassSpec& c : Specs())
        if (c.crc == crc) return &c;
    return nullptr;
}
const ClassSpec* SpecNamed(const char* n) {
    for (const ClassSpec& c : Specs())
        if (!std::strcmp(c.name, n)) return &c;
    return nullptr;
}

struct Fld {
    std::vector<uint32_t> v;               // scalars, vectors (float bits), lists
    std::vector<std::vector<uint32_t>> vv;  // reflistlist; sections: {a, b, nc, c.., nd, d..}
    std::string s;
};
struct Obj {
    const ClassSpec* spec;
    std::vector<Fld> f;
    uint8_t pad = 0;
    int idx(const char* name) const {
        for (size_t i = 0; i < spec->fields.size(); ++i)
            if (!std::strcmp(spec->fields[i].name, name)) return static_cast<int>(i);
        return -1;
    }
    Fld* get(const char* name) {
        const int i = idx(name);
        return i < 0 ? nullptr : &f[static_cast<size_t>(i)];
    }
};

struct Rd {
    const uint8_t* d;
    size_t n, p = 0;
    bool ok = true;
    uint32_t u(int w) {
        if (p + static_cast<size_t>(w) > n) {
            ok = false;
            return 0;
        }
        uint32_t v = 0;
        for (int k = 0; k < w; ++k) v |= static_cast<uint32_t>(d[p + static_cast<size_t>(k)]) << (8 * k);
        p += static_cast<size_t>(w);
        return v;
    }
};

bool ReadField(Rd& r, K k, Fld& f) {
    switch (k) {
        case U8: f.v = {r.u(1)}; break;
        case U16: f.v = {r.u(2)}; break;
        case U32:
        case REF:
        case F32: f.v = {r.u(4)}; break;
        case VEC3:
        case SPHERE:
        case AABB: {
            const int c = k == VEC3 ? 3 : k == SPHERE ? 4 : 6;
            for (int i = 0; i < c; ++i) f.v.push_back(r.u(4));
            break;
        }
        case CSTR: {
            size_t e = r.p;
            while (e < r.n && r.d[e]) ++e;
            if (e >= r.n) return false;
            f.s.assign(reinterpret_cast<const char*>(r.d + r.p), e - r.p);
            r.p = e + 1;
            break;
        }
        case VEC3LIST:
        case REFLIST:
        case U16X8LIST: {
            const uint32_t n = r.u(4);
            if (n > 1000000) return false;
            if (k == U16X8LIST)
                for (uint32_t i = 0; i < n * 8; ++i) f.v.push_back(r.u(2));
            else
                for (uint32_t i = 0; i < n * (k == VEC3LIST ? 3 : 1); ++i) f.v.push_back(r.u(4));
            f.vv = {{n}};  // the count (U16X8LIST / VEC3LIST)
            break;
        }
        case REFLISTLIST: {
            const uint32_t n = r.u(4);
            if (n > 1000000) return false;
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t m = r.u(4);
                if (m > 1000000) return false;
                std::vector<uint32_t> l;
                for (uint32_t j = 0; j < m; ++j) l.push_back(r.u(4));
                f.vv.push_back(l);
            }
            break;
        }
        case LIST0:
            if (r.u(4) != 0) return false;  // entries not decoded (none in the shipped levels)
            break;
        case SECTIONS: {
            const uint32_t n = r.u(4);
            if (n > 1000) return false;
            for (uint32_t i = 0; i < n; ++i) {
                std::vector<uint32_t> s = {r.u(4), r.u(4)};
                for (int t = 0; t < 2; ++t) {
                    const uint32_t m = r.u(4);
                    if (m > 1000000) return false;
                    s.push_back(m);
                    for (uint32_t j = 0; j < m; ++j) s.push_back(r.u(4));
                }
                f.vv.push_back(s);
            }
            break;
        }
    }
    return r.ok;
}

void WriteField(Bytes& o, K k, const Fld& f) {
    switch (k) {
        case U8: P8(o, static_cast<uint8_t>(f.v[0])); break;
        case U16: P16(o, static_cast<uint16_t>(f.v[0])); break;
        case U32:
        case REF:
        case F32: P32(o, f.v[0]); break;
        case VEC3:
        case SPHERE:
        case AABB:
            for (uint32_t v : f.v) P32(o, v);
            break;
        case CSTR:
            o.insert(o.end(), f.s.begin(), f.s.end());
            o.push_back(0);
            break;
        case VEC3LIST: P32(o, static_cast<uint32_t>(f.v.size() / 3)); for (uint32_t v : f.v) P32(o, v); break;
        case REFLIST: P32(o, static_cast<uint32_t>(f.v.size())); for (uint32_t v : f.v) P32(o, v); break;
        case U16X8LIST: P32(o, static_cast<uint32_t>(f.v.size() / 8)); for (uint32_t v : f.v) P16(o, static_cast<uint16_t>(v)); break;
        case REFLISTLIST:
            P32(o, static_cast<uint32_t>(f.vv.size()));
            for (const auto& l : f.vv) {
                P32(o, static_cast<uint32_t>(l.size()));
                for (uint32_t v : l) P32(o, v);
            }
            break;
        case LIST0: P32(o, 0); break;
        case SECTIONS:
            P32(o, static_cast<uint32_t>(f.vv.size()));
            for (const auto& s : f.vv)
                for (uint32_t v : s) P32(o, v);
            break;
    }
}

struct Head {
    uint32_t header = 0;
    std::vector<std::array<uint32_t, 3>> groups;  // crc, version, count
    std::vector<Obj> objs;
    uint32_t root = 0;
    Bytes rest;
    bool Parse(const Bytes& d, std::string& err) {
        Rd r{d.data(), d.size()};
        header = r.u(4);
        const uint32_t n = r.u(4);
        std::vector<const ClassSpec*> classes;
        while (classes.size() < n && r.ok) {
            const uint32_t crc = r.u(4), ver = r.u(2), cnt = r.u(4);
            groups.push_back({crc, ver, cnt});
            const ClassSpec* s = SpecOf(crc);
            for (uint32_t i = 0; i < cnt; ++i) classes.push_back(s);
            if (cnt > 100000) break;
        }
        for (const ClassSpec* s : classes) {
            if (!s) {
                err = "level template: a class without a known layout";
                return false;
            }
            Obj o;
            o.spec = s;
            for (const FieldSpec& fs : s->fields) {
                Fld f;
                if (!ReadField(r, fs.kind, f)) {
                    err = std::string("level template: can't read ") + s->name;
                    return false;
                }
                o.f.push_back(std::move(f));
            }
            o.pad = static_cast<uint8_t>(r.u(1));
            objs.push_back(std::move(o));
        }
        root = r.u(4);
        if (!r.ok) {
            err = "level template: truncated";
            return false;
        }
        rest.assign(d.begin() + static_cast<long>(r.p), d.end());
        return rest.size() >= 4;
    }
    Bytes Build() const {
        Bytes o;
        P32(o, header);
        P32(o, static_cast<uint32_t>(objs.size()));
        for (const auto& g : groups) P32(o, g[0]), P16(o, static_cast<uint16_t>(g[1])), P32(o, g[2]);
        for (const Obj& ob : objs) {
            for (size_t i = 0; i < ob.spec->fields.size(); ++i) WriteField(o, ob.spec->fields[i].kind, ob.f[i]);
            P8(o, ob.pad);
        }
        P32(o, root);
        uint32_t n;
        std::memcpy(&n, rest.data(), 4);
        const uint32_t total = static_cast<uint32_t>(o.size()) + n;
        std::memcpy(o.data(), &total, 4);
        o.insert(o.end(), rest.begin(), rest.end());
        return o;
    }
};

// bound tree (level.py build_tree): binary, median split along the longest axis
struct TNode {
    bool leaf;
    int kind = 0, key = 0;  // leaf: kind 0 sub-model, 1 kept instance
    std::array<double, 6> box;
    int l = -1, r = -1;  // children (indices into the tree vector)
};
std::array<double, 6> Union(const std::array<double, 6>& a, const std::array<double, 6>& b) {
    return {std::min(a[0], b[0]), std::min(a[1], b[1]), std::min(a[2], b[2]), std::max(a[3], b[3]), std::max(a[4], b[4]), std::max(a[5], b[5])};
}
struct Item {
    int kind, key;
    std::array<double, 6> box;
};
int BuildTree(std::vector<Item> items, std::vector<TNode>& t) {
    if (items.size() == 1) {
        TNode n;
        n.leaf = true, n.kind = items[0].kind, n.key = items[0].key, n.box = items[0].box;
        t.push_back(n);
        return static_cast<int>(t.size() - 1);
    }
    std::array<double, 6> box = items[0].box;
    for (size_t i = 1; i < items.size(); ++i) box = Union(box, items[i].box);
    int axis = 0;
    for (int k = 1; k < 3; ++k)
        if (box[3 + k] - box[k] > box[3 + axis] - box[axis]) axis = k;
    std::stable_sort(items.begin(), items.end(), [axis](const Item& a, const Item& b) {
        return a.box[axis] + a.box[3 + axis] < b.box[axis] + b.box[3 + axis];
    });
    const size_t mid = items.size() / 2;
    const int l = BuildTree(std::vector<Item>(items.begin(), items.begin() + static_cast<long>(mid)), t);
    const int r = BuildTree(std::vector<Item>(items.begin() + static_cast<long>(mid), items.end()), t);
    TNode n;
    n.leaf = false, n.box = box, n.l = l, n.r = r;
    t.push_back(n);
    return static_cast<int>(t.size() - 1);
}

std::array<double, 6> BoxOf(const Fld& f) {
    std::array<double, 6> b;
    for (int k = 0; k < 6; ++k) b[static_cast<size_t>(k)] = BitsF(f.v[static_cast<size_t>(k)]);
    return b;
}

}  // namespace

uint32_t ShaderOf(const std::string& tex, uint32_t def, bool* known) {
    if (known) *known = true;
    if (const Material* m = MaterialNamed(tex)) return m->hash;
    std::string base = Lower(tex);
    if (base.find_last_of('/') != std::string::npos) base = base.substr(base.find_last_of('/') + 1);
    if (base.compare(0, 5, "ptle_") == 0) base = base.substr(5);
    if (base.size() == 8 && base.find_first_not_of("0123456789abcdef") == std::string::npos)
        return static_cast<uint32_t>(std::strtoul(base.c_str(), nullptr, 16));
    if (known) *known = false;
    return def;
}

bool CompileModel(const Map& src, const char* name, const Options& o, Model& out, std::string& err) {
    FpuDouble fpu;  // (see mapfile.h)
    Map m = src;
    // put the player start where the level spawns Harry: move the whole map
    const Entity* start = nullptr;
    for (const Entity& e : m.ents)
        if (e.Class() == "info_player_start" || e.Class() == "info_player_deathmatch") {
            start = &e;
            break;
        }
    if (start) {
        Vec3 so;
        start->Origin(so);
        so.z -= 24;  // the player start is the middle of a Quake player box: feet 24 below
        const Vec3 d = V(o.spawn[0] / o.scale - so.x, o.spawn[1] / o.scale - so.y, o.spawn[2] / o.scale - so.z);
        for (Entity& e : m.ents) {
            for (Brush& b : e.brushes)
                for (Face& f : b.faces) {
                    for (Vec3& p : f.poly) p = p + d;
                    const double fx = f.sx ? f.sx : 1, fy = f.sy ? f.sy : 1;
                    f.ua[3] -= Dot(d, V(f.ua[0] / fx, f.ua[1] / fx, f.ua[2] / fx));
                    f.va[3] -= Dot(d, V(f.va[0] / fy, f.va[1] / fy, f.va[2] / fy));
                }
            Vec3 oo;
            if (e.Origin(oo)) {
                char b[96];
                std::snprintf(b, sizeof(b), "%g %g %g", oo.x + d.x, oo.y + d.y, oo.z + d.z);
                e.Set("origin", b);
            }
        }
    }
    const double scale = o.scale, chunk = o.chunk * o.scale;
    const Lighting L = LightsOf(m, scale);
    // (cell) -> shader -> prim
    std::map<std::array<long, 3>, std::map<uint32_t, Prim>> prims;
    std::vector<std::vector<Vec3>> hidden;
    std::vector<std::pair<uint32_t, std::vector<Vec3>>> colfaces;
    out = Model{};
    for (const Entity& e : m.ents) {
        const std::string cls = e.Class();
        if (cls != "worldspawn" && cls != "func_group" && cls != "func_detail" && cls != "func_detail_illusionary" && cls != "func_wall") continue;
        for (const Brush& b : e.brushes) {
            ++out.brushes;
            for (const Face& f : b.faces) {
                const int k = Kind(f.tex);
                if (k == 2) continue;
                std::vector<Vec3> pts;
                for (const Vec3& p : f.poly) pts.push_back(p * scale);
                if (k == 1) {
                    const Material* mat = MaterialNamed(f.tex);
                    colfaces.push_back({mat && Lower(f.tex) == mat->name ? mat->hash : kClipShader, pts});
                    hidden.push_back(pts);
                    continue;
                }
                const uint32_t shader = ShaderOf(f.tex, o.defaultShader);
                const double tw = 256, th = 256;
                ++out.faces;
                Vec3 sum;
                for (const Vec3& p : pts) sum = sum + p;
                std::array<long, 3> cell;
                for (int c = 0; c < 3; ++c) cell[static_cast<size_t>(c)] = static_cast<long>(std::floor(sum[c] / pts.size() / chunk));
                Prim& pr = prims[cell][shader];
                pr.shader = shader;
                const int base = static_cast<int>(pr.verts.size());
                std::vector<int> poly;
                for (size_t i = 0; i < pts.size(); ++i) {
                    Vert v;
                    v.pos = pts[i];
                    f.Uv(f.poly[i], tw, th, v.u, v.v);
                    v.col = Shade(pts[i], f.n, L);
                    v.n = f.n;
                    pr.verts.push_back(v);
                    poly.push_back(base + static_cast<int>(i));
                }
                pr.polys.push_back(poly);
                colfaces.push_back({shader, pts});
            }
        }
    }
    if (prims.empty()) {
        err = "no world brushes to draw";
        return false;
    }
    std::vector<Group> groups;
    for (auto& cell : prims) {
        Group g;
        for (auto& sp : cell.second) {
            Prim& p = sp.second;
            for (size_t k = 0; k < p.polys.size(); k += 4000) {  // a batch holds at most 65535 vertices
                const size_t e = std::min(p.polys.size(), k + 4000);
                std::map<int, int> remap;
                for (size_t q = k; q < e; ++q)
                    for (int i : p.polys[q]) remap[i] = 0;
                Prim np;
                np.shader = p.shader;
                int j = 0;
                for (auto& r : remap) {
                    r.second = j++;
                    np.verts.push_back(p.verts[static_cast<size_t>(r.first)]);
                }
                for (size_t q = k; q < e; ++q) {
                    std::vector<int> pl;
                    for (int i : p.polys[q]) pl.push_back(remap[i]);
                    np.polys.push_back(pl);
                }
                g.prims.push_back(std::move(np));
            }
        }
        groups.push_back(std::move(g));
    }
    if (!hidden.empty()) {
        Prim p;
        p.shader = kClipShader;
        for (const auto& pts : hidden)
            for (const Vec3& q : pts) {
                Vert v{};
                v.pos = q;
                v.n = V(0, 0, 1);
                v.col = {0, 0, 0, 0};
                p.verts.push_back(v);
            }
        groups.back().prims.push_back(std::move(p));  // drawn as one degenerate triangle
    }
    // collision: global vertex numbering follows the prims; find each face's vertices again
    // exact positions as keys (doubles): use a map on the raw values
    std::map<std::array<double, 3>, int> exact;
    int base = 0;
    for (const Group& g : groups)
        for (const Prim& p : g.prims) {
            for (size_t i = 0; i < p.verts.size(); ++i) exact.emplace(std::array<double, 3>{p.verts[i].pos.x, p.verts[i].pos.y, p.verts[i].pos.z}, base + static_cast<int>(i));
            base += static_cast<int>(p.verts.size());
        }
    std::stable_sort(colfaces.begin(), colfaces.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::vector<int>> polys;
    std::vector<std::array<uint32_t, 3>> surfaces;  // last, first, shader
    for (const auto& cf : colfaces) {
        std::vector<int> ids;
        for (const Vec3& p : cf.second) ids.push_back(exact.at(std::array<double, 3>{p.x, p.y, p.z}));
        const size_t first = polys.size();
        size_t i = 1;
        while (i + 1 < ids.size()) {
            if (i + 2 < ids.size()) {
                polys.push_back({ids[0], ids[i], ids[i + 1], ids[i + 2]});
                i += 2;
            } else {
                polys.push_back({ids[0], ids[i], ids[i + 1]});
                i += 1;
            }
        }
        if (!surfaces.empty() && surfaces.back()[2] == cf.first && surfaces.back()[0] == first - 1)
            surfaces.back()[0] = static_cast<uint32_t>(polys.size() - 1);
        else if (polys.size() > first)
            surfaces.push_back({static_cast<uint32_t>(polys.size() - 1), static_cast<uint32_t>(first), cf.first});
    }
    if (!WriteModel(name, groups, polys, surfaces, out.blob, err)) return false;
    out.polys = static_cast<int>(polys.size());
    for (const Group& g : groups) {
        GroupBounds b;
        double lo[3], hi[3];
        bool any = false;
        for (const Prim& p : g.prims)
            for (const Vert& v : p.verts) {
                for (int k = 0; k < 3; ++k) {
                    if (!any) lo[k] = hi[k] = v.pos[k];
                    lo[k] = std::min(lo[k], v.pos[k]), hi[k] = std::max(hi[k], v.pos[k]);
                }
                any = true;
            }
        double c[3], r = 0;
        for (int k = 0; k < 3; ++k) c[k] = (lo[k] + hi[k]) / 2;
        for (const Prim& p : g.prims)
            for (const Vert& v : p.verts)
                r = std::max(r, std::sqrt((v.pos.x - c[0]) * (v.pos.x - c[0]) + (v.pos.y - c[1]) * (v.pos.y - c[1]) + (v.pos.z - c[2]) * (v.pos.z - c[2])));
        for (int k = 0; k < 3; ++k) b.box[k] = lo[k], b.box[3 + k] = hi[k], b.sphere[k] = c[k];
        b.sphere[3] = r;
        out.groups.push_back(b);
    }
    return true;
}

bool BuildLevel(const Bytes& tmpl, uint32_t modelHash, const char* name, const std::vector<GroupBounds>& bounds, Bytes& out, std::string& err) {
    FpuDouble fpu;  // (see mapfile.h)
    Head h;
    if (!h.Parse(tmpl, err)) return false;
    std::vector<Obj>& old = h.objs;
    auto is = [](const Obj& o, const char* n) { return !std::strcmp(o.spec->name, n); };
    std::vector<size_t> keep;  // indices into old
    int erl = -1, subT = -1;
    for (size_t i = 0; i < old.size(); ++i) {
        if (is(old[i], "ERLevel") && erl < 0) erl = static_cast<int>(i);
        if (is(old[i], "EIStaticSubModel") && subT < 0) subT = static_cast<int>(i);
        if (!is(old[i], "EBoundTreeNode") && !is(old[i], "EIStaticSubModel") && !is(old[i], "EIStaticSubModelShader") && !is(old[i], "ERLevel"))
            keep.push_back(i);
    }
    if (erl < 0 || subT < 0) {
        err = "level template: no ERLevel / static sub-model";
        return false;
    }
    std::vector<char> inTree(old.size() + 2, 0);
    for (Obj& o : old)
        if (is(o, "EBoundTreeNode")) {
            const uint32_t a = o.get("a")->v[0], b = o.get("b")->v[0];
            if (a < inTree.size()) inTree[a] = 1;
            if (b < inTree.size()) inTree[b] = 1;
        }
    std::vector<Item> items;
    for (size_t i = 0; i < bounds.size(); ++i) {
        Item it{0, static_cast<int>(i), {}};
        for (int k = 0; k < 6; ++k) it.box[static_cast<size_t>(k)] = bounds[i].box[k];
        items.push_back(it);
    }
    for (size_t k = 0; k < keep.size(); ++k)
        if (inTree[keep[k] + 1]) items.push_back({1, static_cast<int>(k), BoxOf(*old[keep[k]].get("box"))});
    std::vector<TNode> t;
    int rootT = BuildTree(items, t);
    if (t[static_cast<size_t>(rootT)].leaf) {  // one group: a root node with the same sub-model on both sides
        TNode n;
        n.leaf = false, n.box = t[static_cast<size_t>(rootT)].box, n.l = n.r = rootT;
        t.push_back(n);
        rootT = static_cast<int>(t.size() - 1);
    }
    // nodes in walk order (parent before children, left subtree first)
    struct N {
        std::array<double, 6> box;
        int parent;
        int ca[2][2];  // per side: kind (0 node, 1 sub, 2 kept), index
    };
    std::vector<N> nodes;
    std::function<int(int, int)> walk = [&](int ti, int parent) -> int {
        const int i = static_cast<int>(nodes.size());
        nodes.push_back({t[static_cast<size_t>(ti)].box, parent, {{0, 0}, {0, 0}}});
        const int ch[2] = {t[static_cast<size_t>(ti)].l, t[static_cast<size_t>(ti)].r};
        for (int s = 0; s < 2; ++s) {
            const TNode& c = t[static_cast<size_t>(ch[s])];
            if (c.leaf) {
                nodes[static_cast<size_t>(i)].ca[s][0] = c.kind == 0 ? 1 : 2;
                nodes[static_cast<size_t>(i)].ca[s][1] = c.key;
            } else {
                const int w = walk(ch[s], i);
                nodes[static_cast<size_t>(i)].ca[s][0] = 0;
                nodes[static_cast<size_t>(i)].ca[s][1] = w;
            }
        }
        return i;
    };
    walk(rootT, -1);
    const uint32_t nn = static_cast<uint32_t>(nodes.size()), ns = static_cast<uint32_t>(bounds.size());
    const uint32_t lvlRef = nn + 1, keptStart = nn + 2 + ns;
    std::map<uint32_t, uint32_t> remap;
    for (size_t k = 0; k < keep.size(); ++k) remap[static_cast<uint32_t>(keep[k] + 1)] = keptStart + static_cast<uint32_t>(k);
    remap[static_cast<uint32_t>(erl + 1)] = lvlRef;
    auto ref = [&](uint32_t v) -> uint32_t {
        if (!v) return 0;
        auto it = remap.find(v);
        return it == remap.end() ? 0 : it->second;
    };
    auto child = [&](const int c[2]) -> uint32_t {
        return c[0] == 0 ? static_cast<uint32_t>(c[1] + 1) : c[0] == 1 ? nn + 2 + static_cast<uint32_t>(c[1]) : keptStart + static_cast<uint32_t>(c[1]);
    };
    std::vector<Obj> objs;
    const ClassSpec* btn = SpecNamed("EBoundTreeNode");
    for (const N& n : nodes) {
        Obj o;
        o.spec = btn;
        o.f.resize(4);
        for (double v : n.box) o.f[0].v.push_back(FBits(v));
        o.f[1].v = {n.parent >= 0 ? static_cast<uint32_t>(n.parent + 1) : 0};
        o.f[2].v = {child(n.ca[0])};
        o.f[3].v = {child(n.ca[1])};
        objs.push_back(o);
    }
    {
        Obj lf = old[static_cast<size_t>(erl)];
        lf.get("name")->s = name;
        Fld* lights = lf.get("lights");
        for (uint32_t& v : lights->v) v = ref(v);
        lf.get("sections")->vv = {{1, 0, 0, 0}};
        Fld* lo = lf.get("lightOctree");
        lo->v[0] = ref(lo->v[0]);
        objs.push_back(lf);
    }
    for (size_t i = 0; i < bounds.size(); ++i) {
        Obj o = old[static_cast<size_t>(subT)];
        o.get("owner")->v = {lvlRef};
        o.get("box")->v.clear();
        for (int k = 0; k < 6; ++k) o.get("box")->v.push_back(FBits(bounds[i].box[k]));
        o.get("model")->v = {modelHash};
        o.get("group")->v = {static_cast<uint32_t>(i)};
        o.get("sphere")->v.clear();
        for (int k = 0; k < 4; ++k) o.get("sphere")->v.push_back(FBits(bounds[i].sphere[k]));
        o.get("e")->v = {0xFFFFFFFF};
        o.get("f")->v = {0xFFFFFFFF};
        o.pad = 0;
        objs.push_back(o);
    }
    for (size_t k : keep) {
        Obj o = old[k];
        if (Fld* f = o.get("owner")) f->v[0] = ref(f->v[0]);
        if (Fld* f = o.get("lref")) f->v[0] = ref(f->v[0]);
        if (!std::strncmp(o.spec->name, "ELightOctree", 12))
            if (Fld* f = o.get("leaves"))
                for (auto& leaf : f->vv)
                    for (uint32_t& v : leaf) v = ref(v);
        objs.push_back(o);
    }
    // class groups: the template's list with the new counts
    std::map<std::string, uint32_t> count;
    for (const Obj& o : objs) ++count[o.spec->name];
    std::vector<std::array<uint32_t, 3>> groups;
    for (const auto& g : h.groups) {
        const ClassSpec* s = SpecOf(g[0]);
        uint32_t c = 0;
        if (s) {
            auto it = count.find(s->name);
            if (it != count.end()) {
                c = it->second;
                count.erase(it);
            }
        }
        groups.push_back({g[0], g[1], c});
    }
    for (const auto& c : count) groups.push_back({SpecNamed(c.first.c_str())->crc, 0, c.second});
    std::vector<std::string> order;
    for (const auto& g : groups) order.push_back(SpecOf(g[0]) ? SpecOf(g[0])->name : "");
    auto pos = [&](const Obj& o) { return std::find(order.begin(), order.end(), std::string(o.spec->name)) - order.begin(); };
    std::vector<std::string> before;
    for (const Obj& o : objs) before.push_back(o.spec->name);
    std::stable_sort(objs.begin(), objs.end(), [&](const Obj& a, const Obj& b) { return pos(a) < pos(b); });
    for (size_t i = 0; i < objs.size(); ++i)
        if (before[i] != objs[i].spec->name) {
            err = "level template: unexpected object order";
            return false;
        }
    h.groups = groups;
    h.objs = std::move(objs);
    h.root = lvlRef - 1;
    out = h.Build();
    return true;
}

std::vector<Water> WatersOf(const Map& m, const Options& o) {
    FpuDouble fpu;
    std::vector<Water> out;
    // the same move as CompileModel: the start point's feet onto the spawn
    Vec3 d = V(0, 0, 0);
    for (const Entity& e : m.ents)
        if (e.Class() == "info_player_start" || e.Class() == "info_player_deathmatch") {
            Vec3 so;
            e.Origin(so);
            so.z -= 24;
            d = V(o.spawn[0] / o.scale - so.x, o.spawn[1] / o.scale - so.y, o.spawn[2] / o.scale - so.z);
            break;
        }
    int n = 0;
    for (const Entity& e : m.ents) {
        if (e.Class() != "func_water" || e.brushes.empty()) continue;
        Vec3 lo = V(1e30, 1e30, 1e30), hi = V(-1e30, -1e30, -1e30);
        for (const Brush& b : e.brushes)
            for (const Face& f : b.faces)
                for (const Vec3& p : f.poly)
                    for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
        if (hi.x <= lo.x || hi.y <= lo.y || hi.z <= lo.z) continue;
        lo = lo + d, hi = hi + d;
        Water w;
        w.size[0] = static_cast<float>((hi.x - lo.x) * o.scale);
        w.size[1] = static_cast<float>((hi.y - lo.y) * o.scale);
        w.size[2] = static_cast<float>((hi.z - lo.z) * o.scale);
        w.pos[0] = static_cast<float>((lo.x + hi.x) * 0.5 * o.scale);
        w.pos[1] = static_cast<float>((lo.y + hi.y) * 0.5 * o.scale);
        w.pos[2] = static_cast<float>(hi.z * o.scale);
        const char* t = e.Get("type");
        w.type = t && *t ? std::max(0, std::min(9, std::atoi(t))) : 6;
        char nm[32];
        std::snprintf(nm, sizeof(nm), "mapwater%02d", ++n);
        w.name = nm;
        out.push_back(w);
    }
    return out;
}

bool WaterRecord(const Bytes& donor, const Water& w, Bytes& out) {
    if (donor.size() != 102) return false;
    out = donor;
    const uint32_t h = Crc32Upper(w.name.c_str());
    std::memcpy(&out[0], &h, 4);
    std::memcpy(&out[4], w.size, 12);
    std::memcpy(&out[16], w.pos, 12);
    out[45] = static_cast<uint8_t>(w.type);
    return true;
}

bool CompileLevel(const Map& m, const char* name, const Bytes& tmpl, bool keepInstances, const Options& o, Bytes& model, Bytes& level,
                  std::string& log, std::string& err) {
    FpuDouble fpu;  // (see mapfile.h)
    Model md;
    if (!CompileModel(m, name, o, md, err)) return false;
    const uint32_t h = Crc32Upper(name);
    Bytes lv;
    if (!BuildLevel(tmpl, h, name, md.groups, lv, err)) return false;
    if (!keepInstances) {
        leveldata::LevelFile f;
        if (!f.Parse(lv.data(), lv.size())) {
            err = "level: game instances not readable";
            return false;
        }
        f.groups.clear();
        lv = f.Build();
    }
    model = std::move(md.blob);
    level = std::move(lv);
    char b[160];
    std::snprintf(b, sizeof(b), "%s: %d brushes, %d faces, %zu groups, %d collision polygons, model %zu bytes, level %zu bytes", name, md.brushes,
                  md.faces, md.groups.size(), md.polys, model.size(), level.size());
    log = b;
    return true;
}

}  // namespace mapcore
