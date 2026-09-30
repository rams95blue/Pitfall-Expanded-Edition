#!/usr/bin/env python3
"""Check every address/signature the hook DLL relies on against the unpacked exe.

Parses src/game/addresses.h and every PTLE_REIMPL(...) in src/, then verifies:
  - reimplemented function prologues match
  - immediate/constant patch sites hold the expected bytes
  - redirected call sites are the expected call instructions
Exit code 1 on any mismatch.  Usage: verify_sites.py [path/to/PITFALL_unpacked.exe]
"""
import glob
import re
import struct
import sys
from pathlib import Path

import pefile

ROOT = Path(__file__).resolve().parents[1]
EXE = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "work" / "PITFALL_unpacked.exe"
BASE = 0x400000

img = pefile.PE(str(EXE)).get_memory_mapped_image()


def rd(va, n):
    return img[va - BASE: va - BASE + n]


def hexmatch(va, pattern):
    toks = pattern.split()
    data = rd(va, len(toks))
    return all(t in ("??", "?") or int(t, 16) == b for t, b in zip(toks, data))


src = (ROOT / "src/game/addresses.h").read_text()
A = {m.group(1): int(m.group(2), 16) for m in re.finditer(r"constexpr uintptr_t (\w+)\s*=\s*0x([0-9A-Fa-f]+)", src)}
hotkeys = [int(x, 16) for x in re.findall(r"0x([0-9A-F]{6})", src.split("site_RegisterHotKey[]")[1].split("};")[0])]

fails = 0


def check(ok, what):
    global fails
    print(("  ok   " if ok else "  FAIL ") + what)
    fails += 0 if ok else 1


print("reimplemented functions:")
for f in glob.glob(str(ROOT / "src/**/*.cpp"), recursive=True):
    for m in re.finditer(r'PTLE_REIMPL(?:_IF)?\(addr::(\w+),\s*(\w+),\s*"([^"]+)"', Path(f).read_text()):
        va = A[m.group(1)]
        check(hexmatch(va, m.group(3)), f"{m.group(2)} @ {va:#x}")

print("aspect immediates / constants:")
for name in ("imm_ECamera_DefaultAspect", "imm_UI3DWindow_Aspect", "k_RendererAspect"):
    check(rd(A[name], 4) == struct.pack("<f", 4 / 3), f"{name} @ {A[name]:#x} == 4/3")
check(rd(A["k_CinematicAspect"], 4) == bytes.fromhex("398ee33f"), "k_CinematicAspect == 16/9")
check(rd(A["imm_CreateDevice_Msaa"], 4) == b"\x02\0\0\0", "imm_CreateDevice_Msaa == 2")

print("call sites:")
for site in ("site_GameMain_SettingsLoad", "site_InputInit_SettingsLoad"):
    e8 = rd(A[site], 5)
    tgt = A[site] + 5 + struct.unpack("<i", e8[1:])[0]
    check(e8[0] == 0xE8 and tgt == A["Settings_Load"], f"{site} -> Settings_Load @ {A[site]:#x}")
check(hexmatch(A["Direct3DCreate9_thunk"], "FF 25 BC 92 86 00"), "Direct3DCreate9 thunk")
check(hexmatch(A["DirectSoundCreate8_thunk"], "FF 25 1C 90 86 00"), "DirectSoundCreate8 thunk")
for site, target in (("site_Update_GetPad", "Pad_GetState"), ("site_Update_PollKeyboard", "Keyboard_Poll"),
                     ("site_ControllerUpdate_A", "PCController_Update"), ("site_ControllerUpdate_B", "PCController_Update")):
    e8 = rd(A[site], 5)
    tgt = A[site] + 5 + struct.unpack("<i", e8[1:])[0]
    check(e8[0] == 0xE8 and tgt == A[target], f"{site} -> {target} @ {A[site]:#x}")
check(rd(A["imm_HardwiredEnter"] - 1, 2) == b"\x6a\x1c", "hard-wired Enter push 1Ch")
check(rd(A["imm_HardwiredSpace"] - 1, 2) == b"\x6a\x39", "hard-wired Space push 39h")
check(hexmatch(A["IsKeyDown"], "8B 44 24 04 83 F8 FF 75 03 32 C0 C3 83 F8 01"), "IsKeyDown body")


def ff15(site, iat):
    return rd(site, 6) == b"\xff\x15" + struct.pack("<I", iat)


check(len(hotkeys) == 17 and all(ff15(s, A["iat_RegisterHotKey"]) for s in hotkeys), f"{len(hotkeys)} RegisterHotKey sites")
check(ff15(A["site_GameMain_DisableTray"], A["iat_EnableWindow"]), "EnableWindow(tray) site")
check(ff15(A["site_GameMain_TopmostPos"], A["iat_SetWindowPos"]), "SetWindowPos(topmost) site")

print("dllmain build signature:")
check(hexmatch(A["CrtEntry"], "6A 60 68 30 75 8C 00"), "CRT entry")
check(hexmatch(A["site_GameMain_SettingsLoad"] - 5, "68 48 4E 8A 00 E8"), "push regPath; call")

print("globals sanity:")
w = struct.unpack("<5I", rd(A["k_ResWidths"], 20))
h = struct.unpack("<5I", rd(A["k_ResHeights"], 20))
check(w == (640, 800, 1024, 1280, 1600) and h == (480, 600, 768, 1024, 1200), f"resolution tables {w} {h}")
check(rd(A["k_SettingsRegPath"], 12) == b"Software\\Asp", "settings registry path string")

print(f"\n{'ALL OK' if not fails else str(fails) + ' FAILURE(S)'}")
sys.exit(1 if fails else 0)
