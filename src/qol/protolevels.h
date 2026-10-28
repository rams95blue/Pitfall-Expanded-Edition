// The Xbox prototype's levels, played in place of the PC's (see protolevels.cpp).
#pragma once
#include <cstdint>

namespace protolevels {

int Count();               // imported prototype levels
uint32_t Original(int i);  // the level (hash) it is the prototype of
void Play(int i);          // load level i in its prototype version
bool PlayLevel(uint32_t orig);  // the same by level hash (false if not imported)
uint32_t Active();         // the level now played in its prototype version, or 0
void BeforeLoad(uint32_t hash);  // levels.cpp, before every level load
void Install();

}  // namespace protolevels
