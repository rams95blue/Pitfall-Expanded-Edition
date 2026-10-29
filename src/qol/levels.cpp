// Loading any map by name: the test map ("gym", the developers' flat jump-distance gym that ships in
// levels.arc) from the book menu and F1, and every other map from F1 (Gameplay > Maps).
//
// The script native LoadLevel (6:91, 0x53E0E0) only files a request on the game object 0x917028:
// RequestLevel (0x5ED5D0, thiscall(levelHash, byte flag), ret 8) sets +0xA0 = 1, +0xA4 = the level's
// resource hash (CRC32 of the upper-cased name, as in levels.arc) and +0xA8 = flag; the game's
// update picks it up and runs its normal loading screen. Requests made from the menus are queued
// and filed from the game thread (input poll).
#include <windows.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../core/loadprof.h"
#include "../core/log.h"
#include "diag.h"
#include "protolevels.h"
#include "resmod.h"
#include "../core/patch.h"
#include "../core/verbose.h"

namespace bookmenu { bool FrontEndNewGame(const char* level); bool HasBook(); void ForgetBook(); }

namespace enginemem { void Log(const char* when); }

namespace postfx { bool InCutscene(); }
namespace levels {
const char* NameOf(uint32_t hash);
bool InLevel();
uint32_t Hash(const char* name);
namespace {

uint32_t Crc32Upper(const char* s) {
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; ++s) {
        c ^= static_cast<uint8_t>(std::toupper(static_cast<unsigned char>(*s)));
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}
// a level's resource hash: CRC32 of the upper-cased name, or "#47508760" for a level whose name is
// not known (the unused ones in levels.arc are only there under their hashes)
uint32_t HashOf(const char* name) {
    if (name && name[0] == '#') return static_cast<uint32_t>(std::strtoul(name + 1, nullptr, 16));
    return Crc32Upper(name);
}

using Request_t = void(__thiscall*)(void*, uint32_t, int);
const auto RequestLevel_Orig = reinterpret_cast<Request_t>(0x5ED5D0);
void* const kGame = reinterpret_cast<void*>(0x917028);

volatile LONG g_pending = 0;
char g_name[32];
volatile LONG g_redirect = 0;  // front end: the next level the game asks for becomes g_name
Request_t oRequest;

DWORD g_loadStart = 0;
DWORD g_loadEnd = 0;  // when the last level load finished
volatile LONG g_loads = 0;  // level loads finished
uint32_t g_loadHash = 0;
void __fastcall Request_H(void* self, void*, uint32_t hash, int flag) {
    if (InterlockedExchange(&g_redirect, 0)) {
        LOG("levels: new game: %08X -> \"%s\"", static_cast<unsigned>(hash), g_name);
        hash = HashOf(g_name);
    }
    verbose::Log("level", "request %08X %s (flag %d)", static_cast<unsigned>(hash), NameOf(hash), flag);
    oRequest(self, hash, flag);
}

// World::LoadLevel (0x5EBA90, world.cpp, thiscall(hash, flag), ret 8): what a new game calls for its
// first map (A02 = 99885996, from 0x5EB9E5); requests (above) end up here too
Request_t oWorldLoad;
void __fastcall WorldLoad_H(void* self, void*, uint32_t hash, int flag) {
    if (InterlockedExchange(&g_redirect, 0)) {
        LOG("levels: new game: first map %08X -> \"%s\"", static_cast<unsigned>(hash), g_name);
        hash = HashOf(g_name);
    }
    enginemem::Log(NameOf(hash));
    bookmenu::ForgetBook();  // the front end's book goes away with the load
    const DWORD t0 = GetTickCount();
    protolevels::BeforeLoad(hash);  // the Xbox prototype's version of a level in, or the PC's back
    resmod::PrepareLevel(hash);
    const DWORD t1 = GetTickCount();
    verbose::Log("level", "load %08X %s (flag %d); dataset copies %lu ms", static_cast<unsigned>(hash), NameOf(hash), flag,
                 static_cast<unsigned long>(t1 - t0));
    char what[96];
    snprintf(what, sizeof(what), "loading %s", NameOf(hash));
    loadprof::Start(what);
    oWorldLoad(self, hash, flag);
    g_loadStart = t0;
    g_loadHash = hash;
}

}  // namespace

// Every map name found in levels.arc (51 of its 90 resources; the rest are other resource kinds or
// names not guessed yet), in the order the story reaches them (from the level scripts' exits and
// the walkthrough's chapters; minigames and the test map last). Titles: the developers' own names
// from the LevelRegion strings of the level QuickData (levels.qdp).
extern const char* const kKnown[] = {"a02", "a03", "a100", "a70", "a01", "a50", "a04", "a202", "m05", "a63", "a14", "a05", "a55", "b03", "b01", "b52", "b60", "b05", "b62", "b09", "b15", "s50", "s51", "s57", "s58", "c06", "c07", "c09", "c02", "c01", "c53", "s13", "s14", "s04", "s01", "s19", "s06", "s60", "m01", "b70", "b63", "b04", "a17", "a53", "a62", "o01", "o02", "o03", "o04", "o05", "gym"};
extern const char* const kTitle[] = {"a02  Ruins of El Dorado (opening)",
    "a03  Crash Site",
    "a100  Jungle Valley",
    "a70  Punchau Shrine",
    "a01  Chameleon Temple (plane cockpit)",
    "a50  Native Jungle",
    "a04  Altar of Huitaca",
    "a202  The Great Tree",
    "m05  Bittenbinder's Camp",
    "a63  Mouth of Inti",
    "a14  Battered Bridge",
    "a05  Mama-Oullo Tower",
    "a55  Jungle Trail",
    "b03  Flooded Monkey Courtyard",
    "b01  Monkey Temple",
    "b52  Twin Villages",
    "b60  Turtle Battleground",
    "b05  Native Village",
    "b62  Butterfly Glade",
    "b09  Renegade Stronghold",
    "b15  Renegade Outpost",
    "s50  Penguin Cave",
    "s51  Snowy Canyon",
    "s57  Cavern Lake",
    "s58  Mountain Sled Run",
    "c06  Underground River",
    "c07  Abandoned Cavern",
    "c09  Crystal Cavern",
    "c02  Eyes of Doom",
    "c01  Scorpion Temple",
    "c53  Mountain Overlook",
    "s13  Cold Cave",
    "s14  Spinja Cave",
    "s04  Viracocha Ruins",
    "s01  Penguin Temple",
    "s19  Valley of the Spirits",
    "s06  Copacanti Lake",
    "s60  Ekkeko Ice Cavern",
    "m01  Hidden Temple",
    "b70  Flooded Cave",
    "b63  St. Claire's Excavation Camp",
    "b04  St. Claire's Excavation Camp (inside)",
    "a17  Fire-bombed Temple",
    "a53  Gates of El Dorado",
    "a62  Ancient El Dorado",
    "o01  Whack-a-Tuco (minigame)",
    "o02  Raft Bowling (minigame)",
    "o03  KaBOOM! (minigame)",
    "o04  Ice Race (minigame)",
    "o05  Tuco Shoot (minigame)",
    "gym  Test map (developers)"};
extern const int kKnownCount = sizeof(kKnown) / sizeof(kKnown[0]);

// Levels in levels.arc that no script loads: development versions and cut areas, found by size;
// names recovered by trying CRC32s of short names (a03b, s01a...), the rest by hash ("#47508760",
// HashOf). They are as the developers left them: some have no start point or lack scripts.
extern const char* const kUnused[] = {"#47508760", "a03b", "s01a", "a202b", "#303e8832", "c01a", "b01a", "#be1eae73", "#050bf177", "s58b", "#619e1126", "#8ca7d952", "#e97cb47c", "m01a", "#720f5230", "#f43b5568", "#b252ee26", "a02b", "#d4e640b8", "#b8dccbfe", "#29c6e554", "b52a"};
extern const char* const kUnusedTitle[] = {"47508760  (unnamed, 421 KB: jungle ruins with plane wreckage)",
    "a03b  (286 KB: a cave version of the Crash Site area)",
    "s01a  (275 KB: Penguin Temple variant)",
    "a202b  (263 KB)",
    "303e8832  (unnamed, 213 KB: cliffs and jungle)",
    "c01a  (164 KB: Scorpion Temple variant)",
    "b01a  (161 KB: Monkey Temple variant)",
    "be1eae73  (0-derek: a developer's test area with the plane on ice; crashes after a few seconds)",
    "050bf177  (unnamed, 123 KB)",
    "s58b  (82 KB: Sled Run variant)",
    "619e1126  (unnamed, 76 KB)",
    "8ca7d952  (unnamed, 62 KB)",
    "e97cb47c  (unnamed, 47 KB)",
    "m01a  (43 KB: Hidden Temple variant)",
    "720f5230  (unnamed, 34 KB)",
    "f43b5568  (unnamed, 28 KB)",
    "b252ee26  (unnamed, 27 KB)",
    "a02b  (27 KB: El Dorado opening variant)",
    "d4e640b8  (unnamed, 25 KB)",
    "b8dccbfe  (unnamed, 25 KB)",
    "29c6e554  (unnamed, 24 KB)",
    "b52a  (23 KB: Twin Villages variant)"};
extern const int kUnusedCount = sizeof(kUnused) / sizeof(kUnused[0]);

const char* NameOf(uint32_t hash) {
    for (int i = 0; i < kKnownCount; ++i)
        if (Crc32Upper(kKnown[i]) == hash) return kTitle[i];
    for (int i = 0; i < kUnusedCount; ++i)
        if (HashOf(kUnused[i]) == hash) return kUnusedTitle[i];
    if (hash == Crc32Upper("box")) return "box  Debug box";
    static char slot[8];
    for (int i = 1; i <= 8; ++i) {
        std::snprintf(slot, sizeof(slot), "u%02d", i);
        if (hash == Crc32Upper(slot)) return slot;
    }
    return "?";
}

void Request(const char* name) {
    if (!name || !*name) return;
    lstrcpynA(g_name, name, sizeof(g_name));
    InterlockedExchange(&g_pending, 1);
    LOG("levels: load \"%s\" requested", g_name);
    diag::Event("map \"%s\" requested from the menu", g_name);
}

void TestMap() { Request("gym"); }

// from the front end there is no game to load into yet: start a new one (the book's NEW GAME) and
// swap the first level it asks for
void RedirectNext(const char* name) {
    lstrcpynA(g_name, name, sizeof(g_name));
    InterlockedExchange(&g_redirect, 1);
    LOG("levels: next level request becomes \"%s\"", g_name);
}

long LoadCount() { return g_loads; }

uint32_t Hash(const char* name) { return HashOf(name); }

bool InLevel() {
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (mgr < 0x10000 || IsBadReadPtr(reinterpret_cast<const void*>(mgr + 0x1C), 4)) return false;
    return *reinterpret_cast<const uintptr_t*>(mgr + 0x1C) != 0;
}

// "a03  Crash Site" for the level loaded now ("" outside a level; the bare name if not a known one)
std::string CurrentTitle() {
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (mgr < 0x10000 || IsBadReadPtr(reinterpret_cast<const void*>(mgr + 0x1C), 4)) return "";
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (!lvl || IsBadReadPtr(reinterpret_cast<const void*>(lvl + 4), 4)) return "";
    const uintptr_t nm = *reinterpret_cast<const uintptr_t*>(lvl + 4);
    char b[32] = {};
    if (nm && !IsBadReadPtr(reinterpret_cast<void*>(nm), 1)) lstrcpynA(b, reinterpret_cast<const char*>(nm), sizeof(b));
    if (!b[0]) return "";
    for (int i = 0; i < kKnownCount; ++i)
        if (lstrcmpiA(kKnown[i], b) == 0) return kTitle[i];
    return b;
}

void Install() {
    oRequest = reinterpret_cast<Request_t>(patch::Detour(0x5ED5D0, "55 8B EC 51 89 4D FC", reinterpret_cast<void*>(&Request_H)));
    oWorldLoad = reinterpret_cast<Request_t>(patch::Detour(0x5EBA90, "55 8B EC 83 EC 0C", reinterpret_cast<void*>(&WorldLoad_H)));
    LOG("levels: level requests %s, world loads %s", oRequest ? "hooked" : "NOT hooked", oWorldLoad ? "hooked" : "NOT hooked");
}

// how long a level load took: from World::LoadLevel until the game's loading flag (0x923735, the
// one the speedrun autosplitter reads) has been set and cleared again
void WatchLoad() {
    static bool sawLoading = false;
    if (!g_loadStart) return;
    const bool loading = *reinterpret_cast<const volatile uint8_t*>(0x923735) != 0;
    if (loading) {
        sawLoading = true;
        return;
    }
    if (!sawLoading && GetTickCount() - g_loadStart < 3000) return;
    const DWORD ms = GetTickCount() - g_loadStart;
    LOG("levels: %s loaded in %.1f s", NameOf(g_loadHash), ms / 1000.0);
    verbose::Log("level", "loaded %08X %s in %lu ms", static_cast<unsigned>(g_loadHash), NameOf(g_loadHash), static_cast<unsigned long>(ms));
    g_loadStart = 0;
    g_loadEnd = GetTickCount() | 1;
    InterlockedIncrement(&g_loads);
    sawLoading = false;
    loadprof::Stop();
}

// game thread (input poll)
void Tick() {
    WatchLoad();
    // a request while a level is loading, or loaded but not started yet (its "press a key" screen),
    // waits: there is no front-end book then (a stale one crashed at 0x575804) and no level yet.
    // Right after a load the level is still setting up (a request then crashed at 0x6478E8): 3 s.
    if (g_pending && (*reinterpret_cast<const volatile uint8_t*>(0x923735) || g_loadStart ||
                      (g_loadEnd && GetTickCount() - g_loadEnd < 3000) || (g_loadEnd && !InLevel() && !bookmenu::HasBook())))
        return;
    // ... and a cutscene must finish first (or be skipped): a01's opening cockpit cutscene handed over
    // to a camera that was gone when a load interrupted it (0x6478E8, then 0x528819). At most a minute.
    if (g_pending && InLevel() && postfx::InCutscene()) {
        static DWORD since = 0;
        if (!since) since = GetTickCount() | 1, LOG("levels: \"%s\" waits for the cutscene to end", g_name);
        if (GetTickCount() - since < 60000) return;
        since = 0;
    }
    if (!InterlockedExchange(&g_pending, 0)) return;
    if (!InLevel()) {  // front end: start a new game into it
        if (!bookmenu::FrontEndNewGame(g_name)) LOG("levels: \"%s\": open the book menu once first (no front end seen yet)", g_name);
        return;
    }
    const uint32_t h = HashOf(g_name);
    // the game drops a request for the level it's in (0x5ECC54 compares with +0x60): reloading the
    // current map (after saving it) goes straight to the world load the request would have made
    const uint32_t cur = *reinterpret_cast<const volatile uint32_t*>(static_cast<char*>(kGame) + 0x60);
    if (h == cur && oWorldLoad) {
        WorldLoad_H(kGame, nullptr, h, 1);  // through the hook: the load is timed and counted
        LOG("levels: reloading \"%s\" (%08X)", g_name, static_cast<unsigned>(h));
        return;
    }
    (oRequest ? oRequest : RequestLevel_Orig)(kGame, h, 1);
    LOG("levels: loading \"%s\" (%08X)", g_name, static_cast<unsigned>(h));
}

}  // namespace levels
