# Engine notes

Addresses are VAs in the (un)packed exe; names are in `src/game/addresses.h` / `symbols/`.

## Startup (`GameMain` 0x60D430)

1. `CreateMutexA` single-instance check.
2. **`Settings_Load(regPath)`** (0x6E99E0) -- see below.
3. Create window `"PITFALL CLASS"` / `"PitFall - The Lost Expedition"` at `width x height`.
4. **Kiosk mode**: 17x `RegisterHotKey` (Tab/Esc with Alt, Ctrl+Esc, Win keys, apps key, Alt keys),
   `SetWindowPos(HWND_TOPMOST)`, `EnableWindow(Shell_TrayWnd, FALSE)` (disables the taskbar),
   `InstallKeyboardHook` (0x60D290): loads `Kbhook.dll`, `SetWindowsHookExA(WH_KEYBOARD_LL, MyKeyboardProc)`.
   The hook eats Alt+Tab, Ctrl/Alt+Esc, both Win keys and **VK_LMENU/VK_RMENU system-wide**.
   If Kbhook is missing it falls back to `SetSystemKeysDisabled` (0x60D370, Win9x SPI tricks).
5. A registry key obfuscated with `~byte` is checked for value `"Gebe__tooWasHere"` (not investigated yet).
6. `Input_Init` (0x6E9F10) -> **`Settings_Load` again** (zeroes + reloads the struct), `DirectInput8Create`.
7. Graphics init -> main loop.

## Window procedure (0x60CF30) -- quits on focus loss

- `WM_ACTIVATE` with `WA_INACTIVE` -> `PostMessage(hwnd, WM_CLOSE)`, and `WM_CLOSE` sets the quit
  flags + `PostQuitMessage`. **Losing focus exits the game.** The kiosk lockdown hid this; once
  Alt+Tab works it has to be suppressed (ptlefix does, in its WndProc subclass).
- `WM_SYSKEYDOWN..WM_SYSCHAR` and `WM_SYSCOMMAND` are swallowed, so Alt+F4 never becomes WM_CLOSE.
- `WM_ACTIVATEAPP`, `WM_NCACTIVATE`, `WM_CHAR` also return 0.

## Settings (`GameSettings` at 0x940D90)

`Settings_Load` reads `config.cfg` from the working directory if it exists (tokens: `fsaa`,
`qualityshadows`, `res=<0..4>`, `dist=<0..100>`, `fog`, `pa=`, `ke=`, `gp=`, `k<n>=<vk>`), otherwise
`Settings_LoadFromRegistry` reads `HKCU\Software\Aspyr Media\PITFALL The Lost Expedition\Settings`
(values `dist`, `options` bitmask, `resolution`, `pad0`, `pad1`, `k%i_%i`), which is what Start.exe writes.

`resolution` is only an **index into two 5-entry tables** (`0x8B0C5C` widths / `0x8B0C48` heights:
640x480 ... 1600x1200). The game never enumerates arbitrary modes.

`options` bits (from Start.exe's dialog, IDs mapped in its save routine 0x4041DA):

| bit | global | launcher checkbox | shown |
|---|---|---|---|
| 0 | 0x940D92 | Enable fog | hidden |
| 1 | 0x940D91 | Detailed Shadows | yes |
| 2 | 0x940D94 | Particles | hidden |
| 3 | 0x940D95 | High quality models | hidden |
| 4 | 0x940D93 | Enable hi-res water | yes |
| 5 | 0x940D90 | full screen anti-aliasing | yes |
| 8 | 0x940D96 | Enable distance clipping (+ Near..Far slider -> `distance`) | hidden |

`distance` (1..100) -> `0x940DA4 = (int)(distance*5 + 95)` units.
Start.exe writes through MFC `WriteProfileInt` (HKCU\Software\Aspyr Media\<app>\Settings) and
checks for the Play Disk. The retail game exe checks for CD 2 too (`FindCD("PTLE CD2")` 0x6E8410,
see binary.md); the no-CD exe ptlefix targets has that removed.

## Input

- `Keyboard_Poll` (0x6E8A80): prev (0x940C90) = cur (0x940EC0); `GetDeviceState(256)`.
- `IsKeyDown(dik)` (0x6E87D0): `keyState[dik] != 0`; DIK 1 (Esc) is edge-triggered.
- Per-player block at `0x940FC0 + p*0xB0`: 20 keyboard slots (DIK codes) then the pad map.
  Launcher defaults (Start.exe 0x424608): W S A D, Up Down Left Right, KP2 KP8 KP4 KP6 KP1 KP3
  KP7 KP9, Esc, Space, KP5, -.
- `PCController_Update` (0x663B80, called from 0x665296/0x6653A5): `Pad_GetState`, `Keyboard_Poll`,
  `PCController_GetButtons` (0x664320) -> mask at `+0x58`; left stick `+0x5C/+0x60` (digital +-1 from
  keys), right stick `+0x64/+0x68`; copies at `+0x6C..+0x7C`.
- Button bits: 0x40 jump, 0x10 crouch, 0x80 strike, 0x20 run, 0x01 look, 0x02 sneak, 0x04/0x08 look
  left/right, 0x200 toggle item, 0x800 pause, 0x100 / 0x400 unlabelled. Item keys set 0x100000..
  (right stick) or, with Toggle Item held, 0x1000.. (item select). **Enter is hard-wired to 0x40 and
  Space to 0x400** (`push 1Ch` @0x664B6C, `push 39h` @0x664C85).
- Input action names (`SKIP_CINEMATIC`, `DISMISS_DIALOG`, ...) are hashed at startup (0x848Cxx);
  their mapping to buttons lives in data.

## Audio

`DirectSoundCreate8` (DSOUND ordinal 11, thunk 0x797C56) from the sound manager (0x6782C7); Bink
gets the same device via `BinkOpenDirectSound`.

## Renderer

- `EGraphics_InitResolutions` (0x6679A0): `Direct3DCreate9(31)`, `GetAdapterModeCount/EnumAdapterModes(X8R8G8B8)`,
  builds mode 0 from the settings width/height, 60 Hz (50 Hz on PAL flag `0x873AB8`).
- `ERenderer_CreateDevice` (0x697DE0): `D3DPRESENT_PARAMETERS` at `this+0xED4` --
  X8R8G8B8, 2 back buffers, DISCARD, fullscreen, D24S8 + DISCARD_DEPTHSTENCIL, refresh 0, interval DEFAULT.
  `fsaa` -> `MultiSampleType = 2`. Flags `HWVP|MULTITHREADED` (0x44), fallback `SWVP|MULTITHREADED` (0x24),
  then walks the resolution table downwards, then 640x480. Also creates a 512x512 D24S8 depth surface
  (shadow/RT pass).
- Renderer object: global `0x920DF0`, vtable `0x8AC0C0` (54 slots). Slot 31 `GetAspectRatio` returns the
  constant **4/3** at `0x87D928`.

## Cameras and projection

- `ECamera` (vtable `0x8A61F8`), params block at `+0x220`: `+0x38 fovDeg, +0x3C aspect, +0x40 near,
  +0x44 far, +0x48 farScale`. Ctor default aspect **4/3** (imm at 0x634719).
- `ECamera::SetPerspective` (slot 9, 0x634AA0) -> `D3DXMatrixPerspectiveFovRH(fov*pi/180, aspect, near, far*scale)`
  (0x710E9C, static D3DX). **FOV is vertical**, so aspect = width/height gives Hor+.
- `EGameCamera` (vtable `0x8A6DE0`) embeds an `ECamera` at `+0x10`; `InitDefaults` (0x646C30) sets
  fov 50, aspect **4/3**, near 1, far 300; `ApplyPerspective` (0x647280) calls
  `camera.SetPerspective(fov + fovOffset, aspect + aspectOffset, near, far)`.
- Cutscenes: `ECinematicCam_BlendAspect` (0x46E7B0) lerps the camera aspect toward **16/9** (`0x8738A4`);
  `ECinematicCam_Letterbox` (0x46E4D0) draws bars sized from `GetAspectRatio()/(16/9)`.
  So cutscenes were authored 16:9 and letterboxed on 4:3.
- A UI "3D window" class also defaults to 4/3 (imm at 0x7F566D).

## Leftovers worth a look

- `d:\tweak.txt` (0x4CB530) -- dev tuning file: `_camDefaultPitch`, `_camFollowRad`, `_maxGroundSpeed`,
  `_jumpHeight`, `_slingCamera*` ... Loaded from drive D: literally.
- `DEBUG_SCREEN_SHOT`, `c:\sstile_%d_%d.tga` (tiled hi-res screenshot), `FB_texture%d.bmp`.
- Input actions include `EMULATOR_*` (the Atari 2600 emulator for the unlockable Pitfall!/Pitfall II),
  `ENABLE_CHEAT`, `SKIP_ALL_INTRO_SCREENS`.
- Autosplitter anchors (LiveSplit ASL for this exe): zone hash `0x917088`, isLoading `0x923735`,
  item flags `0x8EEBA4.. stride 0x1C`, player `[0x9170A0]` (+0x638 health). (The ASL lists them
  module-relative, e.g. `0x517088`.)

## Threads and the message pump

- Main thread (`GameLoop` 0x68EBC0, called from WinMain 0x60E015) owns the window. After start-up it
  sets `g_pumpOff` (0x923AB8) and loops `Sleep(50)`; it only calls PeekMessage/DispatchMessage when
  `!g_pumpOff || g_hKbHook` (0x917690), i.e. **only when Kbhook.dll is loaded** (its WH_KEYBOARD_LL
  hook requires a pumping thread). With the hook it also calls SetFocus/SetForegroundWindow every
  iteration (focus stealing). `g_pumpOff` is cleared by the quit paths (EPauseMain 0x52A75D, WndProc
  0x60D19C). Dispatch skips WM_SYSCOMMAND (except SC_CLOSE), WM_SETFOCUS, WM_ACTIVATEAPP and menu
  messages. Without Kbhook the window therefore receives no posted input at all; keyboard and pads
  come through DirectInput / XInput polling. ptlefix NOPs the gate (0x68EC4B) and shortens the
  sleep to 10 ms (0x68F229).
- Render thread (created through `e_thread.cpp` 0x6FD550, entry 0x699CE4) calls
  `IDirect3DDevice9::Present` (0x69A01B), so overlay code in Present runs on a different thread
  than the WndProc.

## Music

`MusicOpen` (0x6A7A10, called by the streamed-music start in e_xboxaudio.cpp at 0x678680) formats
`Data/Dee/%08x.dee` from a track hash and opens it with Bink (0x6D0840). In the no-CD exe the
drive-letter argument was removed incompletely (`push edx` with edx = 0 left in), so every track
became `00000000.dee`; ptlefix removes the stray push and restores the open-failed check (audio.cpp).

## Follow camera (mouse look)

`EICameraFollow::UpdateStateFollow` (0x450E20, thiscall, 1 arg, ret 4) is vtable slot 109 of the
follow-camera family (0x871050, 0x8715F0 EICameraTethered, 0x871840, 0x871FB0, 0x872AE8) and is
called directly from 0x4483BC / 0x46387C. Orbit state (PC; Xbox debug offsets are 0x50 lower):

| offset | field |
|---|---|
| +0x140 / +0x144 / +0x148 | desired yaw / distance / pitch |
| +0x14C / +0x150 / +0x154 | current distance / pitch / yaw (radians; pitch 0 = level, + = above) |
| +0x3B0 / +0x3D0 | pitch max / min (1.414 / 0 in the jungle) |
| +0xB4..+0xBC / +0xCC..+0xD4 | target / camera position |

0x450C30 eases current towards desired every frame (yaw via an angle lerp, 0x650300); that is the
swing back behind Harry. The right stick of the game's controller is *not* the camera: it drives
Harry's hands / item selection.

## Renderer command list

The game thread records render commands; the render thread (Present at 0x69A01B) executes them
through two handler tables: 0x8FFF94 (5 entries: push/set/pop of a state at +0xF18, 0x69B150 =
set the 3D window viewport incl. cinematic letterbox) and 0x900000 + id*4 (filled by a static
initialiser at 0x866600; e.g. id 1 0x69C2A0 and id 9 0x69C760 = screen quads, id 27 0x69E900 =
textured quads / text, id 32 0x69FB40 = meshes). 2D uses pretransformed FVF 0x144 quads
(XYZRHW|DIFFUSE|TEX1) drawn with DrawIndexedPrimitiveUP, positions = normalised 0..1 times the
screen size table at [0x920ED4] + [0x920EDC]*16. The HUD icons and the menu book are meshes drawn
in a later 3D window with their own projection (c24..c27), not 2D.
