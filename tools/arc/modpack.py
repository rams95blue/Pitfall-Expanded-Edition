#!/usr/bin/env python3
"""Build a mod overlay for ptlefix: replaced/added resources without touching the original data.

    modpack.py <Game/data> <mod source dir> <Game/mods/data>

The mod source dir holds one folder per section (Scripts, Models, Textures, Levels, QuickDatas,
...), each with resource files named by their hash (1cb1432d.bin) or by resource name (b15.bin;
hash = CRC32 of the upper-cased name). The output folder gets a new index.ind and, for every
section that changed, a copy of its .arc with the new data appended (2 KB aligned). ptlefix
([System] Mods=1) opens files under Game\\mods\\data\\ instead of Game\\data\\ when they exist, so
deleting the mods folder restores the original game.
"""
import os, shutil, struct, sys, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import extract  # noqa: E402


def hash_of(stem):
    try:
        if len(stem) == 8:
            return int(stem, 16)
    except ValueError:
        pass
    return zlib.crc32(stem.upper().encode()) & 0xFFFFFFFF


def patch_dataset(blob, scripts):
    """Level datasets (Datasets section) carry their own copies of the level's scripts in a leading
    'Scripts' block: u32 count, then {u32 hash, u32 size, u32 0, data[size]}. Replace the modded
    ones (sizes may change; the loader reads the block sequentially). Returns new bytes or None."""
    i = blob.find(b'Scripts\0', 0, 256)
    if i < 0:
        return None
    p = i + 8
    cnt = struct.unpack_from('<I', blob, p)[0]
    p += 4
    out = [blob[:p]]
    changed = False
    for _ in range(cnt):
        h, sz, z = struct.unpack_from('<III', blob, p)
        data = blob[p + 12:p + 12 + sz]
        if h in scripts:
            data = scripts[h]
            changed = True
        out.append(struct.pack('<III', h, len(data), z) + data)
        p += 12 + sz
    if not changed:
        return None
    out.append(blob[p:])
    return b''.join(out)


def write_index(path, secs, raw_names):
    # rebuild index.ind: u32 N, u32 offsets[N+1], then name / table blocks
    blocks = []
    for name, entries in secs.items():
        blocks.append(raw_names[name])
        entries = sorted(entries)
        t = struct.pack('<I', len(entries)) + struct.pack(f'<{len(entries)}I', *[h for h, o, s in entries])
        t += b''.join(struct.pack('<II', o, s) for h, o, s in entries)
        blocks.append(t)
    n = len(blocks)
    head = 4 + 4 * (n + 1)
    offs, pos = [], head
    for b in blocks:
        offs.append(pos)
        pos += len(b)
    offs.append(pos)
    with open(path, 'wb') as f:
        f.write(struct.pack('<I', n) + struct.pack(f'<{n + 1}I', *offs) + b''.join(blocks))


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        sys.exit(1)
    data, src, out = sys.argv[1:4]
    idx = os.path.join(data, 'index.ind')
    secs = extract.read_index(idx, False)
    raw = open(idx, 'rb').read()
    n = struct.unpack_from('<I', raw, 0)[0]
    offs = struct.unpack_from('<%dI' % (n + 1), raw, 4)
    raw_names = {}
    for i in range(0, n, 2):
        blk = raw[offs[i]:offs[i + 1]]
        raw_names[blk.split(b'\0')[0].decode()] = blk
    os.makedirs(out, exist_ok=True)
    changed = 0
    for sec in os.listdir(src):
        sdir = os.path.join(src, sec)
        if not os.path.isdir(sdir):
            continue
        if sec not in secs:
            print(f'skipping unknown section {sec}')
            continue
        arc = extract.find_arc(data, extract.ARC.get(sec, sec))
        if not arc:
            print(f'no .arc for {sec}')
            continue
        dst = os.path.join(out, os.path.basename(arc))
        shutil.copyfile(arc, dst)
        entries = {h: (o, s) for h, o, s in secs[sec]}
        with open(dst, 'r+b') as f:
            for fn in sorted(os.listdir(sdir)):
                stem, _ = os.path.splitext(fn)
                h = hash_of(stem)
                data_b = open(os.path.join(sdir, fn), 'rb').read()
                f.seek(0, 2)
                pos = f.tell()
                pad = (-pos) % 2048
                f.write(b'\0' * pad)
                pos += pad
                f.write(data_b)
                print(f'{sec}/{fn}: {h:08x} {"replaced" if h in entries else "added"} ({len(data_b)} bytes)')
                entries[h] = (pos, len(data_b))
                changed += 1
        secs[sec] = [(h, o, s) for h, (o, s) in entries.items()]
    # scripts are also embedded in the level datasets: patch those too
    sdir = os.path.join(src, 'Scripts')
    if os.path.isdir(sdir) and 'Datasets' in secs:
        scripts = {hash_of(os.path.splitext(fn)[0]): open(os.path.join(sdir, fn), 'rb').read() for fn in os.listdir(sdir)}
        arc = extract.find_arc(data, extract.ARC['Datasets'])
        dst = os.path.join(out, os.path.basename(arc))
        entries = {h: (o, s_) for h, o, s_ in secs['Datasets']}
        patched = {}
        with open(arc, 'rb') as f:
            for h, (o, s_) in entries.items():
                f.seek(o)
                nb = patch_dataset(f.read(s_), scripts)
                if nb is not None:
                    patched[h] = nb
        if patched:
            if not os.path.exists(dst):
                print(f'copying {os.path.basename(arc)} ({os.path.getsize(arc) >> 20} MB) ...')
                shutil.copyfile(arc, dst)
            with open(dst, 'r+b') as f:
                for h, nb in patched.items():
                    f.seek(0, 2)
                    pos = f.tell()
                    pad = (-pos) % 2048
                    f.write(b'\0' * pad)
                    pos += pad
                    f.write(nb)
                    entries[h] = (pos, len(nb))
                    print(f'Datasets/{h:08x}: embedded script(s) updated ({len(nb)} bytes)')
            secs['Datasets'] = [(h, o, s_) for h, (o, s_) in entries.items()]
    write_index(os.path.join(out, 'index.ind'), secs, raw_names)
    # sanity: the rebuilt index parses and lists the same sections
    check = extract.read_index(os.path.join(out, 'index.ind'), False)
    assert list(check) == list(secs), 'index rebuild mismatch'
    print(f'{changed} resource(s); overlay written to {out}')


if __name__ == '__main__':
    main()
