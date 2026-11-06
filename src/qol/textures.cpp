// Texture dumping and replacement (HD texture packs).
//
// The game creates its textures with IDirect3DDevice9::CreateTexture and fills them with
// LockRect/UnlockRect (see docs/engine-notes.md "Textures"). Each texture is identified by a hash
// of its top mip level's contents, so the name does not depend on load order:
//     <crc32 of level 0>_<width>x<height>_<format>.dds         e.g. 1A2B3C4D_256x256_DXT1.dds
//
// [Textures] Dump=1    writes every new texture to textures\dump\ (DDS, level 0 only, the
//                      game's own format) the first time it is uploaded.
// Replacements (with [System] Mods=1, like every other mod) load textures\replace\*.dds / *.png at start-up (the file name must start
//                      with the 8-digit hash; any size, so 4x upscales work) and draws them
//                      instead of the originals (SetTexture is redirected; the game's own texture
//                      object is untouched, so nothing else changes).
//                      PNGs are compressed to DXT1/DXT5 when loaded (stb_dxt; [Textures]
//                      Compress=1), a quarter to an eighth of the memory of 32-bit pixels, and a
//                      replacement is freed when the last game texture using it is released, so
//                      large (AI-upscaled) packs fit in the game's 32-bit address space.
// [Textures] Cache=1   keeps the compressed PNGs in textures\cache (see "PNG cache" below).
// Mod packs: Game\mods\packs\<name>\textures\ count as replacement folders too (modroots.h).
#include <d3d9.h>
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "../core/config.h"
#include "../core/verbose.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/modroots.h"

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ASSERT(x)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../third_party/stb/stb_image.h"
#define STB_DXT_IMPLEMENTATION
#include "../../third_party/stb/stb_dxt.h"
#pragma GCC diagnostic pop

namespace branding {
bool OnTexture(uint32_t hash, const uint8_t* bits, int pitch, int w, int h, int fmt, std::vector<uint8_t>& out, int* ow, int* oh);
}

namespace textures {
namespace {

using CreateTexture_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                                     IDirect3DTexture9**, HANDLE*);
using SetTexture_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
using UpdateTexture_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DBaseTexture9*, IDirect3DBaseTexture9*);
using LockRect_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DTexture9*, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
using UnlockRect_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DTexture9*, UINT);
using Release_t = ULONG(STDMETHODCALLTYPE*)(IDirect3DTexture9*);

CreateTexture_t oCreateTexture;
SetTexture_t oSetTexture;
UpdateTexture_t oUpdateTexture;
LockRect_t oLockRect;
UnlockRect_t oUnlockRect;
Release_t oRelease;

IDirect3DDevice9* g_dev = nullptr;
CRITICAL_SECTION g_lock;
bool g_dump = false, g_replace = false;
std::string g_dir;  // "<game>\textures\"

struct Info {
    UINT w = 0, h = 0;
    D3DFORMAT fmt = D3DFMT_UNKNOWN;
    void* bits = nullptr;  // level 0 while locked
    INT pitch = 0;
    uint32_t hash = 0;
    IDirect3DTexture9* repl = nullptr;  // replacement to draw instead
    int uploads = 0;                     // level-0 uploads; more than one = dynamic (movies)
    bool want = false;                   // has a replacement that isn't loaded yet (background loading)
};
std::unordered_map<IDirect3DTexture9*, Info> g_tex;
std::unordered_map<uint32_t, std::string> g_files;          // hash -> replacement file
std::unordered_map<uint32_t, IDirect3DTexture9*> g_loaded;  // hash -> loaded replacement
std::unordered_map<uint32_t, int> g_users;                  // hash -> game textures drawing it
std::unordered_map<uint32_t, bool> g_dumped;
std::unordered_map<uint32_t, bool> g_generated;  // replacements made by branding.cpp
int g_stats[4] = {};  // created, hashed, dumped, replaced

uint32_t g_crcTab[256];
void CrcInit() {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crcTab[i] = c;
    }
}
uint32_t Crc(uint32_t crc, const uint8_t* p, size_t n) {
    crc = ~crc;
    while (n--) crc = g_crcTab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

bool IsDxt(D3DFORMAT f) { return f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5; }
int Bpp(D3DFORMAT f) {  // bytes per pixel (uncompressed) or per 4x4 block (DXT)
    switch (f) {
        case D3DFMT_DXT1: return 8;
        case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5: return 16;
        case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: return 4;
        case D3DFMT_R5G6B5: case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_A8L8: return 2;
        case D3DFMT_L8: case D3DFMT_A8: case D3DFMT_P8: return 1;
        default: return 0;
    }
}
const char* FmtName(D3DFORMAT f) {
    switch (f) {
        case D3DFMT_DXT1: return "DXT1";
        case D3DFMT_DXT3: return "DXT3";
        case D3DFMT_DXT5: return "DXT5";
        case D3DFMT_A8R8G8B8: return "ARGB8";
        case D3DFMT_X8R8G8B8: return "XRGB8";
        case D3DFMT_R5G6B5: return "R5G6B5";
        case D3DFMT_A1R5G5B5: return "A1R5G5B5";
        case D3DFMT_X1R5G5B5: return "X1R5G5B5";
        case D3DFMT_A4R4G4B4: return "A4R4G4B4";
        case D3DFMT_L8: return "L8";
        case D3DFMT_A8: return "A8";
        case D3DFMT_A8L8: return "A8L8";
        default: return "FMT";
    }
}
// rows of data and bytes per row for level 0
void Layout(const Info& t, UINT* rows, UINT* rowBytes) {
    if (IsDxt(t.fmt)) {
        *rows = (t.h + 3) / 4;
        *rowBytes = ((t.w + 3) / 4) * Bpp(t.fmt);
    } else {
        *rows = t.h;
        *rowBytes = t.w * Bpp(t.fmt);
    }
}

// ------------------------------------------------------------------ DDS writing/reading
#pragma pack(push, 1)
struct DdsPf {
    uint32_t size, flags, fourCC, rgbBits, r, g, b, a;
};
struct DdsHeader {
    uint32_t magic, size, flags, height, width, pitch, depth, mips, reserved[11];
    DdsPf pf;
    uint32_t caps, caps2, caps3, caps4, reserved2;
};
#pragma pack(pop)

void PixelFormat(D3DFORMAT f, DdsPf* pf) {
    std::memset(pf, 0, sizeof(*pf));
    pf->size = 32;
    if (IsDxt(f)) {
        pf->flags = 0x4;  // DDPF_FOURCC
        pf->fourCC = static_cast<uint32_t>(f);
        return;
    }
    struct M { D3DFORMAT f; uint32_t flags, bits, r, g, b, a; };
    static const M kM[] = {
        {D3DFMT_A8R8G8B8, 0x41, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000}, {D3DFMT_X8R8G8B8, 0x40, 32, 0xFF0000, 0xFF00, 0xFF, 0},
        {D3DFMT_R5G6B5, 0x40, 16, 0xF800, 0x7E0, 0x1F, 0},              {D3DFMT_A1R5G5B5, 0x41, 16, 0x7C00, 0x3E0, 0x1F, 0x8000},
        {D3DFMT_X1R5G5B5, 0x40, 16, 0x7C00, 0x3E0, 0x1F, 0},            {D3DFMT_A4R4G4B4, 0x41, 16, 0xF00, 0xF0, 0xF, 0xF000},
        {D3DFMT_L8, 0x20000, 8, 0xFF, 0, 0, 0},                         {D3DFMT_A8, 0x2, 8, 0, 0, 0, 0xFF},
        {D3DFMT_A8L8, 0x20001, 16, 0xFF, 0, 0, 0xFF00},
    };
    for (const M& m : kM)
        if (m.f == f) {
            pf->flags = m.flags;
            pf->rgbBits = m.bits;
            pf->r = m.r, pf->g = m.g, pf->b = m.b, pf->a = m.a;
        }
}

D3DFORMAT FromPixelFormat(const DdsPf& pf) {
    if (pf.flags & 0x4) return static_cast<D3DFORMAT>(pf.fourCC);
    if (pf.rgbBits == 32) return pf.a ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8;
    if (pf.rgbBits == 16) {
        if (pf.r == 0xF800) return D3DFMT_R5G6B5;
        if (pf.a == 0x8000) return D3DFMT_A1R5G5B5;
        if (pf.a == 0xF000) return D3DFMT_A4R4G4B4;
        if (pf.a == 0xFF00) return D3DFMT_A8L8;
        return D3DFMT_X1R5G5B5;
    }
    if (pf.rgbBits == 8) return pf.a ? D3DFMT_A8 : D3DFMT_L8;
    return D3DFMT_UNKNOWN;
}

std::string Name(const Info& t) {
    char b[64];
    snprintf(b, sizeof(b), "%08X_%ux%u_%s", t.hash, t.w, t.h, FmtName(t.fmt));
    return b;
}

void Dump(const Info& t) {
    UINT rows, rowBytes;
    Layout(t, &rows, &rowBytes);
    const std::string path = g_dir + "dump\\" + Name(t) + ".dds";
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    DdsHeader h = {};
    h.magic = 0x20534444;
    h.size = 124;
    h.flags = 0x1007 | (IsDxt(t.fmt) ? 0x80000 : 0x8);
    h.width = t.w;
    h.height = t.h;
    h.pitch = IsDxt(t.fmt) ? rowBytes * rows : rowBytes;
    h.mips = 1;
    PixelFormat(t.fmt, &h.pf);
    h.caps = 0x1000;
    fwrite(&h, sizeof(h), 1, f);
    const uint8_t* p = static_cast<const uint8_t*>(t.bits);
    for (UINT y = 0; y < rows; ++y) fwrite(p + static_cast<size_t>(y) * t.pitch, 1, rowBytes, f);
    fclose(f);
    ++g_stats[2];
}

std::vector<uint8_t> ReadFile(const std::string& path) {
    std::vector<uint8_t> v;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return v;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0) {
        v.resize(static_cast<size_t>(n));
        if (fread(v.data(), 1, v.size(), f) != v.size()) v.clear();
    }
    fclose(f);
    return v;
}

// Create a managed texture; levels are filled from `data` (tightly packed, level after level).
// Only as many levels as the data holds: a DDS whose mip count promises more levels than the file
// has (or a truncated file) left the rest uninitialised, and the game showed whatever was in that
// memory where it used the small mips, at a distance (the "pink pixel" noise of a 0.31 report).
UINT LevelsIn(UINT w, UINT h, UINT levels, D3DFORMAT fmt, size_t size) {
    size_t off = 0;
    UINT n = 0;
    for (UINT l = 0; l < levels; ++l) {
        Info li;
        li.w = w > 1 ? w >> l : 1;
        li.h = h > 1 ? h >> l : 1;
        if (!li.w) li.w = 1;
        if (!li.h) li.h = 1;
        li.fmt = fmt;
        UINT rows, rowBytes;
        Layout(li, &rows, &rowBytes);
        if (off + static_cast<size_t>(rows) * rowBytes > size) break;
        off += static_cast<size_t>(rows) * rowBytes;
        ++n;
    }
    return n;
}

IDirect3DTexture9* Upload(UINT w, UINT h, UINT levels, D3DFORMAT fmt, const uint8_t* data, size_t size) {
    IDirect3DTexture9* tex = nullptr;
    const UINT have = LevelsIn(w, h, levels, fmt, size);
    if (!have) return nullptr;
    if (have < levels) {
        static int n = 0;
        if (n++ < 20) LOG("textures: %ux%u file has %u of its %u mip levels: using %u", w, h, have, levels, have);
        levels = have;
    }
    if (FAILED(oCreateTexture(g_dev, w, h, levels, 0, fmt, D3DPOOL_MANAGED, &tex, nullptr)) || !tex) return nullptr;
    size_t off = 0;
    for (UINT l = 0; l < levels; ++l) {
        Info li;
        li.w = w > 1 ? w >> l : 1;
        li.h = h > 1 ? h >> l : 1;
        if (!li.w) li.w = 1;
        if (!li.h) li.h = 1;
        li.fmt = fmt;
        UINT rows, rowBytes;
        Layout(li, &rows, &rowBytes);
        if (off + static_cast<size_t>(rows) * rowBytes > size) break;
        D3DLOCKED_RECT lr;
        if (FAILED(oLockRect(tex, l, &lr, nullptr, 0))) break;
        for (UINT y = 0; y < rows; ++y)
            std::memcpy(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch, data + off + static_cast<size_t>(y) * rowBytes, rowBytes);
        oUnlockRect(tex, l);
        off += static_cast<size_t>(rows) * rowBytes;
    }
    return tex;
}

IDirect3DTexture9* LoadDds(const std::vector<uint8_t>& f) {
    if (f.size() < sizeof(DdsHeader)) return nullptr;
    DdsHeader h;
    std::memcpy(&h, f.data(), sizeof(h));
    if (h.magic != 0x20534444) return nullptr;
    const D3DFORMAT fmt = FromPixelFormat(h.pf);
    if (!Bpp(fmt)) return nullptr;
    const UINT levels = h.mips ? h.mips : 1;
    return Upload(h.width, h.height, levels, fmt, f.data() + sizeof(h), f.size() - sizeof(h));
}

// one mip level, RGBA in -> the texture format's bytes out
void Encode(const std::vector<uint8_t>& rgba, int w, int h, D3DFORMAT fmt, std::vector<uint8_t>& out) {
    if (fmt == D3DFMT_A8R8G8B8) {
        const size_t at = out.size();
        out.insert(out.end(), rgba.begin(), rgba.end());
        for (size_t i = at; i < out.size(); i += 4) std::swap(out[i], out[i + 2]);  // RGBA -> BGRA
        return;
    }
    const bool alpha = fmt == D3DFMT_DXT5;
    unsigned char block[64], packed[16];
    for (int by = 0; by < h; by += 4)
        for (int bx = 0; bx < w; bx += 4) {
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x) {  // levels below 4x4 repeat their edge pixels
                    const int sx = bx + x < w ? bx + x : w - 1, sy = by + y < h ? by + y : h - 1;
                    std::memcpy(block + (y * 4 + x) * 4, &rgba[(static_cast<size_t>(sy) * w + sx) * 4], 4);
                }
            stb_compress_dxt_block(packed, block, alpha ? 1 : 0, STB_DXT_HIGHQUAL);
            out.insert(out.end(), packed, packed + (alpha ? 16 : 8));
        }
}

// RGBA pixels (top level) -> a box-filtered mip chain, DXT-compressed when [Textures] Compress is
// on. CPU only (the cache warm-up runs it on its own thread).
struct Encoded {
    UINT w = 0, h = 0, levels = 0;
    D3DFORMAT fmt = D3DFMT_UNKNOWN;
    std::vector<uint8_t> data;
};
void EncodeRgba(std::vector<uint8_t> lvl, int w, int h, Encoded& e) {
    bool opaque = true;
    for (size_t i = 3; i < lvl.size() && opaque; i += 4) opaque = lvl[i] == 255;
    // DXT needs the top level to be a multiple of 4 in both directions
    const bool dxt = g_cfg.texCompress && w % 4 == 0 && h % 4 == 0;
    e.fmt = !dxt ? D3DFMT_A8R8G8B8 : opaque ? D3DFMT_DXT1 : D3DFMT_DXT5;
    e.w = static_cast<UINT>(w), e.h = static_cast<UINT>(h);
    e.data.clear();
    e.levels = 0;
    int lw = w, lh = h;
    for (;;) {  // box-filtered mip chain
        Encode(lvl, lw, lh, e.fmt, e.data);
        ++e.levels;
        if (lw == 1 && lh == 1) break;
        const int nw = lw > 1 ? lw / 2 : 1, nh = lh > 1 ? lh / 2 : 1;
        std::vector<uint8_t> next(static_cast<size_t>(nw) * nh * 4);
        for (int y = 0; y < nh; ++y)
            for (int x = 0; x < nw; ++x)
                for (int c = 0; c < 4; ++c) {
                    int sum = 0, k = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const int sx = x * 2 + dx, sy = y * 2 + dy;
                            if (sx < lw && sy < lh) sum += lvl[(static_cast<size_t>(sy) * lw + sx) * 4 + c], ++k;
                        }
                    next[(static_cast<size_t>(y) * nw + x) * 4 + c] = static_cast<uint8_t>(sum / k);
                }
        lvl.swap(next);
        lw = nw, lh = nh;
    }
}
IDirect3DTexture9* UploadRgba(std::vector<uint8_t> lvl, int w, int h) {
    Encoded e;
    EncodeRgba(std::move(lvl), w, h, e);
    return Upload(e.w, e.h, e.levels, e.fmt, e.data.data(), e.data.size());
}

// ------------------------------------------------------------------ PNG cache
// Decoding a large PNG and compressing it to DXT takes long (hundreds of ms for a 4x upscale), and
// it happened every time a texture came back into use. The result is kept as a DDS in
// textures\cache\<hash>_<key>.dds, the key covering the PNG's path, size and time and the Compress
// setting, so an edited PNG is compressed again. A low-priority thread fills the cache for the whole
// pack after start-up; files no PNG needs any more are deleted then.
std::string CachePath(uint32_t hash, const std::string& png) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(png.c_str(), GetFileExInfoStandard, &a)) return {};
    uint64_t k = 1469598103934665603ull;
    auto mix = [&](const void* p, size_t n) {
        for (size_t i = 0; i < n; ++i) k = (k ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
    };
    for (char c : png) {
        const char l = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        mix(&l, 1);
    }
    mix(&a.nFileSizeLow, 4);
    mix(&a.nFileSizeHigh, 4);
    mix(&a.ftLastWriteTime, sizeof(a.ftLastWriteTime));
    const char compress = g_cfg.texCompress ? 1 : 0;
    mix(&compress, 1);
    char b[64];
    snprintf(b, sizeof(b), "%08X_%016llX.dds", hash, static_cast<unsigned long long>(k));
    return g_dir + "cache\\" + b;
}
bool WriteDds(const std::string& path, const Encoded& e) {
    DdsHeader h = {};
    h.magic = 0x20534444;
    h.size = 124;
    h.flags = 0x21007 | (IsDxt(e.fmt) ? 0x80000 : 0x8);  // + DDSD_MIPMAPCOUNT
    h.width = e.w;
    h.height = e.h;
    h.pitch = IsDxt(e.fmt) ? ((e.w + 3) / 4) * ((e.h + 3) / 4) * Bpp(e.fmt) : e.w * Bpp(e.fmt);
    h.mips = e.levels;
    PixelFormat(e.fmt, &h.pf);
    h.caps = 0x1000 | (e.levels > 1 ? 0x400008 : 0);
    char tmp[32];
    snprintf(tmp, sizeof(tmp), ".%lu.tmp", static_cast<unsigned long>(GetCurrentThreadId()));
    const std::string t = path + tmp;
    FILE* f = fopen(t.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(e.data.data(), 1, e.data.size(), f) == e.data.size();
    fclose(f);
    if (!ok || !MoveFileExA(t.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(t.c_str());
        return false;
    }
    return true;
}
bool DecodePng(const std::string& file, std::vector<uint8_t>& rgba, int& w, int& h) {
    const std::vector<uint8_t> f = ReadFile(file);
    int n;
    uint8_t* px = f.empty() ? nullptr : stbi_load_from_memory(f.data(), static_cast<int>(f.size()), &w, &h, &n, 4);
    if (!px) return false;
    rgba.assign(px, px + static_cast<size_t>(w) * h * 4);
    stbi_image_free(px);
    return true;
}
bool IsPng(const std::string& f) { return f.size() > 4 && _stricmp(f.c_str() + f.size() - 4, ".png") == 0; }

DWORD WINAPI WarmCache(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    std::vector<std::pair<uint32_t, std::string>> files;
    EnterCriticalSection(&g_lock);
    for (const auto& f : g_files)
        if (IsPng(f.second)) files.push_back(f);
    LeaveCriticalSection(&g_lock);
    CreateDirectoryA(g_dir.c_str(), nullptr);
    CreateDirectoryA((g_dir + "cache").c_str(), nullptr);
    std::unordered_map<std::string, bool> wanted;
    int built = 0, fresh = 0, failed = 0;
    const DWORD t0 = GetTickCount();
    for (const auto& f : files) {
        const std::string cp = CachePath(f.first, f.second);
        if (cp.empty()) continue;
        wanted[cp.substr(cp.find_last_of('\\') + 1)] = true;
        if (GetFileAttributesA(cp.c_str()) != INVALID_FILE_ATTRIBUTES) {
            ++fresh;
            continue;
        }
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        Encoded e;
        if (!DecodePng(f.second, rgba, w, h)) {
            ++failed;
            continue;
        }
        EncodeRgba(std::move(rgba), w, h, e);
        WriteDds(cp, e) ? ++built : ++failed;
    }
    int removed = 0;
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA((g_dir + "cache\\*.dds").c_str(), &fd);
    if (fh != INVALID_HANDLE_VALUE) {
        do
            if (!wanted.count(fd.cFileName) && DeleteFileA((g_dir + "cache\\" + fd.cFileName).c_str())) ++removed;
        while (FindNextFileA(fh, &fd));
        FindClose(fh);
    }
    LOG("textures: cache: %d compressed now (%lu ms), %d up to date, %d unreadable, %d stale removed", built,
        static_cast<unsigned long>(GetTickCount() - t0), fresh, failed, removed);
    return 0;
}

// ------------------------------------------------------------------ background loading
// Reading a replacement (a cached DDS of several MB for an upscale, or a PNG to decode and compress)
// used to happen right when the game created the texture, so every replacement of a level was paid
// for during its loading screen. Now a worker thread reads them ([Textures] Background=1); the game
// texture draws as itself until its replacement is ready, then switches on the next SetTexture (the
// upload itself, a copy into a managed texture, stays on the render thread).
struct Ready {
    Encoded e;          // pixels ready to upload
    bool ok = false;
    DWORD when = 0;
};
std::unordered_map<uint32_t, Ready> g_ready;  // hash -> worker result (g_lock)
std::unordered_map<uint32_t, bool> g_queued;  // hash -> asked for, not uploaded yet (g_lock)
std::vector<uint32_t> g_jobs;                 // waiting for the worker (g_lock)
HANDLE g_jobEvent = nullptr;
bool g_background = false;
volatile LONG g_bgLoaded = 0, g_bgMs = 0;

bool ParseDds(const std::vector<uint8_t>& f, Encoded& e) {
    if (f.size() < sizeof(DdsHeader)) return false;
    DdsHeader h;
    std::memcpy(&h, f.data(), sizeof(h));
    if (h.magic != 0x20534444) return false;
    e.fmt = FromPixelFormat(h.pf);
    if (!Bpp(e.fmt)) return false;
    e.w = h.width, e.h = h.height, e.levels = h.mips ? h.mips : 1;
    e.data.assign(f.begin() + sizeof(h), f.end());
    return true;
}
// the worker's part: everything but the upload
bool Prepare(uint32_t hash, const std::string& file, Encoded& e) {
    const bool png = IsPng(file);
    const std::string cp = png && g_cfg.texCache ? CachePath(hash, file) : std::string();
    if (!cp.empty() && ParseDds(ReadFile(cp), e)) return true;
    if (!png) return ParseDds(ReadFile(file), e);
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!DecodePng(file, rgba, w, h)) return false;
    EncodeRgba(std::move(rgba), w, h, e);
    if (!cp.empty()) {
        CreateDirectoryA((g_dir + "cache").c_str(), nullptr);
        WriteDds(cp, e);
    }
    return true;
}
DWORD WINAPI LoadWorker(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        WaitForSingleObject(g_jobEvent, INFINITE);
        for (;;) {
            uint32_t hash = 0;
            std::string file;
            EnterCriticalSection(&g_lock);
            while (!g_jobs.empty() && !hash) {
                const uint32_t h = g_jobs.back();
                g_jobs.pop_back();
                auto f = g_files.find(h);
                if (f != g_files.end() && g_queued.count(h)) hash = h, file = f->second;
            }
            LeaveCriticalSection(&g_lock);
            if (!hash) break;
            const DWORD t0 = GetTickCount();
            Ready r;
            r.ok = Prepare(hash, file, r.e);
            r.when = GetTickCount();
            InterlockedExchangeAdd(&g_bgMs, static_cast<LONG>(r.when - t0));
            EnterCriticalSection(&g_lock);
            if (g_queued.count(hash)) g_ready[hash] = std::move(r);
            LeaveCriticalSection(&g_lock);
            if (verbose::On()) verbose::Log("textures", "prepared %08X in %lu ms: %s", hash, static_cast<unsigned long>(r.when - t0), file.c_str());
        }
    }
}
// lock held. The replacement of `hash` if it is ready (uploaded now), else nullptr after asking
// the worker for it
IDirect3DTexture9* TakeReady(uint32_t hash) {
    auto it = g_loaded.find(hash);
    if (it != g_loaded.end()) return it->second;
    auto r = g_ready.find(hash);
    if (r == g_ready.end()) {
        if (!g_queued.count(hash) && g_files.count(hash)) {
            g_queued[hash] = true;
            g_jobs.push_back(hash);
            SetEvent(g_jobEvent);
        }
        return nullptr;
    }
    IDirect3DTexture9* t = r->second.ok ? Upload(r->second.e.w, r->second.e.h, r->second.e.levels, r->second.e.fmt, r->second.e.data.data(), r->second.e.data.size()) : nullptr;
    if (!t) LOG("textures: could not load %s", g_files[hash].c_str());
    g_ready.erase(r);
    g_queued.erase(hash);
    g_loaded[hash] = t;
    InterlockedIncrement(&g_bgLoaded);
    return t;
}

IDirect3DTexture9* Replacement(uint32_t hash) {
    auto it = g_loaded.find(hash);
    if (it != g_loaded.end()) return it->second;
    if (g_background) return TakeReady(hash);
    IDirect3DTexture9* t = nullptr;
    auto f = g_files.find(hash);
    if (f != g_files.end()) {
        const bool png = IsPng(f->second);
        const std::string cp = png && g_cfg.texCache ? CachePath(hash, f->second) : std::string();
        if (!cp.empty()) t = LoadDds(ReadFile(cp));  // compressed before
        if (t) {
            LOG("textures: loaded %s (cached)", f->second.c_str());
        } else if (png) {
            std::vector<uint8_t> rgba;
            int w = 0, h = 0;
            if (DecodePng(f->second, rgba, w, h)) {
                Encoded e;
                EncodeRgba(std::move(rgba), w, h, e);
                t = Upload(e.w, e.h, e.levels, e.fmt, e.data.data(), e.data.size());
                if (t && !cp.empty()) {
                    CreateDirectoryA((g_dir + "cache").c_str(), nullptr);
                    WriteDds(cp, e);
                }
            }
            LOG("textures: %s %s", t ? "loaded" : "could not load", f->second.c_str());
        } else {
            t = LoadDds(ReadFile(f->second));
            LOG("textures: %s %s", t ? "loaded" : "could not load", f->second.c_str());
        }
    }
    g_loaded[hash] = t;  // also remembers failures
    return t;
}

// a game texture starts / stops drawing a replacement (lock held)
std::unordered_map<const void*, uint32_t> g_replHash;  // replacement texture -> the game texture's hash (HashOf)
void Use(Info& i, IDirect3DTexture9* repl) {
    i.repl = repl;
    if (repl) ++g_users[i.hash], g_replHash[repl] = i.hash;
}
void Drop(Info& i) {
    if (!i.repl) return;
    i.repl = nullptr;
    auto u = g_users.find(i.hash);
    if (u == g_users.end() || --u->second > 0) return;
    g_users.erase(u);
    auto l = g_loaded.find(i.hash);
    if (l != g_loaded.end()) {
        if (l->second) g_replHash.erase(l->second), l->second->Release();
        g_loaded.erase(l);  // loaded again if the texture comes back
        g_generated.erase(i.hash);
    }
}

// every root's replacement folder (loose textures\replace, then the mod packs'); the higher root's
// file wins for a hash
void ScanDir(const std::string& dir) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const size_t n = strlen(fd.cFileName);
        if (n < 12) continue;
        const char* ext = fd.cFileName + n - 4;
        if (_stricmp(ext, ".dds") != 0 && _stricmp(ext, ".png") != 0) continue;
        char hex[9];
        std::memcpy(hex, fd.cFileName, 8);
        hex[8] = 0;
        char* end;
        const uint32_t hash = strtoul(hex, &end, 16);
        if (end != hex + 8) continue;
        g_files[hash] = dir + fd.cFileName;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
void ScanReplacements() {
    const std::vector<modroots::Root>& roots = modroots::Roots();
    for (size_t i = roots.size(); i-- > 0;) ScanDir(roots[i].textures);
    LOG("textures: %u replacement file(s) in %u folder(s)", static_cast<unsigned>(g_files.size()), static_cast<unsigned>(roots.size()));
}

// ------------------------------------------------------------------ hooks
HRESULT STDMETHODCALLTYPE LockRect_H(IDirect3DTexture9* t, UINT level, D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags) {
    const HRESULT hr = oLockRect(t, level, lr, rect, flags);
    if (SUCCEEDED(hr) && level == 0 && !rect && lr && !(flags & D3DLOCK_READONLY)) {
        EnterCriticalSection(&g_lock);
        auto it = g_tex.find(t);
        if (it != g_tex.end()) {
            it->second.bits = lr->pBits;
            it->second.pitch = lr->Pitch;
        }
        LeaveCriticalSection(&g_lock);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE UnlockRect_H(IDirect3DTexture9* t, UINT level) {
    if (level == 0) {
        EnterCriticalSection(&g_lock);
        auto it = g_tex.find(t);
        if (it != g_tex.end() && it->second.bits && ++it->second.uploads > 1) {
            // re-filled texture (movie frames, render-to-texture copies): not an asset
            it->second.bits = nullptr;
            Drop(it->second);
            it->second.hash = 0;
        } else if (it != g_tex.end() && it->second.bits) {
            Info& i = it->second;
            UINT rows, rowBytes;
            Layout(i, &rows, &rowBytes);
            uint32_t crc = 0;
            const uint8_t* p = static_cast<const uint8_t*>(i.bits);
            for (UINT y = 0; y < rows; ++y) crc = Crc(crc, p + static_cast<size_t>(y) * i.pitch, rowBytes);
            i.hash = crc;
            ++g_stats[1];
            if (g_dump && !g_dumped[crc]) {
                g_dumped[crc] = true;
                Dump(i);
            }
            // branding.cpp may build a replacement from this very texture (the "Expanded Edition" label)
            IDirect3DTexture9* gen = nullptr;
            if (g_cfg.branding) {
                auto l = g_loaded.find(crc);
                if (l != g_loaded.end() && g_generated.count(crc)) {
                    gen = l->second;
                } else {
                    std::vector<uint8_t> rgba;
                    int ow = 0, oh = 0;
                    if (::branding::OnTexture(crc, p, i.pitch, static_cast<int>(i.w), static_cast<int>(i.h), static_cast<int>(i.fmt), rgba, &ow, &oh)) {
                        gen = UploadRgba(std::move(rgba), ow, oh);
                        g_loaded[crc] = gen;
                        g_generated[crc] = true;
                    }
                }
            }
            i.bits = nullptr;
            Drop(i);
            Use(i, gen ? gen : g_replace ? Replacement(crc) : nullptr);
            i.want = !i.repl && g_background && g_files.count(crc) != 0;
            if (verbose::On())
                verbose::Log("texture", "%08X %ux%u %s%s", crc, i.w, i.h, FmtName(i.fmt),
                             i.repl ? (gen ? "  [generated]" : "  [replaced]") : i.want ? "  [replacement queued]" : g_files.count(crc) ? "  [replacement failed]" : "");
            if (i.repl) ++g_stats[3];
        }
        LeaveCriticalSection(&g_lock);
    }
    return oUnlockRect(t, level);
}

}  // namespace
// the content hash of a game texture (the dump / export / replacement name), 0 if not known (any thread)
uint32_t HashOf(const void* tex) {
    if (!oCreateTexture || !tex) return 0;
    EnterCriticalSection(&g_lock);
    auto it = g_tex.find(static_cast<IDirect3DTexture9*>(const_cast<void*>(tex)));
    uint32_t h = it != g_tex.end() ? it->second.hash : 0;
    if (it == g_tex.end()) {  // a replacement drawn in its place (texture packs): the game texture's hash
        auto r = g_replHash.find(tex);
        if (r != g_replHash.end()) h = r->second;
    }
    LeaveCriticalSection(&g_lock);
    return h;
}
void Counts(int& available, int& replaced) {
    available = static_cast<int>(g_files.size());
    replaced = g_stats[3];
}
namespace {

// the game's last reference to a texture: stop counting it as a user of its replacement
ULONG STDMETHODCALLTYPE Release_H(IDirect3DTexture9* t) {
    const ULONG r = oRelease(t);
    if (r == 0) {
        EnterCriticalSection(&g_lock);
        auto it = g_tex.find(t);
        if (it != g_tex.end()) {
            Drop(it->second);
            g_tex.erase(it);
        }
        LeaveCriticalSection(&g_lock);
    }
    return r;
}

void HookTextureVtable(IDirect3DTexture9* t) {
    if (oLockRect) return;
    if (g_replace) oRelease = reinterpret_cast<Release_t>(patch::VtableSwap(t, 2, reinterpret_cast<void*>(&Release_H)));
    oLockRect = reinterpret_cast<LockRect_t>(patch::VtableSwap(t, 19, reinterpret_cast<void*>(&LockRect_H)));
    oUnlockRect = reinterpret_cast<UnlockRect_t>(patch::VtableSwap(t, 20, reinterpret_cast<void*>(&UnlockRect_H)));
    LOG("textures: texture Lock/Unlock hooked");
}

HRESULT STDMETHODCALLTYPE CreateTexture_H(IDirect3DDevice9* d, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                          IDirect3DTexture9** out, HANDLE* sh) {
    const HRESULT hr = oCreateTexture(d, w, h, levels, usage, fmt, pool, out, sh);
    if (SUCCEEDED(hr) && out && *out && !(usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) && Bpp(fmt)) {
        HookTextureVtable(*out);
        EnterCriticalSection(&g_lock);
        Info& i = g_tex[*out];
        Drop(i);
        i = Info();
        i.w = w;
        i.h = h;
        i.fmt = fmt;
        ++g_stats[0];
        if (g_stats[0] % 500 == 0) LOG("textures: %d created, %d hashed, %d dumped, %d replaced", g_stats[0], g_stats[1], g_stats[2], g_stats[3]);
        if (g_stats[0] <= 8)
            LOG("textures: CreateTexture %ux%u levels %u usage %lX fmt %s pool %d", w, h, levels, static_cast<unsigned long>(usage),
                FmtName(fmt), static_cast<int>(pool));
        LeaveCriticalSection(&g_lock);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE SetTexture_H(IDirect3DDevice9* d, DWORD stage, IDirect3DBaseTexture9* t) {
    if (t && g_replace) {
        EnterCriticalSection(&g_lock);
        auto it = g_tex.find(static_cast<IDirect3DTexture9*>(t));
        if (it != g_tex.end() && it->second.want) {  // its replacement may be ready by now
            if (IDirect3DTexture9* n = TakeReady(it->second.hash)) Use(it->second, n), it->second.want = false;
            else if (g_loaded.count(it->second.hash)) it->second.want = false;  // failed to load
        }
        IDirect3DTexture9* r = it != g_tex.end() ? it->second.repl : nullptr;
        LeaveCriticalSection(&g_lock);
        if (r) t = r;
    }
    return oSetTexture(d, stage, t);
}

HRESULT STDMETHODCALLTYPE UpdateTexture_H(IDirect3DDevice9* d, IDirect3DBaseTexture9* src, IDirect3DBaseTexture9* dst) {
    // system-memory staging copy -> carry the hash/replacement over to the drawn texture
    EnterCriticalSection(&g_lock);
    auto it = g_tex.find(static_cast<IDirect3DTexture9*>(src));
    if (it != g_tex.end()) {
        Info copy = it->second;
        copy.bits = nullptr;
        copy.repl = nullptr;
        Info& d = g_tex[static_cast<IDirect3DTexture9*>(dst)];
        Drop(d);
        d = copy;
        Use(d, it->second.repl);
    }
    LeaveCriticalSection(&g_lock);
    return oUpdateTexture(d, src, dst);
}

}  // namespace

void OnDevice(IDirect3DDevice9* dev) {
    g_dump = g_cfg.texDump;
    g_replace = g_cfg.mods || g_cfg.branding;  // branding draws its textures through the same redirect
    if (oCreateTexture) {
        g_dev = dev;  // a later device: hooks are on the shared vtable already
        return;
    }
    g_dev = dev;
    InitializeCriticalSection(&g_lock);
    CrcInit();
    g_dir = ConfigPath();
    g_dir = g_dir.substr(0, g_dir.find_last_of("\\/") + 1) + "textures\\";
    if (g_dump) {
        CreateDirectoryA(g_dir.c_str(), nullptr);
        CreateDirectoryA((g_dir + "dump").c_str(), nullptr);
    }
    if (g_cfg.mods) ScanReplacements();  // with the other mods ([System] Mods), from every root
    if (!g_dump && g_files.empty() && !g_cfg.branding && !g_cfg.wetHarry && !g_cfg.mudShore && !g_cfg.devFeatures) {  // (and the texture picker)  // (wet.cpp tells Harry's textures by their hash)
        LOG("textures: nothing to dump or replace, not hooked");
        return;
    }
    if (g_cfg.texCache && !g_files.empty()) {
        HANDLE t = CreateThread(nullptr, 0, WarmCache, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    g_background = g_cfg.texBackground && !g_files.empty();
    if (g_background) {
        g_jobEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        HANDLE t = g_jobEvent ? CreateThread(nullptr, 0, LoadWorker, nullptr, 0, nullptr) : nullptr;
        if (t) CloseHandle(t);
        else g_background = false;
    }
    LOG("textures: replacements load %s", g_background ? "in the background" : "with the textures");
    patch::DeviceHook(dev, 23, reinterpret_cast<void*>(&CreateTexture_H), &oCreateTexture);
    patch::DeviceHook(dev, 31, reinterpret_cast<void*>(&UpdateTexture_H), &oUpdateTexture);
    if (g_replace) patch::DeviceHook(dev, 65, reinterpret_cast<void*>(&SetTexture_H), &oSetTexture);
    LOG("textures: hooked (dump %s, replace %s)", g_dump ? "on" : "off", g_replace ? "on" : "off");
}

void LogStats() {
    LOG("textures: %d created, %d hashed, %d dumped, %d replaced", g_stats[0], g_stats[1], g_stats[2], g_stats[3]);
}

}  // namespace textures
