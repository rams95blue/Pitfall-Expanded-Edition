// Decompiled: Windows "kiosk" behaviour set up by GameMain.
#include <windows.h>

#include "../core/config.h"
#include "../core/reimpl.h"
#include "addresses.h"
#include "types.h"

namespace {
auto& g_hKbHook = GameGlobal<HMODULE>(addr::g_hKbHook);          // 0x917690
auto& g_kbProc = GameGlobal<HOOKPROC>(0x917670);
auto& g_hLLHook = GameGlobal<HHOOK>(0x917668);
auto& g_kbSetCurrentHook = GameGlobal<void(__cdecl*)(HHOOK)>(0x91766C);

}  // namespace

// 0x60D290  InstallKeyboardHook()
// Loads Kbhook.dll and installs its WH_KEYBOARD_LL proc, which swallows Alt+Tab,
// Ctrl/Alt+Esc, both Windows keys and BOTH Alt keys system-wide while the game runs.
// Faithful reimplementation; with DesktopFriendly=1 it does nothing (g_hKbHook stays 0).
void __cdecl InstallKeyboardHook() {
    if (g_cfg.desktopFriendly) return;
    g_hKbHook = LoadLibraryA("Kbhook.dll");
    if (!g_hKbHook) {
        g_hKbHook = GetModuleHandleA("Kbhook.dll");
        if (!g_hKbHook) return;
    }
    g_kbProc = reinterpret_cast<HOOKPROC>(GetProcAddress(g_hKbHook, "MyKeyboardProc"));
    if (!g_kbProc) { g_hKbHook = nullptr; return; }
    g_hLLHook = SetWindowsHookExA(WH_KEYBOARD_LL, g_kbProc, g_hKbHook, 0);
    if (!g_hLLHook) { g_hKbHook = nullptr; return; }
    g_kbSetCurrentHook = reinterpret_cast<void(__cdecl*)(HHOOK)>(GetProcAddress(g_hKbHook, "SetCurrentHook"));
    if (!g_kbSetCurrentHook) { g_hKbHook = nullptr; return; }
    g_kbSetCurrentHook(g_hLLHook);
}
PTLE_REIMPL(addr::InstallKeyboardHook, InstallKeyboardHook, "55 8B EC 68 F0 4D 8A 00 FF 15 80 90 86 00");

// 0x60D370  SetSystemKeysDisabled(UINT disable)   cdecl
// Win9x-era fallback used when Kbhook.dll is missing: SPI_GETFASTTASKSWITCH,
// SPI_SETSCREENSAVERRUNNING x2, SPI_SETFASTTASKSWITCH. No effect on NT, but we keep
// the behaviour unless DesktopFriendly is set.
void __cdecl SetSystemKeysDisabled(UINT disable) {
    if (g_cfg.desktopFriendly || g_hKbHook) return;
    UINT tmp = 0;
    SystemParametersInfoA(0x23, disable, &tmp, 0);
    tmp = 0;
    SystemParametersInfoA(0x61, disable, &tmp, 0);
    tmp = 0;
    SystemParametersInfoA(0x61, disable, &tmp, 0);
    tmp = 0;
    SystemParametersInfoA(0x24, disable, &tmp, 0);
}
PTLE_REIMPL(addr::SetSystemKeysDisabled, SetSystemKeysDisabled, "55 8B EC 51 83 3D 90 76 91 00 00");
