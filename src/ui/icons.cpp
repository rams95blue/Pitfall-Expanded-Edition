// The game's own icon textures for the HUD texts (0.52): an item's or a move's icon beside a hint, the
// way the game's hint boxes show them (<img shader=icon_inv_raft ...>), and the move icons the game
// carries but never shows (icon_inv_superrun, icon_inv_risingstrike, icon_inv_downsmash: its boxes
// use the smaller map-goal versions). Read from the Textures archive by name (CRC-32 of the upper-case
// name; texture packs included), decoded from TXFL and made into a texture on the overlay's device.
#include "icons.h"

#include <d3d9.h>
#include <windows.h>

#include <cctype>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../core/log.h"
#include "../qol/resmod.h"

namespace icons {
namespace {

uint32_t Crc32Upper(const char* s) {
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; ++s) {
        c ^= static_cast<uint8_t>(std::toupper(static_cast<unsigned char>(*s)));
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}
uint16_t G16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t G32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint32_t C565(uint16_t c, uint32_t a = 0xFF) {
    const uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return a << 24 | ((r << 3) | (r >> 2)) << 16 | ((g << 2) | (g >> 4)) << 8 | ((b << 3) | (b >> 2));
}
uint32_t Mix(uint32_t a, uint32_t b, int wa, int wb, int d) {
    uint32_t o = 0xFF000000u;
    for (int s = 0; s < 24; s += 8) o |= ((((a >> s) & 0xFF) * wa + ((b >> s) & 0xFF) * wb) / d) << s;
    return o;
}

// TXFL: "TXFL", name, 0, then fmt at +1, width +3, height +5, pixels from +21 (the top mip first).
// ARGB with alpha, rows as stored (bottom row first).
bool Decode(const std::vector<uint8_t>& d, std::vector<uint32_t>& px, unsigned& w, unsigned& h) {
    if (d.size() < 32 || std::memcmp(d.data(), "TXFL", 4) != 0) return false;
    size_t e = 4;
    while (e < d.size() && d[e]) ++e;
    if (e + 21 > d.size()) return false;
    const uint8_t fmt = d[e + 1];
    w = G16(&d[e + 3]), h = G16(&d[e + 5]);
    const size_t p = e + 21;
    if (!w || !h || w > 1024 || h > 1024) return false;
    px.assign(static_cast<size_t>(w) * h, 0);
    auto morton = [&](unsigned x, unsigned y) {
        uint32_t v = 0;
        int bit = 0;
        for (int i = 0; i < 16; ++i) {
            if ((1u << i) < w) v |= ((x >> i) & 1u) << bit++;
            if ((1u << i) < h) v |= ((y >> i) & 1u) << bit++;
        }
        return v;
    };
    if (fmt == 0x8E) {  // DXT1 (1-bit alpha)
        const unsigned bw = (w + 3) / 4, bh = (h + 3) / 4;
        if (p + static_cast<size_t>(bw) * bh * 8 > d.size()) return false;
        for (unsigned by = 0; by < bh; ++by)
            for (unsigned bx = 0; bx < bw; ++bx) {
                const uint8_t* c = &d[p + (static_cast<size_t>(by) * bw + bx) * 8];
                const uint16_t c0 = G16(c), c1 = G16(c + 2);
                uint32_t pal[4] = {C565(c0), C565(c1), 0, 0};
                if (c0 > c1) pal[2] = Mix(pal[0], pal[1], 2, 1, 3), pal[3] = Mix(pal[0], pal[1], 1, 2, 3);
                else pal[2] = Mix(pal[0], pal[1], 1, 1, 2), pal[3] = 0;
                const uint32_t bits = G32(c + 4);
                for (int i = 0; i < 16; ++i) {
                    const unsigned x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x < w && y < h) px[static_cast<size_t>(y) * w + x] = pal[(bits >> (i * 2)) & 3];
                }
            }
        return true;
    }
    if (fmt == 0x8D) {  // 8-bit palette (RGBA entries), Morton order
        if (p + static_cast<size_t>(w) * h + 1024 > d.size()) return false;
        const uint8_t* pal = &d[p + static_cast<size_t>(w) * h];
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const uint8_t* c = pal + d[p + morton(x, y)] * 4;
                px[static_cast<size_t>(y) * w + x] = static_cast<uint32_t>(c[3]) << 24 | static_cast<uint32_t>(c[0]) << 16 | static_cast<uint32_t>(c[1]) << 8 | c[2];
            }
        return true;
    }
    if (fmt == 0x8C) {  // BGRA, Morton order
        if (p + static_cast<size_t>(w) * h * 4 > d.size()) return false;
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) px[static_cast<size_t>(y) * w + x] = G32(&d[p + static_cast<size_t>(morton(x, y)) * 4]);
        return true;
    }
    return false;
}

struct Icon {
    IDirect3DTexture9* tex = nullptr;
    unsigned w = 0, h = 0;
};
std::map<std::string, Icon> g_cache;
IDirect3DDevice9* g_dev = nullptr;

}  // namespace

void* Get(IDirect3DDevice9* dev, const char* name, float* aspect) {
    if (!dev || !name || !*name) return nullptr;
    if (dev != g_dev) g_cache.clear(), g_dev = dev;  // a new device: the old one's textures are gone with it
    std::string key(name);
    for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto it = g_cache.find(key);
    if (it == g_cache.end()) {
        Icon ic;
        resmod::Bytes b;
        std::vector<uint32_t> px;
        if (resmod::ReadCurrent("Textures", Crc32Upper(key.c_str()), b) && Decode(b, px, ic.w, ic.h) &&
            SUCCEEDED(dev->CreateTexture(ic.w, ic.h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &ic.tex, nullptr))) {
            D3DLOCKED_RECT lr;
            if (SUCCEEDED(ic.tex->LockRect(0, &lr, nullptr, 0))) {
                for (unsigned y = 0; y < ic.h; ++y)  // stored bottom row first
                    std::memcpy(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch, &px[static_cast<size_t>(ic.h - 1 - y) * ic.w], ic.w * 4);
                ic.tex->UnlockRect(0);
            }
            LOG("icons: %s %ux%u", key.c_str(), ic.w, ic.h);
        } else {
            LOG("icons: %s not found or not readable", key.c_str());
        }
        it = g_cache.emplace(key, ic).first;
    }
    if (aspect) *aspect = it->second.h ? static_cast<float>(it->second.w) / it->second.h : 1.0f;
    return it->second.tex;
}

}  // namespace icons
