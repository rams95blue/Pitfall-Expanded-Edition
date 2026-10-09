#pragma once
#include <vector>

namespace jiggle {

struct DebugSpring {
    float bone[3], point[3];  // animated bone / simulated point, world space
    const char* name;
};
void DebugSprings(std::vector<DebugSpring>& out, int* rigs);  // all characters with jiggle bones
void Kick(float speed);                                      // push every spring (debug)

}  // namespace jiggle
