# Resuming the ptlefix source replay

The ptlefix source is being rebuilt by replaying, in order, every tool step of the chat
"Pitfall Lost Expedition decomp" (12,179 steps, 27 Sep to 3 Dec 2026), from the chat export.
A checkpoint (`ptle-replay-checkpoint-<N>.tar.gz`) holds everything needed to carry on from step N:

| In the checkpoint | What it is |
|---|---|
| `ptle-pc/` | the project tree (with its git history) after step N |
| `radare2-projects/` | the radare2 analysis projects later steps open (`-p ptle`, `-p xbedbg`, …) |
| `run/` | `replay.py`, `resume.sh`, `problems.py`, `extract_steps.py`, `checkpoint.sh`, `state.json` (next step, cwd), `replay.log.jsonl` (what each step did) |

## In a fresh workspace

1. **The export:** the chat export ZIP (`Pitfall_Lost_Expedition_decomp_f08978da.zip`) must be in
   `/mnt/user-data/uploads/` (attach it again if it is not), as must the old uploads (game zips, builds).
2. **Tools:**
   - `apt-get install -y mingw-w64 g++-mingw-w64-i686 ninja-build`
   - `pip install --break-system-packages pefile capstone lief unicorn`
   - radare2 at the commit the analysis used (732f0be, 27 Sep 2026):
     `git clone --shallow-since=2026-09-20 https://github.com/radareorg/radare2.git && cd radare2 && git checkout 732f0be && ./configure --prefix=/usr/local && make -j && make install && ldconfig`
3. **Restore:** `mkdir -p /var/tmp/ptlerec && tar xzf ptle-replay-checkpoint-<N>.tar.gz -C /var/tmp/ptlerec`, then
   `bash /var/tmp/ptlerec/run/restore.sh` (puts the tree in `/home/claude/ptle-pc`, the radare2 projects in
   `~/.local/share/radare2/projects`, rebuilds `steps_all.json` from the export).
4. **Go on:** `cd /var/tmp/ptlerec/run && python3 replay.py $(python3 -c "import json;print(json.load(open('state.json'))['next'])") 12179 > replay.out 2>&1 &`
5. **Watch it:** `python3 /var/tmp/ptlerec/run/problems.py <from-step>` lists failed edits, file mismatches
   against what the original steps read, and patch scripts that failed where the original did not.

## What the replayer already knows

- Builds, wine, the game, waits and display tools are stubbed; radare2, pip, git, curl run for real.
- Steps the harness refused at the time (classifier unavailable, user rejected, edit errors) are skipped.
- Commands that killed their own shell (`pkill -f` matching itself, `Exit code 144`) run only up to the kill.
- The 7 October restore steps (1537, 1550, 1554, 1557) are skipped: the lost branch's own steps are replayed in place.
- radare2 rebuild steps (51, 52, 1635) are skipped: keep the 732f0be build.
- A Bash step whose result says the user "doesn't want to proceed" was a running command the user stopped: it is replayed.
- `cp`, `ls`, `wc`, `du`, `stat`, `file`, `cmp`, `md5sum`, `sha256sum`, `mkdir` do not fail where the original step
  went through (missing game files, logs and builds would otherwise stop `a && b` chains before an edit).
- Step 3774 read the class registry from the running game: `run/extra/classreg.json` (built from the exe by
  `run/extra/build_classreg.py`, same 282 records) is put in its place before step 3775.
- The subagent of step 739 wrote `tools/arc/quickdata.py`; subagent steps are not in the export, so the shipped copy
  (`run/extra/tools/arc/quickdata.py`, from the 0.63.1 zip, byte-identical in size and in every printed line) goes in
  before step 821.
- r2ghidra (commit 7634774, the one step 52 built) must be installed: `tools/re/tweaks.py` writes the gameplay variable
  table from its `pdg` output. `git clone https://github.com/radareorg/r2ghidra && cd r2ghidra && git checkout 7634774 &&
  ./preconfigure && ./configure --prefix=/usr/local && make -j4 && make install`.
- A command naming project files by relative path runs in the project when the shell drifted elsewhere.
