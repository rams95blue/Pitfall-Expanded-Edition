// Developer tools (F1 > Cheats > Developer): noclip, saved positions, game speed, map reload.
//
// Noclip hooks EIHarry::RunStateLogic (0x4B1D20, thiscall, no arguments: sets +0x1A15, calls the
// current state's logic through the state entry at +0x3CC (+0x10), sets +0x3D9). While flying, the
// state logic is skipped (no gravity, no falling, no landing, no damage reactions from the state
// machine) and Harry is put where the camera-relative input moves him, through the same
// SetPosition virtual (+0x180) the script native ResetCharacterPosition uses. Movement uses the
// stick the game computed (+0xB80 forward, +0xB84 sideways) on the camera axes (+0x440, +0x44C),
// Jump goes up, Crouch goes down, Run is three times faster. Harry is held in the idle state
// (EIHarry::SwitchState 0x4B1D60 is refused while flying), so nothing kills him out of bounds and
// the follow camera keeps its normal, mouse-controlled orbit.
//
// [Dev] NoclipKey (default V), SavePosKey (F6), LoadPosKey (F7), NoclipSpeed (units/s).
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/testmode.h"
#include "protolevels.h"
#include "levelrepair.h"
#include "../core/log.h"
#include "../core/verbose.h"
#include "../core/patch.h"
#include "../input/bindings.h"
#include "../input/input.h"
#include "../ui/menu.h"
#include "diag.h"

namespace overlay { bool IsOpen(); bool Restart(); }
namespace fullbright { bool On(); void Set(bool on); }
namespace tutorials { void FeatureTick(); }
namespace tutorials {
void QueueTest(const char* id);
std::vector<std::string> DialogRowNames();
void QueueHint(const char* row);
}  // namespace tutorials
namespace levels {
void Request(const char* name);
uint32_t Hash(const char* name);
bool InLevel();
long LoadCount();
}

namespace objedit { void HideHarry(bool on); }
namespace bhop { int FilterSwitch(void* h, int from, int to); void DiveKeyTick(void* h); }
namespace objedit { void LogNear(float radius); }
namespace exits { void Tick(void* harry); }
namespace water { void TestRipple(float x, float y, float vx, float vy, int n); }
namespace bookmenu { bool HasBook(); }

namespace texpick { void Request(float x, float y); }
namespace dev {
namespace {

using Fn_t = void(__fastcall*)(void*);
Fn_t oRunState = nullptr;
using Switch_t = bool(__fastcall*)(void*, void*, int, int);
Switch_t oSwitch = nullptr;
bool g_allowSwitch = false;
int g_blocked = 0;
constexpr uintptr_t kDt = 0x8FB968, kTimeScale = 0x8F1E98;

bool g_noclip = false;
volatile LONG g_saveHere = 0;  // save anywhere (SaveHereTick)
volatile LONG g_giveAll = 0;   // F1 > Tuning "Give everything" (GiveAll, game thread)

// Everything for testing: every inventory item (sling, torch, pickaxes, dynamite, shield, raft, gas
// mask, canteen, smoke bomb: the table at 0x8EEB94, 9 x 0x1C: item, name, id hash...; 0x5076F0 is the
// item's Add, what HarryAddInventoryItem does), the canteen full (+0x78 uses, +0x7C most), the six
// heroic upgrades (+0x1904 .. +0x192C, every 8 bytes), every heart container (the most health, +0x634) and
// full health ([0x9170A0] +0x638).
void GiveAll(void* h) {
    using Add_t = void(__thiscall*)(void*);
    int n = 0;
    for (int i = 0; i < 9; ++i) {
        void* item = *reinterpret_cast<void* const*>(0x8EEB94 + i * 0x1C);
        const char* name = *reinterpret_cast<const char* const*>(0x8EEB94 + i * 0x1C + 4);
        if (!item || IsBadReadPtr(item, 0x80)) continue;
        reinterpret_cast<Add_t>(0x5076F0)(item);
        ++n;
        if (name && !IsBadReadPtr(name, 8) && !std::strcmp(name, "canteen")) {
            int32_t* uses = reinterpret_cast<int32_t*>(static_cast<char*>(item) + 0x78);
            const int32_t most = uses[1];
            if (most > 0 && most <= 10) uses[0] = most;
        }
    }
    if (h) {
        for (int i = 0; i < 6; ++i) *reinterpret_cast<uint32_t*>(static_cast<char*>(h) + 0x1904 + 8 * i) = 1;
        using Int_t = int(__thiscall*)(void*);
        const int most = reinterpret_cast<Int_t>((*reinterpret_cast<void***>(h))[0x1E0 / 4])(h);
        const uintptr_t pl = *reinterpret_cast<const volatile uintptr_t*>(0x9170A0);
        if (pl >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(pl + 0x638), 4) && most > 0 && most <= 20)
            *reinterpret_cast<int32_t*>(pl + 0x638) = most;
        // 0.63.1: every heart container too: the most health the game allows (0x8EA1B8, 10; a heart pickup adds one
        // up to it at 0x52E36B), kept in the save as the heart pickup keeps it (save variable 1, 0x65FD10)
        const int32_t cap = *reinterpret_cast<const int32_t*>(0x8EA1B8);
        if (cap > 0 && cap <= 20) {
            int32_t* mx = reinterpret_cast<int32_t*>(static_cast<char*>(h) + 0x634);
            *mx = cap;
            *reinterpret_cast<int32_t*>(static_cast<char*>(h) + 0x638) = cap;
            if (pl >= 0x10000 && pl != reinterpret_cast<uintptr_t>(h) && !IsBadReadPtr(reinterpret_cast<void*>(pl + 0x638), 4))
                *reinterpret_cast<int32_t*>(pl + 0x634) = cap, *reinterpret_cast<int32_t*>(pl + 0x638) = cap;
            void* save = *reinterpret_cast<void* const*>(0x920058);
            if (save) {
                const int key = reinterpret_cast<int(__cdecl*)(int)>(0x5E36C0)(1);
                reinterpret_cast<void(__thiscall*)(void*, int, int32_t*)>(0x65FD10)(save, key, mx);
            }
        }
    }
    LOG("dev: everything given (%d items, heroics, canteen full, every heart container, health full)", n);
}
const char* g_saveMsg = "";
float g_speed = 30.0f;
int g_keyNoclip = 'V', g_keySave = VK_F6, g_keyLoad = VK_F7;
float g_saved[3] = {};
bool g_haveSaved = false;
// a trip somewhere (GoTo): Harry is put there once the map is the one wanted
float g_goPos[3] = {};
char g_goMap[16] = {};
bool g_goPending = false;
long g_goAfter = -1;  // GoToAfterLoad: wait for a load beyond this count
std::string LoadedMap() {
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (!mgr || IsBadReadPtr(reinterpret_cast<void*>(mgr + 0x1C), 4)) return "";
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (!lvl || IsBadReadPtr(reinterpret_cast<void*>(lvl + 4), 4)) return "";
    const uintptr_t nm = *reinterpret_cast<const uintptr_t*>(lvl + 4);
    char b[32] = {};
    if (nm && !IsBadReadPtr(reinterpret_cast<void*>(nm), 1)) lstrcpynA(b, reinterpret_cast<const char*>(nm), sizeof(b));
    return b;
}
bool g_was[3] = {};


inline float& F(void* h, int o) { return *reinterpret_cast<float*>(static_cast<char*>(h) + o); }

float g_fly[3] = {};
bool g_flyValid = false;

uintptr_t Virt(void* inst, int off) {
    const uintptr_t vt = *reinterpret_cast<uintptr_t*>(inst);
    if (IsBadReadPtr(reinterpret_cast<void*>(vt + off), 4)) return 0;
    const uintptr_t f = *reinterpret_cast<uintptr_t*>(vt + off);
    return f > 0x401000 && f < 0x800000 ? f : 0;
}
// Harry's position as SetPosition takes it: the feet (+0x870). (The GetPosition virtual +0x88 returns
// the render position, about 4 units higher: feeding that back made noclip climb on its own.)
bool GetPos(void* h, float* out) {
    const float* v = reinterpret_cast<const float*>(static_cast<char*>(h) + 0x870);
    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) return false;
    std::memcpy(out, v, 12);
    return true;
}
void SetPos(void* h, const float* p) {
    const uintptr_t f = Virt(h, 0x180);
    if (!f) return;
    float v[4] = {p[0], p[1], p[2], 0};
    reinterpret_cast<void(__thiscall*)(void*, float*, int, float)>(f)(h, v, 0, 1.0f);
    *reinterpret_cast<volatile uint32_t*>(0x917040) = 0;
}

bool Focused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}
bool Pressed(int vk, int i) {
    const bool down = vk && Focused() && (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = down && !g_was[i];
    g_was[i] = down;
    return edge;
}
bool Held(int slot) {
    const bindings::Bind& b = bindings::g_binds[slot];
    return input::RawDown(b.primary) || input::RawDown(b.secondary);
}

// noclip's own properties ([Dev] NoclipImmortal, NoclipHidden): while flying nothing hurts Harry (his
// damage call, the vf +0xC8 HarryDamage uses (0x4EA730), returns at once, and his health is held where it
// was) and enemies don't see him (objedit.cpp: the beasts' "Harry is safe from me")
using Damage_t = void(__fastcall*)(void*, void*, float, void*, void*, const float*, float, int);
Damage_t oDamage = nullptr;
void __fastcall Damage_H(void* h, void* edx, float amount, void* a, void* src, const float* dir, float k, int x) {
    if (g_noclip && g_cfg.noclipImmortal) return;
    oDamage(h, edx, amount, a, src, dir, k, x);
}
int32_t g_heldHealth = -1;
bool g_hiding = false;
DWORD g_hideNext = 0;
void NoclipProperties(void* h) {
    if (!oDamage && h) {
        void* prev = patch::VtableSwap(h, 0xC8 / 4, reinterpret_cast<void*>(&Damage_H));
        if (prev && prev != reinterpret_cast<void*>(&Damage_H)) oDamage = reinterpret_cast<Damage_t>(prev);
        LOG("dev: Harry's damage call %s (noclip: immortal)", oDamage ? "hooked" : "NOT hooked");
    }
    const uintptr_t pl = *reinterpret_cast<const volatile uintptr_t*>(0x9170A0);
    int32_t* health = pl >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(pl + 0x638), 4) ? reinterpret_cast<int32_t*>(pl + 0x638) : nullptr;
    if (g_noclip && g_cfg.noclipImmortal && health) {
        if (g_heldHealth < 0) g_heldHealth = *health;
        if (*health < g_heldHealth) *health = g_heldHealth;
    } else {
        g_heldHealth = -1;
    }
    const bool hide = g_noclip && g_cfg.noclipHidden;
    if (hide && GetTickCount() >= g_hideNext) {  // again every half second: beasts that came since
        g_hideNext = GetTickCount() + 500;
        objedit::HideHarry(true);
        if (!g_hiding) LOG("dev: noclip: hidden from enemies");
        g_hiding = true;
    } else if (!hide && g_hiding) {
        objedit::HideHarry(false);
        g_hiding = false;
        LOG("dev: noclip: seen by enemies again");
    }
}

void ToggleNoclip(void* h) {
    g_noclip = !g_noclip;
    g_flyValid = false;
    if (!g_noclip && h) {
        F(h, 0x330) = 0, F(h, 0x334) = 0;  // drop straight down, no leftover speed
    }
    LOG("dev: noclip %s", g_noclip ? "on" : "off");
    diag::Event("noclip %s", g_noclip ? "on" : "off");
}

int16_t State(void* h) { return *reinterpret_cast<int16_t*>(static_cast<char*>(h) + 0x3DC); }

// While flying, Harry's state machine is frozen in idle: nothing else may switch his state (the
// out-of-world fall kill, landing, hits). Idle also gives the follow camera its normal mode; in
// "falling" the camera stops orbiting and hangs back (the death-fall view).
bool __fastcall Switch_H(void* h, void* edx, int state, int run) {
    const bool harry = h == reinterpret_cast<void*>(*reinterpret_cast<volatile uintptr_t*>(0x917034));
    if (harry && verbose::On() && state != State(h) && !(g_noclip && !g_allowSwitch)) {  // (not the ones noclip refuses: every frame)  // (a switch to the current state is ignored by the game: CheckStateChanges asks for walkrun every frame the stick is held)
        auto name = [](int st) -> const char* {
            if (st < 0 || st > 200) return "?";
            const uintptr_t p = *reinterpret_cast<const uintptr_t*>(0x8EAB38 + static_cast<uintptr_t>(st) * 0x30 + 4);
            return p >= 0x401000 && p < 0x95B000 ? reinterpret_cast<const char*>(p) : "?";
        };
        const int cur = State(h);
        verbose::Log("harry", "state %d %s -> %d %s from %p%s", cur, name(cur), state, name(state), __builtin_return_address(0),
                     g_noclip && !g_allowSwitch ? " (refused: noclip)" : "");
    }
    if (g_noclip && !g_allowSwitch && harry && (state == 118 || state == 88 || state == 145)) {
        ToggleNoclip(h);  // a cutscene / scripted walk takes Harry over: land him first
        LOG("dev: noclip ended by a scripted state (%d)", state);
    }
    if (g_noclip && !g_allowSwitch && harry) {
        if (g_blocked++ < 5) LOG("dev: noclip blocked state %d", state);
        return false;
    }
    if (harry && !g_allowSwitch) {
        const int to = bhop::FilterSwitch(h, State(h), state);  // coasting, the heroic dive on a hold (bhop.cpp)
        if (to < 0) return false;
        state = to;
    }
    return oSwitch(h, edx, state, run);
}
void ToIdle(void* h) {
    if (!oSwitch || State(h) == 0) return;
    g_allowSwitch = true;
    oSwitch(h, nullptr, 0, 0);
    g_allowSwitch = false;
}

// Test hook: a file "ptlefix_cmd.txt" next to the ini with "map <name>", "pos <x> <y> <z>", "save" or
// "reload" (read the ini again) is run
// once and deleted (used to script tests; nothing happens without the file).
void PollCommandFile(void* h) {
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (now - last < 500) return;
    last = now;
    char path[MAX_PATH];
    lstrcpynA(path, ConfigPath(), MAX_PATH);
    char* slash = std::strrchr(path, '\\');
    if (!slash) return;
    lstrcpyA(slash + 1, "ptlefix_cmd.txt");
    FILE* f = std::fopen(path, "r");
    if (!f) return;
    char line[128] = "";
    std::fgets(line, sizeof(line), f);
    std::fclose(f);
    DeleteFileA(path);
    for (size_t n = std::strlen(line); n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ');) line[--n] = 0;
    char map[32];
    float p[3];
    if (std::strncmp(line, "reload", 6) == 0) {  // re-read the ini (tests switch settings without a restart)
        LoadConfig(ConfigPath());
        LOG("dev: command: reload (settings read again)");
    } else if (std::strncmp(line, "save", 4) == 0) {
        LOG("dev: command: save here");
        InterlockedExchange(&g_saveHere, 1);
    } else if (std::strncmp(line, "peek ", 5) == 0 || std::strncmp(line, "poke ", 5) == 0) {
        // "peek <hex address> [bytes]" logs memory; "poke <hex address> <hex byte> ..." writes bytes
        char* end = nullptr;
        const uintptr_t a = std::strtoul(line + 5, &end, 16);
        if (line[1] == 'e') {
            int n = static_cast<int>(std::strtol(end, nullptr, 10));
            if (n <= 0 || n > 64) n = 16;
            char hex[64 * 3 + 1] = "";
            if (!IsBadReadPtr(reinterpret_cast<void*>(a), n))
                for (int i = 0; i < n; ++i) std::snprintf(hex + i * 3, 4, "%02X ", reinterpret_cast<const uint8_t*>(a)[i]);
            LOG("dev: peek %08X: %s", static_cast<unsigned>(a), hex[0] ? hex : "(unreadable)");
        } else {
            uint8_t b[32];
            int n = 0;
            while (n < 32) {
                char* e2 = nullptr;
                const unsigned long v = std::strtoul(end, &e2, 16);
                if (e2 == end) break;
                b[n++] = static_cast<uint8_t>(v);
                end = e2;
            }
            if (n) patch::Write(a, b, n);
            LOG("dev: poke %08X: %d bytes", static_cast<unsigned>(a), n);
        }
    } else if (std::strncmp(line, "bits ", 5) == 0) {
        // "bits <hex mask> [frames]": the controller's buttons (+0x58 / +0x6C) pressed for a few frames
        char* e = nullptr;
        const unsigned long m = std::strtoul(line + 5, &e, 16);
        int fr = static_cast<int>(std::strtol(e, nullptr, 10));
        input::InjectButtons(static_cast<uint32_t>(m), fr > 0 ? fr : 6);
        LOG("dev: command: bits %08lX for %d frames", m, fr > 0 ? fr : 6);
    } else if (std::strncmp(line, "chain ", 6) == 0) {
        // "chain <hex address> <hex offset> ...": follows pointers ([[addr]+off]+off...) and logs each step
        char* p = line + 6;
        uintptr_t a = std::strtoul(p, &p, 16);
        char out[256];
        int n = std::snprintf(out, sizeof(out), "%08X", static_cast<unsigned>(a));
        for (;;) {
            char* e = nullptr;
            const unsigned long off = std::strtoul(p, &e, 16);
            if (e == p) break;
            p = e;
            if (IsBadReadPtr(reinterpret_cast<void*>(a), 4)) {
                n += std::snprintf(out + n, sizeof(out) - n, " -> (bad)");
                a = 0;
                break;
            }
            a = *reinterpret_cast<const uintptr_t*>(a) + off;
            n += std::snprintf(out + n, sizeof(out) - n, " -> %08X", static_cast<unsigned>(a));
            if (n >= static_cast<int>(sizeof(out)) - 16) break;
        }
        if (a && !IsBadReadPtr(reinterpret_cast<void*>(a), 4))
            std::snprintf(out + n, sizeof(out) - n, " = %08X (%g)", *reinterpret_cast<const unsigned*>(a), *reinterpret_cast<const float*>(a));
        LOG("dev: chain %s", out);
    } else if (std::strncmp(line, "state ", 6) == 0) {
        // "state <n>": Harry's SwitchState (vcall +0x198(state, 1))
        const int st = std::atoi(line + 6);
        if (st >= 0 && st < 146) {
            using Switch_t = void(__thiscall*)(void*, int, int);
            reinterpret_cast<Switch_t>((*reinterpret_cast<void***>(h))[0x198 / 4])(h, st, 1);
            LOG("dev: command: state %d", st);
        }
    } else if (std::strncmp(line, "noclip", 6) == 0) {  // tests: noclip on / off
        ToggleNoclip(h);
    } else if (std::strncmp(line, "heroics", 7) == 0) {
        // "heroics": the six heroic upgrades owned (+0x1904 .. +0x192C, every 8 bytes; HarryHasHeroic 0x4EA610)
        for (int i = 0; i < 6; ++i) *reinterpret_cast<uint32_t*>(static_cast<char*>(h) + 0x1904 + 8 * i) = 1;
        LOG("dev: command: heroics");
    } else if (std::strncmp(line, "give", 4) == 0) {  // "give": everything (GiveAll)
        GiveAll(h);
    } else if (std::strncmp(line, "pick ", 5) == 0) {  // "pick <x> <y>": the texture picker at that spot (menu coordinates), logged
        float x = 0, y = 0;
        if (std::sscanf(line + 5, "%f %f", &x, &y) == 2) texpick::Request(x, y);
    } else if (std::strncmp(line, "objs", 4) == 0) {  // instances near Harry, logged
        objedit::LogNear(line[4] ? static_cast<float>(std::atof(line + 4)) : 30.0f);
    } else if (std::strncmp(line, "testmode", 8) == 0) {  // "testmode off", or "testmode <keep list>" (e.g. torch,ao)
        const char* arg = line + 8;
        while (*arg == ' ') ++arg;
        if (std::strncmp(arg, "off", 3) == 0) testmode::Set(false);
        else testmode::Only(arg);
    } else if (std::strncmp(line, "springs", 7) == 0) {  // the jiggle springs' debug view on / off
        g_cfg.jiggleView = !g_cfg.jiggleView;
        LOG("dev: command: springs %s", g_cfg.jiggleView ? "on" : "off");
    } else if (std::strncmp(line, "fullbright", 10) == 0) {  // "fullbright" toggles, "fullbright 0/1" sets
        fullbright::Set(line[10] == ' ' ? line[11] == '1' : !fullbright::On());
        LOG("dev: command: fullbright %d", fullbright::On() ? 1 : 0);
    } else if (std::strncmp(line, "restart", 7) == 0) {  // F1 > Restart the game, for tests
        LOG("dev: command: restart");
        overlay::Restart();
    } else if (std::strncmp(line, "hint ", 5) == 0) {  // "hint <DialogStrings row>": the game's QueueDialog, as a script would
        static char hn[64];
        lstrcpynA(hn, line + 5, sizeof(hn));
        static const char* hp = hn;
        const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
        if (game >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(game), 4)) {
            const uintptr_t fn = *reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const uintptr_t*>(game) + 0x1C);
            reinterpret_cast<void(__thiscall*)(void*, const char**, int, int, float)>(fn)(reinterpret_cast<void*>(game), &hp, 1, 1, 6.0f);
            LOG("dev: command: hint %s", hn);
        }
    } else if (std::sscanf(line, "tip %31s", map) == 1) {
        tutorials::QueueTest(map);
    } else if (std::sscanf(line, "map %31s", map) == 1) {
        LOG("dev: command: map %s", map);
        levels::Request(map);
    } else if (std::sscanf(line, "proto %31s", map) == 1) {
        LOG("dev: command: proto %s", map);
        if (!protolevels::PlayLevel(levels::Hash(map))) LOG("dev: %s: no prototype level of it imported", map);
    } else if (std::strncmp(line, "ripple", 6) == 0) {
        // "ripple <x> <y> [vx vy] [n]": n ripples (as the raft's or an eel's: velocity, steered by id)
        // at x y on the water there, for testing hi-res water's effects
        float r[4] = {0, 0, 0, 0};
        int n = 1;
        if (std::sscanf(line + 6, "%f %f %f %f %d", &r[0], &r[1], &r[2], &r[3], &n) >= 2) water::TestRipple(r[0], r[1], r[2], r[3], n);
    } else if (std::sscanf(line, "pos %f %f %f", &p[0], &p[1], &p[2]) == 3) {
        LOG("dev: command: pos %.1f %.1f %.1f", p[0], p[1], p[2]);
        SetPos(h, p);
        std::memcpy(g_fly, p, sizeof(g_fly));
    }
}

// ---- save anywhere. A save point's script calls SetSaveLastPos(1) (6:145, 0x53E920: Harry +0x6ED =
// +0x6EC, +0x6EC = 1) and StartSaveUi() (6:317, 0x540BE0: the main game's display mode,
// [0x910580] +0x28, becomes 5 = the save screen; 0 = normal play). Doing the same from the menu opens
// the save screen anywhere. The save keeps the progress (items, treasures, story), not a position:
// a loaded game starts at the area's entrance, as with the game's own save points.
bool SaveableState(int st) { return st == 0 || (st >= 1 && st <= 8) || st == 36 || st == 45; }  // idles, walk/run, turn, look around
bool g_restoreFlag = false;
void SaveHereTick(void* h) {
    if (g_restoreFlag) {  // the save screen closed: Harry's flag back as the script would
        const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
        if (game && !IsBadReadPtr(reinterpret_cast<void*>(game + 0x28), 4) && *reinterpret_cast<const int32_t*>(game + 0x28) == 0) {
            uint8_t* hb = static_cast<uint8_t*>(h);
            hb[0x6EC] = hb[0x6ED];
            g_restoreFlag = false;
        }
    }
    if (!InterlockedExchange(&g_saveHere, 0)) return;
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (!game || IsBadReadPtr(reinterpret_cast<void*>(game + 0x28), 4)) {
        g_saveMsg = "Not in a game.";
        return;
    }
    volatile int32_t& mode = *reinterpret_cast<volatile int32_t*>(game + 0x28);
    const int st = State(h);
    LOG("dev: save here requested (display mode %d, Harry state %d)", static_cast<int>(mode), st);
    if (g_noclip || !SaveableState(st)) {
        g_saveMsg = "Stand still on the ground first (not flying, jumping, swimming or in a cutscene).";
        return;
    }
    if (mode != 0) {
        g_saveMsg = "Only from normal play (no menu or dialog open).";
        return;
    }
    uint8_t* hb = static_cast<uint8_t*>(h);
    hb[0x6ED] = hb[0x6EC];
    hb[0x6EC] = 1;
    mode = 5;
    g_restoreFlag = true;
    g_saveMsg = "The save screen is open.";
    LOG("dev: save screen opened at %.1f %.1f %.1f", F(h, 0x870), F(h, 0x874), F(h, 0x878));
}

// the command file's "map" lines also from the render thread: a level whose script holds Harry
// (his state logic not running) would otherwise never see them (test tours)
DWORD g_lastHarryPoll = 0;
void PollCommandFile(void* h);
void PollCommandFileFromFrame() {
    if (!g_cfg.devFeatures || GetTickCount() - g_lastHarryPoll < 1000) return;
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (now - last < 1000) return;
    last = now;
    char path[MAX_PATH];
    lstrcpynA(path, ConfigPath(), MAX_PATH);
    char* slash = std::strrchr(path, '\\');
    if (!slash) return;
    lstrcpyA(slash + 1, "ptlefix_cmd.txt");
    FILE* f = std::fopen(path, "r");
    if (!f) return;
    char line[128] = "", map[32];
    std::fgets(line, sizeof(line), f);
    std::fclose(f);
    // memory commands work anywhere (menus, dialogs that pause Harry)
    if (std::strncmp(line, "peek ", 5) == 0 || std::strncmp(line, "poke ", 5) == 0 || std::strncmp(line, "chain ", 6) == 0 ||
        std::strncmp(line, "bits ", 5) == 0)
        return PollCommandFile(nullptr);
    if (GetTickCount() - g_lastHarryPoll < 5000) return;
    const bool proto = std::sscanf(line, "proto %31s", map) == 1;
    if (!proto && std::sscanf(line, "map %31s", map) != 1) return;  // other commands need Harry
    DeleteFileA(path);
    LOG("dev: command (Harry held): %s %s", proto ? "proto" : "map", map);
    if (proto) protolevels::PlayLevel(levels::Hash(map));
    else levels::Request(map);
}

// How deep Harry's state logic runs: 1 for the frame's own call, 2 and more for the new state's
// logic that SwitchState(state, 1) runs inside the old one's (bhop.cpp waits for the real frame).
int g_stateDepth = 0;
struct DepthGuard {
    DepthGuard() { ++g_stateDepth; }
    ~DepthGuard() { --g_stateDepth; }
};
void __fastcall RunState_H(void* h) {
    DepthGuard depth;
    g_lastHarryPoll = GetTickCount();
    tutorials::FeatureTick();
    SaveHereTick(h);
    if (InterlockedExchange(&g_giveAll, 0)) GiveAll(h);
    if (g_cfg.devFeatures) PollCommandFile(h);
    exits::Tick(h);
    bhop::DiveKeyTick(h);
    NoclipProperties(h);
    if (g_goPending && levels::InLevel() && lstrcmpiA(LoadedMap().c_str(), g_goMap) == 0 && levels::LoadCount() > g_goAfter) {
        g_goPending = false;
        SetPos(h, g_goPos);
        std::memcpy(g_fly, g_goPos, sizeof(g_fly));
        F(h, 0x330) = 0, F(h, 0x334) = 0;
        LOG("dev: went to %.1f %.1f %.1f in %s", g_goPos[0], g_goPos[1], g_goPos[2], g_goMap);
    }
    if (!overlay::IsOpen() && g_cfg.devFeatures) {
        if (Pressed(g_keyNoclip, 0)) ToggleNoclip(h);
        if (Pressed(g_keySave, 1) && GetPos(h, g_saved)) {
            g_haveSaved = true;
            LOG("dev: position saved (%.1f %.1f %.1f)", g_saved[0], g_saved[1], g_saved[2]);
        }
        if (Pressed(g_keyLoad, 2) && g_haveSaved) {
            SetPos(h, g_saved);
            std::memcpy(g_fly, g_saved, sizeof(g_fly));
            F(h, 0x330) = 0, F(h, 0x334) = 0;
        }
    }
    if (!g_noclip) {
        oRunState(h);
        return;
    }
    float p[3];
    if (!g_flyValid) {  // the flight keeps its own position (nothing in the game moves Harry meanwhile)
        if (!GetPos(h, g_fly)) {
            oRunState(h);
            return;
        }
        g_flyValid = true;
    }
    std::memcpy(p, g_fly, sizeof(p));
    ToIdle(h);
    // the idle state's own logic still runs: it is what starts and advances the idle animation (a
    // switch into idle only queues it; skipping the logic left Harry in his bind pose, a T-pose,
    // whenever noclip began from a jump or a run). Whatever it does to his position and speed is
    // overwritten below; the state switches it asks for (falling...) are refused by Switch_H.
    oRunState(h);
    float dt = *reinterpret_cast<float*>(kDt);
    if (!(dt > 0 && dt < 0.25f)) dt = 1.0f / 60;
    const float s0 = F(h, 0xB80), s1 = F(h, 0xB84);
    float dx = s1 * F(h, 0x440) - s0 * F(h, 0x44C), dy = s1 * F(h, 0x444) - s0 * F(h, 0x450);
    float dz = (Held(8) ? 1.0f : 0.0f) - (Held(9) ? 1.0f : 0.0f);
    const float sp = g_speed * (Held(11) ? 3.0f : 1.0f);
    p[0] += dx * sp * dt;
    p[1] += dy * sp * dt;
    p[2] += dz * sp * dt;
    F(h, 0x330) = 0, F(h, 0x334) = 0, F(h, 0x344) = 0;
    std::memcpy(g_fly, p, sizeof(p));
    SetPos(h, p);
}

void LoadCfg() {
    const char* ini = ConfigPath();
    g_keyNoclip = GetPrivateProfileIntA("Dev", "NoclipKey", 'V', ini);
    g_keySave = GetPrivateProfileIntA("Dev", "SavePosKey", VK_F6, ini);
    g_keyLoad = GetPrivateProfileIntA("Dev", "LoadPosKey", VK_F7, ini);
    char b[32];
    GetPrivateProfileStringA("Dev", "NoclipSpeed", "30", b, sizeof(b), ini);
    g_speed = static_cast<float>(std::atof(b));
    if (!(g_speed > 0)) g_speed = 30;
}

const char* KeyName(int vk) {
    static char b[32];
    UINT sc = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    if (vk >= VK_F1 && vk <= VK_F24) {
        std::snprintf(b, sizeof(b), "F%d", vk - VK_F1 + 1);
        return b;
    }
    if (!GetKeyNameTextA(static_cast<LONG>(sc << 16), b, sizeof(b))) std::snprintf(b, sizeof(b), "key %d", vk);
    return b;
}

}  // namespace

bool Noclip() { return g_noclip; }
// [Debug] BootMap=<map> (F1 > Tuning > Testing "Start in"): at startup, straight into that map: the
// title screen's Esc is pressed until the book menu is up, then a new game is started into the map.
// For testing (the debug box loads in seconds); empty = the normal start. [Debug] BootOnce (written
// by the launcher's level studio and the level repair's restarts) does the same for one start only.
void BootTick() {
    static int stage = 0;  // 0 read the setting, 1 waiting for the book, 2 done
    static char map[32] = "";
    static DWORD next = 0, since = 0;
    if (stage == 2) return;
    if (stage == 0) {
        GetPrivateProfileStringA("Debug", "BootOnce", "", map, sizeof(map), ConfigPath());
        if (map[0]) {
            WritePrivateProfileStringA("Debug", "BootOnce", "", ConfigPath());
            stage = 1;
        } else {
            GetPrivateProfileStringA("Debug", "BootMap", "", map, sizeof(map), ConfigPath());
            stage = map[0] && g_cfg.devFeatures ? 1 : 2;
        }
        if (stage == 1) LOG("dev: starting in \"%s\"", map), since = GetTickCount();
        return;
    }
    const DWORD now = GetTickCount();
    if (now < next) return;
    next = now + 2000;
    if (levels::InLevel() || now - since > 180000) {  // in a level (from a save, or done), or given up
        stage = 2;
        return;
    }
    if (*reinterpret_cast<const volatile uint8_t*>(0x923735)) return;  // loading
    if (!bookmenu::HasBook()) {
        input::PulsePause();  // "Press [Esc] to Begin", or the next logo movie
        return;
    }
    if (std::strncmp(map, "proto:", 6) == 0) {
        if (!protolevels::PlayLevel(levels::Hash(map + 6))) LOG("dev: BootMap %s: no prototype level of it imported", map);
    } else {
        levels::Request(map);
    }
    stage = 2;
}

// [System] SkipToBook: at startup, Esc pressed for the player (every 0.6 s) through the intro reel, the
// title movie and the title screen until the book menu is up
void SkipToBookTick() {
    static int stage = 0;  // 0 waiting for the book, 2 done
    static DWORD next = 0, since = 0;
    if (stage == 2) return;
    if (!g_cfg.skipToBook) {
        stage = 2;
        return;
    }
    const DWORD now = GetTickCount();
    if (!since) since = now;
    if (now < next) return;
    next = now + 600;
    if (levels::InLevel() || bookmenu::HasBook() || now - since > 90000) {
        if (bookmenu::HasBook()) LOG("dev: skip to book: the book menu is up (%.1f s)", (now - since) / 1000.0);
        stage = 2;
        return;
    }
    if (*reinterpret_cast<const volatile uint8_t*>(0x923735)) return;  // loading
    input::PulsePause();
}

void FrameTick() {
    PollCommandFileFromFrame();
    BootTick();
    SkipToBookTick();
    levelrepair::Tick();
}
void RequestGiveAll() { InterlockedExchange(&g_giveAll, 1); }
void RequestSaveHere() {
    g_saveMsg = "";
    InterlockedExchange(&g_saveHere, 1);
}
const char* SaveHereMessage() { return g_saveMsg; }
int NoclipKey() { return g_keyNoclip; }
int SaveKey() { return g_keySave; }
int LoadKey() { return g_keyLoad; }
// put Harry at `pos` (feet) in `map`, loading it first when another map is on
void GoTo(const char* map, const float* pos) {
    std::memcpy(g_goPos, pos, sizeof(g_goPos));
    lstrcpynA(g_goMap, map, sizeof(g_goMap));
    g_goPending = true;
    g_goAfter = -1;
    if (!levels::InLevel() || lstrcmpiA(LoadedMap().c_str(), map) != 0) levels::Request(map);
}
// load `map` (again, if it's the one on) and put Harry at `pos` once it's up
void GoToAfterLoad(const char* map, const float* pos) {
    std::memcpy(g_goPos, pos, sizeof(g_goPos));
    lstrcpynA(g_goMap, map, sizeof(g_goMap));
    g_goAfter = levels::LoadCount();
    g_goPending = true;
    levels::Request(map);
}
void SetNoclip(bool on) {
    if (!g_cfg.devFeatures) on = false;
    if (on != g_noclip) ToggleNoclip(reinterpret_cast<void*>(*reinterpret_cast<volatile uintptr_t*>(0x917034)));
}

void DrawSection() {
    if (!g_cfg.devFeatures) return;
    ImGui::SeparatorText("Developer");
    uintptr_t h = *reinterpret_cast<volatile uintptr_t*>(0x917034);
    const bool inLevel = levels::InLevel() && h;
    if (ImGui::Checkbox("Noclip (fly through everything)", &g_noclip)) {
        g_flyValid = false;
        LOG("dev: noclip %s", g_noclip ? "on" : "off");
        if (!g_noclip && inLevel) F(reinterpret_cast<void*>(h), 0x330) = 0, F(reinterpret_cast<void*>(h), 0x334) = 0;
    }
    ImGui::Indent();
    ImGui::Checkbox("immortal while flying", &g_cfg.noclipImmortal);
    ImGui::SameLine();
    ImGui::Checkbox("hidden from enemies while flying", &g_cfg.noclipHidden);
    menu::Help("Noclip's own properties, each on or off: nothing hurts Harry while he flies, and enemies don't see\n"
               "him (they stop chasing and attacking). Off: noclip only flies.");
    ImGui::Unindent();
    if (inLevel && ImGui::TreeNode("Test the texts on screen")) {
        // every hint, caption, area name and "To <level>" the game has, shown as it would be
        static std::vector<std::string> rows;
        static int pick = 0;
        if (rows.empty() || ImGui::SmallButton("Reload the list")) rows = tutorials::DialogRowNames();
        if (!rows.empty()) {
            if (pick >= static_cast<int>(rows.size())) pick = 0;
            ImGui::SetNextItemWidth(260 * menu::Scale());
            if (ImGui::BeginCombo("##hintrow", rows[static_cast<size_t>(pick)].c_str(), ImGuiComboFlags_HeightLarge)) {
                for (int i = 0; i < static_cast<int>(rows.size()); ++i)
                    if (ImGui::Selectable(rows[static_cast<size_t>(i)].c_str(), i == pick)) pick = i;
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Show")) tutorials::QueueHint(rows[static_cast<size_t>(pick)].c_str());
            ImGui::SameLine();
            if (ImGui::Button("Next")) pick = (pick + 1) % static_cast<int>(rows.size()), tutorials::QueueHint(rows[static_cast<size_t>(pick)].c_str());
        }
        if (ImGui::Button("Expanded Edition tips")) tutorials::QueueTest("all");
        menu::Help("The game's DialogStrings rows (hints, \"name <level>\" area names, \"enter <level>\" exits, captions, item boxes)\n"
                   "queued as the game's scripts do, and every Expanded Edition tip. Close the menu to see them.");
        ImGui::TreePop();
    }
    {
        bool fb = fullbright::On();
        if (ImGui::Checkbox("Full bright (no lighting)", &fb)) fullbright::Set(fb);
        menu::Help("Like mat_fullbright 1: every surface shows its texture at full brightness, without the baked light,\n"
                   "light maps or shading (for looking at textures and level geometry). Not saved.");
    }
    char tip[256];
    std::snprintf(tip, sizeof(tip),
                  "Key: %s. Move with the movement keys (camera-relative), Jump flies up, Crouch flies down, Run is 3x faster.\n"
                  "Harry's states (gravity, landing, hits) pause while flying.",
                  KeyName(g_keyNoclip));
    menu::Help(tip);
    ImGui::SetNextItemWidth(200 * menu::Scale());
    if (ImGui::SliderFloat("Noclip speed", &g_speed, 5.0f, 200.0f, "%.0f units/s", ImGuiSliderFlags_Logarithmic) || ImGui::IsItemDeactivatedAfterEdit()) {
        char b[32];
        std::snprintf(b, sizeof(b), "%.1f", g_speed);
        WritePrivateProfileStringA("Dev", "NoclipSpeed", b, ConfigPath());
    }
    ImGui::Text("Saved position: %s", g_haveSaved ? "" : "none");
    if (g_haveSaved) {
        ImGui::SameLine();
        ImGui::Text("%.1f %.1f %.1f", g_saved[0], g_saved[1], g_saved[2]);
    }
    std::snprintf(tip, sizeof(tip), "%s saves Harry's position, %s puts him back there (same map).", KeyName(g_keySave), KeyName(g_keyLoad));
    menu::Help(tip);
    float ts = *reinterpret_cast<volatile float*>(kTimeScale);
    ImGui::SetNextItemWidth(200 * menu::Scale());
    if (ImGui::SliderFloat("Game speed", &ts, 0.1f, 3.0f, "%.2fx")) *reinterpret_cast<volatile float*>(kTimeScale) = ts;
    ImGui::SameLine();
    if (ImGui::SmallButton("1x")) *reinterpret_cast<volatile float*>(kTimeScale) = 1.0f;
    menu::Help("Everything, sound pitch included (the slow/fast motion cheats set the same value). Lasts until a map loads.");
    if (inLevel && ImGui::Button("Reload this map")) {
        const uintptr_t mgr = *reinterpret_cast<volatile uintptr_t*>(0x91F858);
        const uintptr_t lvl = mgr ? *reinterpret_cast<uintptr_t*>(mgr + 0x1C) : 0;
        const char* nm = lvl ? *reinterpret_cast<const char* const*>(lvl + 4) : nullptr;
        if (nm && !IsBadReadPtr(nm, 1)) {
            char b[32];
            lstrcpynA(b, nm, sizeof(b));
            levels::Request(b);
        }
    }
    ImGui::Checkbox("Diagnostic trace (ptlefix_trace.log)", &g_cfg.debugTrace);
    menu::Help("Same as System > Diagnostic trace: a record of what the game and the mod do while you play, for bug reports.");
}

void Install() {
    LoadCfg();
    oRunState = reinterpret_cast<Fn_t>(patch::Detour(0x4B1D20, "55 8B EC 51 89 4D FC", reinterpret_cast<void*>(&RunState_H)));
    oSwitch = reinterpret_cast<Switch_t>(patch::Detour(0x4B1D60, "55 8B EC 81 EC CC 00 00 00", reinterpret_cast<void*>(&Switch_H)));
    LOG("dev: Harry's state logic %s, state switch %s (noclip key %s)", oRunState ? "hooked" : "NOT hooked", oSwitch ? "hooked" : "NOT hooked",
        KeyName(g_keyNoclip));
}

int StateDepth() { return g_stateDepth; }

}  // namespace dev
