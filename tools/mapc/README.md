# tools/mapc: brush maps -> PTLE test map

1. Export the materials for your editor:
   `python3 tools/media/textures.py editor "<Game folder>" textures/ptle`
   (one PNG per gym shader, named like the shader). Point TrenchBroom (Generic game, Valve 220
   format) or J.A.C.K. at that folder.
2. Build the map. Units are inches (64 = a wall height of ~5 ft; Harry is about 5.5 ft tall).
   Put an `info_player_start` where Harry should appear, and `light` entities (`light` /
   `_light` brightness, `_ambient` on worldspawn) for the baked vertex light.
3. Compile into the game folder:
   `python3 tools/mapc/mapc.py mymap.map "<Game>"`
   This writes `Game\mods\res\Models\gym.bin`, `Levels\gym.bin` and `Datasets\gym.bin`; the
   next start of the game plays your map as the test map (book menu > PLAY TEST MAP). Delete the
   three files to get the gym back.

### A level of its own

`--name box` builds the map as a new level instead of replacing the gym: the gym's dataset (scripts,
materials, Harry's set-up) under the new name, with the map's model and level. It writes
`mods\res\{Models,Levels,Datasets}\box.bin`, and loads with the dev command `map box` or the book's
PLAY DEBUG BOX (the dll knows the name "box" and has a built-in debug box that these files replace).
Only `box` loads: the game needs a level description for a level, and the dll adds one for that name. `examples/make_box.py` writes the built-in box's source;
`embed_box.py` turns its compiled files into `src/qol/debugbox_data.h`.

### The editors

F1 > Maps (in the game) and the launcher's Maps tab edit `Game\mods\maps\<map>.map` for the slots
u01..u08 and box; the dll compiles them itself (src/mapcore, the same output as mapc.py). TrenchBroom
opens the same files.

## Objects

Point entities become the map's objects; the gym's own objects and the test map's cast are left
out (worldspawn `_keep_gym_objects 1` keeps the gym's). `python3 tools/mapc/mapc.py --fgd ptle.fgd`
writes the entity definitions for the editor: `ptle_scorpion`, `ptle_shaman`, `ptle_wall_tucotuco`,
`ptle_platform`, `ptle_vine`, `ptle_ladder`, `ptle_howler_monkey`, `ptle_mega_monkey`,
`ptle_micay`, `ptle_chief`, `ptle_leech`, `ptle_bernard`, `ptle_yoyo_monkey`, `ptle_porcupine`,
`ptle_pusca_minion`, `ptle_renegade_native`, `ptle_snow_bowler`, and `ptle_instance`, whose
`template` key copies any object of a shipped level: `<level>:<name>` for a named one (characters:
`b05:HowlerMonkey01`) or `<level>:<Class>#<n>` for the n-th of a class whose records all have the
same size (`gym:EIGamePlatform#2`). The object is a copy of that record with the entity's origin
as its position (rotation and other settings stay the template's), and its resources (model,
animations, sounds, data) are copied into the map's dataset (`mods\res\Datasets\gym.bin`). An
object whose resources clash with ones the map already has under the same name is skipped.

Faces take the material named by their texture (`tools/mapc/gym_shaders.txt`); the material also
decides what the face collides as (ground, climbable...). `clip`/`nodraw` collide but don't draw,
`sky`/`skip`/`hint`/`trigger` are dropped. Objects can also be moved afterwards with F1 > Objects.

`examples/arena.map` is a small test room; `examples/box.map` (from `examples/make_box.py`) is the debug box.
