# Roadmap

## Done
- v0.1: unpacker, symbols, hook framework, resolution/widescreen/MSAA/AF/refresh/borderless/desktop-friendly.
- v0.2: in-game menu (F1), rebinding incl. mouse, modern preset, walk toggle, quick items, mouse camera
  (experimental), hidden launcher options, live FOV, Alt+Tab no longer quits, Alt+F4, background audio.

## Needs testing on real hardware (v0.2)
- [ ] Menu in exclusive fullscreen (cursor, input blocking, Reset on Alt+Tab).
- [ ] Walk speed threshold: does 0.45 actually walk? (tune WalkSpeed)
- [ ] Mouse camera feel; whether the right stick really is the camera in gameplay.
- [ ] What buttons 0x100 / 0x400 do (input monitor).
- [ ] Pause-on-focus-loss in menus vs gameplay.
- [ ] Fullscreen at desktop res + 4x MSAA + 16x AF. The Wine smoke test only covered borderless;
      headless X has no fullscreen modes.
- [ ] Alt+Tab / device Reset path with the overrides applied (`Reset_Hook`).
- [ ] Game speed at 60 Hz vs driver-default refresh. Does logic run per frame? (`timeSetEvent` is imported.)
- [ ] Render-to-texture effects (hi-res water, shadows) with MSAA > 2x.

## Next milestones
1. **HUD/menu pillarboxing.** Find the 2D quad path (render context vslot 48, used by the letterbox
   drawer) and the UI coordinate space (normalised 0..1 or 640x480?). Remap x around the centre by
   `(4/3)/aspect`. When that lands, revert the UI 3D-window aspect patch (0x7F566D).
2. **Gamepad**: XInput support with separate triggers (DirectInput merges them), rumble, gamepad rebinding in the menu.
3. **`d:\tweak.txt`.** Redirect it to the game folder to expose camera distance/pitch/FOV tuning.
4. **Frame pacing / high refresh.** Profile the main loop, then decide between a limiter and a
   decoupled render rate.
5. **Symbols from prototypes.** Hidden Palace has a Jun 2003 PS2 and a Nov 2003 Xbox prototype.
   Check their ELF/XBE for symbols and match the shared `E*` engine code to the PC exe.
6. **Data formats.** `.arc`/`index.ind`: PitfallARCTool (UltiNaruto). `.geb`: unknown, TBD.
7. **Matching decomp (long-term).** The game code is unoptimised MSVC 7.1 (VS.NET 2003), a good
   candidate for byte-matching with reccmp-style tooling.
