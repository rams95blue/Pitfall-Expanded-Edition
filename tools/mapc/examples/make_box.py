#!/usr/bin/env python3
"""Writes box.map: the debug box, a small closed room for trying out moves and features at a high
frame rate (nothing in it but a few blocks: no foliage, water or characters).

    python3 tools/mapc/examples/make_box.py tools/mapc/examples/box.map
    python3 tools/mapc/mapc.py tools/mapc/examples/box.map "<Game>" --name box

The second line writes Game\\mods\\res\\{Models,Levels,Datasets}\\box.bin, a level of its own (built
on the gym's dataset, the gym stays as it is); F1 > Tuning > Load map > Debug box, or the dev
command "map box", loads it.

Units are inches (Harry is about 66 tall; 12 = one game unit). Harry starts in the north, facing
south (the gym's start heading). Around the room:
    east   stairs of 8, 16, 24, 32 and 48 (one step each) up to a ledge 64 high, and a 128 drop
    west   ramps of 15, 30 and 45 degrees up to a ledge 96 high
    south  two pillars (walls to walk and sling-walk into) and a climbable crystal wall
    centre a low box 24 high to jump on, a tall block 160 high with three crates (40, 80, 120) leading up
"""
import sys

FLOOR, BLOCK, WALL, LEDGE, CLIMB = 'gym_dirt', 'gym_grass', 'c00_ws_rockwall', 'kg_walkway', 's_aj_ice_crystal_climbing'


def sub(a, b): return tuple(x - y for x, y in zip(a, b))
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def plane(n, p, tex):
    """a face with outward normal n through point p (mapfile.py: normal = (p2-p0) x (p1-p0))"""
    a = (1, 0, 0) if n[0] == 0 and n[1] == 0 else (-n[1], n[0], 0)
    b = cross(a, n)
    p1 = tuple(p[k] + a[k] for k in range(3))
    p2 = tuple(p[k] + b[k] for k in range(3))
    ax = max(range(3), key=lambda k: abs(n[k]))
    u, v = {0: ((0, 1, 0), (0, 0, -1)), 1: ((1, 0, 0), (0, 0, -1)), 2: ((1, 0, 0), (0, -1, 0))}[ax]
    f = lambda q: '( %d %d %d )' % q
    return '%s %s %s %s [ %d %d %d 0 ] [ %d %d %d 0 ] 0 1 1' % (f(p), f(p1), f(p2), tex, *u, *v)


def brush(planes):
    return '{\n' + '\n'.join(planes) + '\n}'


def box(x0, y0, z0, x1, y1, z1, tex, top=None):
    return brush([plane((-1, 0, 0), (x0, y0, z0), tex), plane((0, -1, 0), (x0, y0, z0), tex),
                  plane((0, 0, -1), (x0, y0, z0), tex), plane((1, 0, 0), (x1, y1, z1), tex),
                  plane((0, 1, 0), (x1, y1, z1), tex), plane((0, 0, 1), (x1, y1, z1), top or tex)])


def ramp_west(x0, x1, y0, y1, h, tex, top):
    """a wedge on the floor, 0 high at x1 rising to h at x0 (the ledge side)"""
    run = x1 - x0
    return brush([plane((-1, 0, 0), (x0, y0, 0), tex), plane((0, -1, 0), (x0, y0, 0), tex),
                  plane((0, 0, -1), (x0, y0, 0), tex), plane((0, 1, 0), (x1, y1, 0), tex),
                  plane((h, 0, run), (x1, y0, 0), top)])


def main(out):
    W, H = 1024, 192   # half size of the room, wall height
    b = []
    b.append(box(-W, -W, -32, W, W, 0, FLOOR))
    # walls
    b.append(box(-W - 32, -W - 32, 0, -W, W + 32, H, WALL))
    b.append(box(W, -W - 32, 0, W + 32, W + 32, H, WALL))
    b.append(box(-W, -W - 32, 0, W, -W, H, WALL))
    b.append(box(-W, W, 0, W, W + 32, H, WALL))
    # east: single steps of growing height, then stairs to a ledge 64 high with a drop behind
    for i, h in enumerate((8, 16, 24, 32, 48)):
        y = -640 + i * 160
        b.append(box(512, y, 0, 640, y + 96, h, BLOCK, LEDGE))
    for i in range(4):
        b.append(box(704 + i * 64, 160, 0, 768 + i * 64, 416, 16 * (i + 1), BLOCK, LEDGE))
    b.append(box(960, 160, 0, W, 416, 64, BLOCK, LEDGE))
    b.append(box(704, 480, 0, W, 736, 128, BLOCK, LEDGE))  # a 128 block next to it: a drop from 64 up
    # west: ramps of 15, 30 and 45 degrees up to a ledge 96 high
    b.append(box(-W, -640, 0, -832, 640, 96, BLOCK, LEDGE))
    for (y0, y1), run in (((-640, -384), 358), ((-256, 0), 166), ((128, 384), 96)):
        b.append(ramp_west(-832, -832 + run, y0, y1, 96, BLOCK, LEDGE))
    # south: two pillars and a climbable wall
    b.append(box(-448, -576, 0, -384, -512, H, WALL))
    b.append(box(-192, -576, 0, -128, -512, H, WALL))
    b.append(box(128, -W, 0, 448, -W + 48, 384, WALL))
    b.append(box(160, -W + 48, 16, 416, -W + 64, 368, CLIMB))
    # centre: a low box, a tall block and crates to climb it
    b.append(box(-96, -96, 0, 96, 96, 24, BLOCK, LEDGE))
    b.append(box(-448, -64, 0, -320, 64, 160, BLOCK, LEDGE))
    for i, h in enumerate((120, 80, 40)):  # gaps of 32 between them
        y = -160 - 96 * i
        b.append(box(-448, y, 0, -352, y + 64, h, BLOCK, LEDGE))
    ents = ['{\n"classname" "worldspawn"\n"mapversion" "220"\n"_ambient" "90 90 95"\n' + '\n'.join(b) + '\n}',
            '{\n"classname" "info_player_start"\n"origin" "0 640 24"\n"angle" "270"\n}',
            '{\n"classname" "light"\n"origin" "0 0 320"\n"light" "255 245 230 900"\n}',
            '{\n"classname" "light"\n"origin" "640 640 256"\n"light" "220 230 255 500"\n}',
            '{\n"classname" "light"\n"origin" "-640 -640 256"\n"light" "255 230 210 500"\n}']
    open(out, 'w').write('// Game: Generic\n// Format: Valve\n// written by make_box.py\n' + '\n'.join(ents) + '\n')
    print('->', out)


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'box.map')
