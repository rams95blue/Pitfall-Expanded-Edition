#include "leveldata.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace leveldata {
namespace {

uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
void Put32(Bytes& b, uint32_t v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + 4);
}
const uint32_t kEnd = 0x900DBEEF;

bool IsClassName(const uint8_t* s, size_t n) {
    if (n < 3 || s[0] != 'E' || s[1] != 'I') return false;
    for (size_t i = 0; i < n; ++i)
        if (!std::isalnum(s[i]) && s[i] != '_') return false;
    return true;
}

// does a group chain starting at p (the u32 total) parse up to the end of the blob?
bool ChainOk(const uint8_t* b, size_t n, size_t p) {
    if (p + 4 > n) return false;
    uint32_t left = U32(b + p);
    if (left == 0 || left > 100000) return false;
    size_t q = p + 4;
    while (left > 0) {
        size_t e = q;
        while (e < n && e < q + 64 && b[e]) ++e;
        if (e >= n || b[e] || !IsClassName(b + q, e - q)) return false;
        if (e + 11 > n) return false;
        uint32_t cnt, size;
        std::memcpy(&cnt, b + e + 3, 4);
        std::memcpy(&size, b + e + 7, 4);
        if (cnt == 0 || cnt > left || size > n) return false;
        q = e + 11 + size;
        if (q + 4 > n || U32(b + q) != kEnd) return false;
        q += 4;
        left -= cnt;
    }
    return q == n;
}

// the part before the game instances is at least the world tree's header
bool LevelHeadOk(const uint8_t*, size_t n) { return n > 64; }

}  // namespace

uint32_t Crc32Upper(const char* s, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n && s[i]; ++i) {
        c ^= static_cast<uint8_t>(std::toupper(static_cast<unsigned char>(s[i])));
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

// ---------------------------------------------------------------- datasets
bool Dataset::Parse(const uint8_t* p, size_t n) {
    sections.clear();
    if (n < 14) return false;
    head.assign(p, p + 13);
    size_t q = 13;
    while (q < n && p[q]) ++q;
    if (q >= n) return false;
    name.assign(reinterpret_cast<const char*>(p + 13), q - 13);
    ++q;
    const unsigned nsec = p[9];
    for (unsigned s = 0; s < nsec && q < n; ++s) {
        size_t e = q;
        while (e < n && p[e]) ++e;
        if (e + 5 > n) return false;
        DsSection sec;
        sec.name.assign(reinterpret_cast<const char*>(p + q), e - q);
        q = e + 1;
        const uint32_t cnt = U32(p + q);
        q += 4;
        if (cnt > 100000) return false;
        sec.entries.resize(cnt);
        for (uint32_t i = 0; i < cnt; ++i) {
            if (q + 12 > n) return false;
            DsEntry& en = sec.entries[i];
            en.hash = U32(p + q);
            const uint32_t sz = U32(p + q + 4), xl = U32(p + q + 8);
            q += 12;
            if (sz > n - q || xl > n - q - sz) return false;
            en.data.assign(p + q + xl, p + q + xl + sz);
            q += sz + xl;
        }
        sections.push_back(std::move(sec));
    }
    return true;
}

Bytes Dataset::Build() const {
    Bytes b(head);
    if (b.size() >= 10) b[9] = static_cast<uint8_t>(sections.size());
    b.insert(b.end(), name.begin(), name.end());
    b.push_back(0);
    for (const DsSection& s : sections) {
        b.insert(b.end(), s.name.begin(), s.name.end());
        b.push_back(0);
        Put32(b, static_cast<uint32_t>(s.entries.size()));
        const bool aligned = s.name == "Samples" || s.name == "Sounds";
        for (const DsEntry& e : s.entries) {
            Put32(b, e.hash);
            Put32(b, static_cast<uint32_t>(e.data.size()));
            const uint32_t pad = aligned ? static_cast<uint32_t>((64 - (b.size() + 4) % 64) % 64) : 0;
            Put32(b, pad);
            b.insert(b.end(), pad, 0);
            b.insert(b.end(), e.data.begin(), e.data.end());
        }
    }
    return b;
}

DsSection* Dataset::Section(const char* n) {
    for (DsSection& s : sections)
        if (s.name == n) return &s;
    return nullptr;
}

DsEntry* Dataset::Find(const char* section, uint32_t hash) {
    DsSection* s = Section(section);
    if (!s) return nullptr;
    for (DsEntry& e : s->entries)
        if (e.hash == hash) return &e;
    return nullptr;
}

bool Dataset::Has(uint32_t hash) const {
    for (const DsSection& s : sections)
        for (const DsEntry& e : s.entries)
            if (e.hash == hash) return true;
    return false;
}

void Dataset::Put(const char* section, uint32_t hash, const Bytes& data) {
    if (DsEntry* e = Find(section, hash)) {
        e->data = data;
        return;
    }
    DsSection* s = Section(section);
    if (!s) {
        // keep the loader's order: new sections go before Levels (the level comes last)
        DsSection ns;
        ns.name = section;
        size_t at = sections.size();
        for (size_t i = 0; i < sections.size(); ++i)
            if (sections[i].name == "Levels") at = i;
        sections.insert(sections.begin() + static_cast<long>(at), ns);
        s = &sections[at];
    }
    DsEntry e;
    e.hash = hash;
    e.data = data;
    s->entries.push_back(std::move(e));
}

// ---------------------------------------------------------------- level files
bool LevelFile::Parse(const uint8_t* p, size_t n) {
    groups.clear();
    head.clear();
    size_t start = static_cast<size_t>(-1);
    for (size_t i = 4; i + 16 < n; ++i) {
        if (p[i] != 'E' || p[i + 1] != 'I') continue;
        if (ChainOk(p, n, i - 4)) {
            start = i - 4;
            break;
        }
    }
    if (start == static_cast<size_t>(-1)) {
        // a level with no game instances (a new map): the file ends with a zero total
        if (n >= 8 && U32(p + n - 4) == 0 && LevelHeadOk(p, n - 4)) {
            head.assign(p, p + n - 4);
            return true;
        }
        return false;
    }
    head.assign(p, p + start);
    uint32_t left = U32(p + start);
    size_t q = start + 4;
    while (left > 0) {
        size_t e = q;
        while (p[e]) ++e;
        Group g;
        g.cls.assign(reinterpret_cast<const char*>(p + q), e - q);
        uint32_t size;
        std::memcpy(&g.version, p + e + 1, 2);
        std::memcpy(&g.count, p + e + 3, 4);
        std::memcpy(&size, p + e + 7, 4);
        g.data.assign(p + e + 11, p + e + 11 + size);
        q = e + 11 + size + 4;
        left -= g.count;
        groups.push_back(std::move(g));
    }
    return true;
}

uint32_t LevelFile::Total() const {
    uint32_t t = 0;
    for (const Group& g : groups) t += g.count;
    return t;
}

Bytes LevelFile::Build() const {
    Bytes b(head);
    Put32(b, Total());
    for (const Group& g : groups) {
        if (!g.count) continue;
        b.insert(b.end(), g.cls.begin(), g.cls.end());
        b.push_back(0);
        b.push_back(static_cast<uint8_t>(g.version & 0xFF));
        b.push_back(static_cast<uint8_t>(g.version >> 8));
        Put32(b, g.count);
        Put32(b, static_cast<uint32_t>(g.data.size()));
        b.insert(b.end(), g.data.begin(), g.data.end());
        Put32(b, kEnd);
    }
    return b;
}

Group* LevelFile::Find(const char* cls) {
    for (Group& g : groups)
        if (g.cls == cls) return &g;
    return nullptr;
}

namespace {
// a name right after a hash that hashes to it: returns the name length (without NUL) or 0
size_t NameAt(const uint8_t* p, size_t n, uint32_t hash) {
    size_t e = 0;
    while (e < n && e < 64 && p[e] >= 32 && p[e] < 127) ++e;
    if (e == 0 || e >= n || p[e] != 0) return 0;
    return Crc32Upper(reinterpret_cast<const char*>(p), e) == hash ? e : 0;
}
}  // namespace

long FindRecord(const Group& g, uint32_t hash) {
    const uint8_t* d = g.data.data();
    const size_t n = g.data.size();
    long first = -1;
    for (size_t i = 0; i + 4 <= n; ++i) {
        if (U32(d + i) != hash) continue;
        if (NameAt(d + i + 4, n - i - 4, hash)) return static_cast<long>(i);  // named record: certain
        if (first < 0) first = static_cast<long>(i);
    }
    // unnamed: the first group record starts at 0; otherwise accept the first match
    if (first >= 0 && (first == 0 || g.count > 1)) return first;
    return -1;
}

long FindPosition(const uint8_t* rec, size_t n, const float* nearPos, float tol) {
    if (n < 16) return -1;
    size_t start = 4;
    uint32_t h;
    std::memcpy(&h, rec, 4);
    if (const size_t nl = NameAt(rec + 4, n - 4, h)) start = 4 + nl + 1;
    // first vec3 within the first 96 bytes that is close to where the instance was
    long best = -1;
    float bestD = tol;
    for (size_t i = start; i + 12 <= n && i < start + 96; ++i) {
        float v[3];
        std::memcpy(v, rec + i, 12);
        if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) continue;
        if (!nearPos) return static_cast<long>(i);
        const float d = std::fabs(v[0] - nearPos[0]) + std::fabs(v[1] - nearPos[1]) + std::fabs(v[2] - nearPos[2]);
        if (d < bestD) bestD = d, best = static_cast<long>(i);
    }
    return best;
}

size_t FirstRecordSize(const Group& g) {
    if (g.count == 1) return g.data.size();
    const uint8_t* d = g.data.data();
    const size_t n = g.data.size();
    if (n < 8 || !NameAt(d + 4, n - 4, U32(d))) return 0;
    for (size_t i = 8; i + 8 <= n; ++i)
        if (NameAt(d + i + 4, n - i - 4, U32(d + i))) return i;
    return 0;
}

}  // namespace leveldata

#include <unordered_map>
#include <unordered_set>

namespace leveldata {

Bytes TakeNamedRecord(const Group& g, const char* name) {
    const uint8_t* d = g.data.data();
    const size_t n = g.data.size();
    std::vector<size_t> starts;
    size_t mine = static_cast<size_t>(-1);
    for (size_t i = 0; i + 6 <= n; ++i) {
        const size_t nl = NameAt(d + i + 4, n - i - 4, U32(d + i));
        if (!nl) continue;
        if (mine == static_cast<size_t>(-1) && nl == std::strlen(name) && _strnicmp(reinterpret_cast<const char*>(d + i + 4), name, nl) == 0)
            mine = starts.size();
        starts.push_back(i);
        i += 3 + nl;
    }
    if (mine == static_cast<size_t>(-1)) return {};
    size_t end;
    if (mine + 1 < starts.size()) end = starts[mine + 1];
    else if (starts.size() == g.count) end = n;  // every record is named: the last one runs to the end
    else return {};
    return Bytes(g.data.begin() + static_cast<long>(starts[mine]), g.data.begin() + static_cast<long>(end));
}

namespace {
bool Plausible(const uint8_t* p) {
    float v[3];
    std::memcpy(v, p, 12);
    for (float x : v)
        if (!std::isfinite(x) || std::fabs(x) >= 1e5f || (x != 0 && std::fabs(x) < 1e-4f)) return false;
    return true;
}
}  // namespace

long PositionAfterName(const Bytes& rec) {
    if (rec.size() < 8) return -1;
    const size_t nl = NameAt(rec.data() + 4, rec.size() - 4, U32(rec.data()));
    size_t p = 4 + (nl ? nl + 1 : 0);
    for (int guard = 0; guard < 8; ++guard) {
        if (p + 12 > rec.size()) return -1;
        if (Plausible(rec.data() + p)) return static_cast<long>(p);
        size_t e = p;
        while (e < rec.size() && e < p + 64 && rec[e] >= 32 && rec[e] < 127) ++e;
        if (e == p || e >= rec.size() || rec[e] != 0) return -1;
        p = e + 1;
    }
    return -1;
}

Bytes RenameRecord(const Bytes& rec, const char* newName, const float* pos) {
    const size_t nl = NameAt(rec.data() + 4, rec.size() - 4, U32(rec.data()));
    const long po = PositionAfterName(rec);
    const size_t oldBody = 4 + (nl ? nl + 1 : 0);
    Bytes out;
    Put32(out, Crc32Upper(newName));
    if (nl) {
        out.insert(out.end(), newName, newName + std::strlen(newName));
        out.push_back(0);
    }
    const size_t newBody = out.size();
    out.insert(out.end(), rec.begin() + static_cast<long>(oldBody), rec.end());
    if (po >= 0 && pos) std::memcpy(out.data() + (static_cast<size_t>(po) - oldBody + newBody), pos, 12);
    return out;
}

bool ReferencesOthers(const LevelFile& lv, const Bytes& rec) {
    std::unordered_set<uint32_t> others;
    const uint32_t self = U32(rec.data());
    char buf[96];
    for (const Group& g : lv.groups) {
        if (g.data.size() >= 4) others.insert(U32(g.data.data()));
        const uint8_t* d = g.data.data();
        const size_t n = g.data.size();
        for (size_t i = 0; i + 6 <= n; ++i) {
            const size_t nl = NameAt(d + i + 4, n - i - 4, U32(d + i));
            if (nl) others.insert(U32(d + i)), i += 3 + nl;
        }
        const char* base = g.cls.c_str() + (g.cls.compare(0, 2, "EI") == 0 ? 2 : 0);
        for (int k = 0; k < 40; ++k) {
            std::snprintf(buf, sizeof(buf), "%s%02d", base, k);
            others.insert(Crc32Upper(buf));
            std::snprintf(buf, sizeof(buf), "%s%d", base, k);
            others.insert(Crc32Upper(buf));
        }
    }
    others.erase(self);
    for (size_t o = 4; o + 4 <= rec.size(); ++o)
        if (others.count(U32(rec.data() + o))) return true;
    return false;
}

std::vector<ResRef> Closure(const Dataset& src, const Bytes& seed, uint32_t levelHash) {
    std::unordered_map<uint32_t, std::vector<ResRef>> where;
    for (const DsSection& s : src.sections) {
        if (s.name == "Levels") continue;
        for (const DsEntry& e : s.entries) {
            if (s.name == "Models" && e.hash == levelHash) continue;
            where[e.hash].push_back({&s, &e});
        }
    }
    std::unordered_set<uint32_t> need;
    std::vector<uint32_t> todo;
    auto scan = [&](const Bytes& b) {
        const uint8_t* p = b.data();
        const size_t n = b.size();
        for (size_t o = 0; o + 4 <= n; ++o) {
            const uint32_t v = U32(p + o);
            if (!need.count(v) && where.count(v)) todo.push_back(v);
        }
        size_t i = 0;
        while (i < n) {
            if (p[i] < 0x20 || p[i] > 0x7E) {
                ++i;
                continue;
            }
            size_t e = i;
            while (e < n && p[e] >= 0x20 && p[e] <= 0x7E) ++e;
            if (e - i >= 3) {
                const char* s = reinterpret_cast<const char*>(p + i);
                const uint32_t h1 = Crc32Upper(s, e - i);
                if (!need.count(h1) && where.count(h1)) todo.push_back(h1);
                size_t b0 = i;  // file name without extension
                for (size_t k = i; k < e; ++k)
                    if (p[k] == '\\' || p[k] == '/') b0 = k + 1;
                size_t b1 = e;
                for (size_t k = e; k > b0; --k)
                    if (p[k - 1] == '.') {
                        b1 = k - 1;
                        break;
                    }
                if (b1 > b0 && (b0 != i || b1 != e)) {
                    const uint32_t h2 = Crc32Upper(reinterpret_cast<const char*>(p + b0), b1 - b0);
                    if (!need.count(h2) && where.count(h2)) todo.push_back(h2);
                }
            }
            i = e;
        }
    };
    scan(seed);
    while (!todo.empty()) {
        const uint32_t h = todo.back();
        todo.pop_back();
        if (!need.insert(h).second) continue;
        for (const ResRef& r : where[h]) scan(r.ent->data);
    }
    std::vector<ResRef> out;
    for (uint32_t h : need)
        for (const ResRef& r : where[h]) out.push_back(r);
    return out;
}

}  // namespace leveldata
