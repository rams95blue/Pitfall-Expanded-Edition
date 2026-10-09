#pragma once
struct IDirect3DDevice9;

namespace ssao {
void OnDevice(IDirect3DDevice9* dev);
void BeforeReset();
void AfterReset();
void Refresh();        // after a menu toggle
const char* Status();
void* PresentEntry();          // ssao's Present hook (head of the chain), or null
void ChainPresent(void* next); // what it calls next
}  // namespace ssao
