// objects.exe <Game\> <level|all> [class or name filter] [linked]: every object of a level (or of every
// level: story, unused, the Xbox prototype's) with its class, name and position; "linked" adds what
// each one comes with (LevelDoc::Linked: what it names, and the nearby triggers naming it), which is
// what the Map Editor's game objects bring along.
#include <cstdio>
#include <cstring>
#include <string>

#include "../../../src/core/config.h"
#include "../../../src/game/levellist.h"
#include "../../../src/studio/archive.h"
#include "../../../src/studio/leveldoc.h"

FixConfig g_cfg;
static std::string g_cfgPath;
const char* ConfigPath() { return g_cfgPath.c_str(); }


static bool Match(const std::string& a, const char* f) {
    if (!f || !*f) return true;
    std::string x = a, y = f;
    for (char& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : y) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return x.find(y) != std::string::npos;
}
static void One(const studio::Archive& a, const std::string& name, uint32_t hash, bool proto, const char* filter, bool linked) {
    studio::LevelDoc d;
    d.original = true;
    std::string err;
    if (!d.Open(a, name, hash, proto, err)) return;
    for (studio::Ref r : d.All()) {
        const std::string& cls = d.groups[static_cast<size_t>(r.group)].cls;
        const studio::Record* x = d.Get(r);
        if (!Match(cls, filter) && !Match(x->name, filter)) continue;
        float p[3] = {0, 0, 0};
        const bool pos = d.Position(r, p);
        std::printf("%-12s %-28s %-28s", name.c_str(), cls.c_str(), x->name.empty() ? "-" : x->name.c_str());
        if (pos) std::printf(" %8.1f %8.1f %8.1f", p[0], p[1], p[2]);
        std::printf("\n");
        if (linked)
            for (studio::Ref q : d.Linked(r))
                if (q.group != r.group || q.record != r.record)
                    std::printf("%12s   + %-26s %s\n", "", d.groups[static_cast<size_t>(q.group)].cls.c_str(), d.Get(q)->name.c_str());
    }
}

int main(int argc, char** argv) {
    if (argc < 3) return std::printf("objects.exe <Game\\> <level|all> [filter] [linked]\n"), 1;
    g_cfgPath = std::string(argv[1]) + "ptlefix.ini";
    studio::Archive a;
    if (!a.Open(argv[1])) return std::printf("no archives\n"), 1;
    const char* filter = argc > 3 ? argv[3] : "";
    const bool linked = argc > 4 && !std::strcmp(argv[4], "linked");
    const std::string lv = argv[2];
    if (lv != "all") {
        const bool hashName = lv[0] == '#';
        One(a, lv, hashName ? static_cast<uint32_t>(std::strtoul(lv.c_str() + 1, nullptr, 16)) : studio::Crc32Upper(lv.c_str()), false, filter, linked);
        return 0;
    }
    for (int i = 0; i < levels::kKnownCount; ++i) One(a, levels::kKnown[i], studio::Crc32Upper(levels::kKnown[i]), false, filter, linked);
    for (int i = 0; i < levels::kUnusedCount; ++i) {
        const char* n = levels::kUnused[i];
        One(a, n, n[0] == '#' ? static_cast<uint32_t>(std::strtoul(n + 1, nullptr, 16)) : studio::Crc32Upper(n), false, filter, linked);
    }
    return 0;
}
