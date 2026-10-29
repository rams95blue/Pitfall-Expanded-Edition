#pragma once
#include <string>

struct IDirect3DDevice9;
struct IDirect3DSurface9;
struct IDirect3DTexture9;
struct _D3DVIEWPORT9;

namespace postfx {

// Per-map look ([PostFX] defaults, [PostFX.<map>] overrides in ptlefix.ini; F1 > Post FX).
struct Params {
    // colour grading
    float exposure = 0.0f;     // stops
    float contrast = 1.06f;
    float saturation = 1.10f;
    float temperature = 0.0f;  // -1 cool .. +1 warm
    float tint = 0.0f;         // -1 magenta .. +1 green
    float lift[3] = {0, 0, 0};
    float gamma[3] = {1, 1, 1};
    float gain[3] = {1, 1, 1};
    float vignette = 0.20f;
    // bloom
    float bloom = 0.35f;
    float bloomThreshold = 0.65f;
    float bloomKnee = 0.25f;
    float bloomWide = 0.6f;    // weight of the wider (1/8 resolution) glow
    // sun shafts
    float shafts = 0.8f;
    float shaftColor[3] = {1.0f, 0.92f, 0.75f};
    float sunYaw = 35.0f;      // degrees, world (Z up): 0 = +X, 90 = +Y
    float sunPitch = 35.0f;    // degrees above the horizon
    float shaftLength = 0.9f;  // fraction of the way to the sun the blur reaches
    float shaftDecay = 0.94f;
    float shaftRadius = 0.65f; // how far from the sun (screen) the sky may shine
    // depth of field (cutscenes)
    float dofRange = 0.35f;    // in focus: +- this fraction of the focus distance
    float dofStrength = 0.8f;
};

// What ssao::Run hands over once the 3D view is finished (AO already applied).
struct Frame {
    IDirect3DDevice9* dev;
    IDirect3DSurface9* rt;          // back buffer
    const _D3DVIEWPORT9* vp;        // the 3D window
    unsigned w, h;                  // back buffer size
    IDirect3DTexture9* depth;       // INTZ scene depth, or null when not readable this frame
    float A, B;                     // projection: view distance = B / (depth + A)
    const float* proj;              // c24..c27 rows
    const float* view;              // c36..c39 rows, or null
    bool msaa;
    bool depthValid;
};

bool AnyOn();                       // anything here wants ssao::Run (and its resources)
bool AAOn(bool msaa);               // post-process anti-aliasing this frame
void Apply(const Frame& f);         // render-thread
void NoteView(const Frame& f);      // render-thread: just the camera (when Apply does not run)
void OnDevice(IDirect3DDevice9* dev);
void ReleaseDefault();              // before Reset / device change
const char* Status();

// per-map parameters
Params& Current();
const char* MapName();              // "" outside a level
bool MapHasOwn();                   // [PostFX.<map>] exists
void SaveForMap();
void SaveDefault();
void Revert();                      // reload from the ini
std::string Export();               // the [PostFX.<map>] block as text
bool SunScreen(float* x, float* y); // last projected sun position (back buffer pixels)
bool WorldToScreen(const float* world, float* x, float* y, float* dist);  // back buffer pixels, main camera
float HalfFovY();                   // the main view's vertical half FOV (radians), 0 = not known
bool CameraPos(float* out);         // world position of the main camera
bool InCutscene();
void PointSunAtView();              // sun direction = current camera forward
void DrawDebugTab();                // F1 tab (ui code calls this)

}  // namespace postfx
