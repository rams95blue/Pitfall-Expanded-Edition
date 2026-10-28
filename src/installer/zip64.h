// Reading the installer's payload archives: .zip with zip64 (archives and entries past 4 GB, more
// than 65535 entries), stored or deflated, entries decoded as a stream (launcher/inflate.cpp) so
// that no entry has to fit in memory.
#pragma once
#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace zip64 {

struct Entry {
    std::string name;  // with backslashes
    uint64_t packed = 0, size = 0, local = 0;
    int method = 0;
    bool dir = false;
};

struct Archive {
    HANDLE h = INVALID_HANDLE_VALUE;
    std::vector<Entry> entries;
    bool Open(const std::string& path, std::string& err);
    void Close();
    ~Archive() { Close(); }
    // writes entry e to `path`; `progress` gets the bytes written so far (return false to stop)
    bool Extract(const Entry& e, const std::string& path, const std::function<bool(uint64_t)>& progress, std::string& err);
};

}  // namespace zip64
