#include "legacy.h"

#include <windows.h>

#include <cstdio>

namespace legacy {

Settings g_legacy;

namespace {
const char* kKey = "Software\\Aspyr Media\\PITFALL The Lost Expedition\\Settings";

// Start.exe defaults (0x424608): W S A D, arrows, KP2 KP8 KP4 KP6 KP1 KP3 KP7 KP9, Esc, Space, KP5, -
const uint8_t kDefKeys[kSlots] = {0x11, 0x1F, 0x1E, 0x20, 0xC8, 0xD0, 0xCB, 0xCD, 0x50, 0x48,
                                  0x4B, 0x4D, 0x4F, 0x51, 0x47, 0x49, 0x01, 0x39, 0x4C, 0x00};
// Y, Y, X, X, Slider 1 x2, Rz x2, buttons 1 2 3 5 - 6 7 8 9 - 4 -
const int kDefPad[kSlots] = {2, 2, 1, 1, 9, 9, 8, 8, 11, 12, 13, 15, 0, 16, 17, 18, 19, 0, 14, 0};

const char* kLabels[kSlots] = {"Forward",   "Back",       "Turn left",  "Turn right", "Item up",
                               "Item down", "Item left",  "Item right", "Jump",       "Crouch",
                               "Strike",    "Run",        "Look",       "Sneak",      "Look left",
                               "Look right", "Pause",     "Extra (0x100)", "Toggle item", "Extra (0x400)"};

bool GetDword(HKEY k, const char* name, DWORD* out) {
    DWORD type = 0, size = sizeof(DWORD);
    return RegQueryValueExA(k, name, nullptr, &type, reinterpret_cast<BYTE*>(out), &size) == ERROR_SUCCESS &&
           type == REG_DWORD;
}
bool PutDword(HKEY k, const char* name, DWORD v) {
    return RegSetValueExA(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v)) == ERROR_SUCCESS;
}
}  // namespace

Settings Defaults() {
    Settings s;
    for (int i = 0; i < kSlots; ++i) {
        s.keys[i] = kDefKeys[i];
        s.pad[i] = kDefPad[i];
    }
    return s;
}

bool Load() {
    g_legacy = Defaults();
    HKEY k;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, kKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    DWORD v;
    if (GetDword(k, "resolution", &v) && v <= 4) g_legacy.resolution = static_cast<int>(v);
    if (GetDword(k, "options", &v)) g_legacy.options = v;
    if (GetDword(k, "distance", &v) && v >= 1 && v <= 100) g_legacy.distance = static_cast<int>(v);
    char name[16];
    for (int i = 0; i < kSlots; ++i) {
        snprintf(name, sizeof(name), "k0_%d", i);
        if (GetDword(k, name, &v) && v < 0x100) g_legacy.keys[i] = static_cast<uint8_t>(v);
        snprintf(name, sizeof(name), "gp0_%d", i);
        if (GetDword(k, name, &v) && v < kPadCodes) g_legacy.pad[i] = static_cast<int>(v);
    }
    char guid[64] = {};
    DWORD type = 0, size = sizeof(guid) - 1;
    if (RegQueryValueExA(k, "pad0", nullptr, &type, reinterpret_cast<BYTE*>(guid), &size) == ERROR_SUCCESS && type == REG_SZ)
        g_legacy.padGuid = guid;
    RegCloseKey(k);
    return true;
}

bool Save() {
    HKEY k;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, kKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;
    bool ok = PutDword(k, "version", 1);
    ok &= PutDword(k, "resolution", static_cast<DWORD>(g_legacy.resolution));
    ok &= PutDword(k, "options", g_legacy.options);
    ok &= PutDword(k, "distance", static_cast<DWORD>(g_legacy.distance));
    char name[16];
    for (int i = 0; i < kSlots; ++i) {
        snprintf(name, sizeof(name), "k0_%d", i);
        ok &= PutDword(k, name, g_legacy.keys[i]);
        snprintf(name, sizeof(name), "gp0_%d", i);
        ok &= PutDword(k, name, static_cast<DWORD>(g_legacy.pad[i]));
    }
    ok &= RegSetValueExA(k, "pad0", 0, REG_SZ, reinterpret_cast<const BYTE*>(g_legacy.padGuid.c_str()),
                         static_cast<DWORD>(g_legacy.padGuid.size() + 1)) == ERROR_SUCCESS;
    RegCloseKey(k);
    return ok;
}

const char* SlotLabel(int slot) { return slot >= 0 && slot < kSlots ? kLabels[slot] : "?"; }

const char* PadCodeName(int code) {
    static const char* axes[] = {"(none)", "Axis X",  "Axis Y",  "Axis Z",   "PoV X",   "PoV Y",
                                 "Axis Rx", "Axis Ry", "Axis Rz", "Slider 1", "Slider 2"};
    static char buf[kPadCodes][16];
    if (code >= 0 && code <= 10) return axes[code];
    if (code >= 11 && code < kPadCodes) {
        snprintf(buf[code], sizeof(buf[code]), "Button %d", code - 10);
        return buf[code];
    }
    return "?";
}

}  // namespace legacy
