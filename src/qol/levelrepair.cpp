// Broken levels: find what crashes them, leave it out, try again ("brute force").
//
// Many unused and prototype levels were left half-made: an object whose model, script or partner
// is gone, a class read in an older version. The game crashes in them. This finds the culprit and
// leaves it out, and can do so in a loop until the level loads and stays up:
//
//   * Blame. While a level loads, every game instance it reads is noted (0x624AC0, the per-instance
//     read of ERLevel::ReadGameInstances 0x625C20: the instance's hash, its class). A crash during the
//     load blames the instance being read or set up. A crash later (in play) blames an instance whose
//     object is on the crashing thread's stack or in its registers (the level's instances are looked
//     up by address, objedit.cpp). The blame goes to Game\mods\repair\<level hash>.txt.
//   * Leave out. "skip <hash>" lines: that instance is read (the stream stays right) but not put in
//     the level (0x626670, ERLevel's registration of a read instance, is not called for it, nor
//     0x6F5580). "skipclass <class>" lines (a class that still crashes with an instance left out): the
//     whole group is left unread: the level file's group is renamed to a class that does not exist,
//     and the loader steps over its bytes (resmod::Replace of the level, put back on another load).
//   * Repair run (F1 > Maps > "Repair and load"): after a crash the game starts itself again straight
//     into the level ([Debug] BootOnce), up to 12 times; once the level has stayed up 60 s the run ends
//     and says what was left out. The repairs stay and apply on every load of the level; they are
//     listed (and can be cleared) in F1 > Maps and the launcher's level editor.
#include "levelrepair.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "leveldata.h"
#include "protolevels.h"
#include "resmod.h"

namespace overlay { void ShowNoteFor(const char* text, double seconds); }
namespace objedit { const char* ClassOfVtable(uint32_t vt); bool InstanceAt(uintptr_t addr, uint32_t* hash, const char** cls); }
namespace levels { bool InLevel(); uint32_t Hash(const char* name); const char* NameOf(uint32_t hash); }

namespace levelrepair {
namespace {

struct Rules {
    std::set<uint32_t> skip;          // instance hashes
    std::set<std::string> skipClass;  // whole groups
    std::vector<std::string> notes;   // why, per line
};

volatile uint32_t g_level = 0;     // the level loading / loaded
Rules g_rules;                     // its rules
// ---- what the 0.37.0 test pass found still wrong (each level booted, 30-60 s in play)
struct Issue {
    uint32_t hash;
    bool proto;
    const char* text;
};
const Issue kIssues[] = {
    {0x050BF177, false, "crashes as it starts (a vine): use Repair and load"},
    {0x02C7B675, true, "may crash in play (physics overlap, guarded now)"},
    {0x0305DC42, true, "may crash in play (physics overlap, guarded now)"},
    {0x1F237F32, true, "may crash in play (physics overlap, guarded now)"},
    {0xEE8F6900, true, "may crash in play (Repair and load can help)"},
    {0x4A35F149, true, "did not finish loading in testing"},
    {0x9F499B32, true, "did not finish loading in testing"},
    {0xBA96749A, true, "loads slowly and was not fully tested"},
    {0xC6E6D851, true, "loads slowly and was not fully tested"},
    {0xDEDA69BC, true, "loads slowly and was not fully tested"},
    {0xF5C60CE9, true, "loads slowly and was not fully tested"},
    {0x05AA726C, true, "may stay on a black screen (its opening cutscene can't run)"},
};
uint32_t g_issueLevel = 0;  // a level with a known problem is loading: noted on screen once it is up
const char* g_issueText = nullptr;
volatile uint32_t g_readHash = 0;  // the instance being read (0 = none)
const char* volatile g_readCls = nullptr;
volatile LONG g_loading = 0;       // inside ReadGameInstances' loop (between the first read and the level start)
volatile LONG g_inRead = 0;        // inside one instance's read or registration
// every instance read in this load (the crash filter looks objects up here: during the load the
// level's own map is not the new level's yet)
struct ReadInst {
    uintptr_t obj;
    uint32_t hash;
    const char* cls;
};
ReadInst g_reads[20000];
volatile LONG g_readCount = 0;
bool ReadAt(uintptr_t a, uint32_t* hash, const char** cls) {
    const LONG n = g_readCount;
    for (LONG i = 0; i < n; ++i)
        if (a >= g_reads[i].obj && a < g_reads[i].obj + 0x400) {
            *hash = g_reads[i].hash, *cls = g_reads[i].cls;
            return true;
        }
    return false;
}
uint32_t g_replacedLevel = 0;      // the level whose file is replaced (skipclass), to put back
int g_skippedNow = 0;

std::string Dir() {
    std::string d = ConfigPath();
    d = d.substr(0, d.find_last_of("\\/") + 1) + "mods\\repair\\";
    return d;
}
// a level's rules; the Xbox prototype's version of a level has its own (its objects differ)
std::string FileOf(uint32_t h, bool proto) {
    char b[32];
    std::snprintf(b, sizeof(b), proto ? "%08x-proto.txt" : "%08x.txt", static_cast<unsigned>(h));
    return Dir() + b;
}
volatile bool g_proto = false;  // the level loading / loaded is the prototype's version
std::string FileOf(uint32_t h) { return FileOf(h, g_proto); }

Rules Read(uint32_t h) {
    Rules r;
    FILE* f = std::fopen(FileOf(h).c_str(), "r");
    if (!f) return r;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        unsigned x = 0;
        char cls[96];
        if (std::strncmp(line, "skipclass ", 10) == 0) {
            if (std::sscanf(line + 10, "%95s", cls) == 1) r.skipClass.insert(cls), r.notes.push_back(line);
        } else if (std::strncmp(line, "skip ", 5) == 0 && std::sscanf(line + 5, "%x", &x) == 1) {
            r.skip.insert(x), r.notes.push_back(line);
        }
    }
    std::fclose(f);
    return r;
}

void Append(uint32_t h, const char* line) {
    CreateDirectoryA((Dir().substr(0, Dir().size() - 7)).c_str(), nullptr);  // mods
    CreateDirectoryA(Dir().c_str(), nullptr);
    FILE* f = std::fopen(FileOf(h).c_str(), "a");
    if (!f) return;
    std::fputs(line, f);
    std::fputc('\n', f);
    std::fclose(f);
}

// ---- hooks
// A particle emitter switches between its near and far particle types by distance
// (EParticleEmit::SetParticleType 0x633500). In some unused levels (be1eae73) an emitter's far type
// is not a resource but leftover memory, and adding a reference to it crashed (0x621392, the
// resource's manager). A type that does not look like a resource is replaced by the emitter's other one.
bool LooksLikeResource(const void* r) {
    auto vt = [](uintptr_t v) { return v >= 0x869000 && v < 0x8E4000; };  // .rdata
    if (IsBadReadPtr(r, 0x14)) return false;
    const uintptr_t* p = static_cast<const uintptr_t*>(r);
    if (!vt(p[0])) return false;
    const uintptr_t mgr = p[2];
    return !mgr || (!IsBadReadPtr(reinterpret_cast<void*>(mgr), 8) && vt(*reinterpret_cast<const uintptr_t*>(mgr + 4)));
}
using SetPType_t = void(__fastcall*)(void*, void*, void*, int);
SetPType_t oSetPType = nullptr;
void __fastcall SetPType_H(void* emit, void* edx, void* type, int flag) {
    if (type && !LooksLikeResource(type)) {
        // +0xCC the type in use, +0xD0 the near one, +0xD4 the far one: the broken one is replaced
        // by the near one (the emitter reads the type in use without checking for none)
        void** f = reinterpret_cast<void**>(static_cast<uint8_t*>(emit) + 0xCC);
        void* good = LooksLikeResource(f[1]) ? f[1] : (f[0] && LooksLikeResource(f[0]) ? f[0] : nullptr);
        static int n = 0;
        if (n++ < 3) LOG("levelrepair: a particle emitter's type at %p is not a resource: %s", type, good ? "its near type instead" : "left");
        if (good) {
            if (f[2] == type) f[2] = good;
            if (f[1] == type) f[1] = good;
            type = good;
        }
    }
    oSetPType(emit, edx, type, flag);
}

// A cinematic (EICinematic, cinematic.cpp 0x42F250) looks its name up in a table of 128-byte
// entries whose names are pointers. In most of the Xbox prototype's levels that table is laid out
// differently, the "names" are not pointers and the compare (EString 0x6F0940) crashed at
// 0x6F097F as the level started. A name that can't be read counts as no match.
using StrCmp_t = int(__fastcall*)(void*, void*, const char*);
const auto StrCmp = reinterpret_cast<StrCmp_t>(0x6F0940);
int __fastcall CineNameCmp_H(void* str, void* edx, const char* name) {
    if (name && IsBadReadPtr(name, 1)) {
        static int n = 0;
        if (n++ < 3) LOG("levelrepair: a cinematic's table names %p, not a name: skipped", static_cast<const void*>(name));
        return 1;
    }
    return StrCmp(str, edx, name);
}

}  // namespace
}  // namespace levelrepair

// ...and when its name is not in the table, its entry (+0x154) stays empty and was read at once
// (0x42F3FA). An empty entry (all zero: no tracks, no events) stands in: the cinematic does nothing.
extern "C" {
alignas(16) uint8_t g_ptleCineEmpty[16384];
volatile long g_ptleCineMissing = 0;
}
asm(".text\n"
    ".globl _PtleCineEntryThunk\n"
    "_PtleCineEntryThunk:\n"
    "    movl -0x80(%ebp), %ecx\n"
    "    movl 0x154(%ecx), %edx\n"
    "    testl %edx, %edx\n"
    "    jnz 1f\n"
    "    leal _g_ptleCineEmpty, %edx\n"
    "    movl %edx, 0x154(%ecx)\n"
    "    lock incl _g_ptleCineMissing\n"
    "1:  pushl $0x42F3F1\n"
    "    ret\n");
extern "C" void PtleCineEntryThunk();
// and the rest of its set-up (0x42EABB on: tracks, the camera, sounds, all read from that entry)
// is skipped for it, as the game skips it for a cinematic set up already
asm(".text\n"
    ".globl _PtleCineInitThunk\n"
    "_PtleCineInitThunk:\n"
    "    movl -0x164(%ebp), %edx\n"
    "    leal _g_ptleCineEmpty, %eax\n"
    "    cmpl %eax, 0x154(%edx)\n"
    "    je 1f\n"
    "    pushl $0x42EB04\n"
    "    ret\n"
    "1:  pushl $0x42F1D3\n"
    "    ret\n");
extern "C" void PtleCineInitThunk();

namespace levelrepair {
namespace {

// a cinematic left without its set-up has no player object (+0xE4): turning it on or off
// (SetCinematicActive 0x4324D0) and 0x4308B0 used that at once (0x43251A)
using CineOn_t = void(__fastcall*)(void*, void*, int);
CineOn_t oCineOn = nullptr;
void __fastcall CineOn_H(void* c, void* edx, int on) {
    if (!*reinterpret_cast<void**>(static_cast<uint8_t*>(c) + 0xE4)) return;
    oCineOn(c, edx, on);
}
using Cine2_t = int(__fastcall*)(void*, void*, int);
Cine2_t oCine2 = nullptr;
int __fastcall Cine2_H(void* c, void* edx, int a) {
    if (!*reinterpret_cast<void**>(static_cast<uint8_t*>(c) + 0xE4)) return 0;
    return oCine2(c, edx, a);
}

// ...and its update (0x42FD70, every frame) is not run
using CineUpd_t = void(__fastcall*)(void*, void*);
CineUpd_t oCineUpd = nullptr;
void __fastcall CineUpd_H(void* c, void* edx) {
    if (*reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(c) + 0x154) == g_ptleCineEmpty) return;
    oCineUpd(c, edx);
}

// EOverlapTracker::Insert(object, other) 0x694A30: in some of the prototype's levels `other` is an
// object already gone (a dangling pointer), read at 0x694AF5 / called at 0x694B82. One that is not a
// readable object with a vtable in the game's .rdata is taken as none.
using OvIns_t = void(__fastcall*)(void*, void*, void*, void*);
OvIns_t oOvIns = nullptr;
void __fastcall OvIns_H(void* t, void* edx, void* obj, void* other) {
    if (other) {
        const bool ok = !IsBadReadPtr(other, 0x60) && *static_cast<const uintptr_t*>(other) >= 0x869000 &&
                        *static_cast<const uintptr_t*>(other) < 0x8E4000;
        if (!ok) {
            static int n = 0;
            if (n++ < 3) LOG("levelrepair: an overlap with an object that is gone (%p): ignored", other);
            other = nullptr;
        }
    }
    oOvIns(t, edx, obj, other);
}

using Read_t = void(__cdecl*)(void*, void*);
Read_t oRead = nullptr;
void __cdecl Read_H(void* inst, void* stream) {
    const uint32_t h = *reinterpret_cast<const uint32_t*>(static_cast<char*>(inst) + 4);
    g_readHash = h;
    g_readCls = objedit::ClassOfVtable(*static_cast<const uint32_t*>(inst));
    InterlockedExchange(&g_loading, 1);
    InterlockedExchange(&g_inRead, 1);
    oRead(inst, stream);
    InterlockedExchange(&g_inRead, 0);
    const LONG i = g_readCount;
    if (i < 20000) {
        g_reads[i] = {reinterpret_cast<uintptr_t>(inst), h, g_readCls};
        InterlockedExchange(&g_readCount, i + 1);
    }
}

// the two calls ReadGameInstances makes with a read instance (redirected at their call sites only):
// 0x625DFF ERLevel::AddInstance (0x626670, thiscall(level, inst) ret 4: the level's map, octree,
// update list) and 0x625E11 the caller's list (0x6F5580, thiscall(list, item) ret 4)
using Reg_t = void(__thiscall*)(void*, void*);
const auto kReg = reinterpret_cast<Reg_t>(0x626670);
const auto kAdd = reinterpret_cast<Reg_t>(0x6F5580);
bool Skipped(void* inst) {
    const uint32_t h = *reinterpret_cast<const uint32_t*>(static_cast<char*>(inst) + 4);
    return !g_rules.skip.empty() && g_rules.skip.count(h);
}
void __fastcall Reg_H(void* level, void*, void* inst) {
    if (Skipped(inst)) {
        ++g_skippedNow;
        return;  // read (the stream is right) but not put in the level
    }
    g_readHash = *reinterpret_cast<const uint32_t*>(static_cast<char*>(inst) + 4);
    InterlockedExchange(&g_inRead, 1);
    kReg(level, inst);
    InterlockedExchange(&g_inRead, 0);
}
void __fastcall Add_H(void* list, void*, void* inst) {
    if (!Skipped(inst)) kAdd(list, inst);
}

// skipclass: the level file with those groups renamed (the loader skips classes it does not know)
void ApplyClassRules(uint32_t h) {
    if (g_replacedLevel && g_replacedLevel != h) {
        resmod::Revert("Levels", g_replacedLevel);
        g_replacedLevel = 0;
    }
    if (g_rules.skipClass.empty()) return;
    leveldata::Bytes b;
    if (!resmod::ReadCurrent("Levels", h, b)) return;
    leveldata::LevelFile lf;
    if (!lf.Parse(b.data(), b.size())) return;
    int n = 0;
    for (leveldata::Group& g : lf.groups)
        if (g_rules.skipClass.count(g.cls)) g.cls = "PtlefixSkipped" + g.cls, ++n;
    if (n && resmod::Replace("Levels", h, lf.Build())) {
        g_replacedLevel = h;
        LOG("levelrepair: %s: %d group(s) left out", levels::NameOf(h), n);
    }
}

// repair run
volatile LONG g_run = 0;   // a repair run is on for g_level
DWORD g_upSince = 0;
std::string g_runMsg;

void Relaunch() {
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char dir[MAX_PATH];
    lstrcpynA(dir, exe, MAX_PATH);
    if (char* s = std::strrchr(dir, '\\')) *s = 0;
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    // the new game goes straight back into the level (one start only: [Debug] BootOnce)
    WritePrivateProfileStringA("Debug", "BootOnce", g_runMsg.c_str(), ConfigPath());
    if (CreateProcessA(exe, nullptr, nullptr, nullptr, FALSE, 0, nullptr, dir, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        LOG("levelrepair: started the game again to go on with the repair");
    }
}

}  // namespace

void BeforeLoad(uint32_t h) {
    g_level = h;
    g_proto = protolevels::Active() == h;
    g_issueText = KnownIssue(h, g_proto);
    g_issueLevel = g_issueText ? h : 0;
    if (g_issueText)
        LOG("levelrepair: KNOWN PROBLEM: %s%s %s", levels::NameOf(h), g_proto ? " (Xbox prototype version)" : "", g_issueText);
    g_rules = Read(h);
    g_skippedNow = 0;
    g_readHash = 0;
    InterlockedExchange(&g_loading, 0);
    InterlockedExchange(&g_readCount, 0);
    ApplyClassRules(h);
    if (!g_rules.skip.empty() || !g_rules.skipClass.empty())
        LOG("levelrepair: %s: %u instance(s) and %u class(es) left out (mods\\repair)", levels::NameOf(h), static_cast<unsigned>(g_rules.skip.size()),
            static_cast<unsigned>(g_rules.skipClass.size()));
}

void OnCrash(void* epv) {
    auto* ep = static_cast<EXCEPTION_POINTERS*>(epv);
    const uint32_t lvl = g_level;
    if (!lvl || !ep) return;
    uint32_t blame = 0;
    const char* cls = nullptr;
    const char* when = "";
    if (g_inRead && g_readHash) {
        blame = g_readHash, cls = g_readCls, when = "while the level loaded";
    } else {
        // in play: an instance of the level on the stack or in a register
        const CONTEXT* c = ep->ContextRecord;
        const uintptr_t regs[] = {c->Ecx, c->Esi, c->Edi, c->Ebx, c->Eax, c->Edx};
        auto find = [&](uintptr_t a) { return ReadAt(a, &blame, &cls) || objedit::InstanceAt(a, &blame, &cls); };
        for (uintptr_t r : regs)
            if (!blame && find(r)) when = "in play (in a register)";
        const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(c->Esp);
        for (int i = 0; i < 1024 && !blame && !IsBadReadPtr(sp + i, 4); ++i)
            if (find(sp[i])) when = "in play (on the stack)";
        if (blame && !levels::InLevel()) when = "while the level started";
    }
    char line[200];
    const Rules r = Read(lvl);
    if (blame && cls && r.skipClass.count(cls)) blame = 0;  // its whole class is out already: not this
    if (!g_run) {  // notes are only made by a repair run (a crash elsewhere may have other causes)
        if (blame)
            LOG("levelrepair: %s crashed %s in %08x (%s); F1 > Gameplay > Maps \"Repair and load\" would leave it out", levels::NameOf(lvl), when,
                static_cast<unsigned>(blame), cls ? cls : "?");
        return;
    }
    if (blame) {
        // left out already and it still crashes, or a second object of a kind that crashed already
        // (the Xbox prototype's cinematics all read data laid out another way): the whole class
        bool sameKind = false;
        if (cls) {
            const std::string tag = std::string("# ") + cls + ",";
            for (const std::string& n : r.notes)
                if (n.compare(0, 5, "skip ") == 0 && n.find(tag) != std::string::npos) sameKind = true;
        }
        if ((r.skip.count(blame) || sameKind) && cls) {
            std::snprintf(line, sizeof(line), "skipclass %s  # crashed %s in %08x, %s", cls, when, static_cast<unsigned>(blame),
                          r.skip.count(blame) ? "with it left out" : "another of them crashed before");
        } else {
            std::snprintf(line, sizeof(line), "skip %08x  # %s, crashed %s", static_cast<unsigned>(blame), cls ? cls : "?", when);
        }
        Append(lvl, line);
        LOG("levelrepair: %s: %s", levels::NameOf(lvl), line);
    } else {
        LOG("levelrepair: %s: the crash is not in one of the level's instances (nothing to leave out)", levels::NameOf(lvl));
    }
    if (g_run && !blame) {  // nothing more to leave out: the run ends here
        WritePrivateProfileStringA("Debug", "RepairMap", "", ConfigPath());
        LOG("levelrepair: the repair run stops: this crash is not in an object that can be left out");
    }
    if (g_run && blame) {
        int tries = GetPrivateProfileIntA("Debug", "RepairTries", 0, ConfigPath()) + 1;
        char b[16];
        std::snprintf(b, sizeof(b), "%d", tries);
        WritePrivateProfileStringA("Debug", "RepairTries", b, ConfigPath());
        if (tries <= 12) {
            // the crashed game goes (no crash dialog holding it, and its devices, open), the new one
            // goes straight back into the level
            Relaunch();
            TerminateProcess(GetCurrentProcess(), 3);
        }
        WritePrivateProfileStringA("Debug", "RepairMap", "", ConfigPath());
        LOG("levelrepair: 12 tries: the repair run gives up");
    }
}

void Tick() {
    // a level with a known problem: noted on screen once it is in play (the note shows over play)
    static DWORD issueSince = 0;
    if (g_issueLevel && levels::InLevel() && !*reinterpret_cast<const volatile uint8_t*>(0x923735)) {
        const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
        const bool playing = game && !IsBadReadPtr(reinterpret_cast<void*>(game), 0x2C) && *reinterpret_cast<const uintptr_t*>(game) == 0x888E80 &&
                             *reinterpret_cast<const volatile int32_t*>(game + 0x28) == 0;
        if (!issueSince) issueSince = GetTickCount() | 1;
        if (playing || GetTickCount() - issueSince > 20000) {  // or after 20 s (a level stuck in a cutscene)
            char b[128];
            std::snprintf(b, sizeof(b), "Known problem with this level:\n%s", g_issueText);
            overlay::ShowNoteFor(b, g_cfg.mapNoteSeconds);
            LOG("levelrepair: on screen: %s", b);
            g_issueLevel = 0;
            issueSince = 0;
        }
    }
    static long cine = 0;
    if (g_ptleCineMissing != cine) {
        cine = g_ptleCineMissing;
        LOG("levelrepair: %ld cinematic(s) not in the level's cinematic data: they do nothing", cine);
    }
    if (!g_run) return;
    const char* nm = g_runMsg.compare(0, 6, "proto:") == 0 ? g_runMsg.c_str() + 6 : g_runMsg.c_str();
    if (!levels::InLevel() || levels::Hash(nm) != g_level) {
        g_upSince = 0;
        return;
    }
    // in play: not loading (the game's isLoading byte), Harry there
    if (*reinterpret_cast<const volatile uint8_t*>(0x923735) || !*reinterpret_cast<const volatile uintptr_t*>(0x917034)) {
        g_upSince = 0;
        return;
    }
    if (!g_upSince) g_upSince = GetTickCount() | 1;
    if (GetTickCount() - g_upSince < 60000) return;
    // it held: the run is over
    InterlockedExchange(&g_run, 0);
    WritePrivateProfileStringA("Debug", "RepairMap", "", ConfigPath());
    WritePrivateProfileStringA("Debug", "RepairTries", "0", ConfigPath());
    const Rules r = Read(g_level);
    char b[160];
    std::snprintf(b, sizeof(b), "%s loads and stays up: %u instance(s), %u class(es) left out", levels::NameOf(g_level),
                  static_cast<unsigned>(r.skip.size()), static_cast<unsigned>(r.skipClass.size()));
    g_runMsg = b;
    LOG("levelrepair: repair run done: %s", b);
}

// map: a level name, or "proto:<name>" for the Xbox prototype's version
void Start(const char* map) {
    WritePrivateProfileStringA("Debug", "RepairMap", map, ConfigPath());
    WritePrivateProfileStringA("Debug", "RepairTries", "0", ConfigPath());
    g_runMsg = map;
    InterlockedExchange(&g_run, 1);
    g_upSince = 0;
}

bool Running() { return g_run != 0; }
const char* Message() { return g_run ? "repairing..." : g_runMsg.c_str(); }

int Count(uint32_t h, bool proto, int* classes) {
    const bool was = g_proto;
    g_proto = proto;
    const Rules r = Read(h);
    g_proto = was;
    if (classes) *classes = static_cast<int>(r.skipClass.size());
    return static_cast<int>(r.skip.size());
}
std::vector<std::string> Lines(uint32_t h, bool proto) {
    const bool was = g_proto;
    g_proto = proto;
    std::vector<std::string> v = Read(h).notes;
    g_proto = was;
    return v;
}
void Clear(uint32_t h, bool proto) { DeleteFileA(FileOf(h, proto).c_str()); }

const char* KnownIssue(uint32_t h, bool proto) {
    for (const Issue& i : kIssues)
        if (i.hash == h && i.proto == proto) return i.text;
    return nullptr;
}

void Install() {
    char map[32];
    GetPrivateProfileStringA("Debug", "RepairMap", "", map, sizeof(map), ConfigPath());
    if (map[0]) {  // started again by a repair run
        g_runMsg = map;
        InterlockedExchange(&g_run, 1);
        LOG("levelrepair: going on with the repair of %s (try %d)", map, GetPrivateProfileIntA("Debug", "RepairTries", 0, ConfigPath()));
    }
    oRead = reinterpret_cast<Read_t>(patch::Detour(0x624AC0, "55 8B EC 83 EC 10 A1 58 F8 91 00", reinterpret_cast<void*>(&Read_H)));
    const bool reg = patch::MatchesHex(0x625DFF, "E8 6C 08 00 00") && patch::RedirectCall(0x625DFF, reinterpret_cast<void*>(&Reg_H));
    const bool add = patch::MatchesHex(0x625E11, "E8 6A F7 0C 00") && patch::RedirectCall(0x625E11, reinterpret_cast<void*>(&Add_H));
    LOG("levelrepair: %s", oRead && reg && add ? "instance hooks in" : "NOT installed (unknown code)");
    if (patch::MatchesHex(0x42F383, "E8 B8 15 2C 00")) patch::RedirectCall(0x42F383, reinterpret_cast<void*>(&CineNameCmp_H));
    if (patch::MatchesHex(0x42F3E8, "8B 4D 80 8B 91 54 01 00 00") && patch::MatchesHex(0x42EABB, "B9 01 00 00 00 85 C9 74 02 EB 3E")) {
        patch::Jmp(0x42F3E8, reinterpret_cast<void*>(&PtleCineEntryThunk), 9);
        patch::Jmp(0x42EABB, reinterpret_cast<void*>(&PtleCineInitThunk), 11);
        oCineOn = reinterpret_cast<CineOn_t>(patch::Detour(0x4324D0, "55 8B EC 83 EC 0C 89 4D F4", reinterpret_cast<void*>(&CineOn_H)));
        oCineUpd = reinterpret_cast<CineUpd_t>(patch::Detour(0x42FD70, "55 8B EC 83 EC 24 89 4D F0", reinterpret_cast<void*>(&CineUpd_H)));
        oCine2 = reinterpret_cast<Cine2_t>(patch::Detour(0x4308B0, "55 8B EC 83 EC 14 89 4D F0", reinterpret_cast<void*>(&Cine2_H)));
    }
    oOvIns = reinterpret_cast<OvIns_t>(patch::Detour(0x694A30, "55 8B EC 6A FF 68 CB F3 83 00", reinterpret_cast<void*>(&OvIns_H)));
    oSetPType = reinterpret_cast<SetPType_t>(patch::Detour(0x633500, "55 8B EC 83 EC 20 89 4D E0", reinterpret_cast<void*>(&SetPType_H)));
}

}  // namespace levelrepair
