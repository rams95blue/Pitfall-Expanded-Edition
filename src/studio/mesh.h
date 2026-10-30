// A game model (Models section; ERModel::Read 0x622080) as triangles, for the level studio's 3D view.
// Layout: tools/level/model.py. Positions in the model's own units (a level's world model: world
// coordinates, Z up).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace studio {

struct MeshVertex {
    float x, y, z;
    uint32_t color;  // ARGB (the model's vertex colour: baked light), else grey
    float u, v;
};
struct MeshPart {
    uint32_t shader = 0;
    uint32_t first = 0, count = 0;  // triangles (index triples) in Mesh::index
};
struct Mesh {
    std::string name;
    std::vector<MeshVertex> verts;
    std::vector<uint32_t> index;
    std::vector<MeshPart> parts;
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    bool Read(const uint8_t* p, size_t n, std::string& err);
};

}  // namespace studio
