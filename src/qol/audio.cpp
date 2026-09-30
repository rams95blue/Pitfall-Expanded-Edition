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

void Install() {
    if (!g_cfg.backgroundAudio) return;
    if (patch::MatchesHex(addr::DirectSoundCreate8_thunk, "FF 25 1C 90 86 00") &&
        patch::Jmp(addr::DirectSoundCreate8_thunk, reinterpret_cast<void*>(&DirectSoundCreate8_Hook), 6))
        LOG("audio: background audio enabled");
}

}  // namespace audio
