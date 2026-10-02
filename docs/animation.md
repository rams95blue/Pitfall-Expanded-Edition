# Character animation and skinning

Status: the per-node matrix stage is found and confirmed. Changing a node matrix after
`ComputeMatrices` moves the skinned mesh (lifting `Bip01 Head` on model-space Z stretches Harry's neck),
so this is the hook point for secondary motion (jiggle bones, hair, backpack flap, IK tweaks).

## EAnimController (e_animcontroller.cpp, PC 0x618620-0x61E750)

Methods named in the Xbox debug build: `Update`, `RunEvents` (+ `::RunScripts`, `::PlaySFX`,
`::Callback`), `GetAnimDistance`, `Compute`, `Animate`, `ComputeMatrices`, `CalcVisibilitySphere`
(PC 0x61DDF0), `Draw` (PC 0x61E150), `DrawSkeleton` (a debug skeleton renderer).

`ComputeMatrices` = PC **0x61B860** (Xbox debug 0x397D40), `thiscall(Matrix44* root)`, `ret 4`,
prologue `55 8B EC 83 E4 F0` (16-byte aligned frame). ptlefix detours it (`src/game/anim.cpp`).

| object | offset | meaning |
|---|---|---|
| EAnimController | +0x04 | `Matrix44*` output, one 64-byte row-major matrix per node (row 3 = translation) |
| | +0x18 | skeleton (node table) |
| | +0x5A | bool, second code path (blended / extra rotation nodes) |
| skeleton | +0x14 | `Node*` nodes, 0xC0 bytes each |
| | +0x18 | node count; `FindNode(name)` 0x639A50 scans these |
| Node | +0x00 | parent index (node 0 uses the `root` argument) |
| | +0xB4 | name (EString, first member `char*`) |
| pose scratch | 0x917940 | 0x30 bytes per node: +0x10 translation, +0x1C flags (1 animated, 2 has rotation), +0x20 rotation |

For each node: `world[i] = local(pose[i]) * (i ? world[parent] : *root)`. The controller is computed
more than once per frame with different roots (world space with large level coordinates, and model
space). Model space is **Z-up** (3ds Max Biped export, node names `Bip01 ...`).

## Skeletons seen in Heart of the Jungle

Harry (76 nodes) has bones that are natural jiggle candidates, all currently driven only by keyframes:

| bone | parent | use |
|---|---|---|
| `BackPackBone` -> `BackPFlapBone_1` -> `BackPFlapBone_2` | Spine2 | backpack and its flap |
| `F_HairBone`, `L_HairBone`, `R_HairBone` | Head | hair tufts |
| `HatBone` | Head | hat |
| `SlingBone_1..3` | Pelvis | sling hanging at the hip |
| `JawBone`, lip, brow, eyelid bones | Head | face (lip sync, expressions) |
| `R_HandHold`, `L_LegHold` | hand / pelvis | attachment points (items, vines) |

Also seen: a 77-node monkey (`Bip01` + `TailBone_1..8` + `VineBone_1..16`), a 4-node butterfly,
an 18-node `BoneNN` creature.

## Debug helpers

With `[Debug] DumpKey=1`:
- creating `anim.req` next to `ptlefix.ini` logs every controller computed in the next 200 ms
  (node index, parent, name, translation);
- `AnimTestNode=<name>`, `AnimTestOffset=<units>`, `AnimTestAxis=<0..15>` add the offset to that
  matrix element of the node every frame (re-read every 2 s, so it can be changed in game).

## Next steps for jiggle physics

1. Tell the per-frame calls apart (world-root call vs model-root call) so motion of the character in
   the world can drive the springs while the offset is applied in the space that is drawn.
2. Spring-damper per chosen bone (rotation about the parent joint rather than translation, so the
   bone length is kept), then re-derive that bone's children (`world[c] = local[c] * world[bone]`).
3. Per-character settings (stiffness, damping, gravity, limits) in `ptlefix.ini`.
