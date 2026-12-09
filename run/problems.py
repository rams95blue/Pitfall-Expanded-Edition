#!/usr/bin/env python3
"""Summarise the replay log: failed edits, Read mismatches, patch scripts that failed where the original didn't."""
import collections, json, re, sys
L = [json.loads(l) for l in open('/var/tmp/ptlerec/run/replay.log.jsonl')]
S = {s['n']: s for s in json.load(open('/var/tmp/ptlerec/run/steps_all.json'))}
lo = int(sys.argv[1]) if len(sys.argv) > 1 else 0
print('last step', L[-1]['n'], dict(collections.Counter(x.get('act') or x.get('check') for x in L)))
for x in L:
    if x['n'] < lo:
        continue
    if x.get('check') in ('DIFF', 'missing'):
        print('READ ' if x.get('tool') == 'Read' else 'PRINT', x['n'], x['path'].replace('/home/claude/ptle-pc/', ''), f"{x.get('bad')}/{x.get('lines')}", x.get('first'))
    elif 'FAIL' in str(x.get('act')) or x.get('act') == 'EDIT-MISSING':
        if not x.get('orig_error'):
            print('EDIT ', x['n'], x['path'].replace('/home/claude/ptle-pc/', ''))
    elif x.get('DIVERGE'):
        c = S[x['n']]['input'].get('command', '')
        if re.search(r"open\([^)]*['\"]w|sed -i|write_text|cat >", c) and re.search(r"src/|dist/|CMakeLists|README|tools/|docs/|tests/", c) \
                and re.search(r"AssertionError|ValueError: substring|FileNotFoundError: [^\n]*(src/|dist/|README|CMake|tools/|docs/)", x['out']):
            print('PATCH', x['n'], x['out'][-150:].replace('\n', ' | '))
