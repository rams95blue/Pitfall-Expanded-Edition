// Movie and music replacements.
//
// The game plays its movies (Data\Smo\*.smo: the intros and the story cutscenes, 640x480) and its
// music (Data\Dee\<hash>.dee, audio-only) with RAD's Bink 1 (binkw32.dll), through 13 imports
// called from a small wrapper (0x6D06F0..0x6D09F0). The game itself only reads four fields of the
// Bink handle: Width (+0), Height (+4), Frames (+8) and FrameNum (+0xC, 1-based). A movie frame is
// drawn by BinkWait (busy-waited), BinkDoFrame, locking a texture of Width x Height made at open
// time and BinkCopyToBuffer(..., BINKSURFACE32 | BINKCOPYALL), then BinkNextFrame; the movie ends
// when FrameNum == Frames. The music loop does the same without the copy.
//
// Replacements live in Game\mods\movies\<name>.<ext> (movies: "001", "001b", "001c", "002"...) and
// Game\mods\music\<hash>.<ext> (music: the .dee file names). A movie's soundtrack alone can be
// replaced too: mods\movies\<name>.wav (.flac, .mp3, .m4a, .ogg, ...) plays instead of the audio of
// whatever shows the picture (the original, a .bik or a video file), on the same clock. Bink files (.bik/.smo/.dee) are given to
// the original Bink, at any resolution (the texture follows the file's size). Anything else
// (.mp4, .m4v, .mov, .wmv, .avi, .webm, .mkv, .mp3, .m4a, .wma, .wav, .flac) is played with Windows'
// Media Foundation behind a stand-in Bink handle: video converted to 32-bit BGRX by Media
// Foundation, audio played through waveOut, frames timed by the wall clock. If Media Foundation can't open the
// file, the original is played.
//
// The Bink imports are reached through jmp thunks (0x80DFB0..0x80DFF8); the import table is filled
// after ptlefix loads, so the thunks are redirected and the originals looked up in binkw32.dll.
#include <windows.h>
#include <d3d9.h>
#include <mmsystem.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/verbose.h"
#include "../core/patch.h"
#include "../core/modroots.h"
#include "modcheck.h"
#include "musicfx.h"
#include "cinema.h"
#include "diag.h"

namespace cutscenes {
bool Movies();
bool KeyDown();
}  // namespace cutscenes

namespace movies {
namespace {

// ---------------------------------------------------------------- the original Bink
struct Bink {
    void*(WINAPI* Open)(const char*, unsigned) = nullptr;
    void(WINAPI* SetVideoOnOff)(void*, int) = nullptr;
    void(WINAPI* SetPan)(void*, unsigned, int) = nullptr;
    void(WINAPI* SetVolume)(void*, unsigned, int) = nullptr;
    int(WINAPI* Wait)(void*) = nullptr;
    void(WINAPI* Goto)(void*, unsigned, int) = nullptr;
    void(WINAPI* NextFrame)(void*) = nullptr;
    void(WINAPI* Close)(void*) = nullptr;
    int(WINAPI* Pause)(void*, int) = nullptr;
    int(WINAPI* CopyToBuffer)(void*, void*, int, unsigned, unsigned, unsigned, unsigned) = nullptr;
    int(WINAPI* DoFrame)(void*) = nullptr;
    int(WINAPI* SetSoundOnOff)(void*, int) = nullptr;
} g_bink;

bool LoadBink() {
    static bool done = false, ok = false;
    if (done) return ok;
    done = true;
    HMODULE m = GetModuleHandleA("binkw32.dll");
    if (!m) m = LoadLibraryA("binkw32.dll");
    if (!m) return false;
#define GETB(f, n) g_bink.f = reinterpret_cast<decltype(g_bink.f)>(GetProcAddress(m, n))
    GETB(Open, "_BinkOpen@8");
    GETB(SetVideoOnOff, "_BinkSetVideoOnOff@8");
    GETB(SetPan, "_BinkSetPan@12");
    GETB(SetVolume, "_BinkSetVolume@12");
    GETB(Wait, "_BinkWait@4");
    GETB(Goto, "_BinkGoto@12");
    GETB(NextFrame, "_BinkNextFrame@4");
    GETB(Close, "_BinkClose@4");
    GETB(Pause, "_BinkPause@8");
    GETB(CopyToBuffer, "_BinkCopyToBuffer@28");
    GETB(DoFrame, "_BinkDoFrame@4");
    GETB(SetSoundOnOff, "_BinkSetSoundOnOff@8");
#undef GETB
    ok = g_bink.Open && g_bink.Wait && g_bink.DoFrame && g_bink.NextFrame && g_bink.Close && g_bink.CopyToBuffer;
    return ok;
}

std::string g_gameDir;

// ---------------------------------------------------------------- Media Foundation (loaded on demand)
struct Mf {
    HRESULT(WINAPI* Startup)(ULONG, DWORD) = nullptr;
    HRESULT(WINAPI* CreateMediaType)(IMFMediaType**) = nullptr;
    HRESULT(WINAPI* CreateAttributes)(IMFAttributes**, UINT32) = nullptr;
    HRESULT(WINAPI* CreateReader)(LPCWSTR, IMFAttributes*, IMFSourceReader**) = nullptr;
} g_mf;

bool LoadMf() {
    static bool done = false, ok = false;
    if (done) return ok;
    done = true;
    HMODULE plat = LoadLibraryA("mfplat.dll"), rw = LoadLibraryA("mfreadwrite.dll");
    if (!plat || !rw) {
        LOG("movies: Media Foundation not available (mfplat/mfreadwrite missing)");
        return false;
    }
    g_mf.Startup = reinterpret_cast<decltype(g_mf.Startup)>(GetProcAddress(plat, "MFStartup"));
    g_mf.CreateMediaType = reinterpret_cast<decltype(g_mf.CreateMediaType)>(GetProcAddress(plat, "MFCreateMediaType"));
    g_mf.CreateAttributes = reinterpret_cast<decltype(g_mf.CreateAttributes)>(GetProcAddress(plat, "MFCreateAttributes"));
    g_mf.CreateReader = reinterpret_cast<decltype(g_mf.CreateReader)>(GetProcAddress(rw, "MFCreateSourceReaderFromURL"));
    if (!g_mf.Startup || !g_mf.CreateMediaType || !g_mf.CreateAttributes || !g_mf.CreateReader) return false;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // fails harmlessly if this thread already chose
    ok = SUCCEEDED(g_mf.Startup(MF_VERSION, MFSTARTUP_FULL));
    if (!ok) LOG("movies: MFStartup failed");
    return ok;
}

template <class T>
void Release(T*& p) {
    if (p) p->Release(), p = nullptr;
}

// ---------------------------------------------------------------- the stand-in player
constexpr uint32_t kMagic = 0x45454D56;  // "VMEE"

struct Frame {
    LONGLONG pts = 0;  // 100 ns
    std::vector<uint8_t> px;
};

struct Player;

// The handle the game sees: Bink's first four fields, then room, then ours.
struct FakeBink {
    uint32_t width, height, frames, frameNum;
    uint32_t pad[60];
    uint32_t magic;
    Player* p;
};

struct Player {
    IMFSourceReader* reader = nullptr;
    bool hasVideo = false, hasAudio = false;
    bool noAudio = false;  // a separate soundtrack replaces this file's audio
    uint32_t w = 4, h = 4;
    LONG stride = 0;
    GUID format = {};
    double fps = 15.0;
    LONGLONG duration = 0;

    // video
    std::mutex mu;
    std::deque<Frame> queue;
    Frame current;
    bool videoEnd = false, audioEnd = false;
    double decodedEnd = 0;  // stream time up to which samples were decoded (s)

    // audio
    HWAVEOUT wo = nullptr;
    WAVEFORMATEX wf = {};
    musicfx::State muffle;  // the underwater filter (musicfx.cpp)
    std::deque<WAVEHDR*> headers;
    std::atomic<int> volume{32768};  // Bink's: 32768 = normal
    LONGLONG audioBase = 0;          // stream time of the first byte sent to waveOut since the last seek
    uint64_t bytesQueued = 0;

    // clock without audio
    LARGE_INTEGER qpf = {}, start = {};
    double pausedAt = -1, offset = 0;
    bool paused = false;
    bool started = false;  // the clock and the sound start with the game's first Wait/DoFrame

    void Start() {
        if (started) return;
        started = true;
        ResetClock(0);
        if (wo && !paused) waveOutRestart(wo);
    }

    HANDLE thread = nullptr;
    std::atomic<bool> stop{false};
    std::atomic<bool> seeking{false};
    std::mutex readerMu;          // the source reader is used by one thread at a time
    std::atomic<int> generation{0};  // bumped by Seek: samples read before it are dropped

    // seconds of stream time shown now. The wall clock is the master: waveOut positions are not
    // trustworthy everywhere (a missing or virtual device consumes buffers instantly), and over the
    // length of a cutscene the sound card's clock and the PC's differ by far less than a frame.
    double Clock() {
        if (paused) return pausedAt;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        return (now.QuadPart - start.QuadPart) / static_cast<double>(qpf.QuadPart) + offset;
    }

    void ResetClock(double at) {
        QueryPerformanceCounter(&start);
        offset = at;
        if (paused) pausedAt = at;
    }

    void FreeDone(bool all) {
        while (!headers.empty() && (all || (headers.front()->dwFlags & WHDR_DONE))) {
            WAVEHDR* hd = headers.front();
            headers.pop_front();
            waveOutUnprepareHeader(wo, hd, sizeof(*hd));
            delete[] hd->lpData;
            delete hd;
        }
    }

    void PlayPcm(const uint8_t* data, DWORD n) {
        if (!wo || !n) return;
        WAVEHDR* hd = new WAVEHDR();
        hd->lpData = new char[n];
        hd->dwBufferLength = n;
        // volume: Bink's track volume times the master volume
        const float g = volume.load() / 32768.0f * (g_cfg.masterVolume / 100.0f);
        const auto* in = reinterpret_cast<const int16_t*>(data);
        auto* out = reinterpret_cast<int16_t*>(hd->lpData);
        for (DWORD i = 0; i < n / 2; ++i) {
            const float v = in[i] * g;
            out[i] = static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        musicfx::Process(muffle, out, n / wf.nBlockAlign, wf.nChannels, static_cast<int>(wf.nSamplesPerSec));  // underwater
        waveOutPrepareHeader(wo, hd, sizeof(*hd));
        waveOutWrite(wo, hd, sizeof(*hd));
        headers.push_back(hd);
        bytesQueued += n;
    }

    // seconds of audio queued ahead of what is heard
    double AudioAhead() {
        if (!wo) return 0;
        MMTIME t = {};
        t.wType = TIME_BYTES;
        waveOutGetPosition(wo, &t, sizeof(t));
        return (static_cast<double>(bytesQueued) - t.u.cb) / wf.nAvgBytesPerSec;
    }

    // decoded picture -> BGRX rows, top-down
    void Convert(const uint8_t* p, DWORD len, uint8_t* out) {
        if (format == MFVideoFormat_RGB32) {
            const LONG st = stride ? stride : static_cast<LONG>(w * 4);
            for (uint32_t y = 0; y < h; ++y) {
                const LONG row = st > 0 ? static_cast<LONG>(y) : static_cast<LONG>(h - 1 - y);  // negative: bottom-up
                const size_t off = static_cast<size_t>(row) * static_cast<size_t>(st > 0 ? st : -st);
                if (off + w * 4 <= len) std::memcpy(out + static_cast<size_t>(y) * w * 4, p + off, w * 4);
            }
            return;
        }
        // planar / packed YUV, BT.601 limited range (what video decoders give for SD and most HD files)
        const size_t ys = stride > 0 ? static_cast<size_t>(stride) : w;
        auto put = [&](uint8_t* o, int Y, int U, int V) {
            const int c = (Y - 16) * 298, d = U - 128, e = V - 128;
            auto clip = [](int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); };
            o[0] = clip((c + 516 * d + 128) >> 8);
            o[1] = clip((c - 100 * d - 208 * e + 128) >> 8);
            o[2] = clip((c + 409 * e + 128) >> 8);
            o[3] = 255;
        };
        if (format == MFVideoFormat_YUY2) {
            const size_t st = stride > 0 ? static_cast<size_t>(stride) : w * 2;
            for (uint32_t y = 0; y < h; ++y) {
                const uint8_t* r = p + y * st;
                if ((y + 1) * st > len) break;
                for (uint32_t x = 0; x + 1 < w; x += 2) {
                    put(out + (static_cast<size_t>(y) * w + x) * 4, r[x * 2], r[x * 2 + 1], r[x * 2 + 3]);
                    put(out + (static_cast<size_t>(y) * w + x + 1) * 4, r[x * 2 + 2], r[x * 2 + 1], r[x * 2 + 3]);
                }
            }
            return;
        }
        // the decoder's buffer may pad the height to a multiple of 16
        size_t hy = h;
        while (hy % 16 && ys * (hy + 1) * 3 / 2 <= len) ++hy;
        if (ys * hy * 3 / 2 > len) hy = h;
        const uint8_t* Yp = p;
        const uint8_t* C = p + ys * hy;
        const bool nv12 = format == MFVideoFormat_NV12;
        const bool yv12 = format == MFVideoFormat_YV12;
        const size_t cs = ys / 2;
        const uint8_t* Up = yv12 ? C + cs * (hy / 2) : C;
        const uint8_t* Vp = yv12 ? C : C + cs * (hy / 2);
        if (ys * hy + (nv12 ? ys * ((h + 1) / 2) : 2 * cs * ((h + 1) / 2)) > len) return;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                int U, V;
                if (nv12) U = C[(y / 2) * ys + (x & ~1u)], V = C[(y / 2) * ys + (x & ~1u) + 1];
                else U = Up[(y / 2) * cs + x / 2], V = Vp[(y / 2) * cs + x / 2];
                put(out + (static_cast<size_t>(y) * w + x) * 4, Yp[y * ys + x], U, V);
            }
    }

    void Decode() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (!stop) {
            if (seeking) {
                Sleep(1);
                continue;
            }
            bool needVideo, needAudio;
            {
                std::lock_guard<std::mutex> l(mu);
                FreeDone(false);
                needVideo = hasVideo && !videoEnd && queue.size() < 4;
                needAudio = hasAudio && !audioEnd && AudioAhead() < 0.5;
            }
            if (!needVideo && !needAudio) {
                Sleep(2);
                continue;
            }
            const DWORD stream = needVideo && !needAudio ? MF_SOURCE_READER_FIRST_VIDEO_STREAM
                                 : needAudio && !needVideo ? MF_SOURCE_READER_FIRST_AUDIO_STREAM
                                                           : MF_SOURCE_READER_ANY_STREAM;
            DWORD idx = 0, flags = 0;
            LONGLONG ts = 0;
            IMFSample* s = nullptr;
            const int gen = generation;
            HRESULT rhr;
            {
                std::lock_guard<std::mutex> rl(readerMu);
                rhr = reader->ReadSample(stream, 0, &idx, &flags, &ts, &s);
            }
            if (gen != generation) {  // a seek came in meanwhile
                if (s) s->Release();
                continue;
            }
            if (FAILED(rhr)) {
                LOG("movies: decoding stopped (0x%08lX)", static_cast<unsigned long>(rhr));
                std::lock_guard<std::mutex> l(mu);
                videoEnd = audioEnd = true;
                break;
            }
            IMFMediaType* mt = nullptr;
            GUID major = {};
            std::unique_lock<std::mutex> rl(readerMu);
            const HRESULT th = reader->GetCurrentMediaType(idx, &mt);
            rl.unlock();
            if (SUCCEEDED(th)) {
                mt->GetGUID(MF_MT_MAJOR_TYPE, &major);
                mt->Release();
            }
            const bool isVideo = major == MFMediaType_Video;
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                std::lock_guard<std::mutex> l(mu);
                (isVideo ? videoEnd : audioEnd) = true;
            }
            if (!s) continue;
            {
                LONGLONG dur = 0;
                s->GetSampleDuration(&dur);
                std::lock_guard<std::mutex> l(mu);
                const double end = (ts + (dur > 0 ? dur : 0)) / 1e7;
                if (end > decodedEnd) decodedEnd = end;
            }
            IMFMediaBuffer* b = nullptr;
            if (SUCCEEDED(s->ConvertToContiguousBuffer(&b))) {
                BYTE* p = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(b->Lock(&p, nullptr, &len))) {
                    std::lock_guard<std::mutex> l(mu);
                    if (gen != generation) {
                        // seeked while converting: drop it
                    } else if (isVideo) {
                        Frame f;
                        f.pts = ts;
                        f.px.resize(static_cast<size_t>(w) * h * 4);
                        Convert(p, len, f.px.data());
                        queue.push_back(std::move(f));
                    } else {
                        PlayPcm(p, len);
                    }
                    b->Unlock();
                }
                b->Release();
            }
            s->Release();
        }
        CoUninitialize();
    }
    static DWORD WINAPI ThreadProc(void* self) {
        static_cast<Player*>(self)->Decode();
        return 0;
    }

    bool Open(const std::string& path) {
        if (!LoadMf()) return false;
        wchar_t wpath[MAX_PATH * 2];
        MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, wpath, MAX_PATH * 2);
        IMFAttributes* attr = nullptr;
        g_mf.CreateAttributes(&attr, 2);
        if (attr) attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        HRESULT hr = g_mf.CreateReader(wpath, attr, &reader);
        Release(attr);
        if (FAILED(hr) || !reader) {
            LOG("movies: Media Foundation can't open %s (0x%08lX)", path.c_str(), static_cast<unsigned long>(hr));
            return false;
        }
        // video -> RGB32 (Media Foundation's video processor converts); where it can't (Wine), take
        // NV12 / I420 / YV12 / YUY2 and convert here
        static const GUID* kFormats[] = {&MFVideoFormat_RGB32, &MFVideoFormat_NV12, &MFVideoFormat_I420, &MFVideoFormat_IYUV,
                                         &MFVideoFormat_YV12, &MFVideoFormat_YUY2};
        for (const GUID* g : kFormats) {
            IMFMediaType* t = nullptr;
            g_mf.CreateMediaType(&t);
            t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            t->SetGUID(MF_MT_SUBTYPE, *g);
            hasVideo = SUCCEEDED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t));
            Release(t);
            if (hasVideo) {
                format = *g;
                break;
            }
        }
        if (hasVideo) {
            IMFMediaType* cur = nullptr;
            if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur))) {
                UINT64 v = 0;
                if (SUCCEEDED(cur->GetUINT64(MF_MT_FRAME_SIZE, &v))) w = static_cast<uint32_t>(v >> 32), h = static_cast<uint32_t>(v);
                if (SUCCEEDED(cur->GetUINT64(MF_MT_FRAME_RATE, &v)) && static_cast<uint32_t>(v))
                    fps = static_cast<double>(v >> 32) / static_cast<uint32_t>(v);
                UINT32 st = 0;
                if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) stride = static_cast<LONG>(st);
                cur->Release();
            }
            if (!w || !h) hasVideo = false;
        } else {
            IMFMediaType* nat = nullptr;
            GUID sub = {};
            if (SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nat))) {
                nat->GetGUID(MF_MT_SUBTYPE, &sub);
                nat->Release();
                LOG("movies: no usable video output for %s (native format %08lX)", path.c_str(), static_cast<unsigned long>(sub.Data1));
            }
            reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        }
        if (hasVideo) reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
        // audio -> 16-bit PCM
        IMFMediaType* t = nullptr;
        g_mf.CreateMediaType(&t);
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        hasAudio = !noAudio && SUCCEEDED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, t));
        Release(t);
        if (noAudio) reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, FALSE);
        if (hasAudio) {
            reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
            IMFMediaType* cur = nullptr;
            UINT32 ch = 2, rate = 44100;
            if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &cur))) {
                cur->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                cur->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
                cur->Release();
            }
            wf.wFormatTag = WAVE_FORMAT_PCM;
            wf.nChannels = static_cast<WORD>(ch);
            wf.nSamplesPerSec = rate;
            wf.wBitsPerSample = 16;
            wf.nBlockAlign = static_cast<WORD>(ch * 2);
            wf.nAvgBytesPerSec = rate * ch * 2;
            if (waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
                wo = nullptr;
                hasAudio = false;
                reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, FALSE);
            } else {
                waveOutPause(wo);  // queued sound waits for Start()
            }
        }
        if (!hasVideo && !hasAudio) {
            Release(reader);
            return false;
        }
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv)) && pv.vt == VT_UI8)
            duration = static_cast<LONGLONG>(pv.uhVal.QuadPart);
        PropVariantClear(&pv);
        if (!hasVideo) fps = 15.0, w = h = 4;  // like the game's own audio-only Bink files
        QueryPerformanceFrequency(&qpf);
        ResetClock(0);
        thread = CreateThread(nullptr, 0, ThreadProc, this, 0, nullptr);
        return true;
    }

    void Close() {
        stop = true;
        if (thread) WaitForSingleObject(thread, 3000), CloseHandle(thread), thread = nullptr;
        if (wo) {
            waveOutReset(wo);
            FreeDone(true);
            waveOutClose(wo);
            wo = nullptr;
        }
        Release(reader);
    }

    void Seek(double sec) {
        seeking = true;
        std::lock_guard<std::mutex> rl(readerMu);
        ++generation;
        std::lock_guard<std::mutex> l(mu);
        PROPVARIANT pv;
        PropVariantInit(&pv);
        pv.vt = VT_I8;
        pv.hVal.QuadPart = static_cast<LONGLONG>(sec * 1e7);
        reader->SetCurrentPosition(GUID_NULL, pv);
        queue.clear();
        videoEnd = audioEnd = false;
        decodedEnd = 0;
        if (wo) {
            waveOutReset(wo);
            FreeDone(true);
            bytesQueued = 0;
            audioBase = pv.hVal.QuadPart;
            if (paused || !started) waveOutPause(wo);
        }
        ResetClock(sec);
        seeking = false;
    }

    void SetPaused(bool on) {
        if (on == paused) return;
        if (on) pausedAt = Clock();
        paused = on;
        if (wo && started) on ? waveOutPause(wo) : waveOutRestart(wo);
        if (!on) ResetClock(pausedAt);
    }
};

std::mutex g_handlesMu;
std::set<void*> g_fakes;
std::set<void*> g_story;  // handles of Data\Smo movies (skippable story cutscenes)
// Closed replacement handles. The game's music thread can still call BinkWait/DoFrame on a music
// handle another thread has just closed; for a real Bink that call is harmless in practice, but a
// closed replacement handed on to binkw32 crashed it (BinkWait reading +0x2F8 of our block). Their
// blocks are kept (a few hundred bytes per closed track), so the address is never reused and calls
// on it stay no-ops.
std::set<void*> g_dead;

FakeBink* Fake(void* h) {
    if (!h) return nullptr;
    std::lock_guard<std::mutex> l(g_handlesMu);
    return g_fakes.count(h) ? static_cast<FakeBink*>(h) : nullptr;
}
bool Dead(void* h) {
    std::lock_guard<std::mutex> l(g_handlesMu);
    return g_dead.count(h) != 0;
}

// ---------------------------------------------------------------- replacement lookup
bool Exists(const std::string& p) {
    const DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

// for F1 > Mods: music (Data\Dee) or a movie, and the file's name without its folder
modcheck::Kind Kind(const char* name) {
    const std::string n = Lower(name);
    return n.size() > 4 && n.compare(n.size() - 4, 4, ".dee") == 0 ? modcheck::kMusic : modcheck::kMovie;
}
std::string ShortName(const char* name) {
    std::string n = name;
    const size_t s = n.find_last_of("\\/");
    return s == std::string::npos ? n : n.substr(s + 1);
}

// -> replacement path (empty: none)
std::string FindReplacement(const char* name, bool* isBink) {
    if (!name || !g_cfg.mods) return {};
    std::string n = Lower(name);
    for (char& c : n) c = c == '/' ? '\\' : c;
    const size_t slash = n.find_last_of('\\');
    std::string file = slash == std::string::npos ? n : n.substr(slash + 1);
    const size_t dot = file.find_last_of('.');
    const std::string ext = dot == std::string::npos ? "" : file.substr(dot);
    const std::string base = dot == std::string::npos ? file : file.substr(0, dot);
    const bool music = ext == ".dee";
    const std::string dir = music ? "music\\" : "movies\\";
    // the Xbox prototype's intro reel and title loop ([System] TitleScreen=1; the launcher's Xbox
    // import makes them): Data\Smo\003 is the reel that ends on the logo, 004 the title loop behind
    // "Press ... to begin"
    // ([System] TitleScreen=4, the player's own title: intro_custom / title_custom movies when there)
    if (!music && (base == "003" || base == "004") && (g_cfg.titleScreen == 1 || g_cfg.titleScreen == 4)) {
        const std::string stem = std::string(base == "003" ? "intro_" : "title_") + (g_cfg.titleScreen == 1 ? "xbox" : "custom");
        for (const char* e : {".mp4", ".avi"})
            if (Exists(g_gameDir + "mods\\ports\\" + stem + e)) return *isBink = false, g_gameDir + "mods\\ports\\" + stem + e;
    }
    static const char* kBink[] = {".bik", ".smo", ".dee"};
    static const char* kMovie[] = {".mp4", ".m4v", ".mov", ".wmv", ".avi", ".webm", ".mkv"};
    static const char* kMusic[] = {".mp3", ".m4a", ".aac", ".wma", ".wav", ".flac", ".mp4", ".webm", ".ogg", ".opus"};
    // the loose folders first, then the mod packs in their order (a pack's Bink file still loses to
    // a looser video file of a higher root)
    for (const modroots::Root& r : modroots::Roots()) {
        for (const char* e : kBink)
            if (Exists(r.mods + dir + base + e)) return *isBink = true, r.mods + dir + base + e;
        if (music) {
            for (const char* e : kMusic)
                if (Exists(r.mods + dir + base + e)) return *isBink = false, r.mods + dir + base + e;
        } else {
            for (const char* e : kMovie)
                if (Exists(r.mods + dir + base + e)) return *isBink = false, r.mods + dir + base + e;
        }
    }
    return {};
}

// a movie's separate soundtrack: mods\movies\<name>.wav (.flac, .mp3, ...) next to (or instead of) a
// replacement video; it plays in place of the movie's own audio, whatever plays the picture
std::string FindSoundtrack(const char* name) {
    if (!name || !g_cfg.mods) return {};
    std::string n = Lower(name);
    for (char& c : n) c = c == '/' ? '\\' : c;
    const size_t slash = n.find_last_of('\\');
    std::string file = slash == std::string::npos ? n : n.substr(slash + 1);
    const size_t dot = file.find_last_of('.');
    if (dot != std::string::npos && file.substr(dot) == ".dee") return {};  // music: FindReplacement
    const std::string base = dot == std::string::npos ? file : file.substr(0, dot);
    static const char* kAudio[] = {".wav", ".flac", ".mp3", ".m4a", ".aac", ".wma", ".ogg", ".opus"};
    for (const modroots::Root& r : modroots::Roots())
        for (const char* e : kAudio)
            if (Exists(r.mods + "movies\\" + base + e)) return r.mods + "movies\\" + base + e;
    return {};
}
std::map<void*, Player*> g_tracks;  // movie handle -> its soundtrack (guarded by g_handlesMu)
Player* Track(void* h) {
    std::lock_guard<std::mutex> l(g_handlesMu);
    auto it = g_tracks.find(h);
    return it == g_tracks.end() ? nullptr : it->second;
}
// frames per second of a handle (ours, or Bink's FrameRate / FrameRateDiv at +0x14 / +0x18)
double Fps(void* h);

// ---------------------------------------------------------------- the hooks (stdcall like Bink)
void* OpenPicture(const char* name, unsigned flags, bool ownTrack);
void* OpenInner(const char* name, unsigned flags) {
    if (!LoadBink()) return nullptr;
    if (g_cfg.debugTrace) LOG("movies: BinkOpen %s", name ? name : "(null)");
    verbose::Log("movie", "BinkOpen %s (flags %08X)", name ? name : "(null)", flags);
    const std::string track = FindSoundtrack(name);
    Player* tp = nullptr;
    if (!track.empty()) {
        tp = new Player();
        if (!tp->Open(track) || !tp->hasAudio) {
            LOG("movies: soundtrack %s not playable, the movie keeps its own", track.c_str());
            tp->Close();
            delete tp;
            tp = nullptr;
        }
    }
    void* h = OpenPicture(name, flags, tp != nullptr);
    if (!h || !tp) {
        if (tp) tp->Close(), delete tp;
        return h;
    }
    // Bink: its own sound keeps running, silent (BinkSetSoundOnOff(0) left the game's movie loop
    // waiting in BinkWait forever: Bink paces the frames by its sound)
    if (!Fake(h) && g_bink.SetVolume) g_bink.SetVolume(h, 0, 0);
    {
        std::lock_guard<std::mutex> l(g_handlesMu);
        g_tracks[h] = tp;
    }
    LOG("movies: %s plays with the soundtrack %s", name, track.c_str());
    modcheck::Used(modcheck::kMovie, ShortName(name) + " (soundtrack)", track);
    return h;
}
void* OpenPicture(const char* name, unsigned flags, bool ownTrack) {
    bool bink = false;
    const std::string rep = FindReplacement(name, &bink);
    if (!rep.empty() && bink) {
        void* h = g_bink.Open(rep.c_str(), flags);
        if (h) {
            modcheck::Used(Kind(name), ShortName(name), rep);
            LOG("movies: %s -> %s (Bink %ux%u, %u frames)", name, rep.c_str(), static_cast<const uint32_t*>(h)[0],
                static_cast<const uint32_t*>(h)[1], static_cast<const uint32_t*>(h)[2]);
            return h;
        }
        LOG("movies: Bink can't open %s, playing the original", rep.c_str());
    } else if (!rep.empty()) {
        auto* p = new Player();
        p->noAudio = ownTrack;
        if (p->Open(rep)) {
            auto* f = new FakeBink();
            std::memset(f, 0, sizeof(*f));
            f->width = p->w;
            f->height = p->h;
            const double secs = p->duration > 0 ? p->duration / 1e7 : 60.0;
            f->frames = static_cast<uint32_t>(std::ceil(secs * p->fps));
            if (f->frames < 2) f->frames = 2;
            f->frameNum = 1;
            f->magic = kMagic;
            f->p = p;
            {
                std::lock_guard<std::mutex> l(g_handlesMu);
                g_fakes.insert(f);
            }
            LOG("movies: %s -> %s (%ux%u, %.3f fps, %.1f s, %s)", name, rep.c_str(), f->width, f->height, p->fps, secs,
                p->hasVideo ? (p->hasAudio ? "video + audio" : "video") : "audio");
            diag::Event("movie replacement %s", rep.c_str());
            modcheck::Used(Kind(name), ShortName(name), rep);
            return f;
        }
        delete p;
        LOG("movies: playing the original %s", name);
    }
    if (name) modcheck::Original(Kind(name), ShortName(name));
    return g_bink.Open(name, flags);
}

// Data\Smo movies the skip key (and SkipCutscenes 2) may end. Not the title screen's two: 004 is the
// "Press Enter to Begin" screen and 003 the attract trailer it falls back to; ending 004 from here
// sent the title screen back to the trailer while the same key press was starting the game, and the
// front end could hang between the two (0.32 report: Space during the startup movies). The game
// ends both on its own keys.
bool IsStory(const char* name) {
    if (!name) return false;
    const std::string n = Lower(name);
    if (n.find("smo") == std::string::npos || n.size() <= 4 || n.compare(n.size() - 4, 4, ".smo") != 0) return false;
    const size_t slash = n.find_last_of("/\\");
    const std::string base = n.substr(slash == std::string::npos ? 0 : slash + 1);
    return base != "003.smo" && base != "004.smo";
}
void* WINAPI Open_H(const char* name, unsigned flags) {
    void* h = OpenInner(name, flags);
    if (h && IsStory(name)) {
        std::lock_guard<std::mutex> l(g_handlesMu);
        g_story.insert(h);
    }
    return h;
}
// a story movie the player wants to skip (SkipCutscenes 2, or the skip key): jump to the last frame,
// the game's movie loop then ends and closes it
void MaybeSkip(void* h) {
    {
        std::lock_guard<std::mutex> l(g_handlesMu);
        if (!g_story.count(h)) return;
    }
    // the key skips on its press, one movie per press (held, it ran through every logo in a row)
    static bool was = true;
    const bool down = cutscenes::KeyDown(), press = down && !was;
    was = down;
    if (!cutscenes::Movies() && !press) return;
    uint32_t* hb = static_cast<uint32_t*>(h);
    if (hb[3] < hb[2]) {
        LOG("movies: story movie skipped at frame %u of %u", hb[3], hb[2]);
        diag::Event("movie skipped");
        hb[3] = hb[2];
    }
}

void WINAPI SetVideoOnOff_H(void* h, int on) {
    if (Fake(h)) return;
    if (!Dead(h) && LoadBink() && g_bink.SetVideoOnOff) g_bink.SetVideoOnOff(h, on);
}
void WINAPI SetPan_H(void* h, unsigned track, int pan) {
    if (Fake(h)) return;
    if (!Dead(h) && LoadBink() && g_bink.SetPan) g_bink.SetPan(h, track, pan);
}
void WINAPI SetVolume_H(void* h, unsigned track, int vol) {
    if (Player* t = Track(h)) {
        t->volume = vol;
        if (!Fake(h) && LoadBink() && g_bink.SetVolume) g_bink.SetVolume(h, track, 0);
        return;
    }
    if (FakeBink* f = Fake(h)) {
        f->p->volume = vol;
        return;
    }
    if (!Dead(h) && LoadBink() && g_bink.SetVolume) g_bink.SetVolume(h, track, vol);
}
int WINAPI Wait_H(void* h) {
    if (Player* t = Track(h)) t->Start();
    if (FakeBink* f = Fake(h)) {
        Player* p = f->p;
        p->Start();
        const double due = (f->frameNum - 1) / p->fps;
        if (g_cfg.debugTrace && f->frameNum % 30 == 0) {
            static uint32_t last = 0;
            if (last != f->frameNum) {
                last = f->frameNum;
                MMTIME t = {};
                t.wType = TIME_BYTES;
                if (p->wo) waveOutGetPosition(p->wo, &t, sizeof(t));
                LOG("movies: frame %u clock %.3f pos %lu queued %llu tick %lu", f->frameNum, p->Clock(), static_cast<unsigned long>(t.u.cb),
                    static_cast<unsigned long long>(p->bytesQueued), static_cast<unsigned long>(GetTickCount()));
            }
        }
        if (p->Clock() + 0.001 < due) {
            Sleep(1);  // the game spins on this
            return 1;
        }
        return 0;
    }
    return !Dead(h) && LoadBink() ? g_bink.Wait(h) : 0;
}
int WINAPI DoFrame_H(void* h) {
    if (Player* t = Track(h)) t->Start();
    if (FakeBink* f = Fake(h)) {
        Player* p = f->p;
        p->Start();
        if (!p->hasVideo) return 0;
        const LONGLONG due = static_cast<LONGLONG>((f->frameNum - 1) / p->fps * 1e7) + 5000;
        // wait briefly for the decoder if it is behind (keeps frames when the clock is ahead)
        for (int i = 0; i < 50; ++i) {
            {
                std::lock_guard<std::mutex> l(p->mu);
                if (!p->queue.empty() || p->videoEnd) break;
            }
            Sleep(1);
        }
        std::lock_guard<std::mutex> l(p->mu);
        while (!p->queue.empty() && p->queue.front().pts <= due) {
            p->current = std::move(p->queue.front());
            p->queue.pop_front();
        }
        return 0;
    }
    return !Dead(h) && LoadBink() ? g_bink.DoFrame(h) : 0;
}
void WINAPI NextFrame_H(void* h) {
    if (FakeBink* f = Fake(h)) {
        Player* p = f->p;
        // one frame on, or more when drawing falls behind the clock (frames are dropped, the sound
        // keeps going)
        uint32_t next = f->frameNum + 1;
        const double ahead = p->Clock() * p->fps + 1;
        if (ahead > next + 1) next = static_cast<uint32_t>(ahead);
        f->frameNum = next < f->frames ? next : f->frames;
        // the end of the file came before the estimated frame count: jump to the end
        std::lock_guard<std::mutex> l(p->mu);
        // the end of the file (the duration was an estimate): everything decoded has been shown/heard
        if ((!p->hasVideo || p->videoEnd) && (!p->hasAudio || p->audioEnd) && p->queue.empty() && p->Clock() >= p->decodedEnd &&
            f->frameNum < f->frames) {
            LOG("movies: end of file at frame %u of %u (%.2f s)", f->frameNum, f->frames, p->Clock());
            f->frameNum = f->frames;
        }
        MaybeSkip(h);
        return;
    }
    if (Dead(h)) return;
    if (LoadBink()) g_bink.NextFrame(h);
    MaybeSkip(h);
}
void WINAPI Goto_H(void* h, unsigned frame, int flags) {
    if (Player* t = Track(h)) t->Seek((frame > 0 ? frame - 1 : 0) / Fps(h));
    if (FakeBink* f = Fake(h)) {
        if (frame < 1) frame = 1;
        f->frameNum = frame > f->frames ? f->frames : frame;
        f->p->Seek((f->frameNum - 1) / f->p->fps);
        return;
    }
    if (!Dead(h) && LoadBink() && g_bink.Goto) g_bink.Goto(h, frame, flags);
}
int WINAPI Pause_H(void* h, int pause) {
    if (Player* t = Track(h)) t->SetPaused(pause != 0);
    if (FakeBink* f = Fake(h)) {
        f->p->SetPaused(pause != 0);
        return pause;
    }
    return !Dead(h) && LoadBink() && g_bink.Pause ? g_bink.Pause(h, pause) : 0;
}
int WINAPI CopyToBuffer_H(void* h, void* dest, int pitch, unsigned height, unsigned x, unsigned y, unsigned flags) {
    if (FakeBink* f = Fake(h)) {
        Player* p = f->p;
        std::lock_guard<std::mutex> l(p->mu);
        if (p->current.px.empty() || !dest) return 0;
        const uint32_t rows = height < p->h ? height : p->h;
        for (uint32_t r = 0; r < rows; ++r)
            std::memcpy(static_cast<uint8_t*>(dest) + static_cast<size_t>(y + r) * pitch + x * 4, &p->current.px[static_cast<size_t>(r) * p->w * 4],
                        static_cast<size_t>(p->w) * 4);
        return 0;
    }
    return !Dead(h) && LoadBink() ? g_bink.CopyToBuffer(h, dest, pitch, height, x, y, flags) : 0;
}
void WINAPI Close_H(void* h) {
    Player* t = nullptr;
    {
        std::lock_guard<std::mutex> l(g_handlesMu);
        auto it = g_tracks.find(h);
        if (it != g_tracks.end()) t = it->second, g_tracks.erase(it);
    }
    if (t) t->Close(), delete t;
    if (FakeBink* f = Fake(h)) {
        LOG("movies: closed at frame %u of %u (%.2f s)", f->frameNum, f->frames, f->p->Clock());
        Player* p = f->p;
        {
            std::lock_guard<std::mutex> l(g_handlesMu);
            g_fakes.erase(h);
            g_story.erase(h);
            g_dead.insert(h);  // the block stays (see g_dead)
        }
        f->frameNum = f->frames;
        p->Close();
        // a call already past its Fake() check may still be using the player: freed a while later
        static std::vector<std::pair<DWORD, Player*>> closed;
        static std::mutex closedMu;
        std::lock_guard<std::mutex> l(closedMu);
        const DWORD now = GetTickCount();
        for (size_t i = 0; i < closed.size();) {
            if (now - closed[i].first > 5000) delete closed[i].second, closed.erase(closed.begin() + static_cast<std::ptrdiff_t>(i));
            else ++i;
        }
        closed.push_back({now, p});
        return;
    }
    if (Dead(h)) return;  // closed twice
    {
        std::lock_guard<std::mutex> l(g_handlesMu);
        g_story.erase(h);
    }
    if (LoadBink()) g_bink.Close(h);
}

double Fps(void* h) {
    if (FakeBink* f = Fake(h)) return f->p->fps;
    const uint32_t* b = static_cast<const uint32_t*>(h);
    return b[5] && b[6] ? static_cast<double>(b[5]) / b[6] : 15.0;
}

struct Thunk {
    uintptr_t at;
    uint32_t iat;
    void* fn;
};

}  // namespace

void Install() {
    g_gameDir = ConfigPath();
    g_gameDir = g_gameDir.substr(0, g_gameDir.find_last_of("\\/") + 1);
    const Thunk thunks[] = {
        {0x80DFEC, 0x869284, reinterpret_cast<void*>(&Open_H)},
        {0x80DFE6, 0x869288, reinterpret_cast<void*>(&SetVideoOnOff_H)},
        {0x80DFE0, 0x86928C, reinterpret_cast<void*>(&SetPan_H)},
        {0x80DFDA, 0x869290, reinterpret_cast<void*>(&SetVolume_H)},
        {0x80DFD4, 0x869294, reinterpret_cast<void*>(&Wait_H)},
        {0x80DFF2, 0x869298, reinterpret_cast<void*>(&Goto_H)},
        {0x80DFC8, 0x86929C, reinterpret_cast<void*>(&NextFrame_H)},
        {0x80DFC2, 0x8692A0, reinterpret_cast<void*>(&Close_H)},
        {0x80DFBC, 0x8692A4, reinterpret_cast<void*>(&Pause_H)},
        {0x80DFF8, 0x8692B0, reinterpret_cast<void*>(&CopyToBuffer_H)},
        {0x80DFCE, 0x8692B4, reinterpret_cast<void*>(&DoFrame_H)},
    };
    // all or nothing: a handle must never reach the wrong side
    for (const Thunk& t : thunks) {
        const uint8_t want[6] = {0xFF, 0x25, static_cast<uint8_t>(t.iat), static_cast<uint8_t>(t.iat >> 8), static_cast<uint8_t>(t.iat >> 16),
                                 static_cast<uint8_t>(t.iat >> 24)};
        if (std::memcmp(reinterpret_cast<const void*>(t.at), want, 6)) {
            LOG("movies: Bink thunks not as expected, replacements off");
            return;
        }
    }
    int n = 0;
    for (const Thunk& t : thunks) n += patch::Jmp(t.at, t.fn, 6) ? 1 : 0;
    const bool movies = modroots::AnyDir("movies");
    const bool music = modroots::AnyDir("music");
    LOG("movies: Bink hooked (%d/11); replacement folders: movies %s, music %s", n, movies ? "yes" : "no", music ? "yes" : "no");
}

// ---------------------------------------------------------------- the menu's movie viewer
// F1 > System > Cutscene watcher plays a story movie inside the menu: the same Bink calls the game
// makes (through the hooks above, so replacement movies play too), copied into a texture the menu
// draws. Render thread only.
namespace {
void* g_vh = nullptr;
IDirect3DTexture9* g_vtex = nullptr;
UINT g_vw = 0, g_vh2 = 0;
bool g_vpaused = false;
}  // namespace

void ViewerClose();
bool ViewerOpen(const char* path) {
    ViewerClose();
    if (!LoadBink()) return false;
    g_vh = Open_H(path, 0);
    if (!g_vh) return false;
    {
        std::lock_guard<std::mutex> l(g_handlesMu);
        g_story.erase(g_vh);  // not skipped by the cutscene settings
    }
    const uint32_t* hb = static_cast<const uint32_t*>(g_vh);
    LOG("movies: viewer %s (%ux%u, %u frames)", path, hb[0], hb[1], hb[2]);
    g_vpaused = false;
    return true;
}
void ViewerClose() {
    if (g_vh) Close_H(g_vh);
    g_vh = nullptr;
    if (g_vtex) g_vtex->Release();
    g_vtex = nullptr;
    g_vw = g_vh2 = 0;
}
bool ViewerPlaying() { return g_vh != nullptr; }
void ViewerPause(bool on) {
    if (!g_vh || on == g_vpaused) return;
    g_vpaused = on;
    Pause_H(g_vh, on ? 1 : 0);
}
bool ViewerPaused() { return g_vpaused; }
// frame / frames of the open movie
void ViewerProgress(unsigned* frame, unsigned* frames) {
    const uint32_t* hb = static_cast<const uint32_t*>(g_vh);
    *frame = hb ? hb[3] : 0;
    *frames = hb ? hb[2] : 0;
}
void ViewerSeek(unsigned frame) {
    if (g_vh) Goto_H(g_vh, frame < 1 ? 1 : frame, 0);
}
// advances the movie when a new frame is due; the texture (nullptr until the first frame), its size.
// false once the movie has ended (it is closed then)
bool ViewerFrame(void* device, void** tex, unsigned* w, unsigned* h) {
    *tex = nullptr;
    if (!g_vh) return false;
    auto* dev = static_cast<IDirect3DDevice9*>(device);
    uint32_t* hb = static_cast<uint32_t*>(g_vh);
    if (!g_vtex || g_vw != hb[0] || g_vh2 != hb[1]) {
        if (g_vtex) g_vtex->Release();
        g_vtex = nullptr;
        g_vw = hb[0];
        g_vh2 = hb[1];
        if (!dev || FAILED(dev->CreateTexture(g_vw, g_vh2, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &g_vtex, nullptr))) {
            ViewerClose();
            return false;
        }
    }
    if (!g_vpaused && !Wait_H(g_vh)) {
        DoFrame_H(g_vh);
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(g_vtex->LockRect(0, &lr, nullptr, 0))) {
            CopyToBuffer_H(g_vh, lr.pBits, lr.Pitch, g_vh2, 0, 0, 0x80000003u);
            g_vtex->UnlockRect(0);
        }
        if (hb[3] >= hb[2]) {
            ViewerClose();
            return false;
        }
        NextFrame_H(g_vh);
    }
    *tex = g_vtex;
    *w = g_vw;
    *h = g_vh2;
    return true;
}

}  // namespace movies
