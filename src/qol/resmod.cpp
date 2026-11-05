// Resource overlay: loose or generated resources replace (or add to) the game's archives, with no
// copy of any .arc file.
//
// The archives: index.ind lists, per section (Levels, Datasets, Models, ...), the resources by
// hash with their offset and size in that section's .arc file (tools/arc/extract.py). The resource
// loader (0x66A500) reads the whole index into one buffer (loader +0x34) and keeps using it in
// place: each archive object points at its section's table in that buffer (0x66A7C0). Every read
// goes through one of two file classes: an asynchronous one (FILE_FLAG_OVERLAPPED | NO_BUFFERING,
// opened at 0x6CB977: ReadFile at 0x6CAE9A / 0x6CAF8A with the offset in the OVERLAPPED,
// completion through GetOverlappedResult at 0x6CAEF5 / 0x6CB008) and a synchronous one (handle at
// +0x314: ReadFile at 0x70DB13, SetFilePointer at 0x70DBEF (seek) and 0x70DC94 (tell)), which
// reads index.ind and the archives' resources.
//
// So the overlay is a virtual extension of each .arc: replaced and new resources live past the end
// of the real file (from a 1 MB-aligned "virtual base"), the index the game reads points there,
// and reads that reach past the real end are answered from memory, synchronously (the OVERLAPPED
// is completed and its event set before ReadFile returns). The index itself is served from
// memory too, rebuilt with the new entries. After start-up a resource can still be replaced:
// its entry in the game's index buffer is rewritten to point at the new bytes, so the next load
// (e.g. reloading a map) reads them. New hashes can only be added while the index is built.
//
// Sources, in order: loose files Game\mods\res\<Section>\<name or 8-hex hash>.bin, then providers
// registered by other modules (saved and new maps, the test-map scene). A replaced level file
// also replaces the copy embedded in the level's dataset, which is the one the game loads.
#include "resmod.h"
#include "modcheck.h"
#include "../core/verbose.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "leveldata.h"
#include "../core/modroots.h"

namespace resmod {
namespace {

struct Item {
    uint64_t voff;
    std::shared_ptr<const Bytes> data;
};

struct Arc {
    std::string file;  // lower-case, e.g. "datasets.arc"
    HANDLE sync = INVALID_HANDLE_VALUE;
    uint64_t realSize = 0;
    uint64_t vbase = 0, vend = 0;
    std::vector<Item> items;  // sorted by voff (appended)
    bool opened = false;
};

struct Sec {
    std::string name;
    Bytes rawName;
    std::vector<uint32_t> hash, off, size;
    uint32_t tableOff = 0;  // where this section's table sits in the index we serve
    int Find(uint32_t h) const {
        auto it = std::lower_bound(hash.begin(), hash.end(), h);
        return it != hash.end() && *it == h ? static_cast<int>(it - hash.begin()) : -1;
    }
};

CRITICAL_SECTION g_cs;
bool g_csInit = false;
std::string g_gameDir, g_dataDir;
std::vector<Sec> g_orig, g_cur;  // as the archives have it / as served (and later updated)
Bytes g_index;                   // the index served to the game
bool g_ready = false, g_building = false;
std::map<std::string, Arc> g_arcs;
std::map<HANDLE, std::string> g_handles;  // game handles -> arc file ("index.ind" for the index)
std::map<HANDLE, uint64_t> g_pos;          // file position of the game's synchronous handles
std::set<OVERLAPPED*> g_served;
std::vector<Provider> g_providers;
uint8_t* g_gameIndex = nullptr;  // the game's copy (loader +0x34)
std::set<uint64_t> g_replaced;   // (section index << 32) | hash
std::map<uint64_t, uint64_t> g_itemOf;  // (section index << 32) | hash -> the overlay item serving it (voff)

struct Lock {
    Lock() { EnterCriticalSection(&g_cs); }
    ~Lock() { LeaveCriticalSection(&g_cs); }
};

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string FileOf(const std::string& path) {
    const size_t i = path.find_last_of("\\/");
    return Lower(i == std::string::npos ? path : path.substr(i + 1));
}
std::string ArcOf(const std::string& section) { return Lower(section).substr(0, 8) + ".arc"; }

using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

HANDLE OpenRead(const std::string& path) {
    return CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// the file the game reads for `file` (the mods\data overlay wins, as in mods.cpp)
std::string PathOf(const std::string& file) {
    const std::string alt = g_gameDir + "mods\\data\\" + file;
    if (GetFileAttributesA(alt.c_str()) != INVALID_FILE_ATTRIBUTES) return alt;
    return g_dataDir + file;
}

bool ReadAt(HANDLE h, uint64_t off, void* dst, uint32_t n) {
    OVERLAPPED ov = {};
    ov.Offset = static_cast<DWORD>(off);
    ov.OffsetHigh = static_cast<DWORD>(off >> 32);
    DWORD got = 0;
    if (!ReadFile(h, dst, n, &got, &ov)) return false;
    if (got < n) std::memset(static_cast<uint8_t*>(dst) + got, 0, n - got);
    return true;
}

Arc& GetArc(const std::string& file) {
    Arc& a = g_arcs[file];
    if (!a.opened) {
        a.opened = true;
        a.file = file;
        a.sync = OpenRead(PathOf(file));
        if (a.sync != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz;
            if (GetFileSizeEx(a.sync, &sz)) a.realSize = static_cast<uint64_t>(sz.QuadPart);
        }
        a.vbase = a.vend = (a.realSize + 0xFFFFF) & ~static_cast<uint64_t>(0xFFFFF);
    }
    return a;
}

// copy [off, off+n) of an archive as the game sees it (real file + virtual items)
void Fill(Arc& a, uint64_t off, uint8_t* dst, uint32_t n) {
    std::memset(dst, 0, n);
    if (off < a.realSize) {
        const uint32_t k = static_cast<uint32_t>(std::min<uint64_t>(n, a.realSize - off));
        ReadAt(a.sync, off, dst, k);
    }
    for (const Item& it : a.items) {
        const uint64_t s = std::max(off, it.voff), e = std::min(off + n, it.voff + it.data->size());
        if (s < e) std::memcpy(dst + (s - off), it.data->data() + (s - it.voff), static_cast<size_t>(e - s));
    }
}

void DropItem(Arc& a, uint64_t voff) {
    for (size_t i = 0; i < a.items.size(); ++i)
        if (a.items[i].voff == voff) {
            a.items.erase(a.items.begin() + static_cast<long>(i));
            return;
        }
}
uint64_t AddItem(Arc& a, const Bytes& data) {
    Item it;
    it.voff = a.vend;
    it.data = std::make_shared<const Bytes>(data);
    a.vend = (a.vend + data.size() + 0x7FF) & ~static_cast<uint64_t>(0x7FF);
    if (a.vend == it.voff) a.vend += 0x800;
    a.items.push_back(it);
    return it.voff;
}

int SecIndex(const std::vector<Sec>& v, const char* name) {
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].name == name) return static_cast<int>(i);
    return -1;
}

bool ParseIndex(const Bytes& d, std::vector<Sec>& out) {
    out.clear();
    if (d.size() < 8) return false;
    uint32_t n;
    std::memcpy(&n, d.data(), 4);
    if (n > 256 || 4 + 4 * (n + 1) > d.size()) return false;
    std::vector<uint32_t> offs(n + 1);
    std::memcpy(offs.data(), d.data() + 4, 4 * (n + 1));
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        Sec s;
        s.rawName.assign(d.begin() + offs[i], d.begin() + offs[i + 1]);
        s.name = reinterpret_cast<const char*>(s.rawName.data());
        const uint32_t t = offs[i + 1];
        uint32_t cnt;
        std::memcpy(&cnt, d.data() + t, 4);
        s.hash.resize(cnt);
        s.off.resize(cnt);
        s.size.resize(cnt);
        std::memcpy(s.hash.data(), d.data() + t + 4, 4 * cnt);
        for (uint32_t k = 0; k < cnt; ++k) {
            std::memcpy(&s.off[k], d.data() + t + 4 + 4 * cnt + 8 * k, 4);
            std::memcpy(&s.size[k], d.data() + t + 8 + 4 * cnt + 8 * k, 4);
        }
        out.push_back(std::move(s));
    }
    return true;
}

Bytes BuildIndex(std::vector<Sec>& secs) {
    std::vector<Bytes> blocks;
    for (Sec& s : secs) {
        blocks.push_back(s.rawName);
        Bytes t(4 + 12 * s.hash.size());
        const uint32_t cnt = static_cast<uint32_t>(s.hash.size());
        std::memcpy(t.data(), &cnt, 4);
        for (uint32_t k = 0; k < cnt; ++k) {
            std::memcpy(t.data() + 4 + 4 * k, &s.hash[k], 4);
            std::memcpy(t.data() + 4 + 4 * cnt + 8 * k, &s.off[k], 4);
            std::memcpy(t.data() + 8 + 4 * cnt + 8 * k, &s.size[k], 4);
        }
        blocks.push_back(std::move(t));
    }
    const uint32_t n = static_cast<uint32_t>(blocks.size());
    uint32_t pos = 4 + 4 * (n + 1);
    Bytes out(pos);
    std::memcpy(out.data(), &n, 4);
    for (uint32_t i = 0; i < n; ++i) {
        std::memcpy(out.data() + 4 + 4 * i, &pos, 4);
        if (i & 1) secs[i / 2].tableOff = pos;
        pos += static_cast<uint32_t>(blocks[i].size());
    }
    std::memcpy(out.data() + 4 + 4 * n, &pos, 4);
    for (const Bytes& b : blocks) out.insert(out.end(), b.begin(), b.end());
    return out;
}

bool ReadEntry(const std::vector<Sec>& secs, const char* section, uint32_t hash, Bytes& out) {
    const int si = SecIndex(secs, section);
    if (si < 0) return false;
    const Sec& s = secs[si];
    const int k = s.Find(hash);
    if (k < 0) return false;
    Arc& a = GetArc(ArcOf(s.name));
    if (a.sync == INVALID_HANDLE_VALUE && a.items.empty()) return false;
    out.resize(s.size[k]);
    Fill(a, s.off[k], out.data(), s.size[k]);
    return true;
}

// point an entry at new bytes (our table, and the game's copy once it has one)
bool WriteGameEntry(const Sec& s, int k, const char* section, uint32_t hash);
bool SetEntry(const char* section, uint32_t hash, const Bytes& data, bool allowNew) {
    const int si = SecIndex(g_cur, section);
    if (si < 0) return false;
    Sec& s = g_cur[si];
    int k = s.Find(hash);
    if (k < 0) {
        if (!allowNew) return false;
        auto it = std::lower_bound(s.hash.begin(), s.hash.end(), hash);
        k = static_cast<int>(it - s.hash.begin());
        s.hash.insert(it, hash);
        s.off.insert(s.off.begin() + k, 0);
        s.size.insert(s.size.begin() + k, 0);
    }
    Arc& a = GetArc(ArcOf(s.name));
    const uint64_t voff = AddItem(a, data);
    if (voff > 0xFFFFFFFFull - data.size()) {
        LOG("resmod: %s past 4 GB, can't place %08X", a.file.c_str(), static_cast<unsigned>(hash));
        return false;
    }
    s.off[k] = static_cast<uint32_t>(voff);
    s.size[k] = static_cast<uint32_t>(data.size());
    const uint64_t key = (static_cast<uint64_t>(si) << 32) | hash;
    g_replaced.insert(key);
    // the bytes this entry was served from before are not reachable any more: free them (unless
    // the game's index couldn't be updated and still points there)
    const bool ok = WriteGameEntry(s, k, section, hash);
    auto prev = g_itemOf.find(key);
    if (ok && prev != g_itemOf.end() && prev->second != voff) DropItem(a, prev->second);
    g_itemOf[key] = voff;
    return true;
}
bool WriteGameEntry(const Sec& s, int k, const char* section, uint32_t hash) {
    if (g_gameIndex) {
        uint32_t cnt;
        std::memcpy(&cnt, g_gameIndex + s.tableOff, 4);
        uint32_t gh;
        std::memcpy(&gh, g_gameIndex + s.tableOff + 4 + 4 * k, 4);
        if (cnt == s.hash.size() && gh == hash) {
            uint8_t* e = g_gameIndex + s.tableOff + 4 + 4 * cnt + 8 * k;
            const uint32_t o = s.off[k], z = s.size[k];
            std::memcpy(e + 4, &z, 4);
            std::memcpy(e, &o, 4);
        } else {
            LOG("resmod: the game's index doesn't match ours at %s/%08X", section, static_cast<unsigned>(hash));
            return false;
        }
    }
    return true;
}

// point an entry back at the archive's own bytes (no copy) and free its overlay item
bool RevertEntry(const char* section, uint32_t hash) {
    const int si = SecIndex(g_cur, section), oi = SecIndex(g_orig, section);
    if (si < 0 || oi < 0) return false;
    Sec& s = g_cur[si];
    const int k = s.Find(hash), ok = g_orig[oi].Find(hash);
    if (k < 0 || ok < 0) return false;
    s.off[k] = g_orig[oi].off[ok];
    s.size[k] = g_orig[oi].size[ok];
    const uint64_t key = (static_cast<uint64_t>(si) << 32) | hash;
    g_replaced.erase(key);
    const bool written = WriteGameEntry(s, k, section, hash);
    auto prev = g_itemOf.find(key);
    if (prev != g_itemOf.end()) {
        if (written) DropItem(GetArc(ArcOf(s.name)), prev->second);
        g_itemOf.erase(prev);
    }
    return true;
}

// ---------------------------------------------------------------- copies inside datasets
// A dataset carries its own copy of every resource its level needs (samples, sounds, textures,
// ...); the game reads those, not the archives' entries. Loose replacements (mods\res) have to go
// into the copies too. The 64 small datasets (cutscenes, global, harrysounds, ...: 15 MB) are
// patched once when the index is built; a level's (up to tens of MB each, 480 MB in all) when the
// level loads, and freed again two levels later.
std::set<std::pair<std::string, uint32_t>> g_loose;  // (section, hash) replaced by mods\res
std::vector<uint32_t> g_lazy;                         // level datasets patched on load, oldest first
std::map<uint32_t, uint64_t> g_lazyItem;              // their overlay items

// the loose replacements applied to a dataset's bytes; false if it has none of them
bool ApplyLoose(Bytes& ds) {
    if (g_loose.empty()) return false;
    leveldata::Dataset d;
    if (!d.Parse(ds.data(), ds.size())) return false;
    int n = 0;
    for (leveldata::DsSection& s : d.sections) {
        if (s.name == "Levels") continue;  // SyncDataset
        for (leveldata::DsEntry& e : s.entries) {
            if (!g_loose.count({s.name, e.hash})) continue;
            Bytes cur;
            if (!ReadEntry(g_cur, s.name.c_str(), e.hash, cur) || cur == e.data) continue;
            e.data.swap(cur);
            ++n;
        }
    }
    if (!n) return false;
    ds = d.Build();
    return true;
}
bool IsLevel(uint32_t hash) {
    const int li = SecIndex(g_orig, "Levels");
    return li >= 0 && g_orig[li].Find(hash) >= 0;
}
void PatchSmallDatasets() {
    if (g_loose.empty()) return;
    const int di = SecIndex(g_cur, "Datasets");
    if (di < 0) return;
    const std::vector<uint32_t> hashes = g_cur[di].hash;
    int n = 0;
    LARGE_INTEGER f, t0, t1, t2;
    QueryPerformanceFrequency(&f);
    double tRead = 0, tApply = 0;
    size_t bytes = 0;
    for (uint32_t h : hashes) {
        // level datasets wait for their level, unless something already replaced them (then their
        // bytes are in memory anyway)
        if (IsLevel(h) && !g_replaced.count((static_cast<uint64_t>(di) << 32) | h)) continue;
        Bytes ds;
        QueryPerformanceCounter(&t0);
        if (!ReadEntry(g_cur, "Datasets", h, ds)) continue;
        QueryPerformanceCounter(&t1);
        bytes += ds.size();
        const bool hit = ApplyLoose(ds);
        QueryPerformanceCounter(&t2);
        const double r = double(t1.QuadPart - t0.QuadPart) * 1000 / f.QuadPart, a = double(t2.QuadPart - t1.QuadPart) * 1000 / f.QuadPart;
        tRead += r, tApply += a;
        if (r + a > 50) LOG("resmod: TIMING dataset %08X %u bytes read %.0f ms apply %.0f ms%s", static_cast<unsigned>(h), static_cast<unsigned>(ds.size()), r, a, hit ? " (patched)" : "");
        if (!hit) continue;
        SetEntry("Datasets", h, ds, false);
        ++n;
    }
    LOG("resmod: TIMING small datasets: %u bytes, read %.0f ms, apply %.0f ms", static_cast<unsigned>(bytes), tRead, tApply);
    LOG("resmod: %u loose replacement(s), copied into %d dataset(s) now, levels' on load", static_cast<unsigned>(g_loose.size()), n);
}

// a replaced level also goes into the copy inside its dataset (the one the game loads); so does a
// replaced world model (same hash as its level: e.g. a map compiled with tools/mapc)
void SyncDataset(uint32_t hash, const Bytes* level, const char* section = "Levels") {
    Bytes ds;
    if (!ReadEntry(g_cur, "Datasets", hash, ds)) return;
    leveldata::Dataset d;
    if (!d.Parse(ds.data(), ds.size())) return;
    Bytes lv;
    if (!level) {
        if (!ReadEntry(g_cur, section, hash, lv)) return;
        level = &lv;
    }
    leveldata::DsEntry* e = d.Find(section, hash);
    if (!e || e->data == *level) return;
    e->data = *level;
    SetEntry("Datasets", hash, d.Build(), false);
}

void LoadLooseFrom(const std::string& root, const std::string& pack) {
    for (const Sec& s : g_orig) {
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA((root + s.name + "\\*.bin").c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) continue;
        do {
            std::string stem(fd.cFileName);
            stem = stem.substr(0, stem.size() - 4);
            uint32_t h = 0;
            char* end = nullptr;
            if (stem.size() == 8) h = strtoul(stem.c_str(), &end, 16);
            if (stem.size() != 8 || !end || *end) h = leveldata::Crc32Upper(stem.c_str());
            HANDLE fh = OpenRead(root + s.name + "\\" + fd.cFileName);
            if (fh == INVALID_HANDLE_VALUE) continue;
            Bytes b(GetFileSize(fh, nullptr));
            DWORD got = 0;
            if (!b.empty()) ReadFile(fh, b.data(), static_cast<DWORD>(b.size()), &got, nullptr);
            CloseHandle(fh);
            const bool isNew = g_cur[SecIndex(g_cur, s.name.c_str())].Find(h) < 0;
            SetEntry(s.name.c_str(), h, b, true);
            if (s.name != "Datasets") g_loose.insert({s.name, h});
            modcheck::Used(modcheck::kRes, s.name + "/" + stem, root + s.name + "\\" + fd.cFileName);
            LOG("resmod: %s/%s (%08X, %u bytes)%s%s%s", s.name.c_str(), fd.cFileName, static_cast<unsigned>(h), static_cast<unsigned>(b.size()),
                isNew ? " new" : "", pack.empty() ? "" : ", pack ", pack.c_str());
            if (s.name == "Levels") SyncDataset(h, &b);
            if (s.name == "Models") SyncDataset(h, &b, "Models");
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
}
// lowest priority first, so the higher roots' files replace theirs
void LoadLoose() {
    const std::vector<modroots::Root>& roots = modroots::Roots();
    for (size_t i = roots.size(); i-- > 0;) LoadLooseFrom(roots[i].mods + "res\\", roots[i].name);
}

void Build(const std::string& indexPath) {
    g_dataDir = indexPath.substr(0, indexPath.find_last_of("\\/") + 1);
    HANDLE h = OpenRead(indexPath);
    if (h == INVALID_HANDLE_VALUE) return;
    Bytes d(GetFileSize(h, nullptr));
    DWORD got = 0;
    ReadFile(h, d.data(), static_cast<DWORD>(d.size()), &got, nullptr);
    CloseHandle(h);
    if (!ParseIndex(d, g_orig)) {
        LOG("resmod: index.ind not understood, overlay off");
        return;
    }
    g_cur = g_orig;
    BuildIndex(g_cur);  // table offsets
    g_building = true;
    LoadLoose();
    const DWORD t0 = GetTickCount();
    for (Provider p : g_providers) p();
    const DWORD t1 = GetTickCount();
    PatchSmallDatasets();
    LOG("resmod: providers %lu ms, dataset copies %lu ms", static_cast<unsigned long>(t1 - t0), static_cast<unsigned long>(GetTickCount() - t1));
    g_building = false;
    g_index = BuildIndex(g_cur);
    g_ready = true;
    size_t n = 0;
    for (auto& a : g_arcs) n += a.second.items.size();
    LOG("resmod: index served (%u bytes, %u sections), %u overlay item(s)", static_cast<unsigned>(g_index.size()),
        static_cast<unsigned>(g_cur.size()), static_cast<unsigned>(n));
}

// ---------------------------------------------------------------- hooks
using ReadFile_t = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
using GetOvl_t = BOOL(WINAPI*)(HANDLE, LPOVERLAPPED, LPDWORD, BOOL);

uint64_t VirtualSize(const std::string& file) {
    if (file == "index.ind") return g_index.size();
    Arc& a = GetArc(file);
    return a.items.empty() ? a.realSize : a.vend;
}

// verbose log: which resource a read of an archive is for (lock held)
void VerboseRead(const std::string& file, uint64_t off, DWORD n, const char* how) {
    if (!verbose::On()) return;
    for (size_t si = 0; si < g_cur.size(); ++si) {
        const Sec& s = g_cur[si];
        if (ArcOf(s.name) != Lower(file)) continue;
        for (size_t k = 0; k < s.hash.size(); ++k)
            if (off >= s.off[k] && off < static_cast<uint64_t>(s.off[k]) + s.size[k]) {
                const bool repl = g_replaced.count((static_cast<uint64_t>(si) << 32) | s.hash[k]) != 0;
                // 0.54: each resource once (the same scripts, particle types and fonts were read and logged
                // tens of thousands of times: a 4 MB log)
                static std::set<uint64_t> seen;
                if (!seen.insert((static_cast<uint64_t>(si) << 32) | s.hash[k]).second) return;
                verbose::Log("resource", "%s/%08X  %u bytes (read @%u+%lu, %s)%s", s.name.c_str(), static_cast<unsigned>(s.hash[k]),
                             static_cast<unsigned>(s.size[k]), static_cast<unsigned>(off - s.off[k]), static_cast<unsigned long>(n), how,
                             repl ? "  [replaced]" : "");
                return;
            }
    }
    verbose::Log("resource", "%s @%llu+%lu (%s)", file.c_str(), static_cast<unsigned long long>(off), static_cast<unsigned long>(n), how);
}

// synchronous reads: the position is ours (the real one is kept clamped to the real file)
BOOL SyncRead(HANDLE h, const std::string& file, uint8_t* dst, DWORD n, LPDWORD read) {
    uint64_t& pos = g_pos[h];
    if (file != "index.ind") VerboseRead(file, pos, n, "sync");
    if (file == "index.ind") {
        const uint64_t k = pos < g_index.size() ? std::min<uint64_t>(n, g_index.size() - pos) : 0;
        if (k) std::memcpy(dst, g_index.data() + pos, static_cast<size_t>(k));
        pos += k;
        if (read) *read = static_cast<DWORD>(k);
        return TRUE;
    }
    Arc& a = GetArc(file);
    if (pos + n <= a.realSize || a.items.empty()) {
        DWORD got = 0;
        LARGE_INTEGER li;
        li.QuadPart = static_cast<LONGLONG>(pos);
        SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
        const BOOL ok = ReadFile(h, dst, n, &got, nullptr);
        pos += got;
        if (read) *read = got;
        return ok;
    }
    const uint64_t end = a.vend;
    const DWORD k = pos < end ? static_cast<DWORD>(std::min<uint64_t>(n, end - pos)) : 0;
    if (k) Fill(a, pos, dst, k);
    static int logged = 0;
    if (logged < 40) {
        ++logged;
        LOG("resmod: read %s @%08X+%u (overlay, sync)", a.file.c_str(), static_cast<unsigned>(pos), static_cast<unsigned>(n));
    }
    pos += k;
    if (read) *read = k;
    return TRUE;
}

DWORD WINAPI SetFilePointer_Hook(HANDLE h, LONG dist, PLONG high, DWORD method) {
    if (g_ready) {
        Lock lock;
        auto it = g_handles.find(h);
        if (it != g_handles.end()) {
            uint64_t& pos = g_pos[h];
            const int64_t d = high ? static_cast<int64_t>((static_cast<uint64_t>(static_cast<uint32_t>(*high)) << 32) | static_cast<uint32_t>(dist))
                                   : static_cast<int64_t>(dist);
            const int64_t base = method == FILE_BEGIN ? 0 : method == FILE_CURRENT ? static_cast<int64_t>(pos)
                                                                                 : static_cast<int64_t>(VirtualSize(it->second));
            const int64_t np = base + d;
            if (np < 0) {
                SetLastError(ERROR_NEGATIVE_SEEK);
                return INVALID_SET_FILE_POINTER;
            }
            pos = static_cast<uint64_t>(np);
            if (high) *high = static_cast<LONG>(pos >> 32);
            SetLastError(NO_ERROR);
            return static_cast<DWORD>(pos);
        }
    }
    return SetFilePointer(h, dist, high, method);
}

BOOL WINAPI ReadFile_Hook(HANDLE h, LPVOID buf, DWORD n, LPDWORD read, LPOVERLAPPED ov) {
    if (g_ready && !ov) {
        Lock lock;
        auto it = g_handles.find(h);
        if (it != g_handles.end()) return SyncRead(h, it->second, static_cast<uint8_t*>(buf), n, read);
    }
    if (g_ready && ov) {
        Lock lock;
        auto it = g_handles.find(h);
        if (it != g_handles.end()) {
            const uint64_t off = ov->Offset | (static_cast<uint64_t>(ov->OffsetHigh) << 32);
            uint8_t* dst = static_cast<uint8_t*>(buf);
            bool serve = false;
            if (it->second != "index.ind") VerboseRead(it->second, off, n, "async");
            if (it->second == "index.ind") {
                std::memset(dst, 0, n);
                if (off < g_index.size()) std::memcpy(dst, g_index.data() + off, static_cast<size_t>(std::min<uint64_t>(n, g_index.size() - off)));
                serve = true;
            } else {
                Arc& a = GetArc(it->second);
                if (off + n > a.realSize && !a.items.empty()) {
                    Fill(a, off, dst, n);
                    serve = true;
                    static int logged = 0;
                    if (logged < 40) {
                        ++logged;
                        LOG("resmod: read %s @%08X+%u (overlay)", a.file.c_str(), static_cast<unsigned>(off), static_cast<unsigned>(n));
                    }
                }
            }
            if (serve) {
                ov->Internal = 0;
                ov->InternalHigh = n;
                if (read) *read = n;
                if (ov->hEvent) SetEvent(ov->hEvent);
                g_served.insert(ov);
                return TRUE;
            }
        }
    }
    return ReadFile(h, buf, n, read, ov);
}

BOOL WINAPI GetOverlappedResult_Hook(HANDLE h, LPOVERLAPPED ov, LPDWORD got, BOOL wait) {
    {
        Lock lock;
        auto it = g_served.find(ov);
        if (it != g_served.end()) {
            g_served.erase(it);
            if (got) *got = static_cast<DWORD>(ov->InternalHigh);
            return TRUE;
        }
    }
    return GetOverlappedResult(h, ov, got, wait);
}

// 0x66A7C0: loader->FindSection(name), thiscall; the loader keeps the index at +0x34
using FindSec_t = void*(__thiscall*)(void*, void*);
FindSec_t oFindSec = nullptr;
void* __fastcall FindSec_Hook(void* self, void*, void* name) {
    if (!g_gameIndex && g_ready) {
        uint8_t* buf = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(self) + 0x34);
        if (buf && !IsBadReadPtr(buf, g_index.size()) && std::memcmp(buf, g_index.data(), g_index.size()) == 0) {
            Lock lock;
            g_gameIndex = buf;
            LOG("resmod: the game's index is at %p", static_cast<void*>(buf));
        } else {
            static int miss = 0;
            if (miss++ < 3) LOG("resmod: loader index %p doesn't match the served one", static_cast<void*>(buf));
        }
    }
    return oFindSec(self, name);
}

}  // namespace

// ---------------------------------------------------------------- public
void OnOpen(const char* path, void* handle) {
    if (!g_csInit || !path || handle == INVALID_HANDLE_VALUE) return;
    const std::string file = FileOf(path);
    if (file == "index.ind") {
        if (!g_ready) {
            Lock lock;
            Build(path);
        }
        if (g_ready) {
            Lock lock;
            g_handles[handle] = file;
            g_pos[handle] = 0;
        }
    } else if (file.size() > 4 && file.compare(file.size() - 4, 4, ".arc") == 0) {
        Lock lock;
        g_handles[handle] = file;
        g_pos[handle] = 0;
    }
}

bool Ready() { return g_ready; }

bool ReadOriginal(const char* section, uint32_t hash, Bytes& out) {
    if (!g_csInit) return false;
    std::string path;
    uint32_t off = 0, size = 0;
    {
        Lock lock;
        const int si = SecIndex(g_orig, section);
        if (si < 0) return false;
        const int k = g_orig[si].Find(hash);
        if (k < 0) return false;
        path = PathOf(ArcOf(g_orig[si].name));
        off = g_orig[si].off[k];
        size = g_orig[si].size[k];
    }
    // read outside the lock (this can be megabytes, from a worker thread) with a handle of our own
    HANDLE h = OpenRead(path);
    if (h == INVALID_HANDLE_VALUE) return false;
    out.resize(size);
    const bool ok = ReadAt(h, off, out.data(), size);
    CloseHandle(h);
    return ok;
}
bool ReadCurrent(const char* section, uint32_t hash, Bytes& out) {
    if (!g_csInit) return false;
    Lock lock;
    return ReadEntry(g_cur, section, hash, out);
}
bool Exists(const char* section, uint32_t hash) {
    if (!g_csInit) return false;
    Lock lock;
    const int si = SecIndex(g_cur, section);
    return si >= 0 && g_cur[si].Find(hash) >= 0;
}
bool IsReplaced(const char* section, uint32_t hash) {
    if (!g_csInit) return false;
    Lock lock;
    const int si = SecIndex(g_cur, section);
    return si >= 0 && g_replaced.count((static_cast<uint64_t>(si) << 32) | hash);
}

bool Replace(const char* section, uint32_t hash, const Bytes& data) {
    if (!g_csInit) return false;
    Lock lock;
    if (std::strcmp(section, "Datasets") == 0 && !g_loose.empty()) {
        Bytes ds = data;
        if (ApplyLoose(ds)) {
            g_lazyItem.erase(hash);
            if (!SetEntry(section, hash, ds, false)) return false;
            LOG("resmod: Datasets/%08X replaced (%u bytes, with the loose replacements)", static_cast<unsigned>(hash), static_cast<unsigned>(ds.size()));
            return true;
        }
    }
    g_lazyItem.erase(hash);
    if (!SetEntry(section, hash, data, false)) return false;
    if (std::strcmp(section, "Levels") == 0) SyncDataset(hash, &data);
    LOG("resmod: %s/%08X replaced (%u bytes)", section, static_cast<unsigned>(hash), static_cast<unsigned>(data.size()));
    return true;
}

bool Revert(const char* section, uint32_t hash) {
    if (!g_csInit) return false;
    Lock lock;
    // a loose file stays in force (its bytes are what "original" means for the session)
    if (g_loose.count({section, hash})) return true;
    if (!RevertEntry(section, hash)) return false;
    if (std::strcmp(section, "Levels") == 0 || std::strcmp(section, "Datasets") == 0) {
        RevertEntry("Datasets", hash);  // its level's loose copies go back in when it loads
        g_lazyItem.erase(hash);
    }
    return true;
}

void PrepareLevel(uint32_t hash) {
    if (!g_csInit || !g_ready) return;
    Lock lock;
    if (g_loose.empty()) return;
    const int di = SecIndex(g_cur, "Datasets");
    if (di < 0 || g_cur[di].Find(hash) < 0) return;
    const uint64_t key = (static_cast<uint64_t>(di) << 32) | hash;
    if (g_replaced.count(key)) return;  // patched already (small datasets, replaced levels, ours)
    Bytes ds;
    if (!ReadEntry(g_cur, "Datasets", hash, ds) || !ApplyLoose(ds)) return;
    if (!SetEntry("Datasets", hash, ds, false)) return;
    g_lazyItem[hash] = g_itemOf[key];
    g_lazy.push_back(hash);
    LOG("resmod: level dataset %08X gets the loose replacements (%u bytes)", static_cast<unsigned>(hash), static_cast<unsigned>(ds.size()));
    // free the copies of levels left two loads ago (nobody else replaced them since)
    while (g_lazy.size() > 2) {
        const uint32_t old = g_lazy.front();
        g_lazy.erase(g_lazy.begin());
        auto it = g_lazyItem.find(old);
        if (it == g_lazyItem.end() || old == hash) continue;
        auto cur = g_itemOf.find((static_cast<uint64_t>(di) << 32) | old);
        if (cur != g_itemOf.end() && cur->second == it->second) RevertEntry("Datasets", old);
        g_lazyItem.erase(it);
    }
}

void AddProvider(Provider p) { g_providers.push_back(p); }

bool Reserve(const char* section, uint32_t hash, const Bytes& data) {
    if (!g_building) return false;
    return SetEntry(section, hash, data, true);
}
bool ReplaceLikeLoose(const char* section, uint32_t hash, const Bytes& data) {
    if (!g_building || g_loose.count({section, hash})) return false;
    if (!SetEntry(section, hash, data, false)) return false;
    g_loose.insert({section, hash});
    return true;
}

void Install() {
    if (!g_cfg.mods) return;
    InitializeCriticalSection(&g_cs);
    g_csInit = true;
    g_gameDir = ConfigPath();
    g_gameDir = g_gameDir.substr(0, g_gameDir.find_last_of("\\/") + 1);
    int n = 0;
    n += patch::RedirectIndirectCall(0x6CAE9A, 0x869064, reinterpret_cast<void*>(&ReadFile_Hook));
    n += patch::RedirectIndirectCall(0x6CAF8A, 0x869064, reinterpret_cast<void*>(&ReadFile_Hook));
    n += patch::RedirectIndirectCall(0x6CAEF5, 0x8690CC, reinterpret_cast<void*>(&GetOverlappedResult_Hook));
    n += patch::RedirectIndirectCall(0x6CB008, 0x8690CC, reinterpret_cast<void*>(&GetOverlappedResult_Hook));
    n += patch::RedirectIndirectCall(0x70DB13, 0x869064, reinterpret_cast<void*>(&ReadFile_Hook));
    n += patch::RedirectIndirectCall(0x70DBEF, 0x869110, reinterpret_cast<void*>(&SetFilePointer_Hook));
    n += patch::RedirectIndirectCall(0x70DC94, 0x869110, reinterpret_cast<void*>(&SetFilePointer_Hook));
    oFindSec = reinterpret_cast<FindSec_t>(patch::Detour(0x66A7C0, "55 8B EC 83 EC 28", reinterpret_cast<void*>(&FindSec_Hook)));
    LOG("resmod: resource overlay %s (%d/7 read sites, index %s)", n == 7 ? "ready" : "PARTIAL", n, oFindSec ? "tracked" : "NOT tracked");
}

}  // namespace resmod
