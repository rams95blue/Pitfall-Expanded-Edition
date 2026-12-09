#!/bin/bash
# checkpoint.sh N : bundle the step-N snapshot (tree + its state), the radare2 projects and the replayer into
# /mnt/user-data/outputs/ptle-replay-checkpoint-N.tar.gz (the newest only), so the replay can go on from N in
# another workspace or session. See RESUME.md inside.
set -e
N=$1
R=/var/tmp/ptlerec
T=$(mktemp -d /var/tmp/ptlerec/ckpt.XXXX)
mkdir -p $T/run $T/radare2-projects
tar xf $R/snaps/$N.tar -C $T                       # ptle-pc/ as it was after step N
cp $R/snaps/$N.json $T/run/state.json
for f in replay.py resume.sh problems.py extract_steps.py checkpoint.sh restore.sh RESUME.md compare_release.py; do
    [ -f $R/run/$f ] && cp $R/run/$f $T/run/
done
python3 - "$N" "$R/run/replay.log.jsonl" "$T/run/replay.log.jsonl" <<'PY'
import json, sys
n = int(sys.argv[1])
out = open(sys.argv[3], 'w')
for l in open(sys.argv[2]):
    try:
        if json.loads(l)['n'] <= n:
            out.write(l)
    except Exception:
        pass
PY
cp -r /root/.local/share/radare2/projects/. $T/radare2-projects/ 2>/dev/null || true
cp $R/run/RESUME.md $T/
cp -r $R/run/extra $T/run/ 2>/dev/null || true
OUT=/mnt/user-data/outputs/ptle-replay-checkpoint-$N.tar.gz
tar czf $OUT.tmp -C $T . && mv $OUT.tmp $OUT
cp $OUT $R/ 2>/dev/null || true
# keep the newest checkpoint only (outputs and /var/tmp)
for f in /mnt/user-data/outputs/ptle-replay-checkpoint-*.tar.gz $R/ptle-replay-checkpoint-*.tar.gz; do
    [ "$f" != "$OUT" ] && [ "$f" != "$R/ptle-replay-checkpoint-$N.tar.gz" ] && rm -f "$f"
done
rm -rf $T
echo "checkpoint $N: $(du -h $OUT | cut -f1) $OUT"
