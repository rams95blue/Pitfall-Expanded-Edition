#include "zip64.h"

#include <cstring>

#include "../launcher/inflate.h"
#include "../../third_party/zstd/zstd.h"

namespace zip64 {
namespace {

uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t U32(const uint8_t* p) { return static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24); }
uint64_t U64(const uint8_t* p) { return U32(p) | static_cast<uint64_t>(U32(p + 4)) << 32; }

bool ReadAt(HANDLE h, uint64_t off, void* out, uint32_t n) {
    LARGE_INTEGER at;
    at.QuadPart = static_cast<LONGLONG>(off);
    DWORD got = 0;
    return SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && ReadFile(h, out, n, &got, nullptr) && got == n;
}

}  // namespace

void Archive::Close() {
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    h = INVALID_HANDLE_VALUE;
}

bool Archive::Open(const std::string& path, std::string& err) {
    Close();
    entries.clear();
    h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "can't open " + path;
        return false;
    }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 22) {
        err = path + ": not a zip";
        return false;
    }
    const uint64_t size = static_cast<uint64_t>(sz.QuadPart);
    const uint32_t tail = static_cast<uint32_t>(size < 65557 ? size : 65557);
    std::vector<uint8_t> t(tail);
    if (!ReadAt(h, size - tail, t.data(), tail)) {
        err = path + ": read error";
        return false;
    }
    size_t eo = static_cast<size_t>(-1);
    for (size_t i = tail - 22 + 1; i-- > 0;)
        if (U32(&t[i]) == 0x06054B50) {
            eo = i;
            break;
        }
    if (eo == static_cast<size_t>(-1)) {
        err = path + ": not a zip";
        return false;
    }
    uint64_t count = U16(&t[eo + 10]), cdSize = U32(&t[eo + 12]), cdOff = U32(&t[eo + 16]);
    // zip64: the locator just before the end record points at the zip64 end record
    if (eo >= 20 && U32(&t[eo - 20]) == 0x07064B50) {
        const uint64_t z64 = U64(&t[eo - 20 + 8]);
        uint8_t r[56];
        if (ReadAt(h, z64, r, 56) && U32(r) == 0x06064B50) count = U64(r + 32), cdSize = U64(r + 40), cdOff = U64(r + 48);
    }
    if (cdSize > (512u << 20)) {
        err = path + ": central directory too big";
        return false;
    }
    std::vector<uint8_t> cd(static_cast<size_t>(cdSize));
    if (!ReadAt(h, cdOff, cd.data(), static_cast<uint32_t>(cdSize))) {
        err = path + ": read error";
        return false;
    }
    for (size_t p = 0; p + 46 <= cd.size() && U32(&cd[p]) == 0x02014B50 && entries.size() < count;) {
        const uint16_t nl = U16(&cd[p + 28]), xl = U16(&cd[p + 30]), cl = U16(&cd[p + 32]);
        if (p + 46 + nl + xl > cd.size()) break;
        Entry e;
        e.method = U16(&cd[p + 10]);
        e.packed = U32(&cd[p + 20]);
        e.size = U32(&cd[p + 24]);
        e.local = U32(&cd[p + 42]);
        e.name.assign(reinterpret_cast<const char*>(&cd[p + 46]), nl);
        // zip64 extra field: the 64-bit values of the fields that are 0xFFFFFFFF, in this order
        for (size_t x = p + 46 + nl; x + 4 <= p + 46 + nl + xl;) {
            const uint16_t id = U16(&cd[x]), len = U16(&cd[x + 2]);
            if (id == 0x0001) {
                size_t q = x + 4;
                if (e.size == 0xFFFFFFFF && q + 8 <= x + 4 + len) e.size = U64(&cd[q]), q += 8;
                if (e.packed == 0xFFFFFFFF && q + 8 <= x + 4 + len) e.packed = U64(&cd[q]), q += 8;
                if (e.local == 0xFFFFFFFF && q + 8 <= x + 4 + len) e.local = U64(&cd[q]), q += 8;
            }
            x += 4 + len;
        }
        for (char& c : e.name) c = c == '/' ? '\\' : c;
        e.dir = !e.name.empty() && e.name.back() == '\\';
        p += 46 + nl + xl + cl;
        // no absolute paths or "..": everything stays inside the target folder
        if (e.name.empty() || e.name.find("..") != std::string::npos || e.name.find(':') != std::string::npos || e.name[0] == '\\') continue;
        entries.push_back(std::move(e));
    }
    return true;
}

bool Archive::Extract(const Entry& e, const std::string& path, const std::function<bool(uint64_t)>& progress, std::string& err) {
    uint8_t lh[30];
    if (!ReadAt(h, e.local, lh, 30) || U32(lh) != 0x04034B50) {
        err = e.name + ": damaged archive";
        return false;
    }
    const uint64_t data = e.local + 30 + U16(lh + 26) + U16(lh + 28);
    HANDLE o = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (o == INVALID_HANDLE_VALUE) {
        err = "can't write " + path;
        return false;
    }
    uint64_t done = 0;
    bool wrote = true;
    auto sink = [&](const uint8_t* p, size_t n) {
        DWORD w = 0;
        if (!WriteFile(o, p, static_cast<DWORD>(n), &w, nullptr) || w != n) {
            wrote = false;
            return false;
        }
        done += n;
        return progress(done);
    };
    bool ok = false;
    if (e.method == 0) {
        std::vector<uint8_t> buf(1 << 20);
        ok = true;
        for (uint64_t at = 0; at < e.size && ok;) {
            const uint32_t n = static_cast<uint32_t>(e.size - at < buf.size() ? e.size - at : buf.size());
            ok = ReadAt(h, data + at, buf.data(), n) && sink(buf.data(), n);
            at += n;
        }
    } else if (e.method == 93) {  // Zstandard (the installer builder's choice: fast, and 7-Zip / WinZip read it)
        ZSTD_DCtx* z = ZSTD_createDCtx();
        std::vector<uint8_t> in(1 << 20), out(ZSTD_DStreamOutSize());
        ok = z != nullptr;
        size_t ret = 1;
        for (uint64_t at = 0; at < e.packed && ok;) {
            const uint32_t n = static_cast<uint32_t>(e.packed - at < in.size() ? e.packed - at : in.size());
            if (!ReadAt(h, data + at, in.data(), n)) {
                ok = false;
                break;
            }
            at += n;
            ZSTD_inBuffer ib = {in.data(), n, 0};
            while (ib.pos < ib.size && ok) {
                ZSTD_outBuffer ob = {out.data(), out.size(), 0};
                ret = ZSTD_decompressStream(z, &ob, &ib);
                if (ZSTD_isError(ret)) ok = false;
                else if (ob.pos) ok = sink(out.data(), ob.pos);
            }
        }
        if (z) ZSTD_freeDCtx(z);
        ok = ok && done == e.size;
    } else if (e.method == 8) {
        ok = inflate::Stream(h, data, e.packed, sink) && done == e.size;
    } else {
        err = e.name + ": unsupported compression";
    }
    CloseHandle(o);
    if (!ok) {
        DeleteFileA(path.c_str());
        if (err.empty()) err = wrote ? e.name + ": damaged data" : "can't write " + path + " (disk full?)";
    }
    return ok;
}

}  // namespace zip64
