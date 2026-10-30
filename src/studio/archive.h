// The game's resources for the launcher's level studio: the archives (Game\data\index.ind and the
// .arc files), with the mod packs' and loose replacements on top (Game\mods\res, mods\packs\*\res,
// the same order the game uses), and the Xbox prototype's levels (mods\ports\proto).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace studio {

using Bytes = std::vector<uint8_t>;

uint32_t Crc32Upper(const char* s);

class Archive {
public:
    bool Open(const std::string& gameDir);  // Game\ with a trailing backslash
    bool IsOpen() const { return !secs_.empty(); }
    const std::string& GameDir() const { return game_; }
    // the game's own copy (no mods)
    bool ReadOriginal(const char* section, uint32_t hash, Bytes& out) const;
    // what the game would load: loose / pack replacements first, then the original
    bool Read(const char* section, uint32_t hash, Bytes& out, std::string* from = nullptr) const;
    std::vector<uint32_t> Hashes(const char* section) const;
    // the Xbox prototype's level (dataset + level file), imported by the launcher
    bool ReadProto(uint32_t hash, Bytes& dataset, Bytes& level) const;
    std::vector<uint32_t> ProtoLevels() const;

private:
    struct Entry {
        uint32_t hash, off, size;
    };
    struct Section {
        std::string name, arc;
        std::vector<Entry> entries;
    };
    std::vector<Section> secs_;
    std::string game_;
    const Section* Find(const char* name) const;
};

bool ReadFileAll(const std::string& path, Bytes& out);
bool WriteFileAll(const std::string& path, const Bytes& data);
void MakeDirs(const std::string& path);  // every folder of a path ending in a backslash

}  // namespace studio
