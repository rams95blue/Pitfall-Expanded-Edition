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
constexpr uintptr_t g_pHarry            = 0x917034;  // EIHarry* (0 outside gameplay)
constexpr uintptr_t g_dt                = 0x8FB968;  // float, game seconds this update
constexpr uintptr_t g_hKbHook           = 0x917690;  // HMODULE of Kbhook.dll (0 if absent)
constexpr uintptr_t g_pDirectInput      = 0x941070;  // IDirectInput8A*
constexpr uintptr_t g_pKeyboard         = 0x941074;  // IDirectInputDevice8A* (keyboard)
constexpr uintptr_t g_KeyState          = 0x940EC0;  // uint8[256] DIK state (current)
constexpr uintptr_t g_KeyStatePrev      = 0x940C90;  // uint8[256] previous poll
constexpr uintptr_t g_KeyTable          = 0x940FC0;  // uint32[2][0x2C]: 20 key slots + pad map per player
constexpr uintptr_t g_PadDevices        = 0x940C88;  // IDirectInputDevice8A*[2]
constexpr uintptr_t g_PadState          = 0x940B78;  // DIJOYSTATE2[2] (0x110 each)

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
constexpr uintptr_t iat_DirectSoundCreate8 = 0x86901C;  // DSOUND ordinal 11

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
constexpr uintptr_t E3DWindow_SetPerspective    = 0x64A3B0;  // same args, 3D UI windows (virtual @0x8A6E6C)
constexpr uintptr_t D3DXMatrixPerspectiveFovRH_ = 0x710E9C;  // statically linked D3DX
constexpr uintptr_t EGameCamera_ctor            = 0x646A80;  // vtable 0x8A6DE0
constexpr uintptr_t EGameCamera_InitDefaults    = 0x646C30;  // vslot 1: fov 50, aspect 4/3, near 1, far 300
constexpr uintptr_t EGameCamera_ApplyPerspective= 0x647280;  // thiscall(bool updateChildren), ret 4
constexpr uintptr_t ECinematicCam_Letterbox     = 0x46E4D0;  // letterbox bars from aspect / (16/9)
constexpr uintptr_t ECinematicCam_BlendAspect   = 0x46E7B0;  // lerps camera aspect toward 16/9
constexpr uintptr_t site_Letterbox_Div1        = 0x46E55F;  // fdiv [k_CinematicAspect] (letterbox bars)
constexpr uintptr_t site_Letterbox_Div2        = 0x46E925;  // same, in BlendAspect
constexpr uintptr_t Input_Init                  = 0x6E9F10;  // reloads settings, DirectInput8Create
constexpr uintptr_t IsKeyDown                   = 0x6E87D0;  // cdecl bool(int dik); DIK 1 (Esc) edge-triggered
constexpr uintptr_t Keyboard_Poll               = 0x6E8A80;  // cdecl: prev=cur, GetDeviceState(256)
constexpr uintptr_t Pad_GetState                = 0x6E8660;  // cdecl DIJOYSTATE2*(int player) or NULL
constexpr uintptr_t PCController_Update         = 0x663B80;  // thiscall; sticks at +0x5C.., copies +0x70..
constexpr uintptr_t PCController_GetButtons     = 0x664320;  // thiscall -> button mask
constexpr uintptr_t DirectSoundCreate8_thunk    = 0x797C56;  // jmp [iat_DirectSoundCreate8]
constexpr uintptr_t TweakFile_Load              = 0x4CB530;  // reads d:\tweak.txt (dev leftover)

// ---------------------------------------------------------------- patch sites
constexpr uintptr_t site_GameMain_SettingsLoad  = 0x60D4B9;  // call Settings_Load (before window creation)
constexpr uintptr_t site_MainLoop_PumpGate     = 0x68EC4B;  // je skip-pump when Kbhook.dll absent (0F 84 rel32)
constexpr uintptr_t site_MainLoop_Sleep50      = 0x68F229;  // push 0x32 ; call Sleep  (main thread idle)
constexpr uintptr_t site_MusicPath_Push        = 0x6A7A7E;  // MusicOpen: (nop x4) push edx ; push fmt  (crack bug)
constexpr uintptr_t site_MusicPath_AddEsp      = 0x6A7A91;  // add esp, 10h after sprintf
constexpr uintptr_t site_MusicOpen_NullCheck   = 0x6A7AAA;  // cmp [eax],0 / je, NOPed by the crack
constexpr uintptr_t EICameraFollow_UpdateStateFollow = 0x450E20;  // thiscall(dt), ret 4; orbit +0x14C dist +0x150 pitch +0x154 yaw
constexpr uintptr_t vt_UpdateStateFollow[] = {0x871204, 0x8717A4, 0x8719F4, 0x872164, 0x872C9C};  // slot 109
constexpr uintptr_t call_UpdateStateFollow[] = {0x4483BC, 0x46387C};
constexpr uintptr_t str_Movie001b = 0x8AF0F0;  // "./Data/Smo/001b.smo" Aspyr logo
constexpr uintptr_t str_Movie001 = 0x8AF108;   // Activision
constexpr uintptr_t str_Movie001c = 0x8AF120;  // NVIDIA
constexpr uintptr_t str_Movie002 = 0x8AF138;   // Edge of Reality
constexpr uintptr_t EAnimController_ComputeMatrices = 0x61B860;  // thiscall(Matrix44* root), ret 4
constexpr uintptr_t site_InputInit_SettingsLoad = 0x6E9F7E;  // call Settings_Load again (zeroes + reloads!)
constexpr uintptr_t site_GameMain_TopmostPos    = 0x60D68F;  // call [SetWindowPos] (HWND_TOPMOST)
constexpr uintptr_t site_GameMain_DisableTray   = 0x60DFD4;  // call [EnableWindow](Shell_TrayWnd, FALSE)
constexpr uintptr_t imm_ECamera_DefaultAspect   = 0x634719;  // mov [edx+3Ch], 3FAAAAABh
constexpr uintptr_t imm_UI3DWindow_Aspect       = 0x7F566D;  // mov [esi+3Ch], 3FAAAAABh
constexpr uintptr_t imm_CreateDevice_Msaa       = 0x697F74;  // mov [edx+0EE4h], 2  (fsaa option)
constexpr uintptr_t imm_CreateDevice_MsaaRetry  = 0x698031;  // mov [eax+0EE4h], 2  (mode fallback loop)
constexpr uintptr_t imm_HardwiredEnter          = 0x664B6D;  // push 1Ch -> IsKeyDown (ORs Jump 0x40)
constexpr uintptr_t imm_HardwiredSpace          = 0x664C86;  // push 39h -> IsKeyDown (ORs 0x400)
constexpr uintptr_t site_Update_GetPad          = 0x663BAD;  // call Pad_GetState
constexpr uintptr_t site_Update_PollKeyboard    = 0x663BBE;  // call Keyboard_Poll
constexpr uintptr_t site_ControllerUpdate_A     = 0x665296;  // call PCController_Update
constexpr uintptr_t site_ControllerUpdate_B     = 0x6653A5;  // call PCController_Update

// The 17 RegisterHotKey call sites in GameMain (swallow Win/Alt+Tab/Alt+Esc...).
constexpr uintptr_t site_RegisterHotKey[] = {
    0x60D50E, 0x60D521, 0x60D533, 0x60D546, 0x60D559, 0x60D56B, 0x60D57E, 0x60D594, 0x60D5A9,
    0x60D5BC, 0x60D5CF, 0x60D5E4, 0x60D5F7, 0x60D610, 0x60D628, 0x60D63E, 0x60D654,
};

}  // namespace addr
