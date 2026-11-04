// A level opened in the level studio: its dataset (every resource it uses) and its level file (world,
// static models, lights... and the game instances), split into objects that can be moved, removed,
// copied, and brought in from other levels with what they need.
//
// Edits are always made on a copy: saving writes a mod pack, Game\mods\packs\Edited <name>\res:
// {Levels,Datasets}\<hash>.bin (the game loads it instead of its own; switched off or deleted in
// Mods), or for a level of the Xbox prototype mods\ports\proto\<hash>-edit.{bin,lvl}. The game's
// files are never written. Opening a level that has a copy opens the copy.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../qol/leveldata.h"
#include "archive.h"

namespace studio {

struct Record {
    Bytes data;          // hash first
    int posOff = -1;     // offset of the position (vec3) in data, -1 = not known
    std::string name;    // the instance's name when the record carries it or it was guessed, else ""
};
struct Group {
    std::string cls;
    uint16_t version = 0;
    uint32_t count = 0;
    bool split = false;          // records known (else `raw` holds them all, uneditable)
    std::vector<Record> records;
    Bytes raw;
};

struct Ref {  // one object of the level
    int group = -1, record = -1;
};

class LevelDoc {
    bool Load(const Bytes& dataset, const Bytes& level, std::string& err);

public:
    uint32_t hash = 0;
    std::string name;  // "a04", "#47508760", ...
    std::string title;
    bool proto = false;
    bool fromCopy = false;  // opened from the copy (an edit saved before)
    bool hasDataset = true; // false: an unused level without a dataset of its own
    bool original = false;  // set before Open: the game's own level even when an edited copy exists
    std::string source;     // where the files came from
    leveldata::Dataset ds;
    Bytes levelHead;        // the level file before the instances
    std::vector<Group> groups;
    bool dirty = false;

    bool Open(const Archive& a, const std::string& name, uint32_t hash, bool proto, std::string& err);
    // a level made here (ptfextended): its dataset and level file as bytes
    bool OpenData(const std::string& name, uint32_t hash, const Bytes& dataset, const Bytes& level, std::string& err);
    Bytes BuildLevel() const;
    bool SaveCopy(const Archive& a, std::string& msg);
    bool DeleteCopy(const Archive& a, std::string& msg);
    std::string CopyWhere(const Archive& a) const;

    // objects
    std::vector<Ref> All() const;
    const Record* Get(Ref r) const;
    uint32_t HashOf(Ref r) const;
    bool Position(Ref r, float* xyz) const;
    bool SetPosition(Ref r, const float* xyz);
    bool Remove(Ref r);
    Ref Duplicate(Ref r, const float* at);
    // bring an object from another level, with every resource it needs from that level's dataset;
    // `log` says what came along (and warns about references to other objects)
    Ref Import(const LevelDoc& from, Ref r, const float* at, std::string& log);
    // what an object comes with in its level (a prefab: the crocodile and its mud, the idol and its
    // housing, a trigger and what it fires): the objects it names (by their hash, transitively) and the
    // positioned objects within `radius` game units that name it or one of those (triggers, cameras,
    // markers). The object itself first; at most `most`.
    std::vector<Ref> Linked(Ref r, float radius = 40.0f, size_t most = 24) const;
    // several objects of `from` brought in together, placed as they stand relative to the first, which
    // goes to `at`; their names kept where free (so their references to each other and their
    // scripts' still hold), else renamed and the references among them changed to match. Every
    // resource they need comes along. Returns the new objects (first = the first given).
    std::vector<Ref> ImportSet(const LevelDoc& from, const std::vector<Ref>& set, const float* at, std::string& log);

    // the world model's triangles (Models section, under the level's name)
    bool WorldModel(Bytes& out) const;
};

}  // namespace studio
