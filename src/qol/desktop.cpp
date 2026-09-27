// "Desktop friendly": undo the kiosk-mode lockdown GameMain applies.
//   - 17x RegisterHotKey (Win keys, Alt+Tab, Alt+Esc, Ctrl+Esc, Alt keys...) -> no-op
//   - EnableWindow(Shell_TrayWnd, FALSE) (disables the taskbar!)            -> no-op
//   - Kbhook.dll low-level keyboard hook -> see game/system.cpp (reimplemented)
//   - SetWindowPos(HWND_TOPMOST) -> HWND_TOP when running in a borderless window
#include <windows.h>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"

namespace desktop {
namespace {

BOOL WINAPI RegisterHotKey_Skip(HWND, int, UINT, UINT) { return TRUE; }

BOOL WINAPI EnableWindow_KeepTaskbar(HWND hwnd, BOOL enable) {
    if (!enable) return FALSE;  // pretend the taskbar was already enabled
    return EnableWindow(hwnd, enable);
}

BOOL WINAPI SetWindowPos_NoTopmost(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags) {
    if (after == HWND_TOPMOST) after = HWND_TOP;
    return SetWindowPos(hwnd, after, x, y, cx, cy, flags);
}

}  // namespace

void Install() {
    if (g_cfg.windowMode == 1 &&
        patch::RedirectIndirectCall(addr::site_GameMain_TopmostPos, addr::iat_SetWindowPos,
                                    reinterpret_cast<void*>(&SetWindowPos_NoTopmost)))
        LOG("desktop: main window will not be topmost");

    if (!g_cfg.desktopFriendly) return;
    int n = 0;
    for (uintptr_t site : addr::site_RegisterHotKey)
        n += patch::RedirectIndirectCall(site, addr::iat_RegisterHotKey, reinterpret_cast<void*>(&RegisterHotKey_Skip));
    LOG("desktop: %d/%d global hotkeys disabled", n, static_cast<int>(sizeof(addr::site_RegisterHotKey) / sizeof(uintptr_t)));
    if (patch::RedirectIndirectCall(addr::site_GameMain_DisableTray, addr::iat_EnableWindow,
                                    reinterpret_cast<void*>(&EnableWindow_KeepTaskbar)))
        LOG("desktop: taskbar will stay enabled");
}

}  // namespace desktop
