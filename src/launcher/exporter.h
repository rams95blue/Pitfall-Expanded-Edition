#pragma once
#include <string>

// Launcher "Export" tab: the game's music, movies, voices, sound effects, textures, models and raw
// archive entries to Game\export (exporter.cpp).
namespace exporter {
void SetGameDir(const std::string& dir);  // trailing backslash
void Tab();
std::string RunBlocking(bool raw);  // command line --export
std::string ImportBlocking(const std::string& dir, bool keepRates);  // command line --import
}  // namespace exporter
