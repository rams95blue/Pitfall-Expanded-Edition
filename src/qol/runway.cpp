// The test map's bunny-hop runway: a long flat strip south of the gym (nothing of the gym is
// there), so chained hops can run for a minute without walls, ramps or water in the way.
//
// It is built at start-up, nothing is shipped: a model of our own (grass top, rock sides, made the
// way tools/level/model.py's write_model makes one: one indexed strip per material, vertex colours
// as light, and a collision octree over the same vertices) goes into the gym's dataset, and a copy
// of the gym's first EIGamePlatform record, renamed and pointed at that model, into its level file.
// F1 > Objects > Test map > "Bhop runway" (or the book's TEST MAP page) puts Harry at its start.
#include "runway.h"

#include <d3d9.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>

#include "leveldata.h"

namespace runway {
namespace {

using Bytes = std::vector<uint8_t>;

const float kLen = 3008.0f, kWidth = 64.0f, kDepth = 8.0f, kTile = 32.0f;
const float kOrigin[3] = {-300.0f, -300.0f, 0.0f};  // the strip's west end, centre line, top
const uint32_t kGrass = 0x57EC9648;  // gym_grass (collides as ground)
const uint32_t kRock = 0x47D338A1;   // c00_ws_rockwall

struct V {
    float p[3], uv[2];
    uint8_t c[4];
    float n[3];
};
struct Prim {
    uint32_t shader;
    std::vector<V> v;
    std::vector<std::vector<int>> polys;  // counter-clockwise around the outward normal
};

void Put32(Bytes& b, uint32_t v) { b.insert(b.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); }
void PutF(Bytes& b, float v) { b.insert(b.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); }
void Put16(Bytes& b, uint16_t v) { b.insert(b.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 2); }

uint32_t PackNormal(const float* n) {
    auto c = [](float v, float s, int lim) { return std::max(-lim, std::min(lim, static_cast<int>(std::lround(v * s)))); };
    const uint32_t x = static_cast<uint32_t>(c(n[0], 511, 1023)) & 0x7FF, y = static_cast<uint32_t>(c(n[1], 511, 1023)) & 0x7FF,
                   z = static_cast<uint32_t>(c(n[2], 1023, 511)) & 0x3FF;
    return x | y << 11 | z << 22;
}

// a quad, its corners put counter-clockwise around `n`
void Quad(Prim& p, const float q[4][3], const float n[3], uint8_t light, float uvScale) {
    float a[3], b[3], cr[3];
    for (int k = 0; k < 3; ++k) a[k] = q[1][k] - q[0][k], b[k] = q[2][k] - q[0][k];
    cr[0] = a[1] * b[2] - a[2] * b[1], cr[1] = a[2] * b[0] - a[0] * b[2], cr[2] = a[0] * b[1] - a[1] * b[0];
    const bool flip = cr[0] * n[0] + cr[1] * n[1] + cr[2] * n[2] < 0;
    std::vector<int> poly;
    for (int i = 0; i < 4; ++i) {
        const float* s = q[flip ? 3 - i : i];
        V v;
        std::memcpy(v.p, s, 12);
        // world-space UVs on the face's plane
        const float u = std::fabs(n[0]) > 0.5f ? s[1] : s[0];
        const float w = std::fabs(n[2]) > 0.5f ? s[1] : s[2];
        v.uv[0] = u / uvScale, v.uv[1] = w / uvScale;
        v.c[0] = v.c[1] = v.c[2] = light, v.c[3] = 255;
        std::memcpy(v.n, n, 12);
        poly.push_back(static_cast<int>(p.v.size()));
        p.v.push_back(v);
    }
    p.polys.push_back(poly);
}

// convex polygons -> one triangle strip (each polygon zigzags, joined by degenerate triangles so
// every polygon starts on an even index, keeping its winding)
std::vector<uint16_t> Strip(const std::vector<std::vector<int>>& polys) {
    std::vector<uint16_t> s;
    for (const auto& p : polys) {
        std::vector<uint16_t> seq = {static_cast<uint16_t>(p[0])};
        size_t i = 1, j = p.size() - 1;
        bool front = true;
        while (i <= j) {
            seq.push_back(static_cast<uint16_t>(front ? p[i++] : p[j--]));
            front = !front;
        }
        if (!s.empty()) {
            const uint16_t last = s.back();
            s.push_back(last);
            s.push_back(seq[0]);
            if (s.size() % 2) s.push_back(seq[0]);
        }
        s.insert(s.end(), seq.begin(), seq.end());
    }
    if (s.empty()) s = {0, 0, 0};
    return s;
}

// EColOctree body over `polys` (global vertex indices); offs gets each polygon's record offset
Bytes Octree(const std::vector<std::array<float, 3>>& verts, const std::vector<std::vector<int>>& polys, std::vector<uint32_t>& offs) {
    Bytes blob;
    for (const auto& p : polys) {
        offs.push_back(static_cast<uint32_t>(blob.size()));
        blob.push_back(0), blob.push_back(0), blob.push_back(static_cast<uint8_t>(p.size() << 3 | 3));  // u16 BE indices
        for (int i : p) blob.push_back(static_cast<uint8_t>(i >> 8)), blob.push_back(static_cast<uint8_t>(i));
    }
    const size_t np = polys.size();
    std::vector<std::array<float, 3>> bmin(np), bmax(np);
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < np; ++i) {
        for (int k = 0; k < 3; ++k) bmin[i][k] = 1e30f, bmax[i][k] = -1e30f;
        for (int vi : polys[i])
            for (int k = 0; k < 3; ++k) bmin[i][k] = std::min(bmin[i][k], verts[vi][k]), bmax[i][k] = std::max(bmax[i][k], verts[vi][k]);
        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], bmin[i][k]), hi[k] = std::max(hi[k], bmax[i][k]);
    }
    float size = 0;
    for (int k = 0; k < 3; ++k) size = std::max(size, hi[k] - lo[k]);
    size = size * 1.001f + 0.01f;
    const float cube[6] = {lo[0], lo[1], lo[2], lo[0] + size, lo[1] + size, lo[2] + size};

    struct Child {
        int kind = 0;  // 0 empty, 1 node, 2 leaf
        int node = 0;
        std::vector<int> ids;
    };
    std::vector<std::array<Child, 8>> nodes;
    const int kMaxPolys = 8, kMaxDepth = 8;
    std::function<Child(const std::vector<int>&, const float*, const float*, int)> build =
        [&](const std::vector<int>& ids, const float* mn, const float* mx, int depth) -> Child {
        Child r;
        if (ids.empty()) return r;
        if (static_cast<int>(ids.size()) <= kMaxPolys || depth >= kMaxDepth) {
            r.kind = 2, r.ids = ids;
            return r;
        }
        const int ni = static_cast<int>(nodes.size());
        nodes.emplace_back();
        const float mid[3] = {(mn[0] + mx[0]) / 2, (mn[1] + mx[1]) / 2, (mn[2] + mx[2]) / 2};
        for (int c = 0; c < 8; ++c) {
            const float cmn[3] = {c & 4 ? mid[0] : mn[0], c & 2 ? mid[1] : mn[1], c & 1 ? mid[2] : mn[2]};
            const float cmx[3] = {c & 4 ? mx[0] : mid[0], c & 2 ? mx[1] : mid[1], c & 1 ? mx[2] : mid[2]};
            std::vector<int> sub;
            for (int i : ids) {
                bool in = true;
                for (int k = 0; k < 3; ++k) in = in && bmin[i][k] <= cmx[k] + 1e-3f && bmax[i][k] >= cmn[k] - 1e-3f;
                if (in) sub.push_back(i);
            }
            // no progress (everything spans the split): stop here
            Child ch = build(sub, cmn, cmx, sub.size() < ids.size() ? depth + 1 : kMaxDepth);
            nodes[ni][c] = std::move(ch);
        }
        r.kind = 1, r.node = ni;
        return r;
    };
    std::vector<int> all(np);
    for (size_t i = 0; i < np; ++i) all[i] = static_cast<int>(i);
    Child root = build(all, cube, cube + 3, 0);
    if (root.kind != 1) {  // the root must be a node
        nodes.emplace_back();
        nodes.back()[0] = root;
    }
    std::vector<std::array<uint16_t, 8>> out(nodes.size());
    std::vector<std::pair<uint32_t, uint32_t>> leaves;
    std::vector<uint32_t> leafList;
    for (size_t n = 0; n < nodes.size(); ++n)
        for (int c = 0; c < 8; ++c) {
            const Child& ch = nodes[n][c];
            if (ch.kind == 0) out[n][c] = 0;
            else if (ch.kind == 1) out[n][c] = static_cast<uint16_t>(ch.node);
            else {
                if (ch.ids.size() == 1) leaves.push_back({offs[ch.ids[0]], 1});
                else {
                    leaves.push_back({static_cast<uint32_t>(leafList.size()), static_cast<uint32_t>(ch.ids.size())});
                    for (int i : ch.ids) leafList.push_back(offs[i]);
                }
                out[n][c] = static_cast<uint16_t>(nodes.size() + leaves.size() - 1);
            }
        }
    Bytes b;
    Put32(b, static_cast<uint32_t>(blob.size()));
    b.insert(b.end(), blob.begin(), blob.end());
    Put32(b, static_cast<uint32_t>(leafList.size()));
    for (uint32_t v : leafList) Put32(b, v);
    Put32(b, static_cast<uint32_t>(out.size()));
    for (const auto& n : out)
        for (uint16_t v : n) Put16(b, v);
    Put32(b, static_cast<uint32_t>(leaves.size()));
    for (const auto& l : leaves) Put32(b, l.first), Put32(b, l.second);
    for (float f : cube) PutF(b, f);
    return b;
}

}  // namespace

uint32_t ModelHash() { return leveldata::Crc32Upper(kModelName); }

std::vector<uint8_t> Model() { return ModelVariant(kModelName, kGrass, kRock, 0x2000002E); }

std::vector<uint8_t> ModelVariant(const char* name, uint32_t topShader, uint32_t sideShader, uint32_t flags) {
    Prim top{topShader, {}, {}}, side{sideShader, {}, {}};
    const float up[3] = {0, 0, 1};
    const float hw = kWidth / 2;
    for (float x = 0; x < kLen - 0.5f; x += kTile)
        for (float y = -hw; y < hw - 0.5f; y += kTile) {
            const float q[4][3] = {{x, y, 0}, {x + kTile, y, 0}, {x + kTile, y + kTile, 0}, {x, y + kTile, 0}};
            Quad(top, q, up, 128, 32.0f);
        }
    const float py[3] = {0, 1, 0}, ny[3] = {0, -1, 0}, px[3] = {1, 0, 0}, nx[3] = {-1, 0, 0};
    for (float x = 0; x < kLen - 0.5f; x += kTile) {
        const float a[4][3] = {{x, hw, -kDepth}, {x + kTile, hw, -kDepth}, {x + kTile, hw, 0}, {x, hw, 0}};
        Quad(side, a, py, 96, 32.0f);
        const float b[4][3] = {{x, -hw, -kDepth}, {x + kTile, -hw, -kDepth}, {x + kTile, -hw, 0}, {x, -hw, 0}};
        Quad(side, b, ny, 96, 32.0f);
    }
    const float e0[4][3] = {{0, -hw, -kDepth}, {0, hw, -kDepth}, {0, hw, 0}, {0, -hw, 0}};
    Quad(side, e0, nx, 96, 32.0f);
    const float e1[4][3] = {{kLen, -hw, -kDepth}, {kLen, hw, -kDepth}, {kLen, hw, 0}, {kLen, -hw, 0}};
    Quad(side, e1, px, 96, 32.0f);

    Bytes b(6, 0);
    b.insert(b.end(), name, name + std::strlen(name) + 1);
    b.push_back(0);  // flag
    PutF(b, 1.0f);   // scale
    Put32(b, 1);     // groups
    Put32(b, 0xFFFFFFFF);
    Put32(b, 2);
    const Prim* prims[2] = {&top, &side};
    std::vector<std::array<float, 3>> all;
    std::vector<std::vector<int>> colPolys;
    std::vector<std::array<uint32_t, 3>> surf;  // last poly, first poly, shader
    for (int pi = 0; pi < 2; ++pi) {
        const Prim& p = *prims[pi];
        Put32(b, p.shader);
        Put32(b, flags);  // 0x2000002E: UVs, colours, normals, indexed
        Put32(b, 1);
        b.push_back(0);  // batch
        Put32(b, static_cast<uint32_t>(p.v.size()));
        for (const V& v : p.v) PutF(b, v.p[0]), PutF(b, v.p[1]), PutF(b, v.p[2]), PutF(b, 0);
        for (const V& v : p.v) PutF(b, v.uv[0]), PutF(b, v.uv[1]);
        if (flags & 4)
            for (const V& v : p.v) b.insert(b.end(), v.c, v.c + 4);
        for (const V& v : p.v) Put32(b, PackNormal(v.n));
        const std::vector<uint16_t> s = Strip(p.polys);
        Put32(b, static_cast<uint32_t>(s.size()));
        for (uint16_t i : s) Put16(b, i);
        b.push_back(6);  // end
        const int base = static_cast<int>(all.size());
        for (const V& v : p.v) all.push_back({v.p[0], v.p[1], v.p[2]});
        const uint32_t first = static_cast<uint32_t>(colPolys.size());
        for (const auto& poly : p.polys) {
            std::vector<int> g;
            for (int i : poly) g.push_back(base + i);
            colPolys.push_back(g);
        }
        surf.push_back({static_cast<uint32_t>(colPolys.size() - 1), first, p.shader});
    }
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (const auto& v : all)
        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], v[k]), hi[k] = std::max(hi[k], v[k]);
    const float c[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
    float r = 0;
    for (const auto& v : all) r = std::max(r, (v[0] - c[0]) * (v[0] - c[0]) + (v[1] - c[1]) * (v[1] - c[1]) + (v[2] - c[2]) * (v[2] - c[2]));
    PutF(b, c[0]), PutF(b, c[1]), PutF(b, c[2]), PutF(b, std::sqrt(r));
    for (int rep = 0; rep < 2; ++rep)
        for (int k = 0; k < 6; ++k) PutF(b, k < 3 ? lo[k] : hi[k - 3]);
    Put32(b, 0);           // flags
    Put32(b, 0x2000010F);  // collision kinds (as the gym's platform model)
    Put32(b, 0);           // no extra object
    // vertex numbering: top's vertices, then the sides'
    Put32(b, 2);
    Put32(b, static_cast<uint32_t>(top.v.size() - 1)), Put32(b, 0), Put32(b, 0), Put32(b, 0), Put32(b, 0);
    Put32(b, static_cast<uint32_t>(all.size() - 1)), Put32(b, static_cast<uint32_t>(top.v.size())), Put32(b, 0), Put32(b, 0), Put32(b, 1);
    // one collision mesh: an inline storable graph (EStorable root, then the EColOctree)
    Put32(b, 1);
    Put32(b, 1);
    Put32(b, 0xF76B628F), Put16(b, 0), Put32(b, 0);
    Put32(b, 0x8F3D3B32), Put16(b, 0), Put32(b, 1);
    std::vector<uint32_t> offs;
    const Bytes oct = Octree(all, colPolys, offs);
    b.insert(b.end(), oct.begin(), oct.end());
    b.push_back(0xB7);  // the end-of-storable mark the reader checks (0x6EB03B)
    Put32(b, 0);
    Put32(b, static_cast<uint32_t>(surf.size()));
    for (const auto& s : surf) Put32(b, offs[s[0]]), Put32(b, offs[s[1]]), Put32(b, s[2]);
    Put32(b, 0x6F697369);
    return b;
}

// the gym's platform record (u32 name hash, vec3 position, vec3 scale, quaternion, ..., the model
// hash at +55) turned into the runway
std::vector<uint8_t> Record(const std::vector<uint8_t>& platform) {
    if (platform.size() < 64) return {};
    uint32_t mh;
    std::memcpy(&mh, platform.data() + 55, 4);
    if (mh != 0xE56A52F3) return {};  // not the layout this was made for
    Bytes r = platform;
    const uint32_t nh = leveldata::Crc32Upper(kRecordName), model = ModelHash();
    const float one[3] = {1, 1, 1}, rot[4] = {0, 0, 0, 1};
    std::memcpy(r.data(), &nh, 4);
    std::memcpy(r.data() + 4, kOrigin, 12);
    std::memcpy(r.data() + 16, one, 12);
    std::memcpy(r.data() + 28, rot, 16);
    std::memcpy(r.data() + 55, &model, 4);
    return r;
}

// ---- drawing. EIGamePlatform collides with the runway's model but never draws it (the gym's own
// platforms, its rising stairs, aren't drawn either), so the mod draws the strip itself into the
// 3D view, depth-tested, right after the world and before AO / post effects (ssao.cpp calls Draw):
// a grid of 32-unit tiles with a bright line every 256 units to read speed and distance by.
namespace {
bool g_present = false;
IDirect3DTexture9* g_tex = nullptr;
IDirect3DDevice9* g_texDev = nullptr;

bool InGym() {
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (!mgr || IsBadReadPtr(reinterpret_cast<void*>(mgr + 0x1C), 4)) return false;
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (!lvl || IsBadReadPtr(reinterpret_cast<void*>(lvl + 4), 4)) return false;
    const char* nm = *reinterpret_cast<const char* const*>(lvl + 4);
    return nm && !IsBadReadPtr(nm, 4) && lstrcmpiA(nm, "gym") == 0;
}

// 512 x 512 texels = 256 x 256 world units: 8 x 8 tiles, a marker line along u = 0
bool MakeTexture(IDirect3DDevice9* d) {
    if (g_tex && g_texDev == d) return true;
    if (g_tex) g_tex->Release(), g_tex = nullptr;
    const UINT n = 512;
    if (FAILED(d->CreateTexture(n, n, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_tex, nullptr))) return false;
    g_texDev = d;
    std::vector<uint32_t> img(static_cast<size_t>(n) * n);
    for (UINT y = 0; y < n; ++y)
        for (UINT x = 0; x < n; ++x) {
            const UINT tx = x / 64, ty = y / 64;
            const bool dark = (tx + ty) & 1;
            uint32_t r = dark ? 54 : 66, g = dark ? 104 : 120, b = dark ? 46 : 54;
            const UINT fx = x % 64, fy = y % 64;
            if (fx < 2 || fy < 2) r += 40, g += 40, b += 40;     // tile lines
            if (x < 6) r = 235, g = 225, b = 160;                // every 256 units
            const uint32_t noise = (x * 73856093u ^ y * 19349663u) >> 28;  // a little grain
            r += noise, g += noise, b += noise;
            img[static_cast<size_t>(y) * n + x] = 0xFF000000u | std::min(r, 255u) << 16 | std::min(g, 255u) << 8 | std::min(b, 255u);
        }
    const DWORD levels = g_tex->GetLevelCount();
    UINT w = n;
    for (DWORD l = 0; l < levels; ++l) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(g_tex->LockRect(l, &lr, nullptr, 0))) {
            for (UINT y = 0; y < w; ++y) std::memcpy(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch, &img[static_cast<size_t>(y) * w], w * 4);
            g_tex->UnlockRect(l);
        }
        if (w == 1) break;
        const UINT h = w / 2;  // box filter to the next level
        std::vector<uint32_t> nx(static_cast<size_t>(h) * h);
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < h; ++x) {
                uint32_t acc[4] = {0, 0, 0, 0};
                for (int k = 0; k < 4; ++k) {
                    const uint32_t p = img[static_cast<size_t>(y * 2 + (k >> 1)) * w + x * 2 + (k & 1)];
                    for (int c = 0; c < 4; ++c) acc[c] += (p >> (c * 8)) & 0xFF;
                }
                nx[static_cast<size_t>(y) * h + x] = (acc[0] / 4) | (acc[1] / 4) << 8 | (acc[2] / 4) << 16 | (acc[3] / 4) << 24;
            }
        img.swap(nx);
        w = h;
    }
    return true;
}

struct DV {
    float x, y, z;
    DWORD c;
    float u, v;
};
void Face(std::vector<DV>& out, const float q[4][3], DWORD c, int uAxis, int vAxis) {
    const int order[6] = {0, 1, 2, 0, 2, 3};
    for (int i : order) {
        DV v = {kOrigin[0] + q[i][0], kOrigin[1] + q[i][1], kOrigin[2] + q[i][2], c, 0, 0};
        v.u = q[i][uAxis] / 256.0f;
        v.v = q[i][vAxis] / 256.0f + 0.5f;
        out.push_back(v);
    }
}
}  // namespace

void SetPresent(bool on) { g_present = on; }
bool Visible() { return g_present && InGym(); }

void Draw(IDirect3DDevice9* d, const float* view, const float* proj) {
    if (!d || !view || !proj || !Visible() || !MakeTexture(d)) return;
    static std::vector<DV> verts;
    if (verts.empty()) {
        const float hw = kWidth / 2;
        const float top[4][3] = {{0, -hw, 0}, {kLen, -hw, 0}, {kLen, hw, 0}, {0, hw, 0}};
        Face(verts, top, 0xFFFFFFFF, 0, 1);
        const float s1[4][3] = {{0, hw, 0}, {kLen, hw, 0}, {kLen, hw, -kDepth}, {0, hw, -kDepth}};
        Face(verts, s1, 0xFF808080, 0, 2);
        const float s2[4][3] = {{0, -hw, 0}, {kLen, -hw, 0}, {kLen, -hw, -kDepth}, {0, -hw, -kDepth}};
        Face(verts, s2, 0xFF808080, 0, 2);
        const float e0[4][3] = {{0, -hw, 0}, {0, hw, 0}, {0, hw, -kDepth}, {0, -hw, -kDepth}};
        Face(verts, e0, 0xFF707070, 1, 2);
        const float e1[4][3] = {{kLen, -hw, 0}, {kLen, hw, 0}, {kLen, hw, -kDepth}, {kLen, -hw, -kDepth}};
        Face(verts, e1, 0xFF707070, 1, 2);
    }
    // the game's matrices are uploaded for column vectors (rows in the constants); the fixed
    // pipeline multiplies row vectors, so it takes them transposed
    D3DMATRIX v, p, id = {}, ov, op, ow;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) v.m[r][c] = view[c * 4 + r], p.m[r][c] = proj[c * 4 + r];
    id._11 = id._22 = id._33 = id._44 = 1.0f;
    d->GetTransform(D3DTS_VIEW, &ov);
    d->GetTransform(D3DTS_PROJECTION, &op);
    d->GetTransform(D3DTS_WORLD, &ow);
    // put back afterwards everything set here (a state block would have to be released on Reset)
    static const D3DRENDERSTATETYPE kRs[] = {D3DRS_LIGHTING, D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_CULLMODE, D3DRS_ALPHABLENDENABLE,
                                             D3DRS_ALPHATESTENABLE, D3DRS_FOGENABLE, D3DRS_STENCILENABLE, D3DRS_COLORWRITEENABLE};
    static const D3DTEXTURESTAGESTATETYPE kTs[] = {D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1,
                                                   D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS};
    static const D3DSAMPLERSTATETYPE kSs[] = {D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER,
                                              D3DSAMP_MAXANISOTROPY, D3DSAMP_SRGBTEXTURE};
    DWORD rs[10], ts[7], ts1 = 0, ss[7], fvf = 0;
    for (int i = 0; i < 10; ++i) d->GetRenderState(kRs[i], &rs[i]);
    for (int i = 0; i < 7; ++i) d->GetTextureStageState(0, kTs[i], &ts[i]), d->GetSamplerState(0, kSs[i], &ss[i]);
    d->GetTextureStageState(1, D3DTSS_COLOROP, &ts1);
    d->GetFVF(&fvf);
    IDirect3DVertexShader9* ovs = nullptr;
    IDirect3DPixelShader9* ops = nullptr;
    IDirect3DBaseTexture9* otex = nullptr;
    d->GetVertexShader(&ovs);
    d->GetPixelShader(&ops);
    d->GetTexture(0, &otex);
    d->SetTransform(D3DTS_WORLD, &id);
    d->SetTransform(D3DTS_VIEW, &v);
    d->SetTransform(D3DTS_PROJECTION, &p);
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    d->SetRenderState(D3DRS_LIGHTING, FALSE);
    d->SetRenderState(D3DRS_ZENABLE, TRUE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    d->SetTexture(0, g_tex);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_ANISOTROPIC);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAXANISOTROPY, 8);
    d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, 0);
    d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(verts.size() / 3), verts.data(), sizeof(DV));
    for (int i = 0; i < 10; ++i) d->SetRenderState(kRs[i], rs[i]);
    for (int i = 0; i < 7; ++i) d->SetTextureStageState(0, kTs[i], ts[i]), d->SetSamplerState(0, kSs[i], ss[i]);
    d->SetTextureStageState(1, D3DTSS_COLOROP, ts1);
    d->SetFVF(fvf);
    d->SetVertexShader(ovs);
    d->SetPixelShader(ops);
    d->SetTexture(0, otex);
    if (ovs) ovs->Release();
    if (ops) ops->Release();
    if (otex) otex->Release();
    d->SetTransform(D3DTS_WORLD, &ow);
    d->SetTransform(D3DTS_VIEW, &ov);
    d->SetTransform(D3DTS_PROJECTION, &op);
}

void OnDeviceLost() {
    if (g_tex) g_tex->Release();
    g_tex = nullptr;
    g_texDev = nullptr;
}

void Start(float* pos) {
    pos[0] = kOrigin[0] + 24.0f;
    pos[1] = kOrigin[1];
    pos[2] = kOrigin[2] + 1.0f;
}

}  // namespace runway
