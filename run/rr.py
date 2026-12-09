#!/usr/bin/env python3
"""Stands in for the original's scratchpad/runreplay.py (steps 1547-1557): after the 7 October container loss the
original re-ran the lost branch's file-changing steps (replay/NNN_*.txt, made by step 1538) on the restored 0.8.0
tree. Same edits as runreplay.py, plus what replay.py does to any Bash step: the shader compiler rewrite, ORIG_OK
(from the inner step's own original result) and the pkill cut.

usage (from the scratchpad, as the original): python3 rr.py 005 010 ...
"""
import json, os, re, subprocess, sys

R = 'replay/'
NEWS = 'https://claude.ai/code/session_01Ns86sjRgN3AMTF77GYKr9F'
for n in sys.argv[1:]:
    fs = [f for f in os.listdir(R) if f.startswith(n + '_') and not f.endswith('.out')]
    f = fs[0]
    src = open(R + f).read()
    orig = open(R + f + '.out').read() if os.path.exists(R + f + '.out') else ''
    if f.endswith('Write.txt'):
        d = json.loads(src); p = d['file_path']
        os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'w').write(d['content'])
        print(n, 'WRITE', p); continue
    if f.endswith('Edit.txt'):
        d = json.loads(src); p = d['file_path']; s = open(p).read()
        assert d['old_string'] in s, (n, 'edit anchor missing')
        s = s.replace(d['old_string'], d['new_string'], 1 if not d.get('replace_all') else -1)
        open(p, 'w').write(s); print(n, 'EDIT', p); continue
    cmd = src
    cmd = cmd.replace('https://claude.ai/code/session_01TWdKgp2K1BqZ6hHg6em4Yk', NEWS)
    if n == '024': cmd = cmd.split(';', 1)[1]
    if n == '053': cmd = cmd[cmd.index('cd /home/claude/ptle-pc'):]
    if n == '082': cmd = cmd[:cmd.index('; cd /home/claude/game/Game')]
    cmd = cmd.replace('cmake --build build', 'cmake --build build -j8')
    if orig.lstrip().startswith('Exit code 144'):
        k = re.search(r'\bp?kill\b', cmd)
        if k: cmd = cmd[:k.start()] + '\ntrue'
    cmd = re.sub(r'(?:\bsh )?tools/shaders/build\.sh(?= /home/claude/tools-src)',
                 'env -i HOME=/root PATH=/usr/local/bin:/usr/bin:/bin WINEPREFIX=/var/tmp/ptlerec/shpfx WINEDEBUG=-all '
                 'sh tools/shaders/build.sh', cmd)
    # (a WINEPREFIX=... prefix on the build script: the rewrite above sets its own)
    cmd = re.sub(r'WINEPREFIX=\S+ (env -i )', r'\1', cmd)
    env = dict(os.environ, WINEDEBUG='-all', DISPLAY=':99')
    env['ORIG_OK'] = '0' if orig.lstrip().startswith('Exit code') else '1'
    r = subprocess.run(['bash', '-c', 'kill() { :; }; set -o pipefail 2>/dev/null; ' + cmd], cwd='/home/claude/ptle-pc',
                       capture_output=True, text=True, env=env)
    out = (r.stdout + r.stderr)
    tb = [l for l in out.splitlines() if 'Error' in l or 'error' in l or 'assert' in l.lower()]
    print(n, 'rc', r.returncode, ' | '.join(tb)[:800], '...', out[-250:].replace(chr(10), ' | '))
