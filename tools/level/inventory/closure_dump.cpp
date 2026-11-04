// closure_dump.exe <Game\> <level> <hash hex> <proto 0/1> <object name>: what an object needs, by name
#include <cstdio>
#include <cstdlib>
#include <string>

#include "../../../src/core/config.h"
#include "../../../src/studio/archive.h"
#include "../../../src/studio/leveldoc.h"

FixConfig g_cfg;
static std::string g_cfgPath;
const char* ConfigPath() { return g_cfgPath.c_str(); }

int main(int argc, char** argv) {
    if (argc < 6) return 1;
    g_cfgPath = std::string(argv[1]) + "ptlefix.ini";
    studio::Archive a;
    a.Open(argv[1]);
    studio::LevelDoc d;
    std::string err;
    if (!d.Open(a, argv[2], std::strtoul(argv[3], nullptr, 16), argv[4][0] == '1', err)) return std::printf("%s\n", err.c_str()), 1;
    for (studio::Ref r : d.All()) {
        if (d.Get(r)->name != argv[5]) continue;
        for (auto& rr : leveldata::Closure(d.ds, d.Get(r)->data, d.hash)) {
            std::string s;
            for (size_t i = 0; i < rr.ent->data.size() && i < 80; ++i) {
                const char c = static_cast<char>(rr.ent->data[i]);
                s += (c >= 32 && c < 127) ? c : '.';
            }
            std::printf("%-14s %08x %7zu  %s\n", rr.sec->name.c_str(), rr.ent->hash, rr.ent->data.size(), s.c_str());
        }
    }
    // every section's entries whose text mentions the argument 6 (e.g. "mole")
    if (argc > 6)
        for (auto& s : d.ds.sections)
            for (auto& e : s.entries) {
                std::string t(e.data.begin(), e.data.begin() + std::min<size_t>(e.data.size(), 200));
                for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (t.find(argv[6]) != std::string::npos) {
                    std::string v;
                    for (size_t i = 0; i < e.data.size() && i < 90; ++i) v += (e.data[i] >= 32 && e.data[i] < 127) ? static_cast<char>(e.data[i]) : '.';
                    std::printf("has '%s': %-10s %08x %7zu %s\n", argv[6], s.name.c_str(), e.hash, e.data.size(), v.c_str());
                    if (argc > 7) {
                        char fn[512];
                        std::snprintf(fn, sizeof fn, "%s\\%s_%08x.bin", argv[7], s.name.c_str(), e.hash);
                        studio::WriteFileAll(fn, e.data);
                    }
                }
            }
    // the objects whose needs include one of those
    if (argc > 6)
        for (studio::Ref r : d.All()) {
            std::string hits;
            for (auto& rr : leveldata::Closure(d.ds, d.Get(r)->data, d.hash)) {
                std::string t(rr.ent->data.begin(), rr.ent->data.begin() + std::min<size_t>(rr.ent->data.size(), 200));
                for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (t.find(argv[6]) != std::string::npos) hits += " " + rr.sec->name;
            }
            float p[3] = {0, 0, 0};
            d.Position(r, p);
            if (!hits.empty()) std::printf("object %s %s at %.1f %.1f %.1f needs:%s\n", d.groups[r.group].cls.c_str(), d.Get(r)->name.c_str(), p[0], p[1], p[2], hits.c_str());
        }
    return 0;
}
