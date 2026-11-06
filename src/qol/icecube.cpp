// The ice block Harry is frozen in (EPlayerIceCube, Harry +0x199C, shown in the frozen states 125-128).
// It is lit with Harry's lighting (EIHarry's lighting query, 0x547270), and while Harry is frozen his
// colour effect (Harry +0x900, record 0x910DD8: colour 0, 0.3, 1.0) replaces the ambient light with that
// strong blue. Next to a level's lights (a cave's are around 0.1) nothing else shows: the block is flat,
// saturated blue, with no shading. [Graphics] IceBlockLighting=1 (default): during the frozen effect the
// level's ambient is kept with a little of the blue added, the level's lights get a cold tint, and when
// fewer than two lights reach Harry a soft key light from above is added, so the block's faces shade.
// Off: the game's own result. 0.62.3: the electric shock's (record 0x910E28: colour 0, 2, 2: Harry came out flat
// cyan the same way) gets the same treatment with an electric tint. 0.63.1: the poison's (0x910DB0, flat green)
// too. The hurt flash (0x910E00, red) is left as it is: it is meant to be a strong flash.
#include <windows.h>

#include <cmath>
#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/reimpl.h"

namespace wet { void Shade(float* r); }
namespace icecube {
namespace {

// EInstance light gather (thiscall: position, result, out counts)
using Gather_t = void(__thiscall*)(void*, const void*, float*, void*);
const auto Gather = reinterpret_cast<Gather_t>(0x614590);
// Harry's colour effect: blends the ambient (result +0) toward the effect's colour into +0x14 of it
using TintUpdate_t = void(__thiscall*)(void*, float*);
const auto TintUpdate = reinterpret_cast<TintUpdate_t>(0x54AA00);
constexpr uintptr_t kFrozenRecord = 0x910DD8;
constexpr uintptr_t kShockRecord = 0x910E28;   // (flags 0x20010000 in 0x547400's choice)
constexpr uintptr_t kPoisonRecord = 0x910DB0;  // (flags 0x200000: colour 0.2, 1.3, 0.2)

float& F(void* p, int off) { return *reinterpret_cast<float*>(static_cast<char*>(p) + off); }

}  // namespace

// 0x547270  EIHarry lighting query (thiscall, ret 0xC): the result holds ambient (+0), light 1 colour /
// direction (+0x10 / +0x20), light 2 (+0x30 / +0x40), the averaged light (+0x50 / +0x60).
void __fastcall HarryLighting(char* self, void* /*edx*/, uint32_t /*unused*/, float* r, void* counts) {
    Gather(self, self + 0x11C, r, counts);
    const float amb = F(self, 0xB1C), lit = F(self, 0xB20);
    for (int i = 0; i < 3; ++i) r[i] *= amb, r[4 + i] *= lit, r[12 + i] *= lit, r[20 + i] *= lit;
    const float level[3] = {r[0], r[1], r[2]};
    TintUpdate(self + 0x900, r);
    r[0] = F(self, 0x914), r[1] = F(self, 0x918), r[2] = F(self, 0x91C);

    // 0.62: darker while Harry is wet (wet.cpp). This query is the player classes' (Harry, and the beast, monkey,
    // penguin and scorpion he becomes): Harry's own only
    if (reinterpret_cast<uintptr_t>(self) == *reinterpret_cast<const volatile uintptr_t*>(0x917034)) wet::Shade(r);
    const uintptr_t rec = *reinterpret_cast<const uintptr_t*>(self + 0x910);
    const bool shock = rec == kShockRecord, poison = rec == kPoisonRecord;
    if (!g_cfg.iceBlockLit || (rec != kFrozenRecord && !shock && !poison) || !*reinterpret_cast<const uint8_t*>(self + 0x900)) return;
    // how far the effect has blended in (0..1), from the blue channel (the shock's and the poison's: green)
    const float* col = reinterpret_cast<const float*>(rec + 0x10);
    const int ch = shock || poison ? 1 : 2;
    const float span = col[ch] - level[ch];
    float k = std::fabs(span) > 1e-4f ? (r[ch] - level[ch]) / span : 1.0f;
    k = k < 0 ? 0 : k > 1 ? 1 : k;
    if (k <= 0) return;
    static const float kIce[3] = {0.70f, 0.86f, 1.0f}, kSpark[3] = {0.62f, 1.0f, 1.0f}, kSick[3] = {0.72f, 1.0f, 0.68f};
    const float* kCold = shock ? kSpark : poison ? kSick : kIce;
    for (int i = 0; i < 3; ++i) {
        r[i] = level[i] + k * (col[i] * 0.16f);  // the level's ambient, a little blue on top
        const float t = 1.0f + k * (kCold[i] * 1.9f - 1.0f);
        r[4 + i] *= t, r[12 + i] *= t, r[20 + i] *= t;  // the level's lights, colder and a bit stronger
    }
    // a soft key light from above in the second slot when it is empty, so there is always shading
    if (r[12] + r[13] + r[14] < 0.02f) {
        static const float kDir[3] = {0.30f, -0.40f, 0.866f};
        for (int i = 0; i < 3; ++i) r[12 + i] = k * kCold[i] * 0.30f, r[16 + i] = kDir[i];
    }
    static bool logged = false;
    if (!logged) logged = true, LOG("icecube: frozen / shocked lighting adjusted (ambient %.2f %.2f %.2f, light 1 %.2f %.2f %.2f)", r[0], r[1], r[2], r[4], r[5], r[6]);
}
PTLE_REIMPL(0x547270, HarryLighting, "55 8B EC 83 EC 20 89 4D E0 8B 45 10 50 8B 4D 0C 51");

}  // namespace icecube
