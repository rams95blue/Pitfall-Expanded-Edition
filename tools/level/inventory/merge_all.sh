#!/bin/sh
# Builds a test map into every level of the game with merge_check (the Map Editor's "Build into the
# level"), and says which fail. Needs the levels and their world models extracted:
#   merge_all.sh <merge_check> <dir with <level>.lvl> <dir with <hash>.mdl> <test.map>
# The world model of each level is the one its sub-models draw (tools/level/levelhead.py, the
# EIStaticSubModels' model hash); levels without one are skipped.
set -u
MC=$1; LV=$2; WM=$3; MAP=$4
ROOT=$(dirname "$0")/../../..
TMP=${TMPDIR:-/tmp}/merge_all.$$
mkdir -p "$TMP"
ok=0; bad=0
for f in "$LV"/*.lvl; do
    h=$(python3 -c "
import sys, collections; sys.path.insert(0, '$ROOT/tools/level')
import levelhead
c = collections.Counter(o.f['model'] for o in levelhead.Head(open(sys.argv[1], 'rb').read()).objs if o.cls == 'EIStaticSubModel')
print('%08x' % c.most_common(1)[0][0] if c else '')" "$f")
    [ -z "$h" ] && continue
    [ -f "$WM/$h.mdl" ] || { echo "$(basename "$f"): no model $h.mdl"; continue; }
    r=$("$MC" "$f" "$WM/$h.mdl" "$h" "$MAP" "$TMP/o.lvl" "$TMP/o.mdl" 2>&1 | head -1)
    case "$r" in merge*|parse*) bad=$((bad+1)); echo "$(basename "$f"): $r";; *) ok=$((ok+1));; esac
done
rm -rf "$TMP"
echo "built into $ok levels, $bad failed"
[ "$bad" -eq 0 ]
