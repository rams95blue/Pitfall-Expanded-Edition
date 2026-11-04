// Map files (phases 2 and 3 of the editor): saving object edits into a map's level file, and
// new maps made from the test map's field. See mapedit.cpp.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "../mapcore/compile.h"
#include "../mapcore/mapfile.h"

namespace mapedit {

using Bytes = std::vector<uint8_t>;

struct Vec3 {
    float v[3];
};
struct Added {
    std::string cls;
    uint16_t version = 0;
    Bytes rec;          // a record to copy (hash first); renamed when saved
    std::string base;   // name stem for the copy
    Vec3 pos;
};
struct Pending {
    std::map<uint32_t, Vec3> moves;    // instance hash -> new position
    std::map<uint32_t, Vec3> loadPos;  // where those were when the map loaded (finds unnamed records)
    std::vector<uint32_t> deletes;
    std::vector<Added> adds;
    bool Empty() const { return moves.empty() && deletes.empty() && adds.empty(); }
};

// The record of instance `hash` in the current map file (for Duplicate), with its class and
// version. `known` = every instance hash of the map (record boundaries).
bool RecordOf(uint32_t levelHash, uint32_t hash, const std::vector<uint32_t>& known, Added& out);
// Templates for "Add": one record per class found in the test map's level file and the test map's cast.
std::vector<Added> Palette(uint32_t levelHash);

bool Save(const std::string& map, uint32_t levelHash, const Pending& p, const std::vector<uint32_t>& known, std::string& msg);
bool Revert(const std::string& map, uint32_t levelHash, std::string& msg);
bool HasSaved(const std::string& map);
// story maps with saved edits (Game\mods\res\Levels\<map>.bin), and putting them all back
std::vector<std::string> EditedMaps();
int RevertAll(std::string& msg);
// [System] TemporaryMapEdits: delete the story maps' edits (at start-up, before the overlay is read,
// and when the game closes)
void DropTemporary(const char* when);
// Names the current level file gives its instances ("hash, name hashing to it" records).
std::vector<std::pair<uint32_t, std::string>> Names(uint32_t levelHash);

// new maps: slots u01..u08 (the index can only grow at start-up, so the names are reserved then)
int SlotCount();
std::string SlotName(int i);
bool SlotExists(int i);
bool CreateMap(int i, std::string& msg);
bool DeleteMap(int i, std::string& msg);
// brush worlds (Game\mods\maps\<map>.map, compiled by src/mapcore): 0..7 the slots u01..u08,
// 8 "box" (the debug box; built-in source while there is no box.map)
int WorldCount();
// the exits and arrival points drawn in a slot's (or the box's) map source; false if `levelHash`
// isn't one of them (src/qol/exits.cpp)
bool WorldExits(uint32_t levelHash, std::vector<mapcore::Exit>& exits, std::vector<mapcore::Spawn>& spawns);
std::string WorldName(int i);
std::string WorldPath(int i);
bool HasWorldFile(int i);
bool WorldOn(int i);          // compiled and in the game
const char* WorldLog(int i);  // the last compile's summary
bool WorldSource(int i, mapcore::Map& m, std::string& err);  // the .map, or the built-in box
bool BuiltinBox(mapcore::Map& m, std::string& err);
// save the map's source, compile it and put it into the game (the map then has to be (re)loaded)
bool ApplyWorld(int i, const mapcore::Map& m, std::string& msg);
bool DeleteWorld(int i, std::string& msg);
bool BoxAvailable();  // the debug box (map "box") can be loaded
void BuildUserDatasets();  // after the test map's dataset is ready (testscene calls it)
void Install();

}  // namespace mapedit
