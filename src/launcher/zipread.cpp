// Zip reading for the launcher (zipread.h). The central directory lists every entry with its sizes
// and the offset of its local header; the data follows the local header's name and extra field.
// Deflate is undone by stb_image's zlib decoder (raw, no zlib header).
#include "zipread.h"

#include <windows.h>

#include <cstring>

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ASSERT(x)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../third_party/stb/stb_image.h"
#pragma GCC diagnostic pop

namespace zipread {
namespace {
uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

struct Entry {
    uint32_t method = 0, packed = 0, size = 0, local = 0;
};

bool ReadAt(HANDLE h, uint64_t off, void* out, uint32_t n) {
    LARGE_INTEGER at;
    at.QuadPart = static_cast<LONGLONG>(off);
    DWORD got = 0;
    return SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && ReadFile(h, out, n, &got, nullptr) && got == n;
}

bool Find(HANDLE h, const char* name, Entry& e) {
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 22) return false;
    // the end-of-central-directory record: in the last 64 KB + 22 bytes (it may carry a comment)
    const uint32_t tail = static_cast<uint32_t>(sz.QuadPart < 65557 ? sz.QuadPart : 65557);
    std::vector<uint8_t> t(tail);
    if (!ReadAt(h, static_cast<uint64_t>(sz.QuadPart) - tail, t.data(), tail)) return false;
    size_t eo = std::string::npos;
    for (size_t i = tail - 22 + 1; i-- > 0;)
        if (U32(&t[i]) == 0x06054B50) {
            eo = i;
            break;
        }
    if (eo == std::string::npos) return false;
    const uint32_t cdSize = U32(&t[eo + 12]), cdOff = U32(&t[eo + 16]);
    if (cdOff == 0xFFFFFFFF || cdSize > 64u << 20) return false;  // zip64: not needed here
    std::vector<uint8_t> cd(cdSize);
    if (!ReadAt(h, cdOff, cd.data(), cdSize)) return false;
    for (size_t p = 0; p + 46 <= cd.size() && U32(&cd[p]) == 0x02014B50;) {
        const uint16_t nl = U16(&cd[p + 28]), xl = U16(&cd[p + 30]), cl = U16(&cd[p + 32]);
        if (p + 46 + nl > cd.size()) return false;
        std::string n(reinterpret_cast<const char*>(&cd[p + 46]), nl);
        const size_t slash = n.find_last_of("/\\");
        const std::string base = slash == std::string::npos ? n : n.substr(slash + 1);
        if (_stricmp(base.c_str(), name) == 0) {
            e.method = U16(&cd[p + 10]);
            e.packed = U32(&cd[p + 20]);
            e.size = U32(&cd[p + 24]);
            e.local = U32(&cd[p + 42]);
            return true;
        }
        p += 46 + nl + xl + cl;
    }
    return false;
}
}  // namespace

bool Has(const std::string& zipPath, const char* name) {
    HANDLE h = CreateFileA(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    Entry e;
    const bool ok = Find(h, name, e);
    CloseHandle(h);
    return ok;
}

bool Extract(const std::string& zipPath, const char* name, std::vector<uint8_t>& out, std::string* err) {
    auto fail = [&](const char* w) {
        if (err) *err = std::string(name) + ": " + w;
        return false;
    };
    HANDLE h = CreateFileA(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail("can't open the zip");
    Entry e;
    uint8_t lh[30];
    bool ok = Find(h, name, e) && ReadAt(h, e.local, lh, 30) && U32(lh) == 0x04034B50;
    if (!ok) {
        CloseHandle(h);
        return fail("not in the zip");
    }
    if ((e.method != 0 && e.method != 8) || e.size > 1u << 30 || e.packed > 1u << 30) {
        CloseHandle(h);
        return fail("unsupported compression");
    }
    std::vector<uint8_t> packed(e.packed);
    ok = ReadAt(h, static_cast<uint64_t>(e.local) + 30 + U16(lh + 26) + U16(lh + 28), packed.data(), e.packed);
    CloseHandle(h);
    if (!ok) return fail("read error");
    if (e.method == 0) {
        out.swap(packed);
        return true;
    }
    out.resize(e.size);
    const int n = stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(out.data()), static_cast<int>(out.size()),
                                                   reinterpret_cast<const char*>(packed.data()), static_cast<int>(packed.size()));
    if (n != static_cast<int>(e.size)) return fail("damaged data");
    return true;
}

bool Locate(const std::string& zipPath, const char* name, uint64_t& dataOff, uint32_t& packed, uint32_t& size, int& method) {
    HANDLE h = CreateFileA(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    Entry e;
    uint8_t lh[30];
    const bool ok = Find(h, name, e) && ReadAt(h, e.local, lh, 30) && U32(lh) == 0x04034B50;
    CloseHandle(h);
    if (!ok) return false;
    dataOff = static_cast<uint64_t>(e.local) + 30 + U16(lh + 26) + U16(lh + 28);
    packed = e.packed, size = e.size, method = static_cast<int>(e.method);
    return true;
}

// every file of the zip into `dir` (folders kept; names with ".." or a drive are skipped)
int ExtractAll(const std::string& zipPath, const std::string& dir, std::string* err) {
    HANDLE h = CreateFileA(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "can't open the zip";
        return -1;
    }
    LARGE_INTEGER sz;
    int done = 0;
    std::vector<uint8_t> t, cd;
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart >= 22;
    size_t eo = std::string::npos;
    if (ok) {
        const uint32_t tail = static_cast<uint32_t>(sz.QuadPart < 65557 ? sz.QuadPart : 65557);
        t.resize(tail);
        ok = ReadAt(h, static_cast<uint64_t>(sz.QuadPart) - tail, t.data(), tail);
        for (size_t i = tail - 22 + 1; ok && i-- > 0;)
            if (U32(&t[i]) == 0x06054B50) {
                eo = i;
                break;
            }
    }
    if (!ok || eo == std::string::npos) {
        CloseHandle(h);
        if (err) *err = "not a zip file";
        return -1;
    }
    const uint32_t cdSize = U32(&t[eo + 12]), cdOff = U32(&t[eo + 16]);
    if (cdOff == 0xFFFFFFFF || cdSize > 64u << 20) {
        CloseHandle(h);
        if (err) *err = "zip64 archives are not supported (re-pack it as a normal zip)";
        return -1;
    }
    cd.resize(cdSize);
    if (!ReadAt(h, cdOff, cd.data(), cdSize)) cd.clear();
    for (size_t p = 0; p + 46 <= cd.size() && U32(&cd[p]) == 0x02014B50;) {
        const uint16_t nl = U16(&cd[p + 28]), xl = U16(&cd[p + 30]), cl = U16(&cd[p + 32]);
        if (p + 46 + nl > cd.size()) break;
        std::string n(reinterpret_cast<const char*>(&cd[p + 46]), nl);
        Entry e;
        e.method = U16(&cd[p + 10]);
        e.packed = U32(&cd[p + 20]);
        e.size = U32(&cd[p + 24]);
        e.local = U32(&cd[p + 42]);
        p += 46 + nl + xl + cl;
        for (char& c : n) c = c == '/' ? '\\' : c;
        if (n.empty() || n.back() == '\\' || n.find("..") != std::string::npos || n.find(':') != std::string::npos || n[0] == '\\') continue;
        if ((e.method != 0 && e.method != 8) || e.size > 1u << 30 || e.packed > 1u << 30) continue;
        uint8_t lh[30];
        if (!ReadAt(h, e.local, lh, 30) || U32(lh) != 0x04034B50) continue;
        std::vector<uint8_t> packed(e.packed), out;
        if (!ReadAt(h, static_cast<uint64_t>(e.local) + 30 + U16(lh + 26) + U16(lh + 28), packed.data(), e.packed)) continue;
        if (e.method == 0) {
            out.swap(packed);
        } else {
            out.resize(e.size);
            if (stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(out.data()), static_cast<int>(out.size()), reinterpret_cast<const char*>(packed.data()),
                                                 static_cast<int>(packed.size())) != static_cast<int>(e.size))
                continue;
        }
        const std::string path = dir + n;
        for (size_t i = path.find('\\', dir.size() ? dir.size() - 1 : 0); i != std::string::npos; i = path.find('\\', i + 1))
            CreateDirectoryA(path.substr(0, i).c_str(), nullptr);
        HANDLE o = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (o == INVALID_HANDLE_VALUE) continue;
        DWORD w = 0;
        if (WriteFile(o, out.data(), static_cast<DWORD>(out.size()), &w, nullptr) && w == out.size()) ++done;
        CloseHandle(o);
    }
    CloseHandle(h);
    return done;
}
}  // namespace zipread
