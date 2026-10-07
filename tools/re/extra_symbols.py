#!/usr/bin/env python3
"""Generate symbols/ptle_pc_extra.csv from tables inside the exe:

  - script natives: the 11 script function tables (tools/script/ptlescript.py) -> Script_<Name>
  - Harry's state table 0x8EAB38 (logic / animation / exit per state) -> EIHarry::St_<name>_*
  - the d:\\tweak.txt variables (tools/re/tweaks.py) -> g_tweak<name>
  - globals and functions found while reverse engineering (see docs/engine-notes.md)

tools/xbox/export_symbols.py merges this file under the hand-made names.
"""
import csv, os, re, struct, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools' / 'script'))
import ptlescript  # noqa: E402

exe_path = str(ROOT / 'work' / 'PITFALL_unpacked.exe')
exe = ptlescript.Exe(exe_path)
rows = {}


def add(addr, name, kind, comment=''):
    if addr and addr not in rows:
        rows[addr] = (name, kind, comment)


# script natives
funcs = ptlescript.load_funcs(exe_path)
seen = {}
for fid, (name, sig, ret, fn) in sorted(funcs.items()):
    safe = re.sub(r'[^A-Za-z0-9_]', lambda m: {'+': 'Add', '-': 'Sub', '*': 'Mul', '/': 'Div', '%': 'Mod', '=': 'Eq',
                                                  '!': 'Not', '<': 'Lt', '>': 'Gt', '&': 'And', '|': 'Or'}.get(m.group(0), '_'), name)
    nm = f'Script_{safe}_{sig.replace("0", "") or "v"}'
    if fn in rows:
        continue
    add(fn, nm, 'func', f'script native {fid >> 20}:{fid & 0xFFFFF} {ptlescript.fmt_func(fid, funcs[fid])}')

# Harry state table
for i in range(146):
    a = 0x8EAB38 + i * 0x30
    e = struct.unpack_from('<12I', exe.d, exe.off(a))
    nm = re.sub(r'[^A-Za-z0-9_]', '_', exe.cstr(e[1]))
    for slot, what in ((4, 'Logic'), (5, 'Anim'), (6, 'Exit')):
        if e[slot] and e[slot] != 0x4C15A0:
            add(e[slot], f'EIHarry::St_{nm}_{what}', 'func', f'Harry state {i} {nm}')
add(0x4C15A0, 'EIHarry::St_Nothing', 'func', 'empty state callback')

# tweak variables
out = subprocess.run([sys.executable, str(ROOT / 'tools/re/tweaks.py'), exe_path], capture_output=True, text=True).stdout
for line in out.splitlines():
    a, t, nm, v = line.split('\t')
    add(int(a, 16), 'g_tweak' + nm, 'data', f'd:\\tweak.txt variable (type {t}, default {v})')

known = [
    (0x8EAB38, 'g_HarryStateTable', 'data', '146 x 0x30: id,name,anim,?,logic,anim,exit,next,camera,...'),
    (0x917034, 'g_pHarry', 'data', 'EIHarry*'),
    (0x917088, 'g_CurrentLevelHash', 'data', 'CRC32 of the level name (A03 = 0xEE8F6900)'),
    (0x8FB968, 'g_dt', 'data', 'frame time step (game time)'),
    (0x9105C0, 'g_dtReal', 'data', 'unscaled frame time'),
    (0x8F1E98, 'g_TimeScale', 'data', 'game speed (cheats, scripts)'),
    (0x917794, 'g_TargetFrameTime', 'data', '1/60; dt lower clamp'),
    (0x8A56A0, 'k_MinFrameTime', 'data', 'frame limiter: Sleep below 0.01657 s'),
    (0x90DA18, 'g_CheatFlags', 'data', '13 bytes, see docs/engine-notes.md Cheats'),
    (0x42D7B0, 'Cheats_Update', 'func', 'cheat code entry'),
    (0x42D730, 'Cheats_Reset', 'func', ''),
    (0x4CB530, 'Tweaks_Register', 'func', 'd:\\tweak.txt variables'),
    (0x4CBB70, 'Tweaks_Apply', 'func', ''),
    (0x4CF440, 'EIHarry::MoveInAir', 'func', 'air control, landing'),
    (0x4D2260, 'EIHarry::DoMoveWalkRun', 'func', ''),
    (0x4D0FD0, 'EIHarry::JumpSetup', 'func', 'jump gravity / duration'),
    (0x4B1D60, 'EIHarry::SwitchState', 'func', ''),
    (0x650240, 'Ease', 'func', 'ease(target, current, rate, eps)'),
    (0x91F918, 'g_ScriptEngine', 'data', 'tables +0x404, counts +0x484, ntables +0x504'),
    (0x69FB40, 'RenderCmd_DrawMeshStrip', 'func', 'one skinned strip, own VB'),
    (0x5096FD, 'Level_ApplyTimeScaleCheats', 'func', ''),
    (0x572920, 'ELoadUi_LoadSuccessful_Enter', 'func', ''),
    (0x572A50, 'ELoadUi_LoadSuccessful_Update', 'func', ''),
]
for a, n, k, c in known:
    rows[a] = (n, k, c)

dst = ROOT / 'symbols' / 'ptle_pc_extra.csv'
with open(dst, 'w', newline='') as f:
    w = csv.writer(f)
    w.writerow(['address', 'name', 'kind', 'comment'])
    for a in sorted(rows):
        n, k, c = rows[a]
        w.writerow([f'0x{a:08X}', n, k, c])
print(f'{len(rows)} symbols -> {dst}')
