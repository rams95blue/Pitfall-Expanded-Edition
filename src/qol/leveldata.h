// Level data formats: datasets (every resource one level needs, in one blob) and the game-instance
// section of level files. Python twins: tools/level/dataset.py, tools/level/levelfile.py.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace leveldata {

using Bytes = std::vector<uint8_t>;

uint32_t Crc32Upper(const char* s, size_t n = static_cast<size_t>(-1));

// ---------------------------------------------------------------- datasets
// 13-byte header (byte 9 = section count), the level name, then sections:
//   name\0  u32 count  count x {u32 hash, u32 size, u32 padLen, zero[padLen], data[size]}
// The padding puts the data of Samples and Sounds entries on 64-byte boundaries of the dataset
// (padLen < 64); other sections have none. Build recomputes it, so entries can change size.
struct DsEntry {
    uint32_t hash = 0;
    Bytes data;
};
struct DsSection {
    std::string name;
    std::vector<DsEntry> entries;
};
struct Dataset {
    Bytes head;  // 13 bytes
    std::string name;
    std::vector<DsSection> sections;

    bool Parse(const uint8_t* p, size_t n);
    Bytes Build() const;
    DsSection* Section(const char* name);
    DsEntry* Find(const char* section, uint32_t hash);
    bool Has(uint32_t hash) const;  // in any section
    // replace or add (adds the section if missing)
    void Put(const char* section, uint32_t hash, const Bytes& data);
};

// ---------------------------------------------------------------- level files
// Ends with the game instances (ERLevel::ReadGameInstances 0x625C20):
//   u32 total; groups { char cls[]; u16 version; u32 count; u32 size; records[size]; u32 0x900DBEEF }
// Each record starts with the instance's name hash; the rest is the class's own serialisation.
struct Group {
    std::string cls;
    uint16_t version = 0;
    uint32_t count = 0;
    Bytes data;  // all records
};
struct LevelFile {
    Bytes head;  // everything before the game instances (world tree, static models, cameras, ...)
    std::vector<Group> groups;

    bool Parse(const uint8_t* p, size_t n);
    Bytes Build() const;
    Group* Find(const char* cls);
    uint32_t Total() const;
};

// Offset of the record of instance `hash` inside a group's data, or -1. Records are found by
// their leading hash (characters also carry their name right after it, which must hash to it).
long FindRecord(const Group& g, uint32_t hash);
// Position (vec3) offset inside a record: after the hash, or after hash + name for named records.
// `near` (the position the instance had when the level loaded) disambiguates; -1 if not found.
long FindPosition(const uint8_t* rec, size_t n, const float* nearPos, float tol);
// Length of a group's first record when it can be told: count == 1, or named records (the next
// record starts where the next "hash + name hashing to it" begins). 0 if unknown.
size_t FirstRecordSize(const Group& g);

}  // namespace leveldata

namespace leveldata {

// ---------------------------------------------------------------- moving instances between levels
// A named record ("hash, name hashing to it, ...") of a group, cut at the next named record.
// Empty if the name isn't there or the record's end can't be told.
Bytes TakeNamedRecord(const Group& g, const char* name);
// Offset of the position (vec3) after a record's hash and name: the first plausible vec3, skipping
// extra strings some classes put first (EIMole: its model name). -1 if none.
long PositionAfterName(const Bytes& rec);
// The record with a new name (and hash) and position.
Bytes RenameRecord(const Bytes& rec, const char* newName, const float* pos);
// Does the record mention another instance of `lv` (a nest, a waypoint...)? Such records can't be
// copied alone. Checked against the level's named records and "<Class>NN" guesses.
bool ReferencesOthers(const LevelFile& lv, const Bytes& rec);

// Resources of dataset `src` that `seed` needs, transitively: any u32 equal to a resource hash and
// any string whose CRC (or its file name's, without extension) is one. Levels and the level's own
// world model are left out. Returns (section, entry) pairs.
struct ResRef {
    const DsSection* sec;
    const DsEntry* ent;
};
std::vector<ResRef> Closure(const Dataset& src, const Bytes& seed, uint32_t levelHash);

}  // namespace leveldata
