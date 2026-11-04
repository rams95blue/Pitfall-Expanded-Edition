// Level exits (campaigns, and exits drawn into game levels): trigger_changelevel boxes from the Map
// Editor. A level's exits are in exits\<level hash>.txt in a mod folder or pack (written by the
// editor's "Build into the level" and by the launcher's campaigns), or come from the map source of a
// new-map slot (mapedit WorldExits). When Harry's feet go into an exit's box the level it names is
// loaded, and Harry put at the arrival point it names there (when that level's exits list it).
// An exit only fires once Harry has been outside every exit since the level loaded (arriving in one
// doesn't bounce him straight back).
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../core/log.h"
#include "../core/modroots.h"
#include "../mapcore/compile.h"

namespace levels {
void Request(const char* name);
uint32_t Hash(const char* name);
bool InLevel();
long LoadCount();
}  // namespace levels
namespace dev { void GoToAfterLoad(const char* map, const float* pos); }
namespace mapedit { bool WorldExits(uint32_t levelHash, std::vector<mapcore::Exit>& exits, std::vector<mapcore::Spawn>& spawns); }

namespace exits {
namespace {

std::vector<mapcore::Exit> g_exits;
std::vector<mapcore::Spawn> g_spawns;
uint32_t g_level = 0;
long g_load = -1;
bool g_armed = false;
DWORD g_fired = 0;

bool ReadText(const std::string& path, std::string& out) {
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const DWORD n = GetFileSize(f, nullptr);
    out.resize(n);
    DWORD got = 0;
    const bool ok = n == 0 || (ReadFile(f, &out[0], n, &got, nullptr) && got == n);
    CloseHandle(f);
    return ok;
}

// a level's exits and arrival points: its exits file (the highest-priority mod root has it), else
// its map source when it is a new-map slot
bool Load(uint32_t level, std::vector<mapcore::Exit>& ex, std::vector<mapcore::Spawn>& sp) {
    char rel[40];
    std::snprintf(rel, sizeof(rel), "exits\\%08x.txt", static_cast<unsigned>(level));
    for (const modroots::Root& r : modroots::Roots()) {
        std::string t;
        if (ReadText(r.mods + rel, t)) {
            mapcore::ParseExits(t, ex, sp);
            return true;
        }
    }
    return mapedit::WorldExits(level, ex, sp);
}

uint32_t CurrentLevel() {
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (mgr < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(mgr + 0x1C), 4)) return 0;
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (lvl < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(lvl + 0xC), 4)) return 0;
    return *reinterpret_cast<const uint32_t*>(lvl + 0xC);
}

}  // namespace

// every frame Harry runs (dev.cpp RunState_H)
void Tick(void* harry) {
    if (!harry || !levels::InLevel()) return;
    if (levels::LoadCount() != g_load) {
        g_load = levels::LoadCount();
        g_level = CurrentLevel();
        g_exits.clear(), g_spawns.clear();
        if (g_level && Load(g_level, g_exits, g_spawns) && (!g_exits.empty() || !g_spawns.empty()))
            LOG("exits: %08X has %zu exit(s), %zu arrival point(s)", static_cast<unsigned>(g_level), g_exits.size(), g_spawns.size());
        g_armed = false;
    }
    if (g_exits.empty()) return;
    const uintptr_t h = reinterpret_cast<uintptr_t>(harry);
    if (IsBadReadPtr(reinterpret_cast<void*>(h + 0x870), 12)) return;
    const float* p = reinterpret_cast<const float*>(h + 0x870);  // the feet
    const mapcore::Exit* in = nullptr;
    for (const mapcore::Exit& x : g_exits)
        if (p[0] >= x.lo[0] && p[0] <= x.hi[0] && p[1] >= x.lo[1] && p[1] <= x.hi[1] && p[2] >= x.lo[2] - 0.5f && p[2] <= x.hi[2]) in = &x;
    if (!in) {
        g_armed = true;
        return;
    }
    if (!g_armed || GetTickCount() - g_fired < 3000) return;
    g_armed = false, g_fired = GetTickCount();
    const std::string to = in->map, spawn = in->spawn;
    if (!spawn.empty()) {
        std::vector<mapcore::Exit> tx;
        std::vector<mapcore::Spawn> ts;
        if (Load(levels::Hash(to.c_str()), tx, ts))
            for (const mapcore::Spawn& s : ts)
                if (_stricmp(s.name.c_str(), spawn.c_str()) == 0) {
                    LOG("exits: to %s, arriving at %s (%.1f %.1f %.1f)", to.c_str(), spawn.c_str(), s.pos[0], s.pos[1], s.pos[2]);
                    float at[3] = {s.pos[0], s.pos[1], s.pos[2] + 0.3f};
                    dev::GoToAfterLoad(to.c_str(), at);
                    return;
                }
        LOG("exits: to %s (its arrival point %s isn't known: the level's own start)", to.c_str(), spawn.c_str());
    } else {
        LOG("exits: to %s", to.c_str());
    }
    levels::Request(to.c_str());
}

}  // namespace exits
