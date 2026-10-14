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
   This writes `Game\mods\res\Models\gym.bin` and `Levels\gym.bin`; the next start of the game
   plays your map as the test map (book menu > PLAY TEST MAP). Delete the two files to get the gym
   back.

Faces take the material named by their texture (`tools/mapc/gym_shaders.txt`); the material also
decides what the face collides as (ground, climbable...). `clip`/`nodraw` collide but don't draw,
`sky`/`skip`/`hint`/`trigger` are dropped. The gym's characters and objects stay where they were
in the gym; move them with F1 > Objects.

`examples/arena.map` is a small test room.
