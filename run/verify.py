#!/usr/bin/env python3
"""verify.py [from] [to]: compare the end of every replayed Bash step's output with the original's.

problems.py only checks the steps that print files. This also checks the steps that ran: a generator that
failed here (missing input, unknown commit) shows up as a different tail. Lines that always differ
(timings, dates, temp names, sizes on disk) are normalised away first."""
import json, re, sys

A = int(sys.argv[1]) if len(sys.argv) > 1 else 1
B = int(sys.argv[2]) if len(sys.argv) > 2 else 99999
S = {s['n']: s for s in json.load(open('/var/tmp/ptlerec/steps_all.json'))}
R = {}
for l in open('/var/tmp/ptlerec/run/replay.log.jsonl'):
    if l.startswith('{"n"'):
        d = json.loads(l)
        if 'act' in d:
            R[d['n']] = d

NOISE = [
    (r'real\s+\d+m[\d.]+s|user\s+\d+m[\d.]+s|sys\s+\d+m[\d.]+s', 'T'),
    (r'\[\d\d:\d\d:\d\d\.\d+\]', '[TS]'),
    (r'\b\d{4}-\d\d-\d\d[ T]\d\d:\d\d(:\d\d)?\S*', 'DATE'),
    (r'\b(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec)\s+\d+\s+(\d\d:\d\d|\d{4})', 'DATE'),
    (r'/tmp/cc\w+\.o|/tmp/tmp\w+', 'TMP'),
    (r'\b[0-9a-f]{7}\b', 'H'),
    (r'\(\d+(\.\d+)? s\)|in \d+(\.\d+)? s\b|\d+(\.\d+)?s\b', 'S'),
    (r'│', '|'), (r'[\u2500-\u257f]', '-'),
    (r'/var/tmp/ptlerec/run/cur\.sh: line \d+', '/bin/bash: line N'),
    (r'/bin/bash: line \d+', '/bin/bash: line N'),
    (r'/usr/bin/(\w+):', r'\1:'),
    (r'\s+', ' '),
]
SKIP_CMD = re.compile(r'\b(df|du|ps|free|date|pgrep|uptime|nproc|top)\b|ls -la|ls -l|md5sum|sha\d+sum|stat |'
                      r'ptlefix\.log|\.log\b|/game/|wine|Xvfb|shot\.sh|screenshot|sleep|time ')


def norm(t):
    for a, b in NOISE:
        t = re.sub(a, b, t)
    return t.strip()


out = []
for n in sorted(R):
    if not A <= n <= B:
        continue
    d = R[n]
    if d['act'] not in ('run', 'skip-readonly-ran'):
        continue
    s = S[n]
    c = s['input'].get('command', '')
    if SKIP_CMD.search(c):
        continue
    o = (s.get('result') or '').strip()
    r = (d.get('out') or '').strip()
    if o.startswith('<persisted-output>') or o.startswith('Exit code 14') or 'Command timed out' in o:
        continue
    o2, r2 = norm(o), norm(r)
    k = min(len(r2), len(o2), 160)
    if k < 8:
        if bool(o2) != bool(r2):
            out.append((n, o2[-120:], r2[-120:], c))
        continue
    if o2[-k:] != r2[-k:]:
        out.append((n, o2[-120:], r2[-120:], c))
for n, o, r, c in out:
    print('##', n, c[:100].replace('\n', ' | '))
    print('   O:', o)
    print('   R:', r)
print(len(out), 'differ')
