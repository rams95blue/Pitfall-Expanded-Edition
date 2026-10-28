// The map editor (Dear ImGui), shared by the in-game F1 menu (dll: compiles and reloads the map
// live) and the launcher's Maps tab (edits the same files; the game compiles them when it starts).
// Both read and write Valve 220 .map files (mapfile.h) in Game\mods\maps, which TrenchBroom opens too.
#pragma once
#include <functional>
#include <string>

#include "mapfile.h"

namespace mapcore {

struct EditorHost {
    bool inGame = false;
    int slots = 0;
    std::function<std::string(int)> name;                       // "u01", ..., "box"
    std::function<bool(int)> hasFile;                           // the slot has a .map of its own
    std::function<bool(int, Map&, std::string&)> load;          // the slot's source (file or built-in)
    std::function<bool(Map&, std::string&)> builtinBox;         // the debug box's built-in source
    std::function<bool(int, const Map&, std::string&)> save;    // write (and, in game, compile and put in)
    std::function<bool(int, std::string&)> remove;              // delete the slot's world
    std::function<std::string(int)> status;                     // a line about the slot ("in the game: ...")
    // in game only
    std::function<bool(double*)> harry;   // Harry's feet, game units
    std::function<int()> current;         // the slot loaded now, or -1
    std::function<void(int, bool)> play;  // load the slot (true: keep Harry where he is if it's loaded)
};

void DrawEditor(EditorHost& host);

}  // namespace mapcore
