#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace testscene {

struct CastRecord {
    std::string cls, name;
    uint16_t version;
    std::vector<uint8_t> rec;
};

const char* Status();
bool Ready();
bool Reshuffle();                                   // new spots (next load of the gym)
bool IsCastName(const char* name);                  // "EE_..." records belong to the cast
std::vector<CastRecord> Cast();                     // the cast's records (palette for new maps)
bool GymDataset(std::vector<uint8_t>& out);         // the gym's dataset with the cast's resources
bool Rebase(const std::vector<uint8_t>& level);     // the gym's level changed (saved edits): re-add the cast
void Install();

}  // namespace testscene
