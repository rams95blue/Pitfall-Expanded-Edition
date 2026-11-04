// Map files: the editor's phases 2 and 3.
//
// Phase 2, saving: the map's level file (resmod: the current one, so earlier saves are kept) is
// parsed (leveldata::LevelFile), the moved instances' positions are written into their records,
// deleted records are cut out, added ones (copies of an existing record, renamed, at a new spot)
// are appended to their class's group, and the result goes to Game\mods\res\Levels\<map>.bin and,
// live, into the game's index (resmod::Replace, which also updates the copy inside the map's
// dataset), so reloading the map shows it. Records carry no length: a group is cut where the
// records of the map's known instances (their hashes, from the running level) start.
//
// Phase 3, new maps: u01..u08 are reserved in the archive index at start-up (it can't grow later).
// A new map is the test map's field (its world model, sky and lighting) with no objects, in a
// dataset copied from the test map's (so every character of its cast and every object class of the
// gym can be added); objects are placed with the editor's Add / Duplicate and saved like any map.
#include "mapedit.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <set>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "leveldata.h"
#include "../mapcore/compile.h"
#include "debugbox_data.h"
#include "resmod.h"
#include "testscene.h"

namespace mapedit {
bool RebuildWorldDataset(const std::string& map, const Bytes& level);

namespace {

const uint32_t kGym = 0xE9809967;
const int kSlots = 8;

std::string ResDir(const char* section = "Levels") {
    std::string d = ConfigPath();
    d = d.substr(0, d.find_last_of("\\/") + 1) + "mods\\res\\" + section + "\\";
    return d;
}
void MakeDirs() {
    std::string d = ConfigPath();
    d = d.substr(0, d.find_last_of("\\/") + 1);
    CreateDirectoryA((d + "mods").c_str(), nullptr);
    CreateDirectoryA((d + "mods\\res").c_str(), nullptr);
    CreateDirectoryA((d + "mods\\res\\Levels").c_str(), nullptr);
    CreateDirectoryA((d + "mods\\res\\Datasets").c_str(), nullptr);
}

bool WriteFileAll(const std::string& path, const Bytes& b);
bool IsSlot(const std::string& map) { return map.size() == 3 && map[0] == 'u' && std::isdigit(static_cast<unsigned char>(map[1])); }

// Objects added to a story map come from the test map (its own classes, or the cast built from
// other levels): their resources (model, skeleton, animations, sounds, QuickData...) are copied
// into the map's dataset too, or the game would create them without a model or not at all. Only
// missing resources are added; one the map already has under the same hash is left alone.
bool MergeResources(const std::string& map, uint32_t levelHash, const std::vector<Added>& adds, const Bytes& level, std::string& note) {
    if (RebuildWorldDataset(map, level)) return true;  // a map with its own world: dataset made from its objects
    if (adds.empty() || levelHash == kGym || IsSlot(map)) return true;
    Bytes srcB, dstB;
    if (!testscene::GymDataset(srcB) && !resmod::ReadOriginal("Datasets", kGym, srcB)) return false;
    if (!resmod::ReadCurrent("Datasets", levelHash, dstB)) return false;
    leveldata::Dataset src, dst;
    if (!src.Parse(srcB.data(), srcB.size()) || !dst.Parse(dstB.data(), dstB.size())) return false;
    size_t added = 0, bytes = 0;
    for (const Added& a : adds) {
        for (const auto& r : leveldata::Closure(src, a.rec, kGym)) {
            if (dst.Find(r.sec->name.c_str(), r.ent->hash)) continue;
            dst.Put(r.sec->name.c_str(), r.ent->hash, r.ent->data);
            ++added;
            bytes += r.ent->data.size();
        }
    }
    dst.Put("Levels", levelHash, level);
    const Bytes out = dst.Build();
    MakeDirs();
    WriteFileAll(ResDir("Datasets") + map + ".bin", out);
    if (!resmod::Replace("Datasets", levelHash, out)) return false;
    char b[96];
    std::snprintf(b, sizeof(b), "; %u resources (%u KB) copied into the map's data", static_cast<unsigned>(added),
                  static_cast<unsigned>(bytes / 1024));
    note = b;
    LOG("mapedit: %s: %u resources (%u bytes) merged into its dataset for the added objects", map.c_str(), static_cast<unsigned>(added),
        static_cast<unsigned>(bytes));
    return true;
}
bool WriteFileAll(const std::string& path, const Bytes& b) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const BOOL ok = WriteFile(h, b.data(), static_cast<DWORD>(b.size()), &put, nullptr);
    CloseHandle(h);
    return ok && put == b.size();
}
bool ReadFileAll(const std::string& path, Bytes& b) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    b.resize(GetFileSize(h, nullptr));
    DWORD got = 0;
    const BOOL ok = b.empty() || ReadFile(h, b.data(), static_cast<DWORD>(b.size()), &got, nullptr);
    CloseHandle(h);
    return ok;
}

uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// a name right after a hash that hashes to it (0 if none)
size_t NameLen(const uint8_t* p, size_t n, uint32_t hash) {
    size_t e = 0;
    while (e < n && e < 64 && p[e] >= 32 && p[e] < 127) ++e;
    if (e == 0 || e >= n || p[e] != 0) return 0;
    return leveldata::Crc32Upper(reinterpret_cast<const char*>(p), e) == hash ? e : 0;
}

// Record starts of a group, from the known instance hashes (and named records). True when every
// record was found (count matches), so the boundaries are exact.
bool Split(const leveldata::Group& g, const std::vector<uint32_t>& known, std::vector<size_t>& starts) {
    std::set<size_t> st;
    const uint8_t* d = g.data.data();
    const size_t n = g.data.size();
    std::set<uint32_t> ks(known.begin(), known.end());
    for (size_t i = 0; i + 4 <= n; ++i) {
        const uint32_t v = U32(d + i);
        if (!ks.count(v)) continue;
        if (i == 0 || NameLen(d + i + 4, n - i - 4, v) || g.count == 1) st.insert(i);
    }
    // unnamed records: a known hash anywhere counts if the group can't be told otherwise
    if (st.size() < g.count) {
        for (size_t i = 0; i + 4 <= n; ++i)
            if (ks.count(U32(d + i))) st.insert(i);
    }
    starts.assign(st.begin(), st.end());
    return starts.size() == g.count;
}

size_t RecordEnd(const leveldata::Group& g, const std::vector<size_t>& starts, size_t start) {
    for (size_t s : starts)
        if (s > start) return s;
    return g.data.size();
}

long PositionIn(const uint8_t* rec, size_t n, const float* nearPos) {
    Bytes b(rec, rec + n);
    if (NameLen(rec + 4, n - 4, U32(rec))) return leveldata::PositionAfterName(b);
    if (nearPos) {
        const long p = leveldata::FindPosition(rec, n, nearPos, 3.0f);
        if (p >= 0) return p;
    }
    return leveldata::PositionAfterName(b);  // unnamed: right after the hash
}

std::string UniqueName(const std::string& base, const std::set<uint32_t>& taken) {
    char buf[96];
    for (int i = 1; i < 1000; ++i) {
        std::snprintf(buf, sizeof(buf), "%s_%02d", base.c_str(), i);
        if (!taken.count(leveldata::Crc32Upper(buf))) return buf;
    }
    return base + "_x";
}

// remove the test map's cast (named "EE_...") from a gym level: the cast is added on load
void StripCast(leveldata::LevelFile& lv) {
    for (auto& g : lv.groups) {
        for (;;) {
            const uint8_t* d = g.data.data();
            const size_t n = g.data.size();
            size_t at = static_cast<size_t>(-1), end = n;
            for (size_t i = 0; i + 8 <= n; ++i) {
                const size_t nl = NameLen(d + i + 4, n - i - 4, U32(d + i));
                if (!nl) continue;
                if (at == static_cast<size_t>(-1)) {
                    if (testscene::IsCastName(reinterpret_cast<const char*>(d + i + 4))) at = i;
                } else {
                    end = i;
                    break;
                }
                i += 3 + nl;
            }
            if (at == static_cast<size_t>(-1)) break;
            g.data.erase(g.data.begin() + static_cast<long>(at), g.data.begin() + static_cast<long>(end));
            --g.count;
        }
    }
    lv.groups.erase(std::remove_if(lv.groups.begin(), lv.groups.end(), [](const leveldata::Group& g) { return g.count == 0; }),
                    lv.groups.end());
}

void PatchWorldName(Bytes& level, const char* from, const char* to) {
    // the world tree's root node is named after the map ("gym"); same length only
    if (std::strlen(from) != std::strlen(to)) return;
    const size_t n = std::strlen(from) + 1;
    for (size_t i = 1; i + n <= level.size() && i < 0x4000; ++i)
        if (level[i - 1] == 0xB7 && std::memcmp(&level[i], from, n) == 0) {
            std::memcpy(&level[i], to, n);
            return;
        }
}

bool Publish(const std::string& map, uint32_t levelHash, const Bytes& level, std::string& msg) {
    MakeDirs();
    const std::string path = ResDir() + map + ".bin";
    if (!WriteFileAll(path, level)) {
        msg = "couldn't write " + path;
        return false;
    }
    if (levelHash == kGym && testscene::Ready()) {
        testscene::Rebase(level);  // re-adds the cast and publishes
    } else if (!resmod::Replace("Levels", levelHash, level)) {
        msg = "saved to the mods folder, applies after a restart";
        return true;
    }
    msg = "saved (" + std::to_string(level.size()) + " bytes)";
    LOG("mapedit: %s saved to %s", map.c_str(), path.c_str());
    return true;
}

bool CurrentLevel(uint32_t levelHash, leveldata::LevelFile& lv) {
    Bytes b;
    if (!resmod::ReadCurrent("Levels", levelHash, b)) return false;
    return lv.Parse(b.data(), b.size());
}

}  // namespace

// ---------------------------------------------------------------- phase 2
bool RecordOf(uint32_t levelHash, uint32_t hash, const std::vector<uint32_t>& known, Added& out) {
    leveldata::LevelFile lv;
    if (!CurrentLevel(levelHash, lv)) return false;
    for (const auto& g : lv.groups) {
        std::vector<size_t> starts;
        const bool exact = Split(g, known, starts);
        for (size_t s : starts) {
            if (U32(g.data.data() + s) != hash) continue;
            if (!exact) return false;  // can't tell where it ends
            const size_t e = RecordEnd(g, starts, s);
            out.cls = g.cls;
            out.version = g.version;
            out.rec.assign(g.data.begin() + static_cast<long>(s), g.data.begin() + static_cast<long>(e));
            const size_t nl = NameLen(out.rec.data() + 4, out.rec.size() - 4, hash);
            out.base = nl ? std::string(reinterpret_cast<const char*>(out.rec.data() + 4), nl) : g.cls.substr(2);
            return true;
        }
    }
    return false;
}

std::vector<Added> Palette(uint32_t levelHash) {
    (void)levelHash;
    std::vector<Added> out;
    // the gym's own classes (its original file: every record there is known by count or name)
    Bytes b;
    leveldata::LevelFile lv;
    if (resmod::ReadOriginal("Levels", kGym, b) && lv.Parse(b.data(), b.size())) {
        for (const auto& g : lv.groups) {
            Added a;
            a.cls = g.cls;
            a.version = g.version;
            size_t len = leveldata::FirstRecordSize(g);
            if (!len && g.count && g.data.size() % g.count == 0) len = g.data.size() / g.count;  // fixed-size records
            if (!len || g.cls == "EIEffector" || g.cls == "EIAreaBox") continue;
            a.rec.assign(g.data.begin(), g.data.begin() + static_cast<long>(len));
            const size_t nl = NameLen(a.rec.data() + 4, a.rec.size() - 4, U32(a.rec.data()));
            a.base = nl ? std::string(reinterpret_cast<const char*>(a.rec.data() + 4), nl) : g.cls.substr(2);
            out.push_back(a);
        }
    }
    for (const auto& c : testscene::Cast()) {
        Added a;
        a.cls = c.cls;
        a.version = c.version;
        a.rec = c.rec;
        a.base = c.name.substr(3);  // without "EE_"
        out.push_back(a);
    }
    return out;
}

bool Save(const std::string& map, uint32_t levelHash, const Pending& p, const std::vector<uint32_t>& known, std::string& msg) {
    leveldata::LevelFile lv;
    if (!CurrentLevel(levelHash, lv)) {
        msg = "this map's level file isn't readable";
        return false;
    }
    std::set<uint32_t> taken(known.begin(), known.end());
    int moved = 0, removed = 0, added = 0, missed = 0;
    // moves and deletes, group by group (deletes from the end so offsets stay valid)
    for (auto& g : lv.groups) {
        std::vector<size_t> starts;
        const bool exact = Split(g, known, starts);
        std::vector<std::pair<size_t, size_t>> cut;
        for (size_t s : starts) {
            const uint32_t h = U32(g.data.data() + s);
            const size_t e = RecordEnd(g, starts, s);
            auto mv = p.moves.find(h);
            if (mv != p.moves.end()) {
                auto lp = p.loadPos.find(h);
                const long po = PositionIn(g.data.data() + s, e - s, lp != p.loadPos.end() ? lp->second.v : nullptr);
                if (po >= 0) std::memcpy(g.data.data() + s + po, mv->second.v, 12), ++moved;
                else ++missed;
            }
            if (std::find(p.deletes.begin(), p.deletes.end(), h) != p.deletes.end()) {
                if (!exact) ++missed;  // the record's end isn't certain: don't cut
                else cut.push_back({s, e});
            }
        }
        for (auto it = cut.rbegin(); it != cut.rend(); ++it) {
            g.data.erase(g.data.begin() + static_cast<long>(it->first), g.data.begin() + static_cast<long>(it->second));
            --g.count;
            ++removed;
        }
    }
    lv.groups.erase(std::remove_if(lv.groups.begin(), lv.groups.end(), [](const leveldata::Group& g) { return g.count == 0; }),
                    lv.groups.end());
    if (levelHash == kGym) StripCast(lv);
    for (const Added& a : p.adds) {
        const std::string name = UniqueName(a.base, taken);
        taken.insert(leveldata::Crc32Upper(name.c_str()));
        const Bytes rec = leveldata::RenameRecord(a.rec, name.c_str(), a.pos.v);
        leveldata::Group* g = lv.Find(a.cls.c_str());
        if (!g) {
            leveldata::Group ng;
            ng.cls = a.cls;
            ng.version = a.version;
            lv.groups.push_back(ng);
            g = &lv.groups.back();
        }
        g->data.insert(g->data.end(), rec.begin(), rec.end());
        ++g->count;
        ++added;
    }
    std::sort(lv.groups.begin(), lv.groups.end(), [](const leveldata::Group& a, const leveldata::Group& b) { return a.cls < b.cls; });
    const Bytes out = lv.Build();
    std::string note;
    // story maps: the objects added now need their resources there (earlier saves merged theirs)
    if (!MergeResources(map, levelHash, p.adds, out, note)) LOG("mapedit: %s: could not merge resources for the added objects", map.c_str());
    if (!Publish(map, levelHash, out, msg)) return false;
    msg += note;
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%d moved, %d added, %d removed%s. ", moved, added, removed, missed ? " (some records not found)" : "");
    msg = buf + msg;
    return true;
}

bool Revert(const std::string& map, uint32_t levelHash, std::string& msg) {
    if (IsSlot(map)) {
        msg = "new maps have no original: use Delete map";
        return false;
    }
    DeleteFileA((ResDir() + map + ".bin").c_str());
    DeleteFileA((ResDir("Datasets") + map + ".bin").c_str());
    Bytes orig;
    if (!resmod::ReadOriginal("Levels", levelHash, orig)) {
        msg = "original not readable";
        return false;
    }
    if (levelHash == kGym && testscene::Ready()) testscene::Rebase(orig);
    else resmod::Revert("Levels", levelHash);
    msg = "back to the original; reload the map";
    return true;
}

std::vector<std::pair<uint32_t, std::string>> Names(uint32_t levelHash) {
    std::vector<std::pair<uint32_t, std::string>> out;
    leveldata::LevelFile lv;
    if (!levelHash || !CurrentLevel(levelHash, lv)) return out;
    for (const auto& g : lv.groups) {
        const uint8_t* d = g.data.data();
        const size_t n = g.data.size();
        for (size_t i = 0; i + 6 < n; ++i) {
            if (d[i + 4] < 32 || d[i + 4] >= 127) continue;
            const size_t l = NameLen(d + i + 4, n - i - 4, U32(d + i));
            if (l < 2) continue;
            out.push_back({U32(d + i), std::string(reinterpret_cast<const char*>(d + i + 4), l)});
            i += 4 + l;
        }
    }
    return out;
}

// ---------------------------------------------------------------- edits of the story maps
namespace {
uint32_t CrcUpper(const std::string& s) {
    uint32_t c = 0xFFFFFFFFu;
    for (char ch : s) {
        c ^= static_cast<uint8_t>(std::toupper(static_cast<unsigned char>(ch)));
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}
// a story map's name: a letter, 2-3 digits, maybe a letter (a03, a100, a03b); not u01..u08 (new
// maps) nor gym (the test map, where the map compiler writes)
bool IsStoryMap(const std::string& n) {
    if (n.size() < 3 || n.size() > 5 || !std::islower(static_cast<unsigned char>(n[0])) || n[0] == 'u') return false;
    size_t i = 1, d = 0;
    while (i < n.size() && std::isdigit(static_cast<unsigned char>(n[i]))) ++i, ++d;
    if (d < 2 || d > 3) return false;
    if (i < n.size() && std::islower(static_cast<unsigned char>(n[i]))) ++i;
    return i == n.size();
}
}  // namespace

std::vector<std::string> EditedMaps() {
    std::vector<std::string> out;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((ResDir() + "*.bin").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        std::string n = fd.cFileName;
        n = n.substr(0, n.size() - 4);
        for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (IsStoryMap(n)) out.push_back(n);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

int RevertAll(std::string& msg) {
    int n = 0;
    std::string one;
    for (const std::string& m : EditedMaps())
        if (Revert(m, CrcUpper(m), one)) ++n;
    char b[96];
    std::snprintf(b, sizeof(b), "%d map(s) back to the original; reload the map you're in", n);
    msg = b;
    LOG("mapedit: %d map edit(s) reverted", n);
    return n;
}

void DropTemporary(const char* when) {
    if (!g_cfg.tempMapEdits) return;
    int n = 0;
    for (const std::string& m : EditedMaps()) {
        DeleteFileA((ResDir() + m + ".bin").c_str());
        DeleteFileA((ResDir("Datasets") + m + ".bin").c_str());
        ++n;
    }
    if (n) LOG("mapedit: temporary map edits: %d map(s) back to the original (%s)", n, when);
}

bool HasSaved(const std::string& map) { return GetFileAttributesA((ResDir() + map + ".bin").c_str()) != INVALID_FILE_ATTRIBUTES; }

// ---------------------------------------------------------------- phase 3
int SlotCount() { return kSlots; }
std::string SlotName(int i) {
    char b[8];
    std::snprintf(b, sizeof(b), "u%02d", i + 1);
    return b;
}
bool SlotExists(int i) { return HasSaved(SlotName(i)) || HasWorldFile(i); }

namespace {
Bytes g_placeholder(2048, 0);

// ---------------------------------------------------------------- brush worlds (phase 4)
// A map can have a world of its own: a brush map in Game\mods\maps\<map>.map (Valve 220, the format
// of TrenchBroom and of both map editors: F1 > Maps and the launcher's Maps tab), compiled here by
// src/mapcore (the C++ twin of tools/mapc) into the map's world model and the static part of its
// level file. The objects stay in the level file (Game\mods\res\Levels\<map>.bin, edited with
// F1 > Objects): a recompile keeps them. Worlds go to the new-map slots u01..u08 and to "box", the
// debug box, whose built-in source (debugbox_data.h) is used while there is no box.map.
const uint32_t kBox = 0x9E0E0AB0;  // "box"
const uint32_t kWaterDonor = 0xDEDA69BC;  // "a100": func_water copies its water (see ApplyWaters)
constexpr int kWorlds = kSlots + 1;
struct World {
    bool on = false;
    Bytes model, level;
    std::string log;
};
World g_world[kWorlds];
bool g_boxLoose = false;  // the player's own mods\res box files (tools/mapc --name box) are in use

std::string MapsDir() {
    std::string d = ConfigPath();
    return d.substr(0, d.find_last_of("\\/") + 1) + "mods\\maps\\";
}
bool FileExists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// the dataset of a map: the test map's (its cast's resources included, so their objects can be
// added), under the map's name, with its level, and with its own world when it has one
// A map with a world of its own gets the gym's original dataset (lean: it loads in seconds) plus
// whatever its objects need from the test map's cast (leveldata::Closure over its records).
// the sky a map asks for: 0 the gym's, kNoSky none, else the level whose sky it takes
const uint32_t kNoSky = 0xFFFFFFFFu;
uint32_t SkyOf(int i) {
    mapcore::Map m;
    std::string err;
    if (!WorldSource(i, m, err)) return 0;
    const mapcore::Entity* w = m.Find("worldspawn");
    const char* s = w ? w->Get("ptle_sky") : nullptr;
    if (!s || !*s) return 0;
    if (lstrcmpiA(s, "none") == 0) return kNoSky;
    return s[0] == '#' ? static_cast<uint32_t>(std::strtoul(s + 1, nullptr, 16)) : leveldata::Crc32Upper(s);
}
// the sky models' hashes in a level's description (levels.qdp, QuickData 6FD2A39F: the LevelDescription
// rows, 0xD0 bytes each, +4 the level hash), read from the archive (the game's own table isn't up yet)
bool SkyModels(uint32_t level, uint32_t out[3]) {
    Bytes q;
    if (!resmod::ReadOriginal("QuickDatas", 0x6FD2A39F, q) || q.size() < 0x18) return false;
    const uint32_t dataOfs = *reinterpret_cast<const uint32_t*>(&q[4]), dataSize = *reinterpret_cast<const uint32_t*>(&q[8]);
    for (uint32_t p = dataOfs; p + 0xD0 <= dataOfs + dataSize && p + 0xD0 <= q.size(); p += 4)
        if (*reinterpret_cast<const uint32_t*>(&q[p + 4]) == level && *reinterpret_cast<const uint32_t*>(&q[p + 8]) == level &&
            *reinterpret_cast<const uint32_t*>(&q[p + 0x20]) == level) {
            std::memcpy(out, &q[p + 0x14], 12);
            return true;
        }
    return false;
}

bool MapDataset(int i, const Bytes& level, const Bytes* model, Bytes& out) {
    Bytes base;
    if (model ? !resmod::ReadOriginal("Datasets", kGym, base) : (!testscene::GymDataset(base) && !resmod::ReadOriginal("Datasets", kGym, base)))
        return false;
    leveldata::Dataset ds;
    if (!ds.Parse(base.data(), base.size())) return false;
    if (model) {
        leveldata::LevelFile lf;
        Bytes castB, seed;
        leveldata::Dataset cast;
        if (lf.Parse(level.data(), level.size()) && !lf.groups.empty() && testscene::GymDataset(castB) && cast.Parse(castB.data(), castB.size())) {
            for (const leveldata::Group& g : lf.groups) seed.insert(seed.end(), g.data.begin(), g.data.end());
            size_t n = 0;
            for (const auto& r : leveldata::Closure(cast, seed, kGym)) {
                if (ds.Find(r.sec->name.c_str(), r.ent->hash)) continue;
                ds.Put(r.sec->name.c_str(), r.ent->hash, r.ent->data);
                ++n;
            }
            if (n) LOG("mapedit: %s: %u resources from the test map's cast for its objects", WorldName(i).c_str(), static_cast<unsigned>(n));
        }
    }
    {
        // water: what the Jungle Valley's water needs (waterdata.qdp and the textures it names)
        leveldata::LevelFile lf;
        Bytes donorB;
        leveldata::Dataset donor;
        const leveldata::Group* wg = lf.Parse(level.data(), level.size()) ? lf.Find("EIWaterType") : nullptr;
        if (wg && wg->count && resmod::ReadOriginal("Datasets", kWaterDonor, donorB) && donor.Parse(donorB.data(), donorB.size())) {
            size_t n = 0;
            for (const auto& r : leveldata::Closure(donor, wg->data, kWaterDonor)) {
                if (ds.Find(r.sec->name.c_str(), r.ent->hash)) continue;
                ds.Put(r.sec->name.c_str(), r.ent->hash, r.ent->data);
                ++n;
            }
            LOG("mapedit: %s: %u resources for its water from the Jungle Valley", WorldName(i).c_str(), static_cast<unsigned>(n));
        }
    }
    {
        // the sky of another level: its sky models and what they use, from that level's dataset
        const uint32_t sky = SkyOf(i);
        uint32_t models[3] = {0, 0, 0};
        Bytes donorB;
        leveldata::Dataset donor;
        if (sky && sky != kNoSky && SkyModels(sky, models) && resmod::ReadOriginal("Datasets", sky, donorB) && donor.Parse(donorB.data(), donorB.size())) {
            Bytes seed(reinterpret_cast<const uint8_t*>(models), reinterpret_cast<const uint8_t*>(models) + 12);
            size_t n = 0;
            for (const auto& r : leveldata::Closure(donor, seed, sky)) {
                if (ds.Find(r.sec->name.c_str(), r.ent->hash)) continue;
                ds.Put(r.sec->name.c_str(), r.ent->hash, r.ent->data);
                ++n;
            }
            for (uint32_t mh : models)  // the models themselves (Closure leaves out the level's own world)
                if (mh && !ds.Find("Models", mh))
                    if (const leveldata::DsEntry* e = donor.Find("Models", mh)) ds.Put("Models", mh, e->data), ++n;
            LOG("mapedit: %s: %u resources for the sky of %08X", WorldName(i).c_str(), static_cast<unsigned>(n), static_cast<unsigned>(sky));
        }
    }
    const std::string name = WorldName(i);
    ds.name = name;
    if (leveldata::DsSection* lv = ds.Section("Levels")) lv->entries.clear();
    const uint32_t h = leveldata::Crc32Upper(name.c_str());
    ds.Put("Levels", h, level);
    if (model) {
        if (leveldata::DsSection* m = ds.Section("Models"))
            m->entries.erase(std::remove_if(m->entries.begin(), m->entries.end(), [](const leveldata::DsEntry& e) { return e.hash == kGym; }),
                             m->entries.end());
        ds.Put("Models", h, *model);
    } else if (const leveldata::DsEntry* w = ds.Find("Models", kGym)) {
        // the world model is looked up by the level's name (0x67CEA0): the gym's field under the
        // slot's name as well
        const Bytes data = w->data;
        ds.Put("Models", h, data);
    }
    out = ds.Build();
    return true;
}

// ---- water (func_water): EIWaterType instances made from the Jungle Valley's (a100) first one, with
// its water's resources (waterdata.qdp, its textures) brought into the map's dataset
bool DonorWaterRecord(Bytes& rec, uint16_t& version) {
    Bytes lv;
    leveldata::LevelFile f;
    if (!resmod::ReadOriginal("Levels", kWaterDonor, lv) || !f.Parse(lv.data(), lv.size())) return false;
    const leveldata::Group* g = f.Find("EIWaterType");
    if (!g || !g->count || g->data.size() % g->count || g->data.size() / g->count != 102) return false;
    rec.assign(g->data.begin(), g->data.begin() + 102);
    version = g->version;
    return true;
}
// the level's water group made again from the map's func_water entities (a recompile replaces it)
void ApplyWaters(const mapcore::Map& m, const std::string& name, Bytes& level) {
    const std::vector<mapcore::Water> ws = mapcore::WatersOf(m, mapcore::Options());
    leveldata::LevelFile f;
    if (!f.Parse(level.data(), level.size())) return;
    const size_t before = f.groups.size();
    f.groups.erase(std::remove_if(f.groups.begin(), f.groups.end(), [](const leveldata::Group& g) { return g.cls == "EIWaterType"; }), f.groups.end());
    if (ws.empty()) {
        if (f.groups.size() != before) level = f.Build();
        return;
    }
    Bytes donor;
    uint16_t ver = 1;
    if (!DonorWaterRecord(donor, ver)) {
        LOG("mapedit: %s: %zu water volume(s) left out: the Jungle Valley's water record isn't readable", name.c_str(), ws.size());
        return;
    }
    leveldata::Group g;
    g.cls = "EIWaterType";
    g.version = ver;
    for (const mapcore::Water& w : ws) {
        Bytes r;
        if (!mapcore::WaterRecord(donor, w, r)) continue;
        g.data.insert(g.data.end(), r.begin(), r.end());
        ++g.count;
        LOG("mapedit: %s: water %s, %.1f x %.1f units, %.1f deep, surface at %.1f %.1f %.1f, type %d", name.c_str(), w.name.c_str(), w.size[0],
            w.size[1], w.size[2], w.pos[0], w.pos[1], w.pos[2], w.type);
    }
    // groups stay in the game's (alphabetical) order
    auto at = std::find_if(f.groups.begin(), f.groups.end(), [](const leveldata::Group& x) { return x.cls > std::string("EIWaterType"); });
    f.groups.insert(at, g);
    level = f.Build();
}

// compile world i: on the map's current level when it already has a world (its objects are kept),
// else on its saved level (a slot made from the gym's field), else on the gym's level without objects
bool CompileWorld(int i, const mapcore::Map& m, bool live, std::string& msg) {
    const std::string name = WorldName(i);
    const uint32_t h = leveldata::Crc32Upper(name.c_str());
    Bytes tmpl;
    bool keep = true;
    if (!(live && g_world[i].on && resmod::ReadCurrent("Levels", h, tmpl)) && !ReadFileAll(ResDir() + name + ".bin", tmpl)) {
        keep = false;
        if (!resmod::ReadOriginal("Levels", kGym, tmpl)) {
            msg = "the test map's level isn't readable";
            return false;
        }
    }
    Bytes model, level;
    std::string log, err;
    if (!mapcore::CompileLevel(m, name.c_str(), tmpl, keep, mapcore::Options(), model, level, log, err)) {
        msg = name + ": " + err;
        LOG("mapedit: world %s not compiled: %s", name.c_str(), err.c_str());
        return false;
    }
    ApplyWaters(m, name, level);
    g_world[i].on = true;
    g_world[i].model = std::move(model);
    g_world[i].level = std::move(level);
    g_world[i].log = log;
    msg = log;
    LOG("mapedit: world %s", log.c_str());
    return true;
}

void Provider() {
    g_boxLoose = resmod::Exists("Datasets", kBox);
    for (int i = 0; i < kWorlds; ++i) {
        const uint32_t h = leveldata::Crc32Upper(WorldName(i).c_str());
        if (i == kSlots && g_boxLoose) continue;
        if (!resmod::Exists("Levels", h)) resmod::Reserve("Levels", h, g_placeholder);
        if (!resmod::Exists("Datasets", h)) resmod::Reserve("Datasets", h, g_placeholder);
        if (!resmod::Exists("Models", h)) resmod::Reserve("Models", h, g_placeholder);
        mapcore::Map m;
        std::string err;
        if (!WorldSource(i, m, err)) continue;
        if (CompileWorld(i, m, false, err)) {
            resmod::Reserve("Levels", h, g_world[i].level);
            resmod::Reserve("Models", h, g_world[i].model);
        }
    }
}
}  // namespace

int WorldCount() { return kWorlds; }
std::string WorldName(int i) { return i < kSlots ? SlotName(i) : "box"; }
std::string WorldPath(int i) { return MapsDir() + WorldName(i) + ".map"; }
bool HasWorldFile(int i) { return FileExists(WorldPath(i)); }
bool WorldOn(int i) { return i >= 0 && i < kWorlds && g_world[i].on; }
const char* WorldLog(int i) { return i >= 0 && i < kWorlds ? g_world[i].log.c_str() : ""; }

bool WorldSource(int i, mapcore::Map& m, std::string& err) {
    if (HasWorldFile(i)) return mapcore::Load(WorldPath(i), m, err);
    if (i == kSlots) return mapcore::Parse(debugbox::kMap, m, err);
    err = "no world yet";
    return false;
}
bool BuiltinBox(mapcore::Map& m, std::string& err) { return mapcore::Parse(debugbox::kMap, m, err); }

// the exits drawn in a new-map slot's (or the box's) map source (exits.cpp)
bool WorldExits(uint32_t levelHash, std::vector<mapcore::Exit>& exits, std::vector<mapcore::Spawn>& spawns) {
    for (int i = 0; i < kWorlds; ++i) {
        if (leveldata::Crc32Upper(WorldName(i).c_str()) != levelHash) continue;
        mapcore::Map m;
        std::string err;
        if (!WorldSource(i, m, err)) return false;
        mapcore::ExitsOf(m, mapcore::Options(), exits, spawns);
        return true;
    }
    return false;
}

bool ApplyWorld(int i, const mapcore::Map& m, std::string& msg) {
    if (i < 0 || i >= kWorlds) return false;
    if (i == kSlots && g_boxLoose) {
        msg = "the box comes from mods\\res\\*\\box.bin files (tools/mapc): delete them to edit it here";
        return false;
    }
    std::string err;
    CreateDirectoryA(MapsDir().substr(0, MapsDir().size() - 1).c_str(), nullptr);
    if (!mapcore::Save(WorldPath(i), m, err)) {
        msg = err;
        return false;
    }
    if (!CompileWorld(i, m, true, msg)) return false;
    const std::string name = WorldName(i);
    const uint32_t h = leveldata::Crc32Upper(name.c_str());
    Bytes ds;
    if (!MapDataset(i, g_world[i].level, &g_world[i].model, ds)) {
        msg = "couldn't build the map's dataset";
        return false;
    }
    if (!resmod::Replace("Datasets", h, ds) || !resmod::Replace("Levels", h, g_world[i].level)) {
        msg = "the map isn't reserved yet (restart the game once)";
        return false;
    }
    resmod::Replace("Models", h, g_world[i].model);
    msg = g_world[i].log;
    return true;
}

bool DeleteWorld(int i, std::string& msg) {
    if (i < 0 || i >= kWorlds) return false;
    DeleteFileA(WorldPath(i).c_str());
    const std::string name = WorldName(i);
    const uint32_t h = leveldata::Crc32Upper(name.c_str());
    if (i == kSlots) {  // back to the built-in box (its objects go too)
        DeleteFileA((ResDir() + name + ".bin").c_str());
        g_world[i] = World{};
        mapcore::Map m;
        std::string err;
        BuiltinBox(m, err);
        Bytes ds;
        if (CompileWorld(i, m, false, msg) && MapDataset(i, g_world[i].level, &g_world[i].model, ds)) {
            resmod::Replace("Datasets", h, ds);
            resmod::Replace("Levels", h, g_world[i].level);
        }
        msg = "box: back to the built-in debug box";
        return true;
    }
    g_world[i] = World{};
    DeleteFileA((ResDir() + name + ".bin").c_str());
    resmod::Replace("Levels", h, g_placeholder);
    resmod::Replace("Datasets", h, g_placeholder);
    msg = name + " deleted";
    return true;
}

bool RebuildWorldDataset(const std::string& map, const Bytes& level) {
    for (int i = 0; i < kWorlds; ++i) {
        if (lstrcmpiA(WorldName(i).c_str(), map.c_str()) != 0 || !g_world[i].on) continue;
        g_world[i].level = level;
        Bytes ds;
        return MapDataset(i, level, &g_world[i].model, ds) && resmod::Replace("Datasets", leveldata::Crc32Upper(map.c_str()), ds);
    }
    return false;
}

bool BoxAvailable() { return resmod::Exists("Datasets", kBox); }

void BuildUserDatasets() {
    for (int i = 0; i < kWorlds; ++i) {
        const std::string name = WorldName(i);
        const uint32_t h = leveldata::Crc32Upper(name.c_str());
        Bytes level, ds;
        const bool world = g_world[i].on;
        if (world)
            level = g_world[i].level;
        else if (i == kSlots || !ReadFileAll(ResDir() + name + ".bin", level))
            continue;
        if (MapDataset(i, level, world ? &g_world[i].model : nullptr, ds) && resmod::Replace("Datasets", h, ds))
            LOG("mapedit: %s ready (%s, %u bytes of level, dataset %u bytes)", name.c_str(), world ? "its own world" : "the gym's field",
                static_cast<unsigned>(level.size()), static_cast<unsigned>(ds.size()));
    }
}

bool CreateMap(int i, std::string& msg) {
    Bytes gym;
    leveldata::LevelFile lv;
    if (!resmod::ReadOriginal("Levels", kGym, gym) || !lv.Parse(gym.data(), gym.size())) {
        msg = "the test map isn't readable";
        return false;
    }
    lv.groups.clear();  // the field without any object
    Bytes level = lv.Build();
    const std::string name = SlotName(i);
    PatchWorldName(level, "gym", name.c_str());
    const uint32_t h = leveldata::Crc32Upper(name.c_str());
    Bytes ds;
    if (!MapDataset(i, level, nullptr, ds)) {
        msg = "couldn't build the map's dataset";
        return false;
    }
    MakeDirs();
    if (!WriteFileAll(ResDir() + name + ".bin", level)) {
        msg = "couldn't write the map file";
        return false;
    }
    if (!resmod::Replace("Datasets", h, ds) || !resmod::Replace("Levels", h, level)) {
        msg = "slot not reserved (restart the game once)";
        return false;
    }
    msg = name + " created: load it, add objects (F1 > Objects > Add), save";
    LOG("mapedit: %s created", name.c_str());
    return true;
}

bool DeleteMap(int i, std::string& msg) { return DeleteWorld(i, msg); }

// The game only loads levels it has a description for: the level controller builds them at start-up
// from the LevelDescription QuickData table (0x508AF0: 0xCC-byte objects, +4 the level hash, kept in
// a tree at controller +0xC and a table at +0x30 keyed by +0). A load request for any other hash
// crashes in 0x5090E0. So each slot gets a description built like the gym's, with its own hash.
//
// A description owns things (a name handle at +0, a container at +0x1C, an 0x18-byte list at +0x84),
// so it must be built by the game's constructor 0x5084A0 from a QuickData record (0xD0 bytes, +4 the
// level hash), never copied byte for byte: copies shared the gym's objects and the game freed them
// once per copy when it tore the list down (crash at 0x50AD2D, 0.21.0 and older).
namespace {
using Build_t = void(__thiscall*)(void*);
Build_t oBuildDescs = nullptr;
void __fastcall BuildDescs_H(void* self, void*) {
    oBuildDescs(self);
    char* ctl = static_cast<char*>(self);
    using Find_t = void*(__thiscall*)(void*, uint32_t, void**);
    using Insert_t = void*(__thiscall*)(void*, uint32_t, void*, int);
    using Alloc_t = void*(__cdecl*)(uint32_t);
    using Quick_t = void*(__thiscall*)(void*, uint32_t, int, int);
    using Table_t = void*(__thiscall*)(void*, const char*);
    using Release_t = void(__thiscall*)(void*);
    using Ctor_t = void*(__thiscall*)(void*, const void*);
    void* qd = reinterpret_cast<Quick_t>(0x621120)(reinterpret_cast<void*>(0x91EC48), 0x6FD2A39F, 0, 0);
    const char* tbl = qd ? static_cast<const char*>(reinterpret_cast<Table_t>(0x63A720)(qd, "LevelDescription")) : nullptr;
    const uint8_t* gymRec = nullptr;
    if (tbl && !IsBadReadPtr(tbl, 0x10)) {
        const uint8_t* rec = *reinterpret_cast<const uint8_t* const*>(tbl + 4);
        const uint32_t n = *reinterpret_cast<const uint32_t*>(tbl + 0xC);
        for (uint32_t i = 0; rec && i < n && i < 512; ++i, rec += 0xD0)
            if (*reinterpret_cast<const uint32_t*>(rec + 4) == kGym) { gymRec = rec; break; }
    }
    int added = 0;
    if (gymRec) {
        // the slots, and the debug box (a map compiled with tools/mapc --name box: a level of its
        // own on the gym's dataset, mods\res\*\box.bin)
        for (int i = 0; i <= kSlots; ++i) {
            const uint32_t h = leveldata::Crc32Upper(i < kSlots ? SlotName(i).c_str() : "box");
            void* have = nullptr;
            reinterpret_cast<Find_t>(0x6F3A50)(ctl + 0xC, h, &have);
            if (have) continue;
            uint32_t rec[0xD0 / 4];
            std::memcpy(rec, gymRec, sizeof(rec));
            for (uint32_t& v : rec)  // every copy of the gym's hash (level, dataset) becomes the slot's
                if (v == kGym) v = h;
            // the map's sky (worldspawn "ptle_sky"): another level's sky models (+0x14, +0x18, +0x1C),
            // or none
            const uint32_t sky = SkyOf(i);
            if (sky == kNoSky) {
                rec[0x14 / 4] = rec[0x18 / 4] = rec[0x1C / 4] = 0;
            } else if (sky) {
                const uint8_t* r = *reinterpret_cast<const uint8_t* const*>(tbl + 4);
                const uint32_t n = *reinterpret_cast<const uint32_t*>(tbl + 0xC);
                for (uint32_t k = 0; r && k < n && k < 512; ++k, r += 0xD0)
                    if (*reinterpret_cast<const uint32_t*>(r + 4) == sky) {
                        std::memcpy(&rec[0x14 / 4], r + 0x14, 12);
                        LOG("mapedit: %s: the sky of %08X", i < kSlots ? SlotName(i).c_str() : "box", static_cast<unsigned>(sky));
                        break;
                    }
            }
            // +0: the level's name, which the world model is looked up by (0x67CEA0 hashes it): the
            // slots keep "gym" (their datasets carry the gym's field under both names), the box is
            // its own ("box" model in its dataset)
            static const char kBox[] = "box";
            const char* gymName = *reinterpret_cast<const char* const*>(gymRec);
            if (i == kSlots && gymName && !IsBadReadPtr(gymName, 4) && std::strcmp(gymName, "gym") == 0)
                rec[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(kBox));
            void* d = reinterpret_cast<Alloc_t>(0x6F9200)(0xCC);
            if (!d) break;
            reinterpret_cast<Ctor_t>(0x5084A0)(d, rec);
            reinterpret_cast<Insert_t>(0x6F3C00)(ctl + 0xC, h, d, 0);
            ++added;
        }
    }
    // maps the launcher builds on the gym's level, like the box: ptfextended (the cut-content debug
    // map, mods\packs\PTF Extended) and a campaign's camp01..camp16 (mods\packs\Campaign): the gym's
    // description under their hash, named after their world model, when their files are there
    static const char* const kBuilt[] = {"ptfextended", "camp01", "camp02", "camp03", "camp04", "camp05", "camp06", "camp07", "camp08",
                                         "camp09", "camp10", "camp11", "camp12", "camp13", "camp14", "camp15", "camp16"};
    int built = 0;
    for (const char* bn : kBuilt) {
        const uint32_t kExt = leveldata::Crc32Upper(bn);
        void* haveExt = nullptr;
        reinterpret_cast<Find_t>(0x6F3A50)(ctl + 0xC, kExt, &haveExt);
        if (!gymRec || haveExt || !resmod::Exists("Datasets", kExt) || !resmod::Exists("Levels", kExt)) continue;
        uint32_t rec[0xD0 / 4];
        std::memcpy(rec, gymRec, sizeof(rec));
        for (uint32_t& v : rec)
            if (v == kGym) v = kExt;
        rec[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(bn));
        void* d = reinterpret_cast<Alloc_t>(0x6F9200)(0xCC);
        if (!d) break;
        reinterpret_cast<Ctor_t>(0x5084A0)(d, rec);
        reinterpret_cast<Insert_t>(0x6F3C00)(ctl + 0xC, kExt, d, 0);
        ++built;
    }
    if (built) LOG("mapedit: %d level description(s) added for the launcher's maps (ptfextended, campaign)", built);
    if (qd) reinterpret_cast<Release_t>(0x6180B0)(qd);
    if (!gymRec) LOG("mapedit: the gym's level description record isn't there; new maps can't load");
    else LOG("mapedit: %d level descriptions added (u01..u%02d, box)", added, kSlots);
}
}  // namespace

void Install() {
    resmod::AddProvider(&Provider);
    oBuildDescs = reinterpret_cast<Build_t>(patch::Detour(0x508AF0, "55 8B EC 6A FF 68 58 8D 83 00", reinterpret_cast<void*>(&BuildDescs_H)));
    if (!oBuildDescs) LOG("mapedit: level descriptions not hooked; new maps can't load");
}

}  // namespace mapedit
