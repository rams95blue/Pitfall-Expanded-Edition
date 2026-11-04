// The game's level names: every map found in levels.arc (kKnown, story order; kTitle "a04  Altar of
// Huitaca"), and the levels no script loads (kUnused: names, or "#<hash>" when unknown).
#pragma once

namespace levels {
extern const char* const kKnown[];
extern const char* const kTitle[];
extern const int kKnownCount;
extern const char* const kUnused[];
extern const char* const kUnusedTitle[];
extern const int kUnusedCount;
// the game's own title of a level by its hash (levels.qdp), or nullptr: "0 - evan", "a04 - Altar of Huitaca"
const char* DescTitle(unsigned hash);
}  // namespace levels
