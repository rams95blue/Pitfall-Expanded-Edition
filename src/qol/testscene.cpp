// The test map's cast: characters from other levels scattered around the gym, to test jiggle
// bones, animations and the object editor on many skeletons at once.
//
// Nothing is shipped: at start-up a worker thread reads the gym and the source levels from the
// player's own archives (resmod), copies each cast member's instance record into the gym's level
// file (renamed "EE_<name>", placed at a random spot around the spawn point) and the resources
// it needs (leveldata::Closure: model, skeleton, animations, textures, sounds, QuickData...) into
// the gym's dataset, then replaces both (resmod::Replace), so the next time the gym loads they're
// there. A member is skipped when its record refers to other instances of its level (penguins
// need their nest, bush ninjas their bushes, the explorer a treasure idol: the game dereferences
// those without checking) or when one of its resources exists in the gym with other contents in a
// section where that matters (QuickData tables, models, skeletons, animations, scripts).
//
// [TestMap] Cast=1 (default) turns it on; Enemies=1 adds the ones that shoot or throw at Harry;
// Seed= fixes the scatter (0 = new spots every start).
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "leveldata.h"
#include "resmod.h"
#include "runway.h"
#include "testscene.h"

namespace mapedit { void BuildUserDatasets(); }

namespace testscene {
namespace {

using leveldata::Bytes;

struct Member {
    const char* level;     // source level name, or its 8-hex hash
    const char* instance;  // its instance name there
    bool shooter;          // throws or shoots at Harry (only with [TestMap] Enemies=1)
};
// Characters whose records stand alone, picked for their secondary bones (tails, ears, hair,
// ponytails, cloth: see jiggle.cpp) and variety.
const Member kCast[] = {
    {"b05", "HowlerMonkey01", false}, {"a70", "MegaMonkeyParent01", false}, {"a70", "MegaMonkeyChild01", false},
    {"b05", "micay", false},          {"b05", "chief", false},              {"m05", "Leech", false},
    {"m05", "Bernard", false},        {"a04", "YoYoMonkey02", false},       {"b05", "BasicPorcupine01", true},
    {"a62", "PuscaMinion01", true},   {"b09", "RenegadeNative01", true},    {"5511c46c", "Mole01", true},
    {"s51", "SnowBowler01", true},
    // 0.23: more of the cast (records found standalone by a scan of every level)
    {"05aa726c", "Butterfly01", false},   {"9f499b32", "BasicCroc01", false},
    {"0081082c", "AmbientSpider01", false}, {"08e3c641", "AmbientTucoTuco01", false},
    // (BasicPenguin12 crashes the gym after its setup: penguins need their nest)
    {"70ebfca3", "YoYoMonkey03", false},
    // (Explorer01 crashes the gym at 0x48349D: it needs a treasure idol)
    // (WackATuco01 crashes the gym: it needs its minigame)
    {"0af1ccff", "BasicNative02", true},  {"0dde5470", "BasicScorp1", true},   {"e411440a", "OlympicBomberman01", true},
    {"0dde5470", "PitMonster02", true},
};
const char* const kHard[] = {"QuickDatas", "Characters", "Models", "Animations", "Scripts", "ParticleTypes"};
const float kCenter[3] = {7.3f, 94.9f, 3.0f};  // the gym's spawn point

struct Placed {
    std::string cls;
    uint16_t version;
    Bytes rec;   // renamed, position patched per scatter
    std::string name;
};

CRITICAL_SECTION g_cs;
volatile LONG g_state = 0;  // 0 idle, 1 building, 2 ready, 3 failed
std::string g_status = "waiting for the archives";
leveldata::Dataset g_ds;    // gym + the cast's resources
Bytes g_baseLevel;          // gym level file before the cast
std::vector<Placed> g_placed;
Bytes g_runway;             // the bhop runway's platform record (runway.cpp), empty if not made
uint32_t g_seed = 0;
const uint32_t kGym = 0xE9809967;

uint32_t LevelHash(const char* s) {
    if (std::strlen(s) == 8) {
        char* end = nullptr;
        const unsigned long v = strtoul(s, &end, 16);
        if (end && !*end) return static_cast<uint32_t>(v);
    }
    return leveldata::Crc32Upper(s);
}

bool IsHard(const std::string& s) {
    for (const char* h : kHard)
        if (s == h) return true;
    return false;
}

uint32_t Rand(uint32_t& s) {
    s = s * 1664525u + 1013904223u;
    return s >> 8;
}

// level file = base + the cast at fresh spots
Bytes Compose(uint32_t seed) {
    leveldata::LevelFile lv;
    if (!lv.Parse(g_baseLevel.data(), g_baseLevel.size())) return {};
    const size_t n = g_placed.size();
    for (size_t i = 0; i < n; ++i) {
        Placed& p = g_placed[i];
        const float a = (static_cast<float>(i) + (Rand(seed) % 1000) / 1600.0f) / static_cast<float>(n) * 6.2832f;
        const float r = 12.0f + (Rand(seed) % 1000) / 1000.0f * (n > 10 ? 30.0f : 12.0f);  // clear of the spawn point
        const float pos[3] = {kCenter[0] + r * std::cos(a), kCenter[1] + r * std::sin(a), kCenter[2]};
        const long po = leveldata::PositionAfterName(p.rec);
        if (po >= 0) std::memcpy(p.rec.data() + po, pos, 12);
        leveldata::Group* g = lv.Find(p.cls.c_str());
        if (!g) {
            leveldata::Group ng;
            ng.cls = p.cls;
            ng.version = p.version;
            lv.groups.push_back(ng);
            g = &lv.groups.back();
        }
        if (leveldata::FindRecord(*g, leveldata::Crc32Upper(p.name.c_str())) >= 0) continue;  // a saved gym has it already
        g->data.insert(g->data.end(), p.rec.begin(), p.rec.end());
        ++g->count;
    }
    if (!g_runway.empty())
        if (leveldata::Group* g = lv.Find("EIGamePlatform"))
            if (leveldata::FindRecord(*g, leveldata::Crc32Upper(runway::kRecordName)) < 0) {
                g->data.insert(g->data.end(), g_runway.begin(), g_runway.end());
                ++g->count;
            }
    return lv.Build();
}

bool Publish(uint32_t seed) {
    Bytes level = Compose(seed);
    if (level.empty()) return false;
    leveldata::DsEntry* e = g_ds.Find("Levels", kGym);
    if (!e) return false;
    e->data = level;
    const Bytes ds = g_ds.Build();
    const bool ok = resmod::Replace("Datasets", kGym, ds) && resmod::Replace("Levels", kGym, level);
    LOG("testscene: gym published (%u characters, level %u bytes, dataset %u bytes, seed %u)%s", static_cast<unsigned>(g_placed.size()),
        static_cast<unsigned>(level.size()), static_cast<unsigned>(ds.size()), seed, ok ? "" : " FAILED");
    return ok;
}

void Build() {
    Bytes dsb, lvb;
    // a map compiled with tools/mapc (Game\mods\res\Models\gym.bin) brings its own objects
    char model[MAX_PATH];
    std::snprintf(model, sizeof(model), "%s", ConfigPath());
    if (char* s = std::strrchr(model, '\\')) std::snprintf(s + 1, sizeof(model) - static_cast<size_t>(s + 1 - model), "mods\\res\\Models\\gym.bin");
    if (GetFileAttributesA(model) != INVALID_FILE_ATTRIBUTES) {
        g_status = "compiled map in mods\\res: no cast";
        g_state = 3;
        LOG("testscene: a compiled test map is installed (mods\\res\\Models\\gym.bin), no cast added");
        return;
    }
    if (!resmod::ReadCurrent("Datasets", kGym, dsb) || !g_ds.Parse(dsb.data(), dsb.size()) || !resmod::ReadCurrent("Levels", kGym, lvb)) {
        g_status = "gym not found in the archives";
        g_state = 3;
        return;
    }
    g_baseLevel = lvb;
    std::set<std::pair<std::string, uint32_t>> have;
    for (const auto& s : g_ds.sections)
        for (const auto& e : s.entries) have.insert({s.name, e.hash});
    int added = 0, skipped = 0;
    size_t bytes = 0;
    const bool shooters = GetPrivateProfileIntA("TestMap", "Enemies", 0, ConfigPath()) != 0;
    for (const Member& m : kCast) {
        if (m.shooter && !shooters) continue;
        const uint32_t lh = LevelHash(m.level);
        Bytes sd, sl;
        leveldata::Dataset src;
        leveldata::LevelFile slv;
        if (!resmod::ReadOriginal("Datasets", lh, sd) || !src.Parse(sd.data(), sd.size()) || !resmod::ReadOriginal("Levels", lh, sl) ||
            !slv.Parse(sl.data(), sl.size())) {
            LOG("testscene: %s: level not readable", m.level);
            ++skipped;
            continue;
        }
        Bytes rec;
        const leveldata::Group* from = nullptr;
        for (const auto& g : slv.groups) {
            rec = leveldata::TakeNamedRecord(g, m.instance);
            if (!rec.empty()) {
                from = &g;
                break;
            }
        }
        if (!from || leveldata::PositionAfterName(rec) < 0) {
            LOG("testscene: %s/%s: record not found", m.level, m.instance);
            ++skipped;
            continue;
        }
        if (leveldata::ReferencesOthers(slv, rec)) {
            LOG("testscene: %s/%s: refers to other instances of its level, skipped", m.level, m.instance);
            ++skipped;
            continue;
        }
        const std::vector<leveldata::ResRef> need = leveldata::Closure(src, rec, lh);
        bool clash = false;
        for (const auto& r : need) {
            if (!IsHard(r.sec->name) || !have.count({r.sec->name, r.ent->hash})) continue;
            const leveldata::DsEntry* cur = g_ds.Find(r.sec->name.c_str(), r.ent->hash);
            if (cur && cur->data != r.ent->data) {
                LOG("testscene: %s/%s: %s/%08X differs from the gym's, skipped", m.level, m.instance, r.sec->name.c_str(),
                    static_cast<unsigned>(r.ent->hash));
                clash = true;
                break;
            }
        }
        if (clash) {
            ++skipped;
            continue;
        }
        size_t add = 0;
        for (const auto& r : need) {
            if (!have.insert({r.sec->name, r.ent->hash}).second) continue;
            g_ds.Put(r.sec->name.c_str(), r.ent->hash, r.ent->data, r.ent->extra);
            add += r.ent->data.size();
        }
        Placed p;
        p.cls = from->cls;
        p.version = from->version;
        p.name = std::string("EE_") + m.instance;
        p.rec = leveldata::RenameRecord(rec, p.name.c_str(), kCenter);
        g_placed.push_back(std::move(p));
        bytes += add;
        ++added;
        LOG("testscene: %s from %s (%s), %u resources, +%u bytes", m.instance, m.level, from->cls.c_str(), static_cast<unsigned>(need.size()),
            static_cast<unsigned>(add));
    }
    // the bhop runway: our own model on a copy of the gym's first platform
    {
        leveldata::LevelFile lv;
        const leveldata::Group* g = lv.Parse(g_baseLevel.data(), g_baseLevel.size()) ? lv.Find("EIGamePlatform") : nullptr;
        const size_t sz = g && g->count && g->data.size() % g->count == 0 ? g->data.size() / g->count : 0;  // unnamed, same-size records
        if (sz && sz <= g->data.size()) g_runway = runway::Record(Bytes(g->data.begin(), g->data.begin() + static_cast<long>(sz)));
        if (!g_runway.empty()) {
            g_ds.Put("Models", runway::ModelHash(), runway::Model());
            runway::SetPresent(true);
            LOG("testscene: bhop runway added (%u-byte platform record)", static_cast<unsigned>(sz));
        } else {
            LOG("testscene: the gym's platform record isn't as expected: no bhop runway");
        }
    }
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%d characters in the test map (%d skipped), +%u KB", added, skipped, static_cast<unsigned>(bytes / 1024));
    g_status = buf;
    if ((!added && g_runway.empty()) || !Publish(g_seed)) {
        g_state = 3;
        return;
    }
    g_state = 2;
}

DWORD WINAPI Worker(void*) {
    for (int i = 0; i < 1200 && !resmod::Ready(); ++i) Sleep(100);
    if (!resmod::Ready()) {
        g_status = "resource overlay off";
        g_state = 3;
        return 0;
    }
    g_state = 1;
    g_status = "building";
    const DWORD t0 = GetTickCount();
    EnterCriticalSection(&g_cs);
    Build();
    LeaveCriticalSection(&g_cs);
    LOG("testscene: %s (%lu ms)", g_status.c_str(), static_cast<unsigned long>(GetTickCount() - t0));
    mapedit::BuildUserDatasets();  // new maps use this dataset (the cast's resources included)
    return 0;
}

DWORD WINAPI UserMapsOnly(void*) {
    for (int i = 0; i < 1200 && !resmod::Ready(); ++i) Sleep(100);
    if (resmod::Ready()) mapedit::BuildUserDatasets();
    return 0;
}

}  // namespace

const char* Status() { return g_status.c_str(); }
bool Ready() { return g_state == 2; }

// new spots for everyone (takes effect when the gym loads next)
bool Reshuffle() {
    if (g_state != 2) return false;
    EnterCriticalSection(&g_cs);
    g_seed = g_seed * 747796405u + 2891336453u;
    const bool ok = Publish(g_seed);
    LeaveCriticalSection(&g_cs);
    return ok;
}

// the gym level without the cast (what a saved gym must contain, the cast is added back on load)
bool IsCastName(const char* name) { return name && std::strncmp(name, "EE_", 3) == 0; }

std::vector<CastRecord> Cast() {
    std::vector<CastRecord> out;
    if (g_state != 2) return out;
    EnterCriticalSection(&g_cs);
    for (const Placed& p : g_placed) out.push_back({p.cls, p.name, p.version, p.rec});
    LeaveCriticalSection(&g_cs);
    return out;
}

bool GymDataset(std::vector<uint8_t>& out) {
    if (g_state != 2) return false;
    EnterCriticalSection(&g_cs);
    out = g_ds.Build();
    LeaveCriticalSection(&g_cs);
    return true;
}

bool Rebase(const std::vector<uint8_t>& level) {
    if (g_state != 2) return false;
    EnterCriticalSection(&g_cs);
    g_baseLevel = level;
    const bool ok = Publish(g_seed);
    LeaveCriticalSection(&g_cs);
    return ok;
}

void Install() {
    InitializeCriticalSection(&g_cs);
    if (!g_cfg.mods || !GetPrivateProfileIntA("TestMap", "Cast", 1, ConfigPath())) {
        g_status = "off ([TestMap] Cast=0)";
        // new maps still need their datasets
        CloseHandle(CreateThread(nullptr, 0, UserMapsOnly, nullptr, 0, nullptr));
        return;
    }
    g_seed = static_cast<uint32_t>(GetPrivateProfileIntA("TestMap", "Seed", 0, ConfigPath()));
    if (!g_seed) g_seed = GetTickCount() | 1;
    CloseHandle(CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr));
}

}  // namespace testscene
