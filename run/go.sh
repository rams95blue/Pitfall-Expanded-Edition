#!/bin/bash
# go.sh N: resume from snapshot N, with the hung-game-step watcher alongside
(sleep 30; bash /var/tmp/ptlerec/run/shotkill.sh) &
(bash /var/tmp/ptlerec/run/cleanup.sh) &
bash /var/tmp/ptlerec/run/resume.sh $1
tail -3 /var/tmp/ptlerec/run/replay.out
