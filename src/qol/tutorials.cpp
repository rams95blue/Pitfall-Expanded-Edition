// Tutorial boxes for the Expanded Edition's own controls, shown in the game's own hint box.
//
// The game's hints ("Hold [Crouch] to Roll!") are rows of the DialogStrings table of ui.qdp (16-byte
// rows: +0 ELocString* text with <prompt cmd=JUMP> button icons and <justify align=center> markup,
// +4 a sound/hash, +8 the box type). Scripts show one with QueueDialogHint (0x5411D0), which marks
// it seen in the save-game variables and calls the main game's QueueDialog (EMainGame vf 0x1C,
// 0x51AF90, thiscall(char** name, bool, bool, float seconds); -1 = until dismissed). QueueDialog
// looks the name up through FindRow (0x63A8D0, hooked in bookmenu.cpp), so rows named "ee.hint.*"
// are served from here: clones of "a70 roll hint" with our text.
//
// Each tip shows once (remembered in [Tutorials] of ptlefix.ini); Gameplay > "Show the tips again"
// resets them. [Gameplay] Tutorials=0 turns them off.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "diag.h"

namespace overlay { bool IsOpen(); }
namespace levels { bool InLevel(); }

namespace tutorials {
namespace {

struct Tip {
    const char* id;       // row name after "ee.hint."
    const wchar_t* text;  // the game's markup
};

// prompt names seen in the game's own hints: JUMP, CROUCH, STRIKE, SNEAK, SWIM, HEROIC_SHIFT,
// "prompt left analog stick lr", "prompt right analog stick ud"...
const Tip kTips[] = {
    {"bhop", L"<justify align = center>Jump right as you land to keep your speed!<br>Hold<prompt cmd=JUMP>to keep hopping."},
    {"strafe", L"<justify align = center>In the air, hold<prompt cmd=\"prompt left analog stick lr\">and turn the camera the same way<br>to gain speed!"},
    {"rolljump", L"<justify align = center>While rolling, press<prompt cmd=JUMP>to hop.<br>Let go of<prompt cmd=CROUCH>in the air to fly out with the roll's speed!"},
    {"airdash", L"<justify align = center>Press<prompt cmd=HEROIC_SHIFT>in the air to Dash forward!<br>Once per jump."},
    {"vineclimb", L"<justify align = center>Hold<prompt cmd=CROUCH>and push up or down<br>to climb while swinging!"},
};

struct Row {
    const wchar_t* text;  // ELocString
    std::vector<uint8_t> bytes;
    void* from = nullptr;
};
std::vector<Row>& Rows() {
    static std::vector<Row> rows(sizeof(kTips) / sizeof(kTips[0]));
    return rows;
}

bool g_seenLoaded = false;
std::vector<bool> g_seen;

void LoadSeen() {
    if (g_seenLoaded) return;
    g_seenLoaded = true;
    g_seen.assign(sizeof(kTips) / sizeof(kTips[0]), false);
    for (size_t i = 0; i < g_seen.size(); ++i) g_seen[i] = GetPrivateProfileIntA("Tutorials", kTips[i].id, 0, ConfigPath()) != 0;
}

int Index(const char* id) {
    for (size_t i = 0; i < sizeof(kTips) / sizeof(kTips[0]); ++i)
        if (!std::strcmp(kTips[i].id, id)) return static_cast<int>(i);
    return -1;
}

double g_lastShown = 0;
double Now() { return GetTickCount() / 1000.0; }

}  // namespace

// bookmenu.cpp's FindRow hook: "ee.hint.<id>" in DialogStrings. `templ` is the row of a game hint.
void* ServeRow(const char* name, const void* templ, uint32_t rowSize) {
    if (std::strncmp(name, "ee.hint.", 8) || !templ) return nullptr;
    const int i = Index(name + 8);
    if (i < 0) return nullptr;
    Row& r = Rows()[static_cast<size_t>(i)];
    if (r.from != templ || r.bytes.size() != rowSize) {
        r.from = const_cast<void*>(templ);
        r.bytes.assign(static_cast<const uint8_t*>(templ), static_cast<const uint8_t*>(templ) + rowSize);
        r.text = kTips[i].text;
        if (!std::strcmp(kTips[i].id, "vineclimb")) {  // the button chosen in Gameplay > Vines
            switch (g_cfg.vineClimbButton) {
                case 0x20: r.text = L"<justify align = center>Hold<prompt cmd=HEROIC_SHIFT>and push up or down<br>to climb while swinging!"; break;
                case 0x02: r.text = L"<justify align = center>Hold<prompt cmd=SNEAK>and push up or down<br>to climb while swinging!"; break;
                case 0x01: r.text = L"<justify align = center>Hold<prompt cmd=LOOK_AROUND>and push up or down<br>to climb while swinging!"; break;
                case 0: r.text = L"<justify align = center>Push up or down to climb, even while swinging!"; break;
                default: break;
            }
        }
        const void* loc = &r.text;  // ELocString = { wchar_t* }
        std::memcpy(r.bytes.data(), &loc, 4);
    }
    return r.bytes.data();
}

// game thread. True if the box was queued.
bool Show(const char* id) {
    if (!g_cfg.tutorials || !levels::InLevel() || overlay::IsOpen()) return false;
    LoadSeen();
    const int i = Index(id);
    if (i < 0 || g_seen[static_cast<size_t>(i)]) return false;
    if (Now() - g_lastShown < 12.0) return false;  // one at a time
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (game < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(game), 12) || *reinterpret_cast<const int*>(game + 8) != 1) return false;
    const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(game);
    const uintptr_t fn = *reinterpret_cast<const uintptr_t*>(vt + 0x1C);
    if (fn < 0x401000 || fn > 0x800000) return false;
    static char name[48];
    std::snprintf(name, sizeof(name), "ee.hint.%s", id);
    static const char* namePtr = name;
    using Queue_t = void(__thiscall*)(void*, const char**, int, int, float);
    reinterpret_cast<Queue_t>(fn)(reinterpret_cast<void*>(game), &namePtr, 1, 1, 8.0f);
    g_seen[static_cast<size_t>(i)] = true;
    g_lastShown = Now();
    WritePrivateProfileStringA("Tutorials", id, "1", ConfigPath());
    LOG("tutorials: %s shown", id);
    diag::Event("tutorial box %s", id);
    return true;
}

void ResetSeen() {
    LoadSeen();
    for (size_t i = 0; i < g_seen.size(); ++i) {
        g_seen[i] = false;
        WritePrivateProfileStringA("Tutorials", kTips[i].id, "0", ConfigPath());
    }
}

}  // namespace tutorials
