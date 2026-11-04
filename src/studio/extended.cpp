#include "extended.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../mapcore/compile.h"
#include "../mapcore/mapfile.h"
#include "archive.h"
#include "leveldoc.h"

namespace studio {

const char* const kExtendedName = "ptfextended";
const uint32_t kExtendedBase = 0xE9809967u;  // the gym: its dataset, its level's lights and start

namespace {

// ---------------------------------------------------------------- what the map shows
// One line per piece of cut content: it gets a pad of its own, in rows of 5 in front of the start.
// To add one: the level it is in (story / unused name or "#hash"; the prototype's by hash), its class
// (or the start of it), its name or "" for the first of that class whose needs hold `with`, and
// `kin` to bring the rest of its own along (resources of its level whose name mentions it).
struct Exhibit {
    const char* level;
    uint32_t hash;
    bool proto;
    const char* cls;
    const char* name;
    const char* with;
    const char* kin;
    const char* what;
    float lift;  // game units above the pad's top (effects hang in the air)
    bool wall;   // a wall at the pad's back, the object against it (a lever)
    // an effect no object of its level shows (only in its dataset): the object above (an emitter) shows
    // it instead of its own particle type, brought from `swapLevel`
    uint32_t swapFrom = 0, swapTo = 0;
    const char* swapLevel = nullptr;
    uint32_t swapHash = 0;
};

const Exhibit kExhibits[] = {
    {"s58b", 0x5511C46Cu, false, "EIMole", "Mole01", "", "mole", "the mole (a cut enemy that throws dynamite; only in the unused Sled Run variant)", 0, false},
    {"#b252ee26", 0xB252EE26u, false, "EISavePoint", "SavePoint03", "", "", "the save point lever (only in the test level \"0 - jacobm\")", 0, true},
    {"#8147ea91", 0x8147EA91u, true, "EIParticleEmit", "", "giant_torch", "", "a giant torch flame (only in the Xbox prototype)", 0.5f, false},
    {"#9316749c", 0x9316749Cu, true, "EIParticleEmit", "", "pf_cin_lightning_spark", "", "lightning sparks from a cut cutscene (only in the Xbox prototype)", 2, false},
    {"#8147ea91", 0x8147EA91u, true, "EIParticleEmit", "", "giant_torch", "", "a small flame geyser (only in the Xbox prototype, where nothing shows it)", 0.2f, false,
     0xEB682F2Du, 0xC75171A7u, "#cfd2fe10", 0xCFD2FE10u},
    {"#3e7ee822", 0x3E7EE822u, true, "EI", "", "Breakable_Icicle_Platform_A", "", "a falling icicle platform (only in the Xbox prototype)", 0, false},
    {"#b8d5ce86", 0xB8D5CE86u, true, "EI", "", "Pillar_Chunk_206", "", "a breakable pillar (only in the Xbox prototype)", 0, false},
};
const int kCount = sizeof(kExhibits) / sizeof(kExhibits[0]);

// ---------------------------------------------------------------- the map (editor units: inches)
const double kPad = 72, kPadH = 12, kHalf = 1440;  // pads 6 x 6 x 1 game units; the plane 240 x 240
const double kSpawn[2] = {7.31, 95.32};              // where the gym's start puts Harry (compile.h Options)

// pads in rows of 5 in front of the start (the gym's camera looks along -y from behind Harry), 10
// game units apart, the first row 8 ahead, each next one 12 further
const int kPerRow = 5;
void PadAt(int i, double& x, double& y) {
    const int row = i / kPerRow, col = i % kPerRow;
    const int inRow = std::min(kPerRow, kCount - row * kPerRow);
    x = (col - (inRow - 1) / 2.0) * 120.0;
    y = -96.0 - row * 144.0;
}

void Box(std::string& s, double x0, double y0, double z0, double x1, double y1, double z1, const char* mat) {
    char b[1200];
    std::snprintf(b, sizeof(b),
                  "{\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1\n"
                  "}\n",
                  x0, y0, z0, x0, y0 - 1, z0, x0, y0, z0 - 1, mat,  // x min (planes as the editor writes them)
                  x0, y0, z0, x0 + 1, y0, z0, x0, y0, z0 - 1, mat,  // y min
                  x0, y0, z0, x0 + 1, y0, z0, x0, y0 + 1, z0, mat,  // z min
                  x1, y1, z1, x1, y1 + 1, z1, x1, y1, z1 - 1, mat,  // x max
                  x1, y1, z1, x1 - 1, y1, z1, x1, y1, z1 - 1, mat,  // y max
                  x1, y1, z1, x1 + 1, y1, z1, x1, y1 - 1, z1, mat);  // z max
    s += b;
}

std::string MapText() {
    std::string s =
        "// ptfextended: made by the launcher (src/studio/extended.cpp)\n{\n\"classname\" \"worldspawn\"\n\"mapversion\" \"220\"\n"
        "\"_ambient\" \"90 90 95\"\n";
    Box(s, -kHalf, -kHalf, -32, kHalf, kHalf, 0, "gym_grass");  // the plane
    for (int i = 0; i < kCount; ++i) {
        double x, y;
        PadAt(i, x, y);
        Box(s, x - kPad / 2, y - kPad / 2, 0, x + kPad / 2, y + kPad / 2, kPadH, "c00_ws_rockwall");
        if (kExhibits[i].wall)  // at the pad's back (away from the start), for an object made to sit on one
            Box(s, x - kPad / 2, y - kPad / 2 - 24, 0, x + kPad / 2, y - kPad / 2, kPadH + 120, "c00_ws_rockwall");
    }
    // a low rim around the plane, so its edge is seen
    Box(s, -kHalf, -kHalf, 0, kHalf, -kHalf + 48, 24, "c00_ws_rockwall");
    Box(s, -kHalf, kHalf - 48, 0, kHalf, kHalf, 24, "c00_ws_rockwall");
    Box(s, -kHalf, -kHalf + 48, 0, -kHalf + 48, kHalf - 48, 24, "c00_ws_rockwall");
    Box(s, kHalf - 48, -kHalf + 48, 0, kHalf, kHalf - 48, 24, "c00_ws_rockwall");
    s += "}\n{\n\"classname\" \"info_player_start\"\n\"origin\" \"0 0 24\"\n\"angle\" \"90\"\n}\n";
    return s;
}

std::string PackRes(const Archive& a) { return a.GameDir() + "mods\\packs\\PTF Extended\\res\\"; }

bool StartsWith(const leveldata::Bytes& d, const char* s) {
    const size_t n = std::strlen(s);
    for (size_t o = 0; o + n <= d.size() && o < 8; ++o)  // a name, or "TXFL"-style tag + name
        if (std::memcmp(&d[o], s, n) == 0) return true;
    return false;
}
bool Mentions(const leveldata::Bytes& d, const std::string& word) {
    std::string t(d.begin(), d.begin() + static_cast<long>(std::min<size_t>(d.size(), 200)));
    for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t.find(word) != std::string::npos;
}

Ref FindExhibit(const LevelDoc& src, const Exhibit& e) {
    for (int pass = 0; pass < 2; ++pass)  // its own class first, then its kinds (EIParticleEmitDanger...)
        for (Ref r : src.All()) {
            const std::string& cls = src.groups[static_cast<size_t>(r.group)].cls;
            if (pass == 0 ? cls != e.cls : cls.compare(0, std::strlen(e.cls), e.cls) != 0 || cls.find("Spline") != std::string::npos)
                continue;  // a spline emitter needs its path
            const Record* x = src.Get(r);
            if (*e.name && x->name != e.name) continue;
            if (*e.with) {
                bool has = false;
                for (const leveldata::ResRef& rr : leveldata::Closure(src.ds, x->data, src.hash))
                    if (StartsWith(rr.ent->data, e.with)) has = true;
                if (!has) continue;
            }
            return r;
        }
    return {};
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
    // 1. the map: a plane, a pad per exhibit, compiled like the Map Editor's maps (on the gym's level)
    mapcore::Map m;
    std::string err;
    if (!mapcore::Parse(MapText(), m, err)) {
        log = "the map: " + err;
        return false;
    }
    Bytes gymLevel, gymDs;
    if (!a.ReadOriginal("Levels", kExtendedBase, gymLevel) || !a.ReadOriginal("Datasets", kExtendedBase, gymDs)) {
        log = "the test map (gym) isn't in the game's archives";
        return false;
    }
    mapcore::Options o;
    Bytes model, level;
    std::string clog;
    if (!mapcore::CompileLevel(m, kExtendedName, gymLevel, false, o, model, level, clog, err)) {
        log = "compiling the map: " + err;
        return false;
    }
    // 2. its dataset: the gym's (what the gym's start, lights and HUD need), the gym's field out, the
    //    new world in under the level's name
    const uint32_t h = Crc32Upper(kExtendedName);
    leveldata::Dataset ds;
    if (!ds.Parse(gymDs.data(), gymDs.size())) {
        log = "the gym's dataset can't be read";
        return false;
    }
    if (leveldata::DsSection* lv = ds.Section("Levels")) lv->entries.clear();
    if (leveldata::DsSection* ms = ds.Section("Models"))
        for (size_t i = ms->entries.size(); i-- > 0;)
            if (ms->entries[i].hash == kExtendedBase) ms->entries.erase(ms->entries.begin() + static_cast<long>(i));
    ds.name = kExtendedName;
    ds.Put("Models", h, model);
    ds.Put("Levels", h, level);
    LevelDoc d;
    if (!d.OpenData(kExtendedName, h, ds.Build(), level, err)) {
        log = "the built level: " + err;
        return false;
    }
    log = "Map: a plane with " + std::to_string(kCount) + " pads.\n";
    // 3. the cut content, one piece per pad
    int added = 0;
    for (int i = 0; i < kCount; ++i) {
        const Exhibit& e = kExhibits[i];
        LevelDoc src;
        src.original = true;
        if (!src.Open(a, e.level, e.hash, e.proto, err)) {
            log += std::string("- ") + e.what + ": " + e.level + " can't be opened (" + err + ").\n";
            continue;
        }
        const Ref pick = FindExhibit(src, e);
        if (pick.group < 0) {
            log += std::string("- ") + e.what + ": not found in " + e.level + ".\n";
            continue;
        }
        double x, y;
        PadAt(i, x, y);
        if (e.wall) y -= kPad / 2 - 6;  // against the wall
        const float at[3] = {static_cast<float>(kSpawn[0] + x * o.scale), static_cast<float>(kSpawn[1] + y * o.scale),
                             static_cast<float>(kPadH * o.scale + e.lift)};  // the start's feet (24 below it) on the plane, at the spawn
        std::string l;
        const Ref n = d.Import(src, pick, at, l);
        if (n.group >= 0 && *e.kin) {
            // its own: what its level's scripts and cutscenes give it (voice lines, animations). Not
            // that level's scripts: they name its objects, and a script naming missing ones crashes
            // the load (0x6B3FA3)
            size_t k = 0;
            for (const leveldata::DsSection& sec : src.ds.sections) {
                if (sec.name == "Levels" || sec.name == "Scripts") continue;
                for (const leveldata::DsEntry& en : sec.entries) {
                    if (!Mentions(en.data, e.kin)) continue;
                    for (const leveldata::ResRef& rr : leveldata::Closure(src.ds, en.data, src.hash))
                        if (rr.sec->name != "Scripts" && !d.ds.Find(rr.sec->name.c_str(), rr.ent->hash))
                            d.ds.Put(rr.sec->name.c_str(), rr.ent->hash, rr.ent->data), ++k;
                    if (!d.ds.Find(sec.name.c_str(), en.hash)) d.ds.Put(sec.name.c_str(), en.hash, en.data), ++k;
                }
            }
            l += " With it " + std::to_string(k) + " more of its own (voice lines, animations).";
        }
        if (n.group >= 0 && e.swapFrom) {  // another particle type on this emitter
            LevelDoc other;
            other.original = true;
            const leveldata::DsEntry* pt = nullptr;
            if (other.Open(a, e.swapLevel, e.swapHash, true, err))
                if (const leveldata::DsSection* sec = other.ds.Section("ParticleTypes"))
                    for (const leveldata::DsEntry& en : sec->entries)
                        if (en.hash == e.swapTo) pt = &en;
            Bytes& rec = d.groups[static_cast<size_t>(n.group)].records[static_cast<size_t>(n.record)].data;
            int swapped = 0;
            for (size_t k = 4; pt && k + 4 <= rec.size(); ++k) {
                uint32_t v;
                std::memcpy(&v, &rec[k], 4);
                if (v == e.swapFrom) std::memcpy(&rec[k], &e.swapTo, 4), ++swapped;
            }
            if (pt && swapped) {
                for (const leveldata::ResRef& rr : leveldata::Closure(other.ds, pt->data, other.hash))
                    if (!d.ds.Find(rr.sec->name.c_str(), rr.ent->hash)) d.ds.Put(rr.sec->name.c_str(), rr.ent->hash, rr.ent->data);
                if (!d.ds.Find("ParticleTypes", pt->hash)) d.ds.Put("ParticleTypes", pt->hash, pt->data);
                l += " Its effect swapped for the one from " + std::string(e.swapLevel) + ".";
            } else {
                l += " (the effect to swap in wasn't found: it shows its own)";
            }
        }
        log += std::string(n.group >= 0 ? "+ " : "- ") + e.what + ": " + l + "\n";
        if (n.group >= 0) ++added;
    }
    // 4. saved as a level of its own
    const Bytes outLevel = d.BuildLevel();
    leveldata::Dataset out = d.ds;
    out.Put("Levels", h, outLevel);
    const std::string r = PackRes(a);
    MakeDirs(r + "Levels\\");
    MakeDirs(r + "Datasets\\");
    const bool ok = WriteFileAll(r + "Levels\\" + kExtendedName + ".bin", outLevel) && WriteFileAll(r + "Datasets\\" + kExtendedName + ".bin", out.Build());
    log += ok ? std::to_string(added) + " of " + std::to_string(kCount) + " brought in. Saved as " + kExtendedName +
                    " (Game\\mods\\packs\\PTF Extended). In the game: F1 > Tuning > Maps > Play ptfextended."
              : "Could not write " + r;
    return ok;
}

}  // namespace studio
