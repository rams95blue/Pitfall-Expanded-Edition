// The console cheat codes, as toggles in the F1 menu ("Cheats" tab).
//
// The PC build still contains the console cheat system (cheats.cpp, 0x42D7B0): while the
// ENABLE_CHEAT action is held, face/d-pad presses are collected as letters (u d l r for the d-pad,
// t x s c for triangle/cross/square/circle), the string's CRC32 is compared against a list and a
// matching code sets a byte flag at 0x90DA18 + n. The PC port never binds ENABLE_CHEAT, so the
// codes cannot be entered. The flags are cleared once at startup (0x42D730, called from the
// EMainGame constructor at 0x5107DB) and read where the effect happens:
//
//   0x90DA18  luducuu      play as Nicole        EIHarry::Init 0x4ADB38 swaps in nichole_as_harry
//   0x90DA19  culrudcrud   play as Native        ... NativeAthleteModel
//   0x90DA1F  tldscttl     original Harry        ... harrymodel_original (1982 look)
//             (18/19/1F are mutually exclusive; the model is chosen when Harry is created, so
//              they apply from the next level load / continue)
//   0x90DA1C  txussucs     slow motion 1/2       level start 0x5096FD sets time scale 0x8F1E98
//                                                (the menu also writes it directly)
//   0x90DA1D  usucctuu     slow motion 1/3
//   0x90DA1E  turdssuc     fast motion 1.5x
//   0x90DA1B  txusruls     (clears 1C-1E; level init sets the Havok world's +0x50 to 0.5)
//   0x90DA1A  scudducs     zero gravity          level init 0x50A693 sets the Havok gravity to 0
//   0x90DA20  cclrcsxuc    Pitfall II unlocked   front-end emulator check 0x5E37C0 (EMU1)
//   0x90DA21  lrlrttt      Pitfall! unlocked     ... (EMU2)
//   0x90DA22  lxcsxux      smoke bomb            HUD inventory maps the "grenade" (smoke bomb)
//                                                item instead of the shield (0x5C96DC)
//   0x90DA23  lscdsxsc     bottomless canteen    canteen.cpp 0x42CF26 skips the decrement
//   0x90DA24  lrcucrl      hyper punch           harrymove.cpp 0x4D607E skips the attack
//                                                timing check (+0x3D0 vs table 0x8EE0FC, 0.16-0.36 s
//                                                per combo step); name from the console code lists
//
// [Cheats] in ptlefix.ini lists the flags to switch on at startup (Keep=1).
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../ui/menu.h"

namespace dev { void DrawSection(); }
namespace tuning { void TestingAndMaps(); }

namespace cheats {
namespace {

constexpr uintptr_t kFlags = 0x90DA18;
constexpr uintptr_t kTimeScale = 0x8F1E98;
constexpr uintptr_t kResetCall = 0x5107DB;
constexpr uintptr_t kReset = 0x42D730;

struct Cheat {
    int flag;           // 0x90DA18 + flag
    const char* key;    // ini key
    const char* name;
    const char* help;
    const char* code;   // console code (hold the cheat button)
    int group;          // 0 = independent; same group = only one on
    float scale = 1.0f; // group 2: game speed
};

const Cheat kCheats[] = {
    {0x00, "Nicole", "Play as Nicole", "Takes effect when Harry is next created (load a save or change area).",
     "Left, Up, Down, Up, Circle, Up, Up", 1},
    {0x01, "Native", "Play as the Native athlete", "Takes effect when Harry is next created.",
     "Circle, Up, Left, Right, Up, Down, Circle, Right, Up, Down", 1},
    {0x07, "ClassicHarry", "Original (1982) Harry", "Takes effect when Harry is next created.",
     "Triangle, Left, Down, Square, Circle, Triangle, Triangle, Left", 1},
    {0x04, "Slow2", "Slow motion (1/2 speed)", "Game speed and sound pitch.", "Triangle, Cross, Up, Square, Square, Up, Circle, Square", 2, 0.5f},
    {0x05, "Slow3", "Slow motion (1/3 speed)", nullptr, "Up, Square, Up, Circle, Circle, Triangle, Up, Up", 2, 0.333333f},
    {0x06, "Fast", "Fast motion (1.5x speed)", nullptr, "Triangle, Up, Right, Down, Square, Square, Up, Circle", 2, 1.5f},
    {0x02, "ZeroGravity", "Zero gravity for physics objects",
     "Havok objects (crates, debris, ...) float. Applied when a level loads; Harry is not affected.",
     "Square, Circle, Up, Down, Down, Up, Circle, Square", 0},
    {0x0B, "BottomlessCanteen", "Bottomless canteen", "Drinking never empties the canteen.",
     "Left, Square, Circle, Down, Square, Cross, Square, Circle", 0},
    {0x0C, "HyperPunch", "Hyper punch", "Every punch is a fully charged punch.", "Left, Right, Circle, Up, Circle, Right, Left", 0},
    {0x0A, "SmokeBomb", "Smoke bomb instead of the shield",
     "The shield's inventory slot holds the (otherwise unused) smoke bomb. Applied when the HUD is set up (level load).",
     "Left, Cross, Circle, Square, Cross, Up, Cross", 0},
    {0x09, "Pitfall1", "Unlock Pitfall! (Atari 2600)", "Playable from the extras on the title screen.",
     "Left, Right, Left, Right, Triangle, Triangle, Triangle", 0},
    {0x08, "Pitfall2", "Unlock Pitfall II: Lost Caverns", "Playable from the extras on the title screen.",
     "Circle, Circle, Left, Right, Circle, Square, Cross, Up, Circle", 0},
};

volatile uint8_t* Flag(int i) { return reinterpret_cast<volatile uint8_t*>(kFlags + i); }

void Set(const Cheat& c, bool on) {
    if (on && c.group) {
        for (const Cheat& o : kCheats)
            if (o.group == c.group) *Flag(o.flag) = 0;
    }
    *Flag(c.flag) = on ? 1 : 0;
    if (c.group == 2 && *reinterpret_cast<volatile uint8_t*>(0x8FB988)) {
        // the game applies the speed cheats when a level starts (0x5096FD); set it now as well.
        // (0x8FB988: set by the EMainGame constructor, so the game is up)
        *reinterpret_cast<volatile float*>(kTimeScale) = on ? c.scale : 1.0f;
    }
    LOG("cheats: %s %s", c.key, on ? "on" : "off");
}

bool g_keep = false;

void LoadSaved() {
    const char* ini = ConfigPath();
    g_keep = GetPrivateProfileIntA("Cheats", "Keep", 0, ini) != 0;
    if (!g_keep || !g_cfg.devFeatures) return;
    for (const Cheat& c : kCheats)
        if (GetPrivateProfileIntA("Cheats", c.key, 0, ini)) Set(c, true);
}

void Save() {
    const char* ini = ConfigPath();
    WritePrivateProfileStringA("Cheats", "Keep", g_keep ? "1" : "0", ini);
    for (const Cheat& c : kCheats) WritePrivateProfileStringA("Cheats", c.key, (g_keep && *Flag(c.flag)) ? "1" : "0", ini);
}

// replaces the startup call to the flag reset: reset, then switch on the saved ones
void __cdecl Reset_Hook() {
    reinterpret_cast<void(__cdecl*)()>(kReset)();
    LoadSaved();
}

void Tab() {
    if (!g_cfg.devFeatures) {
        ImGui::TextWrapped("Cheats are locked. Turn on \"Debug and cheat features\" in the launcher (System) to use them.");
        return;
    }
    ImGui::TextWrapped(
        "The console cheat codes are still in the PC game, but no key was ever bound to enter them. "
        "They are switched on here instead. Changes apply immediately unless noted.");
    ImGui::Spacing();
    for (const Cheat& c : kCheats) {
        bool on = *Flag(c.flag) != 0;
        if (ImGui::Checkbox(c.name, &on)) {
            Set(c, on);
            if (g_keep) Save();
        }
        char tip[320];
        snprintf(tip, sizeof(tip), "%s%sConsole code: %s", c.help ? c.help : "", c.help ? "\n" : "", c.code);
        menu::Help(tip);
    }
    ImGui::Separator();
    if (ImGui::Checkbox("Keep these on the next time the game starts", &g_keep)) Save();
    menu::Help("Saved to the [Cheats] section of ptlefix.ini. Off: cheats last until you quit, like on the consoles.");
}
// 0.54: one tab for the developer and test tools (they were split between Gameplay and Cheats): noclip,
// full bright, the texts tester, the debug box, test mode, debug views and probes, and loading any map
void DevTab() {
    dev::DrawSection();
    tuning::TestingAndMaps();
}

}  // namespace

// for the book menu: on/off by ini key
bool Get(const char* key) {
    for (const Cheat& c : kCheats)
        if (!std::strcmp(c.key, key)) return *Flag(c.flag) != 0;
    return false;
}
void Put(const char* key, bool on) {
    if (!g_cfg.devFeatures) return;
    for (const Cheat& c : kCheats)
        if (!std::strcmp(c.key, key)) {
            Set(c, on);
            if (g_keep) Save();
        }
}

void Install() {
    if (patch::RedirectCall(kResetCall, reinterpret_cast<void*>(&Reset_Hook)))
        LOG("cheats: startup hook installed");
    else
        LOG("cheats: startup call not as expected, saved cheats will not be applied");
    menu::AddTab("Cheats", Tab);
    menu::AddTab("Developer", DevTab);
}

}  // namespace cheats
