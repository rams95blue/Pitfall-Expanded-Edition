// Launcher "Export" tab: dumps the game's assets into Game\export\ in formats other programs open.
//
//   music      data\Dee\<hash>.dee (Bink audio)      -> music\<hash>.wav    (decoded by the game's binkw32)
//   movies     data\Smo\<name>.smo (Bink video)      -> movies\<name>.bik   (VLC / ffmpeg / RAD Video
//                                                       Tools play it) + movies\<name>.wav (its audio)
//   voices     data\Geb\<name>.geb (16-bit WAV)      -> voices\<name>.wav
//   effects    Samples archive (Xbox ADPCM / PCM)    -> sounds\<name>.wav   (named after the Sounds
//                                                       entries that use them, else by hash)
//   textures   Textures archive (DXT1 / P8 / 32-bit, -> textures\<name>.png
//              swizzled)
//   models     Models archive                        -> models\<name>.obj   (render meshes, UVs, one
//                                                       group per material; skinned models in bind pose)
//   raw        every archive entry as it is          -> raw\<Section>\<hash>.bin (large)
//
// The archives are read the same way tools/arc/extract.py does: data\index.ind lists, per section,
// the hashes with their offset and size in the section's .arc file.
#include "exporter.h"

#include <windows.h>
#include <shellapi.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../ui/menu.h"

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
bool SampleToWav(const Bytes& raw, const std::string& out) {
    if (raw.size() < 24) return false;
    const uint32_t size = U32(&raw[0]);
    const uint16_t tag = U16(&raw[8]), ch = U16(&raw[10]);
    const uint32_t rate = U32(&raw[12]);
    if (!size || size > raw.size() || ch < 1 || ch > 8 || rate < 1000 || rate > 192000) return false;
    const uint8_t* data = raw.data() + raw.size() - size;
    if (tag == 0x69) {
        const std::vector<int16_t> pcm = XboxAdpcm(data, size, ch);
        return WriteWav(out, pcm.data(), pcm.size() / ch, ch, static_cast<int>(rate));
    }
    if (tag == 1) return WriteWav(out, reinterpret_cast<const int16_t*>(data), size / 2 / ch, ch, static_cast<int>(rate));
    return false;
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
bool DecodeTexture(const Bytes& d, std::string& name, std::vector<uint32_t>& px, UINT& w, UINT& h) {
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
    // voices: already WAV files
    if (g_voices && !g_cancel) {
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
        const Section* smp = Find("Samples");
        const Section* snd = Find("Sounds");
        std::map<uint32_t, std::string> names;
        if (smp && snd) {
            std::map<uint32_t, bool> isSample;
            for (const Entry& e : smp->entries) isSample[e.hash] = true;
            Status("Sound effects: reading names");
            Bytes b;
            for (const Entry& e : snd->entries) {
                if (g_cancel || !ReadEntry(*snd, e, b) || b.size() < 8) continue;
                std::string n;
                for (size_t i = 6; i < b.size() && b[i]; ++i) n.push_back(static_cast<char>(b[i]));
                for (size_t i = 0; i + 4 <= b.size(); ++i) {
                    const uint32_t v = U32(&b[i]);
                    if (isSample.count(v) && !names.count(v)) names[v] = n;
                }
            }
        }
        if (smp) {
            std::map<std::string, int> used;
            Bytes b;
            for (size_t i = 0; i < smp->entries.size() && !g_cancel; ++i) {
                const Entry& e = smp->entries[i];
                if (i % 50 == 0) Status("Sound effects %u / %u", static_cast<unsigned>(i + 1), static_cast<unsigned>(smp->entries.size()));
                if (!ReadEntry(*smp, e, b)) continue;
                auto it = names.find(e.hash);
                std::string n = it != names.end() ? Safe(it->second) : Hex(e.hash);
                if (used[n]++) n += "_" + Hex(e.hash);
                if (SampleToWav(b, out + "sounds\\" + n + ".wav")) ++done[3];
            }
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
                if (!ReadEntry(*s, s->entries[i], b) || !DecodeTexture(b, name, px, w, h)) continue;
                std::string n = Safe(name);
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

}  // namespace

void SetGameDir(const std::string& dir) {
    g_game = dir;
    if (!g_csInit) InitializeCriticalSection(&g_cs), g_csInit = true;
}

// "PTLE Launcher.exe --export [--raw]": the same export without the window; the result goes to
// Game\export\export.log
std::string RunBlocking(bool raw) {
    g_raw = raw;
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

void Tab() {
    const float s = menu::Scale();
    ImGui::TextWrapped("Exports the game's assets to Game\\export, in formats other programs open. Nothing in the game "
                       "folder is changed.");
    ImGui::Spacing();
    const bool busy = g_running != 0;
    ImGui::BeginDisabled(busy);
    ImGui::Checkbox("Music (WAV, decoded from Bink)", &g_music);
    ImGui::Checkbox("Story movies (Bink .bik, plays in VLC, + their audio as WAV)", &g_movies);
    ImGui::Checkbox("Voices (WAV)", &g_voices);
    ImGui::Checkbox("Sound effects (WAV, decoded from Xbox ADPCM)", &g_sfx);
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
}

}  // namespace exporter
