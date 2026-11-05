// Diagnostic trace ([Debug] Trace=1): see diag.cpp.
#pragma once
#include <cstdint>

struct IDirect3DDevice9;

namespace diag {

struct RenderStats {
    int runs = 0;           // AO / post-processing passes run in the last second
    long mirrorDraws = 0;   // depth-copy draws (MSAA without the depth resolve) in the last second
    float projX = 0, projY = 0;  // projection x/y scale of the main 3D view (field of view)
    long reflDraws = 0, reflSkipped = 0;  // draws into the water reflections in the last second, and those skipped
    int reflPasses = 0;                   // reflection passes (one per water surface in view per frame)
    bool reflHalf = false;                // reflections redrawn every other frame now
};

bool On();
void Install();
void Start();
void Stop();
void Flush();
void Event(const char* fmt, ...);
void CountDraw();
void OnPresent(IDirect3DDevice9* dev);
void NotePresentWait(double seconds);  // time spent inside Direct3D's Present (GPU or VSync wait)

}  // namespace diag
