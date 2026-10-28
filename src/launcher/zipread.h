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
// where an entry's data starts in the zip, its sizes and method (0 stored, 8 deflate)
bool Locate(const std::string& zipPath, const char* name, uint64_t& dataOff, uint32_t& packed, uint32_t& size, int& method);
// every file into `dir` (ending in '\\', created as needed); the number written, -1 if unreadable
int ExtractAll(const std::string& zipPath, const std::string& dir, std::string* err);
}  // namespace zipread
