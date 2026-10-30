#pragma once
struct IDirect3DDevice9;
struct HWND__;

namespace overlay {
void OnDeviceCreated(IDirect3DDevice9* dev, HWND__* hwnd);
void BeforeReset();
void AfterReset();
bool IsOpen();
void ShowNote(const char* text);
void ShowNoteFor(const char* text, double seconds);  // a longer note (a level's known problem)
void ResetTimer();  // a short message at the bottom of the screen (2 s)
}  // namespace overlay
