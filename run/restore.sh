#!/bin/bash
# restore.sh : after `tar xzf ptle-replay-checkpoint-N.tar.gz -C /var/tmp/ptlerec`, put everything in place.
set -e
R=/var/tmp/ptlerec
rm -rf /home/claude/ptle-pc && mkdir -p /home/claude && cp -a $R/ptle-pc /home/claude/
mkdir -p /root/.local/share/radare2/projects && cp -a $R/radare2-projects/. /root/.local/share/radare2/projects/
EXPORT=$(ls /mnt/user-data/uploads/Pitfall_Lost_Expedition_decomp_*.zip 2>/dev/null | head -1)
[ -n "$EXPORT" ] || { echo "attach the chat export zip (Pitfall_Lost_Expedition_decomp_….zip) first"; exit 1; }
[ -f $R/run/steps_all.json ] || python3 $R/run/extract_steps.py "$EXPORT" $R/run/steps_all.json
# snapshots for resume.sh: the restored state as one
mkdir -p $R/snaps
N=$(python3 -c "import json;print(json.load(open('$R/run/state.json'))['next']-1)")
tar cf $R/snaps/$N.tar -C /home/claude ptle-pc && cp $R/run/state.json $R/snaps/$N.json
echo "restored at step $N; go on with: bash $R/run/resume.sh $N &"
