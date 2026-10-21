// Research probe, off unless [Debug] AudioProbe=1: counts every DirectSound method the game and Bink
// call (through thunks on the shared vtables) and logs buffer descriptions, every 15 s. This is how
// the sound findings in docs/engine-notes.md (0.25) were made.
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <cstdio>

#include <cstdint>
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"

namespace dsprobe {
namespace {
struct Table {
    const char* name;
    int n;
    void** vt = nullptr;
    void* orig[32] = {};
    volatile LONG count[32] = {};
};
Table g_t[4] = {{"DS8", 12}, {"DSB8", 24}, {"DS3DB", 21}, {"DS3DL", 18}};
uint8_t* g_code = nullptr;
const GUID kIID_3DB = {0x279AFA86, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};
const GUID kIID_3DL = {0x279AFA84, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};

void Patch(int ti, void* obj) {
    Table& t = g_t[ti];
    void** vt = *static_cast<void***>(obj);
    if (t.vt) return;
    t.vt = vt;
    if (!g_code) g_code = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096 * 4, MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    for (int i = 0; i < t.n; ++i) {
        t.orig[i] = vt[i];
        uint8_t* c = g_code + (ti * 32 + i) * 16;
        // lock inc dword [count]; jmp [orig]
        c[0] = 0xF0, c[1] = 0xFF, c[2] = 0x05;
        const uint32_t ca = reinterpret_cast<uint32_t>(&t.count[i]);
        std::memcpy(c + 3, &ca, 4);
        c[7] = 0xFF, c[8] = 0x25;
        const uint32_t oa = reinterpret_cast<uint32_t>(&t.orig[i]);
        std::memcpy(c + 9, &oa, 4);
        DWORD old;
        VirtualProtect(&vt[i], 4, PAGE_EXECUTE_READWRITE, &old);
        vt[i] = c;
        VirtualProtect(&vt[i], 4, old, &old);
    }
    LOG("dsprobe: %s vtable %p patched", t.name, static_cast<void*>(vt));
}
DWORD WINAPI Dump(void*) {
    for (;;) {
        Sleep(15000);
        for (const Table& t : g_t) {
            if (!t.vt) continue;
            char b[512];
            int k = std::snprintf(b, sizeof(b), "dsprobe: %s", t.name);
            for (int i = 0; i < t.n; ++i)
                if (t.count[i]) k += std::snprintf(b + k, sizeof(b) - k, " %d:%ld", i, static_cast<long>(t.count[i]));
            LOG("%s", b);
        }
    }
}
}  // namespace

bool On() {
    static int on = -1;
    if (on < 0) on = GetPrivateProfileIntA("Debug", "AudioProbe", 0, ConfigPath());
    return on == 1;
}
void OnDevice(IDirectSound8* ds) {
    if (!On()) return;
    Patch(0, ds);
    HANDLE t = CreateThread(nullptr, 0, Dump, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
void OnBuffer(const DSBUFFERDESC* d, IDirectSoundBuffer* b) {
    if (!On() || !b) return;
    static int logged = 0;
    if (logged++ < 60) {
        const WAVEFORMATEX* f = d->lpwfxFormat;
        LOG("dsprobe: buffer flags %08lX bytes %lu fmt %u ch %u rate %lu bits %u alg %08lX", static_cast<unsigned long>(d->dwFlags),
            static_cast<unsigned long>(d->dwBufferBytes), f ? f->wFormatTag : 0, f ? f->nChannels : 0, f ? static_cast<unsigned long>(f->nSamplesPerSec) : 0,
            f ? f->wBitsPerSample : 0, static_cast<unsigned long>(d->guid3DAlgorithm.Data1));
    }
    Patch(1, b);
    if (d->dwFlags & DSBCAPS_CTRL3D) {
        IDirectSound3DBuffer* b3 = nullptr;
        if (SUCCEEDED(b->QueryInterface(kIID_3DB, reinterpret_cast<void**>(&b3))) && b3) Patch(2, b3), b3->Release();
    }
    if (d->dwFlags & DSBCAPS_PRIMARYBUFFER) {
        IDirectSound3DListener* l = nullptr;
        if (SUCCEEDED(b->QueryInterface(kIID_3DL, reinterpret_cast<void**>(&l))) && l) Patch(3, l), l->Release();
    }
}
}  // namespace dsprobe
