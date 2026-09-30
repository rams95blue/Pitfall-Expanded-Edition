// Key codes. The game stores bindings as DirectInput scan codes (DIK_*), which are
// PS/2 set-1 scan codes with 0x80 added for E0-extended keys. Codes 0xF1..0xF5 are
// unused by DirectInput; ptlefix injects mouse buttons there so they can be bound
// exactly like keys (the game just reads keyState[code]).
#pragma once
#include <cstdint>

namespace keys {

constexpr uint8_t kNone = 0;
constexpr uint8_t kMouse1 = 0xF1;  // left
constexpr uint8_t kMouse2 = 0xF2;  // right
constexpr uint8_t kMouse3 = 0xF3;  // middle
constexpr uint8_t kMouse4 = 0xF4;  // X1
constexpr uint8_t kMouse5 = 0xF5;  // X2

struct KeyInfo {
    uint8_t dik;
    int vk;            // Win32 virtual key for GetAsyncKeyState (0 = not detectable that way)
    const char* name;  // stable name used in ptlefix.ini
};

const KeyInfo* All(int* count);
const char* Name(uint8_t dik);          // "?" for unknown, "-" for none
uint8_t FromName(const char* name);     // kNone if unknown
int ToVk(uint8_t dik);
bool IsMouse(uint8_t dik);

}  // namespace keys
