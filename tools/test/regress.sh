#!/bin/bash
# Automatic regression run: loads levels of the game one after the other under Wine (Linux) and reports
# each one's load time, or that it crashed or never finished loading. Uses ptlefix's own hooks: [Debug]
# BootOnce=<level> starts the game straight into it, ptlefix.log says "levels: <name> ... loaded in N s",
# a crash leaves "CRASH" in it. Needs the game folder with dinput8.dll (this build) in it.
#
#   tools/test/regress.sh <Game folder> [level ...]        (no levels: every story level)
#
# Environment: WINEPREFIX (default ~/.wine), DISPLAY (default :99: an Xvfb is started there if none is
# running), TIMEOUT per level in seconds (default 150).
# Output: one line per level, and tools/test/regress-<date>.txt; exit status 1 if any level failed.
set -u
GAME=${1:?usage: regress.sh <Game folder> [level ...]}
shift
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
LEVELS=("$@")
if [ ${#LEVELS[@]} -eq 0 ]; then
    # the story levels, as src/game/levellist.cpp lists them
    mapfile -t LEVELS < <(python3 - "$ROOT/src/game/levellist.cpp" <<'PY'
import re, sys
s = open(sys.argv[1]).read()
m = re.search(r'kKnown\[\]\s*=\s*\{(.*?)\};', s, re.S)
for name in re.findall(r'"([^"]+)"', m.group(1)):
    print(name)
PY
)
fi
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine}
export DISPLAY=${DISPLAY:-:99}
TIMEOUT=${TIMEOUT:-150}
if ! xdpyinfo >/dev/null 2>&1; then
    (setsid Xvfb "$DISPLAY" -screen 0 1600x1000x24 >/dev/null 2>&1 &)
    sleep 2
fi
INI="$GAME/ptlefix.ini"
LOG="$GAME/ptlefix.log"
EXE=$(ls "$GAME"/PITFALL*Expedition.exe | head -1)
OUT="$ROOT/tools/test/regress-$(date +%Y%m%d-%H%M).txt"
fail=0
set_boot() { sed -i "s/^BootOnce=.*$/BootOnce=$1\r/" "$INI"; grep -q '^BootOnce=' "$INI" || printf '[Debug]\r\nBootOnce=%s\r\n' "$1" >> "$INI"; }
for lv in "${LEVELS[@]}"; do
    wineserver -k 2>/dev/null; sleep 1
    : > "$LOG"
    set_boot "$lv"
    (cd "$GAME" && WINEDLLOVERRIDES="dinput8=n,b" WINEDEBUG=-all setsid timeout "$TIMEOUT" wine "$EXE" >/dev/null 2>&1 &)
    result="no load in ${TIMEOUT} s"
    for _ in $(seq "$TIMEOUT"); do
        sleep 1
        if grep -q "CRASH" "$LOG"; then result="CRASH: $(grep -m1 CRASH "$LOG" | cut -c16-)"; break; fi
        line=$(grep -m1 -E "levels: .* loaded in" "$LOG")
        if [ -n "$line" ]; then
            sleep 8  # does it stay up a moment?
            if grep -q "CRASH" "$LOG"; then result="CRASH after loading: $(grep -m1 CRASH "$LOG" | cut -c16-)"
            elif ! pgrep -f "PITFALL" >/dev/null; then result="exited after loading"
            else result="ok, ${line##*loaded in }"; fi
            break
        fi
        pgrep -f "PITFALL" >/dev/null || { result="exited before loading"; break; }
    done
    case "$result" in ok*) ;; *) fail=1 ;; esac
    printf '%-12s %s\n' "$lv" "$result" | tee -a "$OUT"
done
wineserver -k 2>/dev/null
set_boot ""
echo "results: $OUT"
exit $fail
