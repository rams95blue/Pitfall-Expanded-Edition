#!/bin/bash
# finalize.sh: after the replay. Joins the pre-loss history (0.1 .. 0.8.0, kept aside at the 7 October restore) under
# the restored root, and puts back the files the replay could not remake (network, game screenshots, Pillow builds)
# in every commit that has them. Dates, authors and messages stay as they are.
set -e
R=/home/claude/ptle-pc
F=/var/tmp/ptlerec/run/extra/fix
cd $R
export GIT_CONFIG_GLOBAL=/var/tmp/ptlerec/run/extra/gitconfig
git fetch -q /var/tmp/ptlerec/preloss.git main:refs/preloss/master
ROOT=$(git rev-list --max-parents=0 master)
P=$(git log refs/preloss/master --format='%H %s' | awk '$2=="ptlefix" && $3=="0.8.0" && NF==3 {print $1; exit}')
echo "root $ROOT -> parent $P"
git replace --graft $ROOT $P
B() { git hash-object -w "$1"; }
export B_IMG=$(B $F/stb/stb_image.h) B_DXT=$(B $F/stb/stb_dxt.h) B_PICO=$(B $F/ptlefix.ico) B_GICO=$(B $F/game.ico) \
       B_LEGS=$(B $F/legs_walk.h) B_WALK=$(B $F/walkcycle.py) B_INST=$(B $F/instindex_data.h) \
       B_PDF=$(B $F/manual_0631.pdf) B_PDFR=$(git rev-parse "master:dist/Expanded Edition Manual.pdf")
# (the manual as last generated here, reportlab of today, is the shipped 0.63.1 manual where they are the same text)
git filter-branch -f --index-filter '
put() { if git ls-files --error-unmatch "$2" >/dev/null 2>&1; then git update-index --cacheinfo 100644,$1,"$2"; fi; }
put $B_IMG third_party/stb/stb_image.h
put $B_DXT third_party/stb/stb_dxt.h
put $B_PICO src/res/ptlefix.ico
put $B_GICO src/res/game.ico
put $B_INST src/studio/instindex_data.h
if [ "$(git ls-files -s "dist/Expanded Edition Manual.pdf" | cut -d" " -f2)" = "$B_PDFR" ]; then
  git update-index --cacheinfo "100644,$B_PDF,dist/Expanded Edition Manual.pdf"
fi
if git ls-files --error-unmatch src/qol/legs_walk.h >/dev/null 2>&1; then
  git update-index --cacheinfo 100644,$B_LEGS,src/qol/legs_walk.h
  git update-index --add --cacheinfo 100755,$B_WALK,tools/legs/walkcycle.py
fi
' -- master
git for-each-ref --format='%(refname)' refs/original refs/replace | xargs -r -n1 git update-ref -d
git update-ref -d refs/preloss/master
git reflog expire --expire=now --all && git gc -q --prune=now
git checkout -q -f master
git log --oneline | wc -l
