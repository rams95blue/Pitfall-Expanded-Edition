# Data file formats

What is known about the game's data files, with the tools that read and write them. All
little-endian (PC). Resources live in the `.arc` archives listed by `data/index.ind`
(`tools/arc/extract.py`); a level's **dataset** bundles every resource the level needs
(`tools/level/dataset.py`), and the game loads the copies inside the dataset.

Layouts marked *traced* were found by running the game's own `Read` functions in an emulator
(unicorn over a memory snapshot of the running game, with a stream that records each read and the
call site that made it) over every file of that kind, then checked by a writer that reproduces
all of them byte for byte.

## Object graphs (`e_storage.c`, `tools/level/storable.py`)

Engine objects (`EStorable`) are saved as a graph:

    u32 N
    groups until N objects:  u32 classCRC, u16 version, u32 count
    N objects:               the class's Read (vtable +0x20), then one unused byte
    u32 root                 0-based index of the returned object

`classCRC` is the CRC-32 of the class name, exact case (`ERLevel` = 57103856). The class table is
a binary tree at 0x9410D8 built at start-up (descriptor: +0 factory, +0xC name, +0x10 CRC,
+0x14 version, +0x18 parent). An object reference (0x6EB1E0) is a u32: 0 = none, else the 1-based
index in the graph being read. Outside a graph (a model is read straight from its file), a
reference is a whole inline graph and the u32 is its N.

## Models (`Models` section; `tools/level/model.py`)

Read by `ERModel::Read` (0x622080). Verified on every model of the gym dataset (static, skinned,
LODs) and by rendering (`tools/level/preview.py`).

    u8[6] 0, char name[], u8 flag, f32 1.0
    u32 nGroups, each: u32 node, u32 nPrims, prims:
        u32 shaderHash
        u32 flags   2 UV, 4 colour, 8 normal, 0x10 16-bit positions/UVs, 0x20 indexed,
                    0x10000000 indices not stored
        u32 nBatches, then a display list ending with opcode 6:
            0 batch:  u32 n, positions f32x4 (or s16x4), UVs f32x2 (or s16x2), colours RGBA8,
                      normals u32 11:11:10 (x,y /511, z /1023), weights u8x4 (skinned only),
                      u32 nIdx + u16 indices; drawn as one indexed triangle strip
            1 u16 matrix, u8 slot      2/3 push/pop      4/5 skinned on/off      6 end
    f32[4] sphere, f32[6] box, f32[6] box, u8[4], u32, ref (none)
    collision:
        u32 n, n x {last vertex, first vertex, owner, group, prim}   one numbering of the
                   vertices of the prims that collide (not always every prim)
        u32 m, m x { ref EColOctree, u32 k, k x {last, first, shaderHash}, u32 }

Front faces are counter-clockwise around the outward normal (in the model's space) on a strip's
even triangles; collision polygons wind the same way.

### Collision (`EColOctree`, `e_coloctree.c`)

    u32 nb, u8 polys[nb]      records: u8 stamp[2] (set at run time), u8 count<<3 | mode, indices
    u32 n, u32 leafPolys[n]   polygon record offsets
    u32 n, u16 nodes[n][8]    child octant i: x = i&4, y = i&2, z = i&1 upper half; 0 empty,
                              < nNodes a node, else a leaf (minus nNodes); node 0 is the root
    u32 n, {u32 first, u32 count} leaves (count 1: `first` is the polygon offset itself)
    f32[6] the root cube

Polygon index modes (decoder 0x6B34C0): 0 u8 each; 1 u16 BE then s8 deltas; 2 u24 BE then s8
deltas; 3 u16 BE each; 4 u24 BE then s16 BE deltas; 5 u24 BE each. Polygons have 3 or 4 vertices
(the queries decode into 4-entry buffers). Vertex positions are looked up through the vertex
numbering above. The surface ranges are polygon *record offsets*; a polygon's shader decides
what it collides with: the polygon test (0x6AC9C0) masks the query with the shader's flags
(`shader->data+8 & 0x1FE1FFF`).

## Levels (`Levels` section; `tools/level/levelhead.py`, `levelfile.py`)

    u32  bytes from after this word to the end of the BSP blob
    graph  ERLevel and what it owns (traced, all 90 levels round-trip)
    u32 n, u8[n]  "JBSP" subspace BSP
    EHavokWorld   (Havok 2 snapshot, kept as is)
    game instances (named records per class, levelfile.py)

Head classes: `EBoundTreeNode` (box, parent, child, child: culling tree over the instances),
`EIStaticSubModel` / `EIStaticSubModelShader` (one group of the world model each: model hash,
group, sphere), `EIBezierSpline`, lights (`EIPointLight`, `EISpotLight`, `EIDirLight`,
`EIAmbLight`), `ELightOctreeSmall`, and the `ERLevel` root (name, lights, sections {tree root,
...}, light octree). Field lists are in `levelhead.py`. Every placed object starts with the
`EInstance` fields (owner, flags, box). Splines must stay in the bound tree (the game crashes on
one outside it).

## Movies and music (Bink 1)

| files | content |
|---|---|
| `data/Smo/*.smo` | movies: 001 Aspyr, 001b Activision, 001c NVIDIA, 002 Edge of Reality, 003 / 004 story; 640x480, 29.97 fps, Bink audio 44.1 kHz |
| `data/Dee/<hash>.dee` | music: Bink audio, 4x4 dummy video at 15 fps |

The game reads four fields of a Bink handle (Width, Height, Frames, FrameNum) and draws a movie
into a texture of the movie's size, so Bink files of any resolution play. ptlefix (movies.cpp)
plays replacements from `Game/mods/movies/<name>.<ext>` and `Game/mods/music/<hash>.<ext>`:
Bink files go to the game's Bink, other formats (mp4, wmv, webm, mp3, wma, flac...) through
Media Foundation. `tools/media/movies.py` exports the originals (mp4/flac, or PNG frames + wav
for upscaling) and encodes replacements.

## Map compiler (`tools/mapc`)

`mapc.py` turns a TrenchBroom / J.A.C.K. (Valve 220 or standard `.map`) or Hammer `.vmf` brush
map into a world model (render meshes chunked into groups, baked vertex lighting from `light`
entities, collision octree) and a level file built on the gym's (sub-models and bound tree
replaced, splines, lights, BSP, Havok world and instances kept), written to
`Game/mods/res/Models` and `Levels`. The texture name chooses the game shader
(`ptle_<hash>` or a `--textures` table); `clip`/`nodraw` faces collide without drawing.

## Tools

`tools/re/emu.py` + `trace_reads.py` (the read tracer behind the *traced* layouts),
`tools/re/classreg.json` (the class registry: CRC, name, factory, vtable, Read),
`tools/level/storable.py`, `model.py` (read/write, OBJ export), `preview.py` (render to PNG),
`levelhead.py` (read/write), `tools/mapc` (map compiler), `tools/media/movies.py`,
`tools/media/textures.py`.

Not decoded yet: `ERHavokModel` (Havok shapes inside some models, about 80 of ~900), the
`EHavokWorld` snapshot and the JBSP blob of the level file (both copied as they are).
