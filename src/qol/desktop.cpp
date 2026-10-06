// "Desktop friendly": undo the kiosk-mode lockdown GameMain applies.
//   - 17x RegisterHotKey (Win keys, Alt+Tab, Alt+Esc, Ctrl+Esc, Alt keys...) -> no-op
//   - EnableWindow(Shell_TrayWnd, FALSE) (disables the taskbar!)            -> no-op
//   - Kbhook.dll low-level keyboard hook -> see game/system.cpp (reimplemented)
//   - SetWindowPos(HWND_TOPMOST) -> HWND_TOP when running in a borderless window
//   - main-thread message pump: the game only pumped window messages while Kbhook.dll was
//     loaded (a WH_KEYBOARD_LL hook needs its thread to pump). Without it the window never
//     received mouse/raw input messages, so the ptlefix menu and mouse camera were dead.
#include <windows.h>

#include <cstdint>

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

// Startup logo movies (Aspyr, Activision, NVIDIA, Edge of Reality) are Data\Smo\001b, 001,
// 001c and 002.smo; 003 is the title-screen loop and 004 the attract intro. The game skips a
// movie whose file is missing, so pointing those four names at a file that does not exist
// skips them.
void SkipIntroMovies() {
    static const uintptr_t paths[] = {addr::str_Movie001b, addr::str_Movie001, addr::str_Movie001c, addr::str_Movie002};
    int n = 0;
    for (uintptr_t p : paths)
        if (patch::MatchesHex(p, "2E 2F 44 61 74 61 2F 53 6D 6F 2F 30")) n += patch::WriteValue<uint8_t>(p + 11, '_');
    LOG("desktop: %d/4 startup logo movies skipped", n);
}

// ELoadUi "load successful" state (vtable 0x895258): Enter 0x572920 opens the message box,
// Update 0x572A50 moves on (state 3) once the box reports closed (0x573BE0 == 0). Dropping that
// test moves on as soon as the state is active.
void SkipLoadMessage() {
    if (patch::MatchesHex(0x572A7C, "75 0A 6A 03")) {
        patch::Write(0x572A7C, "\x90\x90", 2);
        LOG("desktop: \"load successful\" message skipped");
    }
}

void Install() {
    if (g_cfg.skipIntros) SkipIntroMovies();
    if (g_cfg.skipLoadMessage) SkipLoadMessage();
    // GameLoop 0x68EBC0: `if (!g_pumpOff || g_hKbHook) PeekMessage/Dispatch...` -> always pump
    if (patch::MatchesHex(addr::site_MainLoop_PumpGate, "0F 84 89 00 00 00")) {
        const uint8_t nop6[6] = {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00};
        patch::Write(addr::site_MainLoop_PumpGate, nop6, sizeof(nop6));
        // and pump at ~100 Hz instead of every 50 ms (the loop only sleeps otherwise)
        if (patch::MatchesHex(addr::site_MainLoop_Sleep50, "6A 32")) patch::WriteValue<uint8_t>(addr::site_MainLoop_Sleep50 + 1, 10);
        LOG("desktop: main thread always pumps window messages");
    } else {
        LOG("desktop: main-loop pump gate not found, mouse input may not reach the window");
    }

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
