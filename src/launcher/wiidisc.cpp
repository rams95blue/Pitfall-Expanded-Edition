// Wii disc images in Dolphin's RVZ format, read directly (the job of Dolphin's "Extract Entire
// Disc", for the files the importer wants).
//
// RVZ (Dolphin, docs/WiaAndRvz.md upstream), all big-endian:
//   0x00 file head: "RVZ\x01", versions, u32 disc struct size, ... (0x48 bytes)
//   0x48 disc struct: u32 disc type (2 = Wii), u32 compression (0 none, 5 Zstandard; bzip2/LZMA
//        not handled here), s32 level, u32 chunk size, the first 0x80 bytes of the disc, then
//        u32 partition count, u32 partition entry size, u64 partition entries offset, hash,
//        u32 raw-data count, u64 offset, u32 size (compressed), u32 group count, u64 offset,
//        u32 size (compressed)
//   partition entry: 16-byte key (unused: the data is stored decrypted), 2 x {u32 first sector,
//        u32 sectors, u32 first group, u32 groups}
//   group entry (RVZ, 12 bytes): u32 offset >> 2, u32 size (bit 31: compressed), u32 packed size
// A partition group holds chunk-size/0x8000 Wii sectors of payload without their 0x400-byte hash
// blocks (0x7C00 bytes a sector), behind one exception list per 2 MiB of chunk ({u16 count,
// count x {u16 offset, 20-byte hash}}; padded to 4 bytes when the group isn't compressed). With a
// packed size the payload is RVZ-packed: {u32 size; size bytes} runs, or (bit 31) a run of the
// disc's pseudo-random padding given by a 0x44-byte seed (left as zeros here: no file lies there).
// The partition's file system: boot.bin at 0 (FST offset/size >> 2 at 0x424/0x428), 12-byte
// entries (dir flag + 24-bit name offset, offset >> 2 or parent, size or next index).
#include "wiidisc.h"

#include <algorithm>
#include <cstring>

#include "../../third_party/zstd/zstd.h"

namespace wiidisc {
namespace {
uint32_t BE32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint64_t BE64(const uint8_t* p) { return (uint64_t(BE32(p)) << 32) | BE32(p + 4); }
uint16_t BE16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
constexpr uint32_t kSector = 0x8000, kPayload = 0x7C00;
}  // namespace

Disc::~Disc() {
    if (m_f) std::fclose(m_f);
}

bool Disc::Decompress(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, size_t limit) {
    if (m_comp == 0) {
        out = in;
        return true;
    }
    out.clear();
    ZSTD_DCtx* z = ZSTD_createDCtx();
    if (!z) return false;
    std::vector<uint8_t> tmp(1 << 20);
    ZSTD_inBuffer ib = {in.data(), in.size(), 0};
    bool ok = true;
    for (;;) {
        ZSTD_outBuffer ob = {tmp.data(), tmp.size(), 0};
        const size_t r = ZSTD_decompressStream(z, &ob, &ib);
        if (ZSTD_isError(r)) {
            ok = false;
            break;
        }
        out.insert(out.end(), tmp.begin(), tmp.begin() + static_cast<long>(ob.pos));
        if (limit && out.size() >= limit) break;
        if (r == 0 && ib.pos == ib.size) break;      // frame(s) done
        if (ib.pos == ib.size && ob.pos == 0) break;  // nothing more to get
    }
    ZSTD_freeDCtx(z);
    return ok;
}

bool Disc::Open(const std::string& path, const char* probe, std::string* err) {
    auto fail = [&](const char* m) {
        if (err) *err = m;
        return false;
    };
    m_f = std::fopen(path.c_str(), "rb");
    if (!m_f) return fail("can't open the file");
    uint8_t head[0x48];
    if (std::fread(head, 1, sizeof(head), m_f) != sizeof(head)) return fail("too short");
    if (BE32(head) == 0x57494101) return fail("WIA image: convert it to RVZ in Dolphin (Convert File...)");
    if (BE32(head) != 0x52565A01) return fail("not an RVZ image (ISO/WBFS are encrypted; convert to RVZ in Dolphin)");
    const uint32_t dsize = BE32(head + 12);
    std::vector<uint8_t> d(dsize);
    if (dsize < 0xC0 || std::fread(d.data(), 1, dsize, m_f) != dsize) return fail("bad disc header");
    if (BE32(&d[0]) != 2) return fail("not a Wii disc");
    m_comp = BE32(&d[4]);
    m_chunk = BE32(&d[12]);
    if (m_comp != 0 && m_comp != 5) return fail("RVZ compressed with bzip2/LZMA: re-convert it with Zstandard in Dolphin");
    if (m_chunk < kSector || m_chunk % kSector) return fail("odd chunk size");
    m_id.assign(reinterpret_cast<const char*>(&d[16]), 6);
    const size_t o = 16 + 0x80;
    const uint32_t nPart = BE32(&d[o]), partSize = BE32(&d[o + 4]);
    const uint64_t partOff = BE64(&d[o + 8]);
    const size_t o2 = o + 16 + 20;
    const uint32_t nGroups = BE32(&d[o2 + 16]);
    const uint64_t groupOff = BE64(&d[o2 + 20]);
    const uint32_t groupSize = BE32(&d[o2 + 28]);
    if (nPart > 16 || partSize < 48 || nGroups > 10000000) return fail("bad tables");
    std::vector<uint8_t> pt(static_cast<size_t>(nPart) * partSize);
    _fseeki64(m_f, static_cast<long long>(partOff), SEEK_SET);
    if (std::fread(pt.data(), 1, pt.size(), m_f) != pt.size()) return fail("bad partition table");
    for (uint32_t i = 0; i < nPart; ++i) {
        std::vector<PartData> v;
        for (int k = 0; k < 2; ++k) {
            const uint8_t* e = &pt[i * partSize + 16 + 16 * k];
            v.push_back({BE32(e), BE32(e + 4), BE32(e + 8), BE32(e + 12)});
        }
        m_parts.push_back(v);
    }
    std::vector<uint8_t> gz(groupSize), g;
    _fseeki64(m_f, static_cast<long long>(groupOff), SEEK_SET);
    if (std::fread(gz.data(), 1, gz.size(), m_f) != gz.size() || !Decompress(gz, g, static_cast<size_t>(nGroups) * 12) ||
        g.size() < static_cast<size_t>(nGroups) * 12)
        return fail("bad group table");
    for (uint32_t i = 0; i < nGroups; ++i) m_groups.push_back({BE32(&g[i * 12]), BE32(&g[i * 12 + 4]), BE32(&g[i * 12 + 8])});
    // the data partition: the one whose file system has the probe file
    for (size_t i = 0; i < m_parts.size(); ++i) {
        m_part = static_cast<int>(i);
        m_cached = 0xFFFFFFFF;
        uint8_t id[6];
        if (Read(0, 6, id)) m_id.assign(reinterpret_cast<const char*>(id), 6);
        if (ReadFst() && m_files.count(probe)) return true;
    }
    m_part = -1;
    return fail("no partition with the game's files");
}

bool Disc::LoadGroup(uint32_t gi, size_t len) {
    if (gi == m_cached) return true;
    if (gi >= m_groups.size()) return false;
    const Group& g = m_groups[gi];
    const bool compressed = (g.size >> 31) != 0;
    const uint32_t size = g.size & 0x7FFFFFFF;
    m_cached = 0xFFFFFFFF;
    if (!size) {
        m_data.assign(len, 0);
        m_cached = gi;
        return true;
    }
    std::vector<uint8_t> raw(size), dec;
    _fseeki64(m_f, static_cast<long long>(g.off) << 2, SEEK_SET);
    if (std::fread(raw.data(), 1, size, m_f) != size) return false;
    if (compressed) {
        if (!Decompress(raw, dec, 0)) return false;
    } else {
        dec.swap(raw);
    }
    size_t p = 0;
    const uint32_t lists = std::max<uint32_t>(1, m_chunk / 0x200000);
    for (uint32_t k = 0; k < lists && p + 2 <= dec.size(); ++k) p += 2 + static_cast<size_t>(BE16(&dec[p])) * 22;
    if (!compressed) p = (p + 3) & ~static_cast<size_t>(3);
    if (p > dec.size()) return false;
    if (g.packed) {
        m_data.clear();
        m_data.reserve(len);
        while (p + 4 <= dec.size() && m_data.size() < len) {
            const uint32_t n = BE32(&dec[p]);
            p += 4;
            if (n & 0x80000000) {
                m_data.insert(m_data.end(), n & 0x7FFFFFFF, 0);  // padding junk: never part of a file
                p += 0x44;
            } else {
                const size_t take = std::min<size_t>(n, dec.size() - p);
                m_data.insert(m_data.end(), dec.begin() + static_cast<long>(p), dec.begin() + static_cast<long>(p + take));
                p += n;
            }
        }
    } else {
        m_data.assign(dec.begin() + static_cast<long>(p), dec.end());
    }
    if (m_data.size() < len) m_data.resize(len, 0);
    m_cached = gi;
    return true;
}

bool Disc::Read(uint64_t off, uint32_t n, uint8_t* out) {
    if (m_part < 0) return false;
    const std::vector<PartData>& pds = m_parts[static_cast<size_t>(m_part)];
    const uint32_t spc = m_chunk / kSector;  // sectors a group
    while (n) {
        uint64_t k = off / kPayload;
        const uint32_t within = static_cast<uint32_t>(off % kPayload);
        const PartData* pd = nullptr;
        for (const PartData& e : pds) {
            if (k < e.sectors) {
                pd = &e;
                break;
            }
            k -= e.sectors;
        }
        if (!pd) return false;
        const uint32_t gi = pd->group + static_cast<uint32_t>(k / spc);
        const uint32_t sectorsHere = std::min<uint32_t>(spc, pd->sectors - static_cast<uint32_t>(k / spc) * spc);
        if (!LoadGroup(gi, static_cast<size_t>(sectorsHere) * kPayload)) return false;
        const size_t in = static_cast<size_t>(k % spc) * kPayload + within;
        const uint32_t take = static_cast<uint32_t>(std::min<uint64_t>(n, static_cast<uint64_t>(sectorsHere) * kPayload - in));
        std::memcpy(out, m_data.data() + in, take);
        out += take, off += take, n -= take;
    }
    return true;
}

bool Disc::ReadFst() {
    m_files.clear();
    uint8_t b[0x440];
    if (!Read(0, sizeof(b), b)) return false;
    const uint64_t fo = static_cast<uint64_t>(BE32(b + 0x424)) << 2, fs = static_cast<uint64_t>(BE32(b + 0x428)) << 2;
    if (!fs || fs > 64u << 20) return false;
    std::vector<uint8_t> t(fs);
    if (!Read(fo, static_cast<uint32_t>(fs), t.data())) return false;
    const uint32_t n = BE32(&t[8]);
    if (static_cast<uint64_t>(n) * 12 > fs) return false;
    const size_t names = static_cast<size_t>(n) * 12;
    auto name = [&](uint32_t i) {
        const size_t o = names + (BE32(&t[i * 12]) & 0xFFFFFF);
        std::string s;
        for (size_t j = o; j < t.size() && t[j]; ++j) s.push_back(static_cast<char>(t[j]));
        return s;
    };
    std::vector<std::pair<uint32_t, std::string>> dirs = {{n, ""}};
    for (uint32_t i = 1; i < n; ++i) {
        while (dirs.size() > 1 && i >= dirs.back().first) dirs.pop_back();
        const std::string prefix = dirs.back().second;
        const uint32_t a = BE32(&t[i * 12 + 4]), c = BE32(&t[i * 12 + 8]);
        if (t[i * 12]) dirs.push_back({c, prefix + name(i) + "/"});
        else m_files[prefix + name(i)] = {static_cast<uint64_t>(a) << 2, c};
    }
    return !m_files.empty();
}

bool Disc::FindFile(const std::string& name, uint64_t& off, uint32_t& size) const {
    auto it = m_files.find(name);
    if (it == m_files.end()) return false;
    off = it->second.first;
    size = it->second.second;
    return true;
}

}  // namespace wiidisc
