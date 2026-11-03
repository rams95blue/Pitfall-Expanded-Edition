// PTLE Map Editor: the game's own textures in the 3D view. A surface names a shader (Shaders
// section: name, then fields; its first texture's hash at the name's end + 43), the shader a texture
// (Textures section: "TXFL", name, format, size, then the top mip level: DXT1, DXT3, 8-bit
// palettized or 32-bit, the last two in the Xbox's Morton order). Read from the game's archives
// (backdrop.cpp opens them), else from a level's own dataset; made into Direct3D textures with
// their mip levels, kept for the session (managed: a device reset keeps them).
#pragma once
#include <d3d9.h>

#include <cstdint>
#include <string>

namespace leveldata {
struct Dataset;
}

namespace editor {

struct GameTex {
    IDirect3DTexture9* tex = nullptr;
    unsigned w = 0, h = 0;
    bool alpha = false;  // has see-through texels (cut-outs: leaves, fences)
};

void GameTexSetDevice(IDirect3DDevice9* dev);
// the texture of a shader (nullptr tex if it has none or can't be read); `ds` is looked in when the
// archives don't have it (a level's own resources)
const GameTex& GameTextureOfShader(uint32_t shader, const leveldata::Dataset* ds = nullptr);
// the texture of a map material (a material name, ptle_XXXXXXXX or 8 hex digits: mapcore::ShaderOf)
const GameTex& GameTextureOfMaterial(const std::string& material);
void GameTexReleaseAll();

}  // namespace editor
