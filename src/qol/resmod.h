// Resource overlay: replace or add resources of the game's archives without touching them.
// See resmod.cpp.
#pragma once
#include <cstdint>
#include <vector>

namespace resmod {

using Bytes = std::vector<uint8_t>;

bool Ready();  // the index was built (the game opened index.ind)

// Bytes of a resource as the archives have it (no overlay), or as the game would read it now.
bool ReadOriginal(const char* section, uint32_t hash, Bytes& out);
bool ReadCurrent(const char* section, uint32_t hash, Bytes& out);
bool Exists(const char* section, uint32_t hash);
bool IsReplaced(const char* section, uint32_t hash);

// Replace a resource from now on (the game's in-memory index is updated, so the next load of it
// reads the new bytes). The hash must already be in the index (see Reserve). Thread-safe.
bool Replace(const char* section, uint32_t hash, const Bytes& data);
bool Revert(const char* section, uint32_t hash);

// Before a level loads (World::LoadLevel): its dataset gets the loose replacements (mods\res) of
// the resources it carries copies of. Freed again two levels later.
void PrepareLevel(uint32_t hash);

// Providers run once, when the game opens index.ind and before it reads it: they may Replace
// resources and Reserve new hashes (new hashes can only be added then, the index can't grow later).
using Provider = void (*)();
void AddProvider(Provider p);
bool Reserve(const char* section, uint32_t hash, const Bytes& data);  // providers only
// providers only: replace as a mods\res file does (also in the dataset copies); false when a
// mods\res file already replaces it (the player's own file wins)
bool ReplaceLikeLoose(const char* section, uint32_t hash, const Bytes& data);

// Called by the CreateFileA hook (mods.cpp) for every data file the game opens.
void OnOpen(const char* path, void* handle);
void Install();  // read hooks (always on unless [System] Mods=0)

}  // namespace resmod
