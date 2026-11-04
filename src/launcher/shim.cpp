// Launcher-side stand-ins for the game-hooking parts of ptlefix that the shared menu calls.
#include <d3d9.h>
#include <windows.h>

#include <algorithm>
#include <vector>

#include "../input/input.h"
#include "../qol/graphics.h"

namespace launcher {
IDirect3D9* g_d3d = nullptr;
}

namespace gfx {
std::vector<Mode> DisplayModes() {
    static std::vector<Mode> cache;
    if (!cache.empty() || !launcher::g_d3d) return cache;
    const UINT n = launcher::g_d3d->GetAdapterModeCount(D3DADAPTER_DEFAULT, D3DFMT_X8R8G8B8);
    for (UINT i = 0; i < n; ++i) {
        D3DDISPLAYMODE m;
        if (SUCCEEDED(launcher::g_d3d->EnumAdapterModes(D3DADAPTER_DEFAULT, D3DFMT_X8R8G8B8, i, &m)) && m.Width >= 640)
            cache.push_back({m.Width, m.Height, m.RefreshRate});
    }
    return cache;
}
void RefreshAnisotropy() {}
}  // namespace gfx

namespace audio {
void SetMasterVolume(int) {}  // applies when the game runs
}  // namespace audio

namespace dsmix {  // the sound mixer runs in the game
bool Active() { return false; }
int Peak() { return 0; }
const char* EnvName() { return ""; }
const char* MapName() { return ""; }
int EnvCount() { return 0; }
const char* EnvNameAt(int) { return ""; }
int& Override() {
    static int o = -1;
    return o;
}
bool IsUnderwater() { return false; }
int HiResFound() { return 0; }
int HiResActive() { return 0; }
float HiResMB() { return 0; }
}  // namespace dsmix

namespace overlay {
bool Restart() { return false; }  // the game's F1 only
}  // namespace overlay

namespace postfx {
void DrawDebugTab() {}
}  // namespace postfx

namespace ssao {
void Refresh() {}
const char* Status() { return "applies in game"; }
float Openness() { return -1.0f; }
}  // namespace ssao

namespace input {
// Rebinding in the launcher is fed from the window procedure (menu::FeedMessage).
uint8_t CapturePress() { return 0; }
const Monitor& GetMonitor() {
    static Monitor m;
    return m;
}
bool Walking() { return false; }
float SpeedLevel() { return 1.0f; }
}  // namespace input
