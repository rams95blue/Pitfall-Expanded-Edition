#!/usr/bin/env python3
"""Package a player release: Pitfall-Expanded-Edition-<version>.zip, with the source inside it.

usage: package.py <build dir> <out dir> [--final]

The zip holds what goes into the Game folder:
    dinput8.dll, PTLE Launcher.exe, PTLE Map Editor.exe, PTLE Setup.exe, Expanded Edition Manual.pdf, ptlefix.ini (dist/, CRLF),
    dxvk/d3d9.dll + LICENSE.txt (third_party/dxvk: DXVK for [Display] Renderer=1),
    mods/plugins-examples/harry_info.dll, tools/{arc,level,mapc,media,manual} (the Python modding tools),
    source/ptle-pc-src-<version>.zip (git HEAD: the whole source of this release, always)
--final  ships DebugFeatures=0 (cheats and developer tools locked; build with -DPTLE_FINAL=ON too)
The source zip is also written next to the release zip. Uncommitted changes are not in it: commit first
(a dirty tree is refused, so a release never ships without the source it was built from).
"""
import os, re, subprocess, sys, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def version():
    m = re.search(r'project\(ptlefix VERSION ([0-9.]+)', open(os.path.join(ROOT, 'CMakeLists.txt')).read())
    return m.group(1)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if len(args) != 2:
        sys.exit(__doc__)
    build, out = args
    final = '--final' in sys.argv
    ver = version()
    # every program must have been built at this version (0.55.0 shipped a DLL built before the bump)
    for exe in ('dinput8.dll', 'PTLE Launcher.exe', 'PTLE Map Editor.exe', 'PTLE Setup.exe'):
        data = open(os.path.join(build, exe), 'rb').read()
        if ver.encode() not in data and ver.encode('utf-16-le') not in data:
            sys.exit('%s was not built at version %s: rebuild everything (cmake .. && make)' % (exe, ver))
    dirty = subprocess.run(['git', '-C', ROOT, 'status', '--porcelain', '--untracked-files=no'],
                           capture_output=True, text=True, check=True).stdout.strip()
    if dirty:
        sys.exit('uncommitted changes: commit them first, the source zip is made from git HEAD\n' + dirty)
    os.makedirs(out, exist_ok=True)
    spath = os.path.join(out, 'ptle-pc-src-%s.zip' % ver)
    subprocess.check_call(['git', '-C', ROOT, 'archive', '--prefix=ptle-pc/', '-o', os.path.abspath(spath), 'HEAD'])
    zpath = os.path.join(out, 'Pitfall-Expanded-Edition-%s.zip' % ver)
    ini = open(os.path.join(ROOT, 'dist', 'ptlefix.ini'), 'rb').read()
    if b'\r\n' not in ini:
        sys.exit('dist/ptlefix.ini must be CRLF')
    if final:
        ini, n = re.subn(rb'(?m)^DebugFeatures=1\r$', b'DebugFeatures=0\r', ini)
        if n != 1:
            sys.exit('DebugFeatures=1 not found in dist/ptlefix.ini')
    with zipfile.ZipFile(zpath, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('ptlefix.ini', ini)
        z.write(os.path.join(build, 'dinput8.dll'), 'dinput8.dll')
        z.write(os.path.join(build, 'PTLE Launcher.exe'), 'PTLE Launcher.exe')
        z.write(os.path.join(build, 'PTLE Map Editor.exe'), 'PTLE Map Editor.exe')
        z.write(os.path.join(build, 'PTLE Setup.exe'), 'PTLE Setup.exe')  # the installer builder's template (launcher > Installer)
        manual = os.path.join(ROOT, 'dist', 'Expanded Edition Manual.pdf')
        if not os.path.exists(manual):
            sys.exit('dist/Expanded Edition Manual.pdf missing (tools/manual/make_manual.py)')
        z.write(manual, 'Expanded Edition Manual.pdf')
        z.write(os.path.join(build, 'harry_info.dll'), 'mods/plugins-examples/harry_info.dll')
        dxvk = os.path.join(ROOT, 'third_party', 'dxvk')
        if not os.path.exists(os.path.join(dxvk, 'd3d9.dll')):
            sys.exit('third_party/dxvk/d3d9.dll missing (tools/release/build_dxvk.sh)')
        z.write(os.path.join(dxvk, 'd3d9.dll'), 'dxvk/d3d9.dll')
        z.write(os.path.join(dxvk, 'LICENSE'), 'dxvk/LICENSE.txt')
        for sub in ('arc', 'level', 'mapc', 'media', 'manual'):
            base = os.path.join(ROOT, 'tools', sub)
            for dp, dn, fn in os.walk(base):
                dn[:] = [d for d in dn if d != '__pycache__']
                for f in sorted(fn):
                    if f.endswith('.pyc'):
                        continue
                    p = os.path.join(dp, f)
                    z.write(p, os.path.relpath(p, ROOT).replace(os.sep, '/'))
        z.write(spath, 'source/ptle-pc-src-%s.zip' % ver, compress_type=zipfile.ZIP_STORED)
    print(zpath, '(final: cheats locked)' if final else '(development: cheats unlocked)', '+ source')
    print(spath)


if __name__ == '__main__':
    main()
