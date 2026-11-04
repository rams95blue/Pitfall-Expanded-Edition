// What only the unused and prototype levels have: object classes and models that no story level uses.
// A Windows console tool on the level studio's core (run under Wine on Linux):
//   inventory.exe <Game dir\> [out.txt]
#include <windows.h>

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../../../src/game/levellist.h"
#include "../../../src/studio/archive.h"
#include "../../../src/studio/leveldoc.h"

#include "../../../src/core/config.h"

using namespace studio;

FixConfig g_cfg;  // modroots.cpp: the mod packs' order (none here: the game's files and the proto ports)
static std::string g_cfgPath;
const char* ConfigPath() { return g_cfgPath.c_str(); }

static std::string ModelName(const Bytes& b) {
    std::string s;
    for (size_t i = 0; i < b.size() && i < 64 && b[i] >= 32 && b[i] < 127; ++i) s += static_cast<char>(b[i]);
    return s;
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    FILE* o = argc > 2 ? std::fopen(argv[2], "w") : stdout;
    g_cfgPath = std::string(argv[1]) + "ptlefix.ini";
    Archive a;
    if (!a.Open(argv[1])) {
        std::fprintf(stderr, "no archives\n");
        return 1;
    }
    struct L {
        std::string name, title;
        uint32_t hash;
        bool proto;
        int kind;
    };
    std::vector<L> ls;
    for (int i = 0; i < levels::kKnownCount; ++i) ls.push_back({levels::kKnown[i], levels::kTitle[i], Crc32Upper(levels::kKnown[i]), false, 0});
    for (int i = 0; i < levels::kUnusedCount; ++i) {
        const char* n = levels::kUnused[i];
        ls.push_back({n, levels::kUnusedTitle[i], n[0] == '#' ? static_cast<uint32_t>(std::strtoul(n + 1, nullptr, 16)) : Crc32Upper(n), false, 1});
    }
    for (uint32_t h : a.ProtoLevels()) {
        char b[16];
        std::snprintf(b, sizeof(b), "#%08x", h);
        ls.push_back({b, b, h, true, 2});
    }
    std::set<uint32_t> globalModels;
    for (const char* sec : {"Models", "Animations", "Characters", "Scripts", "Textures", "Shaders", "Sounds", "Samples", "ParticleTypes", "QuickDatas"})
        for (uint32_t h : a.Hashes(sec)) globalModels.insert(h ^ Crc32Upper(sec));
    std::set<std::string> storyCls;
    std::set<uint32_t> storyModels;
    struct Info {
        std::map<std::string, int> cls;                 // class -> count
        std::map<std::string, std::vector<std::string>> names;  // class -> instance names
        std::map<uint32_t, std::string> models;         // dataset models
    };
    std::vector<Info> info(ls.size());
    for (size_t i = 0; i < ls.size(); ++i) {
        LevelDoc d;
        std::string err;
        if (!d.Open(a, ls[i].name, ls[i].hash, ls[i].proto, err)) {
            std::fprintf(o, "# %s: %s\n", ls[i].name.c_str(), err.c_str());
            continue;
        }
        for (Ref r : d.All()) {
            const std::string& c = d.groups[static_cast<size_t>(r.group)].cls;
            info[i].cls[c]++;
            const Record* rec = d.Get(r);
            if (rec && info[i].names[c].size() < 40) info[i].names[c].push_back(rec->name.empty() ? "?" : rec->name);
            if (ls[i].kind == 0) storyCls.insert(c);
        }
        for (auto& s : d.ds.sections) {
            if (s.name == "Levels") continue;
            for (auto& e : s.entries) {
                const uint32_t key = e.hash ^ Crc32Upper(s.name.c_str());
                info[i].models[key] = s.name + " " + std::to_string(e.hash >> 16) + ":" + ModelName(Bytes(e.data.begin() + (e.data.size() > 6 && s.name == "Models" ? 6 : 0), e.data.end()));
                char hx[12];
                std::snprintf(hx, sizeof hx, "%08x ", e.hash);
                info[i].models[key] = std::string(hx) + s.name + " " + ModelName(Bytes(e.data.begin() + (e.data.size() > 6 && s.name == "Models" ? 6 : 0), e.data.end()));
                if (ls[i].kind == 0) storyModels.insert(key);
            }
        }
        std::fprintf(stderr, "%s ok (%zu objects)\n", ls[i].name.c_str(), d.All().size());
    }
    std::fprintf(o, "== story classes: %zu, story dataset models: %zu, archive models: %zu\n", storyCls.size(), storyModels.size(), globalModels.size());
    std::map<uint32_t, std::vector<std::string>> modelWhere;
    std::map<uint32_t, std::string> modelName;
    for (size_t i = 0; i < ls.size(); ++i) {
        if (ls[i].kind == 0) continue;
        std::string line;
        for (auto& kv : info[i].cls)
            if (!storyCls.count(kv.first)) {
                line += "  CLASS " + kv.first + " x" + std::to_string(kv.second) + ":";
                for (auto& n : info[i].names[kv.first]) line += " " + n;
                line += "\n";
            }
        for (auto& kv : info[i].models)
            if (!storyModels.count(kv.first) && !globalModels.count(kv.first))
                modelWhere[kv.first].push_back(ls[i].name), modelName[kv.first] = kv.second;
        if (!line.empty()) std::fprintf(o, "\n[%s] %s\n%s", ls[i].name.c_str(), ls[i].title.c_str(), line.c_str());
    }
    std::fprintf(o, "\n== models in no story level (%zu)\n", modelWhere.size());
    for (auto& kv : modelWhere) {
        std::fprintf(o, "%-60s", modelName[kv.first].c_str());
        for (auto& w : kv.second) std::fprintf(o, " %s", w.c_str());
        std::fprintf(o, "\n");
    }
    // every class with its total count in story levels (for reference)
    std::fprintf(o, "\n== classes per level kind\n");
    std::map<std::string, int> cnt[3];
    for (size_t i = 0; i < ls.size(); ++i)
        for (auto& kv : info[i].cls) cnt[ls[i].kind][kv.first] += kv.second;
    std::set<std::string> all;
    for (auto& m : cnt)
        for (auto& kv : m) all.insert(kv.first);
    for (auto& c : all) std::fprintf(o, "%-32s story %5d unused %5d proto %5d\n", c.c_str(), cnt[0][c], cnt[1][c], cnt[2][c]);
    if (o != stdout) std::fclose(o);
    return 0;
}
