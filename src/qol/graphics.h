#pragma once
#include <vector>

struct GameSettings;
struct IDirect3D9;

namespace gfx {
struct Mode {
    unsigned width, height, refresh;
};
void Install();
void ApplyGameOptions(GameSettings& s);
void RefreshAnisotropy();          // re-read g_cfg.anisotropy (live)
std::vector<Mode> DisplayModes();  // X8R8G8B8 modes of the game's adapter
void DebugSetD3D(IDirect3D9* d3d); // overlay test host only
}  // namespace gfx
