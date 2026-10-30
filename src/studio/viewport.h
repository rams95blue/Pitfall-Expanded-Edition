// The level studio's 3D view: the level's world model (with its baked vertex light, shaded by face
// direction) drawn by Direct3D 9 into a texture shown in the ImGui window, a free camera, and the
// objects as markers that can be picked and dragged.
#pragma once
#include <d3d9.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "mesh.h"

namespace studio {

struct Marker {
    float pos[3];
    uint32_t color;  // ImGui colour
    int id;          // caller's
    const char* label;
};

class Viewport {
public:
    void SetDevice(IDirect3DDevice9* d) { dev_ = d; }
    void SetMesh(const Mesh* m);  // nullptr: nothing
    void Frame();                 // aim the camera at the whole mesh
    void FrameOn(const float* p, float radius);
    void ReleaseDeviceObjects();  // before the device's Reset
    // draws the view at the current ImGui cursor; `markers` on top. Returns the marker clicked (id),
    // -1 for none. While a marker is selected (selected = its id), Ctrl+drag moves it on its own
    // height: `moved` gets the new position.
    int Draw(float w, float h, const std::vector<Marker>& markers, int selected, const std::function<void(int, const float*)>& moved);
    bool Project(const float* p, float* sx, float* sy) const;  // into the last drawn view
    void Target(float* out) const;                            // the point the camera circles

private:
    IDirect3DDevice9* dev_ = nullptr;
    IDirect3DTexture9* rt_ = nullptr;
    IDirect3DSurface9 *rts_ = nullptr, *ds_ = nullptr;
    IDirect3DVertexBuffer9* vb_ = nullptr;
    UINT rtW_ = 0, rtH_ = 0, tris_ = 0;
    const Mesh* mesh_ = nullptr;
    bool upload_ = false;
    float yaw_ = 0.8f, pitch_ = 0.5f, dist_ = 200, tgt_[3] = {0, 0, 0};
    float view_[16], proj_[16];
    float imgX_ = 0, imgY_ = 0, imgW_ = 1, imgH_ = 1;
    int drag_ = -1;
    bool Ensure(UINT w, UINT h);
    void Upload();
    void Render();
};

}  // namespace studio
