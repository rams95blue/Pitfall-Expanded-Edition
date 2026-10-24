// Hi-res sound effects: mods\sounds\<HASH>.wav (any rate, 8/16/24/32-bit or float, mono or stereo),
// played by the mixer (dsmix.cpp) in place of the game's own copy of that sample.
//
// The game's effects are 4-bit Xbox ADPCM, mostly at 16 kHz. Re-encoding an upscaled effect to that
// format (what the launcher's import did up to 0.26) threw most of the upscale away and made the
// engine's ~90 MB heap carry the bigger sample. Now the engine keeps its small original (it still
// decides when, how loud and at what pitch a sound plays) and the mixer reads the replacement instead,
// at full quality, from memory of its own: files are found once (every mod root, see modroots.h),
// loaded the first time their sound plays and kept in a cache that drops the least recently played
// when it passes [Audio] SoundCacheMB (default 160).
//
// <HASH> is the sample's 8-digit resource hash (the launcher's import names the files; a file whose
// name starts with the hash and an underscore is taken too).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hisound {

struct Pcm {
    int rate = 0, ch = 0;      // after loading: rate <= 48000, ch 1 or 2
    std::vector<int16_t> s;    // interleaved
    size_t frames = 0;
};

bool Has(uint32_t hash);                           // is there a replacement (no file access)
std::shared_ptr<const Pcm> Get(uint32_t hash);     // loaded (or from the cache); null if unreadable
int Count();                                       // replacements found
std::string PathOf(uint32_t hash);                 // the file for a hash ("" if none)
size_t CachedBytes();

}  // namespace hisound
