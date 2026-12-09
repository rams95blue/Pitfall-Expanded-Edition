#!/bin/bash
# resume.sh N: restore the snapshot at N (a multiple of 250) and replay from N+1
N=$1
R=/var/tmp/ptlerec/run
rm -rf /home/claude/ptle-pc && tar xf /var/tmp/ptlerec/snaps/$N.tar -C /home/claude && cp /var/tmp/ptlerec/snaps/$N.json $R/state.json
python3 - "$N" <<'PY'
import json,sys
n=int(sys.argv[1]); p='/var/tmp/ptlerec/run/replay.log.jsonl'
L=[l for l in open(p) if json.loads(l)['n']<=n]; open(p,'w').writelines(L)
PY
cd $R && exec python3 replay.py $((N+1)) 12179 > replay.out 2>&1
