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
#include <set>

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
                 std::string& err, int maxPolys = 8, int maxDepth = 8, size_t* maxLeaf = nullptr) {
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
    if (maxLeaf) {
        *maxLeaf = 0;
        for (const auto& l : leafSets) *maxLeaf = std::max(*maxLeaf, l.size());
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
    if (start && !o.inPlace) {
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
                if (o.primFlags) np.flags = o.primFlags;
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

// the move CompileModel makes (the start point's feet onto the spawn), editor units; none in place
Vec3 MapShift(const Map& m, const Options& o) {
    if (o.inPlace) return V(0, 0, 0);
    for (const Entity& e : m.ents)
        if (e.Class() == "info_player_start" || e.Class() == "info_player_deathmatch") {
            Vec3 so;
            e.Origin(so);
            so.z -= 24;
            return V(o.spawn[0] / o.scale - so.x, o.spawn[1] / o.scale - so.y, o.spawn[2] / o.scale - so.z);
        }
    return V(0, 0, 0);
}

std::vector<Water> WatersOf(const Map& m, const Options& o) {
    FpuDouble fpu;
    std::vector<Water> out;
    const Vec3 d = MapShift(m, o);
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



// ---------------------------------------------------------------- exits, arrival points, templates
void ExitsOf(const Map& m, const Options& o, std::vector<Exit>& exits, std::vector<Spawn>& spawns) {
    FpuDouble fpu;
    exits.clear(), spawns.clear();
    const Vec3 d = MapShift(m, o);
    for (const Entity& e : m.ents) {
        const std::string c = e.Class();
        if (c == "trigger_changelevel" && !e.brushes.empty()) {
            const char* to = e.Get("map");
            if (!to || !*to) continue;
            Vec3 lo = V(1e30, 1e30, 1e30), hi = V(-1e30, -1e30, -1e30);
            for (const Brush& b : e.brushes)
                for (const Face& f : b.faces)
                    for (const Vec3& p : f.poly)
                        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
            if (hi.x < lo.x) continue;
            Exit x;
            for (int k = 0; k < 3; ++k) x.lo[k] = static_cast<float>((lo[k] + d[k]) * o.scale), x.hi[k] = static_cast<float>((hi[k] + d[k]) * o.scale);
            x.map = to;
            if (const char* sp = e.Get("spawn")) x.spawn = sp;
            else if (const char* lm = e.Get("landmark")) x.spawn = lm;
            exits.push_back(x);
        } else if (c == "info_teleport_destination" || c == "info_player_start" || c == "info_player_deathmatch") {
            const char* n = e.Get("targetname");
            Vec3 p;
            if (!n || !*n || !e.Origin(p)) continue;
            if (c != "info_teleport_destination") p.z -= 24;  // a player start is the middle of a player box
            Spawn s;
            s.name = n;
            for (int k = 0; k < 3; ++k) s.pos[k] = static_cast<float>((p[k] + d[k]) * o.scale);
            if (const char* a = e.Get("angle")) s.yaw = static_cast<float>(std::atof(a));
            spawns.push_back(s);
        }
    }
}

std::string ExitsText(const std::vector<Exit>& exits, const std::vector<Spawn>& spawns) {
    std::string t = "# level exits and arrival points (game units): exit lo hi map [spawn] / spawn name pos yaw\n";
    char b[512];
    for (const Exit& x : exits) {
        std::snprintf(b, sizeof(b), "exit %.3f %.3f %.3f %.3f %.3f %.3f %s%s%s\n", x.lo[0], x.lo[1], x.lo[2], x.hi[0], x.hi[1], x.hi[2], x.map.c_str(),
                      x.spawn.empty() ? "" : " ", x.spawn.c_str());
        t += b;
    }
    for (const Spawn& s : spawns) {
        std::snprintf(b, sizeof(b), "spawn %s %.3f %.3f %.3f %.1f\n", s.name.c_str(), s.pos[0], s.pos[1], s.pos[2], s.yaw);
        t += b;
    }
    return t;
}

void ParseExits(const std::string& text, std::vector<Exit>& exits, std::vector<Spawn>& spawns) {
    exits.clear(), spawns.clear();
    size_t i = 0;
    while (i < text.size()) {
        size_t j = text.find('\n', i);
        if (j == std::string::npos) j = text.size();
        const std::string line = text.substr(i, j - i);
        i = j + 1;
        char a[128] = "", b[128] = "";
        Exit x;
        Spawn s;
        const int n = std::sscanf(line.c_str(), "exit %f %f %f %f %f %f %127s %127s", &x.lo[0], &x.lo[1], &x.lo[2], &x.hi[0], &x.hi[1], &x.hi[2], a, b);
        if (n >= 7) {
            x.map = a;
            if (n >= 8) x.spawn = b;
            exits.push_back(x);
        } else if (std::sscanf(line.c_str(), "spawn %127s %f %f %f %f", a, &s.pos[0], &s.pos[1], &s.pos[2], &s.yaw) >= 4) {
            s.name = a;
            spawns.push_back(s);
        }
    }
}

const std::vector<PaletteEntry>& EntityPalette() {
    // tools/mapc/entities.py PALETTE: characters of the test map's cast and objects from story levels
    static const std::vector<PaletteEntry> p = {
        {"ptle_scorpion", "gym:BasicScorp01", "Scorpion"},
        {"ptle_shaman", "gym:Shaman01", "Shaman (talks, sells)"},
        {"ptle_wall_tucotuco", "gym:WallTucoTuco01", "Tuco-tuco popping out of a wall"},
        {"ptle_platform", "gym:EIGamePlatform#0", "Platform (the gym's first)"},
        {"ptle_vine", "gym:EIHavokVine#0", "Swinging vine"},
        {"ptle_ladder", "gym:EILadder#0", "Ladder"},
        {"ptle_howler_monkey", "b05:HowlerMonkey01", "Howler monkey"},
        {"ptle_mega_monkey", "a70:MegaMonkeyParent01", "Mega monkey"},
        {"ptle_mega_monkey_child", "a70:MegaMonkeyChild01", "Mega monkey (child)"},
        {"ptle_micay", "b05:micay", "Micay"},
        {"ptle_chief", "b05:chief", "The chief"},
        {"ptle_leech", "m05:Leech", "Leech"},
        {"ptle_bernard", "m05:Bernard", "Bernard"},
        {"ptle_yoyo_monkey", "a04:YoYoMonkey02", "Yo-yo monkey"},
        {"ptle_porcupine", "b05:BasicPorcupine01", "Porcupine"},
        {"ptle_pusca_minion", "a62:PuscaMinion01", "Pusca minion"},
        {"ptle_renegade_native", "b09:RenegadeNative01", "Renegade native"},
        {"ptle_snow_bowler", "s51:SnowBowler01", "Snow bowler"},
        {"ptle_mole", "s58b:Mole01", "The mole (cut: throws dynamite)"},
        {"ptle_save_point", "#b252ee26:SavePoint03", "Save point lever (cut)"},
        // with what stands with them in their level (prefabs)
        {"ptle_croc_quicksand", "a05:EICrocs#2", "Crocodile in its quicksand pit", 4.0f},
        {"ptle_treasure_idol", "a04:EITreasureIdol#0", "Treasure idol (with its marker)", 4.0f},
    };
    return p;
}

std::vector<Placed> TemplatesOf(const Map& m, const Options& o) {
    FpuDouble fpu;
    std::vector<Placed> out;
    const Vec3 d = MapShift(m, o);
    for (const Entity& e : m.ents) {
        if (!e.brushes.empty()) continue;
        const std::string c = e.Class();
        std::string spec;
        float bring = -1;
        if (const char* t = e.Get("template")) spec = t;
        if (spec.empty())
            for (const PaletteEntry& pe : EntityPalette())
                if (c == pe.cls) spec = pe.spec, bring = pe.bring;
        if (const char* b = e.Get("bring")) bring = !std::strcmp(b, "linked") ? 0.0f : !std::strcmp(b, "alone") ? -1.0f : static_cast<float>(std::atof(b));
        Vec3 p;
        if (spec.empty() || spec.find(':') == std::string::npos || !e.Origin(p)) continue;
        Placed x;
        x.cls = c, x.spec = spec, x.bring = bring;
        if (const char* n = e.Get("targetname")) x.name = n;
        for (int k = 0; k < 3; ++k) x.pos[k] = static_cast<float>((p[k] + d[k]) * o.scale);
        out.push_back(x);
    }
    return out;
}

// ---------------------------------------------------------------- building into a game level
namespace {

// a model resource's layout (tools/level/model.py): where its parts are, and what merging needs
struct MPrim {
    size_t start = 0, end = 0;
    std::vector<Vec3> pos;  // every batch's positions, in order (the collision numbering)
};
struct MGroup {
    size_t start = 0, npOff = 0, end = 0;
    std::vector<MPrim> prims;
};
struct MColPoly {
    std::vector<int> idx;
    uint32_t shader;
};
struct MOctree {
    Bytes polys;
    std::vector<uint32_t> leafPolys;
    std::vector<std::array<uint16_t, 8>> nodes;
    std::vector<std::pair<uint32_t, uint32_t>> leaves;
    float cube[6] = {};
    std::vector<std::array<uint32_t, 3>> surf;
};
struct MLayout {
    std::vector<MOctree> oct;
    std::vector<MGroup> groups;
    size_t bounds = 0, vranges = 0, colAt = 0;
    std::vector<std::array<uint32_t, 5>> vr;
    std::vector<MColPoly> polys;
    uint32_t tail = 0x6F697369;
};

struct MR {
    const Bytes& d;
    size_t p = 0;
    bool ok = true;
    bool need(size_t n) {
        if (p + n > d.size()) ok = false;
        return ok;
    }
    uint32_t u(int n) {
        if (!need(static_cast<size_t>(n))) return 0;
        uint32_t v = 0;
        for (int k = 0; k < n; ++k) v |= static_cast<uint32_t>(d[p + static_cast<size_t>(k)]) << (8 * k);
        p += static_cast<size_t>(n);
        return v;
    }
    float f() { return BitsF(u(4)); }
    void skip(size_t n) {
        if (need(n)) p += n;
    }
};

bool ReadMesh(MR& r, uint32_t flags, MPrim& pr) {
    const uint32_t nb = r.u(4);
    const bool comp = flags & 0x10;
    bool skinned = false;
    uint32_t got = 0;
    for (int guard = 0; r.ok && guard < 1000000; ++guard) {
        const uint32_t op = r.u(1);
        if (op == 0) {
            const uint32_t n = r.u(4);
            if (n > 0x100000) return false;
            for (uint32_t i = 0; i < n && r.ok; ++i) {
                if (comp) {
                    const int16_t x = static_cast<int16_t>(r.u(2)), y = static_cast<int16_t>(r.u(2)), z = static_cast<int16_t>(r.u(2));
                    r.u(2);
                    pr.pos.push_back(V(x, y, z));
                } else {
                    const double x = r.f(), y = r.f(), z = r.f();
                    r.f();
                    pr.pos.push_back(V(x, y, z));
                }
            }
            if (flags & 2) r.skip(static_cast<size_t>(n) * (comp ? 4 : 8));
            if (flags & 4) r.skip(static_cast<size_t>(n) * 4);
            if (flags & 8) r.skip(static_cast<size_t>(n) * 4);
            if (skinned) r.skip(static_cast<size_t>(n) * 4);
            if ((flags & 0x20) && !(flags & 0x10000000)) {
                const uint32_t ni = r.u(4);
                r.skip(static_cast<size_t>(ni) * 2);
            }
            ++got;
        } else if (op == 1) {
            r.u(2), r.u(1);
        } else if (op == 2 || op == 4) {
            skinned = true;
        } else if (op == 3 || op == 5) {
            skinned = false;
        } else if (op == 6) {
            break;
        } else {
            return false;
        }
    }
    return r.ok && got == nb;
}

std::vector<int> DecodePoly(const uint8_t* d, size_t n, size_t o, size_t& size) {
    std::vector<int> out;
    size = 0;
    if (o + 3 > n) return out;
    const int cnt = d[o + 2] >> 3, mode = d[o + 2] & 7;
    size_t p = o + 3;
    auto be16 = [&](size_t q) { return q + 2 <= n ? (d[q] << 8 | d[q + 1]) : 0; };
    auto be24 = [&](size_t q) { return q + 3 <= n ? (d[q] << 16 | d[q + 1] << 8 | d[q + 2]) : 0; };
    if (mode == 0) {
        for (int i = 0; i < cnt && p < n; ++i) out.push_back(d[p++]);
    } else if (mode == 1 || mode == 2) {
        int v = mode == 1 ? be16(p) : be24(p);
        p += mode == 1 ? 2 : 3;
        out.push_back(v);
        for (int i = 1; i < cnt && p < n; ++i) v += static_cast<int8_t>(d[p++]), out.push_back(v);
    } else if (mode == 3) {
        for (int i = 0; i < cnt; ++i) out.push_back(be16(p)), p += 2;
    } else if (mode == 4) {
        int v = be24(p);
        p += 3;
        out.push_back(v);
        for (int i = 1; i < cnt; ++i) v += static_cast<int16_t>(be16(p)), p += 2, out.push_back(v);
    } else if (mode == 5) {
        for (int i = 0; i < cnt; ++i) out.push_back(be24(p)), p += 3;
    } else {
        out.clear();
        return out;
    }
    size = p - o;
    return out;
}

bool ReadLayout(const Bytes& d, MLayout& L, std::string& err) {
    MR r{d};
    r.skip(6);
    while (r.ok && r.p < d.size() && d[r.p]) ++r.p;
    r.skip(1);       // name
    r.u(1), r.u(4);  // flag, scale
    const uint32_t ng = r.u(4);
    for (uint32_t g = 0; g < ng && r.ok; ++g) {
        MGroup G;
        G.start = r.p;
        r.u(4);
        G.npOff = r.p;
        const uint32_t np = r.u(4);
        for (uint32_t i = 0; i < np && r.ok; ++i) {
            MPrim P;
            P.start = r.p;
            r.u(4);
            const uint32_t flags = r.u(4);
            if (!ReadMesh(r, flags, P)) {
                err = "the level's world model: a mesh can't be read";
                return false;
            }
            P.end = r.p;
            G.prims.push_back(std::move(P));
        }
        G.end = r.p;
        L.groups.push_back(std::move(G));
    }
    L.bounds = r.p;
    r.skip(16 + 24 + 24 + 4 + 4);
    if (r.u(4) != 0) {
        // an object between the bounds and the vertex ranges (0 - evan's model carries one: a storable
        // graph of its own). It is kept as it is (MergeIntoLevel copies bounds+64..vranges verbatim);
        // the vertex ranges are found after it: the collision starts with "1 mesh, 1 object, the graph
        // header 0xF76B628F", and the ranges before it are a count and that many entries that fit the
        // model's groups and prims
        if (!r.ok) {
            err = "the level's world model can't be read";
            return false;
        }
        const size_t from = r.p;
        auto u32 = [&](size_t q) {
            uint32_t v;
            std::memcpy(&v, &d[q], 4);
            return v;
        };
        size_t found = 0;
        for (size_t c = from + 4; c + 12 <= d.size() && !found; ++c) {
            if (u32(c) != 1 || u32(c + 4) != 1 || u32(c + 8) != 0xF76B628F) continue;
            for (size_t n = 0; 4 + 20 * n <= c - from; ++n) {
                const size_t at = c - 4 - 20 * n;
                if (u32(at) != n) continue;
                // (a shorter count can match by chance: the prim number of an entry before; the right one
                // numbers the vertices from 0 with no gaps)
                bool fits = n > 0;
                uint64_t minFirst = ~0ull, maxLast = 0, sum = 0;
                for (size_t i = 0; i < n && fits; ++i) {
                    const size_t e = at + 4 + 20 * i;
                    const uint32_t last = u32(e), first = u32(e + 4), group = u32(e + 12), prim = u32(e + 16);
                    fits = last >= first && group < L.groups.size() && prim < L.groups[group].prims.size();
                    minFirst = std::min<uint64_t>(minFirst, first), maxLast = std::max<uint64_t>(maxLast, last);
                    sum += static_cast<uint64_t>(last) - first + 1;
                }
                fits = fits && minFirst == 0 && sum == maxLast + 1;
                if (fits) {
                    found = at;
                    break;
                }
            }
        }
        if (!found) {
            err = "the level's world model carries an object (a skeleton?) that can't be read past";
            return false;
        }
        r.p = found;
    }
    L.vranges = r.p;
    const uint32_t nv = r.u(4);
    for (uint32_t i = 0; i < nv && r.ok; ++i) L.vr.push_back({r.u(4), r.u(4), r.u(4), r.u(4), r.u(4)});
    L.colAt = r.p;
    const uint32_t nm = r.u(4);
    for (uint32_t c = 0; c < nm && r.ok; ++c) {
        const uint32_t nobj = r.u(4);
        uint32_t seen = 0;
        bool octree = false;
        while (seen < nobj && r.ok) {
            const uint32_t crc = r.u(4);
            r.u(2);
            const uint32_t cnt = r.u(4);
            if (cnt && crc != 0x8F3D3B32) {
                err = "the level's collision holds something other than an octree";
                return false;
            }
            if (crc == 0x8F3D3B32 && cnt) octree = true;
            seen += cnt;
        }
        if (!octree || nobj != 1) {
            err = "the level's collision: unexpected layout";
            return false;
        }
        const uint32_t nb = r.u(4);
        if (!r.need(nb)) break;
        const size_t polys = r.p;
        MOctree T;
        T.polys.assign(d.begin() + static_cast<long>(r.p), d.begin() + static_cast<long>(r.p + nb));
        r.skip(nb);
        const uint32_t nl = r.u(4);
        for (uint32_t i = 0; i < nl && r.ok; ++i) T.leafPolys.push_back(r.u(4));
        const uint32_t nn = r.u(4);
        for (uint32_t i = 0; i < nn && r.ok; ++i) {
            std::array<uint16_t, 8> n;
            for (auto& v : n) v = static_cast<uint16_t>(r.u(2));
            T.nodes.push_back(n);
        }
        const uint32_t nlv = r.u(4);
        for (uint32_t i = 0; i < nlv && r.ok; ++i) {
            const uint32_t a0 = r.u(4), a1 = r.u(4);
            T.leaves.push_back({a0, a1});
        }
        for (float& c : T.cube) c = r.f();
        r.u(1);  // 0xB7
        r.u(4);  // root
        const uint32_t k = r.u(4);
        std::vector<std::array<uint32_t, 3>> surf;
        for (uint32_t i = 0; i < k && r.ok; ++i) surf.push_back({r.u(4), r.u(4), r.u(4)});
        T.surf = surf;
        L.oct.push_back(std::move(T));
        L.tail = r.u(4);
        if (!r.ok) break;
        for (size_t o = 0; o < nb;) {
            size_t sz = 0;
            std::vector<int> idx = DecodePoly(&d[polys], nb, o, sz);
            if (!sz || idx.size() < 3) {
                err = "the level's collision: a polygon can't be read";
                return false;
            }
            uint32_t sh = kClipShader;
            for (const auto& s : surf)
                if (s[1] <= o && o <= s[0]) sh = s[2];
            L.polys.push_back({std::move(idx), sh});
            o += sz;
        }
    }
    if (!r.ok || r.p != d.size()) {
        err = "the level's world model can't be read to its end";
        return false;
    }
    return true;
}

}  // namespace

uint32_t WorldModelOf(const Bytes& level) {
    Head h;
    std::string err;
    if (!h.Parse(level, err)) return 0;
    std::map<uint32_t, int> n;
    for (Obj& o : h.objs)
        if (!std::strcmp(o.spec->name, "EIStaticSubModel")) ++n[o.get("model")->v[0]];
    uint32_t best = 0;
    int bn = 0;
    for (const auto& kv : n)
        if (kv.second > bn) best = kv.first, bn = kv.second;
    return best;
}

bool MergeIntoLevel(const Map& m, const Bytes& level, const Bytes& model, uint32_t modelHash, Bytes& outLevel, Bytes& outModel,
                    std::vector<uint32_t>& shaders, std::string& log, std::string& err) {
    FpuDouble fpu;
    log.clear();
    MLayout A, B;
    if (!ReadLayout(model, A, err)) return false;
    // the new prims in the level's own vertex layout: a04's prims have no normals, and prims with them
    // (the map compiler's default) were neither drawn nor collided with there (the model's prims are
    // read with one layout)
    std::map<uint32_t, int> fl;
    for (const MGroup& g : A.groups)
        for (const MPrim& p : g.prims) {
            uint32_t f;
            std::memcpy(&f, &model[p.start + 4], 4);
            ++fl[f];
        }
    uint32_t common = 0;
    int cn = 0;
    for (const auto& kv : fl)
        if (kv.second > cn) common = kv.first, cn = kv.second;
    Options o;
    o.inPlace = true;
    o.chunk = 1e9;  // one group: it is split over the level's groups below, prim by prim
    if (!(common & 0x10) && (common & 0x26) == 0x26) o.primFlags = common & (0x2000002Eu);  // uv, colours, indexed, normals if it has them
    Model nm;
    if (!CompileModel(m, "merge", o, nm, err)) return false;
    std::string e2;
    if (!ReadLayout(nm.blob, B, e2)) {
        err = "the map's own model: " + e2;
        return false;
    }
    Head h;
    if (!h.Parse(level, err)) return false;
    // the plain sub-models of this world model: where each new prim goes
    struct Sub {
        size_t obj;
        uint32_t group;
        double c[3];
    };
    std::vector<Sub> subs;
    for (size_t i = 0; i < h.objs.size(); ++i) {
        Obj& ob = h.objs[i];
        if (std::strcmp(ob.spec->name, "EIStaticSubModel") != 0) continue;
        if (ob.get("model")->v[0] != modelHash || ob.get("e")->v[0] != 0xFFFFFFFFu) continue;
        const Fld* b = ob.get("box");
        Sub s{i, ob.get("group")->v[0], {}};
        for (int k = 0; k < 3; ++k) s.c[k] = (BitsF(b->v[static_cast<size_t>(k)]) + BitsF(b->v[static_cast<size_t>(k + 3)])) / 2;
        if (s.group < A.groups.size()) subs.push_back(s);
    }
    if (subs.empty()) {
        err = "no sub-model of the level draws its world model";
        return false;
    }
    uint32_t total = 0;
    for (const auto& v : A.vr) total = std::max(total, v[0] + 1);
    {
        uint32_t check = 0;
        for (const auto& v : A.vr) check += v[0] - v[1] + 1;
        if (check != total) {
            err = "the level's vertex numbering has gaps";
            return false;
        }
    }
    // the level's vertices in its collision numbering
    std::vector<Vec3> allpos(total);
    for (const auto& v : A.vr) {
        if (v[3] >= A.groups.size() || v[4] >= A.groups[v[3]].prims.size()) {
            err = "the level's vertex ranges name a prim that isn't there";
            return false;
        }
        const MPrim& p = A.groups[v[3]].prims[v[4]];
        if (p.pos.size() != v[0] - v[1] + 1) {
            err = "the level's vertex ranges don't match its prims";
            return false;
        }
        for (size_t i = 0; i < p.pos.size(); ++i) allpos[v[1] + i] = p.pos[i];
    }
    // each new prim: into the nearest sub-model's group (its centre to the prim's)
    struct Add {
        size_t sub;
        const MPrim* prim;
        uint32_t newIndex;  // its prim index in the group
    };
    std::vector<Add> adds;
    std::vector<uint32_t> addedTo(A.groups.size(), 0);
    std::vector<std::array<double, 6>> grow(h.objs.size(), {1e30, 1e30, 1e30, -1e30, -1e30, -1e30});
    std::vector<char> grown(h.objs.size(), 0);
    std::vector<std::pair<uint32_t, uint32_t>> bmap;  // B's vranges (first) -> merged first
    uint32_t next = total;
    for (const auto& v : B.vr) {
        const MPrim& p = B.groups[v[3]].prims[v[4]];
        if (p.pos.empty()) continue;
        double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
        for (const Vec3& q : p.pos)
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], q[k]), hi[k] = std::max(hi[k], q[k]);
        size_t best = 0;
        double bd = 1e300;
        for (size_t i = 0; i < subs.size(); ++i) {
            double dd = 0;
            for (int k = 0; k < 3; ++k) dd += ((lo[k] + hi[k]) / 2 - subs[i].c[k]) * ((lo[k] + hi[k]) / 2 - subs[i].c[k]);
            if (dd < bd) bd = dd, best = i;
        }
        const uint32_t g = subs[best].group;
        const uint32_t idx = static_cast<uint32_t>(A.groups[g].prims.size()) + addedTo[g]++;
        adds.push_back({best, &p, idx});
        auto& gb = grow[subs[best].obj];
        for (int k = 0; k < 3; ++k) gb[static_cast<size_t>(k)] = std::min(gb[static_cast<size_t>(k)], lo[k]), gb[static_cast<size_t>(k + 3)] = std::max(gb[static_cast<size_t>(k + 3)], hi[k]);
        grown[subs[best].obj] = 1;
        bmap.push_back({v[1], next});
        for (const Vec3& q : p.pos) allpos.push_back(q);
        next += static_cast<uint32_t>(p.pos.size());
    }
    if (adds.empty()) {
        err = "the map has nothing to draw";
        return false;
    }
    auto mapIdx = [&](int i) -> int {  // B's numbering -> merged
        for (const auto& bm : bmap) {
            const auto it = std::find_if(B.vr.begin(), B.vr.end(), [&](const std::array<uint32_t, 5>& v) { return v[1] == bm.first; });
            if (it != B.vr.end() && static_cast<uint32_t>(i) >= (*it)[1] && static_cast<uint32_t>(i) <= (*it)[0]) return static_cast<int>(bm.second + (i - (*it)[1]));
        }
        return -1;
    };
    // the level file: grow the sub-models that took prims, and their bound-tree ancestors
    int nodes = 0;
    for (size_t i = 0; i < h.objs.size(); ++i) {
        if (!grown[i]) continue;
        Obj& ob = h.objs[i];
        Fld* b = ob.get("box");
        double box[6];
        for (int k = 0; k < 6; ++k) box[k] = BitsF(b->v[static_cast<size_t>(k)]);
        for (int k = 0; k < 3; ++k) box[k] = std::min(box[k], grow[i][static_cast<size_t>(k)]), box[k + 3] = std::max(box[k + 3], grow[i][static_cast<size_t>(k + 3)]);
        for (int k = 0; k < 6; ++k) b->v[static_cast<size_t>(k)] = FBits(box[k]);
        Fld* sp = ob.get("sphere");
        double c[3], r = 0;
        for (int k = 0; k < 3; ++k) c[k] = (box[k] + box[k + 3]) / 2, r += (box[k + 3] - c[k]) * (box[k + 3] - c[k]);
        r = std::max(static_cast<double>(BitsF(sp->v[3])), std::sqrt(r));
        sp->v = {FBits(c[0]), FBits(c[1]), FBits(c[2]), FBits(r)};
        // the tree: the node naming this object, then its parents
        const uint32_t ref = static_cast<uint32_t>(i + 1);
        int node = -1;
        for (size_t t = 0; t < h.objs.size() && node < 0; ++t)
            if (!std::strcmp(h.objs[t].spec->name, "EBoundTreeNode") && (h.objs[t].get("a")->v[0] == ref || h.objs[t].get("b")->v[0] == ref))
                node = static_cast<int>(t);
        for (int guard = 0; node >= 0 && guard < 4096; ++guard) {
            Fld* nb = h.objs[static_cast<size_t>(node)].get("box");
            for (int k = 0; k < 3; ++k) {
                nb->v[static_cast<size_t>(k)] = FBits(std::min(static_cast<double>(BitsF(nb->v[static_cast<size_t>(k)])), box[k]));
                nb->v[static_cast<size_t>(k + 3)] = FBits(std::max(static_cast<double>(BitsF(nb->v[static_cast<size_t>(k + 3)])), box[k + 3]));
            }
            ++nodes;
            const uint32_t par = h.objs[static_cast<size_t>(node)].get("parent")->v[0];
            node = par ? static_cast<int>(par) - 1 : -1;
        }
    }
    outLevel = h.Build();
    // the model: the level's groups with the new prims at their ends
    Bytes out(model.begin(), model.begin() + static_cast<long>(A.groups.empty() ? A.bounds : A.groups[0].start));
    std::set<uint32_t> used;
    for (size_t g = 0; g < A.groups.size(); ++g) {
        const MGroup& G = A.groups[g];
        Bytes gb(model.begin() + static_cast<long>(G.start), model.begin() + static_cast<long>(G.end));
        uint32_t np;
        std::memcpy(&np, &model[G.npOff], 4);
        np += addedTo[g];
        std::memcpy(&gb[G.npOff - G.start], &np, 4);
        for (const Add& a : adds)
            if (subs[a.sub].group == g) {
                gb.insert(gb.end(), nm.blob.begin() + static_cast<long>(a.prim->start), nm.blob.begin() + static_cast<long>(a.prim->end));
                uint32_t sh;
                std::memcpy(&sh, &nm.blob[a.prim->start], 4);
                used.insert(sh);
            }
        out.insert(out.end(), gb.begin(), gb.end());
    }
    // bounds: the model's box and sphere hold the new geometry too
    {
        double lo[3], hi[3];
        for (int k = 0; k < 3; ++k) {
            uint32_t a, b;
            std::memcpy(&a, &model[A.bounds + 16 + static_cast<size_t>(k) * 4], 4);
            std::memcpy(&b, &model[A.bounds + 28 + static_cast<size_t>(k) * 4], 4);
            lo[k] = BitsF(a), hi[k] = BitsF(b);
        }
        for (size_t i = total; i < allpos.size(); ++i)
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], allpos[i][k]), hi[k] = std::max(hi[k], allpos[i][k]);
        double c[3], r = 0;
        for (int k = 0; k < 3; ++k) c[k] = (lo[k] + hi[k]) / 2, r += (hi[k] - c[k]) * (hi[k] - c[k]);
        PF(out, c[0]), PF(out, c[1]), PF(out, c[2]), PF(out, std::sqrt(r));
        for (int t = 0; t < 2; ++t) {
            for (int k = 0; k < 3; ++k) PF(out, lo[k]);
            for (int k = 0; k < 3; ++k) PF(out, hi[k]);
        }
        out.insert(out.end(), model.begin() + static_cast<long>(A.bounds + 64), model.begin() + static_cast<long>(A.vranges));  // flags, mask, extra
    }
    P32(out, static_cast<uint32_t>(A.vr.size() + adds.size()));
    for (const auto& v : A.vr)
        for (uint32_t x : v) P32(out, x);
    for (size_t i = 0; i < adds.size(); ++i) {
        const uint32_t first = bmap[i].second, n = static_cast<uint32_t>(adds[i].prim->pos.size());
        P32(out, first + n - 1), P32(out, first), P32(out, 0), P32(out, subs[adds[i].sub].group), P32(out, adds[i].newIndex);
    }
    // collision: the level's own octree, kept as it is, with the new polygons added to it (records at
    // the end of its polygon list, put into every leaf their box touches, new leaves in empty corners).
    // A tree rebuilt from scratch came out unlike the game's (a04: fuller leaves) and the game quit.
    if (A.oct.size() != 1) {
        err = "the level's collision isn't one octree";
        return false;
    }
    MOctree T = A.oct[0];
    // new faces past the tree's cube: the cube doubled toward them (up to 4 times), the old root one
    // octant of a new root. The root has to be node 0, so every node moves up one (leaf numbers, which
    // follow the node count, stay the same leaves).
    {
        double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
        for (size_t i = total; i < allpos.size(); ++i)
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], allpos[i][k]), hi[k] = std::max(hi[k], allpos[i][k]);
        int grew = 0;
        for (; grew < 4; ++grew) {
            bool inside = true;
            for (int k = 0; k < 3; ++k) inside = inside && lo[k] >= T.cube[k] && hi[k] <= T.cube[k + 3];
            if (inside || T.nodes.size() + T.leaves.size() + 1 > 0xFFF0) break;
            const double size = static_cast<double>(T.cube[3]) - T.cube[0];
            int oct = 0;
            for (int k = 0; k < 3; ++k) {
                const bool below = lo[k] < T.cube[k];  // grow toward the side the new faces are on
                const int bit = k == 0 ? 4 : k == 1 ? 2 : 1;
                if (below) {
                    T.cube[k] = static_cast<float>(T.cube[k] - size);
                    oct |= bit;  // the old cube is the upper half
                } else {
                    T.cube[k + 3] = static_cast<float>(T.cube[k + 3] + size);
                }
            }
            for (auto& n : T.nodes)
                for (uint16_t& v : n)
                    if (v) ++v;
            std::array<uint16_t, 8> root{};
            root[static_cast<size_t>(oct)] = 1;  // the old root, now node 1
            T.nodes.insert(T.nodes.begin(), root);
        }
        if (grew) log += "the level's collision space grown " + std::to_string(grew) + " time(s) to hold the new faces; ";
    }
    const size_t nn = T.nodes.size();
    std::vector<std::vector<uint32_t>> leafLists;  // per leaf: polygon offsets
    for (const auto& l : T.leaves) {
        std::vector<uint32_t> v;
        if (l.second == 1) v.push_back(l.first);
        else
            for (uint32_t i = 0; i < l.second && l.first + i < T.leafPolys.size(); ++i) v.push_back(T.leafPolys[l.first + i]);
        leafLists.push_back(std::move(v));
    }
    // the new polygons (B's numbering -> merged), grouped by shader, appended to the record list
    std::vector<MColPoly> np;
    for (const MColPoly& p : B.polys) {
        MColPoly q{{}, p.shader};
        for (int i : p.idx) {
            const int j = mapIdx(i);
            if (j < 0) break;
            q.idx.push_back(j);
        }
        if (q.idx.size() == p.idx.size()) np.push_back(std::move(q)), used.insert(p.shader);
    }
    std::stable_sort(np.begin(), np.end(), [](const MColPoly& a, const MColPoly& b) { return a.shader < b.shader; });
    size_t outside = 0;
    for (const MColPoly& p : np) {
        const uint32_t off = static_cast<uint32_t>(T.polys.size());
        EncodePoly(T.polys, p.idx);
        if (T.surf.empty() || T.surf.back()[2] != p.shader || T.surf.back()[0] < off - 64)  // a range of its own unless it follows the last
            T.surf.push_back({off, off, p.shader});
        else
            T.surf.back()[0] = off;
        double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
        for (int vi : p.idx)
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], allpos[static_cast<size_t>(vi)][k]), hi[k] = std::max(hi[k], allpos[static_cast<size_t>(vi)][k]);
        bool in = true;
        for (int k = 0; k < 3; ++k) in = in && hi[k] >= T.cube[k] && lo[k] <= T.cube[k + 3];
        if (!in) {
            ++outside;
            continue;
        }
        std::function<void(size_t, std::array<double, 3>, std::array<double, 3>)> walk = [&](size_t n, std::array<double, 3> mn, std::array<double, 3> mx) {
            std::array<double, 3> mid;
            for (int k = 0; k < 3; ++k) mid[k] = (mn[k] + mx[k]) / 2;
            for (int c = 0; c < 8; ++c) {
                const std::array<double, 3> cmn = {c & 4 ? mid[0] : mn[0], c & 2 ? mid[1] : mn[1], c & 1 ? mid[2] : mn[2]};
                const std::array<double, 3> cmx = {c & 4 ? mx[0] : mid[0], c & 2 ? mx[1] : mid[1], c & 1 ? mx[2] : mid[2]};
                bool touch = true;
                for (int k = 0; k < 3 && touch; ++k) touch = lo[k] <= cmx[k] + 1e-3 && hi[k] >= cmn[k] - 1e-3;
                if (!touch) continue;
                const uint32_t v = T.nodes[n][static_cast<size_t>(c)];
                if (v == 0) {  // an empty corner: a new leaf
                    leafLists.push_back({off});
                    T.nodes[n][static_cast<size_t>(c)] = static_cast<uint16_t>(std::min<size_t>(0xFFFF, nn + leafLists.size() - 1));
                } else if (v < nn) {
                    walk(v, cmn, cmx);
                } else if (v - nn < leafLists.size()) {
                    auto& L = leafLists[v - nn];
                    if (L.empty() || L.back() != off) L.push_back(off);
                }
            }
        };
        walk(0, {T.cube[0], T.cube[1], T.cube[2]}, {T.cube[3], T.cube[4], T.cube[5]});
    }
    if (nn + leafLists.size() > 0xFFFF) {
        err = "the level's collision tree has no room for the new faces (16-bit numbers)";
        return false;
    }
    P32(out, 1);
    P32(out, 1);
    P32(out, 0xF76B628F), P16(out, 0), P32(out, 0);
    P32(out, 0x8F3D3B32), P16(out, 0), P32(out, 1);
    P32(out, static_cast<uint32_t>(T.polys.size()));
    out.insert(out.end(), T.polys.begin(), T.polys.end());
    std::vector<uint32_t> flat;
    std::vector<std::pair<uint32_t, uint32_t>> lv;
    for (const auto& L : leafLists) {
        if (L.size() == 1) {
            lv.push_back({L[0], 1});
        } else {
            lv.push_back({static_cast<uint32_t>(flat.size()), static_cast<uint32_t>(L.size())});
            flat.insert(flat.end(), L.begin(), L.end());
        }
    }
    P32(out, static_cast<uint32_t>(flat.size()));
    for (uint32_t v : flat) P32(out, v);
    P32(out, static_cast<uint32_t>(nn));
    for (const auto& n : T.nodes)
        for (uint16_t v : n) P16(out, v);
    P32(out, static_cast<uint32_t>(lv.size()));
    for (const auto& l : lv) P32(out, l.first), P32(out, l.second);
    for (float c : T.cube) PF(out, c);
    P8(out, 0xB7), P32(out, 0);
    P32(out, static_cast<uint32_t>(T.surf.size()));
    for (const auto& sf : T.surf) P32(out, sf[0]), P32(out, sf[1]), P32(out, sf[2]);
    P32(out, A.tail);
    const size_t added = np.size() - outside;
    if (outside) log = std::to_string(outside) + " faces outside the level's collision space are drawn but not collided with; ";
    // read back what was built, as the game will: a model that doesn't parse to its end, or a vertex
    // numbering / collision that doesn't match, is never handed out
    {
        MLayout V;
        std::string e;
        if (!ReadLayout(out, V, e) || V.groups.size() != A.groups.size() || V.vr.size() != A.vr.size() + adds.size() || V.oct.size() != 1 ||
            V.polys.size() != A.polys.size() + np.size()) {
            err = "the built model doesn't read back as it should" + (e.empty() ? std::string() : " (" + e + ")") + "; nothing was saved";
            return false;
        }
        Head hv;
        if (!hv.Parse(outLevel, e) || hv.objs.size() != h.objs.size()) {
            err = "the built level doesn't read back (" + e + "); nothing was saved";
            return false;
        }
    }
    outModel = std::move(out);
    shaders.assign(used.begin(), used.end());
    char b[256];
    std::snprintf(b, sizeof(b), "%u prims and %u collision polygons into %u of the level's groups (%d bound-tree nodes grown)",
                  static_cast<unsigned>(adds.size()), static_cast<unsigned>(added),
                  static_cast<unsigned>(std::count_if(addedTo.begin(), addedTo.end(), [](uint32_t v) { return v > 0; })), nodes);
    log += b;
    return true;
}

}  // namespace mapcore
