#pragma once
struct IDirect3DDevice9;

namespace icons {
// the game's texture `name` (e.g. "icon_inv_raft") as an ImTextureID made on `dev`, or nullptr;
// cached (render thread). `aspect` gets width / height.
void* Get(IDirect3DDevice9* dev, const char* name, float* aspect = nullptr);
}  // namespace icons
