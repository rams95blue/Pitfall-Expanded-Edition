#include "analysis.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <set>

#include "classes_data.h"
#include "../game/levellist.h"

namespace studio {
namespace {

uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

const GameClass* ClassOf(const std::string& n) {
    for (unsigned i = 0; i < kClassCount; ++i)
        if (n == kClasses[i].name) return &kClasses[i];
    return nullptr;
}

// the archive sections an object can name (by hash) and the dataset section they go to
const char* const kResSections[] = {"Models", "Characters", "Animations", "QuickDatas", "ParticleTypes", "Scripts", "Sounds", "Shaders", "Textures"};

std::map<uint32_t, const char*>& ArchiveHashes(const Archive& a) {
    static std::map<uint32_t, const char*> m;
    static const Archive* built = nullptr;
    if (built != &a) {
        m.clear();
        for (const char* s : kResSections)
            for (uint32_t h : a.Hashes(s)) m.emplace(h, s);
        built = &a;
    }
    return m;
}

// resources of the datasets that are not a level's (global, harrysounds, cutscenes...): the game has
// them loaded besides the level's own, so naming one of them is fine
const std::set<uint32_t>& SharedResources(const Archive& a) {
    static std::set<uint32_t> s;
    static const Archive* built = nullptr;
    if (built == &a) return s;
    built = &a;
    s.clear();
    const std::vector<uint32_t> lv = a.Hashes("Levels");
    const std::set<uint32_t> levels(lv.begin(), lv.end());
    for (uint32_t h : a.Hashes("Datasets")) {
        if (levels.count(h)) continue;
        Bytes b;
        leveldata::Dataset d;
        if (!a.ReadOriginal("Datasets", h, b) || !d.Parse(b.data(), b.size())) continue;
        for (const leveldata::DsSection& sec : d.sections)
            for (const leveldata::DsEntry& e : sec.entries) s.insert(e.hash);
    }
    return s;
}

}  // namespace

std::string RepairFile(const Archive& a, const LevelDoc& d) {
    char b[40];
    std::snprintf(b, sizeof(b), d.proto ? "%08x-proto.txt" : "%08x.txt", static_cast<unsigned>(d.hash));
    return a.GameDir() + "mods\\repair\\" + b;
}

std::vector<Finding> Check(const Archive& a, const LevelDoc& d, const float* viewCentre) {
    std::vector<Finding> out;
    // 1. groups the loader skips
    for (size_t gi = 0; gi < d.groups.size(); ++gi) {
        const Group& g = d.groups[gi];
        const GameClass* c = ClassOf(g.cls);
        const size_t n = g.split ? g.records.size() : g.count;
        if (!n) continue;
        if (!c) {
            Finding f;
            f.severity = 1;
            f.text = std::to_string(n) + " " + g.cls + ": a kind of object this game doesn't have; the game skips them.";
            f.fixLabel = "Remove them";
            const std::string cls = g.cls;
            f.fix = [cls](LevelDoc& doc, std::string& msg) {
                for (Group& G : doc.groups)
                    if (G.cls == cls) G.records.clear(), G.raw.clear(), G.count = 0, G.split = true;
                doc.dirty = true;
                msg = cls + " removed.";
                return true;
            };
            out.push_back(f);
        } else if (c->version != g.version) {
            Finding f;
            f.severity = 1;
            f.text = std::to_string(n) + " " + g.cls + " saved as version " + std::to_string(g.version) + ", the game reads version " +
                     std::to_string(c->version) + ": the game skips them (they are missing in play).";
            out.push_back(f);
        }
    }
    // 2. resources named by objects, missing from the dataset but in the game's archives
    std::map<uint32_t, const char*>& known = ArchiveHashes(a);
    const std::set<uint32_t>& shared = SharedResources(a);
    std::map<uint32_t, std::pair<const char*, std::string>> missing;  // hash -> section, first object
    LevelDoc& dd = const_cast<LevelDoc&>(d);
    auto scan = [&](const Bytes& data, size_t from, const std::string& who) {
        for (size_t p = from; p + 4 <= data.size(); ++p) {
            const uint32_t h = U32(&data[p]);
            if (h < 0x10000) continue;
            auto it = known.find(h);
            if (it == known.end() || dd.ds.Find(it->second, h) || missing.count(h) || shared.count(h)) continue;
            // a string's CRC is not counted: only the four bytes themselves (strings are names of
            // instances as often as of resources)
            missing[h] = {it->second, who};
        }
    };
    for (Ref r : d.All()) {
        const Record* rec = d.Get(r);
        scan(rec->data, 4, rec->name.empty() ? d.groups[static_cast<size_t>(r.group)].cls : rec->name);
    }
    // the level file's own part (world, static models, particle emitters, lights) names resources too
    scan(d.levelHead, 0, "the level's world part");
    for (const Group& g : d.groups)
        if (!g.split) scan(g.raw, 0, g.cls);
    if (!missing.empty()) {
        Finding f;
        f.severity = 2;
        std::map<std::string, int> per;
        for (auto& m : missing) ++per[m.second.first];
        std::string s;
        for (auto& p : per) s += (s.empty() ? "" : ", ") + std::to_string(p.second) + " " + p.first;
        f.text = std::to_string(missing.size()) + " resource(s) named by objects are not in the level's dataset (" + s +
                 "); the game's archives have them. First: " + missing.begin()->second.second + ".";
        f.fixLabel = "Bring them in";
        const Archive* ap = &a;
        f.fix = [missing, ap](LevelDoc& doc, std::string& msg) {
            int n = 0;
            for (const auto& m : missing) {
                Bytes b;
                if (ap->ReadOriginal(m.second.first, m.first, b)) doc.ds.Put(m.second.first, m.first, b), ++n;
            }
            doc.dirty = n > 0;
            msg = std::to_string(n) + " resource(s) copied into the level's dataset from the game's archives.";
            return n > 0;
        };
        out.push_back(f);
    }
    // 3. a start point
    bool start = false;
    for (const Group& g : d.groups)
        if (g.cls == "EIPlayerStart" && (g.split ? !g.records.empty() : g.count > 0)) start = true;
    if (!start) {
        Finding f;
        f.severity = 1;
        f.text = "No start point (EIPlayerStart): Harry appears where the script puts him, or at the origin.";
        f.fixLabel = "Add one at the view's centre";
        const float c[3] = {viewCentre ? viewCentre[0] : 0, viewCentre ? viewCentre[1] : 0, viewCentre ? viewCentre[2] : 0};
        const Archive* ap = &a;
        f.fix = [c, ap](LevelDoc& doc, std::string& msg) {
            LevelDoc src;
            std::string err;
            if (!src.Open(*ap, "a04", Crc32Upper("a04"), false, err)) {
                msg = "the Altar of Huitaca's start point is needed as a model: " + err;
                return false;
            }
            for (Ref r : src.All())
                if (src.groups[static_cast<size_t>(r.group)].cls == "EIPlayerStart") {
                    doc.Import(src, r, c, msg);
                    return true;
                }
            msg = "no start point found to copy";
            return false;
        };
        out.push_back(f);
    }
    // 4. the in-game repair's notes
    Bytes rf;
    if (ReadFileAll(RepairFile(a, d), rf) && !rf.empty()) {
        std::string t(rf.begin(), rf.end());
        std::set<uint32_t> skip;
        std::set<std::string> skipCls;
        size_t p = 0;
        while (p < t.size()) {
            size_t e = t.find('\n', p);
            if (e == std::string::npos) e = t.size();
            const std::string line = t.substr(p, e - p);
            unsigned h;
            char cls[96];
            if (line.compare(0, 10, "skipclass ") == 0 && std::sscanf(line.c_str() + 10, "%95s", cls) == 1) skipCls.insert(cls);
            else if (line.compare(0, 5, "skip ") == 0 && std::sscanf(line.c_str() + 5, "%x", &h) == 1) skip.insert(h);
            p = e + 1;
        }
        Finding f;
        f.severity = 0;
        f.text = "The in-game repair leaves out " + std::to_string(skip.size()) + " object(s)" +
                 (skipCls.empty() ? std::string() : " and every " + std::to_string(skipCls.size()) + " kind(s) of object") +
                 " that crashed this level (mods\\repair). They are left out on every load; here they can be taken out of the copy for good.";
        f.fixLabel = "Take them out of the copy";
        f.fix = [skip, skipCls](LevelDoc& doc, std::string& msg) {
            int n = 0;
            for (Group& g : doc.groups) {
                if (skipCls.count(g.cls)) {
                    n += static_cast<int>(g.split ? g.records.size() : g.count);
                    g.records.clear(), g.raw.clear(), g.count = 0, g.split = true;
                    continue;
                }
                for (size_t k = g.records.size(); k-- > 0;)
                    if (g.records[k].data.size() >= 4 && skip.count(U32(g.records[k].data.data()))) g.records.erase(g.records.begin() + static_cast<long>(k)), ++n;
            }
            doc.dirty = n > 0;
            msg = std::to_string(n) + " object(s) taken out of the copy.";
            return true;
        };
        out.push_back(f);
    }
    // 5. what can't be edited
    int raw = 0;
    for (const Group& g : d.groups)
        if (!g.split) raw += static_cast<int>(g.count);
    if (raw) {
        Finding f;
        f.text = std::to_string(raw) + " object(s) of kinds whose records can't be told apart here: they are kept as they are (not listed).";
        out.push_back(f);
    }
    return out;
}

}  // namespace studio
