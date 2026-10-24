// The underwater muffle on the music too ([Audio] UnderwaterMusic): while Harry
// dives, the music goes through the same low-pass as the effects (dsmix.cpp: one pole at 700 Hz, a
// little quieter), gliding in and out over a quarter second.
//
// The music never reaches the effects mixer: the game's own tracks (Data\Dee, Bink) play through a
// DirectSound buffer Bink fills itself, and replacement tracks (mods\music) through waveOut
// (movies.cpp Player). So the filter runs where each writes its sound:
//   - Bink: its buffer is handed out wrapped (Wrap below): every Unlock filters the bytes Bink just
//     wrote, in place, before DirectSound gets them (Bink writes the stream in order, a little ahead
//     of the play cursor, so one filter state per buffer follows the music);
//   - waveOut: Process() on each block before waveOutWrite.
// Movies use the same paths but only play outside the water.
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>

#include <cmath>
#include <cstdint>
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "musicfx.h"

namespace dsmix { bool HarryUnderwater(); }

namespace musicfx {

namespace {
bool Wanted() { return g_cfg.underwaterMusic && dsmix::HarryUnderwater(); }
}  // namespace

// 16-bit PCM in place
void Process(State& st, int16_t* pcm, size_t frames, int ch, int rate) {
    if (!pcm || !frames || ch < 1 || rate < 1000) return;
    const float target = Wanted() ? 1.0f : 0.0f;
    if (target == 0.0f && st.amount < 0.001f) {
        st.amount = 0;
        st.primed = false;  // the filter starts from the signal next time
        return;
    }
    const float a = 1.0f - std::exp(-2.0f * 3.14159265f * 700.0f / rate);
    const float glide = 1.0f - std::exp(-1.0f / (0.25f * rate));
    const int chans = ch > 2 ? 2 : ch;
    for (size_t i = 0; i < frames; ++i) {
        st.amount += (target - st.amount) * glide;
        for (int c = 0; c < chans; ++c) {
            int16_t& s = pcm[i * ch + c];
            const float x = s;
            if (!st.primed) st.lp[c] = x;
            st.lp[c] += (x - st.lp[c]) * a;
            float y = x + (st.lp[c] * 0.9f - x) * st.amount;
            s = static_cast<int16_t>(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
        }
        st.primed = true;
    }
}

namespace {
// ---------------------------------------------------------------- Bink's buffer
class Muffled final : public IDirectSoundBuffer8 {
public:
    Muffled(IDirectSoundBuffer* real, const WAVEFORMATEX& f) : real_(real), fmt_(f) {}
    STDMETHOD(QueryInterface)(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirectSoundBuffer || riid == IID_IDirectSoundBuffer8) {
            *out = this;
            AddRef();
            return S_OK;
        }
        return real_->QueryInterface(riid, out);
    }
    STDMETHOD_(ULONG, AddRef)() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    STDMETHOD_(ULONG, Release)() override {
        const LONG r = InterlockedDecrement(&ref_);
        if (r == 0) {
            real_->Release();
            delete this;
        }
        return static_cast<ULONG>(r < 0 ? 0 : r);
    }
    STDMETHOD(GetCaps)(LPDSBCAPS c) override { return real_->GetCaps(c); }
    STDMETHOD(GetCurrentPosition)(LPDWORD p, LPDWORD w) override { return real_->GetCurrentPosition(p, w); }
    STDMETHOD(GetFormat)(LPWAVEFORMATEX f, DWORD s, LPDWORD w) override { return real_->GetFormat(f, s, w); }
    STDMETHOD(GetVolume)(LPLONG v) override { return real_->GetVolume(v); }
    STDMETHOD(GetPan)(LPLONG p) override { return real_->GetPan(p); }
    STDMETHOD(GetFrequency)(LPDWORD f) override { return real_->GetFrequency(f); }
    STDMETHOD(GetStatus)(LPDWORD s) override { return real_->GetStatus(s); }
    STDMETHOD(Initialize)(LPDIRECTSOUND d, LPCDSBUFFERDESC b) override { return real_->Initialize(d, b); }
    STDMETHOD(Lock)(DWORD o, DWORD b, LPVOID* p1, LPDWORD n1, LPVOID* p2, LPDWORD n2, DWORD f) override {
        return real_->Lock(o, b, p1, n1, p2, n2, f);
    }
    STDMETHOD(Play)(DWORD r, DWORD p, DWORD f) override { return real_->Play(r, p, f); }
    STDMETHOD(SetCurrentPosition)(DWORD p) override { return real_->SetCurrentPosition(p); }
    STDMETHOD(SetFormat)(LPCWAVEFORMATEX f) override { return real_->SetFormat(f); }
    STDMETHOD(SetVolume)(LONG v) override { return real_->SetVolume(v); }
    STDMETHOD(SetPan)(LONG p) override { return real_->SetPan(p); }
    STDMETHOD(SetFrequency)(DWORD f) override { return real_->SetFrequency(f); }
    STDMETHOD(Stop)() override { return real_->Stop(); }
    STDMETHOD(Unlock)(LPVOID p1, DWORD n1, LPVOID p2, DWORD n2) override {
        const int ch = fmt_.nChannels, rate = static_cast<int>(fmt_.nSamplesPerSec), align = fmt_.nBlockAlign ? fmt_.nBlockAlign : 1;
        if (p1 && n1) Process(st_, static_cast<int16_t*>(p1), n1 / align, ch, rate);
        if (p2 && n2) Process(st_, static_cast<int16_t*>(p2), n2 / align, ch, rate);
        return real_->Unlock(p1, n1, p2, n2);
    }
    STDMETHOD(Restore)() override { return real_->Restore(); }
    STDMETHOD(SetFX)(DWORD n, LPDSEFFECTDESC d, LPDWORD r) override { return B8() ? B8()->SetFX(n, d, r) : DSERR_CONTROLUNAVAIL; }
    STDMETHOD(AcquireResources)(DWORD f, DWORD n, LPDWORD r) override { return B8() ? B8()->AcquireResources(f, n, r) : DS_OK; }
    STDMETHOD(GetObjectInPath)(REFGUID g, DWORD i, REFGUID iid, LPVOID* o) override {
        return B8() ? B8()->GetObjectInPath(g, i, iid, o) : DSERR_CONTROLUNAVAIL;
    }

private:
    IDirectSoundBuffer8* B8() {
        if (!b8_ && !b8Tried_) {
            b8Tried_ = true;
            void* p = nullptr;
            if (SUCCEEDED(real_->QueryInterface(IID_IDirectSoundBuffer8, &p))) {
                b8_ = static_cast<IDirectSoundBuffer8*>(p);
                b8_->Release();  // the same object as real_, which we hold
            }
        }
        return b8_;
    }
    LONG ref_ = 1;
    IDirectSoundBuffer* real_;
    IDirectSoundBuffer8* b8_ = nullptr;
    bool b8Tried_ = false;
    WAVEFORMATEX fmt_;
    State st_;
};
int g_wrapped = 0;
}  // namespace

// a buffer just created that isn't the game's effects: Bink's (music, movie sound) if it is 16-bit PCM
IDirectSoundBuffer* Wrap(LPCDSBUFFERDESC desc, IDirectSoundBuffer* real) {
    // (not the game's effect buffers, LOCDEFER: those are the mixer's, or play as they are with it off)
    if (!real || !desc || !desc->lpwfxFormat || (desc->dwFlags & (DSBCAPS_PRIMARYBUFFER | DSBCAPS_LOCDEFER)) || !g_cfg.underwaterMusic) return real;
    const WAVEFORMATEX& f = *desc->lpwfxFormat;
    if (f.wFormatTag != WAVE_FORMAT_PCM || f.wBitsPerSample != 16 || f.nChannels < 1 || f.nChannels > 2) return real;
    if (g_wrapped++ == 0) LOG("musicfx: Bink's sound buffers get the underwater muffle (%u Hz, %u ch)", static_cast<unsigned>(f.nSamplesPerSec), f.nChannels);
    return reinterpret_cast<IDirectSoundBuffer*>(new Muffled(real, f));
}

}  // namespace musicfx
