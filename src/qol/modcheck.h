// What the installed mods actually do in this session (F1 > Mods): which replacements exist in the
// loose folders and each mod pack, which of them the game has used so far (the music track playing
// now, voices, hi-res effects, movies, textures, data and resources), and where each came from (the
// launcher's import writes an origins.txt per mod root: "Wii version", "Xbox prototype", "imported
// from <folder>").
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace modcheck {

enum Kind { kMusic, kMovie, kVoice, kSound, kData, kRes, kTexture, kKinds };

// a replacement file was used for `what` (the game's own name for it)
void Used(Kind k, const std::string& what, const std::string& file);
// the game's own file was used for `what` (music and movies: shows "original" as the current one)
void Original(Kind k, const std::string& what);
std::vector<std::pair<std::string, std::string>> Live();  // per kind used: name, summary

void DrawTab();
void LogSummary();  // one block in ptlefix.log after start-up
void Install();     // the F1 tab

}  // namespace modcheck
