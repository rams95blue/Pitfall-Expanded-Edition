#!/bin/bash
(sleep 60; bash /var/tmp/ptlerec/run/shotkill.sh) &
(bash /var/tmp/ptlerec/run/cleanup.sh) &
bash /var/tmp/ptlerec/run/fresh.sh
tail -3 /var/tmp/ptlerec/run/replay.out
