// The cutscene watcher (F1 > System): replay the story movies inside the menu and start the current
// map's in-engine cutscenes on demand.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace objedit {
struct Cinematic {
    uintptr_t inst;
    std::string name;
    int played;
};
std::vector<Cinematic> Cinematics();  // the current map's (refreshed while asked for)
void PlayCinematic(uintptr_t inst);   // queued for the game thread
}  // namespace objedit

namespace movies {
bool ViewerOpen(const char* path);
void ViewerClose();
bool ViewerPlaying();
void ViewerPause(bool on);
bool ViewerPaused();
void ViewerProgress(unsigned* frame, unsigned* frames);
void ViewerSeek(unsigned frame);
bool ViewerFrame(void* device, void** tex, unsigned* w, unsigned* h);
}  // namespace movies

namespace cinema {
void DrawSection();
}  // namespace cinema

namespace cutscenes {
void AllowNext();  // the next cinematic is not auto-skipped (it was asked for)
}  // namespace cutscenes
