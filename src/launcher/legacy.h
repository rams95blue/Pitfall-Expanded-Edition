// The original launcher's (Start.exe) settings: HKCU\Software\Aspyr Media\PITFALL The Lost Expedition\Settings
//
//   resolution  0..4 = 640x480, 800x600, 1024x768, 1280x1024, 1600x1200
//   options     bit 0 fog, 1 detailed shadows, 2 particles, 3 HQ models, 4 hi-res water,
//               5 FSAA, 8 distance clipping (only shadows, water and FSAA had checkboxes)
//   distance    1..100, far plane = distance*5 + 95 units (with distance clipping)
//   k0_0..19    keyboard: DIK scan code per slot (see bindings.h for the slot order)
//   gp0_0..19   gamepad: 0 none, 1 X, 2 Y, 3 Z, 4 PoV X, 5 PoV Y, 6 Rx, 7 Ry, 8 Rz, 9 Slider 1,
//               10 Slider 2, 11..39 = button 1..29 (decoded from the game, 0x6E86F0 / 0x6E98F0)
//   pad0        DirectInput guidInstance of the chosen gamepad, "%08X-%04X-%04X-%02X%02X-%02X..."
//   version     1
// ptlefix overrides resolution (always), the option bits it has a value for in ptlefix.ini,
// and the keyboard table when [Controls] OverrideBindings=1.
#pragma once
#include <cstdint>
#include <string>

namespace legacy {

constexpr int kSlots = 20;

struct Settings {
    int resolution = 2;
    uint32_t options = 0x2;
    int distance = 50;
    uint8_t keys[kSlots] = {};
    int pad[kSlots] = {};
    std::string padGuid;
};

extern Settings g_legacy;

Settings Defaults();          // what Start.exe's "Revert to Defaults" writes
bool Load();                  // false if the key does not exist (game never configured)
bool Save();
const char* SlotLabel(int slot);
const char* PadCodeName(int code);  // "(none)", "Axis X", ..., "Button 29"
constexpr int kPadCodes = 40;

}  // namespace legacy
