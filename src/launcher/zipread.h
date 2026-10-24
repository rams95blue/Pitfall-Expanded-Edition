// Reads whole files out of a .zip (stored or deflated, no zip64), for the Xbox prototype's proto.zip.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace zipread {
// the entry whose name (any folder, case-insensitive) is `name`; false if missing or unreadable
bool Extract(const std::string& zipPath, const char* name, std::vector<uint8_t>& out, std::string* err);
// whether the zip has an entry of that name
bool Has(const std::string& zipPath, const char* name);
// every file into `dir` (ending in '\\', created as needed); the number written, -1 if unreadable
int ExtractAll(const std::string& zipPath, const std::string& dir, std::string* err);
}  // namespace zipread
