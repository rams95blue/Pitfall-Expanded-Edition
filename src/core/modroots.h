// Where mods are read from: the loose folders, then the mod packs.
//
//   Game\mods\{music,movies,sounds,data,res}\  and  Game\textures\replace\  (loose: highest priority)
//   Game\mods\packs\<name>\{music,movies,sounds,data,res,textures}\        (one folder per pack)
//
// [Mods] Packs lists the packs in priority order (first wins), a leading '-' turning one off:
//   Packs=HD Audio,Upscaled Textures,-Old Test
// Pack folders missing from the list are on, after the listed ones (alphabetical).
#pragma once
#include <string>
#include <vector>

namespace modroots {

struct Pack {
    std::string name;
    bool on = true;
};

// every pack folder, in the [Mods] Packs order (launcher: shown, reordered, switched, saved back)
std::vector<Pack> Packs(const std::string& gameDir);
std::string Format(const std::vector<Pack>& packs);  // -> the Packs= value

struct Root {
    std::string mods;      // ...\ with music, movies, data, res under it
    std::string textures;  // ...\ holding texture replacements
    std::string name;      // "" for the loose folders
};
// highest priority first (loose folders, then the packs that are on); built once
const std::vector<Root>& Roots();

// the first root that has mods\<rel> (e.g. "music\486ad460.wav"); empty if none
std::string Find(const std::string& rel);
// does any root have the folder mods\<rel>?
bool AnyDir(const std::string& rel);

}  // namespace modroots
