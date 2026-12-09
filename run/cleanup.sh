#!/bin/bash
# cleanup.sh: while the replay runs, remove big working folders once no later step uses them
# (folder -> last step that touches it, from the export)
declare -A LAST=( [/home/claude/cds]=780 [/home/claude/wii]=812 [/home/claude/builds]=1330 [/tmp/claude-0/wii]=8035 )
sleep 60
while pgrep -f "replay.py [0-9]" >/dev/null; do
  n=$(tail -n1 /var/tmp/ptlerec/run/replay.log.jsonl 2>/dev/null | grep -o '^{"n": [0-9]*' | grep -o '[0-9]*$')
  if [ -n "$n" ]; then
    for d in "${!LAST[@]}"; do
      if [ "$n" -gt "${LAST[$d]}" ] && [ -e "$d" ]; then rm -rf "$d"; echo "$(date +%T) step $n: removed $d" >> /var/tmp/ptlerec/run/cleanup.log; fi
    done
  fi
  sleep 30
done
