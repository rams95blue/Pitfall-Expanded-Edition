// The cutscene watcher (F1 > Cutscenes).
//
// Story movies: the game's six FMVs (Data\Smo\001b, 001, 001c, 002, 003, 004; the player picks
// one by zone at 0x6CB260) play inside the menu through Bink (movies.cpp viewer), replacements
// included. In-engine cutscenes: every EICinematic instance of the current map (type 0x90DA34,
// +0x27C = how often it has played), started like the script native StartCinematic (0x53EFA0 ->
// EICinematic::Start 0x430A10). That runs the scene for real, script included (it may move Harry,
// open doors or change the map's state), so the tab says so; the automatic cutscene skip leaves
// a scene started from here alone.
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../ui/menu.h"
#include "cinema.h"

namespace levels { bool InLevel(); }

namespace cinema {
namespace {

struct Movie {
    const char* file;
    const char* title;
};
const Movie kMovies[] = {
    {"001b", "Opening, part 1"}, {"001", "Opening, part 2"}, {"001c", "Opening, part 3"},
    {"002", "Story movie 2"},    {"003", "Story movie 3"},   {"004", "Story movie 4"},
};
int g_playing = -1;
int g_sinceDraw = 0;  // frames since the tab was drawn (the movie stops when it is not shown)

bool Exists(const std::string& p) {
    const DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

void MovieSection() {
    ImGui::SeparatorText("Story movies");
    ImGui::TextDisabled("Played here in the menu (with sound). Replacements in Game\\mods\\movies play too.");
    const float sc = menu::Scale();
    for (int i = 0; i < static_cast<int>(sizeof(kMovies) / sizeof(kMovies[0])); ++i) {
        char path[64];
        std::snprintf(path, sizeof(path), "./Data/Smo/%s.smo", kMovies[i].file);
        ImGui::PushID(i);
        const bool here = Exists(path);
        if (!here) ImGui::BeginDisabled();
        if (ImGui::Button(g_playing == i ? "Stop" : "Watch", ImVec2(70 * sc, 0))) {
            if (g_playing == i) {
                movies::ViewerClose();
                g_playing = -1;
            } else if (movies::ViewerOpen(path)) {
                g_playing = i;
            }
        }
        if (!here) ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("%s  (%s.smo)", kMovies[i].title, kMovies[i].file);
        ImGui::PopID();
    }
}

void PlayerSection() {
    if (g_playing < 0) return;
    ImGui::SeparatorText(kMovies[g_playing].title);
    const float sc = menu::Scale();
    void* dev = *reinterpret_cast<void* volatile*>(0x941080);
    void* tex = nullptr;
    unsigned w = 0, h = 0;
    if (!movies::ViewerFrame(dev, &tex, &w, &h)) {
        g_playing = -1;
        return;
    }
    unsigned f = 0, n = 0;
    movies::ViewerProgress(&f, &n);
    if (ImGui::Button(movies::ViewerPaused() ? "Play" : "Pause", ImVec2(70 * sc, 0))) movies::ViewerPause(!movies::ViewerPaused());
    ImGui::SameLine();
    if (ImGui::Button("Stop", ImVec2(70 * sc, 0))) {
        movies::ViewerClose();
        g_playing = -1;
        return;
    }
    ImGui::SameLine();
    int pos = static_cast<int>(f);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("##pos", &pos, 1, n > 1 ? static_cast<int>(n) : 1, "frame %d") && n > 1) movies::ViewerSeek(static_cast<unsigned>(pos));
    if (tex && w && h) {
        // as large as fits under the controls, leaving the lists a few lines
        const ImVec2 room = ImGui::GetContentRegionAvail();
        float dw = room.x, dh = room.x * static_cast<float>(h) / static_cast<float>(w);
        const float maxH = room.y - ImGui::GetFrameHeightWithSpacing() * 3;
        if (maxH > 100 && dh > maxH) dh = maxH, dw = maxH * static_cast<float>(w) / static_cast<float>(h);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room.x - dw) * 0.5f);
        ImGui::Image(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(tex))), ImVec2(dw, dh));
    }
}

void SceneSection() {
    ImGui::SeparatorText("In-engine cutscenes of this map");
    if (!levels::InLevel()) {
        ImGui::TextDisabled("Load a map to list its cutscenes.");
        return;
    }
    ImGui::TextWrapped("Watch closes the menu and plays the scene for real: its script runs too, so it can move Harry, open "
                       "doors or change the map like the first time. Saving afterwards keeps those changes.");
    const std::vector<objedit::Cinematic> list = objedit::Cinematics();
    if (list.empty()) {
        ImGui::TextDisabled("None found in this map (or still reading the map).");
        return;
    }
    const float sc = menu::Scale();
    for (const objedit::Cinematic& c : list) {
        ImGui::PushID(reinterpret_cast<const void*>(c.inst));
        if (ImGui::Button("Watch", ImVec2(70 * sc, 0))) {
            movies::ViewerClose();
            g_playing = -1;
            cutscenes::AllowNext();
            objedit::PlayCinematic(c.inst);
            menu::RequestClose();
            LOG("cinema: watch %s", c.name.c_str());
        }
        ImGui::SameLine();
        char nm[96];
        if (c.name.empty() || c.name[0] == '?') std::snprintf(nm, sizeof(nm), "Cutscene %s", c.name.size() > 3 ? c.name.c_str() + 3 : "");
        else std::snprintf(nm, sizeof(nm), "%s", c.name.c_str());
        if (c.played > 0) ImGui::Text("%s  (played %d)", nm, c.played);
        else ImGui::TextDisabled("%s  (not played yet)", nm);
        ImGui::PopID();
    }
}

void Tab() {
    g_sinceDraw = 0;
    {
        const char* modes[] = {"Play them", "Skip in-engine cutscenes", "Skip cutscenes and story movies"};
        ImGui::SetNextItemWidth(260 * menu::Scale());
        if (ImGui::Combo("Cutscenes during play", &g_cfg.skipCutscenes, modes, 3)) SaveConfig();
        menu::Help("Skip uses the game's own cutscene skip (the scene jumps to its end, its script still runs).\n"
                   "The skip key (Controls) skips the one playing whatever this is set to.");
    }
    PlayerSection();
    MovieSection();
    SceneSection();
}

}  // namespace

void DrawSection() { Tab(); }

// every frame (overlay): a movie stops when its tab is no longer shown (menu closed, other tab)
void OnFrame() {
    if (g_playing >= 0 && ++g_sinceDraw > 3) {
        movies::ViewerClose();
        g_playing = -1;
    }
}

void Install() { menu::AddTab("Cutscenes", Tab); }

}  // namespace cinema
