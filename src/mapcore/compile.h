// Map compiler: a brush map (mapfile.h) -> a PTLE world model (render meshes, baked vertex light and
// EColOctree collision), a level file built on a template level (the gym's), and the level's dataset.
// C++ twin of tools/mapc (mapc.py, level.py, tools/level/model.py, levelhead.py); for the same map
// the model and level are the same bytes as mapc.py writes.
//
// Used by the dll (the in-game editor, and building user maps at start-up) and the launcher's editor
// (checking a map compiles).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "mapfile.h"

namespace mapcore {

using Bytes = std::vector<uint8_t>;

uint32_t Crc32Upper(const char* s);

struct Options {
    double scale = 1.0 / 12.0;  // editor units (inches) -> game units (about a foot)
    double chunk = 1024;        // editor units per model group (culling cell)
    double spawn[3] = {7.31, 95.32, 0};  // where the gym's script puts Harry's feet: the map is moved
                                         // so that info_player_start lands there
    uint32_t defaultShader = 0x57EC9648;  // gym_grass
};

struct GroupBounds {
    double box[6];     // min, max
    double sphere[4];  // centre, radius
};

struct Model {
    Bytes blob;
    std::vector<GroupBounds> groups;
    int brushes = 0, faces = 0, polys = 0;
};

// shader of a texture name: a material name (materials.h), "ptle_XXXXXXXX" / 8 hex digits, else
// `def` (unknown = false)
uint32_t ShaderOf(const std::string& tex, uint32_t def, bool* known = nullptr);

// The world model. `name` is the model's name (the level's). The map is moved to the spawn first
// (a copy: `m` is left as it is).
bool CompileModel(const Map& m, const char* name, const Options& o, Model& out, std::string& err);

// A level file for the model: the template's graph with its static sub-models and bound tree
// replaced by one EIStaticSubModel per model group, its ERLevel named `name`; the rest (lights,
// splines, BSP, Havok world, game instances) kept.
bool BuildLevel(const Bytes& tmpl, uint32_t modelHash, const char* name, const std::vector<GroupBounds>& groups, Bytes& out,
                std::string& err);

// Everything for a map named `name` (3 letters, like "gym"): model and level; the level built on
// `tmpl` (the gym's level, or the map's own saved level to keep its objects); keepInstances false
// removes the template's game instances (a new map: the gym's objects go).
// ---- water: func_water brush entities become the game's water (EIWaterType instances, 102-byte
// records v1: +0 name hash, +4 size x, +8 size y, +12 depth, +16 position (the surface's centre),
// +28 zeros, +40 a float (1.0), +44 1, +45 the water type (waterdata.qdp's table, 0..9), then the
// QuickData path). Each makes a wave patch over the top of its brushes and water Harry swims in
// below it; the brushes themselves are not drawn. Keys: "type" (default 6, the jungle river's).
struct Water {
    float size[3];  // x, y, depth (game units)
    float pos[3];   // surface centre (game units, moved like the world: the start point at the spawn)
    int type;
    std::string name;
};
std::vector<Water> WatersOf(const Map& m, const Options& o);
// a record for `w` made from a record of another level (`donor`, 102 bytes); false if it isn't one
bool WaterRecord(const Bytes& donor, const Water& w, Bytes& out);

bool CompileLevel(const Map& m, const char* name, const Bytes& tmpl, bool keepInstances, const Options& o, Bytes& model, Bytes& level,
                  std::string& log, std::string& err);

}  // namespace mapcore
