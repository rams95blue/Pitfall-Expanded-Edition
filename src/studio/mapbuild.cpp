#include "mapbuild.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>

#include "archive.h"
#include "leveldoc.h"

namespace studio {
namespace {

uint32_t U32(const Bytes& b) { return b.size() >= 4 ? (b[0] | b[1] << 8 | b[2] << 16 | static_cast<uint32_t>(b[3]) << 24) : 0; }

std::set<uint32_t> Names(const char* fmt) {
    std::set<uint32_t> s;
    char nm[32];
    for (int k = 1; k < 200; ++k) std::snprintf(nm, sizeof(nm), fmt, k), s.insert(Crc32Upper(nm));
    return s;
}

void DropOurs(LevelDoc& d, const std::set<uint32_t>& ours, const char* cls) {
    for (Group& g : d.groups)
        if ((!cls || g.cls == cls) && g.split)
            g.records.erase(std::remove_if(g.records.begin(), g.records.end(), [&](const Record& r) { return ours.count(U32(r.data)) > 0; }),
                            g.records.end());
}

uint32_t LevelHashOf(const std::string& name) {
    return name.size() == 9 && name[0] == '#' ? static_cast<uint32_t>(std::strtoul(name.c_str() + 1, nullptr, 16)) : Crc32Upper(name.c_str());
}

}  // namespace

bool PutWaters(LevelDoc& d, const std::vector<mapcore::Water>& waters, const Archive& a, std::string& log) {
    DropOurs(d, Names("buildwater%02d"), "EIWaterType");
    if (waters.empty()) return true;
    const uint32_t kDonor = 0xDEDA69BCu;  // a100, the Jungle Valley
    LevelDoc donor;
    donor.original = true;
    std::string err;
    const Group* dg = nullptr;
    if (donor.Open(a, "a100", kDonor, false, err))
        for (const Group& g : donor.groups)
            if (g.cls == "EIWaterType" && g.split && !g.records.empty() && g.records[0].data.size() == 102) dg = &g;
    Group* tg = nullptr;
    for (Group& g : d.groups)
        if (g.cls == "EIWaterType") tg = &g;
    if (!dg) {
        log += " Water left out: the Jungle Valley's water can't be read.";
        return false;
    }
    if (tg && (!tg->split || tg->version != dg->version)) {
        log += " Water left out: the level's own water records are of another kind.";
        return false;
    }
    if (!tg) {  // groups stay in the game's (alphabetical) order
        Group g;
        g.cls = "EIWaterType", g.version = dg->version, g.split = true;
        auto at = std::find_if(d.groups.begin(), d.groups.end(), [](const Group& x) { return x.cls > std::string("EIWaterType"); });
        tg = &*d.groups.insert(at, g);
    }
    int k = 0;
    char nm[32];
    for (mapcore::Water w : waters) {
        std::snprintf(nm, sizeof(nm), "buildwater%02d", ++k);
        w.name = nm;
        Record r;
        if (!mapcore::WaterRecord(dg->records[0].data, w, r.data)) continue;
        r.posOff = 16, r.name = w.name;
        tg->records.push_back(std::move(r));
    }
    size_t n = 0;
    for (const leveldata::ResRef& rr : leveldata::Closure(donor.ds, dg->records[0].data, kDonor))
        if (!d.ds.Find(rr.sec->name.c_str(), rr.ent->hash)) d.ds.Put(rr.sec->name.c_str(), rr.ent->hash, rr.ent->data), ++n;
    d.dirty = true;
    log += " " + std::to_string(k) + " water volume(s)" + (n ? " (" + std::to_string(n) + " resources for it from the Jungle Valley)" : "") + ".";
    return true;
}

int PutTemplates(LevelDoc& d, const std::vector<mapcore::Placed>& placed, const Archive& a, std::string& log) {
    DropOurs(d, Names("BuildObj%02d"), nullptr);
    if (placed.empty()) return 0;
    std::map<std::string, std::unique_ptr<LevelDoc>> src;  // levels read once
    int k = 0, done = 0;
    std::string bad;
    for (const mapcore::Placed& p : placed) {
        ++k;
        // "<level>:<object>", the level a story / unused name, "#hash", or "proto:#hash" (the Xbox
        // prototype's, imported)
        const size_t c = p.spec.rfind(':');
        const bool proto = p.spec.compare(0, 6, "proto:") == 0;
        const std::string lv = p.spec.substr(proto ? 6 : 0, c - (proto ? 6 : 0)), what = p.spec.substr(c + 1);
        auto& s = src[lv];
        std::string err;
        if (!s) {
            s = std::make_unique<LevelDoc>();
            s->original = true;
            if (!s->Open(a, lv, LevelHashOf(lv), proto, err)) {
                bad += (bad.empty() ? "" : "; ") + p.cls + " (" + p.spec + "): " + err;
                s.reset(new LevelDoc());  // empty: no records, so the next one fails quickly too
                continue;
            }
        }
        // the record: by name, or "<Class>#<n>"
        Ref pick;
        const size_t h = what.find('#');
        if (h != std::string::npos) {
            const std::string cls = what.substr(0, h);
            const int n = std::atoi(what.c_str() + h + 1);
            for (size_t g = 0; g < s->groups.size() && pick.group < 0; ++g)
                if (s->groups[g].cls == cls && s->groups[g].split && n >= 0 && n < static_cast<int>(s->groups[g].records.size()))
                    pick = {static_cast<int>(g), n};
        } else {
            for (Ref r : s->All())
                if (_stricmp(s->Get(r)->name.c_str(), what.c_str()) == 0) {
                    pick = r;
                    break;
                }
        }
        if (pick.group < 0) {
            bad += (bad.empty() ? "" : "; ") + p.cls + ": no " + what + " in " + lv;
            continue;
        }
        std::string l;
        if (p.bring >= 0) {  // with what it comes with: names kept, so their references hold
            std::vector<Ref> set = s->Linked(pick);
            float c0[3];
            if (p.bring > 0 && s->Position(pick, c0))
                for (Ref q : s->All()) {
                    float q0[3];
                    if (!s->Position(q, q0)) continue;
                    const float dx = q0[0] - c0[0], dy = q0[1] - c0[1], dz = q0[2] - c0[2];
                    if (dx * dx + dy * dy + dz * dz > p.bring * p.bring) continue;
                    bool in = false;
                    for (Ref o : set) in = in || (o.group == q.group && o.record == q.record);
                    if (!in) set.push_back(q);
                }
            const std::vector<Ref> made = d.ImportSet(*s, set, p.pos, l);
            if (made.empty()) {
                bad += (bad.empty() ? "" : "; ") + p.cls + ":" + l;
                continue;
            }
            log += " " + p.cls + ":" + l;
            ++done;
            continue;
        }
        const Ref n = d.Import(*s, pick, p.pos, l);
        if (n.group < 0) {
            bad += (bad.empty() ? "" : "; ") + p.cls + ": " + l;
            continue;
        }
        // renamed BuildObjNN (a rebuild takes the last build's objects out by these names)
        Record& r = d.groups[static_cast<size_t>(n.group)].records[static_cast<size_t>(n.record)];
        char nm[32];
        std::snprintf(nm, sizeof(nm), "BuildObj%02d", k);
        const long po0 = leveldata::PositionAfterName(r.data);
        if (!r.name.empty() && po0 >= 0 && static_cast<int>(po0) == r.posOff) {
            r.data = leveldata::RenameRecord(r.data, nm, p.pos);
            const long po = leveldata::PositionAfterName(r.data);
            r.posOff = po >= 0 ? static_cast<int>(po) : -1;
        } else {
            const uint32_t hh = Crc32Upper(nm);
            std::memcpy(r.data.data(), &hh, 4);
        }
        r.name = nm;
        ++done;
    }
    log += " " + std::to_string(done) + " of " + std::to_string(placed.size()) + " game object(s)." + (bad.empty() ? "" : " Not placed: " + bad + ".");
    return done;
}

bool CompileOnGym(const Archive& a, const mapcore::Map& m, const std::string& name, LevelDoc& out, std::string& log) {
    const uint32_t kGym = 0xE9809967u;
    Bytes gymLevel, gymDs;
    if (!a.ReadOriginal("Levels", kGym, gymLevel) || !a.ReadOriginal("Datasets", kGym, gymDs)) {
        log = "the test map (gym) isn't in the game's archives";
        return false;
    }
    mapcore::Options o;
    Bytes model, level;
    std::string clog, err;
    if (!mapcore::CompileLevel(m, name.c_str(), gymLevel, false, o, model, level, clog, err)) {
        log = err;
        return false;
    }
    const uint32_t h = Crc32Upper(name.c_str());
    leveldata::Dataset ds;
    if (!ds.Parse(gymDs.data(), gymDs.size())) {
        log = "the gym's dataset can't be read";
        return false;
    }
    if (leveldata::DsSection* lv = ds.Section("Levels")) lv->entries.clear();
    if (leveldata::DsSection* ms = ds.Section("Models"))
        for (size_t i = ms->entries.size(); i-- > 0;)
            if (ms->entries[i].hash == kGym) ms->entries.erase(ms->entries.begin() + static_cast<long>(i));
    ds.name = name;
    ds.Put("Models", h, model);
    ds.Put("Levels", h, level);
    if (!out.OpenData(name, h, ds.Build(), level, err)) {
        log = err;
        return false;
    }
    log = clog + ".";
    PutWaters(out, mapcore::WatersOf(m, o), a, log);
    PutTemplates(out, mapcore::TemplatesOf(m, o), a, log);
    return true;
}

bool SaveBuilt(const LevelDoc& d, const std::string& packDir, std::string& err) {
    const Bytes level = d.BuildLevel();
    leveldata::Dataset ds = d.ds;
    ds.Put("Levels", d.hash, level);
    MakeDirs(packDir + "res\\Levels\\");
    MakeDirs(packDir + "res\\Datasets\\");
    if (!WriteFileAll(packDir + "res\\Levels\\" + d.name + ".bin", level) || !WriteFileAll(packDir + "res\\Datasets\\" + d.name + ".bin", ds.Build())) {
        err = "could not write " + packDir;
        return false;
    }
    return true;
}

bool WriteExits(const std::string& packDir, uint32_t levelHash, const std::string& text) {
    char b[32];
    std::snprintf(b, sizeof(b), "%08x.txt", static_cast<unsigned>(levelHash));
    const std::string dir = packDir + "exits\\";
    if (text.empty()) {
        DeleteFileA((dir + b).c_str());
        RemoveDirectoryA(dir.c_str());
        return true;
    }
    MakeDirs(dir);
    return WriteFileAll(dir + b, Bytes(text.begin(), text.end()));
}

}  // namespace studio
