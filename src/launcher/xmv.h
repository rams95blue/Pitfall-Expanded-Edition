// Xbox XMV movies (the Xbox prototype's movies.arc) rewritten as AVI files Windows plays: the same
// WMV2 video (only re-framed), the first audio track decoded to 16-bit PCM. See xmv.cpp.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace xmv {
// `adpcm` decodes Xbox ADPCM (36-byte blocks per channel) to interleaved 16-bit samples
bool ToAvi(const std::vector<uint8_t>& xmv, std::vector<uint8_t>& avi, std::string* err,
           const std::function<std::vector<int16_t>(const uint8_t*, size_t, int)>& adpcm);
}  // namespace xmv
