#pragma once

namespace ptlelog {
void Open(const char* path);
void Write(const char* fmt, ...);
}  // namespace ptlelog

#define LOG(...) ::ptlelog::Write(__VA_ARGS__)
