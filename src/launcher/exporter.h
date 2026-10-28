#pragma once
#include <string>

// Launcher "Mods" tab (mod packs, import, export): the game's music, movies, voices, sound effects, textures, models and raw
// archive entries to Game\export (exporter.cpp).
namespace exporter {
void SetGameDir(const std::string& dir);  // trailing backslash
void Tab();
std::string RunBlocking(bool raw, const char* only = nullptr, bool sort = true);  // command line --export
bool Drop(const std::string& path);  // a folder or file dropped on the window: imported at once
std::string XboxLevelsBlocking(const std::string& path);  // command line --xbox-levels
std::string ImportBlocking(const std::string& dir, bool keepRates, const std::string& pack = "");  // command line --import
}  // namespace exporter
