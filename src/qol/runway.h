#pragma once
#include <cstdint>
#include <vector>

// The test map's bunny-hop runway (runway.cpp).
namespace runway {

constexpr const char* kModelName = "EE_BhopRunway";
constexpr const char* kRecordName = "EE_BhopRunway";

uint32_t ModelHash();
std::vector<uint8_t> Model();
std::vector<uint8_t> ModelVariant(const char* name, uint32_t topShader, uint32_t sideShader, uint32_t flags);
std::vector<uint8_t> Record(const std::vector<uint8_t>& platform);  // from the gym's EIGamePlatform record
void Start(float* pos);    // where Harry goes (feet)
void SetPresent(bool on);  // the test map has it (testscene)
bool Visible();            // ... and the test map is on
}  // namespace runway
struct IDirect3DDevice9;
namespace runway {
void Draw(IDirect3DDevice9* d, const float* view, const float* proj);  // render thread, into the 3D view
void OnDeviceLost();

}  // namespace runway
