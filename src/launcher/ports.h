// What the other versions of the game have that the PC's lacks, converted to the PC's formats
// (ports.cpp): the Wii's fixed scripts and the larger textures of the Wii and the Xbox prototype.
// Read from the player's own copies by the Import (exporter.cpp); nothing of them ships with the mod.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ports {
using Bytes = std::vector<uint8_t>;

// an index.ind: section -> hash -> (offset, size) in the section's .arc
struct Index {
    std::map<std::string, std::map<uint32_t, std::pair<uint32_t, uint32_t>>> secs;
    bool Load(const Bytes& ind, bool bigEndian);
    const std::pair<uint32_t, uint32_t>* Find(const char* sec, uint32_t hash) const;
};

// The Wii scripts worth having on the PC: changes that fix the game rather than add the Wii's
// motion-control hints. {hash, what it fixes}
struct ScriptFix {
    uint32_t hash;
    const char* what;
};
extern const ScriptFix kWiiScriptFixes[];
extern const int kWiiScriptFixCount;

// a Wii (big-endian) compiled script -> the PC's; false if it calls a Wii-only native function
bool WiiScriptToPc(const Bytes& in, Bytes& out, std::string* why);

// texture header: format, width, height (TXFL little-endian, LFXT big-endian)
bool TextureInfo(const Bytes& t, int& fmt, int& w, int& h);
// a Wii texture (CMPR, CMPR + CMPR alpha, C8) -> a PC texture resource (DXT1, P8, 32-bit) with
// the PC original's name and flags; false for a format it doesn't know
bool WiiTextureToPc(const Bytes& wii, const Bytes& pcOrig, Bytes& out);
// the Xbox's textures are the PC's formats: true when `xbox` can stand in for `pcOrig` as it is
bool XboxTextureUsable(const Bytes& xbox, const Bytes& pcOrig);

// the Xbox prototype's title screen (Textures 7EE0F10B, "Pitfall Harry"): false if `other` lacks it
bool XboxTitle(const Index& other, const std::function<bool(const char*, uint64_t, uint32_t, uint8_t*)>& readOther, Bytes& out);

// reads `size` bytes at `off` of a file of the other version's data folder ("textures.arc", ...)
using FileReader = std::function<bool(const char* file, uint64_t off, uint32_t size, uint8_t* out)>;
struct Result {
    int scripts = 0, textures = 0;
    bool title = false;  // the Xbox prototype's title screen kept (exporter.cpp)
    bool titleMovie = false;  // and its title movie, as AVI
};
// writes res\Scripts\<HASH>.bin and res\Textures\<HASH>.bin under resDir (absolute, ending '\'),
// calling wrote("Scripts\\<HASH>.bin") for each; `pc` is the PC's index with its reader
Result Import(const Index& other, const FileReader& readOther, bool wii, const Index& pc, const FileReader& readPc, const std::string& resDir,
              const std::function<void(const std::string&)>& wrote, const std::function<void(const char*)>& status);
}  // namespace ports
