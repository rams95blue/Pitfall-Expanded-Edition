#!/bin/bash
# fresh.sh : replay the whole chat from step 1 on a clean workspace (everything the steps create is removed first).
# Keeps: the export and uploads, radare2 (732f0be) + r2ghidra (7634774), this replayer, this session's task folder.
R=/var/tmp/ptlerec
SESS=/tmp/claude-0/-home-claude/1b57ec5d-a154-53a2-852e-e98416ee1434
cd /home/claude || exit 1
for f in /home/claude/*; do          # (dotfiles stay: git, npm, ssh config)
    case "$f" in /home/claude/recover) ;; *) rm -rf "$f" ;; esac
done
for f in /tmp/claude-0/* ; do
    case "$f" in /tmp/claude-0/-home-claude|/tmp/claude-0/cache-break-state-*) ;; *) rm -rf "$f" ;; esac
done
rm -rf "$SESS/scratchpad"; mkdir -p "$SESS/scratchpad"
rm -rf /root/.local/share/radare2/projects/*
rm -rf $R/snaps $R/preloss.git && mkdir -p $R/snaps
rm -f $R/run/state.json $R/run/cwd.txt
: > $R/run/replay.log.jsonl
cd $R/run && exec python3 replay.py 1 12179 > replay.out 2>&1
