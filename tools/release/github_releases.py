#!/usr/bin/env python3
"""Publishes the version history on GitHub: one release per v* tag, with that version's CHANGELOG.md section
as its notes (or the tag's commit message when the changelog has no section for it). Releases that already
exist are left alone, so it can be rerun after every new version.

usage: github_releases.py [--dry-run]      (from a clone with the tags; needs the GitHub CLI, `gh auth login`)
    git push origin --tags                 first, so every tag is on GitHub
"""
import os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def git(*a):
    return subprocess.run(['git', '-C', ROOT] + list(a), capture_output=True, text=True, check=True).stdout


def key(v):
    return tuple(int(x) for x in v.split('.'))


def main():
    dry = '--dry-run' in sys.argv
    text = open(os.path.join(ROOT, 'CHANGELOG.md'), encoding='utf-8').read()
    notes = {}
    for sec in re.split(r'^## ', text, flags=re.M)[1:]:
        head, _, body = sec.partition('\n')
        m = re.match(r'(\d+\.\d+(?:\.\d+)?)', head.strip())
        if m:
            v = m.group(1) + ('.0' if m.group(1).count('.') == 1 else '')
            notes[v] = (head.strip(), body.strip())
    tags = sorted((t[1:] for t in git('tag', '--list', 'v*').split() if re.fullmatch(r'v\d+\.\d+\.\d+', t)), key=key)
    have = set()
    if not dry:
        have = set(subprocess.run(['gh', 'release', 'list', '--limit', '1000', '--json', 'tagName', '--jq', '.[].tagName'],
                                  cwd=ROOT, capture_output=True, text=True, check=True).stdout.split())
    for v in tags:
        tag = 'v' + v
        if tag in have:
            continue
        title, body = notes.get(v, (v, ''))
        if not body:
            body = git('log', '-1', '--format=%B', tag).strip()
            body = '\n'.join(l for l in body.split('\n') if not l.startswith(('Co-Authored-By:', 'Claude-Session:'))).strip()
        title = 'Expanded Edition ' + title if key(v) >= (0, 12, 0) else 'ptlefix ' + title
        if dry:
            print(tag, '|', title, '|', len(body), 'chars')
            continue
        with tempfile.NamedTemporaryFile('w', suffix='.md', delete=False, encoding='utf-8') as f:
            f.write(body + '\n')
        args = ['gh', 'release', 'create', tag, '--verify-tag', '--title', title, '--notes-file', f.name,
                '--latest' if v == tags[-1] else '--latest=false']
        subprocess.run(args, cwd=ROOT, check=True)
        os.remove(f.name)
        print('released', tag)


if __name__ == '__main__':
    main()
