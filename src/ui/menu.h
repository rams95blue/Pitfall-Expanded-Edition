// The ptlefix settings UI (Dear ImGui), shared by the in-game F1 overlay and the launcher.
//
// The caller owns the ImGui context, backends and frame; this module only draws widgets and
// edits g_cfg / bindings::g_binds. Key capture for rebinding comes from two places: the host's
// WndProc (FeedMessage, catches short taps and mouse buttons) and input::CapturePress (polled).
#pragma once
#include <windows.h>

#include <cstdint>

namespace menu {

enum class Host { Game, Launcher };

struct Tab {
    const char* name;
    void (*draw)();
    void (*drawUser)(void*) = nullptr;  // instead of draw, for plugin tabs
    void* user = nullptr;
};

void Init(Host host, float scale);   // also snapshots g_cfg for the "restart needed" tags
void Snapshot();                     // re-snapshot after Save in the launcher
void ForceTab(int index);            // select a tab on the next frame
void AddTab(const char* name, void (*draw)());
void SetTabHidden(const char* name, bool hidden);
void SetTabExtra(void (*fn)(const char* tab));  // drawn at the end of every tab (nullptr: none)  // a tab added with AddTab, shown or not
void RequestClose();
void SetTextPreview(void (*fn)());  // the overlay's preview of the on-screen texts (game only)
void SetTimerReset(void (*fn)());  // the overlay's speedrun timer (game only)  // closes the in-game menu after this frame  // extra host tabs, drawn before "About"
void AddTabUser(const char* name, void (*draw)(void*), void* user);  // plugin tabs
void RemoveTabUser(void* user);

// Draws the tab bar filling the current window's content region, leaving `footer` pixels.
void DrawTabs(float footer);
// Whole in-game window (title, tabs, Save/Close footer). Returns false when closed.
bool DrawGameWindow();

void UpdateCapture();                // once per frame, before drawing
bool Capturing();
const char* CaptureLabel();
void CancelCapture();
void FeedMessage(UINT msg, WPARAM wp, LPARAM lp);  // from the host WndProc

void SetStatus(const char* text);
const char* Status();                // current status line or nullptr
bool NeedsRestart();
float Scale();

// widgets also used by host tabs
void Help(const char* text);
bool TriState(const char* label, int* v, const char* firstItem = "Launcher setting");
void KeyButton(const char* id, uint8_t* target, const char* label);

}  // namespace menu
