// Launcher > Maps: the map editor (src/mapcore/editor.cpp) outside the game. It edits the same
// Game\mods\maps\<map>.map files as F1 > Maps; the game compiles them when it starts. Saving here
// checks that the map compiles (the world model; the level is made in the game).
#include <windows.h>

#include <string>

#include "../mapcore/compile.h"
#include "../mapcore/editor.h"
#include "imgui.h"
#include "../qol/debugbox_data.h"

namespace maps {
namespace {

std::string g_game;  // the Game folder, with a trailing backslash

std::string Name(int i) {
    if (i == 8) return "box";
    char b[8];
    std::snprintf(b, sizeof(b), "u%02d", i + 1);
    return b;
}
std::string Path(int i) { return g_game + "mods\\maps\\" + Name(i) + ".map"; }
bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

mapcore::EditorHost& Host() {
    static mapcore::EditorHost h;
    static bool init = false;
    if (init) return h;
    init = true;
    h.inGame = false;
    h.slots = 9;
    h.name = Name;
    h.hasFile = [](int i) { return Exists(Path(i)); };
    h.load = [](int i, mapcore::Map& m, std::string& err) {
        if (Exists(Path(i))) return mapcore::Load(Path(i), m, err);
        if (i == 8) return mapcore::Parse(debugbox::kMap, m, err);
        err = "no world yet";
        return false;
    };
    h.builtinBox = [](mapcore::Map& m, std::string& err) { return mapcore::Parse(debugbox::kMap, m, err); };
    h.save = [](int i, const mapcore::Map& m, std::string& msg) {
        mapcore::Model md;
        std::string err;
        if (!mapcore::CompileModel(m, Name(i).c_str(), mapcore::Options(), md, err)) {
            msg = "not saved: " + err;
            return false;
        }
        CreateDirectoryA((g_game + "mods").c_str(), nullptr);
        CreateDirectoryA((g_game + "mods\\maps").c_str(), nullptr);
        if (!mapcore::Save(Path(i), m, err)) {
            msg = err;
            return false;
        }
        char b[200];
        std::snprintf(b, sizeof(b), "saved: %d brushes, %d faces, %d collision polygons. The game builds it when it starts (book or F1 > Maps).",
                      md.brushes, md.faces, md.polys);
        msg = b;
        return true;
    };
    h.remove = [](int i, std::string& msg) {
        DeleteFileA(Path(i).c_str());
        DeleteFileA((g_game + "mods\\res\\Levels\\" + Name(i) + ".bin").c_str());
        msg = Name(i) + (i == 8 ? ": back to the built-in debug box" : " deleted");
        return true;
    };
    h.status = [](int i) -> std::string {
        return Exists(Path(i)) ? "Game\\mods\\maps\\" + Name(i) + ".map" : (i == 8 ? "the built-in debug box" : "");
    };
    return h;
}

}  // namespace

void SetGameDir(const std::string& dir) {
    g_game = dir;
    if (!g_game.empty() && g_game.back() != '\\' && g_game.back() != '/') g_game += '\\';
}
void Tab() {
    // the full editor (its own window: 3D and three 2D views, more tools, autosaves)
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    std::string exe = self;
    exe = exe.substr(0, exe.find_last_of("\\/") + 1) + "PTLE Map Editor.exe";
    if (Exists(exe)) {
        if (ImGui::Button("Open the Map Editor (full)")) {
            std::string cmd = "\"" + exe + "\"";
            STARTUPINFOA si = {};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi = {};
            if (CreateProcessA(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("a 3D view and top / front / side views, clip, carve, hollow, autosaves; opens these maps too");
    }
    mapcore::DrawEditor(Host());
}

}  // namespace maps
