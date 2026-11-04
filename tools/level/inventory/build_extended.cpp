// build_extended.exe <Game\> : the level studio's ptfextended map without the launcher
#include <cstdio>
#include <string>

#include "../../../src/core/config.h"
#include "../../../src/studio/archive.h"
#include "../../../src/studio/extended.h"

FixConfig g_cfg;
static std::string g_cfgPath;
const char* ConfigPath() { return g_cfgPath.c_str(); }

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    g_cfgPath = std::string(argv[1]) + "ptlefix.ini";
    studio::Archive a;
    if (!a.Open(argv[1])) return std::printf("no archives\n"), 1;
    std::string log;
    const bool ok = studio::BuildExtended(a, log);
    std::printf("%s\n", log.c_str());
    return ok ? 0 : 2;
}
