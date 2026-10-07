#include "keys.h"

#include <cstdlib>
#include <cstring>
#include <windows.h>

namespace keys {
namespace {

const KeyInfo kKeys[] = {
    {0x01, VK_ESCAPE, "Esc"},
    {0x02, '1', "1"}, {0x03, '2', "2"}, {0x04, '3', "3"}, {0x05, '4', "4"}, {0x06, '5', "5"},
    {0x07, '6', "6"}, {0x08, '7', "7"}, {0x09, '8', "8"}, {0x0A, '9', "9"}, {0x0B, '0', "0"},
    {0x0C, VK_OEM_MINUS, "Minus"}, {0x0D, VK_OEM_PLUS, "Equals"}, {0x0E, VK_BACK, "Backspace"},
    {0x0F, VK_TAB, "Tab"},
    {0x10, 'Q', "Q"}, {0x11, 'W', "W"}, {0x12, 'E', "E"}, {0x13, 'R', "R"}, {0x14, 'T', "T"},
    {0x15, 'Y', "Y"}, {0x16, 'U', "U"}, {0x17, 'I', "I"}, {0x18, 'O', "O"}, {0x19, 'P', "P"},
    {0x1A, VK_OEM_4, "LBracket"}, {0x1B, VK_OEM_6, "RBracket"}, {0x1C, VK_RETURN, "Enter"},
    {0x1D, VK_LCONTROL, "LCtrl"},
    {0x1E, 'A', "A"}, {0x1F, 'S', "S"}, {0x20, 'D', "D"}, {0x21, 'F', "F"}, {0x22, 'G', "G"},
    {0x23, 'H', "H"}, {0x24, 'J', "J"}, {0x25, 'K', "K"}, {0x26, 'L', "L"},
    {0x27, VK_OEM_1, "Semicolon"}, {0x28, VK_OEM_7, "Apostrophe"}, {0x29, VK_OEM_3, "Grave"},
    {0x2A, VK_LSHIFT, "LShift"}, {0x2B, VK_OEM_5, "Backslash"},
    {0x2C, 'Z', "Z"}, {0x2D, 'X', "X"}, {0x2E, 'C', "C"}, {0x2F, 'V', "V"}, {0x30, 'B', "B"},
    {0x31, 'N', "N"}, {0x32, 'M', "M"}, {0x33, VK_OEM_COMMA, "Comma"}, {0x34, VK_OEM_PERIOD, "Period"},
    {0x35, VK_OEM_2, "Slash"}, {0x36, VK_RSHIFT, "RShift"}, {0x37, VK_MULTIPLY, "KP*"},
    {0x38, VK_LMENU, "LAlt"}, {0x39, VK_SPACE, "Space"}, {0x3A, VK_CAPITAL, "CapsLock"},
    {0x3B, VK_F1, "F1"}, {0x3C, VK_F2, "F2"}, {0x3D, VK_F3, "F3"}, {0x3E, VK_F4, "F4"},
    {0x3F, VK_F5, "F5"}, {0x40, VK_F6, "F6"}, {0x41, VK_F7, "F7"}, {0x42, VK_F8, "F8"},
    {0x43, VK_F9, "F9"}, {0x44, VK_F10, "F10"}, {0x45, VK_NUMLOCK, "NumLock"},
    {0x46, VK_SCROLL, "ScrollLock"},
    {0x47, VK_NUMPAD7, "KP7"}, {0x48, VK_NUMPAD8, "KP8"}, {0x49, VK_NUMPAD9, "KP9"},
    {0x4A, VK_SUBTRACT, "KP-"}, {0x4B, VK_NUMPAD4, "KP4"}, {0x4C, VK_NUMPAD5, "KP5"},
    {0x4D, VK_NUMPAD6, "KP6"}, {0x4E, VK_ADD, "KP+"}, {0x4F, VK_NUMPAD1, "KP1"},
    {0x50, VK_NUMPAD2, "KP2"}, {0x51, VK_NUMPAD3, "KP3"}, {0x52, VK_NUMPAD0, "KP0"},
    {0x53, VK_DECIMAL, "KP."}, {0x56, VK_OEM_102, "OEM102"}, {0x57, VK_F11, "F11"}, {0x58, VK_F12, "F12"},
    {0x9C, 0, "KPEnter"}, {0x9D, VK_RCONTROL, "RCtrl"}, {0xB5, VK_DIVIDE, "KP/"},
    {0xB8, VK_RMENU, "RAlt"}, {0xC7, VK_HOME, "Home"}, {0xC8, VK_UP, "Up"}, {0xC9, VK_PRIOR, "PgUp"},
    {0xCB, VK_LEFT, "Left"}, {0xCD, VK_RIGHT, "Right"}, {0xCF, VK_END, "End"}, {0xD0, VK_DOWN, "Down"},
    {0xD1, VK_NEXT, "PgDn"}, {0xD2, VK_INSERT, "Insert"}, {0xD3, VK_DELETE, "Delete"},
    {0xDD, VK_APPS, "Menu"},
    {kMouse1, VK_LBUTTON, "Mouse1"}, {kMouse2, VK_RBUTTON, "Mouse2"}, {kMouse3, VK_MBUTTON, "Mouse3"},
    {kMouse4, VK_XBUTTON1, "Mouse4"}, {kMouse5, VK_XBUTTON2, "Mouse5"},
    {kWheelUp, 0, "WheelUp"}, {kWheelDown, 0, "WheelDown"},
};

}  // namespace

const KeyInfo* All(int* count) {
    *count = static_cast<int>(sizeof(kKeys) / sizeof(kKeys[0]));
    return kKeys;
}

const char* Name(uint8_t dik) {
    if (dik == kNone) return "-";
    for (const auto& k : kKeys)
        if (k.dik == dik) return k.name;
    return "?";
}

uint8_t FromName(const char* name) {
    if (!name || !*name) return kNone;
    for (const auto& k : kKeys)
        if (_stricmp(k.name, name) == 0) return k.dik;
    // raw hex "0x1D" accepted too
    if (name[0] == '0' && (name[1] == 'x' || name[1] == 'X')) return static_cast<uint8_t>(strtoul(name, nullptr, 16));
    return kNone;
}

int ToVk(uint8_t dik) {
    for (const auto& k : kKeys)
        if (k.dik == dik) return k.vk;
    return 0;
}

bool IsMouse(uint8_t dik) { return dik >= kMouse1 && dik <= kWheelDown; }
bool IsWheel(uint8_t dik) { return dik == kWheelUp || dik == kWheelDown; }

}  // namespace keys
