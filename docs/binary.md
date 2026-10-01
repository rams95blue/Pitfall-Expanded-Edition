# The PC binary

| File | SHA-1 | Notes |
|---|---|---|
| `PITFALL The Lost Expedition.exe` | `f25ae8d4c8e77089ffa0fc229e28bdad42ad026d` | US retail, PECompact 2.x wrapped, 1 850 880 bytes |
| `PITFALL_unpacked.exe` (our rebuild) | `c7c894dd820186e033857ec0a44ccd814bb20138` | output of `tools/unpack/unpack.py` |
| `Start.exe` | `6bf2b19e98e59927e3c707a4c42d3ce2c0beb721` | MFC launcher (VC6), writes the settings to the registry |
| `KBhook.dll` | `dab46d9fdbe4344e023e5fe1844b3cf0c148eb24` | global low-level keyboard hook, see engine notes |
| `binkw32.dll` | `1e35ecc4b435d9ede86b2e050a6e2329b5fba8b5` | RAD Bink video |

## Toolchain

- Link timestamp **2004-09-08 13:58:45 UTC**, linker 7.10, Rich header = **Visual C++ .NET 2003 (7.1, build 3077)**.
- No RTTI (`/GR-`); the only type descriptors are CRT ones (`std::logic_error`...).
- Game code is compiled **without optimisation** (every method spills `ecx` to `[ebp-4]` and reloads it,
  `push ebp/mov ebp,esp` everywhere). Engine support code (config parser, CRT, D3DX) is optimised.
  Unoptimised MSVC output is the easiest case for a byte-matching decomp later.
- Statically linked: MSVC 7.1 CRT, **D3DX9** (including the HLSL compiler -- `ps_1_x` error strings),
  **Havok** (`hkbase`), libpng/zlib, Bink import lib.
- Leaked source paths: `d:\pitfallpc\engine\e_scratchbuffman.h`, `.\e_memman.cpp`, `.\e_resloader.cpp`,
  `.\e_sfxmanager.cpp`, `.\XBox\e_xboxaudiosampleman.cpp`, `world\world.cpp`,
  `/eor/src2/games/pit/watertype.h` -- i.e. Edge of Reality's `E*` engine ported by Beenox.

## Packer

PECompact 2.x. Entry point `0x401000`:

```
mov  eax, 0x9683F0        ; SEH handler inside the stub (in .rsrc)
push eax
push dword fs:[0]
mov  fs:[0], esp
xor  eax, eax
mov  [eax], ecx           ; deliberate access violation
```

The handler patches the faulting instruction into `jmp 0x968413` and resumes. The stub then
`VirtualAlloc`s a buffer, decompresses the whole image, copies it back, and resolves imports
with `GetModuleHandleA` -> `LoadLibraryA` -> `GetProcAddress` in this order:

`d3d9, DINPUT8, WINMM, DSOUND, binkw32, KERNEL32, USER32, GDI32, ADVAPI32`

and finally jumps to the real OEP **`0x824B53`** (`WinMainCRTStartup`: `push 60h / push 8C7530h / call __SEH_prolog`).
There is no CD check or other DRM layer inside. The emulator confirms that all code is already
final when `DINPUT8.dll` is loaded, which is what makes a `dinput8.dll` proxy safe to patch code from `DllMain`.

The original import directory survives at `0x8E2814`: descriptors and hint/name strings are intact,
PECompact only overwrote the INT/IAT slots with resolved addresses. `rebuild_pe.py` re-points them,
so the rebuilt exe has the *original* 168 imports, not a synthesised table.

## Section layout (recovered)

| Section | VA | Evidence |
|---|---|---|
| `.text` | `0x401000-0x869000` | IAT starts at `0x869000` |
| `.rdata` | `0x869000-0x8E4000` | import directory/name strings end at `~0x8E3xxx` |
| `.data` | `0x8E4000-0x95B000` | lowest page written by code; `__security_cookie` at `0x90BC48` |
| `.rsrc` | `0x95B000-0x969000` | unchanged (tail holds the PECompact stub) |

## Retail CD build vs the packed exe

The retail discs (Aspyr, InstallShield Express MSI `Win\PITFALL The Lost Expedition.msi` +
`Win\Data1.cab` on CD 1) install an **unpacked** exe (5,349,376 bytes, SizeOfImage 0x55B000,
same OEP 0x824B53, same .text/.rdata/.data VAs). The PECompact-packed exe ptlefix targets
(SizeOfImage 0x569000) differs from it only in GameMain's CD check (0x60D6F6-0x60DF70, plus
0x60DF92, 0x60E052, 0x60E937, 0x6A7A7E, 0x6A7AAA) and in the media paths:

| retail (CD 2, volume label `PTLE CD2`) | packed exe |
|---|---|
| `%c:/Data/Dee/%08x.dee` (music, Bink audio) | `./Data/Dee/%08x.dee` |
| `%c:/Data/Smo/001b.smo` ... `004.smo` (Aspyr/Activision intros, cutscenes) | `./Data/Smo/...` |

The installer never copies `Data\Dee` (159 MB) or `Data\Smo` (44 MB); they stay on CD 2. With the
packed exe they have to be copied into `Game\data\` or the game runs without music and movies.
`movies.arc` is 0 bytes in the retail install too. CD 1's root `setup.exe` (+ `setup.W02-W04` on
CD 2) is a Russian-language Wise wrapper from the disc publisher, not the Aspyr installer.
