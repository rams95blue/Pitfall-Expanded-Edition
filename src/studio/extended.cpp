#include "extended.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <set>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "archive.h"
#include "leveldoc.h"
#include "mesh.h"

namespace studio {

const char* const kExtendedName = "ptfextended";
const uint32_t kExtendedBase = 0x47508760u;

namespace {

struct Exhibit {
    const char* level;  // as the level list names it
    uint32_t hash;
    bool proto;
    const char* cls;    // the class, or the start of it
    const char* name;   // the object's name, or "" for the first of its class that uses `with`
    const char* with;   // a resource its closure must hold (the start of the resource's name), or ""
    const char* kin;    // also every resource of its level whose name mentions this (its voice, its cutscene), or ""
    const char* what;   // for the log
    float angle;        // where around the start point (degrees; the level's camera looks along 140), and how far
    float dist;
};

const Exhibit kExhibits[] = {
    {"s58b", 0x5511C46Cu, false, "EIMole", "Mole01", "", "mole", "the mole (a cut enemy that throws dynamite; only in the unused Sled Run variant)", 125, 10},
    {"#b252ee26", 0xB252EE26u, false, "EISavePoint", "SavePoint03", "", "", "the save point object (only in the test level \"0 - jacobm\")", 160, 7},
    {"#8147ea91", 0x8147EA91u, true, "EIParticleEmit", "", "giant_torch", "", "a giant torch flame (only in the Xbox prototype)", 105, 14},
    {"#9316749c", 0x9316749Cu, true, "EIParticleEmit", "", "pf_cin_lightning_spark", "", "lightning sparks from a cut cutscene (only in the Xbox prototype)", 175, 14},
};

bool StartsWith(const leveldata::Bytes& d, const char* s) {
    const size_t n = std::strlen(s);
    for (size_t o = 0; o + n <= d.size() && o < 8; ++o)  // a name, or "TXFL"-style tag + name
        if (std::memcmp(&d[o], s, n) == 0) return true;
    return false;
}

// the ground under (x, y): the highest face of the world model below `z` + 4
float Ground(const Mesh& m, float x, float y, float z) {
    float best = -1e30f;
    for (size_t t = 0; t + 2 < m.index.size(); t += 3) {
        const MeshVertex &a = m.verts[m.index[t]], &b = m.verts[m.index[t + 1]], &c = m.verts[m.index[t + 2]];
        const float d = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
        if (std::fabs(d) < 1e-6f) continue;
        const float u = ((x - a.x) * (c.y - a.y) - (c.x - a.x) * (y - a.y)) / d;
        const float v = ((b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y)) / d;
        if (u < 0 || v < 0 || u + v > 1) continue;
        const float h = a.z + u * (b.z - a.z) + v * (c.z - a.z);
        if (h <= z + 4 && h > best) best = h;
    }
    return best > -1e29f ? best : z;
}


std::string PackRes(const Archive& a) { return a.GameDir() + "mods\\packs\\PTF Extended\\res\\"; }

bool Mentions(const leveldata::Bytes& d, const std::string& word) {
    std::string t(d.begin(), d.begin() + static_cast<long>(std::min<size_t>(d.size(), 200)));
    for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t.find(word) != std::string::npos;
}

}  // namespace

bool ExtendedBuilt(const Archive& a) {
    Bytes b;
    return ReadFileAll(PackRes(a) + "Levels\\" + kExtendedName + ".bin", b);
}

bool RemoveExtended(const Archive& a, std::string& msg) {
    const std::string r = PackRes(a);
    DeleteFileA((r + "Levels\\" + kExtendedName + ".bin").c_str());
    DeleteFileA((r + "Datasets\\" + kExtendedName + ".bin").c_str());
    RemoveDirectoryA((r + "Levels").c_str());
    RemoveDirectoryA((r + "Datasets").c_str());
    RemoveDirectoryA(r.c_str());
    RemoveDirectoryA((a.GameDir() + "mods\\packs\\PTF Extended").c_str());
    msg = std::string(kExtendedName) + " removed.";
    return true;
}

bool BuildExtended(const Archive& a, std::string& log) {
    LevelDoc d;
    d.original = true;  // the game's own 47508760, whatever edits of it there are
    std::string err;
    if (!d.Open(a, "#47508760", kExtendedBase, false, err)) {
        log = "47508760: " + err;
        return false;
    }
    // its cutscenes stay behind: they look their data up by the level's hash, which is a new one here
    // (da919328 crashed at 0x42F2EC as the level started)
    int cuts = 0;
    for (Group& g : d.groups)
        if (g.cls == "EICinematic") cuts += static_cast<int>(g.records.size()), g.records.clear();
    // the start point the game uses: the level's first
    float s[3] = {0, 0, 0};
    for (Ref r : d.All())
        if (d.groups[static_cast<size_t>(r.group)].cls == "EIPlayerStart" && d.Position(r, s)) break;
    Mesh world;
    Bytes wm;
    const bool haveWorld = d.WorldModel(wm) && world.Read(wm.data(), wm.size(), err);
    char line[256];
    std::snprintf(line, sizeof(line), "Start point %.1f %.1f %.1f.\n", s[0], s[1], s[2]);
    log = line;
    int added = 0;
    for (const Exhibit& e : kExhibits) {
        LevelDoc src;
        if (!src.Open(a, e.level, e.hash, e.proto, err)) {
            log += std::string("- ") + e.what + ": " + e.level + " can't be opened (" + err + ").\n";
            continue;
        }
        Ref pick;
        for (int pass = 0; pass < 2 && pick.group < 0; ++pass)  // its own class first, then its kinds (EIParticleEmitDanger...)
            for (Ref r : src.All()) {
                const std::string& cls = src.groups[static_cast<size_t>(r.group)].cls;
                if (pass == 0 ? cls != e.cls : cls.compare(0, std::strlen(e.cls), e.cls) != 0 || cls.find("Spline") != std::string::npos) continue;  // a spline's needs its path
                const Record* x = src.Get(r);
                if (*e.name && x->name != e.name) continue;
                if (*e.with) {
                    bool has = false;
                    for (const leveldata::ResRef& rr : leveldata::Closure(src.ds, x->data, src.hash))
                        if (StartsWith(rr.ent->data, e.with)) has = true;
                    if (!has) continue;
                }
                pick = r;
                break;
            }
        if (pick.group < 0) {
            log += std::string("- ") + e.what + ": not found in " + e.level + ".\n";
            continue;
        }
        const float an = e.angle * 3.14159265f / 180.0f;
        float at[3] = {s[0] + e.dist * std::cos(an), s[1] + e.dist * std::sin(an), s[2]};
        if (haveWorld) at[2] = Ground(world, at[0], at[1], s[2]);
        std::string l;
        const Ref n = d.Import(src, pick, at, l);
        if (n.group >= 0 && *e.kin) {
            // its kin: what its level's scripts and cutscenes give it (voice lines, animations)
            size_t k = 0;
            for (const leveldata::DsSection& sec : src.ds.sections) {
                // not its level's scripts: they name that level's objects (the mole's TNT targets), and a
                // script whose names aren't there crashes the load (0x6B3FA3, ptfextended's first build)
                if (sec.name == "Levels" || sec.name == "Scripts") continue;
                for (const leveldata::DsEntry& en : sec.entries) {
                    if (!Mentions(en.data, e.kin)) continue;
                    for (const leveldata::ResRef& rr : leveldata::Closure(src.ds, en.data, src.hash))
                        if (rr.sec->name != "Scripts" && !d.ds.Find(rr.sec->name.c_str(), rr.ent->hash)) d.ds.Put(rr.sec->name.c_str(), rr.ent->hash, rr.ent->data), ++k;
                    if (!d.ds.Find(sec.name.c_str(), en.hash)) d.ds.Put(sec.name.c_str(), en.hash, en.data), ++k;
                }
            }
            l += " With it " + std::to_string(k) + " more of its own (voice lines, animations).";
        }
        log += std::string(n.group >= 0 ? "+ " : "- ") + e.what + ": " + l + "\n";
        if (n.group >= 0) ++added;
    }
    if (!added) {
        log += "Nothing could be brought in; nothing saved.";
        return false;
    }
    // saved as a level of its own: the level file, and the dataset carrying it, under ptfextended
    const uint32_t h = Crc32Upper(kExtendedName);
    const Bytes level = d.BuildLevel();
    leveldata::Dataset ds = d.ds;
    ds.Put("Levels", h, level);
    // the world model goes under the new level's hash too: the level looks its world up by its own
    // hash (without it, a null model at 0x6B3FA3 while loading)
    if (const leveldata::DsEntry* w = ds.Find("Models", kExtendedBase)) {
        const Bytes copy = w->data;
        ds.Put("Models", h, copy);
    }
    const std::string r = PackRes(a);
    MakeDirs(r + "Levels\\");
    MakeDirs(r + "Datasets\\");
    const bool ok = WriteFileAll(r + "Levels\\" + kExtendedName + ".bin", level) && WriteFileAll(r + "Datasets\\" + kExtendedName + ".bin", ds.Build());
    log += ok ? std::string("Saved as ") + kExtendedName + " (Game\\mods\\packs\\PTF Extended). In the game: F1 > Tuning > Maps > Play ptfextended."
              : "Could not write " + r;
    return ok;
}

}  // namespace studio
