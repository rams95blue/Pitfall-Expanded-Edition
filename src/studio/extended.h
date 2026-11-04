// "ptfextended": a debug map of its own (a level the game never had, in the F1 map list) holding what
// the game cut. An original map: a plane with a pad per piece of cut content in rows in front of the
// start point, compiled like the Map Editor's maps (on the gym's level and dataset, as the debug box
// is), each piece brought in with every resource it needs from its own level. The pieces are a table
// (kExhibits in extended.cpp): a new find is one more line, and the map gets a pad for it.
//
// Built from the player's own game files (the launcher's Levels tab, or tools/level/inventory/
// build_extended) into a mod pack, Game\mods\packs\PTF Extended\res\{Levels,Datasets}\ptfextended.bin;
// ptlefix gives the game a level description for it (mapedit.cpp) when the pack is there.
#pragma once
#include <cstdint>
#include <string>

namespace studio {

class Archive;

extern const char* const kExtendedName;   // "ptfextended"
extern const uint32_t kExtendedBase;      // the gym (0xE9809967): the level and dataset it is built on

bool BuildExtended(const Archive& a, std::string& log);
bool ExtendedBuilt(const Archive& a);
bool RemoveExtended(const Archive& a, std::string& msg);

}  // namespace studio
