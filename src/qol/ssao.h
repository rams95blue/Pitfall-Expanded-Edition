#pragma once
struct IDirect3DDevice9;

namespace ssao {
void OnDevice(IDirect3DDevice9* dev);
bool MainCamera(float* pos, float* fwd);
float Openness();  // share of the top of the view that is open sky / far distance, 0..1 (-1: unknown)  // world position and forward of the main view (last 0.5 s)
void BeforeReset();
void AfterReset();
void Refresh();        // after a menu toggle
const char* Status();
// Debug mode (F1 > Gameplay > Testing, [Debug] DebugView): views for checking the graphics
enum DebugView { kViewOff, kViewGrey, kViewAO, kViewAOGrey, kViewDistance, kViewWire, kViewCount };
const char* DebugViewName(int v);
int GetDebugView();
void SetDebugView(int v);  // saved to the ini
void Probe();              // record the next frame for the AO probe (log + ptlefix_probe_*.bmp)
void* PresentEntry();          // ssao's Present hook (head of the chain), or null
void ChainPresent(void* next); // what it calls next
// a render surface of the game's (RenderSurface: the character shadows, the hi-res water's texture
// layer, an IDirect3DSurface9*): drawn with a cleared depth buffer of its own (RenderTargetDepthFix)
void NoteRenderSurface(void* surface);
}  // namespace ssao
