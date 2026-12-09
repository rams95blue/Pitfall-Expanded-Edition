#!/usr/bin/env python3
"""Replay every file-changing tool step of the ptlefix chat, in order, to rebuild /home/claude/ptle-pc.

steps_all.json: all tool steps of all branches, ordered (message time, block order).
Write/Edit are applied directly; Bash commands are re-run with builds, the game, wine, the network
installs and waits stubbed out. Read steps are used as checkpoints: the file's lines at that moment
are compared with what the original Read returned.

usage: replay.py [from_step] [to_step]      (state: cwd in state.json; the tree itself is the state)
"""
import shutil, json, os, re, subprocess, sys, time

HERE = '/var/tmp/ptlerec/run'
ORIG_HASHES = json.load(open(f'{HERE}/extra/orig_hashes.json'))
STEPS = json.load(open(f'{HERE}/steps_all.json'))
STATE = f'{HERE}/state.json'
LOG = open(f'{HERE}/replay.log.jsonl', 'a')
STUBS = f'{HERE}/stubs'
PROJ = '/home/claude/ptle-pc'

# steps of the 7 October restore (unzip of the 0.8.0 source zip, re-running saved step files): their effect is
# already in the tree, since the lost branch's own steps are replayed in place
SKIP = {51, 52, 1635}
SKIP_CWD = {}
# the 7 October container loss: step 1537 unzipped ptle-pc-src-0.8.0.zip (git archive of the 0.8.0 commit) into a new
# container, 1538 cut the lost branch's file-changing steps into scratchpad/replay/ and 1547-1557 re-ran some of them
# (runreplay.py) before committing them again on the restored tree. The pre-loss repository is kept aside.
PRELOSS = '/var/tmp/ptlerec/preloss.git'
FIX = f'{HERE}/extra/fix'
IMG = '/home/claude/ptle-pc/tools/manual/img'
IMG_1028 = ['banner.png', 'launcher.jpg', 'f1menu.jpg', 'installer_tab.jpg', 'setup.jpg', 'debugbox.jpg',
            'maps_game.jpg', 'maps_launcher.jpg', 'prototype_m01.jpg', 'debugbox_view.jpg']
# manual images made from game screenshots (the shipped 0.63.1 copies), put where the step made them, before it runs
PRE_IMG = {8070: IMG_1028, 8852: ['levels_studio.jpg'], 9138: ['levels_studio.jpg'], 9530: ['mapeditor.jpg'],
           9691: ['mapeditor_level.jpg']}
# build outputs (builds are stubbed): small files that name every version, so `strings x | grep 0.23.1` and
# package.py's version check pass as they did
PLACEHOLDERS = ['dinput8.dll', 'PTLE Launcher.exe', 'PTLE Map Editor.exe', 'PTLE Setup.exe', 'harry_info.dll',
                'overlay_host.exe']

STUB_CMDS = ('make cmake ninja wine wine64 wineserver wineboot winecfg winetricks xdotool import Xvfb xvfb-run sleep '
             'kill pkill killall r2pm java apt-get apt dpkg ffmpeg ffprobe uvx npx '
             'mmdc gdb ldconfig strace ltrace Xephyr x11vnc scrot xwd i686-w64-mingw32-g++ i686-w64-mingw32-gcc '
             'i686-w64-mingw32-windres i686-w64-mingw32-strip x86_64-w64-mingw32-g++ x86_64-w64-mingw32-gcc '
             'i686-w64-mingw32-g++-posix i686-w64-mingw32-gcc-posix pgrep').split()

def setup():
    import shutil
    shutil.rmtree(STUBS, ignore_errors=True)
    os.makedirs(STUBS, exist_ok=True)
    for c in STUB_CMDS + ['setsid']:
        p = f'{STUBS}/{c}'
        rc = 1 if c in ('pgrep',) else 0
        open(p, 'w').write(f'#!/bin/sh\nexit {rc}\n')
        os.chmod(p, 0o755)
    # builds: the original's make printed its targets, and `make | grep -E "error|Built target ptlefix$" && git commit`
    # chains went on to the commit
    built = ''.join(f'[100%%] Built target {t}\\n' for t in ('harry_info', 'ptle_setup', 'ptle_mapeditor', 'ptlefix_launcher', 'ptlefix'))
    for c in ('make', 'ninja'):
        open(f'{STUBS}/{c}', 'w').write(f'#!/bin/sh\nprintf "{built}"\nexit 0\n')
    open(f'{STUBS}/cmake', 'w').write(f'#!/bin/sh\ncase " $* " in *" --build "*) printf "{built}";; esac\nexit 0\n')
    # nohup: analysis jobs (python, r2) run; anything driving the game does not
    open(f'{STUBS}/nohup', 'w').write('#!/bin/sh\ncase "$*" in *toplay*|*tour*|*tomap*|*togym*|*tomenu*|*wine*|*Xvfb*|*.sh*) exit 0;; esac\nexec "$@"\n')
    os.chmod(f'{STUBS}/nohup', 0o755)
    # commands that only failed here because the game, its logs or the builds are missing: when the original
    # step went through, they go through too, so `cp x y && python3 - <<EOF ...` chains still reach the edit
    for c in ('cp', 'ls', 'wc', 'du', 'stat', 'file', 'cmp', 'md5sum', 'sha256sum', 'mkdir', 'sed'):
        real = shutil.which(c, path='/usr/local/bin:/usr/bin:/bin')
        if real:
            open(f'{STUBS}/{c}', 'w').write(f'#!/bin/sh\n"{real}" "$@"\nrc=$?\n[ "$ORIG_OK" = 1 ] && exit 0\nexit $rc\n')
            os.chmod(f'{STUBS}/{c}', 0o755)
    # uploads of the old sessions -> today's attachment copies (same names)
    att = '/mnt/user-data/attachments/1b57ec5d-a154-53a2-852e-e98416ee1434'
    for sess in ('d08b52a5-764c-5685-a62f-936c85ca2bfa', '1b57ec5d-a154-53a2-852e-e98416ee1434'):
        d = f'/root/.claude/uploads/{sess}'
        os.makedirs(d, exist_ok=True)
        for f in os.listdir(att):
            if not os.path.exists(f'{d}/{f}'):
                os.symlink(f'{att}/{f}', f'{d}/{f}')

NOT_RUN = re.compile(r"is temporarily unavailable|doesn't want to proceed with this tool use|classifier gave no verdict|"
                     r"Permission for this command was denied|tool use was rejected")

def log(**kw):
    LOG.write(json.dumps(kw) + '\n')
    LOG.flush()

GAME_ONLY = re.compile(r'boot\.sh|shot\.sh|xdotool|DISPLAY=|ptlefix_cmd\.txt|import -window|toplay\.sh|wineserver|\bwine\b')
MODIFIES = re.compile(r"sed -i|open\([^)]*['\"][wa]b?['\"]|write_text|write_bytes|cat\s*>|\btee\b|\bcp\b|\bmv\b|\brm\b|\bgit\b|"
                      r"shaders/build\.sh|unzip|\btar\b|\bpatch\b|mkdir|\.write\(|>\s*[\w./$\"-]|python3?\s+[\w./-]+\.py|\bln\b|\btouch\b|chmod|\bperl\b")
WAITS = re.compile(r'\buntil\b|\bwhile\b[^\n]*\bsleep\b')

def classify(cmd):
    if GAME_ONLY.search(cmd) and not MODIFIES.search(re.sub(GAME_ONLY, '', cmd)):
        return 'skip-game'
    if not MODIFIES.search(cmd):
        return 'skip-readonly'
    return 'run'

REL = re.compile(r"(?<![\w/.$-])((?:src|tools|docs|dist|third_party|sdk|symbols|tests)/[\w./-]+|CMakeLists\.txt|README\.md|CHANGELOG\.md)")

def fix_cwd(cmd, cwd):
    # when a chain broke here but not in the original, the shell stays somewhere else: a command that names
    # project files by relative path, none of them there but some in the project, ran in the project
    if cwd == PROJ or re.match(r'\s*cd\s', cmd):
        return cwd
    # a git command (no cd first) outside any work tree: the original's shell was back in the project
    # (a failed step that had cd'd away gets its cwd reset without the notice; steps 1590 and 8284 committed)
    if re.match(r'\s*git (?!clone|init|config)', cmd) and subprocess.run(
            ['git', '-C', cwd, 'rev-parse', '--is-inside-work-tree'], capture_output=True).returncode != 0:
        return PROJ
    refs = set(REL.findall(cmd))
    if not refs:
        return cwd
    here = any(os.path.exists(os.path.join(cwd, r)) for r in refs)
    there = any(os.path.exists(os.path.join(PROJ, r)) for r in refs)
    return PROJ if (there and not here) else cwd

def run_bash(s, cwd, short=False):
    cmd = s['input'].get('command', '')
    cwd = fix_cwd(cmd, cwd)
    # the build folder existed then (builds are stubbed here): without it, `cd build && make; cd ..` chains end
    # somewhere else and the next steps run in the wrong place
    if os.path.isdir(PROJ):
        os.makedirs(f'{PROJ}/build', exist_ok=True)
        for f in PLACEHOLDERS:
            if not os.path.exists(f'{PROJ}/build/{f}'):
                shutil.copy(f'{HERE}/extra/placeholder.bin', f'{PROJ}/build/{f}')
    for f in PRE_IMG.get(s['n'], []):
        os.makedirs(IMG, exist_ok=True)
        shutil.copy(f'{FIX}/manual_img/{f}', f'{IMG}/{f}')
    cmd = re.sub(r'python3 runreplay\.py', 'python3 /var/tmp/ptlerec/run/rr.py', cmd)
    if s['n'] == 821:
        # the subagent of step 739 wrote tools/arc/quickdata.py (12978 bytes, never touched again): the shipped copy
        os.makedirs('/home/claude/ptle-pc/tools/arc', exist_ok=True)
        os.makedirs('/home/claude/ptle-pc/docs/research', exist_ok=True)
        if not os.path.exists('/home/claude/ptle-pc/tools/arc/quickdata.py'):
            shutil.copy(f'{HERE}/extra/tools/arc/quickdata.py', '/home/claude/ptle-pc/tools/arc/quickdata.py')
    if s['n'] == 3775:
        # step 3774 read the class registry out of the running game: the same table, rebuilt from the exe
        os.makedirs('/tmp/claude-0/s/m', exist_ok=True)
        shutil.copy(f'{HERE}/extra/classreg.json', '/tmp/claude-0/s/m/classreg.json')
    if s['n'] == 5418:
        # (pip fetches the newest sdist: the original got 0.25.0, whose zstd amalgamation went into third_party/zstd)
        cmd = cmd.replace('--no-deps zstandard', '--no-deps zstandard==0.25.0')
    if s['n'] == 5679:
        # the build timed out (2 min) and killed the step before its commit: 5682 committed 0.25.3
        cmd = cmd[:cmd.index('; git add -A')]
    if s['n'] == 9201:
        # the user stopped this one during the build: its 0.38.2 commit never happened (9224 made it)
        cmd = cmd[:cmd.index('; cd build && cmake ..')]
    if s['n'] == 54:
        cmd = cmd.replace('nohup bash -c', 'bash -c').replace('> r2_aaa.log 2>&1 &', '> r2_aaa.log 2>&1')
    # the original shell killed itself here (pkill -f matching its own command line): only what came before ran
    if (s.get('result') or '').lstrip().startswith('Exit code 144'):
        k = re.search(r'\bp?kill\b', cmd)
        if k:
            cmd = cmd[:k.start()] + '\ntrue'
    # the original's commit hashes (from its git log outputs) name commits that have other hashes here: the
    # commit with the same subject stands in (step 9037 rebuilt the AO shader from `git show 5c8d008:...`)
    if re.search(r'\b[0-9a-f]{7}\b', cmd) and os.path.isdir(f'{PROJ}/.git'):
        def _sub(m):
            subj = ORIG_HASHES.get(m.group(0)[:7])
            if not subj:
                return m.group(0)
            lg = subprocess.run(['git', '-C', PROJ, 'log', '--all', '--format=%h %s'], capture_output=True, text=True).stdout
            for l in lg.split('\n'):
                if l[8:].startswith(subj):
                    return l[:7]
            return m.group(0)
        cmd = re.sub(r'\b[0-9a-f]{7}\b', _sub, cmd)
    # the shader compiler really runs (mingw + Wine + Microsoft's d3dcompiler): its output headers are tracked.
    # Wine only starts with a clean environment here.
    cmd = re.sub(r'(?:\bsh )?tools/shaders/build\.sh(?= /home/claude/tools-src)',
                 'env -i HOME=/root PATH=/usr/local/bin:/usr/bin:/bin WINEPREFIX=/var/tmp/ptlerec/shpfx WINEDEBUG=-all '
                 'sh tools/shaders/build.sh', cmd)
    script = f'{HERE}/cur.sh'
    open(script, 'w').write('trap \'pwd > %s/cwd.txt\' EXIT\nkill() { :; }\ncd %s 2>/dev/null || cd /home/claude\n%s\n' % (HERE, shq(cwd), cmd))
    env = dict(os.environ)
    env['PATH'] = STUBS + ':' + env['PATH']
    env['GIT_AUTHOR_DATE'] = env['GIT_COMMITTER_DATE'] = s['t']
    env['HOME'] = '/root'
    env['GIT_CONFIG_GLOBAL'] = f'{HERE}/extra/gitconfig'
    env['RL_invariant'] = '1'
    env['TERM'] = 'dumb'
    r0 = (s.get('result') or '').lstrip()
    env['ORIG_OK'] = '0' if (s.get('error') or r0.startswith('Exit code')) else '1'
    t = 5 if short else 7200 if re.search(r'\baaa\b', cmd) else 15 if WAITS.search(cmd) else 900
    import signal, tempfile
    with tempfile.TemporaryFile() as fo:
        p = subprocess.Popen(['bash', script], stdout=fo, stderr=subprocess.STDOUT, env=env, start_new_session=True)
        try:
            rc = p.wait(timeout=t)
            tag = ''
        except subprocess.TimeoutExpired:
            os.killpg(p.pid, signal.SIGKILL)
            p.wait()
            rc, tag = -9, '\n[TIMEOUT]'
        fo.seek(0)
        out = fo.read()[-60000:].decode('utf-8', 'replace') + tag
    if s['n'] == 6524:
        # the step stripped the DXVK 3.1.1 build (done in the background, not replayed): the shipped d3d9.dll (10-24)
        os.makedirs(f'{PROJ}/third_party/dxvk', exist_ok=True)
        shutil.copy(f'{FIX}/dxvk_d3d9.dll', f'{PROJ}/third_party/dxvk/d3d9.dll')
    if s['n'] == 9786:
        # the step copied the game's mods/maps/u07.map (a map saved in the editor) to the examples: the shipped copy
        shutil.copy(f'{FIX}/pond.map', f'{PROJ}/tools/mapc/examples/pond.map')
    new = open(f'{HERE}/cwd.txt').read().strip() if os.path.exists(f'{HERE}/cwd.txt') else cwd
    m = re.search(r'Shell cwd was reset to (\S+)', s.get('result') or '')
    if m:
        new = m.group(1)
    return out, rc, new

def restore_080():
    # the pre-loss repository goes aside; the tree becomes the 0.8.0 commit's archive, with no .git and no build
    lg = subprocess.run(['git', '-C', PROJ, 'log', '--format=%H %s'], capture_output=True, text=True).stdout.split('\n')
    h = next(l.split()[0] for l in lg if l.endswith(' ptlefix 0.8.0'))
    shutil.rmtree(PRELOSS, ignore_errors=True)
    shutil.copytree(f'{PROJ}/.git', PRELOSS, symlinks=True)
    data = subprocess.run(['git', '-C', PROJ, 'archive', '--format=tar', h], capture_output=True).stdout
    shutil.rmtree(PROJ)
    os.makedirs(PROJ)
    subprocess.run(['tar', 'xf', '-', '-C', PROJ], input=data, check=True)
    os.makedirs('/home/claude/out', exist_ok=True)

def make_replay_files():
    # step 1538: the lost branch's Bash/Write/Edit steps (its tool uses after the 0.8.0 upload), numbered from 001
    d = '/tmp/claude-0/-home-claude/1b57ec5d-a154-53a2-852e-e98416ee1434/scratchpad/replay'
    os.makedirs(d, exist_ok=True)
    lost = [x for x in STEPS if x['msg'] == '01a115fb-fec2-711f-b787-2955a7b091d4' and x['tool'] in ('Bash', 'Write', 'Edit')]
    idx = open(f'{d}/index.txt', 'w')
    for k, x in enumerate(lost, 1):
        fn = f'{d}/{k:03d}_{x["tool"]}.txt'
        open(fn, 'w').write(x['input']['command'] if x['tool'] == 'Bash' else json.dumps(x['input'], indent=1))
        r = x.get('result') or ''
        open(fn + '.out', 'w').write(r)
        idx.write(f"{k:03d} {x['n']} {x['tool']} {(x['input'].get('file_path') or x['input'].get('command', ''))[:150]!r} -> {r[:100]!r}\n")
    return len(lost)

def shq(p):
    return "'" + p.replace("'", "'\\''") + "'"

ERR = re.compile(r'Traceback|AssertionError|Error:|No such file|can\'t read|cannot stat|fatal:')

def check_read(s):
    p = s['input'].get('file_path', '')
    res = s.get('result') or ''
    if not p.startswith(PROJ) or not res or s.get('error'):
        return
    lines = re.findall(r'^\s*(\d+)\t(.*)$', res, re.M)
    if not lines:
        return
    try:
        cur = open(p, encoding='utf-8', errors='replace').read().split('\n')
    except FileNotFoundError:
        log(n=s['n'], tool='Read', check='missing', path=p)
        return
    bad = 0
    first = None
    for num, text in lines:
        i = int(num) - 1
        mine = cur[i] if i < len(cur) else None
        if mine is None or mine.rstrip('\r') != text.rstrip('\r'):
            if len(text) > 1990 or (mine is not None and mine.startswith(text[:200]) and len(text) >= 1990):
                continue  # (long lines were cut in the original)
            bad += 1
            first = first or (int(num), text[:120], (mine or '<none>')[:120])
    log(n=s['n'], tool='Read', check='ok' if not bad else 'DIFF', path=p, lines=len(lines), bad=bad, first=first)

def main():
    setup()
    st = json.load(open(STATE)) if os.path.exists(STATE) else {'next': 1, 'cwd': '/home/claude'}
    a = int(sys.argv[1]) if len(sys.argv) > 1 else st['next']
    b = int(sys.argv[2]) if len(sys.argv) > 2 else len(STEPS)
    cwd = st['cwd']
    t0 = time.time()
    for s in STEPS[a - 1:b]:
        n, tool, inp = s['n'], s['tool'], s['input']
        if tool in ('Write', 'Edit', 'MultiEdit') and '<tool_use_error>' in (s.get('result') or ''):
            log(n=n, tool=tool, act='skip-tool-error')  # (the edit was refused then: ambiguous or not found)
        elif NOT_RUN.search((s.get('result') or '')[:400]) and tool in ('Bash', 'Write', 'Edit', 'MultiEdit') and not (
                tool == 'Bash' and "doesn't want to proceed" in (s.get('result') or '')[:400]):
            # (a Bash "doesn't want to proceed" is the user stopping a running command: it ran up to then)
            log(n=n, tool=tool, act='skip-not-run')  # (the harness refused it: it never ran)
        elif n == 1537:
            restore_080()
            cwd = PROJ
            log(n=n, tool=tool, act='restore-0.8.0')
        elif n == 1538:
            k = make_replay_files()
            log(n=n, tool=tool, act='replay-files', count=k)
        elif n in SKIP:
            m = re.search(r'Shell cwd was reset to (\S+)', s.get('result') or '')
            cds = re.findall(r'(?:^|[;&|(\n]\s*)cd\s+(/[^\s;&|)]+)', inp.get('command', ''))
            cwd = SKIP_CWD.get(n) or (m.group(1) if m else (cds[-1] if cds else cwd))
            log(n=n, tool=tool, act='skip-restore')
        elif tool == 'Write' and 'file_path' in inp:
            os.makedirs(os.path.dirname(inp['file_path']) or '.', exist_ok=True)
            open(inp['file_path'], 'w', encoding='utf-8', newline='').write(inp.get('content', ''))
            log(n=n, tool=tool, act='write', path=inp['file_path'])
        elif tool in ('Edit', 'MultiEdit') and 'file_path' in inp:
            p = inp['file_path']
            edits = inp.get('edits') or [inp]
            try:
                txt = open(p, encoding='utf-8', newline='').read()
                ok = True
                for e in edits:
                    old, new = e.get('old_string', ''), e.get('new_string', '')
                    if old not in txt:
                        ok = False
                        break
                    txt = txt.replace(old, new) if e.get('replace_all') else txt.replace(old, new, 1)
                if ok:
                    open(p, 'w', encoding='utf-8', newline='').write(txt)
                log(n=n, tool=tool, act='edit' if ok else 'EDIT-FAIL', path=p, orig_error=s.get('error'))
            except FileNotFoundError:
                log(n=n, tool=tool, act='EDIT-MISSING', path=p, orig_error=s.get('error'))
        elif tool == 'Read':
            check_read(s)
        elif tool == 'Bash':
            cmd = inp.get('command', '')
            kind = classify(cmd)
            if False:
                # cwd still follows the original
                m = re.search(r'Shell cwd was reset to (\S+)', s.get('result') or '')
                cd = re.match(r'\s*cd\s+([^\s;&|]+)\s*(&&|;|$)', cmd)
                if m:
                    cwd = m.group(1)
                elif cd and cd.group(1).startswith('/'):
                    cwd = cd.group(1)
                log(n=n, tool=tool, act=kind)
            else:
                out, rc, cwd = run_bash(s, cwd, short=(kind == 'skip-game'))
                orig = s.get('result') or ''
                diverge = bool(re.search(r'Traceback|AssertionError', out)) and not re.search(r'Traceback|AssertionError', orig)
                pm = re.fullmatch(r"\s*(?:cd /home/claude/ptle-pc\s*(?:&&|;)\s*)?(?:sed -n '?(\d+),(\d+)p'?|cat) ([\w./-]+)\s*", cmd)
                orig = s.get('result') or ''
                if pm and kind != 'run' and orig and not s.get('error') and 'Exit code' not in orig[:20] and len(orig) < 30000:
                    a_ = out.strip().split('\n')   # tool results were stored trimmed: a blank first line is gone
                    b_ = orig.strip().split('\n')
                    bad = [i for i in range(min(len(a_), len(b_))) if a_[i].rstrip() != b_[i].rstrip()]
                    if bad or len(a_) != len(b_):
                        i = bad[0] if bad else min(len(a_), len(b_))
                        log(n=n, tool='Print', check='DIFF', path=pm.group(3), bad=len(bad), lines=len(b_),
                            first=(i, (b_[i] if i < len(b_) else '<end>')[:120], (a_[i] if i < len(a_) else '<end>')[:120]))
                    else:
                        log(n=n, tool='Print', check='ok', path=pm.group(3))
                log(n=n, tool=tool, act='run' if kind == 'run' else kind + '-ran', rc=rc, cwd=cwd, DIVERGE=diverge or None,
                    out=out[-4000:] if re.search(r'git (status|commit|diff|show|log|add)', cmd) else out[-600:] if (diverge or rc not in (0,)) else out[-150:], orig=orig[-300:] if diverge else None)
        else:
            log(n=n, tool=tool, act='ignore')
        if n % 50 == 0:
            json.dump({'next': n + 1, 'cwd': cwd}, open(STATE, 'w'))
        if n % 250 == 0:
            os.makedirs('/var/tmp/ptlerec/snaps', exist_ok=True)
            subprocess.run(['tar', 'cf', f'/var/tmp/ptlerec/snaps/{n}.tar', '-C', '/home/claude', 'ptle-pc'])
            json.dump({'next': n + 1, 'cwd': cwd}, open(f'/var/tmp/ptlerec/snaps/{n}.json', 'w'))
            print(n, f'{time.time() - t0:.0f}s', flush=True)
    json.dump({'next': b + 1, 'cwd': cwd}, open(STATE, 'w'))
    print('done', b, f'{time.time() - t0:.0f}s')

if __name__ == '__main__':
    main()
