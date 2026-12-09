#!/usr/bin/env python3
"""Checks the replay against what the original's git commands printed: commit subjects, diffstats, git status."""
import json, re, subprocess, sys

S = json.load(open('/var/tmp/ptlerec/steps_all.json'))
L = {}
for l in open('/var/tmp/ptlerec/run/replay.log.jsonl'):
    d = json.loads(l); L[d['n']] = d

def res(s):
    r = s.get('result') or ''
    return r if isinstance(r, str) else json.dumps(r)

# 1. subjects
subs = {}
for n, s in enumerate(S, 1):
    if s['tool'] != 'Bash': continue
    c = s['input'].get('command', '')
    if not re.search(r'git log[^\n|;]*--oneline|git log[^\n|;]*--format=.?%h %s', c): continue
    for m in re.finditer(r'^([0-9a-f]{7}) (\S.{3,})$', res(s), re.M):
        subs.setdefault(m.group(2)[:60], n)
rep = []
for repo in ('/home/claude/ptle-pc', '/var/tmp/ptlerec/preloss.git'):
    rep += subprocess.run(['git', '--git-dir', repo + ('/.git' if not repo.endswith('.git') else ''), 'log', '--all', '--format=%s'],
                          capture_output=True, text=True).stdout.split('\n')
miss = [(n, k) for k, n in subs.items() if not any(r.startswith(k) for r in rep)]
print('== subjects: %d seen, %d missing' % (len(subs), len(miss)))
for n, k in sorted(miss): print('  MISSING', n, k)

# 2. diffstats
pat = re.compile(r'\d+ files? changed(?:, \d+ insertions?\(\+\))?(?:, \d+ deletions?\(-\))?')
bad = 0
for n, s in enumerate(S, 1):
    o = pat.findall(res(s))
    if not o or n not in L: continue
    out = L[n].get('out') or ''
    r = pat.findall(out)
    if len(out) < 150 and not r:
        continue  # (output not kept)
    if o != r:
        bad += 1; print('  STAT', n, L[n].get('act'), 'O:', o, 'R:', r)
print('== diffstats differing:', bad)

# 3. git status --short
st = re.compile(r'^([ MADRCU?!]{2}) (\S.*)$', re.M)
bad = 0
for n, s in enumerate(S, 1):
    if s['tool'] != 'Bash' or n not in L: continue
    c = s['input'].get('command', '')
    if 'git status --short' not in c and 'git status -s' not in c: continue
    o = set(m.group(0) for m in st.finditer(res(s)))
    out = L[n].get('out') or ''
    if len(out) >= 3990: continue
    r = set(m.group(0) for m in st.finditer(out))
    if o and o != r:
        bad += 1
        print('  STATUS', n, 'only orig:', sorted(o - r)[:8], 'only replay:', sorted(r - o)[:8])
print('== status differing:', bad)
