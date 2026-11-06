// The game's own textures, read straight from its data files by name (Data\index.ind + textures.arc), for the
// Expanded Edition's effects that use the game's art without shipping any of it (wet.cpp: the water droplet and
// the rain splash frames). The archive layout and the TXFL texture records are the launcher exporter's
// (src/launcher/exporter.cpp LoadIndex / DecodeTexture); only the formats the game's textures use are read.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"

namespace gametex {
namespace {

using Bytes = std::vector<uint8_t>;
uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

bool ReadAt(HANDLE h, uint32_t off, uint32_t n, Bytes& out) {
    out.resize(n);
    LARGE_INTEGER at;
    at.QuadPart = off;
    DWORD got = 0;
    return SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && (n == 0 || ReadFile(h, out.data(), n, &got, nullptr)) && got == n;
}
std::string DataDir() {
    std::string d = ConfigPath();
    d = d.substr(0, d.find_last_of("\\/") + 1);
    return d + "data\\";
}

std::vector<uint32_t> Morton(UINT w, UINT h) {
    std::vector<uint32_t> m(static_cast<size_t>(w) * h);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            uint32_t v = 0;
            int bit = 0;
            for (int i = 0; i < 16; ++i) {
                if ((1u << i) < w) v |= ((x >> i) & 1u) << bit++;
                if ((1u << i) < h) v |= ((y >> i) & 1u) << bit++;
            }
            m[static_cast<size_t>(y) * w + x] = v;
        }
    return m;
}
uint32_t Rgb565(uint16_t c) {
    const uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return 0xFF000000u | ((r << 3) | (r >> 2)) << 16 | ((g << 2) | (g >> 4)) << 8 | ((b << 3) | (b >> 2));
}
uint32_t Mix(uint32_t a, uint32_t b, int wa, int wb, int d) {
    uint32_t o = 0xFF000000u;
    for (int s = 0; s < 24; s += 8) o |= ((((a >> s) & 0xFF) * wa + ((b >> s) & 0xFF) * wb) / d) << s;
    return o;
}
// TXFL record -> BGRA pixels (A8R8G8B8 order in a uint32)
bool Decode(const Bytes& d, std::vector<uint32_t>& px, UINT& w, UINT& h) {
    if (d.size() < 32 || std::memcmp(d.data(), "TXFL", 4) != 0) return false;
    size_t e = 4;
    while (e < d.size() && d[e]) ++e;
    if (e + 21 > d.size()) return false;
    const uint8_t fmt = d[e + 1];
    w = U16(&d[e + 3]);
    h = U16(&d[e + 5]);
    const size_t p = e + 1 + 20;
    if (!w || !h || w > 4096 || h > 4096) return false;
    px.assign(static_cast<size_t>(w) * h, 0);
    if (fmt == 0x8E || fmt == 0x90) {  // DXT1 / DXT3
        const bool dxt3 = fmt == 0x90;
        const size_t bs = dxt3 ? 16 : 8;
        const UINT bw = (w + 3) / 4, bh = (h + 3) / 4;
        if (p + static_cast<size_t>(bw) * bh * bs > d.size()) return false;
        for (UINT by = 0; by < bh; ++by)
            for (UINT bx = 0; bx < bw; ++bx) {
                const uint8_t* b = &d[p + (static_cast<size_t>(by) * bw + bx) * bs];
                const uint8_t* c = dxt3 ? b + 8 : b;
                const uint16_t c0 = U16(c), c1 = U16(c + 2);
                uint32_t pal[4] = {Rgb565(c0), Rgb565(c1), 0, 0};
                if (c0 > c1 || dxt3) pal[2] = Mix(pal[0], pal[1], 2, 1, 3), pal[3] = Mix(pal[0], pal[1], 1, 2, 3);
                else pal[2] = Mix(pal[0], pal[1], 1, 1, 2), pal[3] = 0;
                const uint32_t bits = U32(c + 4);
                for (int i = 0; i < 16; ++i) {
                    const UINT x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x >= w || y >= h) continue;
                    uint32_t v = pal[(bits >> (i * 2)) & 3];
                    if (dxt3) v = (v & 0xFFFFFFu) | (((b[i / 2] >> ((i & 1) * 4)) & 0xFu) * 17) << 24;
                    px[static_cast<size_t>(y) * w + x] = v;
                }
            }
        return true;
    }
    if (fmt == 0x8D) {  // 8-bit palettized, swizzled; palette RGBA
        if (p + static_cast<size_t>(w) * h + 1024 > d.size()) return false;
        const std::vector<uint32_t> m = Morton(w, h);
        const uint8_t* pal = &d[p + static_cast<size_t>(w) * h];
        for (size_t i = 0; i < px.size(); ++i) {
            const uint8_t* c = pal + d[p + m[i]] * 4;
            px[i] = static_cast<uint32_t>(c[3]) << 24 | static_cast<uint32_t>(c[0]) << 16 | static_cast<uint32_t>(c[1]) << 8 | c[2];
        }
        return true;
    }
    if (fmt == 0x8C) {  // 32-bit BGRA, swizzled
        if (p + static_cast<size_t>(w) * h * 4 > d.size()) return false;
        const std::vector<uint32_t> m = Morton(w, h);
        for (size_t i = 0; i < px.size(); ++i) px[i] = U32(&d[p + static_cast<size_t>(m[i]) * 4]);
        return true;
    }
    return false;
}

uint32_t Crc32(uint32_t crc, const uint8_t* p, size_t n) {
    static uint32_t tab[256];
    if (!tab[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
            tab[i] = c;
        }
    crc = ~crc;
    while (n--) crc = tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

// 0.63.1, the texture picker: content hash (textures.cpp's, the export's <CRC>_ prefix) -> the texture's name.
// Built once, on a background thread, by reading every record of the archive (about 40 MB).
std::unordered_map<uint32_t, std::string> g_names;
volatile LONG g_namesState = 0;  // 0 not started, 1 building, 2 ready
DWORD WINAPI BuildNames(void*) {
    std::unordered_map<uint32_t, std::string> names;
    const std::string dir = DataDir();
    Bytes d;
    HANDLE ind = CreateFileA((dir + "index.ind").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (ind != INVALID_HANDLE_VALUE) {
        const DWORD sz = GetFileSize(ind, nullptr);
        if (sz == INVALID_FILE_SIZE || sz <= 8 || !ReadAt(ind, 0, sz, d)) d.clear();
        CloseHandle(ind);
    }
    HANDLE arc = d.empty() ? INVALID_HANDLE_VALUE
                           : CreateFileA((dir + "textures.arc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (arc != INVALID_HANDLE_VALUE) {
        const uint32_t n = U32(&d[0]);
        for (uint32_t i = 0; n <= 1000 && i + 1 < n; i += 2) {
            const uint32_t no = U32(&d[4 + i * 4]), to = U32(&d[4 + (i + 1) * 4]);
            if (no >= d.size() || to + 4 > d.size()) break;
            if (std::strcmp(reinterpret_cast<const char*>(&d[no]), "Textures") != 0) continue;
            const uint32_t cnt = U32(&d[to]);
            if (to + 4 + static_cast<size_t>(cnt) * 12 > d.size()) break;
            Bytes rec;
            std::vector<uint32_t> px;
            for (uint32_t k = 0; k < cnt; ++k) {
                const uint32_t off = U32(&d[to + 4 + cnt * 4 + k * 8]), size = U32(&d[to + 4 + cnt * 4 + k * 8 + 4]);
                if (size < 32 || size > (64u << 20) || !ReadAt(arc, off, size, rec) || std::memcmp(rec.data(), "TXFL", 4) != 0) continue;
                size_t e = 4;
                while (e < rec.size() && rec[e]) ++e;
                if (e + 21 > rec.size()) continue;
                const std::string name(reinterpret_cast<const char*>(&rec[4]), e - 4);
                const uint8_t fmt = rec[e + 1];
                const UINT w = U16(&rec[e + 3]), h = U16(&rec[e + 5]);
                const size_t p = e + 1 + 20;
                uint32_t crc = 0;
                bool ok = false;
                if (fmt == 0x8E || fmt == 0x90) {  // DXT1 / DXT3: the blocks as they are uploaded
                    const size_t n2 = static_cast<size_t>((w + 3) / 4) * ((h + 3) / 4) * (fmt == 0x90 ? 16 : 8);
                    if (p + n2 <= rec.size()) crc = Crc32(0, &rec[p], n2), ok = true;
                } else {  // palettized / 32-bit: the decoded pixels
                    UINT w2, h2;
                    if (Decode(rec, px, w2, h2)) crc = Crc32(0, reinterpret_cast<const uint8_t*>(px.data()), px.size() * 4), ok = true;
                }
                if (!ok) continue;
                auto it = names.find(crc);
                if (it == names.end()) names.emplace(crc, name);
                else if (it->second.find(name) == std::string::npos && it->second.size() < 200) it->second += " / " + name;
            }
        }
        CloseHandle(arc);
    }
    g_names.swap(names);
    LOG("gametex: %d texture names read for the texture picker", static_cast<int>(g_names.size()));
    InterlockedExchange(&g_namesState, 2);
    return 0;
}

}  // namespace

// The name of the game texture with content hash `hash` ("" if none; nullptr while the list is being read).
const char* NameOf(uint32_t hash) {
    if (InterlockedCompareExchange(&g_namesState, 1, 0) == 0) {
        HANDLE t = CreateThread(nullptr, 0, &BuildNames, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else InterlockedExchange(&g_namesState, 2);
    }
    if (g_namesState != 2) return nullptr;
    auto it = g_names.find(hash);
    return it != g_names.end() ? it->second.c_str() : "";
}

// The texture called `name` in the game's textures.arc (the name stored in the record, as the launcher's export
// shows it after the hash): its pixels, or false. Reads the index once per call: meant for a few textures at start.
bool Load(const char* name, std::vector<uint32_t>& px, UINT& w, UINT& h) {
    const std::string dir = DataDir();
    HANDLE ind = CreateFileA((dir + "index.ind").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (ind == INVALID_HANDLE_VALUE) return false;
    Bytes d;
    const DWORD sz = GetFileSize(ind, nullptr);
    const bool ok = sz != INVALID_FILE_SIZE && sz > 8 && ReadAt(ind, 0, sz, d);
    CloseHandle(ind);
    if (!ok) return false;
    const uint32_t n = U32(&d[0]);
    if (n > 1000 || 4 + (n + 1) * 4 > d.size()) return false;
    HANDLE arc = CreateFileA((dir + "textures.arc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (arc == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    const size_t nl = std::strlen(name);
    for (uint32_t i = 0; i + 1 < n && !found; i += 2) {
        const uint32_t no = U32(&d[4 + i * 4]), to = U32(&d[4 + (i + 1) * 4]);
        if (no >= d.size() || to + 4 > d.size()) break;
        if (std::strcmp(reinterpret_cast<const char*>(&d[no]), "Textures") != 0) continue;
        const uint32_t cnt = U32(&d[to]);
        if (to + 4 + static_cast<size_t>(cnt) * 12 > d.size()) break;
        Bytes head;
        for (uint32_t k = 0; k < cnt && !found; ++k) {
            const uint32_t off = U32(&d[to + 4 + cnt * 4 + k * 8]), size = U32(&d[to + 4 + cnt * 4 + k * 8 + 4]);
            if (size < 32 || !ReadAt(arc, off, static_cast<uint32_t>(nl + 5 < size ? nl + 5 : size), head)) continue;
            if (std::memcmp(head.data(), "TXFL", 4) != 0 || std::memcmp(&head[4], name, nl) != 0 || head[4 + nl] != 0) continue;
            Bytes rec;
            found = ReadAt(arc, off, size, rec) && Decode(rec, px, w, h);
        }
    }
    CloseHandle(arc);
    LOG("gametex: %s %s", name, found ? "read from the game's textures" : "NOT found in the game's textures");
    return found;
}

}  // namespace gametex
