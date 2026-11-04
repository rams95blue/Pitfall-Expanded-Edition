#pragma once
struct IDirect3DDevice9;
struct HWND__;

namespace overlay {
void OnDeviceCreated(IDirect3DDevice9* dev, HWND__* hwnd);
void BeforeReset();
void AfterReset();
bool IsOpen();
void ShowNote(const char* text);
void ShowNoteFor(const char* text, double seconds);  // a longer note (a level's known problem): the tip channel
// a tip in the HUD (TipsInHud): lines split by \n, queued after the one showing (game or render thread)
void ShowTip(const char* text, double seconds);
void ShowTipIcon(const char* text, double seconds, const char* icon);  // with the game's icon texture beside it
void ShowCaption(const char* text, double seconds);  // cinematic text: the lowest bottom-centre line
void ClearTips();
void PreviewTexts();  // one on-screen text of each kind (F1 > HUD)
bool Restart();  // F1 > Restart the game: a new copy, then this one quits
void ShowZone(const char* text, double seconds);  // a level's or area's name, bottom centre
void ShowExit(const char* text, double seconds);  // "To <level>" by an exit, under the name's line
void ResetTimer();  // a short message at the bottom of the screen (2 s)
}  // namespace overlay
