// Keyboard/mouse bindings for the game's 20 keyboard slots (0x940FC0, player 0).
//
// Slot -> controller bit (from PCController_GetButtons 0x664320):
//   0 Up (stick +Y)   1 Down (-Y)   2 Turn left (-X)   3 Turn right (+X)
//   4..7 Item up/down/left/right: right stick, or item select while Toggle Item is held
//   8 Jump 0x40   9 Crouch 0x10   10 Strike 0x80   11 Run 0x20   12 Look 0x01   13 Sneak 0x02
//   14 Look left 0x04   15 Look right 0x08   16 Pause 0x800 (Esc, edge-triggered, fixed)
//   17 0x100 = the Xbox pad's Back (launcher default Space)   18 Toggle item 0x200
//   19 0x400 = the Xbox right stick click (unbound; the game also hard-wires Space to 0x400 and
//      Enter to 0x40). Both from the Xbox build's pad reader (default_debug.xbe 0x3FFB68).
//
// Each action gets a primary and a secondary bind. The primary goes into the game's table;
// the secondary (and any mouse button) is injected into the keyboard state each poll.
#pragma once
#include <cstdint>

namespace bindings {

constexpr int kSlots = 20;

struct Action {
    const char* key;    // ini key
    const char* label;  // UI label
    int slot;
    bool locked;
};

const Action* Actions(int* count);

struct Bind {
    uint8_t primary = 0;
    uint8_t secondary = 0;
};

extern Bind g_binds[kSlots];  // indexed by slot

enum class Preset { Modern, Original };
void ApplyPreset(Preset p);

void Load(const char* ini);   // [Keyboard]; missing section -> Modern preset
bool Save(const char* ini);

// Push primaries into the game's key table and neutralise the hard-wired Enter/Space
// checks (their behaviour lives on as default binds instead). No-op unless
// g_cfg.overrideBindings.
void ApplyToGame();

// Code the game sees for a slot (primary, or secondary if no primary).
uint8_t GameCode(int slot);

}  // namespace bindings
