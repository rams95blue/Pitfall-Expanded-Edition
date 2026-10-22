// The other versions' improvements, converted to the PC's formats (see ports.h).
//
// Wii (Pitfall: The Big Adventure, 2008): the same engine and data, big-endian. Of its 7 changed
// scripts, 6 add the Wii's control hints (they call a native the PC lacks, table 6 index 390, and
// show "wii_..._Controls" dialogs); the 7th, "a50-check to open gate", fixes the Native Jungle
// ambush: the gate only opens when all five natives are dead, and a native still sitting in its
// "waiting to fire loop" never comes out to be killed. The Wii's version, while the gate is closed,
// first sends any such native into its ambush ("a50_ambush_hiding", instance flags on) before the
// all-dead test. 5 of its textures are larger than the PC's (GameCube formats).
//
// Xbox prototype (Nov 2003): 7 textures twice the PC's size, in the PC's own formats.
//
// Script resources are storable graphs (tools/level/storable.py): u32 N, groups {u32 class, u16
// version, u32 count}, then the objects, each followed by 0xB7, then u32 root. A script's objects:
// the script (name, u32 count + commands, u32 count + u32 constant slots, u32), its constants
// (resource hashes, ints and floats: 4 bytes; strings: zero-terminated). Between the Wii and the PC
// only the byte order differs, and the Wii's native table 6 has one function more at index 390.
#include "ports.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ports {

const ScriptFix kWiiScriptFixes[] = {
    {0xD72FC287, "a50 Native Jungle: a native stuck in its \"waiting to fire\" loop kept the ambush gate shut"},
};
const int kWiiScriptFixCount = sizeof(kWiiScriptFixes) / sizeof(kWiiScriptFixes[0]);

namespace {
uint32_t Get32(const uint8_t* p, bool be) {
    return be ? (uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]) : (uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0]);
}
uint16_t Get16(const uint8_t* p, bool be) { return be ? uint16_t(p[0] << 8 | p[1]) : uint16_t(p[1] << 8 | p[0]); }
void Put32(Bytes& o, uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void Put16(Bytes& o, uint16_t v) { o.push_back(static_cast<uint8_t>(v)), o.push_back(static_cast<uint8_t>(v >> 8)); }

const uint32_t kScript = 0x1AFAC8D1, kString = 0x3131E195;
bool FourBytes(uint32_t cls) { return cls == 0x3D002228 || cls == 0x56CF054E || cls == 0x4CED2E3C; }  // resource, int, float
}  // namespace

bool Index::Load(const Bytes& d, bool be) {
    secs.clear();
    if (d.size() < 8) return false;
    const uint32_t n = Get32(&d[0], be);
    if (n > 256 || 4 + 4ull * (n + 1) > d.size()) return false;
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        const uint32_t no = Get32(&d[4 + 4 * i], be), to = Get32(&d[8 + 4 * i], be);
        if (no >= d.size() || to + 4 > d.size()) return false;
        const uint32_t cnt = Get32(&d[to], be);
        if (to + 4 + 12ull * cnt > d.size()) return false;
        std::string name;
        for (size_t k = no; k < d.size() && d[k]; ++k) name.push_back(static_cast<char>(d[k]));
        auto& m = secs[name];
        for (uint32_t k = 0; k < cnt; ++k)
            m[Get32(&d[to + 4 + 4 * k], be)] = {Get32(&d[to + 4 + 4 * cnt + 8 * k], be), Get32(&d[to + 8 + 4 * cnt + 8 * k], be)};
    }
    return !secs.empty();
}
const std::pair<uint32_t, uint32_t>* Index::Find(const char* sec, uint32_t hash) const {
    auto s = secs.find(sec);
    if (s == secs.end()) return nullptr;
    auto e = s->second.find(hash);
    return e == s->second.end() ? nullptr : &e->second;
}

bool WiiScriptToPc(const Bytes& d, Bytes& o, std::string* why) {
    auto fail = [&](const char* w) {
        if (why) *why = w;
        return false;
    };
    o.clear();
    size_t p = 0;
    auto need = [&](size_t n) { return p + n <= d.size(); };
    if (!need(4)) return fail("too short");
    const uint32_t n = Get32(&d[p], true);
    Put32(o, n), p += 4;
    std::vector<std::pair<uint32_t, uint32_t>> groups;
    for (uint32_t total = 0; total < n;) {
        if (!need(10) || groups.size() > 64) return fail("bad class list");
        const uint32_t cls = Get32(&d[p], true), cnt = Get32(&d[p + 6], true);
        Put32(o, cls), Put16(o, Get16(&d[p + 4], true)), Put32(o, cnt), p += 10;
        groups.push_back({cls, cnt});
        total += cnt;
        if (total > 100000) return fail("bad class list");
    }
    for (const auto& g : groups) {
        for (uint32_t k = 0; k < g.second; ++k) {
            if (g.first == kScript) {
                const size_t z = static_cast<size_t>(std::find(d.begin() + p, d.end(), 0) - d.begin());
                if (z >= d.size()) return fail("bad name");
                o.insert(o.end(), d.begin() + p, d.begin() + z + 1), p = z + 1;
                if (!need(4)) return fail("short");
                const uint32_t nc = Get32(&d[p], true);
                p += 4;
                if (!need(4ull * nc + 4)) return fail("short commands");
                Put32(o, nc);
                for (uint32_t c = 0; c < nc; ++c, p += 4) {
                    uint32_t w = Get32(&d[p], true);
                    if ((w & 0xF) == 8) {  // CALL table:index
                        const uint32_t table = w >> 24, index = (w >> 4) & 0xFFFFF;
                        if (table == 6 && index == 390) return fail("calls a Wii-only function");
                        if (table == 6 && index > 390) w = (table << 24) | ((index - 1) << 4) | 8;
                    }
                    Put32(o, w);
                }
                const uint32_t m = Get32(&d[p], true);
                p += 4;
                if (!need(4ull * m + 4)) return fail("short slots");
                Put32(o, m);
                for (uint32_t c = 0; c <= m; ++c, p += 4) Put32(o, Get32(&d[p], true));  // the slots, then one more u32
            } else if (FourBytes(g.first)) {
                if (!need(4)) return fail("short");
                Put32(o, Get32(&d[p], true)), p += 4;
            } else if (g.first == kString) {
                const size_t z = static_cast<size_t>(std::find(d.begin() + p, d.end(), 0) - d.begin());
                if (z >= d.size()) return fail("bad string");
                o.insert(o.end(), d.begin() + p, d.begin() + z + 1), p = z + 1;
            } else {
                return fail("unknown constant type");
            }
            if (!need(1) || d[p] != 0xB7) return fail("object end mark missing");
            o.push_back(0xB7), ++p;
        }
    }
    if (!need(4)) return fail("short");
    Put32(o, Get32(&d[p], true)), p += 4;
    if (p != d.size()) return fail("trailing bytes");
    return true;
}

// ---- textures
namespace {
// TXFL: "TXFL", name, 0, then 20 bytes: u8 format, u8 bpp, u16 w, u16 h, u8 x4 (P8: 2, 32, u16 256),
// u32 flags (0x10 compressed, 0x20 mipmaps, low bits wrap modes), u16 mip levels, u32, then pixels
struct Tex {
    bool be = false;
    std::string name;
    int fmt = 0, bpp = 0, w = 0, h = 0;
    const uint8_t* hdr = nullptr;  // the 20 bytes
    size_t data = 0;               // offset of the pixels
};
bool Parse(const Bytes& t, Tex& x) {
    if (t.size() < 32) return false;
    if (std::memcmp(t.data(), "TXFL", 4) == 0) x.be = false;
    else if (std::memcmp(t.data(), "LFXT", 4) == 0) x.be = true;
    else return false;
    size_t e = 4;
    while (e < t.size() && t[e]) ++e;
    if (e + 21 > t.size()) return false;
    x.name.assign(reinterpret_cast<const char*>(&t[4]), e - 4);
    x.hdr = &t[e + 1];
    x.fmt = x.hdr[0], x.bpp = x.hdr[1];
    x.w = Get16(x.hdr + 2, x.be), x.h = Get16(x.hdr + 4, x.be);
    x.data = e + 21;
    return x.w > 0 && x.h > 0 && x.w <= 4096 && x.h <= 4096;
}
// position in the data of pixel (x, y): the Xbox's Morton order (x and y bits interleaved while
// both last, then the longer side's)
std::vector<uint32_t> Morton(int w, int h) {
    std::vector<uint32_t> m(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint32_t v = 0;
            int bit = 0;
            for (int i = 0; i < 16; ++i) {
                if ((1 << i) < w) v |= ((x >> i) & 1u) << bit++;
                if ((1 << i) < h) v |= ((y >> i) & 1u) << bit++;
            }
            m[static_cast<size_t>(y) * w + x] = v;
        }
    return m;
}
void Rgb565(uint16_t c, int* o) {
    const int r = c >> 11 & 31, g = c >> 5 & 63, b = c & 31;
    o[0] = r << 3 | r >> 2, o[1] = g << 2 | g >> 4, o[2] = b << 3 | b >> 2;
}
// GameCube CMPR: 8x8 tiles of four DXT1 blocks (big-endian colours, first pixel in the high bits)
template <class F>
bool CmprBlocks(const Bytes& d, size_t off, int w, int h, F f) {
    if (w % 8 || h % 8 || off + static_cast<size_t>(w) * h / 2 > d.size()) return false;
    size_t p = off;
    for (int ty = 0; ty < h; ty += 8)
        for (int tx = 0; tx < w; tx += 8)
            for (int sy = 0; sy < 8; sy += 4)
                for (int sx = 0; sx < 8; sx += 4, p += 8) f((tx + sx) / 4, (ty + sy) / 4, Get16(&d[p], true), Get16(&d[p + 2], true), &d[p + 4]);
    return true;
}
bool CmprToRgba(const Bytes& d, size_t off, int w, int h, std::vector<uint8_t>& rgba) {
    rgba.assign(static_cast<size_t>(w) * h * 4, 0);
    return CmprBlocks(d, off, w, h, [&](int bx, int by, uint16_t c0, uint16_t c1, const uint8_t* rows) {
        int p[4][4], a[3], b[3];
        Rgb565(c0, a), Rgb565(c1, b);
        for (int k = 0; k < 3; ++k) {
            p[0][k] = a[k], p[1][k] = b[k];
            p[2][k] = c0 > c1 ? (2 * a[k] + b[k]) / 3 : (a[k] + b[k]) / 2;
            p[3][k] = c0 > c1 ? (a[k] + 2 * b[k]) / 3 : 0;
        }
        p[0][3] = p[1][3] = p[2][3] = 255, p[3][3] = c0 > c1 ? 255 : 0;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                const int i = rows[y] >> (6 - 2 * x) & 3;
                uint8_t* q = &rgba[((static_cast<size_t>(by) * 4 + y) * w + bx * 4 + x) * 4];
                for (int k = 0; k < 4; ++k) q[k] = static_cast<uint8_t>(p[i][k]);
            }
    });
}
void Header(Bytes& o, const Tex& pc, int fmt, int bpp, int w, int h, bool p8) {
    o.assign({'T', 'X', 'F', 'L'});
    o.insert(o.end(), pc.name.begin(), pc.name.end());
    o.push_back(0);
    o.push_back(static_cast<uint8_t>(fmt)), o.push_back(static_cast<uint8_t>(bpp));
    Put16(o, static_cast<uint16_t>(w)), Put16(o, static_cast<uint16_t>(h));
    const uint8_t p8hdr[4] = {2, 32, 0, 1}, none[4] = {0, 0, 0, 0};
    o.insert(o.end(), p8 ? p8hdr : none, (p8 ? p8hdr : none) + 4);
    uint32_t flags = Get32(pc.hdr + 6, false) & ~0x30u;  // no mipmaps (the game makes none for these)
    if (fmt == 0x8E) flags |= 0x10;
    Put32(o, flags);
    Put16(o, 0);
    o.insert(o.end(), pc.hdr + 16, pc.hdr + 20);
}
}  // namespace

bool TextureInfo(const Bytes& t, int& fmt, int& w, int& h) {
    Tex x;
    if (!Parse(t, x)) return false;
    fmt = x.fmt, w = x.w, h = x.h;
    return true;
}

bool WiiTextureToPc(const Bytes& d, const Bytes& pcOrig, Bytes& o) {
    Tex x, pc;
    if (!Parse(d, x) || !x.be || !Parse(pcOrig, pc) || pc.be) return false;
    const int w = x.w, h = x.h;
    if (x.fmt == 0x81) {  // CMPR -> DXT1, block for block
        Header(o, pc, 0x8E, 4, w, h, false);
        const size_t base = o.size(), bw = static_cast<size_t>(w) / 4;
        o.resize(base + bw * (h / 4) * 8);
        return CmprBlocks(d, x.data, w, h, [&](int bx, int by, uint16_t c0, uint16_t c1, const uint8_t* rows) {
            uint8_t* q = &o[base + (by * bw + bx) * 8];
            q[0] = static_cast<uint8_t>(c0), q[1] = static_cast<uint8_t>(c0 >> 8), q[2] = static_cast<uint8_t>(c1), q[3] = static_cast<uint8_t>(c1 >> 8);
            for (int y = 0; y < 4; ++y) {
                uint8_t r = 0;
                for (int k = 0; k < 4; ++k) r |= static_cast<uint8_t>((rows[y] >> (6 - 2 * k) & 3) << (2 * k));
                q[4 + y] = r;
            }
        });
    }
    if (x.fmt == 0x88) {  // CMPR colour + CMPR alpha (in its green) -> 32-bit
        std::vector<uint8_t> c, a;
        if (!CmprToRgba(d, x.data, w, h, c) || !CmprToRgba(d, x.data + static_cast<size_t>(w) * h / 2, w, h, a)) return false;
        Header(o, pc, 0x8C, 32, w, h, false);
        const size_t base = o.size();
        o.resize(base + static_cast<size_t>(w) * h * 4);
        const std::vector<uint32_t> m = Morton(w, h);
        for (size_t i = 0; i < m.size(); ++i) {
            uint8_t* q = &o[base + m[i] * 4ull];
            q[0] = c[i * 4 + 2], q[1] = c[i * 4 + 1], q[2] = c[i * 4], q[3] = a[i * 4 + 1];  // BGRA
        }
        return true;
    }
    if (x.fmt == 0x84) {  // C8 (8x4 tiles) + 16-bit palette at the end (after any mip levels) -> P8
        const int palFmt = x.hdr[6], count = Get16(x.hdr + 8, true);
        if (w % 8 || h % 4 || count < 1 || count > 256 || (palFmt != 5 && palFmt != 6)) return false;
        if (x.data + static_cast<size_t>(w) * h + count * 2 > d.size()) return false;
        Header(o, pc, 0x8D, 8, w, h, true);
        const size_t base = o.size();
        o.resize(base + static_cast<size_t>(w) * h + 1024, 0);
        const std::vector<uint32_t> m = Morton(w, h);
        size_t p = x.data;
        for (int ty = 0; ty < h; ty += 4)
            for (int tx = 0; tx < w; tx += 8)
                for (int y = 0; y < 4; ++y)
                    for (int k = 0; k < 8; ++k) o[base + m[static_cast<size_t>(ty + y) * w + tx + k]] = d[p++];
        const uint8_t* pal = &d[d.size() - count * 2];
        uint8_t* q = &o[base + static_cast<size_t>(w) * h];
        for (int i = 0; i < count; ++i, q += 4) {  // RGBA
            const uint16_t c = Get16(pal + 2 * i, true);
            if (palFmt == 6) {  // IA8: alpha, intensity
                q[0] = q[1] = q[2] = static_cast<uint8_t>(c), q[3] = static_cast<uint8_t>(c >> 8);
            } else if (c & 0x8000) {  // RGB5A3 opaque
                const int r = c >> 10 & 31, g = c >> 5 & 31, b = c & 31;
                q[0] = static_cast<uint8_t>(r << 3 | r >> 2), q[1] = static_cast<uint8_t>(g << 3 | g >> 2), q[2] = static_cast<uint8_t>(b << 3 | b >> 2), q[3] = 255;
            } else {  // RGB5A3 with 3-bit alpha
                const int al = c >> 12 & 7;
                q[0] = static_cast<uint8_t>((c >> 8 & 15) * 17), q[1] = static_cast<uint8_t>((c >> 4 & 15) * 17), q[2] = static_cast<uint8_t>((c & 15) * 17);
                q[3] = static_cast<uint8_t>(al << 5 | al << 2 | al >> 1);
            }
        }
        return true;
    }
    return false;
}

bool XboxTextureUsable(const Bytes& xb, const Bytes& pcOrig) {
    Tex x, pc;
    if (!Parse(xb, x) || x.be || !Parse(pcOrig, pc) || pc.be || x.name != pc.name) return false;
    if (x.fmt != 0x8C && x.fmt != 0x8D && x.fmt != 0x8E) return false;
    size_t bytes = x.fmt == 0x8E ? static_cast<size_t>(x.w) * x.h / 2 : static_cast<size_t>(x.w) * x.h * (x.fmt == 0x8C ? 4 : 1) + (x.fmt == 0x8D ? 1024 : 0);
    return x.data + bytes <= xb.size();
}

bool XboxTitle(const Index& other, const std::function<bool(const char*, uint64_t, uint32_t, uint8_t*)>& rd, Bytes& out) {
    const auto* e = other.Find("Textures", 0x7EE0F10B);
    if (!e || !e->second) return false;
    out.resize(e->second);
    Tex x;
    return rd("textures.arc", e->first, e->second, out.data()) && Parse(out, x) && !x.be && x.name == "title_screen_still" && XboxTextureUsable(out, out);
}

Result Import(const Index& other, const FileReader& readOther, bool wii, const Index& pc, const FileReader& readPc, const std::string& resDir,
              const std::function<void(const std::string&)>& wrote, const std::function<void(const char*)>& status) {
    Result r;
    auto read = [](const FileReader& rd, const char* arc, const std::pair<uint32_t, uint32_t>& e, Bytes& b) {
        b.resize(e.second);
        return e.second > 0 && rd(arc, e.first, e.second, b.data());
    };
    auto save = [&](const char* sec, uint32_t hash, const Bytes& b) {
        char rel[64];
        std::snprintf(rel, sizeof(rel), "%s\\%08X.bin", sec, hash);
        CreateDirectoryA(resDir.c_str(), nullptr);
        CreateDirectoryA((resDir + sec).c_str(), nullptr);
        FILE* f = std::fopen((resDir + rel).c_str(), "wb");
        if (!f) return false;
        const bool ok = std::fwrite(b.data(), 1, b.size(), f) == b.size();
        std::fclose(f);
        if (ok) wrote(rel);
        return ok;
    };
    if (wii) {
        for (int i = 0; i < kWiiScriptFixCount; ++i) {
            const auto* e = other.Find("Scripts", kWiiScriptFixes[i].hash);
            Bytes b, out;
            if (!e || !pc.Find("Scripts", kWiiScriptFixes[i].hash) || !read(readOther, "scripts.arc", *e, b) || !WiiScriptToPc(b, out, nullptr)) continue;
            if (save("Scripts", kWiiScriptFixes[i].hash, out)) ++r.scripts;
        }
    }
    auto tex = other.secs.find("Textures");
    if (tex == other.secs.end()) return r;
    size_t k = 0;
    for (const auto& t : tex->second) {
        if (++k % 100 == 0) {
            char s[96];
            std::snprintf(s, sizeof(s), "%s textures %u / %u", wii ? "Wii" : "Xbox", static_cast<unsigned>(k), static_cast<unsigned>(tex->second.size()));
            status(s);
        }
        const auto* pe = pc.Find("Textures", t.first);
        if (!pe) continue;
        Bytes a, b, out;
        // the headers first (the first 128 bytes are plenty)
        Bytes ha(std::min<uint32_t>(128, t.second.second)), hb(std::min<uint32_t>(128, pe->second));
        if (!readOther("textures.arc", t.second.first, static_cast<uint32_t>(ha.size()), ha.data()) || !readPc("textures.arc", pe->first, static_cast<uint32_t>(hb.size()), hb.data())) continue;
        int fa, wa, h_a, fb, wb, h_b;
        if (!TextureInfo(ha, fa, wa, h_a) || !TextureInfo(hb, fb, wb, h_b) || wa * h_a <= wb * h_b) continue;
        if (!read(readOther, "textures.arc", t.second, a) || !read(readPc, "textures.arc", *pe, b)) continue;
        if (wii ? !WiiTextureToPc(a, b, out) : !XboxTextureUsable(a, b)) continue;
        if (save("Textures", t.first, wii ? out : a)) ++r.textures;
    }
    return r;
}

}  // namespace ports
