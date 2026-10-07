#pragma once
struct IDirect3DDevice9;

namespace ssao {
void OnDevice(IDirect3DDevice9* dev);
void BeforeReset();
void AfterReset();
void Refresh();        // after a menu toggle
bool Wanted();         // AO on: the device is created without MSAA
const char* Status();
}  // namespace ssao
