// Underwater muffle for the music (see musicfx.cpp).
#pragma once
#include <windows.h>
#include <dsound.h>

#include <cstddef>
#include <cstdint>

namespace musicfx {

struct State {
    float lp[2] = {0, 0};
    float amount = 0;  // 0 dry .. 1 muffled
    bool primed = false;
};
void Process(State& st, int16_t* pcm, size_t frames, int ch, int rate);  // 16-bit PCM in place
IDirectSoundBuffer* Wrap(LPCDSBUFFERDESC desc, IDirectSoundBuffer* real);  // Bink's buffers

}  // namespace musicfx
