#!/bin/sh
# r2p.sh "<r2 commands>" : run commands against the analysed project (ptle)
r2 -q -e scr.color=0 -e asm.bytes=false -e scr.utf8=false -p ptle -c "$1" 2>/dev/null
