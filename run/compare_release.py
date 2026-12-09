#!/usr/bin/env python3
"""Compare the replayed tree with the files the 0.63.1 release zip carries (tools, ini, manual sources)."""
import hashlib, sys, zipfile
Z = '/mnt/user-data/attachments/1b57ec5d-a154-53a2-852e-e98416ee1434/91fc5985-Pitfall-Expanded-Edition-0.63.1.zip'
T = '/home/claude/ptle-pc'
same = diff = missing = 0
with zipfile.ZipFile(Z) as z:
    for i in z.infolist():
        if i.is_dir():
            continue
        n = i.filename
        cand = [f'{T}/{n}', f'{T}/dist/{n}']
        data = z.read(n)
        for c in cand:
            try:
                mine = open(c, 'rb').read()
            except FileNotFoundError:
                continue
            norm = lambda b: b.replace(b'\r\n', b'\n')
            if norm(mine) == norm(data):
                same += 1
                print('SAME   ', n)
            else:
                diff += 1
                print('DIFF   ', n, len(data), len(mine))
            break
        else:
            missing += 1
            print('NOTREE ', n)
print(f'same {same}  differ {diff}  not in tree {missing}')
