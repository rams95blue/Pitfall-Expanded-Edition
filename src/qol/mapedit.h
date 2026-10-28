// Map files (phases 2 and 3 of the editor): saving object edits into a map's level file, and
// new maps made from the test map's field. See mapedit.cpp.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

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
bool BoxAvailable();  // the debug box (map "box") can be loaded
void BuildUserDatasets();  // after the test map's dataset is ready (testscene calls it)
void Install();

}  // namespace mapedit
