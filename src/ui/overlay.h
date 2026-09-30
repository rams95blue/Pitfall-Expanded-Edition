#pragma once
struct IDirect3DDevice9;
struct HWND__;

namespace overlay {
void OnDeviceCreated(IDirect3DDevice9* dev, HWND__* hwnd);
void BeforeReset();
void AfterReset();
bool IsOpen();
}  // namespace overlay
