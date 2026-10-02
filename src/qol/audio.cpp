// Background audio: DirectSound mutes secondary buffers when the cooperative window
// loses focus unless they carry DSBCAPS_GLOBALFOCUS. Wrap DirectSoundCreate8 (import
// thunk 0x797C56, called from the sound manager at 0x6782C7) and add the flag to every
// non-primary buffer the game (and Bink, which gets the same IDirectSound) creates.
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"

namespace audio {
namespace {

using Create8_t = HRESULT(WINAPI*)(LPCGUID, LPDIRECTSOUND8*, LPUNKNOWN);
using CreateBuffer_t = HRESULT(STDMETHODCALLTYPE*)(IDirectSound8*, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER*, LPUNKNOWN);
CreateBuffer_t g_origCreateBuffer = nullptr;
int g_patched = 0;

HRESULT STDMETHODCALLTYPE CreateSoundBuffer_Hook(IDirectSound8* ds, LPCDSBUFFERDESC desc, LPDIRECTSOUNDBUFFER* out, LPUNKNOWN outer) {
    if (desc && !(desc->dwFlags & DSBCAPS_PRIMARYBUFFER)) {
        DSBUFFERDESC copy = *desc;
        copy.dwFlags |= DSBCAPS_GLOBALFOCUS;
        const HRESULT hr = g_origCreateBuffer(ds, &copy, out, outer);
        if (SUCCEEDED(hr)) {
            if (g_patched++ == 0) LOG("audio: secondary buffers get DSBCAPS_GLOBALFOCUS");
            return hr;
        }
    }
    return g_origCreateBuffer(ds, desc, out, outer);
}

HRESULT WINAPI DirectSoundCreate8_Hook(LPCGUID guid, LPDIRECTSOUND8* out, LPUNKNOWN outer) {
    const auto real = *reinterpret_cast<Create8_t*>(addr::iat_DirectSoundCreate8);
    const HRESULT hr = real(guid, out, outer);
    if (SUCCEEDED(hr) && out && *out) {
        void* prev = patch::VtableSwap(*out, 3, reinterpret_cast<void*>(&CreateSoundBuffer_Hook));
        if (!g_origCreateBuffer && prev != reinterpret_cast<void*>(&CreateSoundBuffer_Hook))
            g_origCreateBuffer = reinterpret_cast<CreateBuffer_t>(prev);
        LOG("audio: DirectSoundCreate8 hooked");
    }
    return hr;
}

}  // namespace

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
    if (!g_cfg.backgroundAudio) return;
    if (patch::MatchesHex(addr::DirectSoundCreate8_thunk, "FF 25 1C 90 86 00") &&
        patch::Jmp(addr::DirectSoundCreate8_thunk, reinterpret_cast<void*>(&DirectSoundCreate8_Hook), 6))
        LOG("audio: background audio enabled");
}

}  // namespace audio
