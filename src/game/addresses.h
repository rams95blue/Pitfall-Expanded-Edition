// Addresses in "PITFALL The Lost Expedition.exe" (PC, Aspyr/Beenox, built 2004-09-08,
// MSVC 7.1, image base 0x400000, no ASLR). Names are ours unless marked (src:) where
// the name comes from a string leaked in the binary.
//
// Keep this file in sync with symbols/ptle_pc.csv (the importable symbol map).
#pragma once
#include <cstdint>

namespace addr {

// ---------------------------------------------------------------- globals (.data)
constexpr uintptr_t g_Settings          = 0x940D90;  // GameSettings (see game/settings.h)
constexpr uintptr_t g_ScreenWidth       = 0x940D98;  //   .width
constexpr uintptr_t g_ScreenHeight      = 0x940D9C;  //   .height
constexpr uintptr_t g_hWnd              = 0x93ED60;  // main window
constexpr uintptr_t g_pRenderer         = 0x920DF0;  // ERenderer* (vtable 0x8AC0C0)
constexpr uintptr_t g_pD3D              = 0x94107C;  // IDirect3D9*
constexpr uintptr_t g_pD3DDevice        = 0x941080;  // IDirect3DDevice9*
constexpr uintptr_t g_hKbHook           = 0x917690;  // HMODULE of Kbhook.dll (0 if absent)

// ---------------------------------------------------------------- constants (.rdata)
constexpr uintptr_t k_RendererAspect    = 0x87D928;  // float 4/3, returned by ERenderer::GetAspectRatio
constexpr uintptr_t k_RendererFov       = 0x87D930;  // float 1.0 (slot 30)
constexpr uintptr_t k_CinematicAspect   = 0x8738A4;  // float 16/9, letterboxed cutscene target
constexpr uintptr_t k_ResWidths         = 0x8B0C5C;  // uint32[5] {640,800,1024,1280,1600}
constexpr uintptr_t k_ResHeights        = 0x8B0C48;  // uint32[5] {480,600,768,1024,1200}
constexpr uintptr_t k_SettingsRegPath   = 0x8A4E48;  // "Software\Aspyr Media\PITFALL The Lost Expedition\Settings"

// ---------------------------------------------------------------- IAT (.rdata)
constexpr uintptr_t iat_Direct3DCreate9 = 0x8692BC;
constexpr uintptr_t iat_RegisterHotKey  = 0x869238;
constexpr uintptr_t iat_SetWindowPos    = 0x86923C;
constexpr uintptr_t iat_EnableWindow    = 0x869244;

// ---------------------------------------------------------------- functions
constexpr uintptr_t CrtEntry                    = 0x824B53;  // WinMainCRTStartup (true OEP)
constexpr uintptr_t GameMain                    = 0x60D430;  // WinMain body: config, window, loop
constexpr uintptr_t InstallKeyboardHook         = 0x60D290;  // loads Kbhook.dll, WH_KEYBOARD_LL
constexpr uintptr_t SetSystemKeysDisabled       = 0x60D370;  // cdecl(UINT) SPI_SETSCREENSAVERRUNNING trick
constexpr uintptr_t Settings_Load               = 0x6E99E0;  // cdecl(const char* regPath): config.cfg else registry
constexpr uintptr_t Settings_LoadFromRegistry   = 0x6E8B60;  // cdecl(const char* regPath)
constexpr uintptr_t Win_CreateMainWindow        = 0x6E8530;
constexpr uintptr_t EGraphics_InitResolutions   = 0x6679A0;  // Direct3DCreate9 + EnumAdapterModes (src: "Resolutions init Failed")
constexpr uintptr_t ERenderer_CreateDevice      = 0x697DE0;  // fills D3DPRESENT_PARAMETERS at this+0xED4
constexpr uintptr_t ERenderer_Init              = 0x6983F0;
constexpr uintptr_t ERenderer_GetFov            = 0x68BF70;  // vslot 30
constexpr uintptr_t ERenderer_GetAspectRatio    = 0x68BF90;  // vslot 31
constexpr uintptr_t Direct3DCreate9_thunk       = 0x70F022;  // jmp [iat_Direct3DCreate9]
constexpr uintptr_t ECamera_ctor                = 0x6345F0;  // vtable 0x8A61F8; default aspect 4/3 @+0x220->+0x3C
constexpr uintptr_t ECamera_SetPerspective      = 0x634AA0;  // vslot 9 (fovDeg, aspect, near, far)
constexpr uintptr_t D3DXMatrixPerspectiveFovRH_ = 0x710E9C;  // statically linked D3DX
constexpr uintptr_t EGameCamera_ctor            = 0x646A80;  // vtable 0x8A6DE0
constexpr uintptr_t EGameCamera_InitDefaults    = 0x646C30;  // vslot 1: fov 50, aspect 4/3, near 1, far 300
constexpr uintptr_t EGameCamera_ApplyPerspective= 0x647280;  // thiscall(bool updateChildren), ret 4
constexpr uintptr_t ECinematicCam_Letterbox     = 0x46E4D0;  // letterbox bars from aspect / (16/9)
constexpr uintptr_t ECinematicCam_BlendAspect   = 0x46E7B0;  // lerps camera aspect toward 16/9
constexpr uintptr_t Input_Init                  = 0x6E9F10;  // reloads settings, DirectInput8Create
constexpr uintptr_t TweakFile_Load              = 0x4CB530;  // reads d:\tweak.txt (dev leftover)

// ---------------------------------------------------------------- patch sites
constexpr uintptr_t site_GameMain_SettingsLoad  = 0x60D4B9;  // call Settings_Load (before window creation)
constexpr uintptr_t site_InputInit_SettingsLoad = 0x6E9F7E;  // call Settings_Load again (zeroes + reloads!)
constexpr uintptr_t site_GameMain_TopmostPos    = 0x60D68F;  // call [SetWindowPos] (HWND_TOPMOST)
constexpr uintptr_t site_GameMain_DisableTray   = 0x60DFD4;  // call [EnableWindow](Shell_TrayWnd, FALSE)
constexpr uintptr_t imm_ECamera_DefaultAspect   = 0x634719;  // mov [edx+3Ch], 3FAAAAABh
constexpr uintptr_t imm_UI3DWindow_Aspect       = 0x7F566D;  // mov [esi+3Ch], 3FAAAAABh
constexpr uintptr_t imm_CreateDevice_Msaa       = 0x697F74;  // mov [edx+0EE4h], 2  (fsaa option)
constexpr uintptr_t imm_CreateDevice_MsaaRetry  = 0x698031;  // mov [eax+0EE4h], 2  (mode fallback loop)

// The 17 RegisterHotKey call sites in GameMain (swallow Win/Alt+Tab/Alt+Esc...).
constexpr uintptr_t site_RegisterHotKey[] = {
    0x60D50E, 0x60D521, 0x60D533, 0x60D546, 0x60D559, 0x60D56B, 0x60D57E, 0x60D594, 0x60D5A9,
    0x60D5BC, 0x60D5CF, 0x60D5E4, 0x60D5F7, 0x60D610, 0x60D628, 0x60D63E, 0x60D654,
};

}  // namespace addr
