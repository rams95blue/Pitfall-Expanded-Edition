// "Expanded Edition" label in the game's own main menu, painted at load time onto the game's own
// texture with the game's own handwriting font (no game art is shipped with ptlefix). The title
// screen is left as it is (a custom one goes in as a texture replacement), or shows the Xbox
// prototype's "Pitfall Harry" title ([System] TitleScreen=1), imported by the launcher.
//
//   3F438F57  512x512 ARGB8  the menu font atlas (white glyphs in alpha). Loaded first; kept here.
//             Rows, bottom-up: ... "#$%&'()*+,-./0123456789:;<=>?", "@A..U", "V..Z[\]^_`a..r", "s..z{|}~..."
//             Glyphs are cut out by their empty columns (22 and 29 per row: checked).
//   5B4869E5  256x256 ARGB8  the main-menu book spread. Rebuilt at 1024x1024 (bicubic), the faint
//             scribbles under the right page's header are washed out and "Expanded / Edition" is
//             written there in ink.
//
// Title screen: Textures 7EE0F10B "title_screen_still" (512x256 DXT1, the PITFALL logo baked in). The
// Xbox prototype (Nov 2003) has the same resource as 512x256 P8 with the earlier "Pitfall Harry"
// logo and a howler monkey on the totem (the PC's leftover "opmtitlescreen", 12D1A370, is that title
// again with a parrot: the PlayStation magazine demo's). The launcher's Xbox import keeps the
// prototype's at Game\mods\ports\7EE0F10B_xbox.bin; with TitleScreen=1 it replaces the PC's as a
// mods\res file would, unless a mods\res file of the player's already does.
// Texture rows are stored bottom-up (the game's UV convention), so images are flipped in and out.
// [System] Branding=1
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include <windows.h>

#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "resmod.h"
#include "../../third_party/stb/stb_dxt.h"
#include "../../third_party/stb/stb_image.h"

namespace branding {
namespace {

constexpr uint32_t kFont = 0x3F438F57, kPage = 0x5B4869E5;
constexpr uint32_t kTitle = 0x7EE0F10B;  // Textures "title_screen_still"

struct Img {
    int w = 0, h = 0;
    std::vector<float> px;  // RGBA 0..1, top row first
    float* at(int x, int y) { return &px[(static_cast<size_t>(y) * w + x) * 4]; }
    const float* at(int x, int y) const { return &px[(static_cast<size_t>(y) * w + x) * 4]; }
};

struct Glyph {
    int x0 = 0, x1 = 0, y0 = 0, y1 = 0;  // in the upright atlas
    int base = 0;                        // baseline y of its row
};
Img g_font;
Glyph g_glyph[128];
bool g_haveFont = false;

// ---- pixel conversion (BGRA bottom-up rows <-> upright RGBA floats)
Img FromBgra(const uint8_t* bits, int pitch, int w, int h) {
    Img im;
    im.w = w, im.h = h;
    im.px.resize(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = bits + static_cast<size_t>(h - 1 - y) * pitch;
        for (int x = 0; x < w; ++x) {
            float* p = im.at(x, y);
            p[0] = row[x * 4 + 2] / 255.0f, p[1] = row[x * 4 + 1] / 255.0f, p[2] = row[x * 4] / 255.0f, p[3] = row[x * 4 + 3] / 255.0f;
        }
    }
    return im;
}

std::vector<uint8_t> ToRgbaFlipped(const Img& im) {  // RGBA bytes, bottom-up like the game's
    std::vector<uint8_t> out(static_cast<size_t>(im.w) * im.h * 4);
    for (int y = 0; y < im.h; ++y)
        for (int x = 0; x < im.w; ++x)
            for (int c = 0; c < 4; ++c) {
                float v = im.at(x, im.h - 1 - y)[c];
                v = v < 0 ? 0 : v > 1 ? 1 : v;
                out[(static_cast<size_t>(y) * im.w + x) * 4 + c] = static_cast<uint8_t>(v * 255.0f + 0.5f);
            }
    return out;
}

// ---- resampling
float Cubic(float x) {  // Catmull-Rom
    x = std::fabs(x);
    if (x < 1) return 1.5f * x * x * x - 2.5f * x * x + 1;
    if (x < 2) return -0.5f * x * x * x + 2.5f * x * x - 4 * x + 2;
    return 0;
}

Img Upscale(const Img& s, int k) {
    Img t;
    t.w = s.w * k, t.h = s.h * k;
    t.px.resize(static_cast<size_t>(t.w) * t.h * 4);
    Img mid;  // horizontal pass
    mid.w = t.w, mid.h = s.h;
    mid.px.resize(static_cast<size_t>(mid.w) * mid.h * 4);
    for (int y = 0; y < s.h; ++y)
        for (int x = 0; x < t.w; ++x) {
            const float sx = (x + 0.5f) / k - 0.5f;
            const int ix = static_cast<int>(std::floor(sx));
            float acc[4] = {}, ws = 0;
            for (int i = -1; i <= 2; ++i) {
                const int xx = ix + i < 0 ? 0 : ix + i >= s.w ? s.w - 1 : ix + i;
                const float wgt = Cubic(sx - (ix + i));
                for (int c = 0; c < 4; ++c) acc[c] += s.at(xx, y)[c] * wgt;
                ws += wgt;
            }
            for (int c = 0; c < 4; ++c) mid.at(x, y)[c] = acc[c] / ws;
        }
    for (int y = 0; y < t.h; ++y) {
        const float sy = (y + 0.5f) / k - 0.5f;
        const int iy = static_cast<int>(std::floor(sy));
        for (int x = 0; x < t.w; ++x) {
            float acc[4] = {}, ws = 0;
            for (int i = -1; i <= 2; ++i) {
                const int yy = iy + i < 0 ? 0 : iy + i >= s.h ? s.h - 1 : iy + i;
                const float wgt = Cubic(sy - (iy + i));
                for (int c = 0; c < 4; ++c) acc[c] += mid.at(x, yy)[c] * wgt;
                ws += wgt;
            }
            for (int c = 0; c < 4; ++c) t.at(x, y)[c] = acc[c] / ws;
        }
    }
    return t;
}

float SampleBilinear(const Img& im, float x, float y, int c) {
    if (x < 0 || y < 0 || x > im.w - 1 || y > im.h - 1) return 0;
    const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
    const int x1 = x0 + 1 < im.w ? x0 + 1 : x0, y1 = y0 + 1 < im.h ? y0 + 1 : y0;
    const float fx = x - x0, fy = y - y0;
    return (im.at(x0, y0)[c] * (1 - fx) + im.at(x1, y0)[c] * fx) * (1 - fy) + (im.at(x0, y1)[c] * (1 - fx) + im.at(x1, y1)[c] * fx) * fy;
}

// wash out a rectangle with a blurred copy of the page, feathered at the edges
void Wash(Img& im, int x0, int y0, int x1, int y1, int r) {
    const Img src = im;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            float acc[3] = {};
            int n = 0;
            for (int dy = -r; dy <= r; dy += 2)
                for (int dx = -r; dx <= r; dx += 2) {
                    const int xx = x + dx, yy = y + dy;
                    if (xx < 0 || yy < 0 || xx >= im.w || yy >= im.h) continue;
                    const float* p = src.at(xx, yy);
                    for (int c = 0; c < 3; ++c) acc[c] += p[c];
                    ++n;
                }
            const float ex = std::fmin(std::fmin(x - x0, x1 - 1 - x), std::fmin(y - y0, y1 - 1 - y)) / static_cast<float>(r);
            const float k = ex >= 1 ? 1.0f : ex <= 0 ? 0.0f : ex * ex * (3 - 2 * ex);
            float* p = im.at(x, y);
            for (int c = 0; c < 3; ++c) p[c] = p[c] * (1 - k) + (acc[c] / n) * k;
        }
}

// ---- the game's font
void CutGlyphs() {
    const Img& f = g_font;
    std::vector<int> rowOn(f.h, 0);
    for (int y = 0; y < f.h; ++y)
        for (int x = 0; x < f.w; ++x)
            if (f.at(x, y)[3] > 0.16f) rowOn[y] = 1;
    std::vector<std::pair<int, int>> bands;
    for (int y = 0; y < f.h;) {
        if (!rowOn[y]) {
            ++y;
            continue;
        }
        int e = y;
        while (e < f.h && rowOn[e]) ++e;
        bands.push_back({y, e});
        y = e;
    }
    // character rows, counted from the bottom band
    struct RowDef {
        int fromBottom;
        const char* chars;
        int count;   // expected glyph runs (0 = at least strlen)
        char baseRef;
    };
    const RowDef rows[] = {{2, "@ABCDEFGHIJKLMNOPQRSTU", 22, 'E'}, {3, "VWXYZ[\\]^_`abcdefghijklmnopqr", 29, 'a'}, {4, "stuvwxyz", 0, 's'}};
    for (const auto& rd : rows) {
        if (static_cast<int>(bands.size()) < rd.fromBottom + 1) return;
        const auto band = bands[bands.size() - 1 - rd.fromBottom];
        std::vector<std::pair<int, int>> runs;
        for (int x = 0; x < f.w;) {
            bool on = false;
            for (int y = band.first; y < band.second && !on; ++y) on = f.at(x, y)[3] > 0.16f;
            if (!on) {
                ++x;
                continue;
            }
            int e = x;
            for (;;) {
                bool o2 = false;
                for (int y = band.first; y < band.second && !o2 && e < f.w; ++y) o2 = f.at(e, y)[3] > 0.16f;
                if (!o2) break;
                ++e;
            }
            runs.push_back({x, e});
            x = e;
        }
        const int n = static_cast<int>(strlen(rd.chars));
        if ((rd.count && static_cast<int>(runs.size()) != rd.count) || static_cast<int>(runs.size()) < n) {
            LOG("branding: font row '%c..' has %d glyphs, expected %d: not this font", rd.chars[0], static_cast<int>(runs.size()), n);
            return;
        }
        int base = band.second;
        for (int i = 0; i < n; ++i) {
            Glyph g;
            g.x0 = runs[i].first, g.x1 = runs[i].second, g.y0 = band.first, g.y1 = band.second;
            g_glyph[static_cast<unsigned char>(rd.chars[i])] = g;
            if (rd.chars[i] == rd.baseRef) {  // baseline = lowest inked row of the reference letter
                for (int y = band.second - 1; y >= band.first; --y) {
                    bool on = false;
                    for (int x = g.x0; x < g.x1 && !on; ++x) on = f.at(x, y)[3] > 0.3f;
                    if (on) {
                        base = y + 1;
                        break;
                    }
                }
            }
        }
        for (int i = 0; i < n; ++i) g_glyph[static_cast<unsigned char>(rd.chars[i])].base = base;
    }
    g_haveFont = true;
}

float TextWidth(const char* s, float scale) {
    float w = 0;
    for (; *s; ++s) {
        const Glyph& g = g_glyph[static_cast<unsigned char>(*s)];
        w += (*s == ' ' || g.x1 <= g.x0) ? 12 * scale : (g.x1 - g.x0 + 3) * scale;
    }
    return w;
}

// draw text with its baseline at (x, base); `ink` RGB, `alpha` max coverage; optional outline
void DrawText(Img& im, const char* s, float x, float base, float scale, const float* ink, float alpha, const float* outline = nullptr,
              float outlinePx = 0) {
    for (; *s; ++s) {
        const Glyph& g = g_glyph[static_cast<unsigned char>(*s)];
        if (*s == ' ' || g.x1 <= g.x0) {
            x += 12 * scale;
            continue;
        }
        const float top = base - (g.base - g.y0) * scale;
        const int ox0 = static_cast<int>(x) - 4, ox1 = static_cast<int>(x + (g.x1 - g.x0) * scale) + 4;
        const int oy0 = static_cast<int>(top) - 4, oy1 = static_cast<int>(top + (g.y1 - g.y0) * scale) + 4;
        for (int pass = outline ? 0 : 1; pass < 2; ++pass)
            for (int py = oy0; py < oy1; ++py)
                for (int px = ox0; px < ox1; ++px) {
                    if (px < 0 || py < 0 || px >= im.w || py >= im.h) continue;
                    const float fx = g.x0 + (px + 0.5f - x) / scale - 0.5f, fy = g.y0 + (py + 0.5f - top) / scale - 0.5f;
                    float a = 0;
                    if (pass == 0) {  // outline: max coverage around
                        const float r = outlinePx / scale;
                        for (int k = 0; k < 8; ++k) {
                            const float ang = k * 0.785398f;
                            float v = (fx + r * std::cos(ang) >= g.x0 && fx + r * std::cos(ang) <= g.x1 - 1)
                                          ? SampleBilinear(g_font, fx + r * std::cos(ang), fy + r * std::sin(ang), 3)
                                          : 0;
                            a = v > a ? v : a;
                        }
                    } else if (fx >= g.x0 - 0.5f && fx <= g.x1 - 0.5f) {
                        a = SampleBilinear(g_font, fx, fy, 3);
                    }
                    a *= alpha;
                    if (a <= 0.002f) continue;
                    const float* c = pass == 0 ? outline : ink;
                    float* p = im.at(px, py);
                    for (int k = 0; k < 3; ++k) p[k] = p[k] * (1 - a) + c[k] * a;
                }
        x += (g.x1 - g.x0 + 3) * scale;
    }
}

}  // namespace

// Every texture as it is uploaded (BGRA/DXT bits, game row order). Returns true and fills `out`
// (RGBA, game row order) with a replacement when this is one of the textures we brand.
bool OnTexture(uint32_t hash, const uint8_t* bits, int pitch, int w, int h, int fmt, std::vector<uint8_t>& out, int* ow, int* oh) {
    if (!g_cfg.branding) return false;
    if (hash == kFont && fmt == 21 && w == 512 && h == 512 && !g_haveFont) {
        g_font = FromBgra(bits, pitch, w, h);
        CutGlyphs();
        LOG("branding: menu font %s", g_haveFont ? "read" : "not usable");
        return false;
    }
    if (!g_haveFont) return false;
    if (hash == kPage && fmt == 21 && w == 256 && h == 256) {
        Img page = Upscale(FromBgra(bits, pitch, w, h), 4);  // 1024x1024
        // the faint scribbles under the right page's header (256-texel coords x 162..230, y 31..66)
        Wash(page, 162 * 4, 31 * 4, 230 * 4, 67 * 4, 22);
        const float ink[3] = {0.17f, 0.12f, 0.07f};
        const char* l1 = "Expanded";
        const char* l2 = "Edition";
        const float maxW = 62 * 4;
        float scale = 1.9f;
        if (TextWidth(l1, scale) > maxW) scale = maxW / TextWidth(l1, 1.0f);
        const float cx = 196 * 4;
        DrawText(page, l1, cx - TextWidth(l1, scale) * 0.5f, 44 * 4, scale, ink, 0.85f);
        DrawText(page, l2, cx - TextWidth(l2, scale) * 0.5f + 10 * scale, 44 * 4 + 27 * scale, scale, ink, 0.85f);
        out = ToRgbaFlipped(page);
        *ow = page.w, *oh = page.h;
        LOG("branding: main menu page labelled (%dx%d)", page.w, page.h);
        return true;
    }
    return false;
}

namespace {
// [System] TitleScreen: 0 the PC's own, 1 the Xbox prototype's "Pitfall Harry" (imported by the
// launcher: mods\ports\7EE0F10B_xbox.bin), 2 the PlayStation magazine demo's (the PC's own unused
// "opmtitlescreen", 12D1A370: the same title with a parrot), 3 the Wii version's (imported:
// mods\ports\7EE0F10B_wii.bin), 4 the player's own picture (mods\ports\title_custom.png, any size,
// drawn into the PC title's 512x256 DXT1 texture). The still is the "Press ... to begin" screen after
// the title movie (004.smo: replaced only for the Xbox prototype, or by title_custom.avi/.mp4).
std::string PortsDir() {
    std::string path = ConfigPath();
    return path.substr(0, path.find_last_of("\\/") + 1) + "mods\\ports\\";
}
bool ReadAll(const std::string& path, std::vector<uint8_t>& b) {
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    b.resize(GetFileSize(f, nullptr));
    DWORD got = 0;
    const BOOL ok = !b.empty() && ReadFile(f, b.data(), static_cast<DWORD>(b.size()), &got, nullptr) && got == b.size();
    CloseHandle(f);
    return ok;
}
// a TXFL's name, its 20-byte header and its pixels' offset
bool TxflParts(const std::vector<uint8_t>& t, size_t& nameEnd) {
    if (t.size() < 32 || std::memcmp(t.data(), "TXFL", 4) != 0) return false;
    nameEnd = 4;
    while (nameEnd < t.size() && t[nameEnd]) ++nameEnd;
    return nameEnd + 21 <= t.size();
}
// the same texture under the title's own name (the game files textures by it)
std::vector<uint8_t> Renamed(const std::vector<uint8_t>& t, size_t nameEnd) {
    static const char kName[] = "title_screen_still";
    std::vector<uint8_t> o(t.begin(), t.begin() + 4);
    o.insert(o.end(), kName, kName + sizeof(kName));  // with its 0
    o.insert(o.end(), t.begin() + static_cast<long>(nameEnd) + 1, t.end());
    return o;
}
// the player's picture in the PC title's own layout: DXT1, its size, rows bottom-up, its mip levels
bool CustomTitle(const std::vector<uint8_t>& pc, std::vector<uint8_t>& out, std::string& why) {
    size_t ne = 0;
    if (!TxflParts(pc, ne)) return why = "the game's title texture can't be read", false;
    const uint8_t* hdr = &pc[ne + 1];
    const int fmt = hdr[0], w = hdr[2] | hdr[3] << 8, h = hdr[4] | hdr[5] << 8;
    const uint32_t flags = hdr[10] | hdr[11] << 8 | hdr[12] << 16 | static_cast<uint32_t>(hdr[13]) << 24;
    const int mips = (flags & 0x20) ? std::max(1, hdr[14] | hdr[15] << 8) : 1;
    if (fmt != 0x8E || w % 4 || h % 4) return why = "the game's title texture isn't DXT1", false;
    std::vector<uint8_t> file;
    if (!ReadAll(PortsDir() + "title_custom.png", file)) return why = "no mods\\ports\\title_custom.png", false;
    int iw = 0, ih = 0, n = 0;
    unsigned char* px = stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &iw, &ih, &n, 4);
    if (!px) return why = "title_custom.png is not a PNG this can read", false;
    out.assign(pc.begin(), pc.begin() + static_cast<long>(ne) + 21);
    int lw = w, lh = h;
    for (int m = 0; m < mips && lw >= 4 && lh >= 4; ++m, lw /= 2, lh /= 2) {
        // this level: the picture scaled to it (box filter over the source pixels), flipped
        std::vector<uint8_t> lvl(static_cast<size_t>(lw) * lh * 4);
        for (int y = 0; y < lh; ++y)
            for (int x = 0; x < lw; ++x) {
                const int sx0 = x * iw / lw, sx1 = std::max(sx0 + 1, (x + 1) * iw / lw);
                const int sy0 = y * ih / lh, sy1 = std::max(sy0 + 1, (y + 1) * ih / lh);
                unsigned acc[4] = {}, cnt = 0;
                for (int sy = sy0; sy < sy1 && sy < ih; ++sy)
                    for (int sx = sx0; sx < sx1 && sx < iw; ++sx, ++cnt)
                        for (int k = 0; k < 4; ++k) acc[k] += px[(static_cast<size_t>(sy) * iw + sx) * 4 + k];
                uint8_t* q = &lvl[(static_cast<size_t>(lh - 1 - y) * lw + x) * 4];
                for (int k = 0; k < 4; ++k) q[k] = static_cast<uint8_t>(cnt ? acc[k] / cnt : 0);
            }
        for (int by = 0; by < lh; by += 4)
            for (int bx = 0; bx < lw; bx += 4) {
                unsigned char block[64], dst[8];
                for (int y = 0; y < 4; ++y) std::memcpy(block + y * 16, &lvl[(static_cast<size_t>(by + y) * lw + bx) * 4], 16);
                stb_compress_dxt_block(dst, block, 0, STB_DXT_HIGHQUAL);
                out.insert(out.end(), dst, dst + 8);
            }
    }
    stbi_image_free(px);
    return true;
}
// ---- the splash (Data\Splash.arc: a 512x512 BMP the game loads with D3DX at 0x696F61 before
// anything else, the picture with the legal lines). [System] Splash picks another one: a title still
// (decoded from its TXFL) on black, or the player's own picture; written as a BMP to
// mods\ports\splash_*.arc and the game's path pointed at it. The game draws the texture upside down,
// so the BMP's rows are stored top first (as the PC's own file has them).
uint16_t G16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t G32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint32_t C565(uint16_t c) {
    const uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return 0xFF000000u | ((r << 3) | (r >> 2)) << 16 | ((g << 2) | (g >> 4)) << 8 | ((b << 3) | (b >> 2));
}
uint32_t CMix(uint32_t a, uint32_t b, int wa, int wb, int d) {
    uint32_t o = 0xFF000000u;
    for (int s = 0; s < 24; s += 8) o |= ((((a >> s) & 0xFF) * wa + ((b >> s) & 0xFF) * wb) / d) << s;
    return o;
}
// TXFL -> ARGB rows as stored (the editor's gametex.cpp decodes the same way)
bool DecodeTxfl(const std::vector<uint8_t>& d, std::vector<uint32_t>& px, unsigned& w, unsigned& h) {
    size_t e = 0;
    if (!TxflParts(d, e)) return false;
    const uint8_t fmt = d[e + 1];
    w = G16(&d[e + 3]), h = G16(&d[e + 5]);
    const size_t p = e + 21;
    if (!w || !h || w > 4096 || h > 4096) return false;
    px.assign(static_cast<size_t>(w) * h, 0xFF000000u);
    auto morton = [&](unsigned x, unsigned y) {
        uint32_t v = 0;
        int bit = 0;
        for (int i = 0; i < 16; ++i) {
            if ((1u << i) < w) v |= ((x >> i) & 1u) << bit++;
            if ((1u << i) < h) v |= ((y >> i) & 1u) << bit++;
        }
        return v;
    };
    if (fmt == 0x8E) {
        const unsigned bw = (w + 3) / 4, bh = (h + 3) / 4;
        if (p + static_cast<size_t>(bw) * bh * 8 > d.size()) return false;
        for (unsigned by = 0; by < bh; ++by)
            for (unsigned bx = 0; bx < bw; ++bx) {
                const uint8_t* c = &d[p + (static_cast<size_t>(by) * bw + bx) * 8];
                const uint16_t c0 = G16(c), c1 = G16(c + 2);
                uint32_t pal[4] = {C565(c0), C565(c1), 0, 0};
                if (c0 > c1) pal[2] = CMix(pal[0], pal[1], 2, 1, 3), pal[3] = CMix(pal[0], pal[1], 1, 2, 3);
                else pal[2] = CMix(pal[0], pal[1], 1, 1, 2), pal[3] = 0xFF000000u;
                const uint32_t bits = G32(c + 4);
                for (int i = 0; i < 16; ++i) {
                    const unsigned x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x < w && y < h) px[static_cast<size_t>(y) * w + x] = pal[(bits >> (i * 2)) & 3];
                }
            }
        return true;
    }
    if (fmt == 0x8D) {
        if (p + static_cast<size_t>(w) * h + 1024 > d.size()) return false;
        const uint8_t* pal = &d[p + static_cast<size_t>(w) * h];
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const uint8_t* c = pal + d[p + morton(x, y)] * 4;
                px[static_cast<size_t>(y) * w + x] = 0xFF000000u | static_cast<uint32_t>(c[0]) << 16 | static_cast<uint32_t>(c[1]) << 8 | c[2];
            }
        return true;
    }
    if (fmt == 0x8C) {
        if (p + static_cast<size_t>(w) * h * 4 > d.size()) return false;
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) px[static_cast<size_t>(y) * w + x] = 0xFF000000u | G32(&d[p + static_cast<size_t>(morton(x, y)) * 4]);
        return true;
    }
    return false;
}
// `img` (w x h ARGB, top row first) fitted into a 512 x 512 BMP on black, written to `path`
bool WriteSplash(const std::string& path, const std::vector<uint32_t>& img, unsigned w, unsigned h) {
    const unsigned S = 512;
    std::vector<uint32_t> out(static_cast<size_t>(S) * S, 0xFF000000u);
    const double k = std::min(static_cast<double>(S) / w, static_cast<double>(S) / h);
    const unsigned dw = std::max(1u, static_cast<unsigned>(w * k)), dh = std::max(1u, static_cast<unsigned>(h * k));
    const unsigned ox = (S - dw) / 2, oy = (S - dh) / 2;
    for (unsigned y = 0; y < dh; ++y)
        for (unsigned x = 0; x < dw; ++x) {
            const unsigned sx0 = x * w / dw, sx1 = std::max(sx0 + 1, (x + 1) * w / dw), sy0 = y * h / dh, sy1 = std::max(sy0 + 1, (y + 1) * h / dh);
            unsigned acc[3] = {}, n = 0;
            for (unsigned sy = sy0; sy < sy1 && sy < h; ++sy)
                for (unsigned sx = sx0; sx < sx1 && sx < w; ++sx, ++n) {
                    const uint32_t c = img[static_cast<size_t>(sy) * w + sx];
                    acc[0] += c & 0xFF, acc[1] += (c >> 8) & 0xFF, acc[2] += (c >> 16) & 0xFF;
                }
            if (n) out[static_cast<size_t>(oy + y) * S + ox + x] = 0xFF000000u | (acc[2] / n) << 16 | (acc[1] / n) << 8 | (acc[0] / n);
        }
    std::vector<uint8_t> b(54 + static_cast<size_t>(S) * S * 3, 0);
    b[0] = 'B', b[1] = 'M';
    auto put32 = [&](size_t at, uint32_t v) { b[at] = v & 0xFF, b[at + 1] = (v >> 8) & 0xFF, b[at + 2] = (v >> 16) & 0xFF, b[at + 3] = v >> 24; };
    put32(2, static_cast<uint32_t>(b.size())), put32(10, 54), put32(14, 40), put32(18, S), put32(22, S);
    b[26] = 1, b[28] = 24;
    put32(34, static_cast<uint32_t>(S) * S * 3);
    for (unsigned y = 0; y < S; ++y)  // the top row first (see above)
        for (unsigned x = 0; x < S; ++x) {
            const uint32_t c = out[static_cast<size_t>(y) * S + x];
            uint8_t* q = &b[54 + (static_cast<size_t>(y) * S + x) * 3];
            q[0] = c & 0xFF, q[1] = (c >> 8) & 0xFF, q[2] = (c >> 16) & 0xFF;
        }
    HANDLE f = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    const BOOL ok = WriteFile(f, b.data(), static_cast<DWORD>(b.size()), &wr, nullptr);
    CloseHandle(f);
    return ok && wr == b.size();
}
// a title still (TXFL, rows bottom-up as the game stores textures) as a splash
bool TitleSplash(const std::vector<uint8_t>& txfl, const std::string& path) {
    std::vector<uint32_t> px;
    unsigned w = 0, h = 0;
    if (!DecodeTxfl(txfl, px, w, h)) return false;
    std::vector<uint32_t> top(px.size());
    for (unsigned y = 0; y < h; ++y) std::memcpy(&top[static_cast<size_t>(y) * w], &px[static_cast<size_t>(h - 1 - y) * w], w * 4);
    return WriteSplash(path, top, w, h);
}
const char* const kSplashFile[5] = {"", "splash_xbox.arc", "splash_psdemo.arc", "splash_wii.arc", "splash_custom.arc"};
char g_splashPath[MAX_PATH] = "";
void SplashInstall() {
    const int k = g_cfg.splash;
    if (k <= 0 || k > 4) return;
    const std::string dir = PortsDir(), out = dir + kSplashFile[k];
    bool ok = false;
    std::string why;
    if (k == 1 || k == 3) {
        std::vector<uint8_t> t;
        ok = ReadAll(dir + (k == 1 ? "7EE0F10B_xbox.bin" : "7EE0F10B_wii.bin"), t) && TitleSplash(t, out);
        if (!ok) why = k == 1 ? "the Xbox prototype isn't imported" : "the Wii version isn't imported";
    } else if (k == 2) {
        ok = GetFileAttributesA(out.c_str()) != INVALID_FILE_ATTRIBUTES;  // made when the game's index is read (TitleProvider)
        if (!ok) why = "made at this start, shown from the next";
    } else {
        std::vector<uint8_t> file;
        int iw = 0, ih = 0, n = 0;
        unsigned char* px = ReadAll(dir + "splash_custom.png", file) ? stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &iw, &ih, &n, 4) : nullptr;
        if (px) {
            std::vector<uint32_t> img(static_cast<size_t>(iw) * ih);
            for (size_t i = 0; i < img.size(); ++i)
                img[i] = 0xFF000000u | static_cast<uint32_t>(px[i * 4]) << 16 | static_cast<uint32_t>(px[i * 4 + 1]) << 8 | px[i * 4 + 2];
            stbi_image_free(px);
            ok = WriteSplash(out, img, static_cast<unsigned>(iw), static_cast<unsigned>(ih));
        } else {
            why = "no mods\\ports\\splash_custom.png (or not a PNG)";
        }
    }
    if (!ok) {
        LOG("splash: %s: %s; the PC's is shown", kSplashFile[k], why.c_str());
        return;
    }
    lstrcpynA(g_splashPath, out.c_str(), MAX_PATH);
    const uint32_t p = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_splashPath));
    if (patch::MatchesHex(0x696F61, "68 24 D2 8A 00") && patch::Write(0x696F62, &p, 4)) LOG("splash: %s", out.c_str());
    else LOG("splash: the game's splash loader isn't as expected: the PC's is shown");
}

void TitleProvider() {
    // the PlayStation demo's title as a splash, for [System] Splash=2 (the archives are read here, after
    // the splash is shown: made once, used from the next start)
    {
        const std::string sp = PortsDir() + kSplashFile[2];
        std::vector<uint8_t> o;
        if (GetFileAttributesA(sp.c_str()) == INVALID_FILE_ATTRIBUTES && g_cfg.splash == 2 && resmod::ReadOriginal("Textures", 0x12D1A370, o)) {
            CreateDirectoryA(PortsDir().c_str(), nullptr);
            LOG("splash: %s %s", sp.c_str(), TitleSplash(o, sp) ? "made" : "could not be made");
        }
    }
    const int t = g_cfg.titleScreen;
    if (t <= 0 || t > 4) return;
    static const char* const kWhat[5] = {"", "the Xbox prototype's", "the PlayStation demo's", "the Wii version's", "your own (title_custom.png)"};
    std::vector<uint8_t> b;
    std::string why;
    bool ok = false;
    if (t == 1 || t == 3) {
        const std::string path = PortsDir() + (t == 1 ? "7EE0F10B_xbox.bin" : "7EE0F10B_wii.bin");
        size_t ne = 0;
        ok = ReadAll(path, b) && TxflParts(b, ne);
        if (!ok) why = t == 1 ? "not imported (Launcher > Mods > From the Xbox prototype)" : "not imported (Launcher > Mods > From the Wii version)";
    } else if (t == 2) {
        std::vector<uint8_t> o;
        size_t ne = 0;
        ok = resmod::ReadOriginal("Textures", 0x12D1A370, o) && TxflParts(o, ne);
        if (ok) b = Renamed(o, ne);
        else why = "the game's opmtitlescreen texture isn't in this copy of the game";
    } else {
        std::vector<uint8_t> pc;
        ok = resmod::ReadOriginal("Textures", kTitle, pc) && CustomTitle(pc, b, why);
    }
    if (!ok) {
        LOG("title: %s title screen: %s; the PC's is used", kWhat[t], why.c_str());
        return;
    }
    LOG("title: %s title screen %s", kWhat[t], resmod::ReplaceLikeLoose("Textures", kTitle, b) ? "in use" : "not used (a mods\\res file replaces it)");
}
}  // namespace

void Install() {
    resmod::AddProvider(&TitleProvider);
    SplashInstall();
}

}  // namespace branding
