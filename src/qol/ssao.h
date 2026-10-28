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
void* PresentEntry();          // ssao's Present hook (head of the chain), or null
void ChainPresent(void* next); // what it calls next
}  // namespace ssao
