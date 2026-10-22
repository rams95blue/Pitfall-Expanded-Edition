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
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include <windows.h>

#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "resmod.h"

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
void TitleProvider() {
    if (g_cfg.titleScreen != 1) return;
    std::string path = ConfigPath();
    path = path.substr(0, path.find_last_of("\\/") + 1) + "mods\\ports\\7EE0F10B_xbox.bin";
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        LOG("title: the Xbox prototype's title screen isn't imported (Launcher > Mods > From the Xbox prototype)");
        return;
    }
    std::vector<uint8_t> b(GetFileSize(f, nullptr));
    DWORD got = 0;
    const BOOL ok = !b.empty() && ReadFile(f, b.data(), static_cast<DWORD>(b.size()), &got, nullptr) && got == b.size();
    CloseHandle(f);
    if (!ok || b.size() < 32 || std::memcmp(b.data(), "TXFL", 4) != 0) {
        LOG("title: %s is not a texture", path.c_str());
        return;
    }
    LOG("title: the Xbox prototype's title screen %s", resmod::ReplaceLikeLoose("Textures", kTitle, b) ? "in use" : "not used (a mods\\res file replaces it)");
}
}  // namespace

void Install() { resmod::AddProvider(&TitleProvider); }

}  // namespace branding
