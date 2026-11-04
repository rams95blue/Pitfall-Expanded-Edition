#include "leveldoc.h"

#include <windows.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

#include "../launcher/inflate.h"
#include "instindex_data.h"

namespace studio {
namespace {

uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
void Put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
std::string Hex(uint32_t h) {
    char b[12];
    std::snprintf(b, sizeof(b), "%08x", static_cast<unsigned>(h));
    return b;
}

uint32_t Le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

// The Xbox prototype's datasets are packed: the header's first u32 is where the packing starts, and
// from there come chunks {u32 length, zip local header, raw deflate} of 64 KB each, the rest of the
// sections. Unpacked here (the game reads both forms; the copy is saved unpacked).
bool Unpack(const std::string& path, Bytes& ds) {
    if (ds.size() < 14) return false;
    const uint32_t off = Le32(ds.data());
    if (!off) return true;
    if (off >= ds.size()) return false;
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    Bytes out(ds.begin(), ds.begin() + off);
    size_t q = off;
    bool ok = true;
    while (ok && q + 4 + 30 <= ds.size()) {
        const uint32_t len = Le32(&ds[q]);
        const uint8_t* h = &ds[q + 4];
        if (Le32(h) != 0x04034B50u || len < 30 || q + 4 + len > ds.size()) {
            ok = false;
            break;
        }
        const uint16_t method = static_cast<uint16_t>(h[8] | h[9] << 8);
        const uint32_t packed = Le32(h + 18), size = Le32(h + 22);
        const size_t data = q + 4 + 30 + (h[26] | h[27] << 8) + (h[28] | h[29] << 8);
        const size_t before = out.size();
        if (method == 0) {
            out.insert(out.end(), ds.begin() + static_cast<long>(data), ds.begin() + static_cast<long>(data + packed));
        } else {
            ok = inflate::Stream(f, data, packed, [&](const uint8_t* p, size_t n) {
                out.insert(out.end(), p, p + n);
                return true;
            });
        }
        ok = ok && out.size() - before == size;
        q += 4 + len;
    }
    CloseHandle(f);
    if (!ok) return false;
    out[0] = out[1] = out[2] = out[3] = 0;
    ds.swap(out);
    return true;
}

// the name after a record's hash, when it is there (hash = CRC of the name)
std::string NameIn(const Bytes& r) {
    if (r.size() < 6) return "";
    const uint32_t h = U32(r.data());
    size_t e = 4;
    while (e < r.size() && e < 68 && r[e] >= 32 && r[e] < 127) ++e;
    if (e >= r.size() || r[e] != 0 || e == 4) return "";
    const std::string n(reinterpret_cast<const char*>(&r[4]), e - 4);
    return Crc32Upper(n.c_str()) == h ? n : "";
}

bool Plausible(const uint8_t* p) {
    float v[3];
    std::memcpy(v, p, 12);
    for (float x : v)
        if (!std::isfinite(x) || std::fabs(x) > 1e5f || (x != 0 && std::fabs(x) < 1e-4f)) return false;
    return true;
}

bool Zero(const Bytes& r, int off) {
    if (off < 0 || static_cast<size_t>(off) + 12 > r.size()) return false;
    for (int i = 0; i < 12; ++i)
        if (r[static_cast<size_t>(off + i)]) return false;
    return true;
}

// a name for an unnamed record: the exported names follow "<Class without EI><nn>"
std::string GuessName(const std::string& cls, uint32_t h) {
    std::string base = cls.compare(0, 2, "EI") == 0 ? cls.substr(2) : cls;
    char b[96];
    if (Crc32Upper(base.c_str()) == h) return base;
    for (int i = 0; i < 100; ++i) {
        std::snprintf(b, sizeof(b), "%s%02d", base.c_str(), i);
        if (Crc32Upper(b) == h) return b;
        std::snprintf(b, sizeof(b), "%s%d", base.c_str(), i);
        if (Crc32Upper(b) == h) return b;
    }
    return "";
}

const IdxLevel* IndexOf(uint32_t hash, bool proto) {
    for (uint32_t i = 0; i < kIndexCount; ++i)
        if (kIndex[i].hash == hash && kIndex[i].proto == proto) return &kIndex[i];
    return nullptr;
}

std::string PackDir(const Archive& a, const std::string& name) {
    std::string n = name;
    for (char& c : n)
        if (c == '#' || c == ':' || c == '\\' || c == '/') c = '_';
    return a.GameDir() + "mods\\packs\\Edited " + n + "\\";
}

}  // namespace

bool LevelDoc::Open(const Archive& a, const std::string& nm, uint32_t h, bool pr, std::string& err) {
    hash = h, name = nm, proto = pr, dirty = false, fromCopy = false, hasDataset = true;
    groups.clear();
    Bytes dsb, lvb;
    if (proto) {
        const std::string base = a.GameDir() + "mods\\ports\\proto\\" + Hex(h);
        fromCopy = !original && ReadFileAll(base + "-edit.bin", dsb) && ReadFileAll(base + "-edit.lvl", lvb);
        if (!fromCopy && !a.ReadProto(h, dsb, lvb)) {
            err = "the prototype's version is not imported (launcher: Mods > From the Xbox prototype)";
            return false;
        }
        if (!Unpack(base + (fromCopy ? "-edit.bin" : ".bin"), dsb)) {
            err = "the prototype's dataset can't be unpacked";
            return false;
        }
        source = fromCopy ? "your edited copy of the prototype's version" : "the Xbox prototype";
    } else {
        const std::string pack = PackDir(a, name);
        std::string f1, f2;
        fromCopy = !original && ReadFileAll(pack + "res\\Levels\\" + Hex(h) + ".bin", lvb);
        if (fromCopy) {
            f1 = "your edited copy (mods\\packs\\Edited " + name + ")";
            if (ReadFileAll(pack + "res\\Datasets\\" + Hex(h) + ".bin", dsb)) f2 = f1;
        } else if (!(original ? a.ReadOriginal("Levels", h, lvb) : a.Read("Levels", h, lvb, &f1))) {
            err = "the level's file is not in the game's archives";
            return false;
        }
        if (original) f1 = f2 = "the game";
        hasDataset = (!original && !f2.empty()) || (original ? a.ReadOriginal("Datasets", h, dsb) : a.Read("Datasets", h, dsb, &f2));
        if (!hasDataset) {
            // a few unused levels have no dataset (they use what is loaded already): an empty one,
            // its header borrowed from another level's, takes what is brought in
            leveldata::Dataset t;
            if (!a.ReadOriginal("Datasets", Crc32Upper("a04"), dsb) || !t.Parse(dsb.data(), dsb.size())) {
                err = "no dataset to start one from";
                return false;
            }
            t.sections.clear();
            t.name = name[0] == '#' ? name.substr(1) : name;
            dsb = t.Build();
            f2 = f1;
        }
        source = f1 == f2 ? f1 : f1 + " / " + f2;
    }
    return Load(dsb, lvb, err);
}

bool LevelDoc::OpenData(const std::string& nm, uint32_t h, const Bytes& dsb, const Bytes& lvb, std::string& err) {
    hash = h, name = nm, proto = false, dirty = false, fromCopy = false, hasDataset = true;
    groups.clear();
    source = "built";
    return Load(dsb, lvb, err);
}

bool LevelDoc::Load(const Bytes& dsb, const Bytes& lvb, std::string& err) {
    if (!ds.Parse(dsb.data(), dsb.size())) {
        err = "the dataset can't be read";
        return false;
    }
    leveldata::LevelFile lf;
    if (!lf.Parse(lvb.data(), lvb.size())) {
        err = "the level file can't be read";
        return false;
    }
    levelHead = lf.head;
    // split the groups with the index (a copy's groups may differ: then by their own sizes below)
    const IdxLevel* idx = IndexOf(hash, proto);
    for (const leveldata::Group& g : lf.groups) {
        Group G;
        G.cls = g.cls, G.version = g.version, G.count = g.count;
        const IdxGroup* ig = nullptr;
        for (uint32_t i = 0; idx && i < idx->groups; ++i)
            if (G.cls == idx->g[i].cls && G.version == idx->g[i].ver && G.count == idx->g[i].count) ig = &idx->g[i];
        size_t total = 0;
        if (ig)
            for (uint32_t k = 0; k < ig->count; ++k) total += ig->rec[k * 2];
        if (ig && total == g.data.size()) {
            size_t at = 0;
            for (uint32_t k = 0; k < ig->count; ++k) {
                Record r;
                r.data.assign(g.data.begin() + static_cast<long>(at), g.data.begin() + static_cast<long>(at + ig->rec[k * 2]));
                r.posOff = ig->rec[k * 2 + 1] == 0xFFFFFFFFu ? -1 : static_cast<int>(ig->rec[k * 2 + 1]);
                at += ig->rec[k * 2];
                G.records.push_back(std::move(r));
            }
            G.split = true;
        } else if (g.count && g.data.size() % g.count == 0) {
            // records of one size: sliced evenly; positions found in each (the first plausible vec3)
            const size_t n = g.data.size() / g.count;
            for (uint32_t k = 0; k < g.count; ++k) {
                Record r;
                r.data.assign(g.data.begin() + static_cast<long>(k * n), g.data.begin() + static_cast<long>((k + 1) * n));
                G.records.push_back(std::move(r));
            }
            G.split = true;
        } else {
            G.raw = g.data;
        }
        for (Record& r : G.records) {
            r.name = NameIn(r.data);
            if (r.name.empty()) r.name = GuessName(G.cls, U32(r.data.data()));
            if (!r.name.empty() && NameIn(r.data) == r.name) {
                const long po = leveldata::PositionAfterName(r.data);
                // no offset known, or the index's reads a zero vector where the record's own layout has a
                // position (s58b's mole: the index says 28, its rotation, for 16; moving it wrote the rotation)
                if (po >= 0 && (r.posOff < 0 || (po != r.posOff && Zero(r.data, r.posOff) && !Zero(r.data, po)))) r.posOff = static_cast<int>(po);
            }
        }
        groups.push_back(std::move(G));
    }
    return true;
}

Bytes LevelDoc::BuildLevel() const {
    leveldata::LevelFile lf;
    lf.head = levelHead;
    for (const Group& G : groups) {
        leveldata::Group g;
        g.cls = G.cls, g.version = G.version;
        if (G.split) {
            g.count = static_cast<uint32_t>(G.records.size());
            for (const Record& r : G.records) g.data.insert(g.data.end(), r.data.begin(), r.data.end());
        } else {
            g.count = G.count, g.data = G.raw;
        }
        if (g.count) lf.groups.push_back(std::move(g));
    }
    return lf.Build();
}

std::string LevelDoc::CopyWhere(const Archive& a) const {
    return proto ? a.GameDir() + "mods\\ports\\proto\\" + Hex(hash) + "-edit.*" : PackDir(a, name);
}

bool LevelDoc::SaveCopy(const Archive& a, std::string& msg) {
    const Bytes level = BuildLevel();
    leveldata::Dataset d = ds;
    d.Put("Levels", hash, level);  // the dataset carries the level file too
    const Bytes data = d.Build();
    bool ok;
    bool needDs = hasDataset || proto;
    for (const leveldata::DsSection& s : ds.sections)
        if (s.name != "Levels" && !s.entries.empty()) needDs = true;
    if (proto) {
        const std::string base = a.GameDir() + "mods\\ports\\proto\\" + Hex(hash);
        ok = WriteFileAll(base + "-edit.bin", data) && WriteFileAll(base + "-edit.lvl", level);
    } else {
        const std::string pack = PackDir(a, name);
        MakeDirs(pack + "res\\Levels\\");
        ok = WriteFileAll(pack + "res\\Levels\\" + Hex(hash) + ".bin", level);
        if (needDs) {
            MakeDirs(pack + "res\\Datasets\\");
            ok = ok && WriteFileAll(pack + "res\\Datasets\\" + Hex(hash) + ".bin", data);
        }
    }
    msg = ok ? "Saved to " + CopyWhere(a) + " (the game's own files are untouched)." : "Could not write " + CopyWhere(a);
    if (ok) dirty = false, fromCopy = true;
    return ok;
}

bool LevelDoc::DeleteCopy(const Archive& a, std::string& msg) {
    if (proto) {
        const std::string base = a.GameDir() + "mods\\ports\\proto\\" + Hex(hash);
        DeleteFileA((base + "-edit.bin").c_str());
        DeleteFileA((base + "-edit.lvl").c_str());
    } else {
        const std::string pack = PackDir(a, name);
        DeleteFileA((pack + "res\\Levels\\" + Hex(hash) + ".bin").c_str());
        DeleteFileA((pack + "res\\Datasets\\" + Hex(hash) + ".bin").c_str());
        RemoveDirectoryA((pack + "res\\Levels").c_str());
        RemoveDirectoryA((pack + "res\\Datasets").c_str());
        RemoveDirectoryA((pack + "res").c_str());
        RemoveDirectoryA(pack.c_str());
    }
    msg = "The edited copy is gone: the game plays its own " + name + " again.";
    return true;
}

std::vector<Ref> LevelDoc::All() const {
    std::vector<Ref> v;
    for (size_t g = 0; g < groups.size(); ++g)
        for (size_t k = 0; k < groups[g].records.size(); ++k) v.push_back({static_cast<int>(g), static_cast<int>(k)});
    return v;
}
const Record* LevelDoc::Get(Ref r) const {
    if (r.group < 0 || r.group >= static_cast<int>(groups.size())) return nullptr;
    const Group& g = groups[static_cast<size_t>(r.group)];
    if (r.record < 0 || r.record >= static_cast<int>(g.records.size())) return nullptr;
    return &g.records[static_cast<size_t>(r.record)];
}
uint32_t LevelDoc::HashOf(Ref r) const {
    const Record* x = Get(r);
    return x && x->data.size() >= 4 ? U32(x->data.data()) : 0;
}
bool LevelDoc::Position(Ref r, float* xyz) const {
    const Record* x = Get(r);
    if (!x) return false;
    int po = x->posOff;
    if (po < 0) {  // the first plausible vec3 after the hash (and name)
        for (size_t p = 4 + (x->name.empty() || NameIn(x->data).empty() ? 0 : x->name.size() + 1); p + 12 <= x->data.size() && p < 64; p += 4)
            if (Plausible(&x->data[p])) {
                po = static_cast<int>(p);
                break;
            }
        if (po < 0) return false;
    }
    if (static_cast<size_t>(po) + 12 > x->data.size()) return false;
    std::memcpy(xyz, &x->data[static_cast<size_t>(po)], 12);
    return std::isfinite(xyz[0]) && std::isfinite(xyz[1]) && std::isfinite(xyz[2]);
}
bool LevelDoc::SetPosition(Ref r, const float* xyz) {
    Record* x = const_cast<Record*>(Get(r));
    if (!x || x->posOff < 0 || static_cast<size_t>(x->posOff) + 12 > x->data.size()) return false;
    std::memcpy(&x->data[static_cast<size_t>(x->posOff)], xyz, 12);
    dirty = true;
    return true;
}
bool LevelDoc::Remove(Ref r) {
    if (!Get(r)) return false;
    auto& rs = groups[static_cast<size_t>(r.group)].records;
    rs.erase(rs.begin() + r.record);
    dirty = true;
    return true;
}

namespace {
// a new unique name and hash for a copy of record `rec`
Record Renamed(const Record& rec, const std::string& cls, const std::set<uint32_t>& taken, const float* at) {
    std::string base = rec.name.empty() ? (cls.compare(0, 2, "EI") == 0 ? cls.substr(2) : cls) : rec.name;
    while (!base.empty() && std::isdigit(static_cast<unsigned char>(base.back()))) base.pop_back();
    char nm[96];
    for (int i = 1; i < 10000; ++i) {
        std::snprintf(nm, sizeof(nm), "%s%02d", base.c_str(), i);
        if (!taken.count(Crc32Upper(nm))) break;
    }
    Record out;
    if (!NameIn(rec.data).empty()) {  // the name is in the record: renamed in it
        out.data = leveldata::RenameRecord(rec.data, nm, nullptr);
        const long po = leveldata::PositionAfterName(out.data);
        out.posOff = po >= 0 ? static_cast<int>(po) : -1;
    } else {
        out.data = rec.data;
        Put32(out.data.data(), Crc32Upper(nm));
        out.posOff = rec.posOff;
    }
    out.name = nm;
    if (at && out.posOff >= 0 && static_cast<size_t>(out.posOff) + 12 <= out.data.size()) std::memcpy(&out.data[static_cast<size_t>(out.posOff)], at, 12);
    return out;
}
}  // namespace

Ref LevelDoc::Duplicate(Ref r, const float* at) {
    const Record* x = Get(r);
    if (!x) return {};
    std::set<uint32_t> taken;
    for (Ref q : All()) taken.insert(HashOf(q));
    Group& g = groups[static_cast<size_t>(r.group)];
    g.records.push_back(Renamed(*x, g.cls, taken, at));
    dirty = true;
    return {r.group, static_cast<int>(g.records.size()) - 1};
}

Ref LevelDoc::Import(const LevelDoc& from, Ref r, const float* at, std::string& log) {
    const Record* x = from.Get(r);
    if (!x) return {};
    const Group& sg = from.groups[static_cast<size_t>(r.group)];
    int gi = -1;
    for (size_t i = 0; i < groups.size(); ++i)
        if (groups[i].cls == sg.cls) gi = static_cast<int>(i);
    if (gi >= 0 && groups[static_cast<size_t>(gi)].version != sg.version) {
        log = sg.cls + ": this level has version " + std::to_string(groups[static_cast<size_t>(gi)].version) + " of it, the object is version " +
              std::to_string(sg.version) + ": they can't share a group.";
        return {};
    }
    if (gi >= 0 && !groups[static_cast<size_t>(gi)].split) {
        log = sg.cls + ": this level's objects of that kind can't be told apart, so none can be added to them.";
        return {};
    }
    if (gi < 0) {
        Group G;
        G.cls = sg.cls, G.version = sg.version, G.split = true;
        groups.push_back(G);
        gi = static_cast<int>(groups.size()) - 1;
    }
    std::set<uint32_t> taken;
    for (Ref q : All()) taken.insert(HashOf(q));
    Group& g = groups[static_cast<size_t>(gi)];
    g.records.push_back(Renamed(*x, g.cls, taken, at));
    // what it needs: every resource of the source level's dataset it names, transitively
    size_t n = 0;
    std::string kinds;
    for (const leveldata::ResRef& rr : leveldata::Closure(from.ds, x->data, from.hash)) {
        if (ds.Find(rr.sec->name.c_str(), rr.ent->hash)) continue;
        ds.Put(rr.sec->name.c_str(), rr.ent->hash, rr.ent->data);
        ++n;
        if (kinds.find(rr.sec->name) == std::string::npos) kinds += (kinds.empty() ? "" : ", ") + rr.sec->name;
    }
    log = "Added " + g.records.back().name + " (" + sg.cls + ") from " + from.name + "; " + std::to_string(n) + " resource(s) came with it" +
          (n ? " (" + kinds + ")" : "") + ".";
    leveldata::LevelFile lv;
    leveldata::Bytes lb = from.BuildLevel();
    if (lv.Parse(lb.data(), lb.size()) && leveldata::ReferencesOthers(lv, x->data))
        log += " It names other objects of " + from.name + " (a path, a partner): it may need them too.";
    dirty = true;
    return {gi, static_cast<int>(g.records.size()) - 1};
}

std::vector<Ref> LevelDoc::Linked(Ref r, float radius, size_t most) const {
    std::vector<Ref> out;
    if (!Get(r)) return out;
    const std::vector<Ref> all = All();
    std::map<uint32_t, Ref> byHash;
    for (Ref q : all) byHash[HashOf(q)] = q;
    auto same = [](Ref a, Ref b) { return a.group == b.group && a.record == b.record; };
    auto has = [&](Ref q) {
        for (Ref o : out)
            if (same(o, q)) return true;
        return false;
    };
    auto names = [&](Ref q, uint32_t h) {  // does q's record name hash h (past its own hash)?
        const Record* x = Get(q);
        for (size_t o = 4; x && o + 4 <= x->data.size(); ++o) {
            uint32_t v;
            std::memcpy(&v, &x->data[o], 4);
            if (v == h) return true;
        }
        return false;
    };
    out.push_back(r);
    // what it names, transitively
    for (size_t i = 0; i < out.size() && out.size() < most; ++i) {
        const Record* x = Get(out[i]);
        for (size_t o = 4; x && o + 4 <= x->data.size() && out.size() < most; ++o) {
            uint32_t v;
            std::memcpy(&v, &x->data[o], 4);
            auto it = byHash.find(v);
            if (it != byHash.end() && !has(it->second)) out.push_back(it->second);
        }
    }
    // what names it (or one of those), nearby: triggers, cameras, markers
    float c[3];
    if (!Position(r, c)) return out;
    const size_t named = out.size();
    for (Ref q : all) {
        if (out.size() >= most) break;
        if (has(q)) continue;
        float p[3];
        if (!Position(q, p)) continue;
        const float dx = p[0] - c[0], dy = p[1] - c[1], dz = p[2] - c[2];
        if (dx * dx + dy * dy + dz * dz > radius * radius) continue;
        for (size_t i = 0; i < named; ++i)
            if (names(q, HashOf(out[i]))) {
                out.push_back(q);
                break;
            }
    }
    return out;
}

std::vector<Ref> LevelDoc::ImportSet(const LevelDoc& from, const std::vector<Ref>& set, const float* at, std::string& log) {
    std::vector<Ref> made;
    if (set.empty()) return made;
    float base[3] = {0, 0, 0};
    const bool hasBase = from.Position(set[0], base);
    std::set<uint32_t> taken;
    for (Ref q : All()) taken.insert(HashOf(q));
    std::map<uint32_t, uint32_t> renamed;  // old hash -> new hash
    std::vector<std::pair<int, int>> where;  // (group, record) of each new one
    size_t res = 0;
    for (Ref r : set) {
        const Record* x = from.Get(r);
        if (!x) continue;
        const Group& sg = from.groups[static_cast<size_t>(r.group)];
        int gi = -1;
        for (size_t i = 0; i < groups.size(); ++i)
            if (groups[i].cls == sg.cls) gi = static_cast<int>(i);
        if (gi >= 0 && (groups[static_cast<size_t>(gi)].version != sg.version || !groups[static_cast<size_t>(gi)].split)) {
            log += " " + sg.cls + " " + x->name + ": can't be added to this level's own (" +
                   (groups[static_cast<size_t>(gi)].version != sg.version ? "another version of it" : "its objects can't be told apart") + ").";
            continue;
        }
        if (gi < 0) {
            Group G;
            G.cls = sg.cls, G.version = sg.version, G.split = true;
            groups.push_back(G);
            gi = static_cast<int>(groups.size()) - 1;
        }
        float p[3];
        const bool pos = from.Position(r, p);
        float to[3] = {at[0], at[1], at[2]};
        if (pos && hasBase)
            for (int k = 0; k < 3; ++k) to[k] = at[k] + (p[k] - base[k]);
        const uint32_t old = from.HashOf(r);
        Record nr;
        if (!taken.count(old)) {  // its own name: references to it hold
            nr = *x;
            if (pos && nr.posOff >= 0 && static_cast<size_t>(nr.posOff) + 12 <= nr.data.size()) std::memcpy(&nr.data[static_cast<size_t>(nr.posOff)], to, 12);
        } else {
            nr = Renamed(*x, sg.cls, taken, pos ? to : nullptr);
            renamed[old] = Crc32Upper(nr.name.c_str());
        }
        if (nr.data.size() >= 4) {
            uint32_t nh;
            std::memcpy(&nh, nr.data.data(), 4);
            taken.insert(nh);
        }
        Group& g = groups[static_cast<size_t>(gi)];
        g.records.push_back(std::move(nr));
        where.push_back({gi, static_cast<int>(g.records.size()) - 1});
        for (const leveldata::ResRef& rr : leveldata::Closure(from.ds, x->data, from.hash))
            if (!ds.Find(rr.sec->name.c_str(), rr.ent->hash)) ds.Put(rr.sec->name.c_str(), rr.ent->hash, rr.ent->data), ++res;
    }
    // references among them follow their new names
    for (auto& w : where) {
        Bytes& d = groups[static_cast<size_t>(w.first)].records[static_cast<size_t>(w.second)].data;
        for (size_t o = 4; o + 4 <= d.size(); ++o) {
            uint32_t v;
            std::memcpy(&v, &d[o], 4);
            auto it = renamed.find(v);
            if (it != renamed.end()) std::memcpy(&d[o], &it->second, 4);
        }
        made.push_back({w.first, w.second});
    }
    log += " " + std::to_string(made.size()) + " object(s) from " + from.name + ", " + std::to_string(res) + " resource(s) with them" +
           (renamed.empty() ? "." : ", " + std::to_string(renamed.size()) + " renamed (their names were taken here).");
    dirty = true;
    return made;
}

bool LevelDoc::WorldModel(Bytes& out) const {
    // the world model is looked up by the level's name (0x67CEA0); "#hash" levels: by the hash
    uint32_t h = name.size() && name[0] == '#' ? hash : Crc32Upper(name.c_str());
    const leveldata::DsEntry* e = const_cast<leveldata::Dataset&>(ds).Find("Models", h);
    if (!e) e = const_cast<leveldata::Dataset&>(ds).Find("Models", hash);
    if (!e) {
        // else the biggest model of the dataset (the world is by far the largest)
        const leveldata::DsSection* m = const_cast<leveldata::Dataset&>(ds).Section("Models");
        for (size_t i = 0; m && i < m->entries.size(); ++i)
            if (!e || m->entries[i].data.size() > e->data.size()) e = &m->entries[i];
    }
    if (!e) return false;
    out = e->data;
    return true;
}

}  // namespace studio
