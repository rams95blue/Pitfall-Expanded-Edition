// Sound channel race fix.
//
// The DirectSound driver (e_xboxaudio.cpp / the PC sound layer) keeps 48 hardware channels in a
// table at 0x93BD70 (0x18 bytes each: +0 IDirectSoundBuffer*, +4 IDirectSound3DBuffer*, +8 start
// tick, +0xC in use, +0x10 ?, +0x14 sample). The voice manager (0x9216D0) frees a voice through
// StopVoice 0x6799A0 -> channel free 0x6D0350, which releases +4, then Stop()s and Release()s +0
// and zeroes it, reading the table entry again after Stop. Nothing locks the table, and the
// voice manager is driven from more than one thread (the game thread's sfx manager and the
// streaming update 0x67A2B0), so two frees of one channel can overlap: the second reads the
// pointer the first just released or zeroed and faults at 0x6D03DF (seen in cutscenes, where
// many sounds stop at once).
//
// ptlefix puts one recursive lock around the voice manager's entry points (play 0x679450,
// stop 0x6799A0, 0x6797A0, update 0x67A2B0) and replaces the channel free with a version that
// takes each pointer out of the table atomically before releasing it.
#include <windows.h>
#include <unknwn.h>

#include <cstdint>

#include "../core/log.h"
#include "../core/patch.h"

namespace soundsafe {
namespace {

CRITICAL_SECTION g_lock;
bool g_lockReady = false;
volatile LONG g_skipped = 0;

volatile LONG g_threads[2] = {};
struct Lock {
    Lock() {
        EnterCriticalSection(&g_lock);
        // log the first time a second thread uses the voice manager (confirms the race)
        const LONG me = static_cast<LONG>(GetCurrentThreadId());
        if (!g_threads[0]) g_threads[0] = me;
        else if (g_threads[0] != me && !g_threads[1]) {
            g_threads[1] = me;
            LOG("soundsafe: voice manager used by threads %ld and %ld", g_threads[0], me);
        }
    }
    ~Lock() { LeaveCriticalSection(&g_lock); }
};

constexpr uintptr_t kTable = 0x93BD70;
constexpr int kChannels = 48, kStride = 0x18;

bool ComOk(void* p) {
    if (!p || IsBadReadPtr(p, 4)) return false;
    void* vt = *static_cast<void**>(p);
    return vt && !IsBadReadPtr(vt, 0x50);
}

void __cdecl ChannelFree(int idx) {
    if (idx < 0 || idx >= kChannels) return;
    Lock l;
    char* e = reinterpret_cast<char*>(kTable + idx * kStride);
    IUnknown* b3d = static_cast<IUnknown*>(InterlockedExchangePointer(reinterpret_cast<void* volatile*>(e + 4), nullptr));
    if (b3d) {
        if (ComOk(b3d)) b3d->Release();
        else InterlockedIncrement(&g_skipped);
    }
    void* buf = InterlockedExchangePointer(reinterpret_cast<void* volatile*>(e), nullptr);
    if (buf) {
        if (ComOk(buf)) {
            void** vt = *static_cast<void***>(buf);
            reinterpret_cast<HRESULT(__stdcall*)(void*)>(vt[0x48 / 4])(buf);  // Stop
            reinterpret_cast<ULONG(__stdcall*)(void*)>(vt[2])(buf);           // Release
        } else {
            InterlockedIncrement(&g_skipped);
        }
    }
    e[0xC] = 0;
    *reinterpret_cast<volatile uint32_t*>(e + 0x14) = 0;
}

using Stop_t = void(__fastcall*)(void*, void*, int);
using Play_t = int(__fastcall*)(void*, void*, int, int);
using One_t = int(__fastcall*)(void*, void*, int);
using Upd_t = void(__fastcall*)(void*, void*);
Stop_t oStop = nullptr;
Play_t oPlay = nullptr;
One_t oOne = nullptr;
Upd_t oUpd = nullptr;

void __fastcall Stop_H(void* self, void* edx, int a) {
    Lock l;
    oStop(self, edx, a);
}
int __fastcall Play_H(void* self, void* edx, int a, int b) {
    Lock l;
    return oPlay(self, edx, a, b);
}
int __fastcall One_H(void* self, void* edx, int a) {
    Lock l;
    return oOne(self, edx, a);
}
void __fastcall Upd_H(void* self, void* edx) {
    Lock l;
    oUpd(self, edx);
}

}  // namespace

int Skipped() { return static_cast<int>(g_skipped); }

void Install() {
    InitializeCriticalSectionAndSpinCount(&g_lock, 4000);
    g_lockReady = true;
    // Sounds dropped after a level change or a cutscene: ESfxManager::StopAll (0x475210, run on both)
    // also forgets that a listener was ever placed (+0x1648 = 0), and every 3D sound started before
    // the camera's next update (0x46A95D sets it again) is refused ("Set listener before playing 3D
    // sfx", 0x47348C / 0x4737EF): an ambience or footstep starting on that frame never plays. The
    // listener of the previous frame is close enough, so StopAll keeps the flag.
    if (patch::MatchesHex(0x475224, "C6 80 48 16 00 00 00")) {
        const uint8_t nop7[7] = {0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00};
        patch::Write(0x475224, nop7, sizeof(nop7));
        LOG("soundsafe: sounds started right after a cutscene or level change no longer dropped");
    }
    const bool f = patch::ReplaceFunction(0x6D0350, "55 8B EC 83 7D 08 00 0F 8C B5 00 00 00", reinterpret_cast<void*>(&ChannelFree));
    oStop = reinterpret_cast<Stop_t>(patch::Detour(0x6799A0, "55 8B EC 83 EC 0C 89 4D F4", reinterpret_cast<void*>(&Stop_H)));
    oPlay = reinterpret_cast<Play_t>(patch::Detour(0x679450, "55 8B EC 6A FF 68 AA E8 83 00", reinterpret_cast<void*>(&Play_H)));
    oOne = reinterpret_cast<One_t>(patch::Detour(0x6797A0, "55 8B EC 6A FF 68 BC E8 83 00", reinterpret_cast<void*>(&One_H)));
    oUpd = reinterpret_cast<Upd_t>(patch::Detour(0x67A2B0, "55 8B EC 83 EC 14 89 4D F0", reinterpret_cast<void*>(&Upd_H)));
    LOG("soundsafe: channel free %s, voice lock %d/4", f ? "replaced" : "NOT replaced",
        (oStop != nullptr) + (oPlay != nullptr) + (oOne != nullptr) + (oUpd != nullptr));
}

}  // namespace soundsafe
