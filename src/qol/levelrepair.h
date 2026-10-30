// Broken levels: what crashes them is found and left out, in a loop if asked (levelrepair.cpp).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace levelrepair {

void Install();
void BeforeLoad(uint32_t levelHash);  // levels.cpp, before the game loads a level
void OnCrash(void* exceptionPointers);  // dllmain.cpp's crash filter
void Tick();                          // game thread: ends a repair run once the level holds
void Start(const char* map);          // F1 > Maps "Repair and load" ("proto:<name>" = the prototype's)
bool Running();
const char* Message();
int Count(uint32_t levelHash, bool proto, int* classes);  // instances (and classes) left out
std::vector<std::string> Lines(uint32_t levelHash, bool proto);
void Clear(uint32_t levelHash, bool proto);
// what testing found still wrong with a level (unused and Xbox prototype levels), or nullptr; shown
// in F1 > Gameplay > Maps, logged and noted on screen when the level loads
const char* KnownIssue(uint32_t levelHash, bool proto);

}  // namespace levelrepair
