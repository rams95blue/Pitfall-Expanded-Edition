// Diagnostic trace ([Debug] Trace=1): see diag.cpp.
#pragma once
#include <cstdint>

struct IDirect3DDevice9;

namespace diag {

struct RenderStats {
    int runs = 0;           // AO / post-processing passes run in the last second
    long mirrorDraws = 0;   // depth-copy draws (MSAA without the depth resolve) in the last second
    float projX = 0, projY = 0;  // projection x/y scale of the main 3D view (field of view)
};

bool On();
void Install();
void Start();
void Stop();
void Flush();
void Event(const char* fmt, ...);
void CountDraw();
void OnPresent(IDirect3DDevice9* dev);

}  // namespace diag
