#include "archive.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "../core/modroots.h"

namespace studio {
namespace {

uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

const char* ArcStem(const std::string& sec) {
    static const char* const k[][2] = {{"Levels", "levels"},       {"QuickDatas", "quickdat"}, {"Characters", "characte"}, {"Models", "models"},
                                       {"Animations", "animatio"}, {"Fonts", "fonts"},       {"Movies", "movies"},       {"ParticleTypes", "particle"},
                                       {"Shaders", "shaders"},     {"Textures", "textures"},   {"Sounds", "sounds"},       {"Binaries", "binaries"},
                                       {"Samples", "samples"},     {"AudioStreams", "audiostr"}, {"Scripts", "scripts"},  {"Datasets", "datasets"}};
    for (const auto& e : k)
        if (sec == e[0]) return e[1];
    return nullptr;
}
std::string Hex(uint32_t h) {
    char b[12];
    std::snprintf(b, sizeof(b), "%08x", static_cast<unsigned>(h));
    return b;
}
bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

}  // namespace

uint32_t Crc32Upper(const char* s) {
    static uint32_t t[256];
    if (!t[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; ++s) c = t[(c ^ static_cast<uint8_t>(std::toupper(static_cast<unsigned char>(*s)))) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

bool ReadFileAll(const std::string& path, Bytes& out) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD got = 0;
    const BOOL ok = out.empty() || ::ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
    CloseHandle(h);
    return ok && got == out.size();
}
bool WriteFileAll(const std::string& path, const Bytes& data) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    const BOOL ok = data.empty() || ::WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &w, nullptr);
    CloseHandle(h);
    return ok && w == data.size();
}
void MakeDirs(const std::string& path) {
    for (size_t i = 3; i < path.size(); ++i)
        if (path[i] == '\\' || path[i] == '/') CreateDirectoryA(path.substr(0, i).c_str(), nullptr);
}

bool Archive::Open(const std::string& gameDir) {
    game_ = gameDir;
    secs_.clear();
    const std::string data = gameDir + "data\\";
    Bytes d;
    if (!ReadFileAll(data + "index.ind", d) || d.size() < 8) return false;
    const uint32_t n = U32(&d[0]);
    if (n > 1000 || 4 + (n + 1) * 4 > d.size()) return false;
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        const uint32_t no = U32(&d[4 + i * 4]), to = U32(&d[4 + (i + 1) * 4]);
        if (no >= d.size() || to + 4 > d.size()) break;
        Section s;
        s.name = reinterpret_cast<const char*>(&d[no]);
        const uint32_t cnt = U32(&d[to]);
        if (to + 4 + static_cast<size_t>(cnt) * 12 > d.size()) break;
        for (uint32_t k = 0; k < cnt; ++k)
            s.entries.push_back({U32(&d[to + 4 + k * 4]), U32(&d[to + 4 + cnt * 4 + k * 8]), U32(&d[to + 4 + cnt * 4 + k * 8 + 4])});
        if (const char* stem = ArcStem(s.name)) s.arc = data + stem + ".arc";
        secs_.push_back(std::move(s));
    }
    return !secs_.empty();
}

const Archive::Section* Archive::Find(const char* name) const {
    for (const Section& s : secs_)
        if (s.name == name) return &s;
    return nullptr;
}

bool Archive::ReadOriginal(const char* section, uint32_t hash, Bytes& out) const {
    const Section* s = Find(section);
    if (!s || s->arc.empty()) return false;
    for (const Entry& e : s->entries) {
        if (e.hash != hash) continue;
        HANDLE h = CreateFileA(s->arc.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        out.resize(e.size);
        LARGE_INTEGER at;
        at.QuadPart = e.off;
        DWORD got = 0;
        const BOOL ok = SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && (e.size == 0 || ::ReadFile(h, out.data(), e.size, &got, nullptr));
        CloseHandle(h);
        return ok && got == e.size;
    }
    return false;
}

bool Archive::Read(const char* section, uint32_t hash, Bytes& out, std::string* from) const {
    // the loose folder, then the packs that are on, in their order (as modroots.h)
    std::vector<std::pair<std::string, std::string>> roots = {{game_ + "mods\\", "loose files"}};
    for (const modroots::Pack& p : modroots::Packs(game_))
        if (p.on) roots.push_back({game_ + "mods\\packs\\" + p.name + "\\", p.name});
    for (const auto& r : roots) {
        const std::string f = r.first + "res\\" + section + "\\" + Hex(hash) + ".bin";
        if (Exists(f) && ReadFileAll(f, out)) {
            if (from) *from = r.second;
            return true;
        }
    }
    if (from) *from = "the game";
    return ReadOriginal(section, hash, out);
}

std::vector<uint32_t> Archive::Hashes(const char* section) const {
    std::vector<uint32_t> v;
    if (const Section* s = Find(section))
        for (const Entry& e : s->entries) v.push_back(e.hash);
    return v;
}

bool Archive::ReadProto(uint32_t hash, Bytes& dataset, Bytes& level) const {
    const std::string d = game_ + "mods\\ports\\proto\\" + Hex(hash);
    return ReadFileAll(d + ".bin", dataset) && ReadFileAll(d + ".lvl", level);
}

std::vector<uint32_t> Archive::ProtoLevels() const {
    std::vector<uint32_t> v;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((game_ + "mods\\ports\\proto\\*.lvl").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return v;
    do {
        unsigned h = 0;
        if (std::sscanf(fd.cFileName, "%8x", &h) == 1) v.push_back(h);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    std::sort(v.begin(), v.end());
    return v;
}

}  // namespace studio
