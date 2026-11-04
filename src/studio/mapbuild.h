// What a brush map brings into a level besides its world (the Map Editor's "Build into the level" and
// the launcher's campaigns): water volumes (the Jungle Valley's water, as func_water in the dll's own
// maps), game objects copied from shipped levels (point entities with a template, mapcore::TemplatesOf),
// and level exits (mapcore::ExitsOf: written next to the level as exits\<hash>.txt, which ptlefix
// reads: src/qol/exits.cpp).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../mapcore/compile.h"

namespace studio {

class Archive;
class LevelDoc;

// the last build's volumes ("buildwater01".. ) out, `waters` in; false if they can't be (log says why)
bool PutWaters(LevelDoc& d, const std::vector<mapcore::Water>& waters, const Archive& a, std::string& log);
// the last build's objects ("Build_..") out, `placed` in, each with what it needs from its level
int PutTemplates(LevelDoc& d, const std::vector<mapcore::Placed>& placed, const Archive& a, std::string& log);
// a brush map compiled into a level of its own named `name` (3-11 letters), on the gym's level and
// dataset as the Map Editor's new maps and the debug box are: its world, water and game objects
bool CompileOnGym(const Archive& a, const mapcore::Map& m, const std::string& name, LevelDoc& out, std::string& log);
// the level `d` (built by CompileOnGym) saved as <packDir>res\{Levels,Datasets}\<name>.bin
bool SaveBuilt(const LevelDoc& d, const std::string& packDir, std::string& err);
// <pack>\exits\<hash>.txt (an empty text removes it)
bool WriteExits(const std::string& packDir, uint32_t levelHash, const std::string& text);

}  // namespace studio
