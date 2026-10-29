#!/usr/bin/env python3
"""Turn a walk recording (ptlefix_walk.bin, [Debug] RecordWalk=1) into src/qol/legs_walk.h.

walkcycle.py <recording> <out.h> [--scale S] [--frames N]

The recording: int32 node count, then per world compute while Harry walks or runs (state 8):
float time (s, real), float speed (velocity length), node count x 16 floats (each leg bone relative
to the pelvis). The game ran with its time scale lowered (0x8F1E98 = S, default 0.2) to get enough
samples per stride. One cycle is found from the right calf's lowest point to the next one at full
speed, resampled to N frames, and its length in world units is speed * period * S.
"""
import struct, sys

def main():
    args = [a for a in sys.argv[1:]]
    scale, frames = 0.2, 32
    if '--scale' in args:
        i = args.index('--scale'); scale = float(args[i + 1]); del args[i:i + 2]
    if '--frames' in args:
        i = args.index('--frames'); frames = int(args[i + 1]); del args[i:i + 2]
    src, out = args
    d = open(src, 'rb').read()
    n = struct.unpack_from('<i', d, 0)[0]
    rec = 8 + n * 64
    fr = []
    for o in range(4, len(d) - rec + 1, rec):
        t, v = struct.unpack_from('<2f', d, o)
        fr.append((t, v, [struct.unpack_from('<16f', d, o + 8 + 64 * k) for k in range(n)]))
    top = max(f[1] for f in fr)
    full = [f for f in fr if f[1] > top * 0.98]
    # the longest run of full-speed frames without a gap
    runs, cur = [], [full[0]]
    for a, b in zip(full, full[1:]):
        if b[0] - a[0] > 0.3:
            runs.append(cur); cur = []
        cur.append(b)
    runs.append(cur)
    seg = max(runs, key=len)
    sig = [f[2][5][13] for f in seg]  # right calf, y (forward) relative to the pelvis
    # local minima
    mins = [i for i in range(1, len(sig) - 1) if sig[i] <= sig[i - 1] and sig[i] < sig[i + 1] and sig[i] < min(sig) * 0.8]
    if len(mins) < 2:
        sys.exit('no full cycle in the recording')
    a, b = mins[0], mins[1]
    t0, t1 = seg[a][0], seg[b][0]
    period = t1 - t0
    dist = top * period * scale
    print(f'{len(fr)} frames, {len(seg)} at full speed {top:.2f}; cycle {period:.2f} s real = {period * scale:.3f} s game, {dist:.2f} units')

    def at(t):
        for i in range(a, b):
            if seg[i][0] <= t <= seg[i + 1][0]:
                u = (t - seg[i][0]) / (seg[i + 1][0] - seg[i][0])
                return [[x + (y - x) * u for x, y in zip(m0, m1)] for m0, m1 in zip(seg[i][2], seg[i + 1][2])]
        return seg[b][2]

    names = ['Bip01 L Thigh', 'Bip01 L Calf', 'Bip01 L Foot', 'Bip01 L Toe0', 'Bip01 R Thigh', 'Bip01 R Calf', 'Bip01 R Foot', 'Bip01 R Toe0']
    assert n == len(names)
    lines = ['// Harry\'s walk cycle, each leg bone relative to the pelvis (legs.cpp), from a recording of the game',
             f'// (tools/legs/walkcycle.py; {top:.2f} units/s, {period * scale:.3f} s a cycle). Generated: do not edit.',
             '#pragma once', 'namespace legs {', f'constexpr int kWalkNodes = {n};',
             'inline const char* const kWalkNodeNames[kWalkNodes] = {' + ', '.join(f'"{x}"' for x in names) + '};',
             f'constexpr int kWalkFrames = {frames};', f'constexpr float kWalkCycleDistance = {dist:.4f}f;',
             'inline const float kWalkCycle[kWalkFrames][kWalkNodes][16] = {']
    for k in range(frames):
        ms = at(t0 + period * k / frames)
        lines.append('    {' + ', '.join('{' + ', '.join(f'{x:.5f}f' for x in m) + '}' for m in ms) + '},')
    lines += ['};', '}  // namespace legs', '']
    open(out, 'w').write('\n'.join(lines))
    print('->', out)

main()
