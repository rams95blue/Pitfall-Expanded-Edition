// PTLE Map Editor: one of the game's own levels (story, unused or the Xbox prototype's) shown under
// the map as a backdrop: its world model in the 3D view, its outline in the 2D views, its objects as
// labelled markers. It is for building against (to scale, in place: game units x 12), never written
// into the .map; the map remembers which level it was built against (worldspawn "ptle_backdrop").
// The level's own objects are edited in the launcher's Levels tab (the level studio).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../mapcore/mapfile.h"

namespace leveldata {
struct Dataset;
}

namespace editor {

struct BackdropLevel {
    std::string name, title;  // "a04", "a04  Altar of Huitaca"
    uint32_t hash = 0;
    bool proto = false;
    int kind = 0;  // 0 story, 1 unused, 2 Xbox prototype
};

struct BackdropTri {
    float p[3][3];
    uint32_t c[3];     // ARGB, shaded (untextured view)
    uint32_t lit[3];   // the model's own vertex colour (its baked light)
    float uv[3][2];
    uint32_t shader;   // its surface (gametex.h)
};
struct BackdropMarker {
    mapcore::Vec3 at;
    std::string label;
};

struct Backdrop {
    bool loaded = false;
    std::string name, title;
    std::vector<BackdropTri> tris;
    std::vector<float> edges;  // outline edges for the 2D views: x0 y0 z0 x1 y1 z1 ...
    std::vector<BackdropMarker> markers;
    mapcore::Vec3 lo, hi;
    int stamp = 0;  // changes with every load / clear (the views rebuild)
    // what shows
    bool in3d = true, in2d = true, objects = true;
    bool cull = true;      // the 3D view leaves the level's back faces out (see in from outside)
    float opacity = 1.0f;  // the 3D view's (below 1: see-through)
    bool light2x = false;  // its vertex colours are half-scale (0x80 = full light): textures x2
};
extern Backdrop g_backdrop;

// the levels of the game in `gameDir` (empty if its archives can't be read)
const std::vector<BackdropLevel>& BackdropLevels(const std::string& gameDir);
bool LoadBackdrop(const std::string& gameDir, const BackdropLevel& lv, std::string& msg);
bool LoadBackdropByName(const std::string& gameDir, const std::string& name, std::string& msg);  // "a04", "proto:a04"
void ClearBackdrop();
std::string BackdropKey(const BackdropLevel& lv);  // what worldspawn "ptle_backdrop" holds

const leveldata::Dataset* BackdropDataset();  // the level's own resources (textures not in the archives)

// "Build into the level": the map's brushes (and func_water volumes, as the game's water), where they are, merged into the backdrop level's own world
// model (drawn and collided with) and saved as that level's edited copy (Game\mods\packs\Edited
// <level>: the game loads it instead of its own; its objects, from the level studio's edits if any,
// kept). Every build starts from the game's own model, so building again replaces the last one.
bool BuildIntoLevel(const mapcore::Map& map, std::string& msg);
// the copy from before the last build put back (kept in "Edited <level>\before the last build")
bool UndoLevelBuild(std::string& msg);
// that copy removed: the level as the game has it again
bool RemoveLevelBuild(std::string& msg);

// nearest hit of a ray on the backdrop's triangles (editor units); false if none
bool BackdropRay(mapcore::Vec3 o, mapcore::Vec3 dir, double& t, mapcore::Vec3& n);

}  // namespace editor
