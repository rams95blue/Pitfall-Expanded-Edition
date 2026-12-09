ptlefix source rebuild kit: the replay of the chat's 12,179 tool steps, as of the finished rebuild (2026-12-09).
The result is this repository (tag v0.63.1 and earlier); this kit is how to make it again.
steps_all.json keeps the file-changing and file-reading steps only (other tools: messages, memory, searches, are blanked).

  run/steps_all.json   every tool step of the chat export, in order (the replay's input)
  run/replay.py    the engine: Write/Edit applied, Bash re-run with builds/game/wine stubbed; special cases are
                   commented in place (7 Oct restore 1537/1538 + rr.py, 5418 zstandard 0.25.0, 5679 and 9201
                   cut where the original was killed, 6524 DXVK dll, 9786 pond.map, manual images, ...)
  run/oracle.py    checks against the original's git outputs (subjects, diffstats, git status)
  run/finalize.sh  joins the pre-loss history (preloss.git, 0.1 .. 0.8.0) under the restored root and puts the
                   recovered files (run/extra/fix) into every commit that has them
  run/extra/       recovered files: stb fe3a2a7, icons, legs_walk.h, walkcycle.py, instindex_data.h, manual images
                   and the shipped 0.63.1 manual, pond.map, DXVK d3d9.dll, gitconfig, placeholder build output
  run/replay.log.jsonl   what every step did in the last run

To run it again in a new session: unzip to /var/tmp/ptlerec, attach the original uploads (game zip parts, exe,
release zips, logs), build radare2 732f0be + r2ghidra as steps 51-52 do, then
  bash /var/tmp/ptlerec/run/gofresh.sh   (about 3 h with resumes: bash run/go.sh N from snapshot N)
  python3 run/oracle.py; bash run/finalize.sh
