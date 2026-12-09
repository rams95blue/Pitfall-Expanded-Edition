#!/bin/bash
# ckwatch.sh : whenever the replay writes a step snapshot that is a multiple of 1000, make it the checkpoint
last=0
while true; do
    n=$(ls /var/tmp/ptlerec/snaps/*.json 2>/dev/null | sed 's#.*/##; s#\.json##' | sort -n | tail -1)
    if [ -n "$n" ] && [ $((n % 1000)) -eq 0 ] && [ "$n" -gt "$last" ] && [ -f /var/tmp/ptlerec/snaps/$n.tar ]; then
        sleep 5; bash /var/tmp/ptlerec/run/checkpoint.sh $n && last=$n
    fi
    if ! pgrep -f "replay.py [0-9]" >/dev/null; then   # the replay ended (or was stopped): checkpoint the last snapshot
        [ -n "$n" ] && [ "$n" -gt "$last" ] && bash /var/tmp/ptlerec/run/checkpoint.sh $n
        exit 0
    fi
    sleep 60
done
