// "ptfextended": a debug map of its own (a level the game never had, in the F1 map list) holding
// what the game cut. It is built on the developers' largest test level ("0 - justin", 47508760:
// jungle ruins with plane wreckage), with each piece of cut content brought in around the start
// point together with every resource it needs from its own level: the mole (an enemy that throws
// dynamite, with his voice lines and his cutscene's files; only in the unused Sled Run variant), the
// save point object (only in "0 - jacobm"), and effects only the Xbox prototype's levels use.
//
// Built from the player's own game files (the launcher's Levels tab, or tools/level/inventory/
// build_extended) into a mod pack, Game\mods\packs\PTF Extended\res\{Levels,Datasets}\ptfextended.bin;
// ptlefix gives the game a level description for it (mapedit.cpp) when the pack is there. The game's
// files, and 47508760 itself, are left as they are.
#pragma once
#include <cstdint>
#include <string>

namespace studio {

class Archive;

extern const char* const kExtendedName;   // "ptfextended"
extern const uint32_t kExtendedBase;      // 0x47508760, the level it is built on

bool BuildExtended(const Archive& a, std::string& log);
bool ExtendedBuilt(const Archive& a);
bool RemoveExtended(const Archive& a, std::string& msg);

}  // namespace studio
