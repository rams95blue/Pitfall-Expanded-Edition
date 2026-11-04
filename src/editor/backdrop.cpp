#include "backdrop.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <memory>

#include <windows.h>

#include "../core/config.h"
#include "../game/levellist.h"
#include "../mapcore/compile.h"
#include "../studio/archive.h"
#include "../studio/leveldoc.h"
#include "../studio/mesh.h"
#include "app.h"

// the mod packs' order (modroots.cpp reads it): the editor has no config of its own, only this
FixConfig g_cfg;
static std::string g_cfgPath;
const char* ConfigPath() { return g_cfgPath.c_str(); }  // Game\ptlefix.ini (modroots finds the game by it)

namespace editor {

Backdrop g_backdrop;

namespace {

const double kUnits = 12.0;  // game units -> editor units (the compiler's scale, inverted)

studio::Archive g_arc;
std::string g_arcGame;
bool g_arcTried = false;
std::vector<BackdropLevel> g_levels;
leveldata::Dataset g_bdDs;  // the backdrop level's dataset (its textures)

uint32_t HashOfName(const char* n) {
    if (n[0] == '#') return static_cast<uint32_t>(std::strtoul(n + 1, nullptr, 16));
    return studio::Crc32Upper(n);
}

bool EnsureArchive(const std::string& gameDir) {
    if (gameDir.empty()) return false;
    if (g_arcGame != gameDir) g_arcGame = gameDir, g_arcTried = false, g_arc = studio::Archive(), g_levels.clear();
    if (g_arc.IsOpen()) return true;
    if (g_arcTried) return false;
    g_arcTried = true;
    g_cfgPath = gameDir + "ptlefix.ini";
    GetPrivateProfileStringA("Mods", "Packs", "", g_cfg.modPacks, sizeof(g_cfg.modPacks), (gameDir + "ptlefix.ini").c_str());
    if (!g_arc.Open(gameDir)) return false;
    for (int i = 0; i < levels::kKnownCount; ++i) g_levels.push_back({levels::kKnown[i], levels::kTitle[i], HashOfName(levels::kKnown[i]), false, 0});
    for (int i = 0; i < levels::kUnusedCount; ++i) g_levels.push_back({levels::kUnused[i], levels::kUnusedTitle[i], HashOfName(levels::kUnused[i]), false, 1});
    for (uint32_t h : g_arc.ProtoLevels()) {
        std::string nm, title;
        for (int i = 0; i < levels::kKnownCount; ++i)
            if (HashOfName(levels::kKnown[i]) == h) nm = levels::kKnown[i], title = levels::kTitle[i];
        for (int i = 0; nm.empty() && i < levels::kUnusedCount; ++i)
            if (HashOfName(levels::kUnused[i]) == h) nm = levels::kUnused[i], title = levels::kUnusedTitle[i];
        if (nm.empty()) {
            char b[12];
            std::snprintf(b, sizeof(b), "#%08x", static_cast<unsigned>(h));
            nm = title = b;
            if (const char* t = levels::DescTitle(h)) title = std::string(b) + "  " + t;
        }
        g_levels.push_back({nm, title + "  (Xbox prototype)", h, true, 2});
    }
    return true;
}

uint32_t Shade(uint32_t argb, double k) {
    auto ch = [&](int s) { return static_cast<uint32_t>(std::min(255.0, ((argb >> s) & 0xFF) * k)) << s; };
    return 0xFF000000u | ch(16) | ch(8) | ch(0);
}

}  // namespace

studio::Archive* BackdropArchive() {
    if (!g_arc.IsOpen() && !EnsureArchive(g_app.gameDir)) return nullptr;
    return &g_arc;
}
const leveldata::Dataset* BackdropDataset() { return g_backdrop.loaded ? &g_bdDs : nullptr; }

const std::vector<BackdropLevel>& BackdropLevels(const std::string& gameDir) {
    EnsureArchive(gameDir);
    return g_levels;
}

std::string BackdropKey(const BackdropLevel& lv) { return lv.proto ? "proto:" + lv.name : lv.name; }

void ClearBackdrop() {
    const int st = g_backdrop.stamp;
    Backdrop b;
    b.in3d = g_backdrop.in3d, b.in2d = g_backdrop.in2d, b.objects = g_backdrop.objects, b.opacity = g_backdrop.opacity, b.cull = g_backdrop.cull;
    g_backdrop = std::move(b);
    g_backdrop.stamp = st + 1;
}

bool LoadBackdrop(const std::string& gameDir, const BackdropLevel& lv, std::string& msg) {
    if (!EnsureArchive(gameDir)) {
        msg = "the game's archives (data\\index.ind) can't be read";
        return false;
    }
    studio::LevelDoc d;
    d.original = true;  // the game's own: what this map builds into (its edited copy holds the last build)
    std::string err;
    if (!d.Open(g_arc, lv.name, lv.hash, lv.proto, err)) {
        msg = lv.title + ": " + err;
        return false;
    }
    studio::Bytes mb;
    if (!d.WorldModel(mb)) g_arc.Read("Models", d.hash, mb);
    studio::Mesh mesh;
    if (mb.empty() || !mesh.Read(mb.data(), mb.size(), err)) {
        msg = lv.title + ": " + (err.empty() ? "no world model" : err);
        return false;
    }
    ClearBackdrop();
    g_bdDs = d.ds;
    Backdrop& B = g_backdrop;
    // the shader of each triangle (the mesh's parts)
    std::vector<uint32_t> triShader(mesh.index.size() / 3, 0);
    for (const studio::MeshPart& part : mesh.parts)
        for (uint32_t t = part.first; t < part.first + part.count && t < triShader.size(); ++t) triShader[t] = part.shader;
    double lum = 0;
    size_t lumN = 0;
    B.name = BackdropKey(lv), B.title = lv.title;
    const double inf = 1e30;
    B.lo = mapcore::V(inf, inf, inf), B.hi = mapcore::V(-inf, -inf, -inf);
    const mapcore::Vec3 light = mapcore::Norm(mapcore::V(0.35, 0.5, 0.8));
    // edges: kept where the surface folds (or ends), so the 2D views show outlines, not every triangle
    struct EdgeInfo {
        mapcore::Vec3 n;
        int count = 0;
        bool fold = false;
    };
    std::map<std::pair<uint32_t, uint32_t>, EdgeInfo> edges;
    auto V = [&](uint32_t i) {
        const studio::MeshVertex& v = mesh.verts[i];
        return mapcore::V(v.x * kUnits, v.y * kUnits, v.z * kUnits);
    };
    const size_t nv = mesh.verts.size();
    for (size_t t = 0; t + 2 < mesh.index.size(); t += 3) {
        const uint32_t i[3] = {mesh.index[t], mesh.index[t + 1], mesh.index[t + 2]};
        if (i[0] >= nv || i[1] >= nv || i[2] >= nv) continue;
        const mapcore::Vec3 a = V(i[0]), b = V(i[1]), c = V(i[2]);
        const mapcore::Vec3 cr = mapcore::Cross(b - a, c - a);
        const double len = mapcore::Length(cr);
        if (len < 1e-6) continue;
        const mapcore::Vec3 n = cr * (1 / len);
        const double k = 0.62 + 0.38 * std::fabs(mapcore::Dot(n, light)) + 0.1 * std::fabs(n.z);
        BackdropTri tri;
        tri.shader = t / 3 < triShader.size() ? triShader[t / 3] : 0;
        const mapcore::Vec3 p[3] = {a, b, c};
        for (int j = 0; j < 3; ++j) {
            const studio::MeshVertex& mv = mesh.verts[i[j]];
            tri.uv[j][0] = mv.u, tri.uv[j][1] = mv.v;
            tri.lit[j] = mv.color;
            lum += (((mv.color >> 16) & 0xFF) + ((mv.color >> 8) & 0xFF) + (mv.color & 0xFF)) / 765.0;
            ++lumN;
            tri.p[j][0] = static_cast<float>(p[j].x), tri.p[j][1] = static_cast<float>(p[j].y), tri.p[j][2] = static_cast<float>(p[j].z);
            // the baked light (vertex colour) brightened: the game shows it over textures
            uint32_t col = mesh.verts[i[j]].color;
            if ((col & 0xFFFFFF) == 0) col = 0xFF808080;
            tri.c[j] = Shade(col, k * 1.25);
            for (int q = 0; q < 3; ++q) B.lo[q] = std::min(B.lo[q], p[j][q]), B.hi[q] = std::max(B.hi[q], p[j][q]);
        }
        B.tris.push_back(tri);
        for (int j = 0; j < 3; ++j) {
            uint32_t u = i[j], w = i[(j + 1) % 3];
            // vertices split by colour / uv still share a position: key on the position
            auto pos = [&](uint32_t x) {
                const studio::MeshVertex& m = mesh.verts[x];
                return static_cast<uint32_t>(std::lround(m.x * 64)) * 73856093u ^ static_cast<uint32_t>(std::lround(m.y * 64)) * 19349663u ^
                       static_cast<uint32_t>(std::lround(m.z * 64)) * 83492791u;
            };
            uint32_t pu = pos(u), pw = pos(w);
            if (pu > pw) std::swap(pu, pw), std::swap(u, w);
            EdgeInfo& e = edges[{pu, pw}];
            if (e.count == 0) e.n = n;
            else if (mapcore::Dot(e.n, n) < 0.7) e.fold = true;
            ++e.count;
            (void)u;
        }
    }
    // the edges themselves: a second pass over the triangles, writing each kept edge once
    std::map<std::pair<uint32_t, uint32_t>, bool> written;
    for (size_t t = 0; t + 2 < mesh.index.size(); t += 3) {
        const uint32_t i[3] = {mesh.index[t], mesh.index[t + 1], mesh.index[t + 2]};
        if (i[0] >= nv || i[1] >= nv || i[2] >= nv) continue;
        for (int j = 0; j < 3; ++j) {
            const uint32_t u = i[j], w = i[(j + 1) % 3];
            auto pos = [&](uint32_t x) {
                const studio::MeshVertex& m = mesh.verts[x];
                return static_cast<uint32_t>(std::lround(m.x * 64)) * 73856093u ^ static_cast<uint32_t>(std::lround(m.y * 64)) * 19349663u ^
                       static_cast<uint32_t>(std::lround(m.z * 64)) * 83492791u;
            };
            uint32_t pu = pos(u), pw = pos(w);
            if (pu > pw) std::swap(pu, pw);
            auto it = edges.find({pu, pw});
            if (it == edges.end() || !(it->second.fold || it->second.count == 1)) continue;
            if (written[{pu, pw}]) continue;
            written[{pu, pw}] = true;
            const mapcore::Vec3 a = V(u), b = V(w);
            const float e[6] = {static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z),
                                static_cast<float>(b.x), static_cast<float>(b.y), static_cast<float>(b.z)};
            B.edges.insert(B.edges.end(), e, e + 6);
        }
    }
    // light baked at half scale (0x80 = lit as the texture is) shows as a dark level unless doubled
    B.light2x = lumN && lum / lumN < 0.42;
    // the level's objects
    for (const studio::Ref& r : d.All()) {
        float xyz[3];
        if (!d.Position(r, xyz)) continue;
        const studio::Record* rec = d.Get(r);
        std::string cls = d.groups[static_cast<size_t>(r.group)].cls;
        if (cls.compare(0, 2, "EI") == 0) cls = cls.substr(2);
        std::string label = rec && !rec->name.empty() ? rec->name + " (" + cls + ")" : cls;
        const mapcore::Vec3 at = mapcore::V(xyz[0] * kUnits, xyz[1] * kUnits, xyz[2] * kUnits);
        if (std::fabs(at.x) > 1e7 || std::fabs(at.y) > 1e7 || std::fabs(at.z) > 1e7) continue;
        B.markers.push_back({at, label});
    }
    B.loaded = true;
    char b[200];
    std::snprintf(b, sizeof(b), "backdrop: %s (%zu triangles, %zu objects)", lv.title.c_str(), B.tris.size(), B.markers.size());
    msg = b;
    return true;
}

bool LoadBackdropByName(const std::string& gameDir, const std::string& key, std::string& msg) {
    const bool proto = key.compare(0, 6, "proto:") == 0;
    const std::string name = proto ? key.substr(6) : key;
    for (const BackdropLevel& lv : BackdropLevels(gameDir))
        if (lv.proto == proto && lv.name == name) return LoadBackdrop(gameDir, lv, msg);
    msg = "the backdrop level " + key + " is not in this game";
    return false;
}

bool BackdropRay(mapcore::Vec3 o, mapcore::Vec3 dir, double& best, mapcore::Vec3& n) {
    bool hit = false;
    best = 1e30;
    for (const BackdropTri& t : g_backdrop.tris) {
        const mapcore::Vec3 a = mapcore::V(t.p[0][0], t.p[0][1], t.p[0][2]), b = mapcore::V(t.p[1][0], t.p[1][1], t.p[1][2]),
                            c = mapcore::V(t.p[2][0], t.p[2][1], t.p[2][2]);
        const mapcore::Vec3 e1 = b - a, e2 = c - a, pv = mapcore::Cross(dir, e2);
        const double det = mapcore::Dot(e1, pv);
        if (std::fabs(det) < 1e-9) continue;
        const double inv = 1 / det;
        const mapcore::Vec3 tv = o - a;
        const double u = mapcore::Dot(tv, pv) * inv;
        if (u < 0 || u > 1) continue;
        const mapcore::Vec3 qv = mapcore::Cross(tv, e1);
        const double v = mapcore::Dot(dir, qv) * inv;
        if (v < 0 || u + v > 1) continue;
        const double tt = mapcore::Dot(e2, qv) * inv;
        if (tt > 0.1 && tt < best) {
            best = tt, hit = true;
            n = mapcore::Norm(mapcore::Cross(e1, e2));
            if (mapcore::Dot(n, dir) > 0) n = n * -1;
        }
    }
    return hit;
}


namespace {
const BackdropLevel* CurrentLevel() {
    if (!g_backdrop.loaded) return nullptr;
    for (const BackdropLevel& lv : g_levels)
        if (BackdropKey(lv) == g_backdrop.name) return &lv;
    return nullptr;
}
}  // namespace

namespace {
std::string HexName(uint32_t h) {
    char b[12];
    std::snprintf(b, sizeof(b), "%08x", static_cast<unsigned>(h));
    return b;
}
// the level's edited copy: its two files, and the folder the one before the last build is kept in
struct CopyFiles {
    std::string level, dataset, bakDir;
};
CopyFiles CopyOf(const studio::LevelDoc& d) {
    const std::string pack = d.CopyWhere(g_arc);  // ...\mods\packs\Edited <level>\ (a story or unused level)
    return {pack + "res\\Levels\\" + HexName(d.hash) + ".bin", pack + "res\\Datasets\\" + HexName(d.hash) + ".bin", pack + "before the last build\\"};
}
bool CopyFileTo(const std::string& from, const std::string& to) {
    studio::Bytes b;
    return studio::ReadFileAll(from, b) && studio::WriteFileAll(to, b);
}
bool IsBrushClass(const std::string& c) {
    return c == "worldspawn" || c == "func_group" || c == "func_detail" || c == "func_detail_illusionary" || c == "func_wall";
}
}  // namespace

bool BuildIntoLevel(const mapcore::Map& map, std::string& msg) {
    const BackdropLevel* lv = CurrentLevel();
    if (!lv) {
        msg = "No game level under the map: File > Game levels first.";
        return false;
    }
    if (lv->proto) {
        msg = "The Xbox prototype's levels can't be built into yet (only the PC's own).";
        return false;
    }
    // what the map holds: brushes (drawn and solid), water volumes, lights (they light the new faces);
    // anything else isn't taken, and the message says so
    size_t brushes = 0;
    std::map<std::string, int> skipped;
    for (const mapcore::Entity& e : map.ents) {
        const std::string c = e.Class();
        if (IsBrushClass(c)) brushes += e.brushes.size();
        else if (c == "func_water" || c == "info_player_start" || c == "info_player_deathmatch" || c.compare(0, 5, "light") == 0) continue;
        else ++skipped[c];
    }
    const std::vector<mapcore::Water> waters = [&] {
        mapcore::Options o;
        o.inPlace = true;
        return mapcore::WatersOf(map, o);
    }();
    if (!brushes && waters.empty()) {
        msg = "The map has no brushes or water to build into " + lv->title + ".";
        return false;
    }
    // the game's own level and world model (each build starts from them)
    studio::LevelDoc orig;
    orig.original = true;
    std::string err;
    if (!orig.Open(g_arc, lv->name, lv->hash, false, err)) {
        msg = lv->title + ": " + err;
        return false;
    }
    studio::Bytes level;
    if (!g_arc.ReadOriginal("Levels", lv->hash, level) && !g_arc.Read("Levels", lv->hash, level)) {
        msg = lv->title + ": its level file isn't in the archives";
        return false;
    }
    const uint32_t wh = mapcore::WorldModelOf(level);
    const leveldata::DsEntry* we = wh ? orig.ds.Find("Models", wh) : nullptr;
    studio::Bytes model;
    if (we) model = we->data;
    else if (!wh || !g_arc.ReadOriginal("Models", wh, model)) {
        msg = lv->title + ": its world model can't be found";
        return false;
    }
    studio::Bytes outLevel = level, outModel = model;
    std::vector<uint32_t> shaders;
    std::string log = "no brushes";
    if (brushes) {
        try {
            if (!mapcore::MergeIntoLevel(map, level, model, wh, outLevel, outModel, shaders, log, err)) {
                msg = lv->title + ": " + err;
                return false;
            }
        } catch (const std::exception& e) {
            msg = lv->title + ": " + e.what();
            return false;
        }
    }
    leveldata::LevelFile merged;
    if (!merged.Parse(outLevel.data(), outLevel.size())) {
        msg = lv->title + ": the built level can't be read back";
        return false;
    }
    // the level as it is now (the level studio's object edits kept): the new head and world model
    studio::LevelDoc cur;
    if (!cur.Open(g_arc, lv->name, lv->hash, false, err)) {
        msg = lv->title + ": " + err;
        return false;
    }
    cur.levelHead = merged.head;
    cur.ds.Put("Models", wh, outModel);
    // water: the last build's volumes out ("buildwater01"...), the map's in, made from the Jungle
    // Valley's (a100) water record, with what it needs from that level
    std::string wlog;
    {
        std::set<uint32_t> ours;
        char nm[32];
        for (int k = 1; k < 100; ++k) std::snprintf(nm, sizeof(nm), "buildwater%02d", k), ours.insert(studio::Crc32Upper(nm));
        for (studio::Group& g : cur.groups)
            if (g.cls == "EIWaterType" && g.split)
                g.records.erase(std::remove_if(g.records.begin(), g.records.end(),
                                               [&](const studio::Record& r) {
                                                   return r.data.size() >= 4 &&
                                                          ours.count(r.data[0] | r.data[1] << 8 | r.data[2] << 16 | static_cast<uint32_t>(r.data[3]) << 24);
                                               }),
                                g.records.end());
        if (!waters.empty()) {
            const uint32_t kDonor = 0xDEDA69BCu;  // a100
            studio::LevelDoc donor;
            donor.original = true;
            const studio::Group* dg = nullptr;
            if (donor.Open(g_arc, "a100", kDonor, false, err))
                for (const studio::Group& g : donor.groups)
                    if (g.cls == "EIWaterType" && g.split && !g.records.empty() && g.records[0].data.size() == 102) dg = &g;
            studio::Group* tg = nullptr;
            for (studio::Group& g : cur.groups)
                if (g.cls == "EIWaterType") tg = &g;
            if (!dg) {
                wlog = " Water left out: the Jungle Valley's water can't be read.";
            } else if (tg && (!tg->split || tg->version != dg->version)) {
                wlog = " Water left out: the level's own water records are of another kind.";
            } else {
                if (!tg) {  // groups stay in the game's (alphabetical) order
                    studio::Group g;
                    g.cls = "EIWaterType", g.version = dg->version, g.split = true;
                    auto at = std::find_if(cur.groups.begin(), cur.groups.end(), [](const studio::Group& x) { return x.cls > std::string("EIWaterType"); });
                    tg = &*cur.groups.insert(at, g);
                }
                int k = 0;
                for (mapcore::Water w : waters) {
                    std::snprintf(nm, sizeof(nm), "buildwater%02d", ++k);
                    w.name = nm;
                    studio::Record r;
                    if (!mapcore::WaterRecord(dg->records[0].data, w, r.data)) continue;
                    r.posOff = 16, r.name = w.name;
                    tg->records.push_back(std::move(r));
                }
                size_t n = 0;
                for (const leveldata::ResRef& rr : leveldata::Closure(donor.ds, dg->records[0].data, kDonor))
                    if (!cur.ds.Find(rr.sec->name.c_str(), rr.ent->hash)) cur.ds.Put(rr.sec->name.c_str(), rr.ent->hash, rr.ent->data), ++n;
                wlog = " " + std::to_string(k) + " water volume(s)" + (n ? " (" + std::to_string(n) + " resources for it from the Jungle Valley)" : "") + ".";
            }
        }
    }
    // the shaders (and their textures) the new faces use that the level hasn't got; and which of them
    // the game doesn't collide with (its material says so: a04's a_jj_treeleaves is foliage, byte 11
    // after the shader's name 0, against 0x0F for rock and ground)
    size_t extra = 0;
    std::string soft;
    for (uint32_t sh : shaders) {
        studio::Bytes sb, tb;
        if (const leveldata::DsEntry* have = cur.ds.Find("Shaders", sh)) sb = have->data;
        else if (!g_arc.Read("Shaders", sh, sb)) sb.clear();
        size_t e = 0;
        while (e < sb.size() && sb[e]) ++e;
        if (e + 12 <= sb.size() && sb[e + 11] == 0 && sh != 0x1F0F3D51u)
            soft += (soft.empty() ? "" : ", ") + std::string(reinterpret_cast<const char*>(sb.data()), e);
        if (cur.ds.Find("Shaders", sh) || sb.empty()) continue;
        cur.ds.Put("Shaders", sh, sb), ++extra;
        if (e + 47 <= sb.size()) {
            uint32_t th;
            std::memcpy(&th, &sb[e + 43], 4);
            if (th && !cur.ds.Find("Textures", th) && g_arc.Read("Textures", th, tb) && !tb.empty()) cur.ds.Put("Textures", th, tb), ++extra;
        }
    }
    // the copy before this build is kept (Map > Undo the last build puts it back)
    const CopyFiles cf = CopyOf(cur);
    bool backed = false;
    if (cur.fromCopy) {
        studio::MakeDirs(cf.bakDir);
        backed = CopyFileTo(cf.level, cf.bakDir + "level.bin");
        if (backed && GetFileAttributesA(cf.dataset.c_str()) != INVALID_FILE_ATTRIBUTES) backed = CopyFileTo(cf.dataset, cf.bakDir + "dataset.bin");
        else DeleteFileA((cf.bakDir + "dataset.bin").c_str());
    } else {
        DeleteFileA((cf.bakDir + "level.bin").c_str());
        DeleteFileA((cf.bakDir + "dataset.bin").c_str());
        RemoveDirectoryA(cf.bakDir.c_str());
    }
    cur.dirty = true;
    std::string sm;
    if (!cur.SaveCopy(g_arc, sm)) {
        msg = sm;
        return false;
    }
    // read back: the saved files parse as a level and a dataset (a half-written copy would crash the game)
    {
        studio::LevelDoc check;
        if (!check.Open(g_arc, lv->name, lv->hash, false, err) || !check.fromCopy) {
            msg = lv->title + ": the saved copy doesn't read back (" + err + ")" + (backed ? "; Map > Undo the last build puts the one before back." : ".");
            return false;
        }
    }
    std::string skip;
    for (const auto& kv : skipped) skip += (skip.empty() ? "" : ", ") + kv.first + (kv.second > 1 ? " x" + std::to_string(kv.second) : "");
    msg = "Built into " + lv->title + ": " + log + (extra ? ", " + std::to_string(extra) + " shaders/textures brought in" : "") + "." + wlog + " " + sm +
          " Play it from the game's F1 > Tuning > Maps." +
          (soft.empty() ? "" : " Not solid (the game's material for them is see-through, like foliage): " + soft + ".") +
          (skip.empty() ? "" : " Not taken (only brushes, water and lights are): " + skip + ".");
    return true;
}

bool UndoLevelBuild(std::string& msg) {
    const BackdropLevel* lv = CurrentLevel();
    if (!lv || lv->proto) {
        msg = "No game level under the map.";
        return false;
    }
    studio::LevelDoc cur;
    std::string err;
    if (!cur.Open(g_arc, lv->name, lv->hash, false, err)) {
        msg = err;
        return false;
    }
    const CopyFiles cf = CopyOf(cur);
    studio::Bytes lb, db;
    if (!studio::ReadFileAll(cf.bakDir + "level.bin", lb)) {
        msg = "Nothing to undo: there was no edited copy of " + lv->title + " before the last build (Remove the edited copy gives the game its own back).";
        return false;
    }
    const bool hasDs = studio::ReadFileAll(cf.bakDir + "dataset.bin", db);
    bool ok = studio::WriteFileAll(cf.level, lb);
    if (hasDs) ok = ok && studio::WriteFileAll(cf.dataset, db);
    else DeleteFileA(cf.dataset.c_str());
    DeleteFileA((cf.bakDir + "level.bin").c_str());
    DeleteFileA((cf.bakDir + "dataset.bin").c_str());
    RemoveDirectoryA(cf.bakDir.c_str());
    msg = ok ? lv->title + ": the edited copy from before the last build is back." : "Could not write " + cf.level;
    return ok;
}

bool RemoveLevelBuild(std::string& msg) {
    const BackdropLevel* lv = CurrentLevel();
    if (!lv) {
        msg = "No game level under the map.";
        return false;
    }
    studio::LevelDoc cur;
    std::string err;
    if (!cur.Open(g_arc, lv->name, lv->hash, lv->proto, err)) {
        msg = err;
        return false;
    }
    if (!lv->proto) {  // its "before the last build" folder goes too
        const CopyFiles cf = CopyOf(cur);
        DeleteFileA((cf.bakDir + "level.bin").c_str());
        DeleteFileA((cf.bakDir + "dataset.bin").c_str());
        RemoveDirectoryA(cf.bakDir.c_str());
    }
    return cur.DeleteCopy(g_arc, msg);
}

}  // namespace editor
