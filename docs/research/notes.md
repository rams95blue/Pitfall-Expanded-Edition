# Research notes (work in progress)

## QuickData tables (tools/arc/quickdata.py)
68 tables in the QuickDatas section, each an `.qdp` project from `c:\eor\projects\pitfall\qdata\...`:
per-creature state machines (`beasts\<name>\b<name>.qdp`: EBeastStateInfo, EBeastConditionInfo, ...),
`levels`, `ui` (36 tables), `rumble`, `cinematicsdata`, `eventqdata`, `savegametext`, `mapdata`,
`projectiles`, `breakables`, `waterdata`, `harrysave`, `harryparticledata`, ... Rows are raw C structs
with 0x00500000-based pointers fixed up by a reloc stream (loader 0x63ADB0 / 0x63B0B0).
There is **no table for Harry's movement**: his tuning is compiled into the exe.

## Harry physics (PC port vs Xbox Nov 2003 build)
`tools/re/constdiff.py --file harry` compares the float constants used by matched functions.
Differences found so far:
- `EIHarry::UpdateMovement` (PC 0x4AFEB0): Xbox uses a fixed 1/60 s step and constants -3.0, 40.0,
  10.0, 0.7071; PC uses -1.0 and 80.0 (doubled) -> the port reworked movement integration.
- `EIHarry::DoMoveWalkRun` (PC 0x4D2260): Xbox fixed 1/60 step removed on PC.
Next: compare the remaining (unmatched) harrymove.cpp functions and the jump states
(`MoveJumpIntro`, `MoveDoubleJump`, `MoveSuperJumpOut`, `MoveInAir`, `MoveFalling`).

## Grabbing
- `EIHarry::UpdateGrab` (PC 0x4BB830) is *treasure idol pickup*, not ledges/vines.
- Vines: `EIHavokVine` (vtable 0x880AF8, havokvine.cpp PC 0x4FB730..0x4FD0D0, vineaction.cpp),
  state `m_vineState` EHVS_IDLE/EHVS_ACTIVE at +0x1C0 (Xbox).
- Ledges/grab points: class `EIGrabable` (vtable 0x87CDD0, 304 bytes); "Can't climb there"
  (Xbox 0x104560). The attach decision is still to be found (EIHarry::CheckCollisions /
  CheckStateChanges candidates).
