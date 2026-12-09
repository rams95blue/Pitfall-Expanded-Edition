#!/bin/bash
# game-launching steps can't run here; they just hang to the 900 s timeout. Kill the whole step early, like the timeout would.
while pgrep -f "replay.py" >/dev/null; do
  for p in $(pgrep -f "shot\.sh"); do
    e=$(ps -o etimes= -p $p 2>/dev/null | tr -d ' ')
    if [ -n "$e" ] && [ "$e" -gt 3 ]; then
      g=$(ps -o pgid= -p $p | tr -d ' '); echo "$(date +%T) kill step pgid $g" >> /var/tmp/ptlerec/run/shotkill.log
      kill -9 -- -$g 2>/dev/null
    fi
  done
  sleep 1
done
