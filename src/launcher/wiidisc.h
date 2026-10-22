// Reads files from a Wii disc image in Dolphin's RVZ format (wiidisc.cpp): no emulator, no keys
// (RVZ keeps the partitions' data decrypted).
#pragma once
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace wiidisc {

class Disc {
public:
    ~Disc();
    // opens the image and the game's data partition (the one with a file system holding `probe`)
    bool Open(const std::string& path, const char* probe, std::string* err);
    std::string GameId() const { return m_id; }
    bool FindFile(const std::string& name, uint64_t& off, uint32_t& size) const;  // root-relative, '/'
    bool Read(uint64_t off, uint32_t n, uint8_t* out);                           // partition data

private:
    struct Group {
        uint32_t off, size, packed;
    };
    struct PartData {
        uint32_t firstSector, sectors, group, groups;
    };
    bool Decompress(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, size_t limit);
    bool LoadGroup(uint32_t g, size_t len);
    bool ReadFst();
    FILE* m_f = nullptr;
    uint32_t m_comp = 0, m_chunk = 0;
    std::vector<std::vector<PartData>> m_parts;
    std::vector<Group> m_groups;
    int m_part = -1;
    uint32_t m_cached = 0xFFFFFFFF;
    std::vector<uint8_t> m_data;
    std::map<std::string, std::pair<uint64_t, uint32_t>> m_files;
    std::string m_id;
};

}  // namespace wiidisc
