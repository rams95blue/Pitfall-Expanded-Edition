// Hi-res sound effects (see hisound.h).
#include "hisound.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <unordered_map>
#include <mutex>
#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/modroots.h"
#include "../core/verbose.h"
#include "resample.h"

namespace hisound {
std::shared_ptr<const Pcm> LoadAndCache(uint32_t hash);  // (below)
namespace {

std::once_flag g_scanOnce;
std::map<uint32_t, std::string> g_files;  // hash -> path (read-only after the scan)

struct Entry {
    std::shared_ptr<const Pcm> pcm;  // null: the file could not be read (not tried again)
    uint64_t used = 0;
};
std::mutex g_mu;
std::map<uint32_t, Entry> g_cache;
size_t g_bytes = 0;
uint64_t g_clock = 0;

int ScanDir(const std::string& dir, const char* pattern) {
    int n = 0;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((dir + pattern).c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const char* name = fd.cFileName;
        char* end = nullptr;
        char hex[9] = {};
        std::memcpy(hex, name, 8);
        const unsigned long h = std::strtoul(hex, &end, 16);
        if (std::strlen(name) < 12 || end != hex + 8 || (name[8] != '.' && name[8] != '_')) continue;
        n += g_files.insert({static_cast<uint32_t>(h), dir + name}).second;  // the first one found wins
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return n;
}

// ---------------------------------------------------------------- recognising a sample by its sound
// The mixer finds most voices' samples through the engine's structures (dsmix.cpp SampleOf), but
// some (ambience loops, sounds of some objects) keep their data elsewhere. Those are recognised by
// what the engine put in the buffer: the game's own Data\Geb\<hash>.geb, whose PCM it copies in
// whole. Each original with a replacement gets a fingerprint (rate, channels, length, the first
// 4 KB and 1 KB from the middle), read on a thread of its own after the scan.
struct Print {
    uint32_t hash;
    uint64_t mid;
};
std::unordered_multimap<uint64_t, Print> g_prints;  // written by the indexer, read once g_printsReady
volatile LONG g_printsReady = 0;

uint64_t Fnv(const uint8_t* p, size_t n, uint64_t h = 1469598103934665603ull) {
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}
uint64_t Key(int rate, int ch, size_t bytes, const uint8_t* head, size_t headLen) {
    const uint64_t meta[3] = {static_cast<uint64_t>(rate), static_cast<uint64_t>(ch), static_cast<uint64_t>(bytes)};
    return Fnv(head, headLen, Fnv(reinterpret_cast<const uint8_t*>(meta), sizeof(meta)));
}
constexpr size_t kHead = 4096, kMid = 1024;
size_t MidAt(size_t bytes) { return bytes > kMid ? (bytes / 2) & ~static_cast<size_t>(3) : 0; }

bool ReadAt(HANDLE h, size_t at, uint8_t* p, size_t n) {
    LARGE_INTEGER o;
    o.QuadPart = static_cast<LONGLONG>(at);
    DWORD got = 0;
    return SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ::ReadFile(h, p, static_cast<DWORD>(n), &got, nullptr) && got == n;
}

uint16_t U16(const uint8_t* p);
uint32_t U32(const uint8_t* p);

// a PCM WAV's rate, channels, data offset and length (from its first bytes)
bool WavLayout(const uint8_t* b, size_t n, int& rate, int& ch, size_t& at, size_t& len) {
    if (n < 12 || std::memcmp(b, "RIFF", 4) || std::memcmp(b + 8, "WAVE", 4)) return false;
    rate = ch = 0;
    for (size_t p = 12; p + 8 <= n;) {
        const uint32_t l = U32(b + p + 4);
        if (!std::memcmp(b + p, "fmt ", 4) && p + 24 <= n) {
            if (U16(b + p + 8) != 1 || U16(b + p + 22) != 16) return false;  // the engine's: 16-bit PCM
            ch = U16(b + p + 10), rate = static_cast<int>(U32(b + p + 12));
        } else if (!std::memcmp(b + p, "data", 4)) {
            at = p + 8, len = l;
            return rate > 0 && ch > 0;
        }
        p += 8 + l + (l & 1);
    }
    return false;
}

DWORD WINAPI Indexer(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string dir(exe);
    dir = dir.substr(0, dir.find_last_of("\\/") + 1) + "Data\\Geb\\";
    const DWORD t0 = GetTickCount();
    int n = 0;
    std::vector<uint8_t> b(kHead + 256), mid(kMid);
    for (const auto& f : g_files) {
        char name[16];
        std::snprintf(name, sizeof(name), "%08x.geb", f.first);
        HANDLE h = CreateFileA((dir + name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        DWORD got = 0;
        int rate, ch;
        size_t at = 0, len = 0;
        if (::ReadFile(h, b.data(), static_cast<DWORD>(b.size()), &got, nullptr) && WavLayout(b.data(), got, rate, ch, at, len) && len) {
            const size_t head = len < kHead ? len : kHead;
            std::vector<uint8_t> hb(head);
            const size_t m = MidAt(len);
            if (ReadAt(h, at, hb.data(), head) && (!m || ReadAt(h, at + m, mid.data(), kMid))) {
                g_prints.insert({Key(rate, ch, len, hb.data(), head), {f.first, m ? Fnv(mid.data(), kMid) : 0}});
                ++n;
            }
        }
        CloseHandle(h);
    }
    InterlockedExchange(&g_printsReady, 1);
    if (verbose::On()) verbose::Log("sound", "hi-res: %d of the game's samples fingerprinted in %lu ms", n, GetTickCount() - t0);
    return 0;
}

// ---------------------------------------------------------------- loading off the game's thread
std::deque<uint32_t> g_queue;  // guarded by g_mu
HANDLE g_wake = nullptr;
void (*g_onLoaded)(uint32_t, std::shared_ptr<const Pcm>) = nullptr;
std::map<uint32_t, bool> g_queued;  // guarded by g_mu

DWORD WINAPI Loader(void*) {
    for (;;) {
        WaitForSingleObject(g_wake, INFINITE);
        for (;;) {
            uint32_t hash;
            {
                std::lock_guard<std::mutex> l(g_mu);
                if (g_queue.empty()) break;
                hash = g_queue.front();
                g_queue.pop_front();
            }
            std::shared_ptr<const Pcm> p = LoadAndCache(hash);
            {
                std::lock_guard<std::mutex> l(g_mu);
                g_queued.erase(hash);
            }
            if (p && g_onLoaded) g_onLoaded(hash, p);
        }
    }
}

// mods\sounds\<HASH>.wav first (every root in its order), then mods\data\Geb\<hash>.geb: the PC
// port keeps every sample a second time as a plain WAV in Data\Geb, under the same hash, and loads
// that into the voice's buffer, but with the original's rate and length (the sample header's), so
// a replacement .geb at another rate played at the wrong pitch and cut short. Through the mixer
// it plays at its own rate (mods.cpp hands the engine the original .geb in that case).
void Scan() {
    int sounds = 0, gebs = 0;
    for (const modroots::Root& r : modroots::Roots()) sounds += ScanDir(r.mods + "sounds\\", "*.wav");
    for (const modroots::Root& r : modroots::Roots()) gebs += ScanDir(r.mods + "data\\Geb\\", "*.geb");
    if (!g_files.empty()) {
        LOG("hisound: %d hi-res sound effect(s) in the mods' sounds folders, %d from data\\Geb", sounds, gebs);
        g_wake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (HANDLE t = CreateThread(nullptr, 0, Indexer, nullptr, 0, nullptr)) CloseHandle(t);
        if (HANDLE t = CreateThread(nullptr, 0, Loader, nullptr, 0, nullptr)) CloseHandle(t);
    }
}

uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t U32(const uint8_t* p) { return static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24); }

bool ReadAll(const std::string& path, std::vector<uint8_t>& b) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 44 && size.QuadPart < (256 << 20);
    if (ok) {
        b.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ::ReadFile(h, b.data(), static_cast<DWORD>(b.size()), &got, nullptr) && got == b.size();
    }
    CloseHandle(h);
    return ok;
}

// RIFF WAVE -> float, interleaved; PCM 8/16/24/32-bit, float 32/64, WAVE_FORMAT_EXTENSIBLE of those
bool Decode(const std::vector<uint8_t>& b, std::vector<float>& out, int& rate, int& ch) {
    if (b.size() < 12 || std::memcmp(&b[0], "RIFF", 4) || std::memcmp(&b[8], "WAVE", 4)) return false;
    uint16_t tag = 0, bits = 0, align = 0;
    const uint8_t* data = nullptr;
    size_t dataLen = 0;
    ch = 0, rate = 0;
    for (size_t p = 12; p + 8 <= b.size();) {
        const uint32_t len = U32(&b[p + 4]);
        const size_t body = p + 8, avail = len < b.size() - body ? len : b.size() - body;
        if (!std::memcmp(&b[p], "fmt ", 4) && avail >= 16) {
            tag = U16(&b[body]), ch = U16(&b[body + 2]), rate = static_cast<int>(U32(&b[body + 4]));
            align = U16(&b[body + 12]), bits = U16(&b[body + 14]);
            if (tag == 0xFFFE && avail >= 26) tag = U16(&b[body + 24]);
        } else if (!std::memcmp(&b[p], "data", 4)) {
            data = &b[body], dataLen = avail;
        }
        p = body + len + (len & 1);
    }
    if (!data || ch < 1 || ch > 8 || rate < 1000 || rate > 768000 || !align) return false;
    const bool pcm = tag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    const bool flt = tag == 3 && (bits == 32 || bits == 64);
    if (!pcm && !flt) return false;
    const size_t frames = dataLen / align, bytes = bits / 8;
    const int keep = ch > 2 ? 2 : ch;  // more than stereo: the front pair
    out.resize(frames * keep);
    for (size_t f = 0; f < frames; ++f)
        for (int c = 0; c < keep; ++c) {
            const uint8_t* s = data + f * align + c * bytes;
            float v = 0;
            if (flt && bits == 32) std::memcpy(&v, s, 4);
            else if (flt) { double d; std::memcpy(&d, s, 8); v = static_cast<float>(d); }
            else if (bits == 8) v = (s[0] - 128) / 128.0f;
            else if (bits == 16) v = static_cast<int16_t>(U16(s)) / 32768.0f;
            else if (bits == 24) v = static_cast<float>(static_cast<int32_t>(static_cast<uint32_t>(s[0]) << 8 | static_cast<uint32_t>(s[1]) << 16 | static_cast<uint32_t>(s[2]) << 24)) / 2147483648.0f;
            else v = static_cast<float>(static_cast<int32_t>(U32(s))) / 2147483648.0f;
            out[f * keep + c] = v;
        }
    ch = keep;
    return true;
}

std::shared_ptr<const Pcm> Load(const std::string& path) {
    std::vector<uint8_t> b;
    std::vector<float> f;
    int rate = 0, ch = 0;
    if (!ReadAll(path, b) || !Decode(b, f, rate, ch)) return nullptr;
    if (rate > 48000) f = resample::Offline(f, ch, rate, 48000), rate = 48000;  // the mixer's rate
    auto p = std::make_shared<Pcm>();
    p->rate = rate, p->ch = ch;
    p->s.resize(f.size());
    for (size_t i = 0; i < f.size(); ++i) {
        const float v = f[i] * 32767.0f;
        p->s[i] = static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : std::lround(v));
    }
    p->frames = p->s.size() / static_cast<size_t>(ch);
    return p;
}

size_t Bytes(const std::shared_ptr<const Pcm>& p) { return p ? p->s.size() * 2 + 64 : 64; }

}  // namespace

bool Has(uint32_t hash) {
    std::call_once(g_scanOnce, Scan);
    return g_files.count(hash) != 0;
}

std::shared_ptr<const Pcm> LoadAndCache(uint32_t hash) {
    {
        std::lock_guard<std::mutex> l(g_mu);
        auto it = g_cache.find(hash);
        if (it != g_cache.end()) {
            it->second.used = ++g_clock;
            return it->second.pcm;
        }
    }
    const std::string& path = g_files[hash];
    const DWORD t0 = GetTickCount();
    std::shared_ptr<const Pcm> p = Load(path);
    if (!p) LOG("hisound: %s not readable (PCM 8/16/24/32-bit or float WAV expected), the game's own sound plays", path.c_str());
    else if (verbose::On()) verbose::Log("sound", "hi-res %08X: %u Hz, %d ch, %.2f s, loaded in %lu ms", hash, static_cast<unsigned>(p->rate), p->ch, p->frames / static_cast<double>(p->rate), GetTickCount() - t0);
    std::lock_guard<std::mutex> l(g_mu);
    Entry& e = g_cache[hash];
    if (e.pcm || (!p && e.used)) {  // another thread loaded it meanwhile
        e.used = ++g_clock;
        return e.pcm;
    }
    e.pcm = p, e.used = ++g_clock;
    g_bytes += Bytes(p);
    // over the budget: drop the least recently played (a sound still playing keeps its copy alive)
    const size_t cap = static_cast<size_t>(g_cfg.soundCacheMB > 16 ? g_cfg.soundCacheMB : 16) << 20;
    while (g_bytes > cap && g_cache.size() > 1) {
        auto old = g_cache.end();
        for (auto i = g_cache.begin(); i != g_cache.end(); ++i)
            if (i->first != hash && (old == g_cache.end() || i->second.used < old->second.used)) old = i;
        if (old == g_cache.end()) break;
        g_bytes -= Bytes(old->second.pcm);
        g_cache.erase(old);
    }
    return p;
}

std::shared_ptr<const Pcm> Get(uint32_t hash) {
    if (!Has(hash)) return nullptr;
    return LoadAndCache(hash);
}

std::shared_ptr<const Pcm> Cached(uint32_t hash, bool load) {
    if (!Has(hash)) return nullptr;
    std::lock_guard<std::mutex> l(g_mu);
    auto it = g_cache.find(hash);
    if (it != g_cache.end()) {
        it->second.used = ++g_clock;
        return it->second.pcm;
    }
    if (load && g_wake && !g_queued.count(hash)) {
        g_queued[hash] = true;
        g_queue.push_back(hash);
        SetEvent(g_wake);
    }
    return nullptr;
}

bool Ready() { return g_printsReady != 0; }

void OnLoaded(void (*f)(uint32_t, std::shared_ptr<const Pcm>)) { g_onLoaded = f; }

uint32_t Identify(int rate, int ch, const uint8_t* pcm, size_t bytes) {
    if (!g_printsReady || !pcm || !bytes) return 0;
    const size_t head = bytes < kHead ? bytes : kHead, m = MidAt(bytes);
    const uint64_t mid = m ? Fnv(pcm + m, kMid) : 0;
    auto range = g_prints.equal_range(Key(rate, ch, bytes, pcm, head));
    for (auto i = range.first; i != range.second; ++i)
        if (i->second.mid == mid) return i->second.hash;
    return 0;
}

std::string PathOf(uint32_t hash) {
    if (!Has(hash)) return {};
    return g_files[hash];
}

int Count() {
    std::call_once(g_scanOnce, Scan);
    return static_cast<int>(g_files.size());
}

size_t CachedBytes() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_bytes;
}

}  // namespace hisound
