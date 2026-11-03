#include "gametex.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <vector>

#include "../mapcore/compile.h"
#include "../qol/leveldata.h"
#include "../studio/archive.h"
#include "app.h"

namespace editor {

studio::Archive* BackdropArchive();  // backdrop.cpp (opened for the game found)

namespace {

IDirect3DDevice9* g_dev = nullptr;
std::map<uint32_t, GameTex> g_byShader;

uint16_t U16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}
uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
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
// source index of each pixel (row by row) of a Morton-ordered (Xbox swizzled) image
std::vector<uint32_t> Morton(unsigned w, unsigned h) {
    std::vector<uint32_t> m(static_cast<size_t>(w) * h);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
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

// TXFL -> ARGB pixels (the launcher's exporter decodes the same way)
bool Decode(const std::vector<uint8_t>& d, std::vector<uint32_t>& px, unsigned& w, unsigned& h) {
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
    if (fmt == 0x8E || fmt == 0x90) {  // DXT1, DXT3 (4-bit alpha, then a DXT1 colour block)
        const bool dxt3 = fmt == 0x90;
        const unsigned bw = (w + 3) / 4, bh = (h + 3) / 4, bs = dxt3 ? 16 : 8;
        if (p + static_cast<size_t>(bw) * bh * bs > d.size()) return false;
        for (unsigned by = 0; by < bh; ++by)
            for (unsigned bx = 0; bx < bw; ++bx) {
                const uint8_t* b = &d[p + (static_cast<size_t>(by) * bw + bx) * bs];
                const uint8_t* c = dxt3 ? b + 8 : b;
                const uint16_t c0 = U16(c), c1 = U16(c + 2);
                uint32_t pal[4] = {Rgb565(c0), Rgb565(c1), 0, 0};
                if (c0 > c1 || dxt3) pal[2] = Mix(pal[0], pal[1], 2, 1, 3), pal[3] = Mix(pal[0], pal[1], 1, 2, 3);
                else pal[2] = Mix(pal[0], pal[1], 1, 1, 2), pal[3] = 0;
                const uint32_t bits = U32(c + 4);
                for (int i = 0; i < 16; ++i) {
                    const unsigned x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x >= w || y >= h) continue;
                    uint32_t v = pal[(bits >> (i * 2)) & 3];
                    if (dxt3) v = (v & 0xFFFFFFu) | (static_cast<uint32_t>((b[i / 2] >> ((i & 1) * 4)) & 0xF) * 17) << 24;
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

bool Read(const char* section, uint32_t hash, const leveldata::Dataset* ds, std::vector<uint8_t>& out) {
    if (studio::Archive* a = BackdropArchive())
        if (a->Read(section, hash, out) && !out.empty()) return true;
    if (ds)
        if (const leveldata::DsEntry* e = const_cast<leveldata::Dataset*>(ds)->Find(section, hash)) {
            out = e->data;
            return true;
        }
    return false;
}

// a managed A8R8G8B8 texture with every mip level (box filtered here)
IDirect3DTexture9* Upload(const std::vector<uint32_t>& px0, unsigned w, unsigned h) {
    if (!g_dev) return nullptr;
    IDirect3DTexture9* t = nullptr;
    if (FAILED(g_dev->CreateTexture(w, h, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr)) || !t) return nullptr;
    std::vector<uint32_t> cur = px0, next;
    unsigned cw = w, ch = h;
    for (DWORD lv = 0; lv < t->GetLevelCount(); ++lv) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(t->LockRect(lv, &lr, nullptr, 0))) {
            for (unsigned y = 0; y < ch; ++y) std::memcpy(static_cast<uint8_t*>(lr.pBits) + y * lr.Pitch, &cur[static_cast<size_t>(y) * cw], cw * 4);
            t->UnlockRect(lv);
        }
        const unsigned nw = cw > 1 ? cw / 2 : 1, nh = ch > 1 ? ch / 2 : 1;
        next.assign(static_cast<size_t>(nw) * nh, 0);
        for (unsigned y = 0; y < nh; ++y)
            for (unsigned x = 0; x < nw; ++x) {
                const unsigned x0 = std::min(cw - 1, x * 2), x1 = std::min(cw - 1, x * 2 + 1), y0 = std::min(ch - 1, y * 2), y1 = std::min(ch - 1, y * 2 + 1);
                const uint32_t q[4] = {cur[y0 * cw + x0], cur[y0 * cw + x1], cur[y1 * cw + x0], cur[y1 * cw + x1]};
                uint32_t o = 0;
                for (int s = 0; s < 32; s += 8) {
                    uint32_t sum = 0;
                    for (uint32_t v : q) sum += (v >> s) & 0xFF;
                    o |= ((sum + 2) / 4) << s;
                }
                next[static_cast<size_t>(y) * nw + x] = o;
            }
        cur.swap(next);
        cw = nw, ch = nh;
    }
    return t;
}

}  // namespace

void GameTexSetDevice(IDirect3DDevice9* dev) { g_dev = dev; }

const GameTex& GameTextureOfShader(uint32_t shader, const leveldata::Dataset* ds) {
    auto it = g_byShader.find(shader);
    if (it != g_byShader.end()) return it->second;
    GameTex& gt = g_byShader[shader];
    std::vector<uint8_t> sh, tx;
    if (!Read("Shaders", shader, ds, sh)) return gt;
    size_t e = 0;
    while (e < sh.size() && sh[e]) ++e;
    if (e + 43 + 4 > sh.size()) return gt;
    const uint32_t th = U32(&sh[e + 43]);
    if (!th || !Read("Textures", th, ds, tx)) return gt;
    std::vector<uint32_t> px;
    unsigned w = 0, h = 0;
    if (!Decode(tx, px, w, h)) return gt;
    for (uint32_t v : px)
        if ((v >> 24) < 128) {
            gt.alpha = true;
            break;
        }
    gt.tex = Upload(px, w, h);
    gt.w = w, gt.h = h;
    return gt;
}

const GameTex& GameTextureOfMaterial(const std::string& material) {
    static const GameTex none;
    bool known = false;
    const uint32_t sh = mapcore::ShaderOf(material, 0, &known);
    if (!known || !sh) return none;
    return GameTextureOfShader(sh, nullptr);
}

void GameTexReleaseAll() {
    for (auto& kv : g_byShader)
        if (kv.second.tex) kv.second.tex->Release();
    g_byShader.clear();
}

}  // namespace editor
