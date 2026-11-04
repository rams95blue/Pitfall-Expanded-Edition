// merge_check <level.lvl> <world model.bin> <model hash hex> <map> <out level> <out model>: the Map
// Editor's "Build into the level" (mapcore::MergeIntoLevel) without the editor, natively:
//   g++ -D_strnicmp=strncasecmp -std=c++17 -O2 -I src tools/level/inventory/merge_check.cpp src/mapcore/compile.cpp \
//       src/mapcore/mapfile.cpp src/mapcore/geom.cpp src/qol/leveldata.cpp -o merge_check
// merge_all.sh runs it over every level (the regression check).
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <iterator>
#include "mapcore/compile.h"
#include "mapcore/mapfile.h"
using namespace mapcore;
static Bytes Rd(const char* p) { std::ifstream f(p, std::ios::binary); return Bytes(std::istreambuf_iterator<char>(f), {}); }
int main(int argc, char** argv) {
    // argv: level model hashhex mapfile outlevel outmodel
    Bytes lv = Rd(argv[1]), md = Rd(argv[2]);
    std::ifstream mf(argv[4]); std::string text((std::istreambuf_iterator<char>(mf)), {});
    Map m; std::string err, log;
    if (!Parse(text, m, err)) return std::printf("parse: %s\n", err.c_str()), 1;
    Bytes ol, om; std::vector<uint32_t> sh;
    if (!MergeIntoLevel(m, lv, md, (uint32_t)std::strtoul(argv[3], nullptr, 16), ol, om, sh, log, err)) return std::printf("merge: %s\n", err.c_str()), 1;
    std::printf("%s; shaders:", log.c_str()); for (auto s : sh) std::printf(" %08x", s); std::printf("\n");
    std::ofstream(argv[5], std::ios::binary).write((const char*)ol.data(), ol.size());
    std::ofstream(argv[6], std::ios::binary).write((const char*)om.data(), om.size());
    return 0;
}
