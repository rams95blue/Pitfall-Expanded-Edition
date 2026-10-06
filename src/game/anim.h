// Skeleton / animation controller types (see anim.cpp for how they were found).
#pragma once
#include <cstdint>

#include "types.h"

namespace anim {

struct Matrix44 {
    float m[16];  // row-major, row 3 = translation (D3D convention)
};

struct Node {
    int32_t parent;                // 0x00
    PTLE_PAD(0x04, 0xB4);
    const char* name;              // 0xB4 EString (first member: char*)
    PTLE_PAD(0xB8, 0xC0);
};
static_assert(sizeof(Node) == 0xC0, "Node size");

struct Skeleton {
    PTLE_PAD(0x00, 0x14);
    Node* nodes;                   // 0x14
    int32_t count;                 // 0x18
};

struct Controller {
    void* vtable;                  // 0x00
    Matrix44* world;               // 0x04 one per node
    PTLE_PAD(0x08, 0x18);
    Skeleton* skeleton;            // 0x18
    PTLE_PAD(0x1C, 0x5A);
    uint8_t flag5A;                // 0x5A
};

void Install();
int FindNode(const Controller* c, const char* name);  // -1 if absent
void PostCompute(Controller* c, const float* root);  // after every ComputeMatrices (root = node 0's parent matrix)

}  // namespace anim
