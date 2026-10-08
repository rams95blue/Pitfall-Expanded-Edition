// Texture dumping and replacement (HD texture packs).
//
// The game creates its textures with IDirect3DDevice9::CreateTexture and fills them with
// LockRect/UnlockRect (see docs/engine-notes.md "Textures"). Each texture is identified by a hash
// of its top mip level's contents, so the name does not depend on load order:
//     <crc32 of level 0>_<width>x<height>_<format>.dds         e.g. 1A2B3C4D_256x256_DXT1.dds
//
// [Textures] Dump=1    writes every new texture to textures\dump\ (DDS, level 0 only, the
//                      game's own format) the first time it is uploaded.
// [Textures] Replace=1 loads textures\replace\*.dds / *.png at start-up (the file name must start
//                      with the 8-digit hash; any size, so 4x upscales work) and draws them
//                      instead of the originals (SetTexture is redirected; the game's own texture
//                      object is untouched, so nothing else changes).
//                      PNGs are compressed to DXT1/DXT5 when loaded (stb_dxt; [Textures]
//                      Compress=1), a quarter to an eighth of the memory of 32-bit pixels, and a
//                      replacement is freed when the last game texture using it is released, so
//                      large (AI-upscaled) packs fit in the game's 32-bit address space.
#include <d3d9.h>
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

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
IDirect3DTexture9* Upload(UINT w, UINT h, UINT levels, D3DFORMAT fmt, const uint8_t* data, size_t size) {
    IDirect3DTexture9* tex = nullptr;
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

IDirect3DTexture9* UploadRgba(std::vector<uint8_t> lvl, int w, int h);

IDirect3DTexture9* LoadPng(const std::vector<uint8_t>& f) {
    int w, h, n;
    uint8_t* px = stbi_load_from_memory(f.data(), static_cast<int>(f.size()), &w, &h, &n, 4);
    if (!px) return nullptr;
    std::vector<uint8_t> lvl(px, px + static_cast<size_t>(w) * h * 4);
    stbi_image_free(px);
    return UploadRgba(std::move(lvl), w, h);
}

// RGBA pixels (top level) -> managed texture with a box-filtered mip chain, DXT-compressed when
// [Textures] Compress is on
IDirect3DTexture9* UploadRgba(std::vector<uint8_t> lvl, int w, int h) {
    bool opaque = true;
    for (size_t i = 3; i < lvl.size() && opaque; i += 4) opaque = lvl[i] == 255;
    // DXT needs the top level to be a multiple of 4 in both directions
    const bool dxt = g_cfg.texCompress && w % 4 == 0 && h % 4 == 0;
    const D3DFORMAT fmt = !dxt ? D3DFMT_A8R8G8B8 : opaque ? D3DFMT_DXT1 : D3DFMT_DXT5;
    std::vector<uint8_t> all;
    int lw = w, lh = h;
    UINT levels = 0;
    for (;;) {  // box-filtered mip chain
        Encode(lvl, lw, lh, fmt, all);
        ++levels;
        if (lw == 1 && lh == 1) break;
        const int nw = lw > 1 ? lw / 2 : 1, nh = lh > 1 ? lh / 2 : 1;
        std::vector<uint8_t> next(static_cast<size_t>(nw) * nh * 4);
        for (int y = 0; y < nh; ++y)
            for (int x = 0; x < nw; ++x)
                for (int c = 0; c < 4; ++c) {
                    int s = 0, k = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const int sx = x * 2 + dx, sy = y * 2 + dy;
                            if (sx < lw && sy < lh) s += lvl[(static_cast<size_t>(sy) * lw + sx) * 4 + c], ++k;
                        }
                    next[(static_cast<size_t>(y) * nw + x) * 4 + c] = static_cast<uint8_t>(s / k);
                }
        lvl.swap(next);
        lw = nw, lh = nh;
    }
    return Upload(w, h, levels, fmt, all.data(), all.size());
}

IDirect3DTexture9* Replacement(uint32_t hash) {
    auto it = g_loaded.find(hash);
    if (it != g_loaded.end()) return it->second;
    IDirect3DTexture9* t = nullptr;
    auto f = g_files.find(hash);
    if (f != g_files.end()) {
        const std::vector<uint8_t> data = ReadFile(f->second);
        const bool png = f->second.size() > 4 && _stricmp(f->second.c_str() + f->second.size() - 4, ".png") == 0;
        t = png ? LoadPng(data) : LoadDds(data);
        LOG("textures: %s %s", t ? "loaded" : "could not load", f->second.c_str());
    }
    g_loaded[hash] = t;  // also remembers failures
    return t;
}

// a game texture starts / stops drawing a replacement (lock held)
void Use(Info& i, IDirect3DTexture9* repl) {
    i.repl = repl;
    if (repl) ++g_users[i.hash];
}
void Drop(Info& i) {
    if (!i.repl) return;
    i.repl = nullptr;
    auto u = g_users.find(i.hash);
    if (u == g_users.end() || --u->second > 0) return;
    g_users.erase(u);
    auto l = g_loaded.find(i.hash);
    if (l != g_loaded.end()) {
        if (l->second) l->second->Release();
        g_loaded.erase(l);  // loaded again if the texture comes back
        g_generated.erase(i.hash);
    }
}

void ScanReplacements() {
    WIN32_FIND_DATAA fd;
    const std::string dir = g_dir + "replace\\";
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
    LOG("textures: %u replacement file(s) in %s", static_cast<unsigned>(g_files.size()), dir.c_str());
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
            if (i.repl) ++g_stats[3];
        }
        LeaveCriticalSection(&g_lock);
    }
    return oUnlockRect(t, level);
}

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
    g_replace = g_cfg.texReplace || g_cfg.branding;  // branding draws its textures through the same redirect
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
    if (g_cfg.texReplace) ScanReplacements();
    if (!g_dump && g_files.empty() && !g_cfg.branding) {
        LOG("textures: nothing to dump or replace, not hooked");
        return;
    }
    oCreateTexture = reinterpret_cast<CreateTexture_t>(patch::VtableSwap(dev, 23, reinterpret_cast<void*>(&CreateTexture_H)));
    oUpdateTexture = reinterpret_cast<UpdateTexture_t>(patch::VtableSwap(dev, 31, reinterpret_cast<void*>(&UpdateTexture_H)));
    if (g_replace) oSetTexture = reinterpret_cast<SetTexture_t>(patch::VtableSwap(dev, 65, reinterpret_cast<void*>(&SetTexture_H)));
    LOG("textures: hooked (dump %s, replace %s)", g_dump ? "on" : "off", g_replace ? "on" : "off");
}

void LogStats() {
    LOG("textures: %d created, %d hashed, %d dumped, %d replaced", g_stats[0], g_stats[1], g_stats[2], g_stats[3]);
}

}  // namespace textures
