# Cut-content tools (Windows console programs on the level studio's core; run them under Wine on Linux)

Build (from the repo root, mingw):

    i686-w64-mingw32-g++ -std=c++17 -O1 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -static -I src \
        tools/level/inventory/<tool>.cpp src/studio/archive.cpp src/studio/leveldoc.cpp src/qol/leveldata.cpp \
        src/core/modroots.cpp src/launcher/inflate.cpp [src/game/levellist.cpp] [src/studio/extended.cpp src/studio/mesh.cpp] -o <tool>.exe

| Tool | What it does |
|---|---|
| `inventory.exe <Game\> [out.txt]` | every level (story, unused, prototype): object classes and resources no story level has |
| `probe.exe <Game\>` | the cut objects' records (strings, floats) and what importing them into 47508760 brings |
| `closure_dump.exe <Game\> <level> <hash> <proto 0/1> <object> [word] [outdir]` | an object's resource closure by name; every resource mentioning `word`, and the objects needing them; writes them to `outdir` |
| `build_extended.exe <Game\>` | builds ptfextended (src/studio/extended.cpp), as the launcher's Levels tab does |
| `objects.exe <Game\> <level\|all> [filter] [linked]` | every object of a level (or of every level) with its class, name and position; `linked`: what each comes with (LevelDoc::Linked), as the Map Editor's Game objects brings it |
| `campaign_tool.exe <Game\> new\|check\|build\|stop [name]` | campaigns (src/studio/campaign.cpp) as the launcher's Campaigns tab does: makes a new one, checks its exits, builds it into the Campaign pack (then start the game with [Debug] BootOnce=camp01), takes the pack out. Also needs src/studio/mapbuild.cpp src/mapcore/{compile,mapfile,geom}.cpp |
| `merge_check <level.lvl> <model> <hash> <map> <out level> <out model>` | native (g++): the Map Editor's Build into the level without the editor; `merge_all.sh` runs it over every level (86 of 86 take a test map) |

Found with them (0.44): the classes only unused levels use are EIMole (the mole: a miner on Pierre's textures who throws
dynamite, s58b and 0 - Lonnie; his scene 59_1 cutscene, voice lines scene59_1moleline1-5 and s58b_mole_talk,
scripts mole_setup / mole_throwtntrandomly / cinematic_save_mole_*), EISavePoint (a lever with circuit sparks,
0 - jacobm) and EICameraFollowTargetOnly (0 - kreitler). Resources only the Xbox prototype has: the icicle
platform breakable, Pillar_Chunk_206, giant_torch, flame_geyser_small, pf_cin_lightning_spark, a few textures.
