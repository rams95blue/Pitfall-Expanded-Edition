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
    bool inPlace = false;  // keep the map where it is (no move to the spawn): building into a game level
    uint32_t primFlags = 0;  // the prims' vertex layout (0: 0x2000002E, with normals)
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

// ---- level exits and arrival points (campaigns). A trigger_changelevel brush entity is an exit:
// when Harry's feet enter its box the game goes to the level "map" names (a campaign map's file name,
// a new-map slot "u01", or any game level "a04"), at the arrival point "spawn" names there if any
// (an info_teleport_destination, or an info_player_start, with that "targetname"; else the level's
// own start). Boxes and points in game units (the map moved like its world). ptlefix reads them as
// text: "exit lx ly lz hx hy hz <map> [spawn]" and "spawn <name> x y z yaw" lines (exits.cpp).
struct Exit {
    float lo[3], hi[3];
    std::string map, spawn;
};
struct Spawn {
    std::string name;
    float pos[3];
    float yaw = 0;
};
void ExitsOf(const Map& m, const Options& o, std::vector<Exit>& exits, std::vector<Spawn>& spawns);
std::string ExitsText(const std::vector<Exit>& exits, const std::vector<Spawn>& spawns);
void ParseExits(const std::string& text, std::vector<Exit>& exits, std::vector<Spawn>& spawns);

// ---- game objects from point entities: a "template" key ("<level>:<instance name>" or
// "<level>:<Class>#<n>", a record of a shipped level to copy), or one of the palette's classnames
// (ptle_scorpion, ptle_howler_monkey... tools/mapc/entities.py's PALETTE). The origin is the feet.
struct Placed {
    std::string cls, spec, name;  // spec "<level>:<name or Class#n>"; name = "targetname" or ""
    float pos[3];
    // what comes along ("bring" key): < 0 the object alone; 0 what it's linked to (what it names, the
    // triggers near it naming it); > 0 that, and everything standing within this many game units
    // (the crocodile's quicksand, an idol's marker)
    float bring = -1;
};
std::vector<Placed> TemplatesOf(const Map& m, const Options& o);
// the palette: classname, template, description (for editors)
struct PaletteEntry {
    const char* cls;
    const char* spec;
    const char* what;
    float bring = -1;  // Placed::bring for it
};
const std::vector<PaletteEntry>& EntityPalette();

// ---- building into a game level (the Map Editor's "Build into the level"). The map's brushes, where
// they are (editor units / 12 = the level's game units), go into the level's own world model: their
// prims at the end of the nearest groups (by the groups' EIStaticSubModel boxes), the vertex ranges
// after all the others, and one collision octree rebuilt over the level's polygons and the new ones
// (a second collision mesh is never tested by the game). In the level file only floats change: the
// boxes and spheres of the sub-models that took prims and of their bound-tree ancestors. Objects,
// lights, the BSP and the Havok world are left as they are. `level` / `model` are the game's own
// (each build starts from them). `shaders` gets the shaders the new prims use (for the dataset).
// the world model a level file draws (its sub-models' model hash, the most used), 0 if none
uint32_t WorldModelOf(const Bytes& level);
bool MergeIntoLevel(const Map& m, const Bytes& level, const Bytes& model, uint32_t modelHash, Bytes& outLevel, Bytes& outModel,
                    std::vector<uint32_t>& shaders, std::string& log, std::string& err);

}  // namespace mapcore
