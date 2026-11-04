// Launcher "Export" tab: dumps the game's assets into Game\export\ in formats other programs open.
//
//   music      data\Dee\<hash>.dee (Bink audio)      -> music\<hash>.wav    (decoded by the game's binkw32)
//   movies     data\Smo\<name>.smo (Bink video)      -> movies\<name>.bik   (VLC / ffmpeg / RAD Video
//                                                       Tools play it) + movies\<name>.wav (its audio)
//   voices     data\Geb\<name>.geb (16-bit WAV)      -> voices\<name>.wav  (only with --only=voices: sounds\ has them)
//   effects    Samples archive (Xbox ADPCM / PCM)    -> sounds\<name>.wav   (named after the Sounds
//                                                       entries that use them, else by hash; sorted
//                                                       into sounds\voice and sounds\effects, see
//                                                       soundkind.h, with sounds\sorting.csv)
//   textures   Textures archive (DXT1 / P8 / 32-bit, -> textures\<name>.png
//              swizzled)
//   models     Models archive                        -> models\<name>.obj   (render meshes, UVs, one
//                                                       group per material; skinned models in bind pose)
//   raw        every archive entry as it is          -> raw\<Section>\<hash>.bin (large)
//
// The archives are read the same way tools/arc/extract.py does: data\index.ind lists, per section,
// the hashes with their offset and size in the section's .arc file.
#include "exporter.h"
#include "soundkind.h"

#include <windows.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/modroots.h"
#include "ports.h"
#include "xmv.h"
#include "inflate.h"
#include "zipread.h"
#include "wiidisc.h"
#include "../ui/menu.h"
#include <shlobj.h>
#include <commdlg.h>

namespace exporter {
namespace {

using Bytes = std::vector<uint8_t>;

std::string g_game;  // trailing backslash
CRITICAL_SECTION g_cs;
bool g_csInit = false;
std::string g_status = "";
volatile LONG g_running = 0;
volatile LONG g_cancel = 0;
bool g_music = true, g_movies = true, g_voices = true, g_sfx = true, g_tex = true, g_models = true, g_raw = false;
bool g_sfxSort = true;  // sound effects into sounds\voice and sounds\effects (soundkind.h)

void Status(const char* fmt, ...) {
    char b[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    EnterCriticalSection(&g_cs);
    g_status = b;
    LeaveCriticalSection(&g_cs);
}

uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint16_t U16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

bool ReadFile(const std::string& path, Bytes& out) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    out.resize(GetFileSize(h, nullptr));
    DWORD got = 0;
    const BOOL ok = out.empty() || ::ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
    CloseHandle(h);
    return ok && got == out.size();
}
bool WriteFile(const std::string& path, const void* data, size_t n) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const BOOL ok = n == 0 || ::WriteFile(h, data, static_cast<DWORD>(n), &put, nullptr);
    CloseHandle(h);
    return ok && put == n;
}
void MakeDir(const std::string& d) { CreateDirectoryA(d.c_str(), nullptr); }
std::string Safe(const std::string& n) {
    std::string s;
    for (char c : n) s.push_back((std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.') ? c : '_');
    return s.empty() ? "unnamed" : s;
}
std::string Hex(uint32_t h) {
    char b[12];
    std::snprintf(b, sizeof(b), "%08x", h);
    return b;
}
std::vector<std::string> List(const std::string& dir, const char* pattern) {
    std::vector<std::string> out;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((dir + pattern).c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return out;
    do
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(fd.cFileName);
    while (FindNextFileA(f, &fd));
    FindClose(f);
    std::sort(out.begin(), out.end());
    return out;
}

bool WriteWav(const std::string& path, const int16_t* pcm, size_t frames, int channels, int rate) {
    const uint32_t dataBytes = static_cast<uint32_t>(frames * channels * 2);
    Bytes b(44 + dataBytes);
    auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&b[o], &v, 4); };
    auto put16 = [&](size_t o, uint16_t v) { std::memcpy(&b[o], &v, 2); };
    std::memcpy(&b[0], "RIFF", 4);
    put32(4, 36 + dataBytes);
    std::memcpy(&b[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);
    put16(22, static_cast<uint16_t>(channels));
    put32(24, static_cast<uint32_t>(rate));
    put32(28, static_cast<uint32_t>(rate * channels * 2));
    put16(32, static_cast<uint16_t>(channels * 2));
    put16(34, 16);
    std::memcpy(&b[36], "data", 4);
    put32(40, dataBytes);
    if (dataBytes) std::memcpy(&b[44], pcm, dataBytes);
    return WriteFile(path, b.data(), b.size());
}

// ---------------------------------------------------------------- archives
struct Entry {
    uint32_t hash, off, size;
};
struct Section {
    std::string name, arc;
    std::vector<Entry> entries;
};
std::vector<Section> g_secs;

const char* ArcStem(const std::string& sec) {
    static const std::map<std::string, const char*> m = {
        {"Levels", "levels"},     {"QuickDatas", "quickdat"}, {"Characters", "characte"}, {"Models", "models"},
        {"Animations", "animatio"}, {"Fonts", "fonts"},      {"Movies", "movies"},       {"ParticleTypes", "particle"},
        {"Shaders", "shaders"},   {"Textures", "textures"},   {"Sounds", "sounds"},       {"Binaries", "binaries"},
        {"Samples", "samples"},   {"AudioStreams", "audiostr"}, {"Scripts", "scripts"},  {"Datasets", "datasets"}};
    auto it = m.find(sec);
    return it == m.end() ? nullptr : it->second;
}

bool LoadIndex(const std::string& data) {
    g_secs.clear();
    Bytes d;
    if (!ReadFile(data + "index.ind", d) || d.size() < 8) return false;
    const uint32_t n = U32(&d[0]);
    if (n > 1000 || 4 + (n + 1) * 4 > d.size()) return false;
    const std::vector<std::string> arcs = List(data, "*.arc");
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        const uint32_t no = U32(&d[4 + i * 4]), to = U32(&d[4 + (i + 1) * 4]);
        if (no >= d.size() || to + 4 > d.size()) break;
        Section s;
        s.name = reinterpret_cast<const char*>(&d[no]);
        const uint32_t cnt = U32(&d[to]);
        if (to + 4 + static_cast<size_t>(cnt) * 12 > d.size()) break;
        for (uint32_t k = 0; k < cnt; ++k)
            s.entries.push_back({U32(&d[to + 4 + k * 4]), U32(&d[to + 4 + cnt * 4 + k * 8]), U32(&d[to + 4 + cnt * 4 + k * 8 + 4])});
        const char* stem = ArcStem(s.name);
        for (const std::string& a : arcs) {
            std::string lo = a;
            for (char& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (stem && lo == std::string(stem) + ".arc") s.arc = data + a;
        }
        g_secs.push_back(s);
    }
    return !g_secs.empty();
}
const Section* Find(const char* name) {
    for (const Section& s : g_secs)
        if (s.name == name) return &s;
    return nullptr;
}
bool ReadEntry(const Section& s, const Entry& e, Bytes& out) {
    if (s.arc.empty()) return false;
    HANDLE h = CreateFileA(s.arc.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    out.resize(e.size);
    LARGE_INTEGER at;
    at.QuadPart = e.off;
    DWORD got = 0;
    const BOOL ok = SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && (e.size == 0 || ::ReadFile(h, out.data(), e.size, &got, nullptr));
    CloseHandle(h);
    return ok && got == e.size;
}

// ---------------------------------------------------------------- Bink audio (the game's binkw32.dll)
struct BinkTrack {
    uint32_t frequency, bits, channels, maxSize;
};
struct Bink {
    HMODULE dll = nullptr;
    void*(__stdcall* open)(const char*, uint32_t) = nullptr;
    void(__stdcall* close)(void*) = nullptr;
    int(__stdcall* doFrame)(void*) = nullptr;
    void(__stdcall* nextFrame)(void*) = nullptr;
    void(__stdcall* setSoundTrack)(uint32_t, uint32_t*) = nullptr;
    BinkTrack*(__stdcall* openTrack)(void*, uint32_t) = nullptr;
    uint32_t(__stdcall* trackData)(BinkTrack*, void*) = nullptr;
    void(__stdcall* closeTrack)(BinkTrack*) = nullptr;
    bool Load(const std::string& gameDir) {
        if (dll) return open != nullptr;
        dll = LoadLibraryA((gameDir + "binkw32.dll").c_str());
        if (!dll) return false;
        open = reinterpret_cast<decltype(open)>(GetProcAddress(dll, "_BinkOpen@8"));
        close = reinterpret_cast<decltype(close)>(GetProcAddress(dll, "_BinkClose@4"));
        doFrame = reinterpret_cast<decltype(doFrame)>(GetProcAddress(dll, "_BinkDoFrame@4"));
        nextFrame = reinterpret_cast<decltype(nextFrame)>(GetProcAddress(dll, "_BinkNextFrame@4"));
        setSoundTrack = reinterpret_cast<decltype(setSoundTrack)>(GetProcAddress(dll, "_BinkSetSoundTrack@8"));
        openTrack = reinterpret_cast<decltype(openTrack)>(GetProcAddress(dll, "_BinkOpenTrack@8"));
        trackData = reinterpret_cast<decltype(trackData)>(GetProcAddress(dll, "_BinkGetTrackData@8"));
        closeTrack = reinterpret_cast<decltype(closeTrack)>(GetProcAddress(dll, "_BinkCloseTrack@4"));
        if (!(open && close && doFrame && nextFrame && openTrack && trackData && closeTrack)) open = nullptr;
        return open != nullptr;
    }
};
Bink g_bink;

// the Bink file's first audio track -> 16-bit WAV
bool BinkToWav(const std::string& in, const std::string& out) {
    if (!g_bink.Load(g_game)) return false;
    if (g_bink.setSoundTrack) g_bink.setSoundTrack(0, nullptr);  // decode only, play nothing
    void* b = g_bink.open(in.c_str(), 0x00004000u | 0x00080000u);  // BINKSNDTRACK | BINKNOSKIP
    if (!b) return false;
    const uint32_t frames = *reinterpret_cast<const uint32_t*>(static_cast<const char*>(b) + 8);
    BinkTrack* t = g_bink.openTrack(b, 0);
    bool ok = false;
    if (t && t->channels >= 1 && t->channels <= 8 && t->bits == 16 && t->maxSize > 0 && t->maxSize < (64u << 20)) {
        std::vector<int16_t> pcm;
        Bytes buf(t->maxSize + 64);
        for (uint32_t f = 0; f < frames && !g_cancel; ++f) {
            g_bink.doFrame(b);
            const uint32_t n = g_bink.trackData(t, buf.data());
            if (n && n <= buf.size()) pcm.insert(pcm.end(), reinterpret_cast<int16_t*>(buf.data()), reinterpret_cast<int16_t*>(buf.data()) + n / 2);
            if (f + 1 < frames) g_bink.nextFrame(b);
        }
        ok = !pcm.empty() && WriteWav(out, pcm.data(), pcm.size() / t->channels, static_cast<int>(t->channels), static_cast<int>(t->frequency));
    }
    if (t) g_bink.closeTrack(t);
    g_bink.close(b);
    return ok;
}

// ---------------------------------------------------------------- samples (Xbox ADPCM / PCM)
const int kSteps[89] = {7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
                        31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
                        130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
                        544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
                        2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
                        9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
const int kIndex[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

// 36 bytes per channel per block: int16 sample, u8 step index, pad, 32 bytes of nibbles (low first,
// 4-byte words alternating between channels); 64 samples per block
std::vector<int16_t> XboxAdpcm(const uint8_t* d, size_t n, int ch) {
    std::vector<int16_t> out;
    const size_t block = 36 * static_cast<size_t>(ch);
    std::vector<std::vector<int16_t>> c(static_cast<size_t>(ch));
    for (size_t b = 0; b + block <= n; b += block) {
        const uint8_t* blk = d + b;
        for (int k = 0; k < ch; ++k) {
            int p = static_cast<int16_t>(U16(blk + k * 4));
            int idx = std::min<int>(blk[k * 4 + 2], 88);
            std::vector<int16_t>& o = c[static_cast<size_t>(k)];
            o.push_back(static_cast<int16_t>(p));
            int got = 0;
            for (size_t w = 4 * static_cast<size_t>(ch) + 4 * static_cast<size_t>(k); w < block && got < 63; w += 4 * static_cast<size_t>(ch))
                for (int byte = 0; byte < 4 && got < 63; ++byte)
                    for (int half = 0; half < 2 && got < 63; ++half) {
                        const int nib = half ? blk[w + byte] >> 4 : blk[w + byte] & 0xF;
                        const int step = kSteps[idx];
                        int diff = step >> 3;
                        if (nib & 1) diff += step >> 2;
                        if (nib & 2) diff += step >> 1;
                        if (nib & 4) diff += step;
                        p = nib & 8 ? p - diff : p + diff;
                        p = std::max(-32768, std::min(32767, p));
                        idx = std::max(0, std::min(88, idx + kIndex[nib & 7]));
                        o.push_back(static_cast<int16_t>(p));
                        ++got;
                    }
        }
    }
    const size_t frames = c.empty() ? 0 : c[0].size();
    for (size_t i = 0; i < frames; ++i)
        for (int k = 0; k < ch; ++k) out.push_back(i < c[static_cast<size_t>(k)].size() ? c[static_cast<size_t>(k)][i] : 0);
    return out;
}
// .smp: u32 data size, u32 ?, WAVEFORMATEX at 8, the data at the end
// a sample (.smp) decoded to 16-bit PCM
bool DecodeSample(const Bytes& raw, std::vector<int16_t>& pcm, int& ch, int& rate) {
    if (raw.size() < 24) return false;
    const uint32_t size = U32(&raw[0]);
    const uint16_t tag = U16(&raw[8]);
    ch = U16(&raw[10]);
    rate = static_cast<int>(U32(&raw[12]));
    if (!size || size > raw.size() || ch < 1 || ch > 8 || rate < 1000 || rate > 192000) return false;
    const uint8_t* data = raw.data() + raw.size() - size;
    if (tag == 0x69) pcm = XboxAdpcm(data, size, ch);
    else if (tag == 1) pcm.assign(reinterpret_cast<const int16_t*>(data), reinterpret_cast<const int16_t*>(data) + size / 2);
    else return false;
    return true;
}

// ---------------------------------------------------------------- textures -> PNG
IWICImagingFactory* g_wic = nullptr;
bool WritePng(const std::string& path, const std::vector<uint32_t>& bgra, UINT w, UINT h) {
    if (!g_wic) return false;
    IWICStream* s = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    std::wstring wp(path.begin(), path.end());
    bool ok = SUCCEEDED(g_wic->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(wp.c_str(), GENERIC_WRITE));
    ok = ok && SUCCEEDED(g_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(s, WICBitmapEncoderNoCache));
    ok = ok && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(w, h));
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&fmt)) && fmt == GUID_WICPixelFormat32bppBGRA;
    ok = ok && SUCCEEDED(fr->WritePixels(h, w * 4, w * h * 4, reinterpret_cast<BYTE*>(const_cast<uint32_t*>(bgra.data()))));
    ok = ok && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (s) s->Release();
    if (!ok) DeleteFileA(path.c_str());
    return ok;
}
// source pixel index of each pixel (row by row) of a Morton-ordered (Xbox swizzled) image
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
uint32_t Crc32(uint32_t crc, const uint8_t* p, size_t n) {
    static uint32_t tab[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
        init = true;
    }
    crc = ~crc;
    while (n--) crc = tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

// `contentCrc`: the hash textures.cpp gives the texture once the game has uploaded it (CRC32 of
// level 0 as uploaded), so an exported PNG named <CRC>_<name>.png works as a replacement as it is
bool DecodeTexture(const Bytes& d, std::string& name, std::vector<uint32_t>& px, UINT& w, UINT& h, uint32_t* contentCrc) {
    if (d.size() < 32 || std::memcmp(d.data(), "TXFL", 4) != 0) return false;
    size_t e = 4;
    while (e < d.size() && d[e]) ++e;
    if (e + 21 > d.size()) return false;
    name.assign(reinterpret_cast<const char*>(&d[4]), e - 4);
    const uint8_t fmt = d[e + 1];
    w = U16(&d[e + 3]);
    h = U16(&d[e + 5]);
    const size_t p = e + 1 + 20;
    if (!w || !h || w > 4096 || h > 4096) return false;
    px.assign(static_cast<size_t>(w) * h, 0);
    if (fmt == 0x8E) {  // DXT1
        const UINT bw = (w + 3) / 4, bh = (h + 3) / 4;
        if (p + static_cast<size_t>(bw) * bh * 8 > d.size()) return false;
        *contentCrc = Crc32(0, &d[p], static_cast<size_t>(bw) * bh * 8);
        for (UINT by = 0; by < bh; ++by)
            for (UINT bx = 0; bx < bw; ++bx) {
                const uint8_t* b = &d[p + (static_cast<size_t>(by) * bw + bx) * 8];
                const uint16_t c0 = U16(b), c1 = U16(b + 2);
                uint32_t pal[4] = {Rgb565(c0), Rgb565(c1), 0, 0};
                if (c0 > c1) pal[2] = Mix(pal[0], pal[1], 2, 1, 3), pal[3] = Mix(pal[0], pal[1], 1, 2, 3);
                else pal[2] = Mix(pal[0], pal[1], 1, 1, 2), pal[3] = 0;
                const uint32_t bits = U32(b + 4);
                for (int i = 0; i < 16; ++i) {
                    const UINT x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x < w && y < h) px[static_cast<size_t>(y) * w + x] = pal[(bits >> (i * 2)) & 3];
                }
            }
        return true;
    }
    if (fmt == 0x90) {  // DXT3: 4-bit explicit alpha, then a 4-colour DXT1 block
        const UINT bw = (w + 3) / 4, bh = (h + 3) / 4;
        if (p + static_cast<size_t>(bw) * bh * 16 > d.size()) return false;
        *contentCrc = Crc32(0, &d[p], static_cast<size_t>(bw) * bh * 16);
        for (UINT by = 0; by < bh; ++by)
            for (UINT bx = 0; bx < bw; ++bx) {
                const uint8_t* b = &d[p + (static_cast<size_t>(by) * bw + bx) * 16];
                const uint16_t c0 = U16(b + 8), c1 = U16(b + 10);
                const uint32_t pal[4] = {Rgb565(c0), Rgb565(c1), Mix(Rgb565(c0), Rgb565(c1), 2, 1, 3), Mix(Rgb565(c0), Rgb565(c1), 1, 2, 3)};
                const uint32_t bits = U32(b + 12);
                for (int i = 0; i < 16; ++i) {
                    const UINT x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    const uint32_t a4 = (b[i / 2] >> ((i & 1) * 4)) & 0xF;
                    if (x < w && y < h) px[static_cast<size_t>(y) * w + x] = (pal[(bits >> (i * 2)) & 3] & 0xFFFFFFu) | (a4 * 17) << 24;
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
        *contentCrc = Crc32(0, reinterpret_cast<const uint8_t*>(px.data()), px.size() * 4);
        return true;
    }
    if (fmt == 0x8C) {  // 32-bit BGRA, swizzled
        if (p + static_cast<size_t>(w) * h * 4 > d.size()) return false;
        const std::vector<uint32_t> m = Morton(w, h);
        for (size_t i = 0; i < px.size(); ++i) px[i] = U32(&d[p + static_cast<size_t>(m[i]) * 4]);
        *contentCrc = Crc32(0, reinterpret_cast<const uint8_t*>(px.data()), px.size() * 4);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- models -> OBJ
bool ModelToObj(const Bytes& d, const std::string& dir, std::string& nameOut) {
    struct R {
        const Bytes& d;
        size_t p = 0;
        bool ok = true;
        bool Need(size_t n) {
            if (p + n > d.size()) ok = false;
            return ok;
        }
        uint32_t u32() { return Need(4) ? (p += 4, U32(&d[p - 4])) : 0; }
        uint8_t u8() { return Need(1) ? d[p++] : 0; }
    } r{d};
    r.p = 6;
    std::string name;
    while (r.p < d.size() && d[r.p]) name.push_back(static_cast<char>(d[r.p++]));
    ++r.p;
    r.u8();
    r.u32();  // scale
    const uint32_t ng = r.u32();
    if (!r.ok || ng > 4096) return false;
    std::string obj = "# " + name + " (Pitfall: The Lost Expedition model, exported by ptlefix)\n";
    size_t vbase = 1;
    char line[160];
    int prims = 0;
    for (uint32_t g = 0; g < ng && r.ok; ++g) {
        r.u32();  // node
        const uint32_t np = r.u32();
        if (np > 4096) return false;
        for (uint32_t pi = 0; pi < np && r.ok; ++pi) {
            const uint32_t shader = r.u32(), flags = r.u32();
            r.u32();  // batches
            const bool comp = flags & 0x10;
            bool skinned = false;
            std::snprintf(line, sizeof(line), "g group%u_prim%u\nusemtl shader_%08x\n", g, pi, shader);
            obj += line;
            ++prims;
            for (;;) {
                const uint8_t op = r.u8();
                if (!r.ok) return false;
                if (op == 6) break;
                if (op == 1) {
                    r.Need(3);
                    r.p += 3;
                    continue;
                }
                if (op == 2 || op == 4) {
                    skinned = true;
                    continue;
                }
                if (op == 3 || op == 5) {
                    skinned = false;
                    continue;
                }
                if (op != 0) return false;
                const uint32_t n = r.u32();
                if (n > 1000000 || !r.Need(static_cast<size_t>(n) * (comp ? 8 : 16))) return false;
                std::vector<float> pos(static_cast<size_t>(n) * 3), uv(static_cast<size_t>(n) * 2, 0.0f);
                for (uint32_t i = 0; i < n; ++i) {
                    if (comp) {
                        for (int k = 0; k < 3; ++k) pos[i * 3 + k] = static_cast<int16_t>(U16(&d[r.p + i * 8 + k * 2]));
                    } else {
                        for (int k = 0; k < 3; ++k) std::memcpy(&pos[i * 3 + k], &d[r.p + i * 16 + k * 4], 4);
                    }
                }
                r.p += static_cast<size_t>(n) * (comp ? 8 : 16);
                if (flags & 2) {
                    if (!r.Need(static_cast<size_t>(n) * (comp ? 4 : 8))) return false;
                    for (uint32_t i = 0; i < n; ++i) {
                        if (comp) {
                            uv[i * 2] = static_cast<int16_t>(U16(&d[r.p + i * 4])) / 4096.0f;
                            uv[i * 2 + 1] = static_cast<int16_t>(U16(&d[r.p + i * 4 + 2])) / 4096.0f;
                        } else {
                            std::memcpy(&uv[i * 2], &d[r.p + i * 8], 8);
                        }
                    }
                    r.p += static_cast<size_t>(n) * (comp ? 4 : 8);
                }
                if (flags & 4) r.Need(static_cast<size_t>(n) * 4), r.p += static_cast<size_t>(n) * 4;
                if (flags & 8) r.Need(static_cast<size_t>(n) * 4), r.p += static_cast<size_t>(n) * 4;
                if (skinned) r.Need(static_cast<size_t>(n) * 4), r.p += static_cast<size_t>(n) * 4;
                std::vector<uint32_t> idx;
                if ((flags & 0x20) && !(flags & 0x10000000)) {
                    const uint32_t ni = r.u32();
                    if (ni > 4000000 || !r.Need(static_cast<size_t>(ni) * 2)) return false;
                    for (uint32_t i = 0; i < ni; ++i) idx.push_back(U16(&d[r.p + i * 2]));
                    r.p += static_cast<size_t>(ni) * 2;
                } else {
                    for (uint32_t i = 0; i < n; ++i) idx.push_back(i);
                }
                if (!r.ok) return false;
                for (uint32_t i = 0; i < n; ++i) {
                    std::snprintf(line, sizeof(line), "v %g %g %g\nvt %g %g\n", pos[i * 3], pos[i * 3 + 2], -pos[i * 3 + 1], uv[i * 2], 1.0f - uv[i * 2 + 1]);
                    obj += line;
                }
                for (size_t i = 0; i + 2 < idx.size(); ++i) {  // strip -> triangles (degenerates dropped)
                    uint32_t a = idx[i], b = idx[i + 1], c = idx[i + 2];
                    if (a == b || b == c || a == c || a >= n || b >= n || c >= n) continue;
                    if (i & 1) std::swap(a, b);
                    const size_t A = vbase + a, B = vbase + b, C = vbase + c;
                    std::snprintf(line, sizeof(line), "f %zu/%zu %zu/%zu %zu/%zu\n", A, A, B, B, C, C);
                    obj += line;
                }
                vbase += n;
            }
        }
    }
    if (!r.ok || !prims) return false;
    nameOut = name;
    return WriteFile(dir + Safe(name.empty() ? std::string("model") : name) + ".obj", obj.data(), obj.size());
}

// ---------------------------------------------------------------- the export
// file names of the samples (in Samples-section order): after the Sounds entry that uses them,
// "_<hash>" added when a name repeats, else the hash. The export and the import both use these.
std::vector<std::pair<uint32_t, std::string>> SampleNames() {
    std::vector<std::pair<uint32_t, std::string>> out;
    const Section* smp = Find("Samples");
    const Section* snd = Find("Sounds");
    if (!smp) return out;
    std::map<uint32_t, std::string> names;
    if (snd) {
        std::map<uint32_t, bool> isSample;
        for (const Entry& e : smp->entries) isSample[e.hash] = true;
        Bytes b;
        for (const Entry& e : snd->entries) {
            if (!ReadEntry(*snd, e, b) || b.size() < 8) continue;
            std::string n;
            for (size_t i = 6; i < b.size() && b[i]; ++i) n.push_back(static_cast<char>(b[i]));
            for (size_t i = 0; i + 4 <= b.size(); ++i) {
                const uint32_t v = U32(&b[i]);
                if (isSample.count(v) && !names.count(v)) names[v] = n;
            }
        }
    }
    std::map<std::string, int> used;
    for (const Entry& e : smp->entries) {
        auto it = names.find(e.hash);
        std::string n = it != names.end() ? Safe(it->second) : Hex(e.hash);
        if (used[n]++) n += "_" + Hex(e.hash);
        out.push_back({e.hash, n});
    }
    return out;
}

std::string Lower(std::string s);

// Sample i as 16-bit PCM: the PC port's own copy (Data\Geb\<hash>.geb) when there is one (what the
// game plays, with no ADPCM step), else the Xbox ADPCM sample decoded.
bool SamplePcm(const std::string& data, const Section& smp, size_t i, std::vector<int16_t>& pcm, int& ch, int& rate) {
    const Entry& e = smp.entries[i];
    Bytes g;
    if (ReadFile(data + "Geb\\" + Hex(e.hash) + ".geb", g) && g.size() > 44 && !std::memcmp(&g[0], "RIFF", 4)) {
        int gch = 0, grate = 0, bits = 0;
        const uint8_t* pd = nullptr;
        size_t plen = 0;
        for (size_t p = 12; p + 8 <= g.size();) {
            const uint32_t len = U32(&g[p + 4]);
            const size_t body = p + 8, avail = std::min<size_t>(len, g.size() - body);
            if (!std::memcmp(&g[p], "fmt ", 4) && avail >= 16 && U16(&g[body]) == 1)
                gch = U16(&g[body + 2]), grate = static_cast<int>(U32(&g[body + 4])), bits = U16(&g[body + 14]);
            else if (!std::memcmp(&g[p], "data", 4))
                pd = &g[body], plen = avail;
            p = body + len + (len & 1);
        }
        if (pd && bits == 16 && gch >= 1 && gch <= 2 && grate >= 1000) {
            pcm.resize(plen / 2);
            std::memcpy(pcm.data(), pd, pcm.size() * 2);
            ch = gch, rate = grate;
            return true;
        }
    }
    Bytes b;
    return ReadEntry(smp, e, b) && DecodeSample(b, pcm, ch, rate);
}

// Samples whose sound is the very same (the same PCM, channels and rate) under different hashes: the
// game ships many twice, e.g. a cutscene's copy of a voice line ("cine_78_harry_238f" and
// "78_harry_238f"), or one effect used under two names. -> for each sample index, the index of the
// first sample with that sound (itself when it is the first).
std::vector<size_t> SameSound(const std::string& data, const Section& smp) {
    std::vector<size_t> first(smp.entries.size());
    std::map<std::pair<uint64_t, size_t>, size_t> seen;  // (FNV-1a of the sound, length) -> index
    std::vector<int16_t> pcm;
    for (size_t i = 0; i < smp.entries.size() && !g_cancel; ++i) {
        first[i] = i;
        int ch = 0, rate = 0;
        if (!SamplePcm(data, smp, i, pcm, ch, rate) || pcm.empty()) continue;
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](const void* p, size_t n) {
            const uint8_t* b = static_cast<const uint8_t*>(p);
            for (size_t k = 0; k < n; ++k) h = (h ^ b[k]) * 1099511628211ull;
        };
        mix(&ch, sizeof(ch)), mix(&rate, sizeof(rate)), mix(pcm.data(), pcm.size() * 2);
        const auto key = std::make_pair(h, pcm.size());
        auto it = seen.find(key);
        if (it == seen.end()) seen[key] = i;
        else first[i] = it->second;
    }
    return first;
}

DWORD WINAPI Worker(void*) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, reinterpret_cast<void**>(&g_wic));
    const std::string data = g_game + "data\\", out = g_game + "export\\";
    MakeDir(out);
    int done[7] = {};
    const bool index = LoadIndex(data);
    // music
    if (g_music && !g_cancel) {
        MakeDir(out + "music");
        const auto files = List(data + "Dee\\", "*.dee");
        for (size_t i = 0; i < files.size() && !g_cancel; ++i) {
            Status("Music %u / %u: %s", static_cast<unsigned>(i + 1), static_cast<unsigned>(files.size()), files[i].c_str());
            const std::string stem = files[i].substr(0, files[i].find_last_of('.'));
            if (BinkToWav(data + "Dee\\" + files[i], out + "music\\" + stem + ".wav")) ++done[0];
            else CopyFileA((data + "Dee\\" + files[i]).c_str(), (out + "music\\" + stem + ".bik").c_str(), FALSE);
        }
    }
    // story movies
    if (g_movies && !g_cancel) {
        MakeDir(out + "movies");
        const auto files = List(data + "Smo\\", "*.smo");
        for (size_t i = 0; i < files.size() && !g_cancel; ++i) {
            Status("Movies %u / %u: %s", static_cast<unsigned>(i + 1), static_cast<unsigned>(files.size()), files[i].c_str());
            const std::string stem = files[i].substr(0, files[i].find_last_of('.'));
            CopyFileA((data + "Smo\\" + files[i]).c_str(), (out + "movies\\" + stem + ".bik").c_str(), FALSE);
            BinkToWav(data + "Smo\\" + files[i], out + "movies\\" + stem + ".wav");
            ++done[1];
        }
    }
    // voices: up to 0.30 a separate folder of the Data\Geb files. Those are the PC port's 16-bit PCM
    // copies of every sample, effects and voices alike, under the samples' hashes: the same sounds as
    // sounds\, which now takes them from there (see below), so this is only for "--only=voices".
    if (g_voices && !g_sfx && !g_cancel) {
        MakeDir(out + "voices");
        const auto files = List(data + "Geb\\", "*.geb");
        for (size_t i = 0; i < files.size() && !g_cancel; ++i) {
            if (i % 50 == 0) Status("Voices %u / %u", static_cast<unsigned>(i + 1), static_cast<unsigned>(files.size()));
            const std::string stem = files[i].substr(0, files[i].find_last_of('.'));
            if (CopyFileA((data + "Geb\\" + files[i]).c_str(), (out + "voices\\" + stem + ".wav").c_str(), FALSE)) ++done[2];
        }
    }
    // sound effects: named after the Sounds entries that use them
    if (g_sfx && index && !g_cancel) {
        MakeDir(out + "sounds");
        Status("Sound effects: reading names");
        const std::vector<std::pair<uint32_t, std::string>> names = SampleNames();
        const Section* smp = Find("Samples");
        Bytes b;
        std::vector<int16_t> pcm;
        // sorted: voice lines and character sounds apart from the rest, for a speech model
        std::string csv = "file,kind,why,voiced,pitch_hz\r\n";
        if (g_sfxSort) MakeDir(out + "sounds\\voice"), MakeDir(out + "sounds\\effects");
        int voices = 0;
        // every sound once: the samples that are the same sound as another are not written again
        // (sounds\duplicates.csv lists them; the import gives them the upscale of the one written)
        Status("Sound effects: finding the samples that are the same sound");
        const std::vector<size_t> same = smp ? SameSound(data, *smp) : std::vector<size_t>();
        std::string dupCsv = "duplicate,same_sound_as\r\n";
        for (size_t i = 0; i < same.size(); ++i)
            if (same[i] != i)
                dupCsv += names[i].second + "__" + Hex(smp->entries[i].hash) + "," + names[same[i]].second + "__" + Hex(smp->entries[same[i]].hash) + "\r\n";
        WriteFile(out + "sounds\\duplicates.csv", dupCsv.data(), dupCsv.size());
        // the voices\ folder of exports up to 0.30: the same sounds again (every sample, voices and
        // effects alike, named by hash); removed when it holds nothing but those
        {
            const auto old = List(out + "voices\\", "*.*");
            bool ours = !old.empty();
            for (const std::string& f : old) {
                const std::string l = Lower(f);
                ours = ours && l.size() == 12 && l.compare(8, 4, ".wav") == 0 && l.find_first_not_of("0123456789abcdef") == 8;
            }
            if (ours) {
                for (const std::string& f : old) DeleteFileA((out + "voices\\" + f).c_str());
                RemoveDirectoryA((out + "voices").c_str());
            }
        }
        for (size_t i = 0; smp && i < smp->entries.size() && !g_cancel; ++i) {
            const Entry& e = smp->entries[i];
            if (i % 50 == 0) Status("Sound effects %u / %u", static_cast<unsigned>(i + 1), static_cast<unsigned>(smp->entries.size()));
            int ch = 0, rate = 0;
            if (i < same.size() && same[i] != i) continue;  // the same sound as an earlier sample (duplicates.csv)
            if (!SamplePcm(data, *smp, i, pcm, ch, rate)) continue;
            std::string dir = out + "sounds\\";
            if (g_sfxSort) {
                const soundkind::Voicing v = soundkind::Measure(pcm.data(), pcm.size() / ch, ch, rate);
                const soundkind::Result k = soundkind::Classify(names[i].second, v);
                dir += k.voice ? "voice\\" : "effects\\";
                voices += k.voice;
                char line[96];
                std::snprintf(line, sizeof(line), ",%.2f,%.0f\r\n", v.voiced, v.f0);
                csv += names[i].second + "__" + Hex(e.hash) + (k.voice ? ",voice," : ",effect,") + k.why + line;
            }
            // the sample's hash always in the name: the import goes by it, whatever the name says
            std::string fname = names[i].second;
            if (Lower(fname).find(Hex(e.hash)) == std::string::npos) fname += "__" + Hex(e.hash);
            if (WriteWav(dir + fname + ".wav", pcm.data(), pcm.size() / ch, ch, rate)) ++done[3];
        }
        if (g_sfxSort) {
            WriteFile(out + "sounds\\sorting.csv", csv.data(), csv.size());
            Status("Sound effects: %d voice, %d effects", voices, done[3] - voices);
        }
    }
    // textures
    if (g_tex && index && !g_cancel && g_wic) {
        MakeDir(out + "textures");
        if (const Section* s = Find("Textures")) {
            Bytes b;
            std::map<std::string, int> used;
            for (size_t i = 0; i < s->entries.size() && !g_cancel; ++i) {
                if (i % 25 == 0) Status("Textures %u / %u", static_cast<unsigned>(i + 1), static_cast<unsigned>(s->entries.size()));
                std::string name;
                std::vector<uint32_t> px;
                UINT w = 0, h = 0;
                uint32_t crc = 0;
                if (!ReadEntry(*s, s->entries[i], b) || !DecodeTexture(b, name, px, w, h, &crc)) continue;
                char pre[12];
                std::snprintf(pre, sizeof(pre), "%08X_", crc);
                std::string n = pre + Safe(name);
                if (used[n]++) n += "_" + Hex(s->entries[i].hash);
                if (WritePng(out + "textures\\" + n + ".png", px, w, h)) ++done[4];
            }
        }
    }
    // models
    if (g_models && index && !g_cancel) {
        MakeDir(out + "models");
        if (const Section* s = Find("Models")) {
            Bytes b;
            for (size_t i = 0; i < s->entries.size() && !g_cancel; ++i) {
                if (i % 25 == 0) Status("Models %u / %u", static_cast<unsigned>(i + 1), static_cast<unsigned>(s->entries.size()));
                std::string n;
                if (ReadEntry(*s, s->entries[i], b) && ModelToObj(b, out + "models\\", n)) ++done[5];
            }
        }
    }
    // everything else as it is
    if (g_raw && index && !g_cancel) {
        MakeDir(out + "raw");
        Bytes b;
        for (const Section& s : g_secs) {
            MakeDir(out + "raw\\" + s.name);
            for (size_t i = 0; i < s.entries.size() && !g_cancel; ++i) {
                if (i % 50 == 0) Status("Raw %s %u / %u", s.name.c_str(), static_cast<unsigned>(i + 1), static_cast<unsigned>(s.entries.size()));
                if (ReadEntry(s, s.entries[i], b) && WriteFile(out + "raw\\" + s.name + "\\" + Hex(s.entries[i].hash) + ".bin", b.data(), b.size()))
                    ++done[6];
            }
        }
    }
    if (g_wic) g_wic->Release(), g_wic = nullptr;
    if (SUCCEEDED(co)) CoUninitialize();
    Status("%s: %d music, %d movies, %d voices, %d sound effects, %d textures, %d models, %d raw files in Game\\export%s",
           g_cancel ? "Stopped" : "Done", done[0], done[1], done[2], done[3], done[4], done[5], done[6],
           index ? "" : " (data\\index.ind not readable: archives skipped)");
    InterlockedExchange(&g_running, 0);
    return 0;
}

// ================================================================ import
// Puts replacement files where ptlefix looks for them, recognising them by the names the export
// gave the originals (tools that add a suffix, e.g. "<name>_AudioSR_48k.wav" or "<crc>_<name>_x4.png",
// are fine: the longest export name the file name starts with wins):
//   textures   <crc>_*.png / .dds                  -> textures\replace\        ([Textures] Replace on)
//   music      <dee name>*.wav/.flac/.mp3/...       -> mods\music\<name>.<ext>   (played as it is)
//   movies     <smo name>*.mp4/.mkv/.bik/...        -> mods\movies\<name>.<ext>
//              <smo name>*.wav/.flac/...            -> mods\movies\<name>.<ext> (the soundtrack alone)
//   voices     <geb name>*.wav                      -> mods\data\Geb\<name>.geb  (16-bit PCM WAV)
//   sounds     <sample name>*.wav                   -> mods\sounds\<hash>.wav (16-bit, its own rate; the mixer plays it)
//   raw        raw\<Section>\<hash>.bin             -> mods\res\<Section>\<hash>.bin
// Folder names (music, movies, voices, sounds, textures) settle a file's kind when present.
// Every file written is listed in mods\imported.txt so "Remove imported files" can take them out.
char g_importDir[MAX_PATH] = "";
bool g_keepRates = false;
std::string g_importPack;  // "" = the loose folders

struct Pcm {
    int rate = 0, ch = 0;
    std::vector<float> s;  // interleaved, -1..1
    size_t Frames() const { return ch ? s.size() / static_cast<size_t>(ch) : 0; }
};

// RIFF WAVE: PCM 8/16/24/32-bit, float 32/64, WAVE_FORMAT_EXTENSIBLE of those
bool ReadWav(const Bytes& b, Pcm& out) {
    if (b.size() < 12 || std::memcmp(&b[0], "RIFF", 4) || std::memcmp(&b[8], "WAVE", 4)) return false;
    uint16_t tag = 0, ch = 0, bits = 0, align = 0;
    uint32_t rate = 0;
    const uint8_t* data = nullptr;
    size_t dataLen = 0;
    for (size_t p = 12; p + 8 <= b.size();) {
        const uint32_t len = U32(&b[p + 4]);
        const size_t body = p + 8, avail = std::min<size_t>(len, b.size() - body);
        if (!std::memcmp(&b[p], "fmt ", 4) && avail >= 16) {
            tag = U16(&b[body]);
            ch = U16(&b[body + 2]);
            rate = U32(&b[body + 4]);
            align = U16(&b[body + 12]);
            bits = U16(&b[body + 14]);
            if (tag == 0xFFFE && avail >= 26) tag = U16(&b[body + 24]);  // SubFormat's first word
        } else if (!std::memcmp(&b[p], "data", 4)) {
            data = &b[body];
            dataLen = avail;
        }
        p = body + len + (len & 1);
    }
    if (!data || !ch || ch > 8 || rate < 1000 || !align) return false;
    const int bytes = bits / 8;
    if (!(tag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) && !(tag == 3 && (bits == 32 || bits == 64))) return false;
    const size_t frames = dataLen / align;
    out.rate = static_cast<int>(rate);
    out.ch = ch;
    out.s.resize(frames * ch);
    for (size_t f = 0; f < frames; ++f)
        for (int c = 0; c < ch; ++c) {
            const uint8_t* q = data + f * align + static_cast<size_t>(c) * bytes;
            float v = 0;
            if (tag == 3 && bits == 32) std::memcpy(&v, q, 4);
            else if (tag == 3) {
                double d;
                std::memcpy(&d, q, 8);
                v = static_cast<float>(d);
            } else if (bits == 8) v = (q[0] - 128) / 128.0f;
            else if (bits == 16) v = static_cast<int16_t>(U16(q)) / 32768.0f;
            else if (bits == 24) v = static_cast<float>(static_cast<int32_t>((q[0] << 8) | (q[1] << 16) | (static_cast<uint32_t>(q[2]) << 24)) / 2147483648.0);
            else v = static_cast<float>(static_cast<int32_t>(U32(q)) / 2147483648.0);
            out.s[f * ch + c] = v;
        }
    return true;
}

// to `ch` channels (average down, copy up)
void Remix(Pcm& p, int ch) {
    if (p.ch == ch || !ch) return;
    const size_t n = p.Frames();
    std::vector<float> o(n * ch);
    for (size_t f = 0; f < n; ++f) {
        if (ch < p.ch) {
            for (int c = 0; c < ch; ++c) {
                float a = 0;
                int k = 0;
                for (int i = c; i < p.ch; i += ch) a += p.s[f * p.ch + i], ++k;
                o[f * ch + c] = a / k;
            }
        } else {
            for (int c = 0; c < ch; ++c) o[f * ch + c] = p.s[f * p.ch + (c % p.ch)];
        }
    }
    p.s.swap(o);
    p.ch = ch;
}

// windowed-sinc resampling (Blackman, 32 taps each side, cut-off at the lower Nyquist)
void Resample(Pcm& p, int rate) {
    if (p.rate == rate || rate < 1000) return;
    const double ratio = static_cast<double>(rate) / p.rate, cut = std::min(1.0, ratio);
    const size_t in = p.Frames(), n = static_cast<size_t>(in * ratio);
    const int taps = 32;
    const double kPi = 3.14159265358979323846;
    std::vector<float> o(n * p.ch);
    for (size_t f = 0; f < n; ++f) {
        const double x = f / ratio;
        const long c0 = static_cast<long>(std::floor(x));
        for (int c = 0; c < p.ch; ++c) {
            double acc = 0, wsum = 0;
            for (long i = c0 - taps + 1; i <= c0 + taps; ++i) {
                if (i < 0 || i >= static_cast<long>(in)) continue;
                const double t = (x - i) * cut;
                const double sinc = std::fabs(t) < 1e-9 ? 1.0 : std::sin(kPi * t) / (kPi * t);
                const double w = 0.42 + 0.5 * std::cos(kPi * (x - i) / taps) + 0.08 * std::cos(2 * kPi * (x - i) / taps);
                acc += p.s[static_cast<size_t>(i) * p.ch + c] * sinc * w;
                wsum += sinc * w;
            }
            o[f * p.ch + c] = static_cast<float>(wsum != 0 ? acc / wsum : 0);
        }
    }
    p.s.swap(o);
    p.rate = rate;
}

int16_t To16(float v) {
    const float x = std::max(-1.0f, std::min(1.0f, v)) * 32767.0f;
    return static_cast<int16_t>(std::lround(x));
}

// Xbox ADPCM (IMA, 36-byte blocks per channel: s16 first sample, u8 step index, u8 0, then 63
// samples as nibbles; channels' 4-byte words interleaved), the exact inverse of XboxAdpcm above
Bytes EncodeXboxAdpcm(const Pcm& p) {
    const int ch = p.ch;
    const size_t frames = p.Frames(), blocks = (frames + 63) / 64;
    Bytes out(blocks * 36 * ch, 0);
    std::vector<int> idx(ch, 0);
    for (size_t b = 0; b < blocks; ++b) {
        uint8_t* blk = &out[b * 36 * ch];
        for (int k = 0; k < ch; ++k) {
            auto at = [&](size_t i) -> int {
                const size_t f = b * 64 + i;
                return f < frames ? To16(p.s[f * ch + k]) : 0;
            };
            int pred = at(0);
            const int16_t first = static_cast<int16_t>(pred);
            std::memcpy(blk + k * 4, &first, 2);
            blk[k * 4 + 2] = static_cast<uint8_t>(idx[k]);
            blk[k * 4 + 3] = 0;
            for (int i = 1; i < 64; ++i) {
                const int x = at(static_cast<size_t>(i));
                // the nibble whose reconstruction comes closest, looking one sample ahead (a
                // greedy choice can leave the step size badly placed for the next one)
                const int x2 = at(static_cast<size_t>(std::min(i + 1, 63)));
                auto recon = [](int pr, int ix, int nb, int& npr, int& nix) {
                    const int step = kSteps[ix];
                    int d = step >> 3;
                    if (nb & 1) d += step >> 2;
                    if (nb & 2) d += step >> 1;
                    if (nb & 4) d += step;
                    npr = std::max(-32768, std::min(32767, nb & 8 ? pr - d : pr + d));
                    nix = std::max(0, std::min(88, ix + kIndex[nb & 7]));
                };
                int nib = 0;
                long long best = -1;
                for (int c = 0; c < 16; ++c) {
                    int p1, i1;
                    recon(pred, idx[k], c, p1, i1);
                    long long e = static_cast<long long>(x - p1) * (x - p1), e2 = -1;
                    for (int c2 = 0; c2 < 16 && i < 63; ++c2) {
                        int p2, i2;
                        recon(p1, i1, c2, p2, i2);
                        const long long q = static_cast<long long>(x2 - p2) * (x2 - p2);
                        if (e2 < 0 || q < e2) e2 = q;
                    }
                    if (e2 > 0) e += e2;
                    if (best < 0 || e < best) best = e, nib = c;
                }
                recon(pred, idx[k], nib, pred, idx[k]);
                // nibble i-1 of this channel: word (i-1)/8, byte ((i-1)%8)/2, high half if odd
                const int n = i - 1;
                uint8_t& byte = blk[4 * ch + ((n / 8) * ch + k) * 4 + (n % 8) / 2];
                byte |= static_cast<uint8_t>(n & 1 ? nib << 4 : nib);
            }
        }
    }
    return out;
}

// a new .smp: the original's 29-byte header with the new size, rate and channel count
[[maybe_unused]] bool BuildSample(const Bytes& orig, const Pcm& p, Bytes& out) {
    if (orig.size() < 29 || U16(&orig[8]) != 0x69) return false;
    const Bytes data = EncodeXboxAdpcm(p);
    out.assign(orig.begin(), orig.begin() + 29);
    auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&out[o], &v, 4); };
    auto put16 = [&](size_t o, uint16_t v) { std::memcpy(&out[o], &v, 2); };
    put32(0, static_cast<uint32_t>(data.size()));
    put32(4, static_cast<uint32_t>(p.rate));
    put16(10, static_cast<uint16_t>(p.ch));
    put32(12, static_cast<uint32_t>(p.rate));
    put32(16, static_cast<uint32_t>(p.rate / 64 * 36 * p.ch));
    put16(20, static_cast<uint16_t>(36 * p.ch));
    out.insert(out.end(), data.begin(), data.end());
    return true;
}

// a WAV's format: rate, channels (bits 16)
bool WavFormat(const Bytes& b, int& rate, int& ch) {
    if (b.size() < 44 || std::memcmp(&b[0], "RIFF", 4)) return false;
    for (size_t q = 12; q + 24 <= b.size();) {
        const uint32_t len = U32(&b[q + 4]);
        if (!std::memcmp(&b[q], "fmt ", 4)) {
            ch = U16(&b[q + 10]);
            rate = static_cast<int>(U32(&b[q + 12]));
            return ch > 0;
        }
        q += 8 + len + (len & 1);
    }
    return false;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
// longest key `stem` starts with, ending at a separator (or the end); empty if none
template <class M>
typename M::const_iterator Longest(const M& m, const std::string& stem) {
    for (size_t n = stem.size(); n > 0; --n) {
        if (n < stem.size() && std::string("_- .()[]").find(stem[n]) == std::string::npos) continue;
        auto it = m.find(stem.substr(0, n));
        if (it != m.end()) return it;
    }
    return m.end();
}

void Walk(const std::string& dir, const std::string& rel, std::vector<std::string>& out) {
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((dir + rel + "*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        const std::string n = fd.cFileName;
        if (n == "." || n == "..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) Walk(dir, rel + n + "\\", out);
        else out.push_back(rel + n);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

bool HasExt(const std::string& e, std::initializer_list<const char*> l) {
    for (const char* x : l)
        if (e == x) return true;
    return false;
}

// ---------------------------------------------------------------- Wii music
// Pitfall: The Big Adventure (Wii, 2008) carries the same 68 music tracks under the same hashes and
// lengths as the PC's Data\Dee files, but at 48 kHz with the treble the PC's Bink encodes cut at
// ~15 kHz (checked against the Xbox prototype's own 48 kHz encodes: the 16-20 kHz content matches,
// so it is the recordings', not codec noise). audiostr.arc (big-endian index.ind, section
// AudioStreams) holds per track two mono GameCube DSP-ADPCM streams, right then left, each a 0x60
// header {u32 samples, u32 nibbles, u32 rate, ..., s16 coefs[16] at 0x1C} plus 8-byte frames
// (predictor/scale byte, 14 nibbles), the second at the next 32-byte boundary.
uint32_t BE32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
bool DspChannel(const uint8_t* h, size_t avail, std::vector<int16_t>& out, uint32_t& rate, size_t& used) {
    if (avail < 0x60) return false;
    const uint32_t n = BE32(h);
    rate = BE32(h + 8);
    if (!n || rate < 8000 || rate > 96000) return false;
    const size_t frames = (n + 13) / 14, bytes = frames * 8;
    if (0x60 + bytes > avail) return false;
    int16_t c[16];
    for (int i = 0; i < 16; ++i) c[i] = static_cast<int16_t>((h[0x1C + 2 * i] << 8) | h[0x1D + 2 * i]);
    out.resize(n);
    int h1 = 0, h2 = 0;
    size_t o = 0;
    const uint8_t* d = h + 0x60;
    for (size_t f = 0; f < frames && o < n; ++f, d += 8) {
        const int ps = d[0], c1 = c[(ps >> 4) * 2 & 15], c2 = c[((ps >> 4) * 2 + 1) & 15], sc = 1 << (ps & 15);
        for (int k = 0; k < 14 && o < n; ++k) {
            int nib = k & 1 ? d[1 + k / 2] & 15 : d[1 + k / 2] >> 4;
            if (nib >= 8) nib -= 16;
            int v = (((nib * sc) << 11) + 1024 + c1 * h1 + c2 * h2) >> 11;
            v = std::max(-32768, std::min(32767, v));
            out[o++] = static_cast<int16_t>(v);
            h2 = h1, h1 = v;
        }
    }
    used = (0x60 + bytes + 31) & ~static_cast<size_t>(31);
    return true;
}
// the Wii version's index.ind and a reader of its audiostr.arc -> music WAVs; returns tracks written
using ArcReader = std::function<bool(uint64_t off, uint32_t size, uint8_t* out)>;
int WiiMusic(const Bytes& ind, const ArcReader& readArc, const std::string& outDir, const std::function<void(const std::string&)>& wrote) {
    if (ind.size() < 8) return 0;
    const uint32_t n = BE32(&ind[0]);
    if (n > 256 || 4 + 4 * (n + 1) > ind.size()) return 0;
    int done = 0;
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        const uint32_t no = BE32(&ind[4 + 4 * i]), to = BE32(&ind[4 + 4 * (i + 1)]);
        if (no >= ind.size() || to + 4 > ind.size() || std::strcmp(reinterpret_cast<const char*>(&ind[no]), "AudioStreams") != 0) continue;
        const uint32_t cnt = BE32(&ind[to]);
        if (to + 4 + 12ull * cnt > ind.size()) break;
        MakeDir(outDir);
        for (uint32_t k = 0; k < cnt && !g_cancel; ++k) {
            const uint32_t hash = BE32(&ind[to + 4 + 4 * k]), off = BE32(&ind[to + 4 + 4 * cnt + 8 * k]), size = BE32(&ind[to + 8 + 4 * cnt + 8 * k]);
            Status("Wii music %u / %u: %08x", static_cast<unsigned>(k + 1), static_cast<unsigned>(cnt), hash);
            Bytes b(size);
            if (!readArc(off, size, b.data())) continue;
            std::vector<int16_t> c0, c1;
            uint32_t r0 = 0, r1 = 0;
            size_t u0 = 0, u1 = 0;
            if (!DspChannel(b.data(), b.size(), c0, r0, u0)) continue;
            const bool stereo = u0 + 12 <= b.size() && std::memcmp(b.data(), b.data() + u0, 12) == 0 &&
                                DspChannel(b.data() + u0, b.size() - u0, c1, r1, u1) && c1.size() == c0.size();
            std::vector<int16_t> pcm;
            if (stereo) {
                pcm.resize(c0.size() * 2);
                for (size_t j = 0; j < c0.size(); ++j) pcm[j * 2] = c1[j], pcm[j * 2 + 1] = c0[j];  // stored right, left
            } else {
                pcm = c0;
            }
            char name[16];
            std::snprintf(name, sizeof(name), "%08x.wav", hash);
            if (WriteWav(outDir + name, pcm.data(), stereo ? c0.size() : pcm.size(), stereo ? 2 : 1, static_cast<int>(r0))) {
                ++done;
                wrote(name);
            }
        }
    }
    return done;
}
// an extracted Wii disc (Dolphin's Extract Entire Disc): its files folder
int WiiMusicFolder(const std::string& dir, const std::string& outDir, const std::function<void(const std::string&)>& wrote) {
    Bytes ind;
    if (!ReadFile(dir + "index.ind", ind)) return 0;
    HANDLE arc = CreateFileA((dir + "audiostr.arc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (arc == INVALID_HANDLE_VALUE) return 0;
    const int k = WiiMusic(
        ind,
        [&](uint64_t off, uint32_t size, uint8_t* out) {
            LARGE_INTEGER at;
            at.QuadPart = static_cast<LONGLONG>(off);
            DWORD got = 0;
            return SetFilePointerEx(arc, at, nullptr, FILE_BEGIN) && ::ReadFile(arc, out, size, &got, nullptr) && got == size;
        },
        outDir, wrote);
    CloseHandle(arc);
    return k;
}
// the Wii disc image itself (RVZ, as Dolphin keeps it): no extraction needed
int WiiMusicImage(const std::string& path, const std::string& outDir, const std::function<void(const std::string&)>& wrote, std::string& err) {
    wiidisc::Disc disc;
    if (!disc.Open(path, "audiostr.arc", &err)) return 0;
    if (disc.GameId().compare(0, 3, "RPF") != 0) {
        err = "not Pitfall: The Big Adventure (" + disc.GameId() + ")";
        return 0;
    }
    uint64_t io = 0, ao = 0;
    uint32_t is = 0, as = 0;
    if (!disc.FindFile("index.ind", io, is) || !disc.FindFile("audiostr.arc", ao, as)) {
        err = "index.ind/audiostr.arc missing";
        return 0;
    }
    Bytes ind(is);
    if (!disc.Read(io, is, ind.data())) {
        err = "can't read index.ind";
        return 0;
    }
    Status("Wii disc %s: reading the music", disc.GameId().c_str());
    return WiiMusic(
        ind, [&](uint64_t off, uint32_t size, uint8_t* out) { return off + size <= as && disc.Read(ao + off, size, out); }, outDir, wrote);
}

// ---------------------------------------------------------------- the other versions' fixes and textures
// (ports.cpp): the Wii's fixed scripts and larger textures, the Xbox prototype's larger textures, as
// res\Scripts and res\Textures replacements
bool PcIndex(ports::Index& idx) {
    Bytes ind;
    return ReadFile(g_game + "data\\index.ind", ind) && idx.Load(ind, false);
}
ports::FileReader FolderReader(const std::string& dir) {
    return [dir](const char* file, uint64_t off, uint32_t size, uint8_t* out) {
        HANDLE h = CreateFileA((dir + file).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER at;
        at.QuadPart = static_cast<LONGLONG>(off);
        DWORD got = 0;
        const bool ok = SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && ::ReadFile(h, out, size, &got, nullptr) && got == size;
        CloseHandle(h);
        return ok;
    };
}
// `resRel`: Game-relative res folder ending '\'
ports::Result PortsImport(const Bytes& ind, bool wii, const ports::FileReader& rd, const std::string& resRel, const std::function<void(const std::string&)>& wrote) {
    ports::Index other, pc;
    if (!other.Load(ind, wii) || !PcIndex(pc)) return {};
    for (size_t i = resRel.find('\\'); i != std::string::npos; i = resRel.find('\\', i + 1)) MakeDir(g_game + resRel.substr(0, i));
    ports::Result r = ports::Import(other, rd, wii, pc, FolderReader(g_game + "data\\"), g_game + resRel, [&](const std::string& rel) { wrote(resRel + rel); },
                                    [](const char* s) { Status("%s", s); });
    // the prototype's "Pitfall Harry" title: kept aside, used when [System] TitleScreen=1. The
    // title is a movie loop (the PC's Data\Smo\004.smo; the prototype's Movies 4F0C862C, an XMV),
    // after the intro reel (003.smo; the prototype's 82922BAC, the same reel ending on its logo);
    // the still texture is shown once the title loop is left
    Bytes title;
    if (!wii && ports::XboxTitle(other, rd, title)) {
        MakeDir(g_game + "mods"), MakeDir(g_game + "mods\\ports");
        if (WriteFile(g_game + "mods\\ports\\7EE0F10B_xbox.bin", title.data(), title.size())) r.title = true, wrote("mods\\ports\\7EE0F10B_xbox.bin");
    }
    // the Wii version's title still, converted to the PC's layout: kept aside too, used when
    // [System] TitleScreen=3
    if (wii) {
        const auto* e = other.Find("Textures", 0x7EE0F10B);
        const auto* pe = pc.Find("Textures", 0x7EE0F10B);
        Bytes a, b, out;
        const ports::FileReader rpc = FolderReader(g_game + "data\\");
        if (e && pe && e->second && pe->second) {
            a.resize(e->second), b.resize(pe->second);
            if (rd("textures.arc", e->first, e->second, a.data()) && rpc("textures.arc", pe->first, pe->second, b.data()) && ports::WiiTextureToPc(a, b, out)) {
                MakeDir(g_game + "mods"), MakeDir(g_game + "mods\\ports");
                if (WriteFile(g_game + "mods\\ports\\7EE0F10B_wii.bin", out.data(), out.size())) r.title = true, wrote("mods\\ports\\7EE0F10B_wii.bin");
            }
        }
    }
    static const struct {
        uint32_t hash;
        const char* file;
        const char* what;
    } kMovies[] = {{0x4F0C862C, "title_xbox.avi", "the title movie"}, {0x82922BAC, "intro_xbox.avi", "the intro reel"}};
    for (const auto& mv : kMovies) {
        const auto* m = wii ? nullptr : other.Find("Movies", mv.hash);
        if (!m) continue;
        Status("Xbox prototype: %s...", mv.what);
        Bytes x(m->second), avi;
        std::string err;
        if (m->second && rd("movies.arc", m->first, m->second, x.data()) && xmv::ToAvi(x, avi, &err, XboxAdpcm)) {
            MakeDir(g_game + "mods"), MakeDir(g_game + "mods\\ports");
            const std::string rel = std::string("mods\\ports\\") + mv.file;
            if (WriteFile(g_game + rel, avi.data(), avi.size())) r.titleMovie = true, wrote(rel);
        }
    }
    DeleteFileA((g_game + "mods\\ports\\003_xbox.avi").c_str());  // 0.25.4 named the title loop after the wrong movie
    return r;
}
ports::Result PortsFromImage(const std::string& path, const std::string& resRel, const std::function<void(const std::string&)>& wrote) {
    wiidisc::Disc disc;
    std::string err;
    uint64_t io = 0;
    uint32_t is = 0;
    if (!disc.Open(path, "textures.arc", &err) || disc.GameId().compare(0, 3, "RPF") != 0 || !disc.FindFile("index.ind", io, is)) return {};
    Bytes ind(is);
    if (!disc.Read(io, is, ind.data())) return {};
    return PortsImport(ind, true, [&](const char* file, uint64_t off, uint32_t size, uint8_t* out) {
        uint64_t fo = 0;
        uint32_t fs = 0;
        return disc.FindFile(file, fo, fs) && off + size <= fs && disc.Read(fo + off, size, out);
    }, resRel, wrote);
}
std::string PortsText(const ports::Result& r) {
    std::string s;
    if (r.scripts) s += std::to_string(r.scripts) + " fixed script(s)";
    if (r.textures) s += (s.empty() ? "" : ", ") + std::to_string(r.textures) + " larger texture(s)";
    if (r.title || r.titleMovie) s += (s.empty() ? "" : ", ") + std::string("the beta title screen (F1 > System to use it)");
    return s;
}

DWORD WINAPI ImportWorker(void*) {
    std::string src = g_importDir;
    while (!src.empty() && (src.back() == '\\' || src.back() == '/')) src.pop_back();
    // a single file dropped (a .zip mod, a WAV...): its folder, with only that file
    const DWORD srcAttr = GetFileAttributesA(src.c_str());
    std::string single;
    if (srcAttr != INVALID_FILE_ATTRIBUTES && !(srcAttr & FILE_ATTRIBUTE_DIRECTORY)) {
        const size_t sl = src.find_last_of("\\/");
        single = src.substr(sl + 1);
        src = src.substr(0, sl);
    }
    src += "\\";
    // where it came from, for F1 > Mods (mods\origins.txt): the folder or file dropped
    std::string label;
    {
        const std::string nm = single.empty() ? src.substr(0, src.size() - 1) : single;
        const size_t sl = nm.find_last_of("\\/");
        label = "imported from " + (sl == std::string::npos ? nm : nm.substr(sl + 1));
    }
    const std::string data = g_game + "data\\", mods = g_game + "mods\\";
    // where the files go (relative to Game\): the loose folders, or a mod pack's
    const std::string pack = g_importPack;
    const std::string tgt = pack.empty() ? "mods\\" : "mods\\packs\\" + pack + "\\";
    const std::string texRel = pack.empty() ? "textures\\replace\\" : tgt + "textures\\";
    auto makeDirs = [&](const std::string& rel) {  // every folder of a relative path ending in '\\'
        for (size_t i = rel.find('\\'); i != std::string::npos; i = rel.find('\\', i + 1)) MakeDir(g_game + rel.substr(0, i));
    };
    std::vector<std::string> files;
    if (single.empty()) Walk(src, "", files);
    else files.push_back(single);
    std::vector<std::string> bases(files.size(), src);
    // .zip files (a downloaded mod as it is): unpacked into Game\mods\_import\ and imported like a folder
    // (the Xbox prototype's zip, with default.xbe in it, has its own button)
    const std::string unzipRoot = g_game + "mods\\_import\\";
    int zips = 0;
    for (size_t i = 0, count = files.size(); i < count && !g_cancel; ++i) {
        const std::string lf = Lower(files[i]);
        if (lf.size() < 4 || lf.compare(lf.size() - 4, 4, ".zip") != 0) continue;
        if (zipread::Has(bases[i] + files[i], "default.xbe")) continue;
        std::string stem = files[i].substr(files[i].find_last_of('\\') == std::string::npos ? 0 : files[i].find_last_of('\\') + 1);
        stem = stem.substr(0, stem.size() - 4);
        Status("Import: unpacking %s...", files[i].c_str());
        MakeDir(g_game + "mods");
        MakeDir(unzipRoot);
        std::string err;
        if (zipread::ExtractAll(bases[i] + files[i], unzipRoot + stem + "\\", &err) <= 0) continue;
        std::vector<std::string> sub;
        Walk(unzipRoot + stem + "\\", "", sub);
        for (const std::string& f : sub) files.push_back(stem + "\\" + f), bases.push_back(unzipRoot);
        ++zips;
    }
    Status("Import: %u file(s) found, reading the game's names...", static_cast<unsigned>(files.size()));
    // what the export named things
    std::map<std::string, std::string> music, movies, voices;  // lower stem -> stem
    for (const std::string& f : List(data + "Dee\\", "*.dee")) music[Lower(f.substr(0, f.find_last_of('.')))] = f.substr(0, f.find_last_of('.'));
    for (const std::string& f : List(data + "Smo\\", "*.smo")) movies[Lower(f.substr(0, f.find_last_of('.')))] = f.substr(0, f.find_last_of('.'));
    for (const std::string& f : List(data + "Geb\\", "*.geb")) voices[Lower(f.substr(0, f.find_last_of('.')))] = f.substr(0, f.find_last_of('.'));
    std::map<std::string, size_t> sounds;  // lower name -> index in Samples
    const bool index = LoadIndex(data);
    const Section* smp = index ? Find("Samples") : nullptr;
    std::vector<std::pair<uint32_t, std::string>> sampleNames;
    std::vector<size_t> same;  // SameSound, made when the first sound effect comes
    if (smp) {
        sampleNames = SampleNames();
        for (size_t i = 0; i < sampleNames.size(); ++i) {
            sounds[Lower(sampleNames[i].second)] = i;
            sounds.insert({Lower(Hex(sampleNames[i].first)), i});
        }
    }
    bool wiiMusic = false;
    std::string manifest;
    Bytes old;
    if (ReadFile(mods + "imported.txt", old)) manifest.assign(old.begin(), old.end());
    // what went where (mods\import.log) and where it came from (mods\origins.txt, F1 > Mods)
    std::string report, curLabel = label, curSrc;
    std::map<std::string, std::string> origins;  // lower game-relative path -> its line
    {
        Bytes o;
        if (ReadFile(mods + "origins.txt", o)) {
            const std::string t(o.begin(), o.end());
            for (size_t i = 0; i < t.size();) {
                size_t e = t.find('\n', i);
                if (e == std::string::npos) e = t.size();
                std::string line = t.substr(i, e - i);
                i = e + 1;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const size_t tab = line.find('\t');
                if (tab != std::string::npos) origins[Lower(line.substr(0, tab))] = line;
            }
        }
    }
    auto wrote = [&](const std::string& rel) {
        if (manifest.find(rel + "\r\n") == std::string::npos) manifest += rel + "\r\n";
        origins[Lower(rel)] = rel + "\t" + curLabel;
        report += "  " + rel + (curSrc.empty() ? "" : "  <-  " + curSrc) + "\r\n";
    };
    int n[6] = {}, skipped = 0, other = 0;
    std::string firstSkip;
    auto skip = [&](const std::string& f, const char* why) {
        if (!skipped++) firstSkip = f + " (" + why + ")";
        report += "  skipped " + f + ": " + why + "\r\n";
    };
    // the Wii disc image (RVZ): its music, read straight from the image
    std::string wiiErr;
    curLabel = "Wii version";
    ports::Result ported;
    for (size_t fi = 0; fi < files.size(); ++fi) {
        const std::string& f = files[fi];
        const std::string& base = bases[fi];
        const std::string lf = Lower(f);
        if (lf.size() < 4 || lf.compare(lf.size() - 4, 4, ".rvz") != 0) continue;
        makeDirs(tgt + "music\\");
        const int k = WiiMusicImage(base + f, g_game + tgt + "music\\", [&](const std::string& name) { wrote(tgt + "music\\" + name); }, wiiErr);
        n[1] += k;
        if (k) wiiMusic = true, ported = PortsFromImage(base + f, tgt + "res\\", wrote);
        else skip(f, wiiErr.c_str());
    }
    // a Wii disc's files (Dolphin: right-click > Extract Entire Disc): its music first
    for (size_t fi = 0; fi < files.size(); ++fi) {
        const std::string& f = files[fi];
        const std::string& base = bases[fi];
        const std::string lf = Lower(f);
        if (lf.size() < 12 || lf.compare(lf.size() - 12, 12, "audiostr.arc") != 0) continue;
        const std::string d = f.substr(0, f.size() - 12);
        if (GetFileAttributesA((base + d + "index.ind").c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        Bytes head;
        HANDLE h = CreateFileA((base + d + "index.ind").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        uint8_t four[4] = {};
        DWORD got = 0;
        if (h != INVALID_HANDLE_VALUE) ::ReadFile(h, four, 4, &got, nullptr), CloseHandle(h);
        if (got != 4 || BE32(four) > 256) continue;  // little-endian: the PC's or the Xbox's own
        makeDirs(tgt + "music\\");
        const int k = WiiMusicFolder(base + d, g_game + tgt + "music\\", [&](const std::string& name) { wrote(tgt + "music\\" + name); });
        n[1] += k;
        if (k) {
            wiiMusic = true;
            Bytes ind;
            if (ReadFile(base + d + "index.ind", ind)) ported = PortsImport(ind, true, FolderReader(base + d), tgt + "res\\", wrote);
        }
    }
    // the Xbox prototype's files (default.xbe beside a little-endian index.ind): its larger textures
    bool xbox = false;
    curLabel = "Xbox prototype";
    for (size_t fi = 0; fi < files.size(); ++fi) {
        const std::string& f = files[fi];
        const std::string& base = bases[fi];
        const std::string lf = Lower(f);
        if (lf.size() < 11 || lf.compare(lf.size() - 11, 11, "default.xbe") != 0) continue;
        const std::string d = f.substr(0, f.size() - 11);
        Bytes ind;
        if (!ReadFile(base + d + "index.ind", ind) || ind.size() < 4 || U32(&ind[0]) > 256) continue;
        const ports::Result r = PortsImport(ind, false, FolderReader(base + d), tgt + "res\\", wrote);
        ported.textures += r.textures;
        xbox = true;
    }
    for (size_t i = 0; i < files.size() && !g_cancel; ++i) {
        const std::string& rel = files[i];
        const std::string& base = bases[i];
        curSrc = rel;
        curLabel = base == unzipRoot ? "imported from " + rel.substr(0, rel.find('\\')) + ".zip" : label;
        if (i % 20 == 0) Status("Import %u / %u: %s", static_cast<unsigned>(i + 1), static_cast<unsigned>(files.size()), rel.c_str());
        const std::string low = Lower(rel);
        const size_t slash = low.find_last_of('\\'), dot = low.find_last_of('.');
        const std::string file = slash == std::string::npos ? low : low.substr(slash + 1);
        const std::string ext = dot == std::string::npos || (slash != std::string::npos && dot < slash) ? "" : low.substr(dot);
        const std::string stem = file.substr(0, file.size() - ext.size());
        const std::string dirs = "\\" + (slash == std::string::npos ? "" : low.substr(0, slash + 1));
        auto in = [&](const char* d) { return dirs.find(std::string("\\") + d + "\\") != std::string::npos; };
        if (ext == ".zip") continue;  // unpacked above (or the Xbox prototype's)
        if (ext == ".rvz" || (HasExt(ext, {".arc", ".ind", ".tpl", ".bnr", ".dol", ".bin", ".img", ".brsar", ".csv", ".txt", ".bmp"}) && wiiMusic) ||
            (HasExt(ext, {".arc", ".ind", ".xbe", ".xwb", ".xsb", ".bin", ".txt"}) && xbox))
            continue;  // a Wii disc or the Xbox prototype's files (done above) and the rest of their files
        const bool image = HasExt(ext, {".png", ".dds"});
        const bool audio = HasExt(ext, {".wav", ".flac", ".mp3", ".m4a", ".aac", ".wma", ".ogg", ".opus"});
        const bool video = HasExt(ext, {".mp4", ".m4v", ".mov", ".wmv", ".avi", ".webm", ".mkv", ".bik"});
        // textures: <crc>_... or <crc>
        if (image && !in("music") && !in("sounds") && !in("voices") && !in("movies")) {
            char* end = nullptr;
            const std::string hex = stem.substr(0, 8);
            strtoul(hex.c_str(), &end, 16);
            if (stem.size() >= 8 && end == hex.c_str() + 8 && (stem.size() == 8 || stem[8] == '_')) {
                makeDirs(texRel);
                // one file per texture: an earlier import of the same texture under another name goes
                for (const std::string& o : List(g_game + texRel, (hex + "*").c_str()))
                    if (Lower(o) != file && manifest.find(texRel + o + "\r\n") != std::string::npos)
                        DeleteFileA((g_game + texRel + o).c_str());
                const std::string dst = texRel + rel.substr(slash == std::string::npos ? 0 : slash + 1);
                if (CopyFileA((base + rel).c_str(), (g_game + dst).c_str(), FALSE)) ++n[0], wrote(dst);
                continue;
            }
            skip(rel, "image without the texture's 8-digit hash in front");
            continue;
        }
        // raw resources: raw\<Section>\<hash>.bin
        if (ext == ".bin" && slash != std::string::npos) {
            const std::string parent = rel.substr(0, slash);
            const std::string sec = parent.substr(parent.find_last_of('\\') + 1);
            if (ArcStem(sec)) {  // <hash>.bin, or <name>.bin (the game hashes the name)
                makeDirs(tgt + "res\\" + sec + "\\");
                const std::string dst = tgt + "res\\" + sec + "\\" + rel.substr(slash + 1);
                if (CopyFileA((base + rel).c_str(), (g_game + dst).c_str(), FALSE)) ++n[5], wrote(dst);
                continue;
            }
        }
        const bool anyKind = !in("music") && !in("movies") && !in("voices") && !in("sounds");
        // music: played as it is (any rate, 16/24-bit, float)
        if (audio && (in("music") || anyKind)) {
            auto it = Longest(music, stem);
            if (it != music.end()) {
                makeDirs(tgt + "music\\");
                const std::string dst = tgt + "music\\" + it->second + ext;
                if (CopyFileA((base + rel).c_str(), (g_game + dst).c_str(), FALSE)) ++n[1], wrote(dst);
                continue;
            }
        }
        if (audio && in("music")) {
            skip(rel, "not one of the music tracks (the names of Game\\data\\Dee, e.g. 486ad460)");
            continue;
        }
        if (in("movies") || (anyKind && Longest(movies, stem) != movies.end() && (video || audio))) {
            auto it = Longest(movies, stem);
            if (it != movies.end() && (video || audio)) {
                // a video replaces the picture (and its sound, unless a soundtrack is there too); an
                // audio file is the movie's soundtrack, played over whatever shows the picture
                makeDirs(tgt + "movies\\");
                const std::string dst = tgt + "movies\\" + it->second + ext;
                if (CopyFileA((base + rel).c_str(), (g_game + dst).c_str(), FALSE)) ++n[2], wrote(dst);
            } else {
                skip(rel, "not one of the movies");
            }
            continue;
        }
        // a mod folder's own layout, taken as it is: data\Geb\<voice>.geb (16-bit WAV voices),
        // data\*.arc + index.ind (an archive overlay from tools/arc/modpack.py), ports\ (the Xbox / Wii
        // intro and title), plugins\*.dll
        if (ext == ".geb") {
            auto it = voices.find(stem);
            if (it == voices.end()) {
                skip(rel, "not one of the voices");
                continue;
            }
            makeDirs(tgt + "data\\Geb\\");
            const std::string dst = tgt + "data\\Geb\\" + it->second + ".geb";
            if (CopyFileA((base + rel).c_str(), (g_game + dst).c_str(), FALSE)) ++n[3], wrote(dst);
            continue;
        }
        const std::string name = rel.substr(slash == std::string::npos ? 0 : slash + 1);
        if (HasExt(ext, {".arc", ".ind"}) && in("data")) {
            WIN32_FILE_ATTRIBUTE_DATA a = {}, g = {};
            if (GetFileAttributesExA((base + rel).c_str(), GetFileExInfoStandard, &a) &&
                GetFileAttributesExA((data + name).c_str(), GetFileExInfoStandard, &g) && a.nFileSizeLow == g.nFileSizeLow && a.nFileSizeHigh == g.nFileSizeHigh) {
                skip(rel, "the same size as the game's own file (a copy of the original data, not a mod)");
                continue;
            }
            makeDirs(tgt + "data\\");
            const std::string dst = tgt + "data\\" + name;
            if (CopyFileA((base + rel).c_str(), (g_game + dst).c_str(), FALSE)) ++other, wrote(dst);
            continue;
        }
        if (in("ports") && (video || ext == ".bin")) {
            makeDirs("mods\\ports\\");
            const std::string dst = "mods\\ports\\" + name;
            if (CopyFileA((base + rel).c_str(), (g_game + dst).c_str(), FALSE)) ++other, wrote(dst);
            continue;
        }
        if (ext == ".dll" && in("plugins")) {
            makeDirs("mods\\plugins\\");
            const std::string dst = "mods\\plugins\\" + name;
            if (CopyFileA((base + rel).c_str(), (g_game + dst).c_str(), FALSE)) ++other, wrote(dst);
            continue;
        }
        if (HasExt(ext, {".txt", ".md", ".ini", ".url", ".nfo", ".jpg", ".log", ".csv"})) continue;  // readme and the like
        if (ext != ".wav") {
            if (audio) skip(rel, "sound effects and voices are taken as WAV");
            else skip(rel, "not a kind of file the import knows");
            continue;
        }
        Bytes wav;
        Pcm pcm;
        if (!ReadFile(base + rel, wav) || !ReadWav(wav, pcm)) {
            skip(rel, "WAV not readable (PCM 8/16/24/32-bit or float expected)");
            continue;
        }
        // voices: 16-bit PCM WAV, the original's channel count
        if (in("voices") || (anyKind && Longest(voices, stem) != voices.end())) {
            auto it = Longest(voices, stem);
            Bytes orig;
            int rate = 0, ch = 0;
            if (it == voices.end() || !ReadFile(data + "Geb\\" + it->second + ".geb", orig) || !WavFormat(orig, rate, ch)) {
                skip(rel, "not one of the voices");
                continue;
            }
            Remix(pcm, ch);
            std::vector<int16_t> s16;
            auto to16 = [&] {
                s16.resize(pcm.s.size());
                for (size_t k = 0; k < s16.size(); ++k) s16[k] = To16(pcm.s[k]);
            };
            // The game loads a .geb into a buffer made with the original's rate and length, so a .geb
            // at another rate plays at the wrong pitch and cut short. At its own rate (the upscale
            // kept whole) the file goes to sounds\<HASH>.wav, which ptlefix's mixer plays in place of
            // the sample at any rate (the .geb names are the samples' hashes); with "game's own rates"
            // it is resampled to the original's and goes to data\Geb as before.
            if (!g_keepRates && pcm.rate != rate) {
                to16();
                std::string hx = it->second;
                for (char& c : hx) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                makeDirs(tgt + "sounds\\");
                const std::string dst = tgt + "sounds\\" + hx + ".wav";
                if (!WriteWav(g_game + dst, s16.data(), pcm.Frames(), pcm.ch, pcm.rate)) continue;
                ++n[3], wrote(dst);
                // an earlier import of this voice as a .geb at the new rate (up to 0.28) played wrong
                const std::string old = tgt + "data\\Geb\\" + it->second + ".geb";
                const size_t at = manifest.find(old + "\r\n");
                if (at != std::string::npos && DeleteFileA((g_game + old).c_str())) manifest.erase(at, old.size() + 2);
                continue;
            }
            if (g_keepRates) Resample(pcm, rate);
            to16();
            makeDirs(tgt + "data\\Geb\\");
            const std::string dst = tgt + "data\\Geb\\" + it->second + ".geb";
            if (WriteWav(g_game + dst, s16.data(), pcm.Frames(), pcm.ch, pcm.rate)) ++n[3], wrote(dst);
            continue;
        }
        // sound effects: a 16-bit WAV at the file's own rate, the original's channel count (3D sounds
        // stay mono), named by the sample's hash; ptlefix's mixer plays it in place of the game's ADPCM
        // copy (hisound.cpp), so nothing is lost to re-encoding and the engine's memory is untouched
        auto it = sounds.cend();
        {  // the export's "<name>__<hash>": the hash decides
            const size_t at = stem.rfind("__");
            if (at != std::string::npos && stem.size() - at == 10) it = sounds.find(Lower(stem.substr(at + 2)));
        }
        if (it == sounds.cend()) it = Longest(sounds, stem);
        Bytes orig;
        if (!smp || it == sounds.end() || !ReadEntry(*smp, smp->entries[it->second], orig) || orig.size() < 29) {
            skip(rel, "not one of the sound effects");
            continue;
        }
        Remix(pcm, std::max<int>(1, U16(&orig[10])));
        if (g_keepRates) Resample(pcm, static_cast<int>(U32(&orig[12])));
        std::vector<int16_t> s16(pcm.s.size());
        for (size_t k = 0; k < s16.size(); ++k) s16[k] = To16(pcm.s[k]);
        char hx[16];
        std::snprintf(hx, sizeof(hx), "%08X", sampleNames[it->second].first);
        makeDirs(tgt + "sounds\\");
        const std::string dst = tgt + "sounds\\" + hx + ".wav";
        if (!WriteWav(g_game + dst, s16.data(), pcm.Frames(), pcm.ch, pcm.rate)) continue;
        ++n[4], wrote(dst);
        // the samples that are the same sound get the same file (the export wrote that sound once)
        if (same.empty()) same = SameSound(data, *smp);
        for (size_t k = 0; k < same.size(); ++k) {
            if (k == it->second || same[k] != same[it->second]) continue;
            char hk[16];
            std::snprintf(hk, sizeof(hk), "%08X", sampleNames[k].first);
            const std::string dk = tgt + "sounds\\" + hk + ".wav";
            if (CopyFileA((g_game + dst).c_str(), (g_game + dk).c_str(), FALSE)) wrote(dk);
        }
        // an earlier import of this effect as ADPCM (up to 0.26) would still load into the engine
        const std::string old = tgt + "res\\Samples\\" + hx + ".bin";
        if (manifest.find(old + "\r\n") != std::string::npos && DeleteFileA((g_game + old).c_str())) {
            const size_t at = manifest.find(old + "\r\n");
            manifest.erase(at, old.size() + 2);
        }
    }
    if (!manifest.empty()) MakeDir(mods), WriteFile(mods + "imported.txt", manifest.data(), manifest.size());
    {
        std::string o;
        for (const auto& it : origins) o += it.second + "\r\n";
        if (!o.empty()) WriteFile(mods + "origins.txt", o.data(), o.size());
    }
    if (zips) {  // the unpacked copies are no longer needed
        std::string from = unzipRoot.substr(0, unzipRoot.size() - 1);
        from.push_back('\0');
        SHFILEOPSTRUCTA op = {};
        op.wFunc = FO_DELETE;
        op.pFrom = from.c_str();
        op.fFlags = FOF_NO_UI;
        SHFileOperationA(&op);
    }
    std::string extra = skipped ? " | " + std::to_string(skipped) + " skipped, e.g. " + firstSkip : "";
    const std::string fromPorts = PortsText(ported);
    if (!fromPorts.empty()) extra = " | from the " + std::string(wiiMusic && xbox ? "Wii and Xbox versions" : wiiMusic ? "Wii version" : "Xbox prototype") + ": " + fromPorts + extra;
    if (other) extra = " | " + std::to_string(other) + " other mod file(s) (data overlay, ports, plugins)" + extra;
    if (zips) extra = " | " + std::to_string(zips) + " zip(s) unpacked" + extra;
    Status("%s%s: %d texture(s), %d music, %d movie file(s), %d voice(s), %d sound effect(s), %d raw resource(s)%s",
           g_cancel ? "Import stopped" : "Imported", wiiMusic ? " (the Wii disc's music)" : "", n[0], n[1], n[2], n[3], n[4], n[5], extra.c_str());
    {
        EnterCriticalSection(&g_cs);
        const std::string st = g_status;
        LeaveCriticalSection(&g_cs);
        const std::string log = st + "\r\n\r\nfrom " + src + single + " into Game\\" + tgt + "\r\n" + report;
        MakeDir(mods);
        WriteFile(mods + "import.log", log.data(), log.size());
    }
    InterlockedExchange(&g_running, 0);
    return 0;
}

// "Music from the Wii version": one disc image, its 68 tracks into the music folder or a pack
char g_wiiPath[MAX_PATH] = "";
DWORD WINAPI WiiWorker(void*) {
    const std::string pack = g_importPack;
    const std::string tgt = pack.empty() ? "mods\\" : "mods\\packs\\" + pack + "\\";
    const std::string rel = tgt + "music\\";
    for (size_t i = rel.find('\\'); i != std::string::npos; i = rel.find('\\', i + 1)) MakeDir(g_game + rel.substr(0, i));
    std::string manifest, err;
    Bytes old;
    if (ReadFile(g_game + "mods\\imported.txt", old)) manifest.assign(old.begin(), old.end());
    const int k = WiiMusicImage(g_wiiPath, g_game + rel, [&](const std::string& name) {
        if (manifest.find(rel + name + "\r\n") == std::string::npos) manifest += rel + name + "\r\n";
    }, err);
    ports::Result r;
    if (k && !g_cancel)
        r = PortsFromImage(g_wiiPath, tgt + "res\\", [&](const std::string& f) {
            if (manifest.find(f + "\r\n") == std::string::npos) manifest += f + "\r\n";
        });
    if (!manifest.empty()) WriteFile(g_game + "mods\\imported.txt", manifest.data(), manifest.size());
    const std::string more = PortsText(r);
    if (k) Status("%s: %d music tracks%s from the Wii disc into %s", g_cancel ? "Stopped" : "Done", k, more.empty() ? "" : (", " + more).c_str(),
                  pack.empty() ? "Game\\mods" : ("pack " + pack).c_str());
    else Status("Wii disc: %s", err.empty() ? "no music found" : err.c_str());
    InterlockedExchange(&g_running, 0);
    return 0;
}

// "From the Xbox prototype": proto.zip as it is, its default.xbe, or the folder it was unzipped to
char g_xboxPath[MAX_PATH] = "";
ports::Result XboxImport(const std::string& path, const std::string& resRel, const std::function<void(const std::string&)>& wrote, std::string& err) {
    std::string p = path;
    while (!p.empty() && (p.back() == '\\' || p.back() == '/')) p.pop_back();
    const std::string low = Lower(p);
    if (low.size() > 4 && low.compare(low.size() - 4, 4, ".zip") == 0) {
        if (!zipread::Has(p, "default.xbe")) {
            err = "not the Xbox prototype's zip (no default.xbe in it)";
            return {};
        }
        Status("Xbox prototype: unpacking index.ind and textures.arc from the zip...");
        Bytes ind, arc, mov;
        if (!zipread::Extract(p, "index.ind", ind, &err) || !zipread::Extract(p, "textures.arc", arc, &err)) return {};
        zipread::Extract(p, "movies.arc", mov, nullptr);  // the title movie (optional)
        if (ind.size() < 4 || U32(&ind[0]) > 256) {
            err = "index.ind is not the Xbox's";
            return {};
        }
        return PortsImport(ind, false, [&](const char* file, uint64_t off, uint32_t size, uint8_t* out) {
            const Bytes* src = _stricmp(file, "textures.arc") == 0 ? &arc : _stricmp(file, "movies.arc") == 0 ? &mov : nullptr;
            if (!src || off + size > src->size()) return false;
            std::memcpy(out, src->data() + off, size);
            return true;
        }, resRel, wrote);
    }
    std::string dir = p;
    if (low.size() > 11 && low.compare(low.size() - 11, 11, "default.xbe") == 0) dir = p.substr(0, p.size() - 11);
    if (!dir.empty() && dir.back() != '\\' && dir.back() != '/') dir += "\\";
    Bytes ind;
    if (GetFileAttributesA((dir + "default.xbe").c_str()) == INVALID_FILE_ATTRIBUTES || !ReadFile(dir + "index.ind", ind) || ind.size() < 4 ||
        U32(&ind[0]) > 256) {
        err = "no Xbox prototype there (default.xbe, index.ind and textures.arc together, or proto.zip)";
        return {};
    }
    return PortsImport(ind, false, FolderReader(dir), resRel, wrote);
}
DWORD WINAPI XboxWorker(void*) {
    const std::string pack = g_importPack;
    const std::string tgt = pack.empty() ? "mods\\" : "mods\\packs\\" + pack + "\\";
    std::string manifest, err;
    Bytes old;
    if (ReadFile(g_game + "mods\\imported.txt", old)) manifest.assign(old.begin(), old.end());
    const ports::Result r = XboxImport(g_xboxPath, tgt + "res\\", [&](const std::string& f) {
        if (manifest.find(f + "\r\n") == std::string::npos) manifest += f + "\r\n";
    }, err);
    if (!manifest.empty()) MakeDir(g_game + "mods"), WriteFile(g_game + "mods\\imported.txt", manifest.data(), manifest.size());
    if (r.textures) Status("Done: %d larger texture(s) from the Xbox prototype into %s%s", r.textures, pack.empty() ? "Game\\mods\\res" : ("pack " + pack).c_str(),
                           r.title || r.titleMovie ? "; the beta title screen too (System > Title screen from the Xbox prototype)" : "");
    else Status("Xbox prototype: %s", err.empty() ? "no larger textures found" : err.c_str());
    InterlockedExchange(&g_running, 0);
    return 0;
}

// "Import its levels": the prototype's level datasets (every level's own resources, one blob each)
// to Game\mods\ports\proto\<level hash>.bin; the game plays them as levels of their own
// (protolevels.cpp). From proto.zip the 323 MB datasets.arc is decoded as a stream (inflate.cpp)
// and only the levels' ranges are kept.
DWORD WINAPI XboxLevelsWorker(void*) {
    std::string p = g_xboxPath, err;
    while (!p.empty() && (p.back() == '\\' || p.back() == '/')) p.pop_back();
    const std::string low = Lower(p);
    const bool zip = low.size() > 4 && low.compare(low.size() - 4, 4, ".zip") == 0;
    std::string dir = p;
    if (!zip && low.size() > 11 && low.compare(low.size() - 11, 11, "default.xbe") == 0) dir = p.substr(0, p.size() - 11);
    if (!zip && !dir.empty() && dir.back() != '\\') dir += "\\";
    Bytes ind;
    if (zip ? !zipread::Extract(p, "index.ind", ind, &err) : !ReadFile(dir + "index.ind", ind)) {
        Status("Xbox prototype: no index.ind (%s)", err.c_str());
        InterlockedExchange(&g_running, 0);
        return 0;
    }
    ports::Index idx;
    if (ind.size() < 4 || U32(&ind[0]) > 256 || !idx.Load(ind, false) || !idx.secs.count("Levels") || !idx.secs.count("Datasets")) {
        Status("Xbox prototype: index.ind is not the Xbox's");
        InterlockedExchange(&g_running, 0);
        return 0;
    }
    struct Want {
        uint32_t hash, off, size;
    };
    std::vector<Want> want;
    for (const auto& lv : idx.secs["Levels"]) {
        const auto* d = idx.Find("Datasets", lv.first);
        if (d) want.push_back({lv.first, d->first, d->second});
    }
    std::sort(want.begin(), want.end(), [](const Want& a, const Want& b) { return a.off < b.off; });
    const std::string out = g_game + "mods\\ports\\proto\\";
    MakeDir(g_game + "mods"), MakeDir(g_game + "mods\\ports"), MakeDir(out);
    size_t wi = 0, done = 0;
    HANDLE of = INVALID_HANDLE_VALUE;
    uint64_t pos = 0;
    auto openCur = [&]() {
        char n[16];
        std::snprintf(n, sizeof(n), "%08x.bin", static_cast<unsigned>(want[wi].hash));
        of = CreateFileA((out + n).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    };
    // the stream: bytes [pos, pos + n) of datasets.arc
    auto sink = [&](const uint8_t* data, size_t n) -> bool {
        const uint64_t a = pos, b = pos + n;
        pos = b;
        while (wi < want.size() && !g_cancel) {
            const uint64_t s0 = want[wi].off, s1 = static_cast<uint64_t>(want[wi].off) + want[wi].size;
            if (s0 >= b) return true;  // not reached yet
            const uint64_t c0 = s0 > a ? s0 : a, c1 = s1 < b ? s1 : b;
            if (c1 > c0) {
                if (of == INVALID_HANDLE_VALUE) openCur();
                DWORD w = 0;
                if (of != INVALID_HANDLE_VALUE) ::WriteFile(of, data + (c0 - a), static_cast<DWORD>(c1 - c0), &w, nullptr);
            }
            if (s1 > b) return true;  // the rest comes in the next chunk
            if (of != INVALID_HANDLE_VALUE) CloseHandle(of), of = INVALID_HANDLE_VALUE, ++done;
            ++wi;
            if (wi % 4 == 0) Status("Xbox prototype: levels %u / %u...", static_cast<unsigned>(wi), static_cast<unsigned>(want.size()));
        }
        return wi < want.size() && !g_cancel;
    };
    bool ok = false;
    if (zip) {
        uint64_t off = 0;
        uint32_t packed = 0, size = 0;
        int method = -1;
        if (zipread::Locate(p, "datasets.arc", off, packed, size, method)) {
            HANDLE h = CreateFileA(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                Status("Xbox prototype: reading the levels out of datasets.arc (323 MB, a minute or two)...");
                if (method == 8) {
                    ok = inflate::Stream(h, off, packed, sink);
                } else if (method == 0) {
                    std::vector<uint8_t> buf(1 << 20);
                    for (uint64_t at = 0; at < size;) {
                        const DWORD n = static_cast<DWORD>(size - at < buf.size() ? size - at : buf.size());
                        LARGE_INTEGER li;
                        li.QuadPart = static_cast<LONGLONG>(off + at);
                        DWORD got = 0;
                        if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN) || !::ReadFile(h, buf.data(), n, &got, nullptr) || got != n) break;
                        at += n;
                        if (!sink(buf.data(), n)) break;
                    }
                    ok = true;
                }
                CloseHandle(h);
            }
        }
    } else {
        HANDLE h = CreateFileA((dir + "datasets.arc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            std::vector<uint8_t> buf;
            for (const Want& w : want) {
                if (g_cancel) break;
                buf.resize(w.size);
                LARGE_INTEGER li;
                li.QuadPart = w.off;
                DWORD got = 0;
                if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN) || !::ReadFile(h, buf.data(), w.size, &got, nullptr) || got != w.size) continue;
                char n[16];
                std::snprintf(n, sizeof(n), "%08x.bin", static_cast<unsigned>(w.hash));
                if (WriteFile(out + n, buf.data(), buf.size())) ++done;
            }
            CloseHandle(h);
            ok = true;
        }
    }
    if (of != INVALID_HANDLE_VALUE) CloseHandle(of);
    // the level files (levels.arc, 13 MB): the prototype's datasets carry no copy of them
    {
        Bytes larc;
        const bool have = zip ? zipread::Extract(p, "levels.arc", larc, &err) : ReadFile(dir + "levels.arc", larc);
        size_t lv = 0;
        if (have)
            for (const Want& w : want) {
                const auto* e = idx.Find("Levels", w.hash);
                if (!e || static_cast<uint64_t>(e->first) + e->second > larc.size()) continue;
                char n[16];
                std::snprintf(n, sizeof(n), "%08x.lvl", static_cast<unsigned>(w.hash));
                if (WriteFile(out + n, larc.data() + e->first, e->second)) ++lv;
            }
        if (lv < done) done = lv;  // a level counts with both files
    }
    if (done) Status("Done: %u levels of the Xbox prototype in Game\\mods\\ports\\proto. In the game: F1 > Gameplay > Maps > Load prototype version.",
                     static_cast<unsigned>(done));
    else Status("Xbox prototype: %s", ok ? "no levels found" : "datasets.arc not readable (pick proto.zip, or default.xbe of the unzipped files)");
    InterlockedExchange(&g_running, 0);
    return 0;
}

// removes every file mods\imported.txt lists
void RemoveImported() {
    Bytes m;
    if (!ReadFile(g_game + "mods\\imported.txt", m)) {
        Status("Nothing imported yet");
        return;
    }
    int k = 0;
    std::string line;
    for (uint8_t c : m) {
        if (c == '\r' || c == '\n') {
            if (!line.empty() && line.find("..") == std::string::npos && DeleteFileA((g_game + line).c_str())) ++k;
            line.clear();
        } else {
            line.push_back(static_cast<char>(c));
        }
    }
    DeleteFileA((g_game + "mods\\imported.txt").c_str());
    Status("Removed %d imported file(s); the game plays its own again", k);
}

}  // namespace

void SetGameDir(const std::string& dir) {
    g_game = dir;
    if (!g_csInit) InitializeCriticalSection(&g_cs), g_csInit = true;
}

// "PTLE Launcher.exe --export [--raw] [--only=music,movies,voices,sounds,textures,models] [--no-sort]":
// the same export without the window; the result goes to Game\export\export.log
std::string RunBlocking(bool raw, const char* only, bool sort) {
    g_raw = raw;
    g_sfxSort = sort;
    if (only && *only) {
        const std::string o = std::string(",") + only + ",";
        auto has = [&](const char* k) { return o.find(std::string(",") + k + ",") != std::string::npos; };
        g_music = has("music"), g_movies = has("movies"), g_voices = has("voices"), g_sfx = has("sounds");
        g_tex = has("textures"), g_models = has("models");
    }
    g_cancel = 0;
    InterlockedExchange(&g_running, 1);
    Worker(nullptr);
    EnterCriticalSection(&g_cs);
    const std::string st = g_status;
    LeaveCriticalSection(&g_cs);
    const std::string log = st + "\r\n";
    WriteFile(g_game + "export\\export.log", log.data(), log.size());
    return st;
}

// command line --xbox-levels: the Xbox prototype's levels (Mods > From the Xbox prototype > Import its levels)
std::string XboxLevelsBlocking(const std::string& path) {
    std::snprintf(g_xboxPath, sizeof(g_xboxPath), "%s", path.c_str());
    g_cancel = 0;
    InterlockedExchange(&g_running, 1);
    XboxLevelsWorker(nullptr);
    EnterCriticalSection(&g_cs);
    const std::string st = g_status;
    LeaveCriticalSection(&g_cs);
    return st;
}

std::string ImportBlocking(const std::string& dir, bool keepRates, const std::string& pack) {
    std::snprintf(g_importDir, sizeof(g_importDir), "%s", dir.c_str());
    g_importPack = pack;
    if (dir.size() > 4 && _stricmp(dir.c_str() + dir.size() - 4, ".rvz") == 0) {  // a Wii disc image: its music
        std::snprintf(g_wiiPath, sizeof(g_wiiPath), "%s", dir.c_str());
        g_cancel = 0;
        InterlockedExchange(&g_running, 1);
        WiiWorker(nullptr);
        EnterCriticalSection(&g_cs);
        const std::string st = g_status;
        LeaveCriticalSection(&g_cs);
        const std::string log = st + "\r\n";
        CreateDirectoryA((g_game + "mods").c_str(), nullptr);
        WriteFile(g_game + "mods\\import.log", log.data(), log.size());
        return st;
    }
    if (dir.size() > 4 && _stricmp(dir.c_str() + dir.size() - 4, ".zip") == 0 && zipread::Has(dir, "default.xbe")) {  // the Xbox prototype's zip: its textures
        std::snprintf(g_xboxPath, sizeof(g_xboxPath), "%s", dir.c_str());
        g_cancel = 0;
        InterlockedExchange(&g_running, 1);
        XboxWorker(nullptr);
        EnterCriticalSection(&g_cs);
        const std::string st = g_status;
        LeaveCriticalSection(&g_cs);
        const std::string log = st + "\r\n";
        CreateDirectoryA((g_game + "mods").c_str(), nullptr);
        WriteFile(g_game + "mods\\import.log", log.data(), log.size());
        return st;
    }
    g_keepRates = keepRates;
    g_cancel = 0;
    InterlockedExchange(&g_running, 1);
    ImportWorker(nullptr);  // writes mods\import.log itself (every file)
    EnterCriticalSection(&g_cs);
    const std::string st = g_status;
    LeaveCriticalSection(&g_cs);
    return st;
}

// A folder or file dropped on the launcher window: imported at once, by kind (a Wii disc image, the
// Xbox prototype's zip, or anything else: a mod folder, a mod's zip, upscaled exports, single files).
bool Drop(const std::string& path) {
    if (g_running) {
        Status("Busy: drop it again when the current job is done");
        return false;
    }
    auto ends = [&](const char* e) { return path.size() > 4 && _stricmp(path.c_str() + path.size() - 4, e) == 0; };
    g_cancel = 0;
    InterlockedExchange(&g_running, 1);
    LPTHREAD_START_ROUTINE worker = ImportWorker;
    if (ends(".rvz")) {
        std::snprintf(g_wiiPath, sizeof(g_wiiPath), "%s", path.c_str());
        worker = WiiWorker;
    } else if (ends(".zip") && zipread::Has(path, "default.xbe")) {
        std::snprintf(g_xboxPath, sizeof(g_xboxPath), "%s", path.c_str());
        worker = XboxWorker;
    } else {
        std::snprintf(g_importDir, sizeof(g_importDir), "%s", path.c_str());
    }
    Status("Import: starting (%s)...", path.c_str());
    HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
    if (!t) {
        InterlockedExchange(&g_running, 0);
        Status("Could not start the import");
        return false;
    }
    CloseHandle(t);
    return true;
}

// ---- mod packs: Game\mods\packs\<name>\, in the [Mods] Packs order (modroots.h)
char g_newPack[64] = "";
// where the imports write: [Mods] ImportInto when that pack exists, else the loose folders
void SetImportTarget(const std::string& pack) {
    if (pack == g_cfg.importInto) return;
    std::snprintf(g_cfg.importInto, sizeof(g_cfg.importInto), "%s", pack.c_str());
    SaveConfig();
}
std::string ImportTarget(const std::vector<modroots::Pack>& packs) {
    for (const modroots::Pack& p : packs)
        if (p.name == g_cfg.importInto) return p.name;
    return "";
}
void TargetLine() {
    if (g_importPack.empty()) ImGui::TextColored(ImVec4(0.55f, 0.13f, 0.07f, 1.0f), "Goes into: the loose folders (Game\\mods, Game\\textures\\replace)");
    else ImGui::TextColored(ImVec4(0.55f, 0.13f, 0.07f, 1.0f), "Goes into: pack \"%s\" (Game\\mods\\packs\\%s)", g_importPack.c_str(), g_importPack.c_str());
}
void PacksSection(float s, bool busy) {
    ImGui::SeparatorText("Mod packs");
    ImGui::TextWrapped("Each folder in Game\\mods\\packs is a pack holding any of music, movies, data, res and textures "
                       "(the same layout as the loose folders). Packs higher in the list win when two replace the same "
                       "thing; the loose folders (Game\\mods, Game\\textures\\replace) win over every pack. Changes "
                       "apply the next time the game starts.");
    ImGui::TextWrapped("The round button picks where every import below writes its files (the chosen pack, or the loose "
                       "folders).");
    std::vector<modroots::Pack> packs = modroots::Packs(g_game);
    g_importPack = ImportTarget(packs);
    bool changed = false;
    if (ImGui::RadioButton("Loose folders (always on, not in the list)", g_importPack.empty())) SetImportTarget(""), g_importPack.clear();
    if (packs.empty()) ImGui::TextDisabled("No packs yet.");
    for (size_t i = 0; i < packs.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::RadioButton("##into", g_importPack == packs[i].name)) SetImportTarget(packs[i].name), g_importPack = packs[i].name;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Imports go into this pack");
        ImGui::SameLine();
        changed |= ImGui::Checkbox("##on", &packs[i].on);
        ImGui::SameLine();
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##up", ImGuiDir_Up)) std::swap(packs[i], packs[i - 1]), changed = true;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == packs.size());
        if (ImGui::ArrowButton("##down", ImGuiDir_Down)) std::swap(packs[i], packs[i + 1]), changed = true;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("%u. %s%s", static_cast<unsigned>(i + 1), packs[i].name.c_str(), packs[i].on ? "" : "  (off)");
        ImGui::SameLine();
        if (ImGui::SmallButton("Open")) {
            const std::string d = g_game + "mods\\packs\\" + packs[i].name;
            ShellExecuteA(nullptr, "open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::PopID();
    }
    if (changed) {
        std::snprintf(g_cfg.modPacks, sizeof(g_cfg.modPacks), "%s", modroots::Format(packs).c_str());
        SaveConfig();
    }
    ImGui::SetNextItemWidth(220 * s);
    ImGui::InputTextWithHint("##newpack", "new pack name", g_newPack, sizeof(g_newPack));
    ImGui::SameLine();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Create pack")) {
        std::string n = g_newPack;
        for (char& c : n)
            if (std::strchr("\\/:*?\"<>|", c)) c = '_';
        while (!n.empty() && (n.back() == ' ' || n.back() == '.')) n.pop_back();
        if (!n.empty()) {
            MakeDir(g_game + "mods");
            MakeDir(g_game + "mods\\packs");
            MakeDir(g_game + "mods\\packs\\" + n);
            SetImportTarget(n);  // a new pack is where the next import goes
            g_importPack = n;
            g_newPack[0] = 0;
        }
    }
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------- sound test
// Every sound of the game by its name, played here (the PC's 16-bit copy, else the Xbox ADPCM
// decoded), with the ones no story level uses marked: the cut mole's lines ("scene59_1moleline1"..5,
// "s58b_mole_talk" and his throws) and the sounds only the unused and developer levels carry
// (tools/level/inventory: inventory.exe).
struct TestSound {
    std::string name;
    uint32_t hash = 0;
    std::vector<uint32_t> samples;
    bool cut = false;
};
std::vector<TestSound> g_sounds;
bool g_soundsListed = false;
Bytes g_playing;  // the WAV being played (PlaySound reads it while it plays)
std::string g_soundMsg;
const uint32_t kCutSounds[] = {
    // the mole (s58b, 0 - Lonnie)
    0x80EE4A9E, 0x87838E87, 0x7571FB66, 0x19E71B24, 0x6EE02BB2, 0xF084BE11,
    // in no story level (unused and developer levels)
    0x0D39D27E, 0x1000534E, 0x13897BB9, 0x1BDFBF63, 0x24F8FEDF, 0x44EDA79D, 0x47F3DBD6, 0x4AA61624, 0x4F0F8E5B, 0x57076C59,
    0x65FBFA84, 0x8BF07A35, 0x8DAE9E57, 0x90F9CF9C, 0x929AE563, 0x9FACDB19, 0xAC308C08, 0xB16F2607, 0xB7CD84F2, 0xB8C53D5C,
    0xBABB1995, 0xC25D778B, 0xCEAC8844, 0xCE437158, 0xE159754D, 0xE20EF838, 0xE62339FF, 0xF0328EB5, 0xF4A6DD69};
void ListSounds() {
    g_sounds.clear();
    g_soundsListed = true;
    if (!LoadIndex(g_game + "data\\")) {
        g_soundMsg = "The game's archives (data\\index.ind) can't be read.";
        return;
    }
    const Section* smp = Find("Samples");
    const Section* snd = Find("Sounds");
    if (!smp || !snd) return;
    std::map<uint32_t, bool> isSample;
    for (const Entry& e : smp->entries) isSample[e.hash] = true;
    Bytes b;
    for (const Entry& e : snd->entries) {
        if (!ReadEntry(*snd, e, b) || b.size() < 8) continue;
        TestSound t;
        t.hash = e.hash;
        for (size_t i = 6; i < b.size() && b[i]; ++i) t.name.push_back(static_cast<char>(b[i]));
        for (size_t i = 0; i + 4 <= b.size(); ++i) {
            const uint32_t v = U32(&b[i]);
            if (isSample.count(v) && std::find(t.samples.begin(), t.samples.end(), v) == t.samples.end()) t.samples.push_back(v);
        }
        if (t.samples.empty()) continue;
        for (uint32_t c : kCutSounds)
            if (c == e.hash) t.cut = true;
        if (t.name.empty()) t.name = Hex(e.hash);
        g_sounds.push_back(std::move(t));
    }
    std::sort(g_sounds.begin(), g_sounds.end(), [](const TestSound& a, const TestSound& b) { return a.cut != b.cut ? a.cut : a.name < b.name; });
    g_soundMsg = std::to_string(g_sounds.size()) + " sounds.";
}
void PlayTestSound(const TestSound& t, size_t which) {
    const Section* smp = Find("Samples");
    if (!smp || which >= t.samples.size()) return;
    size_t idx = smp->entries.size();
    for (size_t i = 0; i < smp->entries.size(); ++i)
        if (smp->entries[i].hash == t.samples[which]) idx = i;
    std::vector<int16_t> pcm;
    int ch = 1, rate = 22050;
    if (idx == smp->entries.size() || !SamplePcm(g_game + "data\\", *smp, idx, pcm, ch, rate)) {
        g_soundMsg = t.name + ": can't be decoded.";
        return;
    }
    PlaySoundA(nullptr, nullptr, 0);  // stop the last one before its buffer goes
    const uint32_t bytes = static_cast<uint32_t>(pcm.size() * 2);
    g_playing.assign(44 + bytes, 0);
    auto put = [&](size_t at, uint32_t v, int n) { for (int k = 0; k < n; ++k) g_playing[at + k] = static_cast<uint8_t>(v >> (8 * k)); };
    std::memcpy(&g_playing[0], "RIFF", 4), put(4, 36 + bytes, 4), std::memcpy(&g_playing[8], "WAVEfmt ", 8);
    put(16, 16, 4), put(20, 1, 2), put(22, static_cast<uint32_t>(ch), 2), put(24, static_cast<uint32_t>(rate), 4);
    put(28, static_cast<uint32_t>(rate * ch * 2), 4), put(32, static_cast<uint32_t>(ch * 2), 2), put(34, 16, 2);
    std::memcpy(&g_playing[36], "data", 4), put(40, bytes, 4);
    std::memcpy(&g_playing[44], pcm.data(), bytes);
    PlaySoundA(reinterpret_cast<const char*>(g_playing.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    char b[160];
    std::snprintf(b, sizeof(b), "%s: %.1f s, %d Hz%s", t.name.c_str(), static_cast<double>(pcm.size()) / ch / rate, rate, ch == 2 ? " stereo" : "");
    g_soundMsg = b;
}
void SoundTest(bool busy) {
    if (!ImGui::CollapsingHeader("Sound test")) return;
    ImGui::TextWrapped("Every sound of the game by its name, played here. The cut ones come first: the mole's lines and "
                       "throws (from the unused Sled Run), and the sounds only the unused and developer levels have.");
    if (busy) {
        ImGui::TextDisabled("(after the export or import running now)");
        return;
    }
    if (!g_soundsListed && ImGui::Button("List the sounds")) ListSounds();
    if (!g_soundsListed) return;
    static char filter[64] = "";
    static bool cutOnly = true;
    ImGui::SetNextItemWidth(220 * menu::Scale());
    ImGui::InputTextWithHint("##sndfilter", "filter by name", filter, sizeof(filter));
    ImGui::SameLine();
    ImGui::Checkbox("Only the cut ones", &cutOnly);
    ImGui::SameLine();
    if (ImGui::SmallButton("Stop")) PlaySoundA(nullptr, nullptr, 0);
    ImGui::BeginChild("sounds", ImVec2(0, 220 * menu::Scale()), true);
    std::string f = filter;
    for (char& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (size_t i = 0; i < g_sounds.size(); ++i) {
        const TestSound& t = g_sounds[i];
        if (cutOnly && !t.cut) continue;
        if (!f.empty()) {
            std::string n = t.name;
            for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (n.find(f) == std::string::npos) continue;
        }
        ImGui::PushID(static_cast<int>(i));
        for (size_t k = 0; k < t.samples.size() && k < 6; ++k) {
            if (k) ImGui::SameLine();
            char lab[16];
            std::snprintf(lab, sizeof(lab), t.samples.size() > 1 ? "Play %u" : "Play", static_cast<unsigned>(k + 1));
            ImGui::PushID(static_cast<int>(k));
            if (ImGui::SmallButton(lab)) PlayTestSound(t, k);
            ImGui::PopID();
        }
        ImGui::SameLine();
        ImGui::Text("%s%s", t.name.c_str(), t.cut ? "   (cut)" : "");
        ImGui::PopID();
    }
    ImGui::EndChild();
    if (!g_soundMsg.empty()) ImGui::TextDisabled("%s", g_soundMsg.c_str());
}

void Tab() {
    const float s = menu::Scale();
    const bool busyAll = g_running != 0;
    PacksSection(s, busyAll);
    ImGui::Spacing();
    ImGui::SeparatorText("Export");
    ImGui::TextWrapped("Exports the game's assets to Game\\export, in formats other programs open. Nothing in the game "
                       "folder is changed.");
    ImGui::Spacing();
    const bool busy = g_running != 0;
    ImGui::BeginDisabled(busy);
    ImGui::Checkbox("Music (WAV, decoded from Bink)", &g_music);
    ImGui::Checkbox("Story movies (Bink .bik, plays in VLC, + their audio as WAV)", &g_movies);
    ImGui::Checkbox("Sound effects and voices (WAV)", &g_sfx);
    menu::Help("Every sample of the game, voices and effects alike, from the PC port's own 16-bit copies (Data\\Geb;\n"
               "the Xbox ADPCM decoded where there is none). Each file's name ends with the sample's hash (__1A2B3C4D),\n"
               "which is what the import goes by, so keep it when renaming. (Up to 0.30 there was also a \"Voices\"\n"
               "folder: the same sounds again, named by hash only.)");
    ImGui::Indent();
    ImGui::BeginDisabled(!g_sfx);
    ImGui::Checkbox("Sort into voice / effects folders", &g_sfxSort);
    menu::Help("The sound effects hold the cutscene lines, Harry's quips, hints and every character's grunts and\n"
               "screams next to footsteps and explosions. Sorted, the voices land in sounds\\voice (for a speech\n"
               "upscaling model) and the rest in sounds\\effects. The kind comes from the name (\"vo-\", \"...line3\",\n"
               "\"scene54harry...\", a character's name with \"grunt\" or \"scream\"...) and, when the name has a\n"
               "character but no clue, from whether the sound is pitched like a voice. sounds\\sorting.csv lists\n"
               "each file's kind and why; move a file to the other folder if it's wrong. Import takes both folders.");
    ImGui::EndDisabled();
    ImGui::Unindent();
    ImGui::Checkbox("Textures (PNG)", &g_tex);
    ImGui::Checkbox("Models (OBJ: meshes and UVs, one group per material)", &g_models);
    ImGui::Checkbox("Raw resources (every archive entry as it is; large)", &g_raw);
    ImGui::EndDisabled();
    ImGui::Spacing();
    if (!busy) {
        if (ImGui::Button("Export", ImVec2(140 * s, 0))) {
            g_cancel = 0;
            InterlockedExchange(&g_running, 1);
            Status("Starting...");
            HANDLE t = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
            if (t) CloseHandle(t);
            else InterlockedExchange(&g_running, 0), Status("Could not start the export");
        }
    } else if (ImGui::Button("Stop", ImVec2(140 * s, 0))) {
        InterlockedExchange(&g_cancel, 1);
    }
    ImGui::SameLine();
    if (ImGui::Button("Open the export folder", ImVec2(200 * s, 0))) {
        const std::string d = g_game + "export";
        CreateDirectoryA(d.c_str(), nullptr);
        ShellExecuteA(nullptr, "open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    EnterCriticalSection(&g_cs);
    const std::string st = g_status;
    LeaveCriticalSection(&g_cs);
    if (!st.empty()) ImGui::TextWrapped("%s", st.c_str());
    ImGui::Spacing();
    ImGui::TextDisabled("Models: positions are the model's own; skinned models are in their bind pose. Level maps are\n"
                        "models too (named after the level). Animations, scripts and level files are only in the raw export.");

    ImGui::Spacing();
    SoundTest(busy);
    // ---- import
    ImGui::Spacing();
    ImGui::SeparatorText("Import replacements");
    ImGui::TextWrapped("Drop a folder, a .zip or single files on this window (or pick a folder below): upscaled or edited "
                       "exports (AudioSR / TextureSR output, any suffix like _AudioSR_48k or _x4), a mod pack's folder "
                       "(music, movies, sounds, data\\Geb, data overlays, res, textures, ports, plugins), a downloaded mod's zip "
                       "as it is, the Wii disc image (.rvz) or the Xbox prototype's zip. Every file is recognised by its name and "
                       "folder and copied or converted to where the game picks it up; readmes are ignored. Game\\mods\\import.log "
                       "lists what went where and what was skipped, and F1 > Mods in game shows what is in use. The game's own "
                       "files are never changed.");
    ImGui::BeginDisabled(busy);
    ImGui::SetNextItemWidth(420 * s);
    ImGui::InputText("##importdir", g_importDir, sizeof(g_importDir));
    ImGui::SameLine();
    if (ImGui::Button("Browse...")) {
        BROWSEINFOA bi = {};
        bi.lpszTitle = "Folder with the replacement files";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        if (PIDLIST_ABSOLUTE id = SHBrowseForFolderA(&bi)) {
            SHGetPathFromIDListA(id, g_importDir);
            CoTaskMemFree(id);
        }
    }
    TargetLine();
    ImGui::Checkbox("Resample effects and voices to the game's own rates (loses the upscale)", &g_keepRates);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Off (recommended): kept at the file's rate (e.g. AudioSR's 48 kHz) and played by ptlefix's mixer at\n"
                          "the right pitch. On: resampled down to the original's rate (16 kHz for most), which throws away\n"
                          "everything above 8 kHz the upscale added; only for playing without the mixer ([Audio] Mixer=0).");
    if (ImGui::Button("Import", ImVec2(140 * s, 0)) && g_importDir[0]) {
        g_cancel = 0;
        InterlockedExchange(&g_running, 1);
        Status("Import: starting...");
        HANDLE t = CreateThread(nullptr, 0, ImportWorker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else InterlockedExchange(&g_running, 0), Status("Could not start the import");
    }
    ImGui::SameLine();
    if (ImGui::Button("Remove imported files", ImVec2(200 * s, 0))) RemoveImported();
    ImGui::Spacing();
    ImGui::Spacing();
    ImGui::SeparatorText("From the Wii version");
    ImGui::TextWrapped("Pitfall: The Big Adventure: the same 68 music tracks at 48 kHz with the full treble the PC's music "
                       "lost (about 900 MB of WAV), its fix for the Native Jungle ambush gate, and its 5 larger textures. "
                       "Pick the disc image as Dolphin keeps it (.rvz).");
    TargetLine();
    ImGui::SetNextItemWidth(420 * s);
    ImGui::InputText("##wii", g_wiiPath, sizeof(g_wiiPath));
    ImGui::SameLine();
    if (ImGui::Button("Browse...##wii")) {
        OPENFILENAMEA of = {};
        of.lStructSize = sizeof(of);
        of.lpstrFilter = "Wii disc image (*.rvz)\0*.rvz\0All files\0*.*\0";
        of.lpstrFile = g_wiiPath;
        of.nMaxFile = sizeof(g_wiiPath);
        of.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
        GetOpenFileNameA(&of);
    }
    if (ImGui::Button("Import from the Wii disc", ImVec2(200 * s, 0)) && g_wiiPath[0]) {
        g_cancel = 0;
        InterlockedExchange(&g_running, 1);
        Status("Wii disc: opening...");
        HANDLE t = CreateThread(nullptr, 0, WiiWorker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else InterlockedExchange(&g_running, 0), Status("Could not start");
    }
    ImGui::Spacing();
    ImGui::SeparatorText("From the Xbox prototype");
    ImGui::TextWrapped("The November 2003 Xbox build: 7 textures at twice the PC's size (statue head, frosted rocks and "
                       "carvings, frosted animal skins, fire pool, jungle leaf, frozen piranha), and its \"Pitfall Harry\" "
                       "beta title screen (turned on in System > Title screen from the Xbox prototype). Pick proto.zip as "
                       "it is, or the default.xbe of its unzipped files.");
    TargetLine();
    ImGui::SetNextItemWidth(420 * s);
    ImGui::InputText("##xbox", g_xboxPath, sizeof(g_xboxPath));
    ImGui::SameLine();
    if (ImGui::Button("Browse...##xbox")) {
        OPENFILENAMEA of = {};
        of.lStructSize = sizeof(of);
        of.lpstrFilter = "Xbox prototype (*.zip, default.xbe)\0*.zip;default.xbe\0All files\0*.*\0";
        of.lpstrFile = g_xboxPath;
        of.nMaxFile = sizeof(g_xboxPath);
        of.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
        GetOpenFileNameA(&of);
    }
    if (ImGui::Button("Import from the Xbox prototype", ImVec2(240 * s, 0)) && g_xboxPath[0]) {
        g_cancel = 0;
        InterlockedExchange(&g_running, 1);
        Status("Xbox prototype: opening...");
        HANDLE t = CreateThread(nullptr, 0, XboxWorker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else InterlockedExchange(&g_running, 0), Status("Could not start");
    }
    ImGui::SameLine();
    if (ImGui::Button("Import its levels", ImVec2(180 * s, 0)) && g_xboxPath[0]) {
        g_cancel = 0;
        InterlockedExchange(&g_running, 1);
        Status("Xbox prototype: opening...");
        HANDLE t = CreateThread(nullptr, 0, XboxLevelsWorker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else InterlockedExchange(&g_running, 0), Status("Could not start");
    }
    ImGui::TextDisabled("Its levels: the 70 levels as they were in November 2003 (about 270 MB in Game\\mods\\ports\\proto), played next to\n"
                        "the PC's own from F1 > Gameplay > Maps. Some differ a lot (Hidden Temple, Ekkeko Ice Cavern, Mouth of Inti...).");
    EnterCriticalSection(&g_cs);
    const std::string st2 = g_status;
    LeaveCriticalSection(&g_cs);
    if (!st2.empty()) ImGui::TextWrapped("%s", st2.c_str());
    ImGui::EndDisabled();
}

}  // namespace exporter
