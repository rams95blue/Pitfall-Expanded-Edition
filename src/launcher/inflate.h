// Streaming raw-deflate decoder for big zip entries (see inflate.cpp).
#pragma once
#include <windows.h>

#include <cstdint>
#include <functional>

namespace inflate {

// receives the output in order; return false to stop early
using Sink = std::function<bool(const uint8_t* data, size_t n)>;
// decode `packed` bytes of raw deflate data at `offset` of `file`
bool Stream(HANDLE file, uint64_t offset, uint64_t packed, const Sink& sink);

}  // namespace inflate
