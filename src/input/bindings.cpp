#include "bindings.h"

#include <cstdio>
#include <cstring>
#include <windows.h>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "keys.h"

namespace bindings {

Bind g_binds[kSlots];

namespace {

// Display order for the menu.
const Action kActions[] = {
    {"Up", "Move forward", 0, false},
    {"Down", "Move back", 1, false},
    {"TurnLeft", "Turn left", 2, false},
    {"TurnRight", "Turn right", 3, false},
    {"Jump", "Jump / confirm", 8, false},
    {"Crouch", "Crouch", 9, false},
    {"Strike", "Strike", 10, false},
    {"Run", "Run", 11, false},
    {"Sneak", "Sneak", 13, false},
    {"Look", "Look", 12, false},
    {"LookLeft", "Look left", 14, false},
    {"LookRight", "Look right", 15, false},
    {"ToggleItem", "Toggle item", 18, false},
    {"ItemUp", "Item up / camera", 4, false},
    {"ItemDown", "Item down / camera", 5, false},
    {"ItemLeft", "Item left / camera", 6, false},
    {"ItemRight", "Item right / camera", 7, false},
    {"Extra100", "Back button (Xbox Back, 0x100)", 17, false},
    {"Extra400", "Right stick click (Xbox, 0x400)", 19, false},
    {"Pause", "Pause (Esc, and a key of yours)", 16, true},
};
constexpr int kActionCount = static_cast<int>(sizeof(kActions) / sizeof(kActions[0]));

struct PresetEntry {
    int slot;
    const char* primary;
    const char* secondary;
};

// Start.exe defaults (table @0x424608 in Start.exe) plus the game's hard-wired keys.
const PresetEntry kOriginal[] = {
    {0, "W", ""}, {1, "S", ""}, {2, "A", ""}, {3, "D", ""},
    {4, "Up", ""}, {5, "Down", ""}, {6, "Left", ""}, {7, "Right", ""},
    {8, "KP2", "Enter"}, {9, "KP8", ""}, {10, "KP4", ""}, {11, "KP6", ""},
    {12, "KP1", ""}, {13, "KP3", ""}, {14, "KP7", ""}, {15, "KP9", ""},
    {16, "Esc", ""}, {17, "Space", ""}, {18, "KP5", ""}, {19, "Space", ""},
};

const PresetEntry kModern[] = {
    {0, "W", ""}, {1, "S", ""}, {2, "A", ""}, {3, "D", ""},
    {4, "Up", ""}, {5, "Down", ""}, {6, "Left", ""}, {7, "Right", ""},
    {8, "Space", "Enter"},
    {9, "LCtrl", ""},
    {10, "F", "Mouse1"},
    {11, "LShift", ""},
    {12, "R", "Mouse2"},
    {13, "C", ""},
    {14, "Q", ""},
    {15, "E", ""},
    {16, "Esc", ""},
    {17, "Backspace", ""},
    {18, "Tab", ""},
    {19, "Backspace", ""},
};

void Fill(const PresetEntry* e, int n) {
    for (int i = 0; i < n; ++i) {
        g_binds[e[i].slot].primary = keys::FromName(e[i].primary);
        g_binds[e[i].slot].secondary = keys::FromName(e[i].secondary);
    }
}

const Action* FindBySlot(int slot) {
    for (const auto& a : kActions)
        if (a.slot == slot) return &a;
    return nullptr;
}

}  // namespace

const Action* Actions(int* count) {
    *count = kActionCount;
    return kActions;
}

void ApplyPreset(Preset p) {
    if (p == Preset::Modern)
        Fill(kModern, static_cast<int>(sizeof(kModern) / sizeof(kModern[0])));
    else
        Fill(kOriginal, static_cast<int>(sizeof(kOriginal) / sizeof(kOriginal[0])));
}

void Load(const char* ini) {
    ApplyPreset(Preset::Modern);
    char buf[128];
    int found = 0;
    for (const auto& a : kActions) {
        GetPrivateProfileStringA("Keyboard", a.key, "\x01", buf, sizeof(buf), ini);
        if (buf[0] == '\x01') continue;
        ++found;
        char* comma = std::strchr(buf, ',');
        if (comma) *comma = 0;
        auto trim = [](char* s) {
            while (*s == ' ') ++s;
            char* e = s + std::strlen(s);
            while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
            return s;
        };
        g_binds[a.slot].primary = keys::FromName(trim(buf));
        g_binds[a.slot].secondary = comma ? keys::FromName(trim(comma + 1)) : 0;
    }
    // Pause is always Esc (the game edge-triggers only DIK 1, and Esc is Back in its menus); the
    // secondary is a key of the player's that presses Esc for it (input.cpp)
    g_binds[16].primary = 0x01;
    if (g_binds[16].secondary == 0x01) g_binds[16].secondary = 0;
    LOG("bindings: %s", found ? "loaded from [Keyboard]" : "no [Keyboard] section, using Modern preset");
}

bool Save(const char* ini) {
    bool ok = true;
    for (const auto& a : kActions) {
        char v[64];
        const Bind& b = g_binds[a.slot];
        if (b.secondary)
            snprintf(v, sizeof(v), "%s, %s", keys::Name(b.primary), keys::Name(b.secondary));
        else
            snprintf(v, sizeof(v), "%s", keys::Name(b.primary));
        ok &= WritePrivateProfileStringA("Keyboard", a.key, v, ini) != 0;
    }
    return ok;
}

uint8_t GameCode(int slot) {
    const Bind& b = g_binds[slot];
    return b.primary ? b.primary : b.secondary;
}

void ApplyToGame() {
    if (!g_cfg.overrideBindings || !g_gameAttached) return;
    auto* table = reinterpret_cast<uint32_t*>(addr::g_KeyTable);
    for (int s = 0; s < kSlots; ++s) table[s] = GameCode(s);
    // The game ORs in keyState[DIK_RETURN] -> Jump and keyState[DIK_SPACE] -> 0x400 no matter
    // what is bound. Point both checks at DIK 0 (never pressed); the default binds above
    // (Jump secondary = Enter, Extra400 = Space/Backspace) keep the original behaviour.
    static bool patched = false;
    if (!patched) {
        if (patch::Matches(addr::imm_HardwiredEnter - 1, {0x6A, 0x1C}) &&
            patch::Matches(addr::imm_HardwiredSpace - 1, {0x6A, 0x39})) {
            patch::WriteValue<uint8_t>(addr::imm_HardwiredEnter, 0);
            patch::WriteValue<uint8_t>(addr::imm_HardwiredSpace, 0);
            LOG("bindings: hard-wired Enter/Space checks now follow the bindings");
        }
        patched = true;
    }
    for (int s = 0; s < kSlots; ++s) {
        const Action* a = FindBySlot(s);
        LOG("bindings: slot %2d %-10s = %s / %s", s, a ? a->key : "?", keys::Name(g_binds[s].primary),
            keys::Name(g_binds[s].secondary));
    }
}

}  // namespace bindings
