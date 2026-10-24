// Hi-res sound effects: mods\sounds\<HASH>.wav (any rate, 8/16/24/32-bit or float, mono or stereo),
// played by the mixer (dsmix.cpp) in place of the game's own copy of that sample.
//
// The game's effects are 4-bit Xbox ADPCM, mostly at 16 kHz. Re-encoding an upscaled effect to that
// format (what the launcher's import did up to 0.26) threw most of the upscale away and made the
// engine's ~90 MB heap carry the bigger sample. Now the engine keeps its small original (it still
// decides when, how loud and at what pitch a sound plays) and the mixer reads the replacement instead,
// at full quality, from memory of its own: files are found once (every mod root, see modroots.h),
// read on a thread of their own the first time their sound plays (the game's copy plays until
// then, and the mixer fades the replacement in) and kept in a cache that drops the least recently played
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
std::string PathOf(uint32_t hash);
// from the cache only; with load, a missing one is read on the loader thread and handed to the
// OnLoaded callback (the game's thread never waits on the disk)
std::shared_ptr<const Pcm> Cached(uint32_t hash, bool load);
void OnLoaded(void (*f)(uint32_t hash, std::shared_ptr<const Pcm> pcm));
// the hash of the game's own sample whose 16-bit PCM this is (an exact copy of its Data\Geb file),
// 0 if none is known (only samples with a replacement are; ready a moment after the first sound)
uint32_t Identify(int rate, int ch, const uint8_t* pcm, size_t bytes);
bool Ready();  // the fingerprints are all read                 // the file for a hash ("" if none)
size_t CachedBytes();

}  // namespace hisound
