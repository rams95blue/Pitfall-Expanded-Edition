// Frame rate limit (the original caps at ~60 fps).
//
// EEngine's frame (e_engine.cpp, 0x615A60..): after rendering it measures the frame time and, if it
// is below the constant 0.01657 s at 0x8A56A0, Sleep()s the rest -> a 60 fps cap. The game time
// step is then dt = clamp(frame time, target, 15 * target) averaged over 3 frames (0x615BFB), with
// target = 1/60 s at 0x917794 (set at start-up, 0x6152F0; 1/50 for PAL). Because of that lower
// clamp simply removing the Sleep would make the game run faster than real time, so both the
// limiter and the target are moved together. Everything in the game that moves uses dt (the PC port
// already runs with a variable time step), so this is mostly safe; it is still an experimental option.
//
// [Display] FpsLimit = 60 (original) .. 360; VSync = 1/0 (present interval).
#include <windows.h>

#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace framerate {

void Install() {
    const int fps = g_cfg.fpsLimit;
    if (fps == 60 || fps < 30 || fps > 1000) return;
    // 0x6152F0: mov dword [ebp-0x18], 0x3C888889 (1/60)
    if (!patch::MatchesHex(0x6152F0, "C7 45 E8 89 88 88 3C") || !patch::MatchesHex(0x8A56A0, "CF BD 87 3C")) {
        LOG("framerate: frame limiter not as expected, staying at 60 fps");
        return;
    }
    const float target = 1.0f / static_cast<float>(fps);
    const float limit = target * 0.994f;  // like the original 0.01657 vs 1/60
    patch::Write(0x6152F3, &target, 4);
    patch::Write(0x8A56A0, &limit, 4);
    LOG("framerate: limit %d fps (time step %.5f s)", fps, target);
}

}  // namespace framerate
