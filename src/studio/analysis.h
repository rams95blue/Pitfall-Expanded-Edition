// Level checks for the level studio: what keeps a level from loading or playing right, each with a
// fix where one can be made in the level's copy.
//   * object kinds the game skips (a class it doesn't have, or another version of it)
//   * resources the objects name that the level's dataset lacks, while the game's archives have them
//     (the "missing component": brought in from the archive)
//   * no start point (Harry appears at the origin): one is added at the view's centre
//   * what the in-game repair left out (mods\repair): made permanent in the copy, or cleared
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "leveldoc.h"

namespace studio {

struct Finding {
    int severity = 0;  // 0 note, 1 warning, 2 breaks the level
    std::string text;
    std::string fixLabel;  // "" = no fix here
    std::function<bool(LevelDoc&, std::string&)> fix;
};

std::vector<Finding> Check(const Archive& a, const LevelDoc& d, const float* viewCentre);
std::string RepairFile(const Archive& a, const LevelDoc& d);  // mods\repair\<hash>[-proto].txt

}  // namespace studio
