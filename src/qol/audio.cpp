// Master volume (see SetMasterVolume) and background audio. DirectSound mutes secondary buffers when the cooperative window
// loses focus unless they carry DSBCAPS_GLOBALFOCUS. Wrap DirectSoundCreate8 (import
// thunk 0x797C56, called from the sound manager at 0x6782C7) and add the flag to every
// non-primary buffer the game (and Bink, which gets the same IDirectSound) creates.
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include "../core/config.h"
#include "musicfx.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"

namespace dsmix { void Shutdown(); }
namespace dsprobe {
bool On();
void OnDevice(IDirectSound8* ds);
void OnBuffer(const DSBUFFERDESC* d, IDirectSoundBuffer* b);
}
namespace dsmix {
using CreateBuffer_t = HRESULT(STDMETHODCALLTYPE*)(IDirectSound8*, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER*, LPUNKNOWN);
HRESULT Create(IDirectSound8* ds, LPCDSBUFFERDESC desc, LPDIRECTSOUNDBUFFER* out, LPUNKNOWN outer, CreateBuffer_t real, bool* handled);
}
namespace audio {
void SetMasterVolume(int percent);
namespace {

using Create8_t = HRESULT(WINAPI*)(LPCGUID, LPDIRECTSOUND8*, LPUNKNOWN);
using CreateBuffer_t = HRESULT(STDMETHODCALLTYPE*)(IDirectSound8*, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER*, LPUNKNOWN);
CreateBuffer_t g_origCreateBuffer = nullptr;
int g_patched = 0;

// every buffer the game and Bink create: background audio adds DSBCAPS_GLOBALFOCUS, the game's
// own effect buffers go to the mixer (dsmix.cpp) or get CTRLPAN for the stereo voice volume
HRESULT STDMETHODCALLTYPE CreateSoundBuffer_Hook(IDirectSound8* ds, LPCDSBUFFERDESC desc, LPDIRECTSOUNDBUFFER* out, LPUNKNOWN outer) {
    DSBUFFERDESC copy;
    LPCDSBUFFERDESC d = desc;
    if (g_cfg.backgroundAudio && desc && !(desc->dwFlags & DSBCAPS_PRIMARYBUFFER)) {
        copy = *desc;
        copy.dwFlags |= DSBCAPS_GLOBALFOCUS;
        d = &copy;
        if (g_patched++ == 0) LOG("audio: secondary buffers get DSBCAPS_GLOBALFOCUS");
    }
    bool handled = false;
    HRESULT hr = dsmix::Create(ds, d, out, outer, g_origCreateBuffer, &handled);
    if (!handled) {
        hr = g_origCreateBuffer(ds, d, out, outer);
        if (FAILED(hr) && d != desc) hr = g_origCreateBuffer(ds, desc, out, outer);
    }
    if (SUCCEEDED(hr) && out && *out && !handled) *out = musicfx::Wrap(d, *out);  // Bink's music: the underwater muffle
    if (SUCCEEDED(hr) && out && desc) dsprobe::OnBuffer(desc, *out);
    return hr;
}

// ---- master volume ([Audio] MasterVolume, 0..100): the volume of this program's audio session,
// the same control as its slider in the Windows volume mixer, so it covers everything the game
// plays (DirectSound effects and the Bink music and movies) without touching the game's own mix.
// Core Audio calls run on a small worker thread with its own COM apartment.
const CLSID kCLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
const IID kIID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
const IID kIID_IAudioSessionManager = {0xBFA971F1, 0x4D5E, 0x40BB, {0x93, 0x5E, 0x96, 0x70, 0x39, 0xBF, 0xBE, 0xE6}};
// ...2 extends it (same GetSimpleAudioVolume slot); Wine only hands out this one
const IID kIID_IAudioSessionManager2 = {0x77AA99A0, 0x1BD6, 0x484F, {0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F}};
volatile LONG g_wantVolume = -1;  // percent, -1 = nothing pending
HANDLE g_volEvent = nullptr;

bool ApplyVolume(int percent) {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioSessionManager* mgr = nullptr;
    ISimpleAudioVolume* vol = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, kIID_IMMDeviceEnumerator,
                                         reinterpret_cast<void**>(&en))) &&
              SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
              (SUCCEEDED(dev->Activate(kIID_IAudioSessionManager2, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&mgr))) ||
               SUCCEEDED(dev->Activate(kIID_IAudioSessionManager, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&mgr)))) &&
              SUCCEEDED(mgr->GetSimpleAudioVolume(nullptr, FALSE, &vol)) &&
              SUCCEEDED(vol->SetMasterVolume(percent / 100.0f, nullptr));
    if (vol) vol->Release();
    if (mgr) mgr->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    return ok;
}

DWORD WINAPI VolumeThread(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        WaitForSingleObject(g_volEvent, INFINITE);
        const LONG v = InterlockedExchange(&g_wantVolume, -1);
        if (v < 0) continue;
        const bool ok = ApplyVolume(static_cast<int>(v));
        static int logged = 0;
        if (logged++ < 3 || !ok) LOG("audio: master volume %ld%% %s", static_cast<long>(v), ok ? "set" : "could not be set (no audio device?)");
    }
}

// The device's last Release takes every buffer made from it along, the mixer's output too: the
// mixer stops first (it crashed in its thread when the game quit).
using Release_t = ULONG(STDMETHODCALLTYPE*)(IUnknown*);
Release_t g_origDsRelease = nullptr;
ULONG STDMETHODCALLTYPE DsRelease_Hook(IUnknown* self) {
    self->AddRef();
    const ULONG refs = g_origDsRelease(self);  // the count before this Release
    if (refs <= 1) dsmix::Shutdown();
    return g_origDsRelease(self);
}

HRESULT WINAPI DirectSoundCreate8_Hook(LPCGUID guid, LPDIRECTSOUND8* out, LPUNKNOWN outer) {
    const auto real = *reinterpret_cast<Create8_t*>(addr::iat_DirectSoundCreate8);
    const HRESULT hr = real(guid, out, outer);
    if (SUCCEEDED(hr)) SetMasterVolume(g_cfg.masterVolume);  // the session exists now: set it again
    if (SUCCEEDED(hr) && out && *out) {
        void* prev = patch::VtableSwap(*out, 3, reinterpret_cast<void*>(&CreateSoundBuffer_Hook));
        if (!g_origCreateBuffer && prev != reinterpret_cast<void*>(&CreateSoundBuffer_Hook))
            g_origCreateBuffer = reinterpret_cast<CreateBuffer_t>(prev);
        void* prevRel = patch::VtableSwap(*out, 2, reinterpret_cast<void*>(&DsRelease_Hook));
        if (!g_origDsRelease && prevRel != reinterpret_cast<void*>(&DsRelease_Hook)) g_origDsRelease = reinterpret_cast<Release_t>(prevRel);
        LOG("audio: DirectSoundCreate8 hooked");
        dsprobe::OnDevice(*out);
    }
    return hr;
}

}  // namespace

void SetMasterVolume(int percent) {
    if (!g_volEvent) {
        g_volEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        HANDLE t = CreateThread(nullptr, 0, VolumeThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    InterlockedExchange(&g_wantVolume, percent < 0 ? 0 : percent > 100 ? 100 : percent);
    SetEvent(g_volEvent);
}

// Music path fix. Music is streamed from Bink audio files Data\Dee\<hash>.dee (on CD 2 in
// retail). The no-CD exe this DLL targets removed the drive-letter argument of
//   sprintf(buf, "%c:/Data/Dee/%08x.dee", drive, hash)      (MusicOpen 0x6A7A10)
// incompletely: it NOPed `movsx edx,[ebp-1]` but kept `push edx` (edx = 0 there), so every
// track became "./Data/Dee/00000000.dee" and no music ever played. It also NOPed the
// "open failed" check after BinkOpen. Restore both.
void FixMusicPath() {
    if (patch::MatchesHex(addr::site_MusicPath_Push, "90 90 90 90 52 68 B8 D5 8A 00") &&
        patch::MatchesHex(addr::site_MusicPath_AddEsp, "83 C4 10") &&
        patch::MatchesHex(addr::site_MusicOpen_NullCheck, "90 90 90 90 90")) {
        const uint8_t nop5[5] = {0x0F, 0x1F, 0x44, 0x00, 0x00};
        patch::Write(addr::site_MusicPath_Push, nop5, sizeof(nop5));
        patch::WriteValue<uint8_t>(addr::site_MusicPath_AddEsp + 2, 0x0C);
        const uint8_t check[5] = {0x83, 0x38, 0x00, 0x74, 0x10};  // cmp dword [eax],0 ; je 0x6A7ABF
        patch::Write(addr::site_MusicOpen_NullCheck, check, sizeof(check));
        LOG("audio: music file names fixed (Data\\Dee\\<hash>.dee)");
    } else {
        LOG("audio: music path code not as expected, left alone");
    }
}

void Install() {
    FixMusicPath();
    if (patch::MatchesHex(addr::DirectSoundCreate8_thunk, "FF 25 1C 90 86 00") &&
        patch::Jmp(addr::DirectSoundCreate8_thunk, reinterpret_cast<void*>(&DirectSoundCreate8_Hook), 6))
        LOG("audio: DirectSound hooked (background audio %s, master volume %d%%)", g_cfg.backgroundAudio ? "on" : "off",
            g_cfg.masterVolume);
}

}  // namespace audio
