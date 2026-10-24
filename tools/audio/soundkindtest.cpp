// Runs the export's voice / effects sorting (src/launcher/soundkind.cpp) over a folder of exported
// sound effects (Game\export\sounds) and prints one line per file: kind, reason, voicing, pitch.
//   g++ -O2 -std=c++17 -Isrc tools/audio/soundkindtest.cpp src/launcher/soundkind.cpp -o soundkindtest
//   ./soundkindtest <folder>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "launcher/soundkind.h"

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    int nv = 0, ne = 0;
    std::vector<std::filesystem::path> files;
    for (auto& e : std::filesystem::directory_iterator(argv[1]))
        if (e.path().extension() == ".wav") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (auto& p : files) {
        std::ifstream f(p, std::ios::binary);
        std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
        uint16_t ch = 0;
        uint32_t rate = 0;
        const int16_t* data = nullptr;
        size_t len = 0;
        for (size_t o = 12; o + 8 <= b.size();) {
            uint32_t n;
            std::memcpy(&n, &b[o + 4], 4);
            if (!std::memcmp(&b[o], "fmt ", 4)) std::memcpy(&ch, &b[o + 10], 2), std::memcpy(&rate, &b[o + 12], 4);
            if (!std::memcmp(&b[o], "data", 4)) data = reinterpret_cast<const int16_t*>(&b[o + 8]), len = std::min<size_t>(n, b.size() - o - 8);
            o += 8 + n + (n & 1);
        }
        if (!data || !ch) continue;
        const auto v = soundkind::Measure(data, len / 2 / ch, ch, static_cast<int>(rate));
        const auto r = soundkind::Classify(p.stem().string(), v);
        (r.voice ? nv : ne)++;
        std::printf("%s\t%s\t%s\t%.2f\t%.0f\n", r.voice ? "voice" : "effect", p.stem().string().c_str(), r.why.c_str(), v.voiced, v.f0);
    }
    std::fprintf(stderr, "%d voice, %d effects\n", nv, ne);
}
