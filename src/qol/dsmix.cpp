// Software mixer for the game's sound effects: stereo panning and environment reverb.
//
// What the PC port does with its sounds (found for 0.25, docs/engine-notes.md "Sound"):
//   - Every effect, ambience and voice is a plain mono 16-bit DirectSound buffer (DSBCAPS_CTRLVOLUME |
//     CTRLFREQUENCY | LOCDEFER, no CTRL3D, no CTRLPAN). Bink's stream buffer is the only other one.
//   - The sound manager still computes the Xbox's per-voice speaker levels: left at voice +0x22 and
//     right at +0x2A (hundredths of dB; voices are 0x47 bytes from 0x922468), plus the two rear sends
//     at -6 dB. The port's volume function 0x679F50 then *averages* left and right into one
//     SetVolume: every sound plays in the middle, and a sound panned hard to one side comes out at
//     -50 dB instead of 0 dB on that side.
//   - The Xbox build loaded the DSP effects image (d:\dsstdfx.bin, with the I3DL2 reverb) but the
//     game never set a reverb environment, so neither version has reverb.
//
// ptlefix replaces 0x679F50 with a volume + pan pair (louder side's volume, the difference as pan),
// and, with [Audio] Mixer=1, gives the game buffers of its own instead of DirectSound's: they are
// mixed here (band-limited sinc resampling, resample.h; smoothed gains) into one 48 kHz stereo
// DirectSound stream, with a reverb send whose room follows the map (a table of environments per
// level, [Reverb] <map>=<preset> overrides; early reflections + FDN tail, reverb.h) and an underwater
// filter while Harry is diving. Bink's movie/music buffers stay DirectSound's, so music and movies
// are never reverberated.
//
// Hi-res effects (hisound.h): when a voice starts, the sample it plays is identified (the voice's
// sample stream points back to the resource that owns it, which carries the sample's hash); if
// mods\sounds\<hash>.wav exists, the mixer reads that file instead of the game's decoded copy, at the
// same position in time (the game's buffer still runs alongside, silent, for its play cursor, its
// end and its loops).
//
// [Audio] Mixer, Reverb, ReverbLevel (0..2), StereoPan, Underwater, HiResSounds, SoundCacheMB.
// [Debug] MixDump=<seconds> writes the first seconds of the mix in a map to mixdump.wav (to check the
// mixer without speakers).
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/verbose.h"
#include "../core/patch.h"
#include "hisound.h"
#include "modcheck.h"
#include "resample.h"
#include "reverb.h"
#include "ssao.h"

namespace headlook { bool HeadUnderMud(); }

namespace dsmix {
namespace {

constexpr int kRate = 48000;
constexpr int kBlock = 240;         // 5 ms
constexpr int kOutFrames = 4800;    // 100 ms ring
constexpr int kAheadFrames = 1920;  // keep 40 ms queued

CRITICAL_SECTION g_cs;
bool g_on = false, g_failed = false;
IDirectSoundBuffer* g_out = nullptr;
using CreateBuffer_t = HRESULT(STDMETHODCALLTYPE*)(IDirectSound8*, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER*, LPUNKNOWN);
CreateBuffer_t g_realCreate = nullptr;
IDirectSound8* g_ds = nullptr;
volatile bool g_stop = false;

struct Guard {
    Guard() { EnterCriticalSection(&g_cs); }
    ~Guard() { LeaveCriticalSection(&g_cs); }
};

float DbToLin(LONG hundredths) {
    if (hundredths <= -10000) return 0.0f;
    return std::pow(10.0f, hundredths / 2000.0f);
}

// ---------------------------------------------------------------- the game's buffers
class Buf;
std::vector<Buf*> g_bufs;
int g_peak = 0;
constexpr int kXfade = 480;  // hi-res crossfade: 10 ms at the mixer's rate
int g_hiresPlaying = 0;  // buffers reading a hi-res replacement (guarded by g_cs)
// A released buffer is kept for a while before it is freed: the engine can still touch one it has
// just released (a voice's volume through the voice table, a streaming voice writing into the
// region it locked). With DirectSound's own buffers that went unnoticed; with ours, freed at once,
// those writes landed in whatever the heap gave out next (the mixer's output buffer: a crash in
// the mixer thread at a level load).
void Retire(Buf* b);

class Buf final : public IDirectSoundBuffer8 {
public:
    LONG ref = 1;
    DWORD flags = 0;
    WAVEFORMATEX fmt = {};
    std::vector<uint8_t> data;
    size_t frames = 0;
    double pos = 0;  // frames
    bool playing = false, looping = false;
    DWORD freq = 0;  // 0: the format's rate
    LONG vol = 0, pan = 0;
    float gl = 0, gr = 0;  // gains used last block (ramped)
    bool fresh = true;
    // hi-res replacement: read at pos * repRatio instead of data
    std::shared_ptr<const hisound::Pcm> rep;
    uint32_t repHash = 0;  // the sample last identified on this buffer (0: none)
    uint32_t repWait = 0;  // its replacement is being read (hisound's loader thread)
    double repRatio = 1;
    int xfade = 0;  // frames left of the crossfade from the game's copy into the replacement
    // recognised by its contents (hisound::Identify): tried for these contents
    bool idTried = false;
    uint32_t idFirst = 0;
    size_t idBytes = 0;

    // IUnknown
    STDMETHOD(QueryInterface)(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirectSoundBuffer || riid == IID_IDirectSoundBuffer8) {
            *out = this;
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() override { return static_cast<ULONG>(InterlockedIncrement(&ref)); }
    STDMETHOD_(ULONG, Release)() override {
        const LONG r = InterlockedDecrement(&ref);
        if (r == 0) Retire(this);
        return static_cast<ULONG>(r < 0 ? 0 : r);
    }
    // IDirectSoundBuffer
    STDMETHOD(GetCaps)(LPDSBCAPS caps) override {
        if (!caps) return DSERR_INVALIDPARAM;
        caps->dwFlags = (flags & ~(DSBCAPS_LOCHARDWARE | DSBCAPS_LOCDEFER)) | DSBCAPS_LOCSOFTWARE;
        caps->dwBufferBytes = static_cast<DWORD>(data.size());
        caps->dwUnlockTransferRate = 0;
        caps->dwPlayCpuOverhead = 0;
        return DS_OK;
    }
    STDMETHOD(GetCurrentPosition)(LPDWORD play, LPDWORD write) override {
        Guard l;
        const DWORD p = static_cast<DWORD>(static_cast<size_t>(pos) * fmt.nBlockAlign) % std::max<DWORD>(1, static_cast<DWORD>(data.size()));
        if (play) *play = p;
        if (write) {
            // a block of the source ahead: what the next mix reads first
            const double rate = freq ? freq : fmt.nSamplesPerSec;
            const DWORD ahead = playing ? static_cast<DWORD>(rate * kBlock / kRate + 2) * fmt.nBlockAlign : 0;
            *write = (p + ahead) % std::max<DWORD>(1, static_cast<DWORD>(data.size()));
        }
        return DS_OK;
    }
    STDMETHOD(GetFormat)(LPWAVEFORMATEX f, DWORD size, LPDWORD written) override {
        if (written) *written = sizeof(WAVEFORMATEX);
        if (f) std::memcpy(f, &fmt, std::min<DWORD>(size, sizeof(WAVEFORMATEX)));
        return DS_OK;
    }
    STDMETHOD(GetVolume)(LPLONG v) override {
        if (v) *v = vol;
        return DS_OK;
    }
    STDMETHOD(GetPan)(LPLONG p) override {
        if (p) *p = pan;
        return DS_OK;
    }
    STDMETHOD(GetFrequency)(LPDWORD f) override {
        if (f) *f = freq ? freq : fmt.nSamplesPerSec;
        return DS_OK;
    }
    STDMETHOD(GetStatus)(LPDWORD s) override {
        if (!s) return DSERR_INVALIDPARAM;
        Guard l;
        *s = playing ? (DSBSTATUS_PLAYING | (looping ? DSBSTATUS_LOOPING : 0)) : 0;
        return DS_OK;
    }
    STDMETHOD(Initialize)(LPDIRECTSOUND, LPCDSBUFFERDESC) override { return DSERR_ALREADYINITIALIZED; }
    STDMETHOD(Lock)(DWORD off, DWORD bytes, LPVOID* p1, LPDWORD n1, LPVOID* p2, LPDWORD n2, DWORD fl) override {
        const DWORD size = static_cast<DWORD>(data.size());
        if (!size || !p1 || !n1) return DSERR_INVALIDPARAM;
        if (fl & DSBLOCK_FROMWRITECURSOR) GetCurrentPosition(nullptr, &off);
        if (fl & DSBLOCK_ENTIREBUFFER) bytes = size;
        if (off >= size || bytes > size) return DSERR_INVALIDPARAM;
        *p1 = data.data() + off;
        if (off + bytes <= size) {
            *n1 = bytes;
            if (p2) *p2 = nullptr;
            if (n2) *n2 = 0;
        } else {
            *n1 = size - off;
            if (p2) *p2 = data.data();
            if (n2) *n2 = bytes - (size - off);
        }
        return DS_OK;
    }
    STDMETHOD(Play)(DWORD, DWORD, DWORD fl) override {
        if (verbose::On() && !playing) verbose::Log("sound", "play %p%s (vol %ld, pan %ld, freq %lu)", static_cast<void*>(this), (fl & DSBPLAY_LOOPING) ? " looping" : "", static_cast<long>(vol), static_cast<long>(pan), static_cast<unsigned long>(freq));
        Guard l;
        if (!playing) fresh = true;
        playing = true;
        looping = (fl & DSBPLAY_LOOPING) != 0;
        int n = 0;
        for (Buf* b : g_bufs) n += b->playing ? 1 : 0;
        if (n > g_peak) {
            g_peak = n;
            if (n >= 32) LOG("dsmix: %d sounds playing at once (the engine's pool has 48 voices)", n);
        }
        return DS_OK;
    }
    STDMETHOD(SetCurrentPosition)(DWORD p) override {
        Guard l;
        if (fmt.nBlockAlign) pos = static_cast<double>(p / fmt.nBlockAlign);
        if (pos >= static_cast<double>(frames)) pos = 0;
        return DS_OK;
    }
    STDMETHOD(SetFormat)(LPCWAVEFORMATEX) override { return DSERR_INVALIDCALL; }
    STDMETHOD(SetVolume)(LONG v) override {
        vol = std::max<LONG>(-10000, std::min<LONG>(0, v));
        return DS_OK;
    }
    STDMETHOD(SetPan)(LONG p) override {
        pan = std::max<LONG>(-10000, std::min<LONG>(10000, p));
        return DS_OK;
    }
    STDMETHOD(SetFrequency)(DWORD f) override {
        freq = f == DSBFREQUENCY_ORIGINAL ? 0 : std::max<DWORD>(100, std::min<DWORD>(200000, f));
        return DS_OK;
    }
    STDMETHOD(Stop)() override {
        Guard l;
        playing = false;
        return DS_OK;
    }
    STDMETHOD(Unlock)(LPVOID, DWORD, LPVOID, DWORD) override { return DS_OK; }
    STDMETHOD(Restore)() override { return DS_OK; }
    // IDirectSoundBuffer8
    STDMETHOD(SetFX)(DWORD, LPDSEFFECTDESC, LPDWORD) override { return DSERR_CONTROLUNAVAIL; }
    STDMETHOD(AcquireResources)(DWORD, DWORD, LPDWORD) override { return DS_OK; }
    STDMETHOD(GetObjectInPath)(REFGUID, DWORD, REFGUID, LPVOID*) override { return DSERR_CONTROLUNAVAIL; }

    // the source frames i0 .. i0+kTaps-1 (both channels; mono copies left), wrapping when looping,
    // silent outside otherwise; from the hi-res replacement when there is one
    void Gather(long i0, float* l, float* r, bool& stereo, bool fromRep) const {
        const uint8_t* base;
        long n;
        int ch, bits;
        if (fromRep && rep) base = reinterpret_cast<const uint8_t*>(rep->s.data()), n = static_cast<long>(rep->frames), ch = rep->ch, bits = 16;
        else base = data.data(), n = static_cast<long>(frames), ch = fmt.nChannels, bits = fmt.wBitsPerSample;
        stereo = ch > 1;
        const int k = resample::kTaps;
        if (bits == 16 && i0 >= 0 && i0 + k <= n) {  // the common case: all inside
            const int16_t* p = reinterpret_cast<const int16_t*>(base) + static_cast<size_t>(i0) * ch;
            if (ch == 1) for (int j = 0; j < k; ++j) l[j] = p[j] * (1.0f / 32768);
            else for (int j = 0; j < k; ++j) l[j] = p[j * 2] * (1.0f / 32768), r[j] = p[j * 2 + 1] * (1.0f / 32768);
            return;
        }
        for (int j = 0; j < k; ++j) {
            long i = i0 + j;
            if (i < 0 || i >= n) {
                if (!looping || n <= 0) {
                    l[j] = r[j] = 0;
                    continue;
                }
                i = ((i % n) + n) % n;
            }
            if (bits == 16) {
                const int16_t* p = reinterpret_cast<const int16_t*>(base) + static_cast<size_t>(i) * ch;
                l[j] = p[0] * (1.0f / 32768);
                r[j] = ch > 1 ? p[1] * (1.0f / 32768) : l[j];
            } else {
                const uint8_t* p = base + static_cast<size_t>(i) * ch;
                l[j] = (p[0] - 128) / 128.0f;
                r[j] = ch > 1 ? (p[1] - 128) / 128.0f : l[j];
            }
        }
    }
};

std::vector<std::pair<DWORD, Buf*>> g_retired;  // (when, buffer), guarded by g_cs
void Retire(Buf* b) {
    std::vector<Buf*> drop;
    {
        Guard l;
        g_bufs.erase(std::remove(g_bufs.begin(), g_bufs.end(), b), g_bufs.end());
        b->playing = false;
        if (b->rep) b->rep.reset(), --g_hiresPlaying;
        const DWORD now = GetTickCount();
        for (size_t i = 0; i < g_retired.size();) {
            if (now - g_retired[i].first > 10000) drop.push_back(g_retired[i].second), g_retired.erase(g_retired.begin() + static_cast<std::ptrdiff_t>(i));
            else ++i;
        }
        g_retired.push_back({now, b});
    }
    for (Buf* d : drop) delete d;
}

// ---------------------------------------------------------------- reverb (reverb.h)
reverb::Fdn g_rev;
resample::Table g_kernel;

// ---------------------------------------------------------------- environments
// rt60: seconds the tail takes to fall 60 dB; hf: high-frequency decay time relative to it (stone and
// foliage soak up highs, ice reflects them); preMs: gap before the reverb; size: the room's scale
// (delay lengths, early echo spacing); early: level of the first reflections; wet: the send's level,
// set so each room is as loud overall as the old reverb's (tools/audio/audiotest.cpp works it out).
struct Env {
    const char* name;
    float rt60, hf, preMs, size, early, wet;
};
const Env kEnvs[] = {
    {"None", 0.3f, 0.5f, 0, 1.0f, 0.0f, 0.0f},
    {"Jungle", 1.1f, 0.35f, 18, 1.4f, 0.20f, 0.20f},
    {"Village", 0.9f, 0.50f, 12, 1.0f, 0.35f, 0.10f},
    {"Room", 0.6f, 0.60f, 5, 0.5f, 0.55f, 0.16f},
    {"Temple", 2.4f, 0.55f, 22, 1.6f, 0.45f, 0.25f},
    {"Cave", 3.0f, 0.45f, 28, 1.9f, 0.50f, 0.38f},
    {"Ice cave", 3.6f, 0.85f, 26, 1.8f, 0.55f, 0.37f},
    {"Canyon", 2.2f, 0.50f, 70, 2.4f, 0.70f, 0.22f},
    {"Underwater", 1.4f, 0.15f, 6, 0.8f, 0.20f, 0.58f},
};
constexpr int kEnvCount = sizeof(kEnvs) / sizeof(kEnvs[0]);
constexpr int kUnderwater = 8;
struct MapEnv {
    const char* map;
    int env;
};
// 1 Jungle, 2 Village, 3 Room, 4 Temple, 5 Cave, 6 Ice cave, 7 Canyon
const MapEnv kMaps[] = {
    {"a02", 1}, {"a03", 1}, {"a100", 1}, {"a70", 4}, {"a01", 4}, {"a50", 1}, {"a04", 4}, {"a202", 1}, {"m05", 2}, {"a63", 5},
    {"a14", 7}, {"a05", 4}, {"a55", 1}, {"b03", 4}, {"b01", 4}, {"b52", 2}, {"b60", 1}, {"b05", 2}, {"b62", 1}, {"b09", 2},
    {"b15", 2}, {"s50", 6}, {"s51", 7}, {"s57", 5}, {"s58", 7}, {"c06", 5}, {"c07", 5}, {"c09", 6}, {"c02", 4}, {"c01", 4},
    {"c53", 7}, {"s13", 6}, {"s14", 6}, {"s04", 4}, {"s01", 4}, {"s19", 7}, {"s06", 7}, {"s60", 6}, {"m01", 4}, {"b70", 5},
    {"b63", 2}, {"b04", 3}, {"a17", 4}, {"a53", 4}, {"a62", 4}, {"gym", 3},
};

std::string g_map;  // map the environment was picked for
int g_mapEnv = 0;   // its environment
int g_override = -1;  // F1: try an environment (-1: the map's)
float g_cur[6] = {0.3f, 0.5f, 0, 1.0f, 0, 0};  // rt60, hf, preMs, size, early, wet (smoothed)
float g_lp = 0, g_lpR = 0;          // underwater low-pass state
float g_uw = 0;                     // 0..1 underwater blend

std::string LoadedMap() {
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (!mgr || IsBadReadPtr(reinterpret_cast<void*>(mgr + 0x1C), 4)) return "";
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (!lvl || IsBadReadPtr(reinterpret_cast<void*>(lvl + 4), 4)) return "";
    const uintptr_t nm = *reinterpret_cast<const uintptr_t*>(lvl + 4);
    char b[32] = {};
    if (nm && !IsBadReadPtr(reinterpret_cast<void*>(nm), 1)) lstrcpynA(b, reinterpret_cast<const char*>(nm), sizeof(b));
    for (char* c = b; *c; ++c) *c = static_cast<char>(tolower(static_cast<unsigned char>(*c)));
    return b;
}
int EnvByName(const char* n) {
    for (int i = 0; i < kEnvCount; ++i)
        if (lstrcmpiA(kEnvs[i].name, n) == 0) return i;
    return -1;
}
int EnvForMap(const std::string& m) {
    char b[32];
    GetPrivateProfileStringA("Reverb", m.c_str(), "", b, sizeof(b), ConfigPath());
    if (b[0]) {
        const int e = EnvByName(b);
        if (e >= 0) return e;
    }
    for (const MapEnv& e : kMaps)
        if (m == e.map) return e.env;
    return m.empty() ? 0 : 1;  // any other map: outdoors
}
bool Underwater() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (!h || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return false;
    const int16_t st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
    // submerge (diving), swimufo (a level that starts with Harry under water), and sinking in mud or
    // quicksand once his head is under (headlook.cpp follows the head)
    const bool under = st == 89 || st == 111 || (st == 92 && headlook::HeadUnderMud());
    // 0.53: hit while under (an eel's shock, a hit, knocked back): those states are not swimming ones, and
    // the muffle dropped for their length; it stays until Harry is in a state of his own again
    static bool was = false;
    const bool hit = st == 32 || st == 33 || st == 34 || st == 35 || (st >= 129 && st <= 132) || (st >= 138 && st <= 140);
    if (hit && was) return true;
    was = under;
    return under;
}

// ---------------------------------------------------------------- the mixer
std::vector<float> g_mix;  // interleaved stereo, one block
std::vector<int16_t> g_dumpPcm;
size_t g_dumpWant = 0;

void WriteDump() {
    char path[MAX_PATH];
    lstrcpynA(path, ConfigPath(), MAX_PATH);
    char* s = std::strrchr(path, '\\');
    if (!s) return;
    lstrcpyA(s + 1, "mixdump.wav");
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    const uint32_t bytes = static_cast<uint32_t>(g_dumpPcm.size() * 2), riff = 36 + bytes, fmtLen = 16, rate = kRate, avg = kRate * 4;
    const uint16_t tag = 1, ch = 2, align = 4, bits = 16;
    std::fwrite("RIFF", 1, 4, f), std::fwrite(&riff, 4, 1, f), std::fwrite("WAVEfmt ", 1, 8, f), std::fwrite(&fmtLen, 4, 1, f);
    std::fwrite(&tag, 2, 1, f), std::fwrite(&ch, 2, 1, f), std::fwrite(&rate, 4, 1, f), std::fwrite(&avg, 4, 1, f);
    std::fwrite(&align, 2, 1, f), std::fwrite(&bits, 2, 1, f), std::fwrite("data", 1, 4, f), std::fwrite(&bytes, 4, 1, f);
    std::fwrite(g_dumpPcm.data(), 2, g_dumpPcm.size(), f);
    std::fclose(f);
    LOG("dsmix: %u s of mix written to mixdump.wav", static_cast<unsigned>(g_dumpPcm.size() / 2 / kRate));
}

void MixBlock(int16_t* out) {
    std::fill(g_mix.begin(), g_mix.end(), 0.0f);
    std::vector<float> send(kBlock, 0.0f);
    // environment: the map's (or the menu's try), underwater on top; parameters glide (~0.5 s)
    static DWORD lastMap = 0;
    const DWORD now = GetTickCount();
    if (now - lastMap > 500) {
        lastMap = now;
        const std::string m = LoadedMap();
        if (m != g_map) {
            g_map = m;
            g_mapEnv = EnvForMap(m);
            LOG("dsmix: map \"%s\": %s reverb", m.c_str(), kEnvs[g_mapEnv].name);
        }
    }
    const bool uw = g_cfg.underwaterFilter && !g_map.empty() && Underwater();
    int env = g_override >= 0 ? g_override : g_mapEnv;
    if (uw) env = kUnderwater;
    if (!g_cfg.reverb || g_map.empty()) env = uw ? kUnderwater : 0;
    const Env& e = kEnvs[env];
    // under the open sky (ssao.cpp measures how much of the view's top is sky or far away) the
    // room is mostly gone: less of it, shorter, fewer early echoes
    float openK = 1.0f, rtK = 1.0f;
    const float open = ssao::Openness();
    if (open >= 0 && env != 0 && !uw && g_cfg.reverbOpen) {
        const float o = open > 1 ? 1.0f : open;
        openK = 1.0f - 0.8f * o;
        rtK = 1.0f - 0.5f * o;
    }
    const float target[6] = {e.rt60 * rtK, e.hf, e.preMs, e.size, e.early * openK, e.wet * openK * std::max(0.0f, g_cfg.reverbLevel)};
    const float k = 1.0f - std::exp(-static_cast<float>(kBlock) / (0.25f * kRate));
    for (int i = 0; i < 6; ++i) g_cur[i] += (target[i] - g_cur[i]) * k;
    g_rev.Set({g_cur[0], g_cur[1], g_cur[2], g_cur[3], g_cur[4], 1.0f});
    g_uw += ((uw ? 1.0f : 0.0f) - g_uw) * k;

    {
        Guard l;
        for (Buf* b : g_bufs) {
            if (!b->playing || !b->frames) continue;
            // gains: DirectSound's volume and pan (pan > 0 turns the left side down)
            const float base = DbToLin(b->vol);
            const float tl = base * (b->pan > 0 ? DbToLin(-b->pan) : 1.0f), tr = base * (b->pan < 0 ? DbToLin(b->pan) : 1.0f);
            if (b->fresh) b->gl = tl, b->gr = tr, b->fresh = false;
            const float dl = (tl - b->gl) / kBlock, dr = (tr - b->gr) / kBlock;
            const double step = static_cast<double>(b->freq ? b->freq : b->fmt.nSamplesPerSec) / kRate;
            // the reverb hears distant sounds relatively louder than the direct sound (sqrt of the gain)
            float gl = b->gl, gr = b->gr;
            float sl[resample::kTaps], sr[resample::kTaps], c[resample::kTaps];
            for (int i = 0; i < kBlock; ++i) {
                float l = 0, r = 0;
                // the replacement, the game's copy, or (just after a replacement arrived) both, crossfading
                for (int src = b->rep ? 1 : 0; src >= 0; --src) {
                    if (src == 0 && b->rep && b->xfade <= 0) break;
                    const double at = src ? b->pos * b->repRatio : b->pos;  // where in the source
                    const long p0 = static_cast<long>(at);
                    g_kernel.At(static_cast<float>(at - p0), c);
                    bool stereo;
                    b->Gather(p0 - (resample::kTaps / 2 - 1), sl, sr, stereo, src == 1);
                    float sl0 = 0, sr0 = 0;
                    if (stereo) {
                        for (int j = 0; j < resample::kTaps; ++j) sl0 += sl[j] * c[j], sr0 += sr[j] * c[j];
                    } else {
                        for (int j = 0; j < resample::kTaps; ++j) sl0 += sl[j] * c[j];
                        sr0 = sl0;
                    }
                    float w = 1;
                    if (b->rep && b->xfade > 0) {
                        const float t = static_cast<float>(b->xfade) / kXfade;  // 1 -> 0
                        w = src ? 1 - t : t;
                    }
                    l += sl0 * w, r += sr0 * w;
                }
                if (b->xfade > 0) --b->xfade;
                g_mix[i * 2] += l * gl;
                g_mix[i * 2 + 1] += r * gr;
                send[i] += (l + r) * 0.5f * std::sqrt(std::max(gl, gr));
                gl += dl, gr += dr;
                b->pos += step;
                if (b->pos >= static_cast<double>(b->frames)) {
                    if (b->looping) {
                        b->pos -= static_cast<double>(b->frames);
                    } else {
                        b->playing = false;
                        b->pos = 0;
                        break;
                    }
                }
            }
            b->gl = tl, b->gr = tr;
        }
    }
    // reverb and the underwater muffle, then 16-bit
    const float wet = g_cur[5];
    const float lpA = 1.0f - std::exp(-2.0f * 3.14159265f * 700.0f / kRate);  // one-pole at 700 Hz
    for (int i = 0; i < kBlock; ++i) {
        float wl = 0, wr = 0;
        g_rev.Run(wet > 0.0005f ? send[i] : 0.0f, wl, wr);  // (silence keeps the tail decaying)
        float l = g_mix[i * 2] + wl * wet, r = g_mix[i * 2 + 1] + wr * wet;
        if (g_uw > 0.001f) {
            g_lp += (l - g_lp) * lpA;
            g_lpR += (r - g_lpR) * lpA;
            l = l + (g_lp * 0.9f - l) * g_uw;
            r = r + (g_lpR * 0.9f - r) * g_uw;
        } else {
            g_lp = l, g_lpR = r;
        }
        // soft limit above -1 dBFS
        auto lim = [](float v) { return std::fabs(v) < 0.89f ? v : (v > 0 ? 1.0f : -1.0f) * (0.89f + 0.11f * std::tanh((std::fabs(v) - 0.89f) / 0.11f)); };
        out[i * 2] = static_cast<int16_t>(std::lround(lim(l) * 32767.0f));
        out[i * 2 + 1] = static_cast<int16_t>(std::lround(lim(r) * 32767.0f));
    }
    if (g_dumpPcm.size() < g_dumpWant && !g_map.empty()) {  // from the first map on
        g_dumpPcm.insert(g_dumpPcm.end(), out, out + kBlock * 2);
        if (g_dumpPcm.size() >= g_dumpWant) WriteDump();
    }
}

DWORD WINAPI MixThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    g_mix.assign(kBlock * 2, 0.0f);
    g_rev.Init(kRate);
    g_kernel.Build();
    const DWORD bytesTotal = kOutFrames * 4, blockBytes = kBlock * 4;
    std::vector<int16_t> block(kBlock * 2);
    timeBeginPeriod(1);
    // the device's consumption is followed through its play cursor: mixed stays at most 40 ms
    // ahead of what it has played (an underrun skips ahead instead of piling up)
    DWORD lastPlay = 0, writePos = 0;
    uint64_t consumed = 0, mixed = 0;
    bool started = false;
    DWORD statT = GetTickCount();
    uint64_t statMixed = 0;
    // and never faster than the clock (a device without a real clock, e.g. Wine's ALSA null sink,
    // eats a stream several times faster than real time; the game's sounds must still last as long)
    LARGE_INTEGER qf, q0;
    QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&q0);
    for (;;) {
        if (g_stop) {  // the game is quitting
            g_out->Stop();
            return 0;
        }
        DWORD play = 0, wcur = 0;
        const HRESULT hr = g_out->GetCurrentPosition(&play, &wcur);
        if (hr == DSERR_BUFFERLOST) {
            g_out->Restore();
            Sleep(10);
            continue;
        }
        if (started) {
            consumed += (play + bytesTotal - lastPlay) % bytesTotal;
        } else {
            writePos = wcur;
        }
        lastPlay = play;
        LARGE_INTEGER qn;
        QueryPerformanceCounter(&qn);
        const uint64_t wall = static_cast<uint64_t>(static_cast<double>(qn.QuadPart - q0.QuadPart) / qf.QuadPart * kRate) * 4 + kAheadFrames * 4;
        while (mixed < consumed + kAheadFrames * 4 && mixed < wall) {
            if (mixed + blockBytes < consumed && mixed + blockBytes >= wall - kAheadFrames * 4) {
                // the device runs ahead of the clock: keep the clock's pace, write where it reads
                g_out->GetCurrentPosition(nullptr, &wcur);
                writePos = wcur;
                consumed = mixed;
            } else if (mixed + blockBytes < consumed) {  // fell behind: continue from the write cursor
                g_out->GetCurrentPosition(nullptr, &wcur);
                writePos = wcur;
                mixed = consumed;
            }
            MixBlock(block.data());
            void *p1, *p2;
            DWORD n1, n2;
            if (SUCCEEDED(g_out->Lock(writePos, blockBytes, &p1, &n1, &p2, &n2, 0))) {
                std::memcpy(p1, block.data(), n1);
                if (p2) std::memcpy(p2, reinterpret_cast<uint8_t*>(block.data()) + n1, n2);
                g_out->Unlock(p1, n1, p2, n2);
            }
            writePos = (writePos + blockBytes) % bytesTotal;
            mixed += blockBytes;
            if (!started) {
                started = true;
                g_out->Play(0, 0, DSBPLAY_LOOPING);
                g_out->GetCurrentPosition(&lastPlay, nullptr);
            }
        }
        const DWORD now = GetTickCount();
        if (now - statT >= 60000) {  // the device's pace, once a minute in the log
            LOG("dsmix: %.1f s mixed in %.1f s", (mixed - statMixed) / 4.0 / kRate, (now - statT) / 1000.0);
            statT = now;
            statMixed = mixed;
        }
        Sleep(2);
    }
}

bool StartOutput() {
    WAVEFORMATEX f = {};
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = 2;
    f.nSamplesPerSec = kRate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = 4;
    f.nAvgBytesPerSec = kRate * 4;
    DSBUFFERDESC d = {};
    d.dwSize = sizeof(d);
    d.dwFlags = DSBCAPS_GETCURRENTPOSITION2 | (g_cfg.backgroundAudio ? DSBCAPS_GLOBALFOCUS : 0);
    d.dwBufferBytes = kOutFrames * 4;
    d.lpwfxFormat = &f;
    if (FAILED(g_realCreate(g_ds, &d, &g_out, nullptr)) || !g_out) {
        LOG("dsmix: no output stream (DirectSound refused 48 kHz stereo), the game's own sound stays");
        return false;
    }
    void *p1, *p2;
    DWORD n1, n2;
    if (SUCCEEDED(g_out->Lock(0, 0, &p1, &n1, &p2, &n2, DSBLOCK_ENTIREBUFFER))) {
        std::memset(p1, 0, n1);
        g_out->Unlock(p1, n1, p2, n2);
    }
    g_dumpWant = static_cast<size_t>(GetPrivateProfileIntA("Debug", "MixDump", 0, ConfigPath())) * kRate * 2;
    HANDLE t = CreateThread(nullptr, 0, MixThread, nullptr, 0, nullptr);
    if (!t) return false;
    CloseHandle(t);
    LOG("dsmix: mixing the game's sounds (48 kHz stereo, reverb %s, panning %s)", g_cfg.reverb ? "on" : "off", g_cfg.stereoPan ? "on" : "off");
    return true;
}

// ---------------------------------------------------------------- stereo volume (replaces 0x679F50)
// cdecl(voice): the port averaged the left/right speaker levels into one volume. Now: the louder
// side as the volume, the difference as pan.
// ---------------------------------------------------------------- hi-res effects (hisound.h)
// A voice's sample stream (voice +0x04) sits inside the resource that loaded it: the dword 8 bytes
// before the stream points at that resource object, whose vtable at +0x08 is 0x8AF3AC, which points
// back at the stream at +0x1C and holds the sample's resource hash at +0x14. The stream itself
// starts with the sample's data size and rate, then its WAVEFORMATEX (Xbox ADPCM 0x69 or PCM).
bool SampleOf(const uint8_t* voice, uint32_t& hash, uint32_t& rate, size_t& frames) {
    uint32_t s;
    std::memcpy(&s, voice + 4, 4);
    if (s < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(s - 8), 8 + 0x14)) return false;
    const uint32_t owner = *reinterpret_cast<const uint32_t*>(s - 8);
    if (owner < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(owner), 0x20)) return false;
    const uint32_t* o = reinterpret_cast<const uint32_t*>(owner);
    if (o[0x08 / 4] != 0x008AF3AC || o[0x1C / 4] != s) return false;
    hash = o[0x14 / 4];
    const uint32_t* h = reinterpret_cast<const uint32_t*>(s);
    const uint32_t size = h[0];
    rate = h[1];
    const uint16_t tag = *reinterpret_cast<const uint16_t*>(s + 8), ch = *reinterpret_cast<const uint16_t*>(s + 10);
    if (!ch || ch > 2 || !rate) return false;
    if (tag == 0x69) frames = size / (36u * ch) * 64;
    else if (tag == 1) frames = size / (2u * ch);
    else return false;
    return true;
}

// the replacement takes over (under g_cs); a sound already under way crossfades into it
void UseHiRes(Buf* b, uint32_t hash, const std::shared_ptr<const hisound::Pcm>& pcm) {
    // the replacement's frames per original frame: its rate's ratio, or its length's when that is
    // within 3% (the upscaler kept the length: both stay in step to the end and around a loop)
    const double byRate = static_cast<double>(pcm->rate) / b->fmt.nSamplesPerSec;
    const double byLen = static_cast<double>(pcm->frames) / std::max<size_t>(1, b->frames);
    b->repRatio = std::fabs(byLen / byRate - 1) < 0.03 ? byLen : byRate;
    if (byLen < byRate * 0.97) {  // cut short: its end would be silence (said once per file)
        static std::vector<uint32_t> told;
        if (std::find(told.begin(), told.end(), hash) == told.end()) {
            told.push_back(hash);
            LOG("hisound: %s is %.0f%% shorter than the game's sample (%.2f s against %.2f s): its end is missing", hisound::PathOf(hash).c_str(),
                (1 - byLen / byRate) * 100, pcm->frames / static_cast<double>(pcm->rate), b->frames / static_cast<double>(b->fmt.nSamplesPerSec));
        }
    }
    b->repWait = 0;
    b->xfade = b->playing && b->pos > 0 ? kXfade : 0;
    if (!b->rep) ++g_hiresPlaying;
    b->rep = pcm;
    {
        char what[16];
        std::snprintf(what, sizeof(what), "%08X", hash);
        modcheck::Used(modcheck::kSound, what, hisound::PathOf(hash));
    }
    verbose::Log("sound", "hi-res %08X on %p (%u -> %u Hz, x%.4f%s)", hash, static_cast<void*>(b), static_cast<unsigned>(b->fmt.nSamplesPerSec),
                 static_cast<unsigned>(pcm->rate), b->repRatio, b->xfade ? ", faded in" : "");
}

// the loader thread read a replacement: the buffers waiting for it take it
void HiResLoaded(uint32_t hash, std::shared_ptr<const hisound::Pcm> pcm) {
    if (!pcm || !pcm->frames) return;
    Guard l;
    for (Buf* b : g_bufs)
        if (b->repWait == hash && b->repHash == hash) UseHiRes(b, hash, pcm);
}

void AttachHiRes(IDirectSoundBuffer* ib, const uint8_t* voice) {
    if (!g_on || !g_cfg.hiresSounds || !hisound::Count()) return;
    uint32_t hash = 0, rate = 0;
    size_t want = 0;
    const bool known = SampleOf(voice, hash, rate, want);  // most samples
    Guard l;
    Buf* b = nullptr;
    for (Buf* x : g_bufs)
        if (reinterpret_cast<IDirectSoundBuffer*>(x) == ib) b = x;
    if (!b) return;  // not ours
    if (!known) {
        // the rest by what the engine copied into the buffer (once per buffer and sample: the
        // buffer's first bytes tell when the engine put another sample in it)
        uint32_t first = 0;
        if (b->data.size() >= 4) std::memcpy(&first, b->data.data(), 4);
        if (b->idTried && b->idFirst == first && b->idBytes == b->data.size()) return;
        if (b->fmt.wBitsPerSample != 16) return;
        hash = hisound::Identify(static_cast<int>(b->fmt.nSamplesPerSec), b->fmt.nChannels, b->data.data(), b->data.size());
        if (hash || hisound::Ready()) b->idTried = true, b->idFirst = first, b->idBytes = b->data.size();
        if (!hash) return;
        rate = b->fmt.nSamplesPerSec, want = b->frames;
    }
    if (b->repHash == hash) return;  // already settled for this sample
    // a new sample on this buffer: the game's own until a replacement is found below
    b->repHash = hash;
    b->repWait = 0;
    if (b->rep) b->rep.reset(), --g_hiresPlaying;
    if (!hisound::Has(hash)) return;
    // the game's decoded copy has to be this sample, whole (not a stream fed in pieces)
    const size_t have = b->frames;
    if (b->fmt.nSamplesPerSec != rate || have + 64 < want || have > want + 64) {
        verbose::Log("sound", "hi-res %08X not used: buffer %u Hz %u frames, sample %u Hz %u frames", hash, static_cast<unsigned>(b->fmt.nSamplesPerSec),
                     static_cast<unsigned>(have), static_cast<unsigned>(rate), static_cast<unsigned>(want));
        return;
    }
    // from memory now, or read on the loader thread (the game's sound plays until then)
    if (std::shared_ptr<const hisound::Pcm> pcm = hisound::Cached(hash, true)) {
        if (pcm->frames) UseHiRes(b, hash, pcm);
    } else {
        b->repWait = hash;
    }
}

constexpr uintptr_t kVoices = 0x922468;
constexpr int kVoiceSize = 0x47;
void __cdecl VoiceVolume(int v) {
    uint8_t* p = reinterpret_cast<uint8_t*>(kVoices + static_cast<uintptr_t>(v) * kVoiceSize);
    IDirectSoundBuffer* b;
    LONG l, r;
    std::memcpy(&b, p + 0x12, 4);
    std::memcpy(&l, p + 0x22, 4);
    std::memcpy(&r, p + 0x2A, 4);
    if (!b) return;
    AttachHiRes(b, p);
    if (!g_cfg.stereoPan) {
        b->SetVolume((l + r) >> 1);  // the port's own behaviour
        return;
    }
    b->SetVolume(std::max(l, r));
    b->SetPan(std::max<LONG>(-10000, std::min<LONG>(10000, r - l)));
}

}  // namespace

// ---------------------------------------------------------------- public
void Install() {
    InitializeCriticalSection(&g_cs);
    hisound::OnLoaded(&HiResLoaded);
    if (patch::MatchesHex(0x679F50, "55 8B EC 83 EC 08 8B 45 08 6B C0 47") && patch::Jmp(0x679F50, reinterpret_cast<void*>(&VoiceVolume), 6))
        LOG("dsmix: stereo voice volume in place (panning %s)", g_cfg.stereoPan ? "on" : "off");
    else
        LOG("dsmix: voice volume code not as expected, sounds stay centred");
}

bool StereoBuffers() { return g_cfg.stereoPan; }

// the game's buffers (LOCDEFER, PCM, not primary/3D) become ours when the mixer is on; with it off
// they only get CTRLPAN added (for the stereo voice volume)
HRESULT Create(IDirectSound8* ds, LPCDSBUFFERDESC desc, LPDIRECTSOUNDBUFFER* out, LPUNKNOWN outer, CreateBuffer_t real, bool* handled) {
    *handled = false;
    if (!desc || !out || !desc->lpwfxFormat) return DS_OK;
    const bool game = (desc->dwFlags & DSBCAPS_LOCDEFER) && !(desc->dwFlags & (DSBCAPS_PRIMARYBUFFER | DSBCAPS_CTRL3D)) &&
                      desc->lpwfxFormat->wFormatTag == WAVE_FORMAT_PCM && (desc->lpwfxFormat->wBitsPerSample == 16 || desc->lpwfxFormat->wBitsPerSample == 8) &&
                      desc->lpwfxFormat->nChannels >= 1 && desc->lpwfxFormat->nChannels <= 2 && desc->dwBufferBytes > 0;
    if (!game) return DS_OK;
    if (g_cfg.audioMixer && !g_failed) {
        if (!g_on) {
            Guard l;
            if (!g_on && !g_failed) {
                g_ds = ds;
                g_realCreate = real;
                g_on = StartOutput();
                g_failed = !g_on;
            }
        }
        if (g_on) {
            Buf* b = new Buf();
            b->flags = desc->dwFlags;
            b->fmt = *desc->lpwfxFormat;
            b->fmt.cbSize = 0;
            b->data.assign(desc->dwBufferBytes, b->fmt.wBitsPerSample == 8 ? 0x80 : 0);
            b->frames = desc->dwBufferBytes / std::max<WORD>(1, b->fmt.nBlockAlign);
            {
                Guard l;
                g_bufs.push_back(b);
            }
            verbose::Log("sound", "buffer %p: %u Hz, %u ch, %u bit, %lu bytes, flags %08lX", static_cast<void*>(b), static_cast<unsigned>(b->fmt.nSamplesPerSec),
                         static_cast<unsigned>(b->fmt.nChannels), static_cast<unsigned>(b->fmt.wBitsPerSample), static_cast<unsigned long>(desc->dwBufferBytes),
                         static_cast<unsigned long>(desc->dwFlags));
            *out = reinterpret_cast<IDirectSoundBuffer*>(b);  // IDirectSoundBuffer8 extends it (same vtable start)
            *handled = true;
            return DS_OK;
        }
    }
    if (g_cfg.stereoPan && !(desc->dwFlags & DSBCAPS_CTRLPAN)) {
        DSBUFFERDESC d = *desc;
        d.dwFlags |= DSBCAPS_CTRLPAN;
        const HRESULT hr = real(ds, &d, out, outer);
        if (SUCCEEDED(hr)) {
            *handled = true;
            return hr;
        }
    }
    return DS_OK;
}

void Shutdown() {
    g_stop = true;
    Sleep(20);  // the mixer checks every couple of ms
}
bool Active() { return g_on; }
int Peak() { return g_peak; }
const char* EnvName() { return kEnvs[g_override >= 0 ? g_override : g_mapEnv].name; }
const char* MapName() { return g_map.c_str(); }
int EnvCount() { return kEnvCount; }
const char* EnvNameAt(int i) { return i >= 0 && i < kEnvCount ? kEnvs[i].name : "?"; }
int& Override() { return g_override; }
bool IsUnderwater() { return g_uw > 0.5f; }
// Harry diving in a level, read straight from his state (musicfx.cpp: any thread, mixer on or off)
bool HarryUnderwater() { return Underwater() && !LoadedMap().empty(); }
int HiResFound() { return g_on && g_cfg.hiresSounds ? hisound::Count() : 0; }
int HiResActive() { return g_hiresPlaying; }
float HiResMB() { return static_cast<float>(hisound::CachedBytes() / 1048576.0); }

}  // namespace dsmix
