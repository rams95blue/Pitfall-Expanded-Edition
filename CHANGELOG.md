# Changelog

Pitfall: The Lost Expedition — Expanded Edition (ptlefix). Newest first; the README says what it
is and how to install it.

## 0.63.1

- **Texture picker** (F1 > Objects > *Texture picker*, with *Debug and cheat features* on). Click *Pick*, then any
  spot of the game's picture (or Ctrl + click while the tab is open): every texture drawn there is listed by the
  game's own name (the name in textures.arc, e.g. a_aj_mud_wallows), with its hash (the export / replacement name),
  size, format, the draw call, the game's call site and whether it is blended. The one you see is marked SEEN,
  blended ones OVER IT, covered ones HIDDEN; hovering a thumbnail shows the whole texture, *Copy* puts the list on
  the clipboard. How: the frame after the click is drawn with a one-pixel scissor and an occlusion query around
  each of the game's draws; that frame is never shown. The names come from reading textures.arc once in the
  background. Also the `pick <x> <y>` test command, which logs the result.
- **Objects tab, more for debugging:** labels can show the class, the distance, or everything (kind, name hash,
  position, how far it has moved since the map loaded, how often a cutscene has played); filters by kind; a
  *Classes in this map* table with what each class is in the game (click one to filter by it, the class column
  has the same as a tooltip); *Outline boxes* draws the bounding boxes of static objects (trigger volumes in
  orange), the selected one in yellow. *Selected* adds the vtable and GetPosition addresses, the box and its
  size, Harry's health and state, the distance to Harry and how far it has moved, *Copy as a pos command*,
  *Copy name and hash*, and a live *Memory view* of the object (hover a row for its values as floats, integers
  and vtables).
- **Shoreline in the debug box (and any water near the map's zero):** the depth under the surface was worked out
  on the scale of the water's height above the map's zero (the eye position the pass read, c65, is left at 0 by
  the game). Water near zero, the debug box's, faded in odd places. It now takes the eye from the water draw's own
  matrix, scaled to keep the look the retail maps had.
- **No halo around Harry in the water:** swimming, his body just under the surface and his head just above it
  were taken for land, and the water around him faded in a dark jagged outline. Depth samples that fall in the
  column Harry stands in are no longer land (the soft mud edges likewise, for Harry sinking).
- **Soft mud edges:** only on flat mud. The water-mud texture also covers river banks and walls (Native Jungle),
  and the pass showed what was behind them through them. The blended mud (pools drawn only that way) gets it too;
  the blended lightmap layer some mud has on top of its main draw (the croc pits in Mama-Oullo Tower) does not:
  the pass drew it in blocks, with seams across the mud. The croc pits now get the soft edge from their main
  draw. (The texture picker showed the croc pits use a_aj_mud_wallows, already in the list, so telling the mud by
  what Harry sinks in was not needed.)
- **Effects at the water's surface (eels, raft):** the flat depth for see-through water sits 25 units below the
  surface now (2.5 in 0.62.3): up close, the eels' effects still went behind it and vanished.
- **Give everything** also fills Harry's health to the most heart containers he can have (and saves it) and
  the canteen.
- **Animation lighting fix** (renamed from *Light the ice block Harry is frozen in (and the shock)*): its help says
  what it does, and it now covers the third flat tint, poison's green, besides the frozen blue and the shock's
  cyan. The red flash when Harry is hurt is left as it is.
- **Wording in the menu:** *Water glide*, *Bottom text position*, *Text wrap width*, *Text outline*, *Dark band
  behind the text*, *Camera hold after mouse look*, *Less reverb under the open sky*, *Preview a reverb room*,
  *Drop style*, *Shake everyone's jiggle bones*, *Name labels over objects*, *Keep labels with the menu closed*.
- The main view is noted for the object labels on frames with no effect drawn too (they could miss it).

## 0.63.0

**Soft mud edges** (Graphics > Water > *Soft mud edges*, [Graphics] MudShore, MudShoreWidth, MudShoreDark). The
game's mud and quicksand surfaces ended in a hard straight line where their flat surface met the ground. They are
now found by their textures (a_aj_mud_wallows, a_jj_watermud, a_jj_quicksand and their variants), and after each
one is drawn the same mesh is drawn once more with an edge pass of the Expanded Edition's, using the level
geometry's own transforms. From the depth of the ground under the mud, the mud thins out where it gets shallow
(1.5 units by default, less than the water's 4), with no foam; the ground along the edge turns darker, as if wet,
and the mud itself darkens towards its rim. The edge wanders with the mud's own texture. With MSAA it reads the
depth resolve; without MSAA the mud is drawn without its depth first, the pass reads the depth buffer, and the
mud's depth is written right after. The game's own blended edge strips are left as they are.

## 0.62.3

- **Wet look on Harry's skin and clothes** (Graphics > Water > *Wet look*, [Graphics] WetSkin). While he is wet,
  each of Harry's draws is made once more with a shader of the Expanded Edition's: his outfit goes darker and
  deeper, his skin less so, with a sheen where the light on it is strongest. His textures carry skin and clothes
  side by side, so the skin is told apart by its colour. The overall darkening of 0.62.1 is lighter now.
- **Drying by the torch:** with the torch out Harry dries in *Drying time by the torch* (6 s by default,
  [Graphics] WetTorchDryTime), from however wet he is at that moment.
- **Drops:** the Expanded Edition's bead is the default again (the game's droplet stays a choice). The splashes
  where they land now lie flat on the ground: standing up they were drawn over Harry's boots.
- **Shoreline:** it only fades the water near land now (the bottom has to reach the surface somewhere around the
  pixel). In the ice caves the shallow water Harry wades in was shallow everywhere and came out see-through with
  noise across it. The edge noise is smaller. New defaults: fade depth 4 units, foam 0.10.
- **Effects at the water's surface (the eels', the raft's) hidden again (likely cause fixed).** The flat depth 0.61 draws for see-through
  water sat at the surface's resting height, and the waves dip below it (deepest in the wakes those effects sit
  in): it is now 2.5 units lower.
- **The electric shock lit like the ice:** the shock turned Harry flat cyan the way the frozen effect turned the
  ice block blue. *Light the ice block Harry is frozen in (and the shock)* keeps the level's light under it with an
  electric tint.

## 0.62.2

- **Shoreline rebuilt as a pass of its own** (the water stayed solid blue on NVIDIA with DXVK in 0.62.0/.1). The
  water's own shaders are back to exactly 0.61's. After each see-through water surface is drawn, its flat rectangle
  is drawn once more with the Expanded Edition's shoreline shader: where the bottom under the water is shallow, the
  scene as it was before the water (copied once a frame) is drawn back over it, so the water thins out towards the
  land along an uneven edge with a faint foam line. Applies live again (no restart).
- **The game's own droplet.** *Drops* (Graphics > Water, [Graphics] WetDropStyle): the game's water droplet
  (particle_water, read from its textures at start, nothing shipped) by default, or the Expanded Edition's bead.
- **Splashes where the drops land:** the game's rain splash (its four frames) plays on the ground under Harry.
- **Wet hair:** Harry's three hair tufts hang lower and barely bounce while he is wet (more weight and damping on
  their springs), easing back as he dries.

## 0.62.1

- **Hi-res water solid blue (NVIDIA with DXVK).** 0.62.0's shoreline worked out each pixel's screen
  position in the water's pixel shader, and on NVIDIA with DXVK any texture coordinate computed in that shader
  turns the whole water solid blue (as *Less repetitive water* did in 0.43-0.50). The vertex shader now hands the
  screen position over and the depth is read with it directly (the pattern that works on NVIDIA). *Soft, uneven shoreline* is built into the water's
  shaders at start: turning it on takes a restart, and with it off the shaders are exactly 0.61's.
- **The wet look shows.** The lighting change was too small to see (-38% ambient, -16% direct). Wet Harry is now
  about half as bright and slightly cooler, easing back as he dries. It also only touches Harry: the same
  lighting code serves the beast, monkey, penguin and scorpion forms.
- **Camera zoom back at 1.0x when a game starts.** The zoom started at 0.85x unless set in the menu, and the
  zoom keys' changes carried over into a loaded save. Loading a save or starting a new game now resets it to the
  menu's *Camera distance* (1.0x by default).

## 0.62.0

**Harry gets wet** (Graphics > Water > *Harry gets wet*, [Graphics] WetHarry, WetDryTime). After swimming, water
drips off him: drops fall from his head, arms, hands, backpack, legs and feet, fewer as he dries, and a drop that
lands on hi-res water makes a small ripple there. His lighting is darker and deeper while he is wet, easing back
over *Drying time* (30 s by default). The game's own drip particles are only loaded in a few levels (Jungle
Valley's piranha drip, for one), so the drops are drawn by the Expanded Edition and work everywhere. Harry is lit
per vertex, so there are no glossy highlights on him yet.

**Soft, uneven shoreline** (Graphics > Water, with *Water clarity*; [Graphics] WaterShore, WaterShoreWidth,
WaterShoreFoam). Where the flat water met the bank it ended in a ruler-straight cut. The see-through water now
fades out as it gets shallow, using the depth of what is under each pixel. The water's texture and its waves push
the edge in and out so it wanders like a real waterline, and a faint foam line runs along it. It needs the scene's
depth: with MSAA on the Vulkan renderer (DXVK) it is resolved once a frame before the water draws; without MSAA
it needs *Effects under the water show through it*. Where no depth can be read, it stays off.

## 0.61.0

**"Effects under the water show through it" no longer costs frames** (Graphics > Water). To keep the scenery
behind see-through water from drawing over it, the water's depth was drawn a second time from its own mesh. At
*Water wave detail* 8x a water surface is a grid of up to 2048 x 2048 cells, so that second pass rasterised
millions of tiny triangles again: over Jungle Valley's river it alone took 75 fps down to about 53, whatever the
reflection setting. The hi-res water is flat (its waves are added in the shader), so its depth is now drawn as
one rectangle over the same area, two triangles instead of millions. Water whose corners can't be read keeps the
old pass.

## 0.60.0

**Water reflections: one setting instead of three** (Graphics > Water > *Water reflections*). *Skip hidden and
distant reflections*, *Share reflections between water at the same height* and *Water reflection updates* are
replaced by one choice:
- *Every surface, every frame*: as up to 0.52.
- *Balanced* (default): only water the game draws on screen gets its reflection redrawn, and water at one
  height shares one.
- *Fast*: as Balanced, but only one reflection is drawn each frame and the others take turns.

An ini from before keeps its behaviour: both old switches off means every frame, otherwise Balanced.

**No more occlusion queries on the water.** The old skip measured how much of each water surface was visible
with GPU queries and read the answers back every frame. Reading them made DXVK hand its work to the GPU early,
in pieces. The answers also came a frame or two late, so water coming into view showed an old, darker
reflection until they arrived. Now only whether the water is drawn on screen at all decides. Water hidden
behind a wall but still in view gets its reflection drawn again, as up to 0.52.

**Gone: the every-other-frame and take-turns modes as defaults.** They left reflections behind the camera,
which looked like flicker and darker water. They remain only in *Fast*.

## 0.59.0

**Fixed: the river lag with ambient occlusion on** (found by testing: AO on together with *Effects under the
water show through it*). The AO keeps a layer of see-through things (waterfalls, glass, smoke) so it fades out
over them. Each blended surface that writes no depth is drawn into that layer again. With that water option on,
the hi-res water is such a surface. So the whole river was drawn one more time, with its full shaders at full
resolution and MSAA: 75 down to 41 fps in Jungle Valley on an RTX 3060. The water no longer goes into that
layer. Since 0.53 it writes its own depth right after it is drawn, so the AO is worked out on its surface.
This also fixes the AO looking softer and smeared over the river and the banks next to it with that option
on. It now looks the same either way.

## 0.58.0

**Fixed: big water cost a lot of GPU time since 0.53** (Jungle Valley's river: about 42 fps on an RTX 3060
where 0.52 ran about 70). The per-version traces showed the frames waiting on the GPU, not on draw calls. Since
0.53 the see-through water draws its depth in a second pass so sky and cloud domes don't cover it. That pass
ran the full water shaders a second time: every vertex of a mesh up to 2048x2048 cells and every pixel at full
resolution with MSAA, all for nothing but the depth. It now uses a depth-only pair of shaders: the same wave
height and position, and no colour work.

**Status panel**: a BUILD line with the version, so screenshots and reports show which build they are from.

**The simple FPS counter** in the top-left corner is off by default (Display > *Show FPS*). The status panel
is unchanged.

## 0.57.0

**Water reflections cost less by default.** In Jungle Valley three or four water surfaces each redraw the scene
for their reflection, about 1900 draws each. Sharing (0.56) only helps surfaces at the same height, and the
river there runs at several. *Water reflection updates* now defaults to Auto:
- At most two reflections are drawn each frame, the biggest on screen first.
- While the frame rate is below its limit, only one is drawn each frame.
- The others take turns (the smaller, the less often) and keep their last picture in between.
- Auto switches on sooner when frames drop (12 slow frames out of 32, was 20).
- *Every frame* brings back the old behaviour.

**The PC title screen by default** (System > *Title screen*). The Xbox prototype's is still a choice. The
startup splash already defaulted to the PC's.

**Trace**: each second's line now gives the time spent inside Direct3D's Present (waiting for the GPU or
VSync). A high value means the GPU is the limit; a low one means the CPU is.

## 0.56.0

**Faster water with several ponds or river pieces in view.** Every water surface drew the whole scene again
for its reflection, each one every frame. In Jungle Valley that was about four extra scene passes and 5000
draws a frame, down to 43 fps on an RTX 3060.
- Surfaces at the same height now share one reflection: it is drawn once and copied to the others
  (Graphics > Water > *Share reflections between water at the same height*, on).
- With *Skip hidden and distant reflections* on, at most two reflections are drawn each frame; any others take
  turns, one frame each.

**The paused game behind the book is sharp.** Pausing drew the scene into a 256x256 picture stretched over the
whole screen, so it came out blocky. It is 2048x2048 now (HUD > *Paused game behind the book*: 256, 1024 or
2048).

**Fixed: no ambient occlusion on the main menu book** (0.55). The AO pass ran when the picture behind the book
was drawn, before the book itself, so it found nothing to shade. It now waits for the book's pages; the crease
and the page edges get their contact shadows.

**Smaller log**: an exit's "To <level>" line is logged once, not once per trigger the game touches (up to 16).

## 0.55.0

**The ice block now shades** (Graphics > *Light the ice block Harry is frozen in*, on by default): while Harry
is frozen the game swaps his light for a strong flat blue, and the ice block he is in is lit the same way. It
showed as one saturated blue shape with no shading. Now the level's own light is kept, with a little blue on
top and a cold tint on the level's lights, so the block's faces shade. The other colour effects (shock,
poison, hurt) are unchanged.

**Momentum glide** (Gameplay > Momentum movement > *Momentum glide*, on): once Harry is going faster than his
run (hops, the double jump, a slope, the roll), the ground friction almost disappears and his momentum
carries him on by himself with no key held, until something stops him or he drops below the glide speed.
*Glide from* sets that speed (1.3x run) and *Glide friction* how much friction is left (0.08).

**Fixed: the black smoke dome drawn over everything** (Twin Villages and wherever a level has such a layer):
some see-through scenery layers are drawn by the game with no depth test, trusting its far plane to cut them
off. With the longer draw distance they came into view on top of everything in front of them. They now get
the depth test (Display > *Keep far smoke layers behind scenery*, on).

**The raft**: the paddle keys only take over once the raft is on the water. While it slides down the bank,
W A S D move Harry as before. Mouse paddling with the middle mouse button now works: moving the mouse makes
full strokes (small motions were too weak to count as strokes).

**Middle mouse locks the camera again**: holding it, the mouse only moves Harry's hands. Controls >
*Camera turns while steering the hands* brings back the 0.54 behaviour of turning both together.

**Hints with the new keys**: the raft, ice-wall and vine hints name the keys as they are now. The raft hint
gives both arms' keys and the mouse.

**Full-screen pictures** moved to the HUD tab and stretch by default, as the game did.

**Ambient occlusion on the book menu**: the main menu's book gets the same contact shadows as the levels.

## 0.54.0

**Fixed: noclip crashed the game** in the story maps (0.53): hidden noclip told the enemies chasing Harry to
drop him through the game's own target call with no target, which it does not allow. They are only told
Harry is safe from them again, as in 0.52.

**Fixed: the book menu, loading screens and menu text stretched** (0.53): the new full bright hook sat in
front of the HUD's and the HUD no longer recognised the game's 2D layer. Full bright is now hooked first.
That should also be what made the timer of the monkey temple appear wrong until it faded out and in.

**Full-screen pictures keep their shape** (Display > *Full-screen pictures*): the title and book menu
backgrounds, movies and loading screens are 4:3 pictures the game stretched across a wide screen; they now
fill the width (top and bottom cut off, the default) or show whole with black bars, or stretch as before.

**The raft**: Q / A swing the left arm forward / back and E / D the right arm (the look-left, move-left,
look-right and move-right keys; W / S and the arrow keys still work), and with the middle mouse button held
the mouse paddles: up and down both arms, sideways one forward and one back to turn. Q / E don't turn the
camera on the raft.

**Middle mouse (Harry's hands)**: the camera now keeps turning with the mouse while you hold it (it froze).

**One Developer tab**: noclip, full bright, the texts tester, the debug box, test mode, the debug views and
probes and loading any map, together (they were split between Gameplay and Cheats).

**Smaller logs**: the verbose log names each resource read once (the same scripts, particle types and fonts
were logged tens of thousands of times: 4 MB), noclip's refused state switches are not logged every frame,
and the reflection culling reports every 2 minutes.

## 0.53.0

**Water.** Your defaults: clarity 0.80, waves 0.45, *Less repetitive water* off (its "Two scales (works on
NVIDIA)" choice stays). **Hidden and distant reflections are skipped** (Graphics > Water: *Skip hidden and
distant reflections*, on): each pond's water is measured with an occlusion query, and its reflection, the
whole scene drawn again, is not redrawn while that water is behind other geometry or off screen, and only
every 4th frame when it is far away. **The cloud dome over the water** (b52) was the see-through water
writing no depth; it now writes its depth in a second pass pushed back a little, so effects just under
the surface still show (eels, the raft's wake) but domes and sky drawn later don't cover it.

**Bosses keep the HUD out**: while a boss meter shows or the boss camera is on (the intro jaguar, St.
Claire...), the HUD no longer slides away. **Mini-game scores** (butterflies, the native games) never idle
out. **In cutscenes** the HUD is left to the game (forcing it out there made it fade in and out).

**New items and moves** show in the game's own box, as in the original (the item's picture, the whole text),
with the **pickup jingle**, which now plays: the game refuses sounds while a dialog or the shop holds
effects, so the jingle waits until they play again (HUD > *New items and moves in the game's own box*).

**Texts on screen**: tighter lines and gaps; a tip stays at least 2 s plus 0.07 s a letter (long ones
longer, HUD > Reading time per letter); icons centred on the text; drawn under the F1 menu and never over
the pause book; the speed and zoom notes 40 px lower (they met the canteen gauge). The tips name the keys
more simply ("arrows", "middle mouse") and offer the other way where there is one ("or hold [middle mouse]
and move the mouse" for the hands).

**Underwater look**: not in the underwater levels (Harry's "swimufo": they have their own look; the blur
made the whole level murky). **Under quicksand** the camera gets the same look in a deep murky brown.
**The muffle stays when Harry is hit under water** (an eel's shock, knocked back).

**Camera**: *Same camera distance everywhere* (Gameplay > Camera, on, 14 units): the game set its own per
area and camera volume, so the camera jumped from close to far; the zoom keys multiply it, now 0.25x to 4x.

**Developer**: *Full bright* (like mat_fullbright 1: every surface's texture at full brightness, no baked
light, light maps or shading; the command file's "fullbright"). *Test the texts on screen*: every row of the
game's hint table (hints, area names, exits, captions, item boxes) shown as the game would, and every
Expanded Edition tip. Hidden noclip also makes enemies already chasing Harry let go.

**The debug box** has a water wing: three ponds of the game's hi-res water (two side by side with a wall
between them, one far at the back), a shallow wading strip and a ledge to look down from.

## 0.52.0

**The settings, sorted.** The launcher and the F1 menu have two new tabs and every tab is in sections:
**Display** (Screen, Camera, View distance), **HUD** (the HUD, counters, texts on screen), **Graphics**
(Anti-aliasing and filtering, Lighting and shadows, Post-processing, Water: every water option together,
Scenery, Natural motion, Character physics, Texture packs), **Controls** (Keys, Mouse, Gamepad, then the
movement keys, items, menus and swimming), **Audio** (volume, effects, reverb, music) and **System**
(Startup, Window, menu and keys, Cutscenes, Mods, Memory, logs and developer tools). The splash picture
at launch is in System > Startup now (it was only in the ini).

**Texts at the bottom centre.** The tips join the area names at the bottom centre (HUD > Where tips show;
under the hearts is still there), in their own reddish ink. From the bottom up: **cinematic text**
("24 hours earlier...", "To be continued...", and anything the game shows during a cutscene, in its own
cool white), "To <level>", the area's name, then the tips; stacked so they never overlap, each easing to its
place as the others come and go. **Everything about them is configurable** (F1 > HUD > Texts on screen):
size, ink, edge colour and time for each kind, and for the stack its place, the gap between texts, the
widest line, the font (the journal hand or plain), the edge thickness and a dark backdrop. *Preview the
texts* shows one of each at once.

**Icons beside hints.** The icon the game's hint box shows (raft, sling, TNT, torch, gas mask, pickaxes,
canteen...) is drawn beside the hint, and for the moves the game's own **unused icons**: Heroic Dash's
boot, Rising Strike's and Smash Strike's fists (`icon_inv_superrun`, `_risingstrike`, `_downsmash`: in its
files, never shown; its boxes use small map-goal versions). Hints about an item or a move with no icon in
their box get theirs ("Press Shift repeatedly to run over those hot coals!", "Hold to refill Canteen!"...).

**Pickup jingle for every new item and move.** The game has one ("jingle"), played only when you get the
canteen. It now plays with the raft, pickaxes, TNT, gas mask, Heroic Dash and Dive, Rising Strike and the
shaman's moves too (HUD > Pickup jingle).

**Water.** *Less repetitive water* works on NVIDIA: the solid blue came from the second read's coordinates
being worked out in the pixel shader (a dependent texture read). Both reads now take their coordinates from
the vertex shader (your test: normal), and that is the default again. **Waves on clear water** no longer
cancel the clarity: only the waves past the water's constant small ripples count, capped (*Waves on clear
water*, 0.35). Water clarity and the waves apply live.

## 0.51.0

**Restart the game** (bottom of the F1 menu): saves the settings, closes the game and opens it again at
once, for the settings marked *restart*. The new copy waits for the old one to be gone (the game allows
one at a time).

**"To <level>" under the area name.** The game's exit text ("To Flooded Courtyard") is now at the bottom
centre with the area names, a few pixels under the name's line, smaller, in its own colour (F1 > HUD >
How the tips look: "To <level>" ink; `[HUD] ExitColor`).

**Water.** *Less repetitive water* is now **off by default and marked experimental**: both double reads
still come out solid blue on NVIDIA with the Vulkan renderer. A fourth choice, *Two scales, vertex
coordinates (test)*, reads the second layer from coordinates the vertex shader works out (no dependent
texture read), to tell whether that is what NVIDIA trips on. **See-through water keeps its waves**: where
the surface is stirred (waves, ripples, wakes, splashes) it turns opaque again by how steep it is (*Waves
show on clear water*, 4; `[Graphics] WaterWaves`). **Effects under the water show through it**: the
see-through water writes no depth, so what is drawn after it under the surface (the eels', the raft's
wake, splashes) is no longer hidden behind it (`[Graphics] WaterShowUnder`, on).

**Cutscenes use the original field of view** works: scripted scenes that never ask the cutscene
director (the plane cockpit's opening, among others) were missed; a camera framed wider than 4:3 (the
game's cutscene letterbox) now counts as a cutscene too, and switching the option applies at once.

**Noclip: immortal and hidden** (F1, Developer: under Noclip): while flying, Harry takes no damage and
enemies don't see him; each can be switched off to fly as before.

## 0.50.0

**Water: the solid blue was the "less repetitive" texture.** Off, the water is right again (your test), so
the culprit is the 0.43 double read of the texture layer: its coordinates were pushed about by the
wave normal, and on NVIDIA with DXVK the water came out in the normal's own colour (solid blue with
noise). The layer is now read twice at two fixed scales, with nothing taken from the wave normal and
every shader register written whole (Graphics > Less repetitive water texture: Two scales, the
default; Wave-pushed is the 0.43 one, for comparison; Off reads it once). The texture layer is 1024 by
default again. **Reflections redraw every frame** by default (Water reflection updates).

**See-through water** (Graphics > Water clarity, 0.35): looking down, hi-res water lets through what is
under it, the riverbed, Harry's legs, fish, eels and wakes under the surface; at a glancing angle it
stays a mirror. 0 = opaque, as before.

**Harry stirs the water** (Graphics): his hands make ripples on hi-res water where they hit it at speed
(a punch, waving them), and his feet in a kick (walking keeps the game's own splashes).

**Underwater look whatever Harry does**: the camera counts as under the water whenever it is below a
water surface over it (up to 40 units down), wading with the camera pulled under him included; not
only while he swims.

**Tips.** **An area's name** (as you enter a level or a part of it) shows at the bottom centre like the
game's, darker, for its own time. **No more stuck tips**: the same tip again within 30 s is dropped (the
game asked for some over and over). **No white copy over the pause book**: with a menu open the notes
wait. **How the tips look** (F1 > HUD): tip size, ink and edge colours; area name size and colour.
The old hint boxes are still the other choice (Tips as HUD notes off).

**Status panel**: one switch, the panel with Harry's rows ("with Harry" folded into it).



**Water: the solid blue water, again.** 0.48 turned DXVK's descriptor heap off, and the water was still
solid blue. 0.44 was fine and 0.45 made the water's texture layer 1024 by default, so the layer is back
at the game's 64 (Graphics > Water texture layer: 1024 is still a choice; a 1024 saved by 0.45-0.48 is put back to
64 once). The 0.43 "less repetitive"
double read of the layer can now be switched off too (Graphics > Less repetitive water texture,
[Graphics] WaterLayerMix), to tell which of the two it is if the blue comes back.

**Underwater look** (Graphics, on by default): with the camera under the water, the picture eases
into blue-green and murk: dimmer, less colour, a heavier vignette, more glow, no sun shafts, and the
far blurred (the cutscene depth of field focused on what is in front). The camera counts as under
when Harry is in the water (swimming, diving) and the camera is below a water surface over it.

**Heroic dive only when sprinting.** The game dives on Jump whenever the heroic button is held, and on
the modern keys that button is Run, so every running jump dived. Now a jump is a dive only while
Harry sprints (the Super Run, faster than his run); otherwise it's a plain jump. **Heroic dive key**
(Controls > Special moves, T by default): the dive on one key, from standing or running, without
sprinting. Hold Jump for the dive is now off by default and works only while sprinting.

**Map Editor: every object of the game.** **Tools > Game objects** (Ctrl+Shift+O): every level of the game
(story, unused, the Xbox prototype's) and every object in it: characters, enemies, platforms, triggers,
cameras, effects, pickups, props; filtered by class or name. Pick one and place it in front of the
camera (double-click), or where it stands in its own level (for a map built into that level in place).
**What comes with it**: alone; with what it's linked to (what it names, and the triggers, cameras
and markers near it that name it); or also with everything standing within a few units (the
crocodile's quicksand pit, an idol's marker). The build brings them all in with every resource they
need, and keeps their names, so their references to each other and their scripts still hold (a name
already taken in the level is changed, and the references among them with it). Placed as a point
entity "ptle_object" with "template" (level:object) and "bring" (alone / linked / a radius), so any map
can say it by hand too; the prototype's levels are "proto:#hash:...".
**Ready-made**: "ptle_croc_quicksand" (a crocodile in its quicksand pit: tested, Harry sinks in it) and
"ptle_treasure_idol" join the entity classes. tools/level/inventory/objects.exe lists any level's
objects (or every level's) with what each comes with.

## 0.48.0

**Water: the solid blue water on the Vulkan renderer, fixed.** On newer NVIDIA drivers DXVK 3.1 binds
textures through VK_EXT_descriptor_heap, and with it the hi-res water's pixel shader read the wave
normals (a vertex texture) where its texture layer should be: the water came out solid blue with
noise (RTX 3060, driver 610; native Direct3D 9 and other GPUs were fine). ptlefix's DXVK settings
(dxvk\ptlefix_dxvk.conf, now written at every start) turn the descriptor heap off; [Graphics]
DxvkDescriptorHeap=1 leaves it to DXVK. The water probe now records the shader the device really
has bound.

**Heroic dive: no hop before it.** Holding Jump is now decided in the jump's crouch, on the ground:
held for the hold time, Harry dives from the crouch; let go sooner, he jumps at once. Up to 0.47 the
plain jump started first and the dive came out of it in the air.

**Tips as HUD notes** (F1 > HUD, on by default): every tip, the Expanded Edition's and the game's own
hint boxes ("Hold [Crouch] to roll", the level's name), shows like the speed and camera notes: under
the hearts in the journal hand, with the keys as you bound them, one after another. **How long each
note stays**: Expanded Edition tips, the game's hints, the speed note, the camera zoom note and map
notes (a level's known problem) each have their own time.

**Title screen and splash** (F1 > System): the title screen is now a choice: the PC's, the Xbox
prototype's "Pitfall Harry", the PlayStation magazine demo's (the same title with a parrot, left unused
in the PC's files), the Wii version's (kept by the Wii import) or **your own picture**
(Game\mods\ports\title_custom.png, drawn into the game's title texture; title_custom / intro_custom
.mp4 or .avi replace the movies too). **The splash at launch** (the picture with the legal lines,
Data\Splash.arc) has the same choices ([System] Splash; splash_custom.png for your own). **Skip all
intros**: straight to the book menu at startup (the intro reel, the title movie and "Press ... to
begin" passed for you).

**Beta content.** **The mole fights**: in ptfextended he turns to Harry and throws while Harry is within
35 units, and a throw that lands knocks Harry down for a heart (the game's own damage call). The
dynamite itself isn't drawn yet (what spawns it in the mole's code isn't found), and his rescue
cutscene isn't in (cutscenes only run in the level they were made for). **More prototype pieces on
ptfextended's pads**: the falling icicle platform, the breakable pillar and the small flame geyser (on
an emitter of its own: nothing in the prototype shows it). **The save-point lever on a wall.** **Sound
test** (Launcher > Mods): every sound of the game by name, played in the launcher; the cut ones first
(the mole's lines and throws, the sounds only unused and developer levels carry).

**Fixes and smaller things.** **The debug box opens in the Map Editor** (File > Open a game map slot >
box: it opened as an empty room since 0.39; the name check compared "box.map" with "box").
**Pause takes a key of yours**: Esc always pauses (greyed: the game checks only Esc and uses it as Back in
its menus), and the second column now takes your own pause key, which presses Esc for you. **The
Advanced checkbox's help** says it also shows the Legacy tab (the original launcher's settings).

**Project.** This changelog (the README is now what the mod is and how to install it). **Automatic
regression runs** (tools/test/regress.sh): every level loaded in the game under Wine, crashes and load
times reported. **CI** (.github/workflows/build.yml): every push cross-compiles the four programs and
runs the native merge check.

## 0.47.0

**Campaigns: your own maps, linked by level exits, played one after another.** A campaign is a
folder of maps (Game\mods\campaigns\<name>\, with campaign.ini: title, description, the start map and the order).
**Launcher > Maps and levels > Campaigns** lists them, checks them (every exit goes to a map that exists, to an
arrival point that exists; maps never reached are noted), makes a new one to start from (two rooms with a gate
each, linked both ways), opens a map in the Map Editor, and **Play** builds every map into the levels camp01..camp16
(mod pack "Campaign", so your own map slots are never touched) and starts the game in the first. **Level exits**:
a trigger_changelevel brush (Map Editor: Tools > Make level exit) names the map it goes to ("map": another map of the
campaign, a slot u01.., or a game level such as a04) and where Harry arrives there ("spawn": an
info_teleport_destination's name); walking into it loads that map with Harry at that point. Exits work in a
campaign, in the map slots, and in a build into a game level (a04 can now lead to your map and back). **Game
objects in builds**: 20 of the game's objects (scorpion, shaman, vine, ladder, platform, monkeys, porcupine, natives,
leech, Bernard, snow bowler, the cut Mole and save-point lever, ...) are point entities in the Map Editor (ptle_*,
or any object of any level by its "template" key, "a04:YoYoMonkey02") and are brought into the built level with
everything they need; the scorpion attacks. **"0 - evan" builds too**: its world model carries a skeleton between the
model and its vertex ranges, now kept as it is (the merge check: 86 of 86 levels). The campaign maps show their
names in the status panel ("camp01  Campaign map 1").

## 0.46.0

**Map Editor: building into the game's levels made dependable.** **Water**: func_water brushes become
the level's own water (the game's wave surface, reflections and swimming; tested in a04), replaced on every build like
the brushes. **Undo the last build** (Map menu): each build keeps the edited copy from before it ("Edited
<level>\before the last build"), and Undo puts it back. **Nothing broken is saved**: every build is read back the
way the game reads it (the model to its last byte, its vertex numbering and collision, the level file) before
anything is written, and the saved copy is opened again after; a failure says what and leaves the copy as it was. The
build first runs the map check (errors are reported; brushes the check calls broken are left out) and lists the
entities it doesn't take (lights do light the new faces). **Faces past the level's edge are solid too**: the level's
collision space grows to hold them (it was: drawn but not solid). Checked by building a test map into every level
of the game (85 of 86 take it; the prototype's "0 - evan" has a skeleton in its world): tools/level/inventory/merge_all.sh
is that check, natively, for the next changes.

## 0.45.0

**Map Editor: build into the game's own levels.** With a game level under the map (File > Game
levels), **Map > Build into <level>** (Ctrl+F7) makes your brushes part of that level, where you placed them: drawn
with the level's own textures and baked-style light, solid to Harry (tested in a04, the Altar of Huitaca: a rock wall
built across the path stops him), and saved as the level's edited copy, Game\mods\packs\Edited <level>, which the
game loads instead of its own (on and off in the launcher's Mods). Nothing else of the level changes: its objects,
scripts and story stay, and object edits made in the level studio are kept. The brushes go into the level's world
model (into its nearest culling groups, in the level's own vertex layout) and their faces into the level's own
collision tree; each build starts from the game's own level, so building again replaces the last one, and **Map >
Remove the edited copy** gives the game its own back. 84 of the 85 levels with a world model take it (the prototype's
"0 - evan" carries a skeleton). Materials the game makes see-through to Harry (foliage, hanging vines) are drawn but
not solid; the build names them. Water brushes and entities aren't taken yet. **ptfextended is its own map now**: a
plain field with a stone pad per piece of cut content, in rows in front of the start (the mole, the save point object,
the prototype's giant torch and lightning sparks), compiled like the Map Editor's maps on the test map's level; a new
find is one more line in its list (src/studio/extended.cpp) and gets a pad of its own. Build it again in the launcher
(Levels > Build ptfextended) to get the new map. **Water texture layer: 1024 by default** (the dark squares it showed
up to 0.41 came from the HUD's resizing, fixed in 0.42); "Original (64)" in the menu keeps the game's.

## 0.44.0

**ptfextended, a new level of its own with the game's cut content.** The launcher's Levels tab has
**Build ptfextended**: from your own game files it makes a debug map on the ruins of the developers' largest test
level ("0 - justin", 47508760, which stays as it is) and puts what the game cut around its start point, each piece
with everything it needs from its own level. **The mole**: a cut enemy, a miner (on Pierre's textures) who throws
dynamite; he is only in the unused Sled Run variant (s58b), where a cut cutscene (scene 59_1, "save the mole") and
his own voice lines (s58b_mole_talk, scene59_1moleline1-5) go with him, all brought along. He stood in his bind pose
outside s58b (its level script gave him his animation), so ptlefix now starts his throw animation. **The save point
object** (EISavePoint: a lever with circuit sparks; only in the test level "0 - jacobm"), and a **giant torch flame**
and **lightning sparks** that only the Xbox prototype's levels use. It is saved as the mod pack "PTF Extended"; in
the game: F1 > Tuning > Maps > **Play ptfextended**. ptlefix gives the game a level description for it (47508760's
sky, fog and music), places Harry at the start (a level under a new hash has none the game finds) and the status
panel names it. Found with new tools that list what only the unused and prototype levels have
(tools/level/inventory). **Level studio**: an object whose index gave a zero vector for its position now uses the
one after its name (s58b's mole: moving him wrote his rotation).

## 0.43.0

**Ice picks on the movement keys**: on the Xbox each pick had its own stick, which on the
PC became WASD for one hand and the arrow keys for the other, while turning the camera with the mouse swung
the right pick too. Now the movement keys (or the left stick) drive whichever pick is next, a full push and
let go per stroke, and the mouse leaves the picks alone (a hint says so the first time). **Heroic dive only
by holding Jump** (HeroicHold above 0): the game's own dive (Jump with the heroic button held, which the
modern keys' sprint triggers, or Jump while super-running) is now a plain jump, so a tap of Space never
dives. **Less repetitive water**: the hi-res water shader samples its texture layer twice, at two scales
and slightly rotated, and the waves bend the lookup, so the tiling no longer lines up. **Harry's hair**
jiggles about half as much. **Nicole's chest** no longer sinks inward while jumping and falling (half the
travel in the air, a tighter inward limit). **Sling waist**: walking sideways while aiming, the hips now turn
at most 50 degrees from the chest (was 65), a twist that read as a broken waist. **Dynamite fuse** casts a brighter,
wider light while held. (The sprint-in-the-air speed boost is AirDash, intended: [Movement] AirDash.)

## 0.42.0

**The dark squares on hi-res water, found and fixed**: they came with the HUD. The water's
texture layer is drawn by the game's 2D code as a grid of 256 x 256 tiles; the HUD's own resizing
(HudCorners / Hud43) took the layer's first tile, drawn where the hearts sit on screen, for a HUD piece and
moved and shrank it, so the top-left corner of the layer was left dark and the dark L repeated across the
water with the texture whenever the HUD was out (any renderer; found with a Direct3D trace of one frame under
Wine, where it reproduced). Hiding the HUD (F10) also skipped the layer. The HUD now leaves draws into the
game's render surfaces alone. **17 more unused levels**: the developers' own test levels and their names,
from the game's own level table (levels.qdp: "0 - justin" is the big unnamed one, "0 - evan" the
prototype's level with falling leaves, "0 - mike", "0-sound", "0-stanBeasts"...), 39 unused levels in all;
the Xbox prototype's levels show the game's titles too (no more "?", which also tripped an ImGui ID
error in that list). **Map Editor: a sky for your map** (Map tab: the jungle's, El Dorado's, the Crash
Site's, Ancient El Dorado's, b63's, the Sled Run's, or none for caves). **Launcher**: the Legacy tab only
shows with the Advanced box ticked (always without ptlefix).

## 0.41.0

**The water probe shows the dark squares' source**: the 0.39 probe's dump of the water's texture
layer has a dark L in its top-left corner, the layer tiled across the water as the squares; only the part
of a raised layer past the game's 64x64 corner is hit, as a depth test against what the screen's corner
held would do (the 0.40 fix gives the layer a cleared depth buffer of its own). **Frame drops near water on Direct3D
9**: every water surface in view draws the scene again for its reflection (15,000-22,000 draws a frame in
the Underground River against 3,000 elsewhere, which native Direct3D 9 pays for in driver time); [Graphics]
WaterReflectionRate (F1 > Graphics > Water reflection updates) redraws them every other frame, taking
turns, while the frame rate is below its limit (Auto, the default), always, or never; the trace says how
many reflection passes and draws each second had. **The status panel says what the level is**: retail
(story level, minigame, the test map), unused, the Xbox prototype's version, a new map, and whether a
modded copy of it is loaded. **Water in your own maps**: func_water brushes become the game's water (the
Jungle Valley's, with what it needs copied into the map); File > New (a room with a pond of water) in the
Map Editor, or tools/mapc/examples/pond.map. **Map Editor: the game's textures in the 3D view** (T), on your
brushes and on a game level under the map with its baked light; the level sits a hair behind your
brushes where they lie on its ground (no more stripes).

## 0.40.0

**Water: the dark squares on hi-res water** (native Direct3D 9, sometimes DXVK), most likely: the
water's texture layer is one of the game's small render surfaces, drawn mid-frame with the back buffer's
depth buffer. At the game's 64x64 that only touched the screen's top-left corner (mostly sky); a raised
layer ([Graphics] WaterTextureSize 128..1024) reached into the scene's depth, and its draws failed wherever
rocks and trees stood, leaving holes that repeat across the water with the texture. The game's render
surfaces (the texture layer and the character shadows) now get a depth buffer of their own, cleared each
time one is drawn, so WaterTextureSize and ShadowResolution are safe at any size; the water probe says in the
log when it is asked for. **Debug views last one session** (0.38 kept a grey world in the ini, which looked like
broken water and textures) and show a red DEBUG VIEW label at the top while on. **PTLE Map Editor**: **the game's own levels** (all 51 of the story, the unused
ones, the Xbox prototype's) can lie under a map, to scale and in place, to build over: its world in the 3D
view (seen in from outside), its outline in the 2D views, its objects as named dots; File > Game levels or
Ctrl+Shift+L, or Start a new map over it (the start point goes where the level's is); the map remembers the
level. Every game map slot opens (an empty one as a new room saved into it, the debug box from its built-in
map). **The 3D view drags the selection** (over the floor, or in a wall's plane) and **WASD keep flying while
a mouse button is held**, so a dragged selection can be carried; Alt+click picks a face's material, Alt+right
click applies the current one. A **Vertices tool** (Shift+V: drag corners, the brush is rebuilt around them),
**stairs** and **arch** block shapes, a **Transform dialog** (Ctrl+M: exact move, rotation, scale), select
by material or class, a Keys and mouse window (F1), and the game's own icon.

## 0.39.0

**PTLE Map Editor**: a full editor for new maps in its own window (PTLE Map Editor.exe, also
opened from the launcher's New maps tab), laid out like Hammer: a 3D view (solid, coloured by material, a
free camera) and top, front and side views, with Select (pick, box-select, move, resize, Shift+drag to copy),
Block (box, ramp, cylinder, pyramid), Entity, Clip and Faces tools; carve, hollow, rotate, flip, snap to
grid, groups (func_group / func_detail), hide / unhide, copy and paste as .map text (to and from TrenchBroom
or J.A.C.K.), texture lock, a material browser, an entity list with every key, an undo history, a map check
with fixes (broken or duplicate brushes, unknown materials, a missing, buried or floating start point), a
build check, and Run in the game (into a slot, the game starts in it). Built to keep work: saves are
written whole and swapped in (the old file kept as .bak), autosaves every 3 minutes and on losing focus,
recovery of those after a crash, an emergency save if the editor itself fails, a prompt before unsaved work
goes, a warning when another program changes the file, and damaged maps open with the broken brushes left
out and listed. The geometry core (tests/editor_tests.cpp: 100 checks) runs natively. **Brushes computed
under Direct3D are exact again**: Direct3D 9 drops the FPU to single precision, so brush corners built in
the game (F1 > Maps) and in the launcher were up to 1/32 of a unit off; the map core keeps double
precision now. **Water: dark rectangles repeating across hi-res water** (Underground Dam): the water's
texture layer (its own textures tiled into a small texture) was enlarged with the reflection's setting,
and on some machines parts of the bigger one were never drawn; it keeps the game's 64x64 unless [Graphics]
WaterTextureSize (F1 > Graphics > Water texture layer) asks for more. **Sling walk probe**: it now says
when it turns on (and whether the sling walk and its legs are on) and logs the walk itself 4 times a second
with whether the legs ran, so an empty probe is no longer a mystery.

## 0.38.4

**Dark squares on the water: fixed.** On hi-res water a ripple (Harry's wake, the raft's bow
wave, the eels, every splash) is a quad drawn into the wave simulation, and its texture is blank: every
splash dug a flat square pit, two or three cells wide on the fine wave grids, and the ripples the eels keep
in place dug them deeper. Splashes now have a smooth round shape that rings out as waves, 1.5 units wide
by default ([Graphics] WaterSplash, F1 > Graphics, 0 = the game's), at least 12 cells of the grid so they
stay round. **The wave simulation reads its cells at their centres** (it read them at their corners, so
which neighbour a cell saw depended on the GPU's rounding and a checkerboard grew where the water moved)
and **computes its normals in full precision** (on the fine grids they fell below 16-bit range: still water
could turn black on GPUs that honour the "half" hint). **Eels and raft keep their ripples**: the game's
hi-res water only drops one listed ripple per tick, and a creator steering the listed copy moved nothing
visible while its stand-in aged out; the stand-in now comes first. **Shaded water is no longer pitch
black**: the water's light map multiplied it down to black under bridges and in shadow (raft bowling's
pool), with only the glint and reflection showing; it keeps a floor now, like the original water, and
there is no glint in its shadows. **Sling walk: the waist no longer twists past 65 degrees.** The probe
showed the aim's stance already has the hips turned 47 degrees from the chest, and the turn towards the
step came on top of it (91 degrees walking diagonally); the legs' turn now counts from the stance, and
whether he walks forwards or backs off is chosen to keep the hips near it (sideways to his right he backs
off, to his left he walks on), with the step's direction smoothed over a tenth of a second (wall slides
flipped it) and the walk held at a slow creep (a light stick push faded it in and out). Fading in and out
blends the legs' rotations properly instead of element by element (half-blended legs came out skewed).
**Probes**: F1 > Gameplay > Testing **Sling walk probe log** ([Debug] SlingProbe=1: speed, step angle,
forwards or backwards, the legs' turn, the waist's twist before and after, 10 times a second) and **Probe
the water** ([Debug] WaterProbe=1: 4 seconds of every water patch, ripple calls by caller and whether they
were found, and one frame's water draws with their textures written as ptlefix_probe_water_*.bmp).

## 0.38.3

**Walking with the sling: forward and back were swapped** (his facing was read from the wrong
side of his matrix): the legs walked backwards going forward. **The arms no longer swing** while he walks
aiming: the aim's animation blends the cut sling walk in by his speed, so for it he now stands still
and only the legs walk. **The waist no longer breaks**: when the legs turn towards a sideways step
(now up to 55 degrees), the lower spine turns two thirds and one third of the way, a twist from the
hips up instead of a kink at the belt.

## 0.38.2

**The camera stuck inside Harry: found with the camera probe.** The game's camera collision
pulls the camera in by shortening its distance (to 0.1 when boxed in, in the debug box's corners) and
lets it out again by itself; the zoom code took that short value as the camera's distance for good, so
the camera stayed inside Harry looking straight down and the zoom keys scaled 0.1. Distances under 3
units are now the collision's: left to the game while they change, the setting kept, and once the
pull-in settles (0.6 s) or a zoom key is pressed the setting comes back (the collision pulls in again
if the wall is still there). The camera probe logs these pull-ins. **The HUD comes out on damage and
healing** ([HUD] ShowOnHealth, Display tab): while it slides away when idle, losing or gaining health
(a hit, the canteen, a heart) brings the whole HUD out for the hide delay. **Shooting while walking
with the sling**: walking played the cut sling walk's animations on the whole body: the arms swung
about instead of holding the aim, and the aim's charge and shot animations, which the shot waits for,
never played, so he could not shoot while walking. The aim's own animation now keeps playing while he
walks (the upper body aims, charges and shoots) with his walk cycle on the legs (SlingWalkLegs; off:
the old sling walk animations). **See-through AO**: confirmed gone (0.38.1).

## 0.38.1

**Probes for the two open problems** (F1 > Gameplay > Testing). **Probe the AO** records one
frame: every projection, render target, depth buffer, clear and see-through draw that bears on the
ambient occlusion, where its pass ran and with what (projection, depth source, mask), and the values
down the screen's centre, into ptlefix.log (aoprobe), with three pictures next to it:
ptlefix_probe_depth.bmp (the depth as distance), ptlefix_probe_mask.bmp (the see-through mask),
ptlefix_probe_ao.bmp (the occlusion before the blur); [Debug] AOProbe=1 does the same from outside.
**Camera probe log** ([Debug] CameraProbe=1) logs the follow camera 4 times a second (which camera
drew the view and why, the eye and its distance from Harry's chest, distances wanted / current /
base, zoom, pitch, yaw, the wall test), every frame marked CLOSE when the camera comes within 3 units
of Harry. **See-through AO, found with the probe**: the sky and its clouds are drawn first (with a far
projection) and were counted as see-through in front of characters drawn later; they no longer count,
and any opaque surface drawn after a see-through one now erases it from the mask where it lands in
front. **Advanced makes the launcher verbose**: besides the Advanced tab, the Display, Graphics,
Controls and System tabs end with every setting of their part, exact values and explanations; the
Advanced tab also lists every setting the game reads that the ini doesn't have yet (243 in all), as
not set, with what it does.

## 0.38.0

**Ambient occlusion: the "transparent" seam on characters fixed.** With MSAA and the depth
resolve (DXVK on NVIDIA tells the GPU is AMD's for it), the see-through mask that keeps occlusion off
waterfalls and smoke was drawn without a depth test, so the sky and clouds behind a character counted
as being in front of it: above the horizon line his occlusion was gone, below it there, a hard line
across the face and body that moved with the horizon. The mask is now drawn multisampled against the
game's own depth buffer and resolved before the pass. **Debug mode** (F1 > Gameplay > Testing, next to
test mode; [Debug] DebugView): developer views: the world plain grey (textures off, baked light kept,
cut-outs keep their shape), ambient occlusion only, AO on the grey world, the depth the AO reads as
stripes, wireframe. **Camera stuck close to Harry**: the look-up camera's wall test also hit the
ground right under the low camera and pulled it into Harry; it is now tested a little above the boom
with a thinner sphere. Look-up also ends at once when the follow camera stops running (another camera
took over) or a zoom key is pressed, so the zoom keys always work. **Aiming the sling while walking in
any direction**: the legs used the forward walk whatever the direction; the pelvis and legs now turn
towards the step (up to 70 degrees, the waist twisting like a strafing walk), and steps behind him use
the walk backwards. **Launcher**: Maps and Levels are one tab (Maps and levels: the level studio and
the new-map editor); the **Advanced** box in the footer shows an Advanced tab with every setting of
ptlefix.ini, the hidden ones too (tuning values, debug and test switches, per-map overrides), filterable,
each with its explanation, saved at once; on the first start the refresh rate is set to the most the
monitor offers at the desktop resolution.

## 0.37.1

**The camera stuck low and close to Harry**: looking up (the low camera under his chest)
lasted as long as the mouse moved at all, so with mouse look it never ended, the camera stayed low and
near Harry and the zoom keys did nothing. It now lasts while the view is pushed up and CameraHold
seconds after, then levels off; a zoom key, a load or a cutscene ends it at once. In tight places
(inside the plane wreck) it no longer pulls the camera into Harry: with no room behind him the game's own
camera is used. **Ambient occlusion seams on characters (cutscenes)**: started over from 0.32's
occlusion. The seams came from each of a character's flat faces getting its own occlusion, with hard
lines along the edges between faces (worst in cutscene close-ups, faces and bodies cut across); the
surface direction is now measured across several pixels and turns smoothly over those edges. 0.33's
changes that left pixels unoccluded (steep parts counted as outlines, the fallback on outlines) are gone:
only outline pixels with no matching neighbour at all take their own distance's occlusion, which keeps
the half-resolution blocks off outlines. Harry's shadow no longer cuts the occlusion off his legs (0.37.0).

## 0.37.0

**Level studio** (launcher > Levels): every level of the game, the 51 of the story, the 22
unused ones and the Xbox prototype's 70, opened in a 3D view (its world model, the objects as coloured
markers by kind) with a list of its objects. Objects are picked in the view or the list, moved (Ctrl+drag
or typed), duplicated and removed, and brought in from any other level, lights included, with every
resource they need from their level (model, animations, scripts, sounds, textures). The Scripts tab shows
the level's scripts as the game's commands (1043 named functions), editable and put back together. Check
and repair lists what keeps a level from playing right (kinds of objects the game skips, resources the
objects need that the level lacks, brought in from the game's files with one button, no start point, what
the in-game repair left out) and starts the in-game repair. Changes are saved to a copy, never over the
game's files: a mod pack, Game\mods\packs\Edited <level> (for a prototype level
mods\ports\proto\<hash>-edit), which the game loads instead; Play it starts the game straight in the
level. The prototype's packed datasets are unpacked for it. **Repair and load** (F1 > Gameplay > Maps,
unused and prototype levels): the game loads the level; when it crashes, the object being read or run is
noted (Game\mods\repair) and left out, a second object of the same kind leaves the whole kind out, and the
game starts itself again straight into the level, until it loads and stays up a minute (12 tries at most).
What was left out is listed there with Put them back. Notes are only made by a repair run. **Known
problems are told**: the levels testing found still not right (a few prototype levels that may crash in
play, two that did not finish loading, four that load too slowly to finish testing, one that stays on a
black screen, the unused 050bf177) are marked (!) in F1 > Gameplay > Maps with the problem written under
them, and loading one writes "KNOWN PROBLEM" to ptlefix.log and shows it on screen once the level is up. **Unused and
prototype levels that crashed** (all 70 prototype levels were booted; 51 loaded, the rest crashed or
hung): 0-derek (be1eae73) crashed after a few seconds on a particle emitter whose
far particle type is leftover memory (it now uses its near type); most prototype levels crashed as they
started on cinematics whose data is laid out another way in the prototype (a cinematic missing from its
level's data now does nothing), and some crashed in the physics overlap tracker on an object that
was already gone (it is now ignored). **Ambient occlusion seams on characters**: the see-through mask that
keeps occlusion off waterfalls and smoke counted Harry's shadow (drawn with plain alpha blending, before
he is drawn) and cut the occlusion off over his legs in its shape; the mask now counts the light a draw
adds (shadows add none) and only draws in front of the scene. The blur no longer stops at every edge
between two of a character's faces (hard lines across the chest and shoulders), and pixels whose normal
can't be told (steep parts of characters) take the direction to the camera instead of no occlusion. The
torch light's shadow steps are soft, and the torch light is off in cutscenes. **Looking up**: the camera
drops under a pivot at Harry's chest and moves in as it tips back (never closer than 4.5 units, pulled in
front of walls), so he stays in the frame while the view looks up. **Test mode** (F1 > Gameplay > Testing,
[Debug] TestMode): the heavy graphics additions (ambient occlusion, post effects, anti-aliasing, torch
light, water, draw distance, body physics) are off except the ones ticked to keep, for speed while one
thing is tested; the player's own settings are kept and saved. **The debug box is the test ground**: Play
the debug box is first in Testing, and "Start the game in the debug box" ([Debug] BootMap=box) starts
every game in it. Test commands: `testmode off|<features>`.

## 0.36.0

**Item wheel on Tab + W A S D**: while Toggle Item is held, W A S D are the item
directions like the arrows (a tap takes out that slot's item, held half a second opens the item
wheel); the keys are set in F1 > Controls > Item wheel ([Controls] ItemWheelKeys, ItemWheelUp ..
Right), and Harry does not walk with them while Tab is down. The tip after the gas mask names them.
**Walking legs while aiming the sling**: Harry's own walk cycle (recorded from the game: each leg
bone relative to the pelvis, tools/legs) plays on his legs while he walks with the sling up, paced by
the distance he covers and backwards when he backs up; the upper body keeps the aim ([Controls]
SlingWalkLegs). **Looking up keeps Harry in the picture**: past the camera's lowest point the view
rises only as far as keeps his head and chest above the bottom edge, and his head looks up with it
(0.35.1 framed him out). **Camera zoom after a map load**: the game turns the camera's position back
into an orbit distance after a load and when cameras hand over; that zoomed distance was zoomed again
each time, so the camera crept in until Z / X reset it. Distances the game derives from the camera's
position, or copies from another (zoomed) camera, no longer become the base. **Dynamite fuse light**:
a faint, crackling yellow-white light at the fuse while Harry holds a lit stick (with the torch light
setting). **Torch light and AO camera**: the world's projection is uploaded several times a frame;
each upload threw away the view matrix, so at the moment the AO pass ran there was never one, and the
torch light, the fuse light and the screen-space debug views did not draw on some systems. A
projection seen earlier in the frame now gets its view back, and the HUD's and menus' 3D windows no
longer count as the world's camera. **Level requests wait for a cutscene** (the F1 map loader, the
test commands): one made during a01's opening cockpit cutscene crashed the game (0x6478E8, also in
0.35.0); it now loads once the cutscene ends or is skipped. **HUD Scale** defaults to 0.65. **Debug**: F1 > Tuning > Testing
"Give everything" (every item, the canteen full, the heroic upgrades, full health); the test commands
`give` (the same), `objs <radius>` (instances near Harry) and `springs` (the spring view).

## 0.35.1

**The mod's HUD pieces follow the HUD size**: the status panel, Harry's lines, the FPS
counter and the timer now scale with [HUD] Scale and move and resize with their corner's settings,
like the game's hearts and item cross (text stays at least 9 px). **Water (canteen) meter**: it
showed mid-left, cut off from the hearts. Its bar is a skinned model whose bone offsets point at the
middle of the screen, so it was sized towards the bottom-left corner; skinned pieces with such
vague positions now go with the piece drawn just before them, and the canteen sits under the hearts
again at any HUD size. **Looking up**: the camera no longer widens its field of view when it comes
down to Harry's feet (the 0.32 "wider view looking up" is gone). At its lowest point, moving the
mouse or stick further up tilts the view up from where the camera is, up to nearly straight up,
without moving the camera or bringing it closer ([Controls] CameraLookUp=1, F1 > Controls "Look up
past the lowest point"); moving back down levels the view first, and it levels off by itself when
the follow camera takes over again. **Jiggle springs view**: the dots were drawn at Harry's feet
(the bone matrices are skinning matrices, so their translation is not the joint) and, with every
post effect off, not at all; they now sit on the hair, hat, backpack flap and sling. **Item wheel
tip**: once Harry has the gas mask, a tip shows that Tab + W A S D opens the item wheel and W A S D
picks the item for that slot (the gas mask is past the wheel's first row).

## 0.35.0

**Installer builder** (launcher > Installer): makes an installer of the game as it is kept, in
four steps. 1. What goes in: the launcher looks through the game folder and sorts it, with sizes: the
game, the upscaled voices and sound effects (a part of their own), the files beside the Game folder
(Start.exe, ReadMe), and what to leave out (exports, logs, frame and reflection dumps, the texture
cache, backup copies; the imported prototype levels optional). Only the Game folder is needed to
play: the game reads everything from there and needs no registry entry beyond the settings the
launcher writes. 2. Other versions: the Wii disc image and the Xbox prototype's zip, archived as they
are. 3. Look: the title, the suggested folder, the banner (the game's own from Start.exe, or a picture)
and the game's icon on Setup.exe. 4. Build: Setup.exe and a payload folder (zip64 archives,
Zstandard-compressed, which 7-Zip and WinZip read). **Setup** (PTLE Setup.exe) installs the parts
picked, makes the desktop and Start menu shortcuts and an Installed apps entry, and its uninstaller
removes only what it installed (saves, settings and mods made since stay unless asked). A 4.7 GB
test install became a 2.4 GB installer (exports and dumps left out) and installed byte for byte in 20
seconds. **The manual**: Expanded Edition Manual.pdf (tools/manual/make_manual.py), what the Expanded
Edition adds and how to use it, goes into the installer and the Start menu.

## 0.34.1

**Sound export without duplicates.** The game ships 214 sounds twice under different
hashes (a cutscene's copy of a voice line, "cine_78_harry_238f" next to "78_harry_238f", or one effect
under two names); the export now writes each sound once (1870 files instead of 2084) and lists the
others in sounds\duplicates.csv, and the import gives every copy the upscale of the one written. The
voices\ folder of exports up to 0.30 (every sample again, effects included, named by hash: the same
sounds as sounds\) is removed by the next sound export.

## 0.34.0

**Map editor, in the game and in the launcher.** F1 > Maps and the launcher's Maps tab are
the same editor: a top, front or side view of a map's blocks, ramps, lights and start point, where
blocks are added, dragged and resized on a grid (1 to 128 inches), with their top and side materials
picked from the test map's 49 (grass, dirt, rock walls, walkways, ice, the climbable crystal...),
undo / redo, and numbers for exact sizes. Maps are the new-map slots u01..u08 and the debug box, saved
as Game\mods\maps\<map>.map (Valve 220, which TrenchBroom opens too, so all three edit the same files).
In the game "Save and build" compiles the map at once and "Reload" loads it again with Harry kept where
he stands, so a change is seen in seconds; the launcher saves and checks it, and the game builds it
when it starts. Objects placed with F1 > Objects stay when the world is rebuilt. The compiler is the
C++ twin of tools/mapc (same bytes for the same map). Maps with a world of their own load the gym's
lean data plus what their objects need: the box and u-maps load in 3 to 6 s.
**Xbox prototype levels.** Launcher > Mods > From the Xbox prototype > "Import its levels" copies the
70 levels of the November 2003 build (from proto.zip as it is: its 323 MB datasets.arc is decoded as a
stream). F1 > Gameplay > Maps > "Load prototype version" plays one in place of the PC's until another
level loads. They load as they are: Hidden Temple, for one, is a stone corridor of vines where the PC's
is murky green water (65 of the 90 levels differ). Dev command: `proto m01`.
**Beta hunting, found:** the prototype has falling leaves (an `EIFallingLeaf` class, its two
characters, models and animations in its global data; the PC exe dropped the class), a
`Pillar_Chunk_206` model and an icicle platform the PC renamed; the PC added the breakable snowmen,
the snow cave-in and particle emitters in several levels. Harry's frozen sequence (states 125-128:
lifted, dropped, thawing) still works but nothing in the PC game starts it. The 0-derek level still
crashes. A map request made while a level loads waits for it.

## 0.33.2

**Debug box.** A small closed room of plain blocks for trying moves and features at a
high frame rate (about 40 fps where the gym's wide views ran at 2 to 5 in testing): steps of 8 to 48
inches, ramps of 15, 30 and 45 degrees, ledges of 64, 96 and 128, two pillars, a climbable crystal
wall, a low box and a tall block with crates leading up. It loads in about 4 s (the gym takes 20).
Book menu > Options > Expanded Edition > PLAY DEBUG BOX, F1 > Tuning > Play the debug box, or the dev
command `map box`. It is built into dinput8.dll (its source map: `tools/mapc/examples/make_box.py`);
`tools/mapc/mapc.py <map> <Game> --name box` compiles your own map in its place, a level of its own
next to the gym. A map request made
while a level is loading now waits for it instead of crashing.

## 0.33.1

**Walking while aiming the sling.** The game cut the sling walk (already in the Nov 2003
Xbox prototype: its logic is an empty function), but its animations and the function that plays them
are still there. While aiming, the movement keys now walk (camera-relative, strafing included) and the
mouse aims: walls stop Harry (the world's own sphere cast), he follows slopes and steps, walking off an
edge drops him, and the sling walk's animation plays meanwhile ([Controls] SlingWalk=1, SlingWalkSpeed 9;
run is 22).

## 0.33.0 (round 3 of the playthrough notes)

**Gas mask (and every item past the first row): fixed.**
The item swap screen ("Map which item to...", hold Toggle Item + a direction) moves its selection
only with Toggle Item + Left/Right/Up/Down in the port's button table, so on a keyboard only the
canteen, the sling and the torch could be picked. WASD and the arrows now move it, Esc is Back, and
holding a quick item key (1-4) opens it for that slot (they only tapped before). **Space at startup:
fixed.** The skip key also ended the title screen's own movies (the "Press Enter" screen and the
trailer behind it), after which the title stopped answering; those are left to the game, and one
press skips one logo movie. **Ambient occlusion**: no more dark specks and half-resolution blocks on
characters' outlines (a degenerate normal turned NaN; pixels with no matching neighbour took the
background's occlusion), and waterfalls, smoke and glass no longer show the occlusion of what is
behind them (blended draws are redrawn into a coverage mask the AO fades out by). **Torch light**:
the torch Harry holds lights what is near it and casts flickering shadows, from the depth buffer
([Graphics] TorchLight, TorchStrength, TorchRadius, TorchShadow). **Raft and eels on hi-res water**:
the raft's bow wave and other ripples their creator steers by id after making them had nothing to
steer (hi-res water deletes ripples at once); every ripple now has a stand-in that the game can still
find and move, and it leaves a trail of splashes. **Pink pixel noise**: replacement textures whose
file has fewer mip levels than it says were created with the missing levels uninitialised; only the
levels the file holds are made now. **Heroic dive on a held Jump**: hold Jump from the ground and the
jump becomes the heroic dive (the Run + Jump leap); a tap stays a jump ([Movement] HeroicHold, 0.22 s).
**Unused levels**: F1 > Tuning > Maps lists 39 levels (22 up to 0.41) that ship in the files but no script loads:
development versions (a03b, s01a, c01a, b01a, s58b, m01a, a02b, b52a, a202b; names found by their
CRC32) and unnamed ones by hash, like 47508760, jungle ruins with plane wreckage. Not done: walking
while aiming the sling (the port removed the sling walk) and more cloth divisions (the cloth and web
meshes come from the models, so it needs new models).

## 0.32.0 (round 2 of the playthrough notes)

**HUD size and visibility.** [HUD] Scale (default
0.45) shrinks the hearts, the item cross and the counters, each towards its own corner, and
TopLeft .. BottomCentre give every corner its own size and position (F1 > Display > HUD layout).
AutoHide=1 (default) uses the game's own HUD option (the pause book's "HUD", which was off): idle
pieces slide away with their own animation and come back on damage, pickups and item changes;
HideDelay (4 s) replaces the game's 5 s. **Speed and camera notes in the HUD**: the mouse wheel's
notes now sit under the hearts in the journal hand, sized with the HUD and sliding in and out like
its pieces. **Camera**: free pitch stops a few degrees above Harry's feet (level with them, the
camera sat in the floor), and the wider view looking up ramps from 25 degrees down to level (replaced
in 0.35.1 by tilting the view up). The status panel has a CAMERA row (pitch, FOV, look-up part). **Sling with the mouse**: while aiming
(the shoulder view with the cross-hair) the mouse turns and raises the aim directly, at its own
sensitivity ([Controls] SlingMouse=1, SlingSens), and the mouse buttons work the sling without
holding the item key: hold the left button to charge, let go to shoot (Strike is the sling punch
there). Throwing works the same. Walking while aiming is not in: the PC port removed the sling walk
and the aim's movement mode is a standing one (the ground move runs but moves nothing). **Mouse**:
vertical sensitivity of its own (MouseSensY), for the camera, Look, the sling and steering.
**Heroic moves in one key**: B = breakdance strike (crouch + the heroic button), G = rising kick
(charged strike + jump); both rebindable in F1 > Controls. **Body motion**: the chest, belly and
glute areas now follow the way a model faces in its bind pose (toes ahead of the ankles); a model
facing the other way had them on its back, which looked like an inverted chest.

## 0.31.0 (round 1 of the playthrough notes)

**Keys stuck after Alt-Tab: fixed.** DirectInput stops
reporting while the window is in the background, so a key held when it lost focus stayed down;
now nothing is down out of focus, and for a moment after coming back a key only counts if Windows
also says it is down. **Camera zooming in on jumps: fixed.** The camera distance setting scaled the
game's distance, remembered for whichever camera ran last; the follow camera and the jump's camera
take turns, so each jump scaled an already scaled distance again. It is kept per camera now.
**Reverb follows the sky**: a few times a second the view is measured (how much of its top half is
open sky or far distance, from two occlusion queries on the depth buffer, nothing waits on the GPU),
and under the open sky the map's room shrinks: less reverb, shorter, fewer early echoes ([Audio]
ReverbOpenSky=1; F1 > Audio shows the reading). **Under water**: the muffle now also covers levels
that start with Harry swimming under water (swimufo), and in mud or quicksand it starts only once his
head is under (it followed the sinking state from its first moment, which also muffled the music).
Forward now swims up instead of diving ([Controls] SwimInvert=0; 1 = the game's plane-like controls).
**Export: one folder for sounds and voices.** Data\Geb, exported up to 0.30 as "voices", is the PC
port's 16-bit copy of every sample, voices and effects alike, under the samples' hashes: the same
sounds as the "sound effects" folder. Now there is one export, sounds\voice and sounds\effects,
taken from those PCM copies (no ADPCM step), and every file's name ends with its sample's hash
(__1A2B3C4D), which the import goes by first. The IDs were right before too (the import matched
names, then hashes), the hash in the name just makes it certain. **Status panel** ([Display]
ShowStatus=1, F1 > Display): the level, Harry's state, speed (with a bar against run speed) and
position, the mods in use right now (textures drawn, hi-res sounds playing, music, movies, data,
resources) and the frame rate, in one labelled panel. **Hops**: the per-hop speed boost now defaults
to Half-Life 2's style, a fixed share of the run speed per chained hop ([Movement] HopBoostMode=1,
HopBoost=0.1; up to 1.0 in F1). **Noclip** puts Harry in his T-pose (his bind pose). **Chest physics**
no longer folds into the body: the lag may push the surface out freely but only a little inward.
**The launcher has the game's icon.**

## 0.30.0

**Esc goes Back in the book menus** (main menu and pause book; [Controls] EscBack=1): the
game's Back was the Run key (LShift). In the pause book that key now closes the book (the game's
EXIT), and the prompts at the bottom of the page show the swapped keys. **Tips that showed an empty
box: fixed.** Every tip after the first pointed at text that had already been freed (the hint box
kept the old pointer); the text now lives in a buffer that never moves. All 24 were checked on
screen, a few long ones were shortened, and the bunny-hop tip no longer says "hold Jump" unless
HoldToHop is on. **New tips for the alternative controls**: the double jump's redirect, the roll's
momentum, the cutscene skip key and the F1 / book settings, alongside the earlier ones (quick items,
mouse item use, throwing, sling aim, look, ice picks, vines, hanging, swimming, shield, walking,
camera keys). **Flowing water keeps hi-res water.** Root cause: with hi-res water on, the game stops
moving the water texture of currents (its update skips the scroll) and the hi-res surface takes
the texture's coordinates straight from its mesh, so up to 0.29 those patches fell back to the
original water and lost the reflection. The scroll now advances as the game's own code does it and
is added in the hi-res water's vertex shader, so currents flow under the reflection (if a
machine's draws can't be matched, it falls back to the old behaviour on its own). **Natural motion:
Harry looks where the camera looks** ([Jiggle] HeadLook=1, F1 > Graphics > Natural motion): his head
and neck turn toward the camera's direction (up to 70 degrees, less while running or jumping) and
tilt with the view; cutscenes, climbing, swimming and attacks keep the animation's own head.
**Freeze after a sound (seen under Wine): self-heals.** The engine's voice lock was found at zero
with every take released (4727 / 4727); the two locks the sound system shares are now waited on
without APCs, and if one is free by every count but can't be taken for 4 s it is released and the
game goes on (logged as HANG lines in ptlefix.log, with who took it last).

## 0.29.0

**Hi-res sounds that fell back to the originals: all of them play now.** The mixer found
the sample a voice plays through the engine's structures, and about one sound in six (ambience loops,
some objects' sounds) keeps its data elsewhere, so it played the game's own low-rate copy: a
remastered sound one moment, the old one the next. Those are now recognised by what the engine
copied into the buffer (a fingerprint of the game's own Data\Geb file, read once in the background,
0.3 s for all 2059 samples). Replacements are also read on a thread of their own instead of the
game's (a first play used to stall the game for up to 20 ms per sound): until one is in memory the
game's copy plays, and the replacement fades in over 10 ms, usually within the first 10 to 25 ms of
the sound. A replacement shorter than the original (its end would be silence) is named in
ptlefix.log. **F1 > Mods**: sounds are labelled by how they play. "Sounds (game's rate)" are .geb
files the game loads itself; "Sounds (hi-res)" are those the mixer plays (any other rate, and
mods\sounds). Data\Geb holds every sample, voices and effects alike, so one import fills both, and
the first row stays at 0 with an upscaled pack: that is expected. **Tips in context**: the first time
Harry uses quick items, throws, aims the sling, looks around, climbs a vine, hangs on a ledge, swims,
raises the shield, walks for a while or stands idle, a tip shows the Expanded Edition's keys for it,
with your actual key bindings (each once; F1 > Gameplay can show them again). **Faults the game
catches itself** (which can leave a lock held and hang it later) are logged as FAULT lines in
ptlefix.log.

## 0.28.1

**Upscaled voices at the wrong pitch: fixed, at full quality.** The PC port keeps every
sample a second time as a plain WAV in Data\Geb (same hash), and loads it into a buffer made with the
original's rate and length, so a 48 kHz .geb played at 16 kHz (or 11 kHz): three times too low and
cut short. A replacement .geb at another rate is now left to ptlefix's mixer, which plays it at its
own rate in place of the sample (the engine gets the original .geb), and the import writes upscaled
voices to mods\sounds\<HASH>.wav at their own rate. Resampling to the game's rates (the import's
checkbox) still exists but throws away everything the upscale added above 8 kHz; it is only for
playing without the mixer. Voices imported with 0.28.0 need nothing: they play correctly now (with
[Audio] Mixer=1 and HiResSounds=1). **Ambient occlusion with MSAA on DXVK**: DXVK only offers the
depth resolve AO needs to keep MSAA on AMD GPUs; it is now told the GPU is AMD's ([Graphics]
DxvkResolveZ=1; nothing in the game reads the vendor), so NVIDIA and Intel keep 8x MSAA with AO
instead of falling back to SMAA (the log says whether the resolve works).

## 0.28.0

**Crash on a level change after a long session: its likely cause addressed.** The engine runs everything a
level needs out of one 92 MB block it allocates at start-up, and the mod's replacements (the Wii and
Xbox textures, the mods\res files copied into every level's dataset) make levels bigger than that
budget allowed for; after many levels a big one (Twin Villages to Flooded Monkey Courtyard) hung on
the loading screen and crashed in the engine's string reader, which is what a resource read that ran
out of data does (the same level loads fine at the start of a session). The block is now 192 MB ([System]
EngineHeapMB; the exe is large-address-aware), the string reader stops at the end of its data instead
of looping until it writes out of bounds, and every level load writes the engine heap's free space to
ptlefix.log. **Bunnyhopping, Source-style**: the air model defaults to Source's AirAccelerate (the old
default, Quake/CPMA, is AirModel=1); with no key held Harry keeps his speed in the air (the game's own
air steering only helps slow jumps while the stick is held), and landing with no key held he no
longer stops dead: he coasts in walkrun and the ground's friction slows him, so a chain needs only
the side keys and the camera. Hold-to-hop is off by default. **F1 > Mods**: what the installed mods
do in this session: the music track playing now (replacement or the game's own, from which pack, and
where it came from: the Wii version, the Xbox prototype, or the folder it was imported from), voices,
hi-res effects playing, movies, textures drawn, data files and resources, plus a count of every
mod folder's files; also written to ptlefix.log at start-up. **Import, improved**: drop a folder, a
.zip or a file on the launcher window and it is imported at once; a mod pack's own layout is taken as
it is (data\Geb voices, data overlays, res files by name, ports, plugins), downloaded mod zips are
unpacked, readmes ignored, copies of the original data skipped, and Game\mods\import.log lists every
file and where it went. **Music muffled underwater** ([Audio] UnderwaterMusic=1, also without the
mixer): the game's Bink music and replacement tracks go through the same underwater filter as the
effects. **DXVK included**: Game\dxvk\d3d9.dll (DXVK 3.1.1, built by tools/release/build_dxvk.sh) and
Vulkan is the default renderer, falling back to Direct3D 9 by itself without a usable Vulkan GPU.
Walk defaults to hold at 0.70 of the stick; the map loader in Post FX is gone (Gameplay > Maps has it).

## 0.27.1

**Export sorts the sound effects into voice and effects.** The sound effects archive
holds the cutscene lines, Harry's quips ("yeah-gotchya"), the hints and every character's grunts and
screams next to the footsteps and explosions; Export now writes them to export\sounds\voice (887
files, for a speech upscaling model) and export\sounds\effects (1197), with export\sounds\sorting.csv
giving each file's kind and the reason. The kind comes from the name ("vo-", "...line3",
"scene54harryline2", "hint_", "78_harry_238e", a character's name with "grunt", "scream", "vo"...)
and, where the name names a character but gives no other clue, from the sound itself (pitched like
a voice most of the time it is audible). Off with the "Sort into voice / effects folders" box;
`--export --only=sounds [--no-sort]` does it from the command line. Import takes the files back from
either folder (they still go to mods\sounds by name).

## 0.27.0

**Hi-res sound effects.** `Game\mods\sounds\<hash>.wav` (or a mod pack's sounds folder),
any rate, 8/16/24/32-bit or float, mono or stereo, now plays in place of that effect at its own
quality. The launcher's Import used to re-encode upscaled effects to the game's 4-bit Xbox ADPCM in
mods\res\Samples, which threw most of an upscale away and made the engine's ~90 MB heap carry the
bigger sample; it now writes them to mods\sounds as 16-bit WAV at the file's own rate (and removes an
earlier ADPCM import of the same effect). The engine keeps its small original and still decides when,
how loud and at what pitch an effect plays; when a voice starts, the mixer identifies the sample (the
voice's stream points back to the resource that loaded it, which carries the hash) and reads the
replacement in its place, in step with the original to the end and around loops. Loaded files are
kept in a cache of their own ([Audio] SoundCacheMB=160, least recently played dropped first);
[Audio] HiResSounds=0 turns it off; F1 > Audio shows how many are found and in use. Needs the mixer
(on by default). **New reverb**: early reflections and an 8-line feedback delay network
(Householder matrix, per-line high-frequency damping, two slowly modulated lines) replace Freeverb;
each room now has a real decay time (Room 0.6 s, Jungle 1.1 s, Temple 2.4 s, Cave 3.0 s, Ice cave
3.6 s, a far-echoing Canyon), dark or bright tails (stone and foliage soak up highs, ice keeps them)
and early echoes spaced by the room's size, at the same overall loudness as before
(tools/audio/audiotest.cpp measures the decay at 1 kHz and works out the levels). **Better
resampling**: the mixer's cubic interpolation is replaced by a 32-tap windowed sinc: a 16 kHz effect
is flat to 6.8 kHz (the cubic was -3 dB at 7 kHz) and the metallic images above 8 kHz it left
(10-30 dB down) are 80 dB or more down. **Defaults** follow the recommended ptlefix.ini: borderless
window, 75 fps limit, +30 degrees field of view, FPS counter and Harry's info on, object distance
4x, 2048 shadows and water reflection, water detail 8, the title screen, uncompressed textures loaded
in the foreground.

## 0.26.1

**Fixed: no water reflection with Water reflection resolution above 512.** The reflection
target got bigger, but the render thread draws the reflection pass with a viewport it takes from a
screen-size table the pass's own commands fill with a hard-coded 512 x 512 (0x69D110, 0x69CF40,
0x699D20): only the top-left corner of the target was drawn and the water showed the empty rest.
Those six sizes now follow the setting (checked in Wine: the reflection pass draws 2048 x 2048).
**Level loads on native Direct3D 9**: VSync in a borderless window is now done by handing each frame
to the desktop compositor at once and waiting for it after Present ([Display] WindowedVSync=1).
Direct3D 9's own VSync waits inside Present while holding the device, and the game's loader thread,
which creates every texture and buffer on the same device while the loading screen is drawn, waited
for it (Jungle Valley 21.7 s against 2.4 s with DXVK). **Load profiler** ([Debug] Verbose=1 or
LoadProfile=1): every level load writes to ptlefix.log where each of the game's threads spent its
time (module, function and call chain), to find what a slow load waits on. The verbose log no longer
lists the "walkrun -> walkrun" switches (the game asks for walkrun every frame the stick is held and
ignores it) and records who made each state switch; the trace no longer reports Harry's uninitialised
state right after a load.

## 0.26.0

**Bunnyhopping rebuilt on Quake 3 / CPMA movement** (the formulas the SourceMovement
reference ports, bg_pmove.c). The game moves Harry by easing his velocity toward the stick (slowly on
the ground, at 20/s in the air); the four easing calls now run Quake's instead, in 1/125 s steps so
the frame rate doesn't change the result. **Ground**: friction (6) then acceleration (10) toward the
game's own target speed, so walking, Super Run, the shield and slopes are unchanged in top speed but
start and stop crisply, and a jump on the landing frame skips the friction like Quake's: hop on time
and you keep everything, each frame late costs a little. **Air** (CPMA): forward + side while turning
strafe-jumps, side alone strafes like Source, forward alone turns your speed toward the camera (air
control), pulling back brakes; slower than a run, the game's own air steering still fades in so
ordinary platforming is the same. **Hops**: hold Jump to hop on every landing at run speed or faster
(tapping Jump in the air is still the double jump), a press after the double jump is queued for the
landing, and a hop from a landing waits for the landing's own frame (the game runs the new state's
first frame inside the old one, which made some hops fail into a second landing). **Every move keeps
the speed**: the jump attack, the double jump attack (it used to brake to 10) and the shield jump use
the same air movement, shield walk the same ground, every landing state (landing, attack landing,
shield landing) can hop, and the **double jump turns your whole speed toward the direction held**.
Rolls, the air dash and water momentum carry speed as before. The old per-hop boost and combos stay
as optional arcade extras (off). [Movement]: QuakeGround, GroundFriction, GroundAccelerate,
StopSpeed, AirModel (0 Source, 1 Quake/CPMA), QuakeAirAccelerate, QuakeAirStopAccelerate,
QuakeStrafeAccelerate, QuakeAirControl, HoldToHop (replaces AutoHop, now on), DoubleJumpRedirect.

## 0.25.7

**Fixed: the water reflection resolution did nothing.** The setting enlarged the hi-res
water's texture layer (a 64x64 render surface the water's own textures are tiled into), not the
reflection: that is a render target per water surface, 512x512 (fields +0x158 / +0x15C, set at
0x680B8F, created by 0x681340). Water reflection resolution now sets it (256 to 4096); the texture
layer follows up to 1024. **Fixed: a crash when quitting** (the sound mixer's output was released
with DirectSound while the mixer thread still used it). Frame traces (trace.req) now include
textures, sampler filters and StretchRect.

## 0.25.6

**Fixed: the Xbox prototype's title screen** played its title loop in place of the intro
reel. Data\Smo\003 is the intro reel (it ends on the logo) and 004 the title loop: both now come from
the prototype (intro_xbox.avi, title_xbox.avi in Game\mods\ports; import the prototype again).
**Vines: a climb key** (Controls > Vines): hold it (default Ctrl) and W / S climb up and down a vine, also
stopping a swing first; the game no longer sees Ctrl as Crouch while Harry is on a vine. **Verbose debug
log** (System, [Debug] Verbose): ptlefix_verbose.log with level loads and their times, every resource
read, textures and replacements, sound buffers, movies, Harry's state changes, the script natives the
levels call (counted per minute) and the engine's own messages. **Level load times** in ptlefix.log
("a03 Crash Site loaded in 12.3 s"). **Replacement textures load in the background** (Graphics, on by
default): the loading screen no longer waits for them. **Water reflection** up to 4096. **Fixed: a
crash in the sound mixer** at level loads (a released sound buffer was freed while the game could still
touch it) and when quitting.

## 0.25.5

**One switch for mods**: replacement textures (textures\replace and the packs' textures
folders) load with everything else under System > Load mods; the separate "Use replacement textures"
toggle ([Textures] Replace) is gone. Packs are still switched one by one in the launcher's Mods tab.

## 0.25.4

**Title screen from the Xbox prototype** (F1 > System): the November 2003 build's title movie
with the earlier "Pitfall Harry" logo, in place of the PC's (Data\Smo\003). The Launcher's Xbox import
converts its XMV movie (WMV2 video, Xbox ADPCM audio) to an AVI in Game\mods\ports (an 003_xbox.mp4
there is preferred), and keeps its title still texture too. The **title logo is no longer labelled**
"Expanded Edition" (a custom title goes in as a texture/movie replacement); the main-menu book still
is. **Launcher, Mods tab**: the round button in the pack list picks where every import writes (a pack,
or the loose folders; remembered as [Mods] ImportInto); a section of its own for the Xbox prototype,
which takes proto.zip as it is.

## 0.25.3

**From the other versions** (Launcher > Mods > Import): the Wii disc image (.rvz) now
also gives its fix for the **Native Jungle ambush gate** (the gate opens only once all five natives are
dead; a native left in its "waiting to fire" loop never came out, so the gate stayed shut: the Wii's
script, converted to the PC's format, sends such natives into the ambush) and its 5 larger textures
(GameCube CMPR / C8 converted to DXT1 / P8 / 32-bit). The **Xbox prototype**'s folder (with default.xbe)
gives its 7 textures at twice the PC's size. Nothing of the other versions ships with the mod; they
are read from your copies into res\Scripts and res\Textures of the chosen pack. **Fixed: a crash
after a replaced music track ended** (any music in mods\music or a pack, e.g. the Wii's or AudioSR's):
the game's music thread can still call Bink on a track another thread has just closed, and the
replacement's closed handle reached binkw32.

## 0.25.2

**Save anywhere** (F1 > Gameplay > Save the game here): opens the game's own save screen
wherever Harry stands, as a save point's script does (SetSaveLastPos + StartSaveUi). It saves progress;
like every save in this game it doesn't store a position, so loading starts at the area's entrance.
**The engine's own messages**: the developers' checks and debug prints are all still in
the exe, only skipped (each is compiled as `if (1) goto skip;`). `[Debug] EngineLog=1` opens all 1891
of them and writes what they say to `ptlefix_engine.log` (failed checks, loading steps, script prints),
a tool for finding bugs; it found these two. **Fixed: sounds lost after cutscenes and level changes**:
stopping all sounds also forgot the listener, so 3D sounds started on the next frame (footsteps,
ambiences starting as the game resumes) were refused ("Set listener before playing 3D sfx").
**Fixed: the gym's bhop runway collision** was written without the end mark each object needs (the game
reported "error reading storable type EColOctree"); the Python map compiler (tools/level/model.py) had
the same slip. 14 function names recovered or corrected from their own messages (symbols/).

## 0.25.1

**The Wii version's music**: Pitfall: The Big Adventure (Wii, 2008) has the same 68 music
tracks (same names and lengths) at 48 kHz with the treble the PC's Bink encodes cut at about 15 kHz.
The launcher's Mods tab reads the Wii disc image itself (Dolphin's .rvz, Zstandard; no emulator or
extraction needed: "Import the Wii music", or `PTLE Launcher.exe --import <disc.rvz> [--pack <name>]`)
and writes the tracks as 48 kHz WAV into the music folder or a pack (about 900 MB). A disc already
extracted with Dolphin works too (give Import its folder). Compared too: the Wii and the Xbox prototype have the same sound effects as the PC
(same rates, same quality), textures the same size or smaller (a handful larger), and re-cut movies
with Wii branding.

## 0.25.0

**Sound.** The PC port played every effect in the middle: the game still works out each
sound's left and right level (the Xbox's speaker mix), but the port averaged the two into one volume,
so a sound off to one side also came out quieter than it should (by half the difference between the
sides). Effects come from their side
again (System > Stereo sound effects). A **sound mixer** of the mod's own now plays the game's effects
(music and movies stay DirectSound's) and adds **environment reverb**, a room per map in the spirit of
the EAX games of the time (jungle, village, temple, cave, ice cave, canyon; distant sounds carry more
reverb than near ones; `[Reverb] <map>=<room>` overrides a map), and a **muffled underwater sound** while
Harry dives. Neither version of the game had reverb: the Xbox loaded the DSP effects image but never
set a room. The engine's pool of 48 voices stays (the log notes when more than 32 play at once).
**Movie soundtracks** can be replaced alone: `mods\movies\<name>.wav` (or .flac, .mp3...) plays over the
original Bink picture, a .bik or a video file, on the same clock; the importer puts movie audio there.
(Movies themselves could already be replaced by .mp4/.mkv/.webm at any resolution.) **Mod packs**: each
folder in `Game\mods\packs\` holds music, movies, data, res and textures like the loose folders; the
launcher's new Mods tab (export, import, packs) switches them on and off and orders them, and the
import can fill a pack. **Texture cache**: compressed PNG replacements are kept in `textures\cache`, so
a big upscaled pack loads fast after the first start (a background thread fills it). Fixed: Harry in a
T-pose while flying with noclip (the idle state's logic, which starts the idle animation, was skipped).
Buttons 0x100 and 0x400 are the Xbox pad's Back and right stick click (controller defaults follow
that now). Datasets: the parser read the alignment padding of samples and sounds as trailing data.
Final builds: `cmake -DPTLE_FINAL=ON` and `tools/release/package.py --final` lock the cheats.

## 0.24.1

**Water reflection no longer drops out when Harry wades in.** "Fix high-res water"
switched a patch back to classic water as soon as anything made a moving ripple (Harry's wake), which
took the reflection layer with it; moving ripples are now drawn on the hi-res surface as a trail of
splashes, and only scrolling-texture water (rivers) still goes classic. **The 64 fps ceiling is gone**:
the engine's frame timer read GetTickCount (15.6 ms steps), so every frame lasted a whole number of
ticks; it now counts microseconds. **Import** (launcher, Export tab, or `PTLE Launcher.exe --import
<folder> [--keep-rates]`): give it a folder of edited or upscaled exports (AudioSR Studio's
`<name>_AudioSR_48k.wav`, TextureSR Studio's `<crc>_<name>_x4.png`, ...) and it puts each file where the
game picks it up, recognising it by the export's name: textures into textures\replace, music into
mods\music (played as is), movies given as video files into mods\movies, voices converted to 16-bit
WAV in mods\data\Geb, sound effects encoded to the game's Xbox ADPCM in mods\res\Samples (at the file's
own sample rate, or the game's with --keep-rates; the original's channel count is kept since 3D sounds
must stay mono). The levels and cutscenes carry their own copies of the sounds they use; the mod now
puts replaced sounds (and any other mods\res replacement) into those copies too, the small ones at
start-up and a level's when it loads. "Remove imported files" takes everything the import wrote back out.
Exported textures are now named `<crc>_<name>.png`, the hash texture replacement looks for, and DXT3
textures export too.

## 0.24.0

**Enemies and objects fading near Harry with a wide field of view: fixed.** The game
scales every object's fade distance by the camera's zoom (0x64A320: (tan(fov/2) / tan(25 deg))^2), so
at +26 degrees things behaved as if 1.7x farther away and faded right beside Harry. The scale now
leaves the field of view offset out, and the Object draw distance setting pushes the fades out too.
**Asset export**: the launcher's new Export tab (or `PTLE Launcher.exe --export [--raw]`) writes
Game\export: music and story-movie audio as WAV (decoded by the game's own Bink), the movies as .bik,
voices and sound effects as WAV (named after the game's sound entries), textures as PNG, models as
OBJ, and optionally every archive entry raw. **Water wave detail** 4x and 8x (grid up to 2048).

## 0.23.1

Bunnyhopping gets Source's ground friction (the article's MoveGround): a jump on the
landing frame keeps all the speed, every moment longer on the ground costs speed x Friction per
second (default 4, Source's sv_friction; 0 = the old forgiving window). F1 > Gameplay > Ground friction.

## 0.23.0

**Frame rate**: every frame limit ended near 64 fps because the game waits out the
frame with whole-millisecond Sleeps at Windows' 15.6 ms timer; it now waits precisely (1 ms timer,
the last moment spun). **Bunnyhopping, closer to Source**: no top speed (MaxSpeed=0), auto-hop off
(press Jump as you land; a press just before still counts), no free speed per hop or extra height
at speed: speed comes only from air strafing, at Source's own ratio (AirStrafeCap=2 of a 22 run,
AirAccelerate=10; 100 feels like a bunnyhop server). **Objects vanishing near Harry**: the game's
camera fade (objects its rays to Harry hit turn see-through or disappear) is now off by default
(F1 > Display > "Fade objects between the camera and Harry"). "Cutscenes use the original field of
view" is off by default. **Jiggle bones you can see**: the sway was sized for a 1.6-unit character
but Harry is about 7 units tall, so it was a few pixels; every rig is measured and the sway scaled
to it. Stiffness and damping are live sliders (F1 > Graphics), and "Show the springs on screen"
draws them anywhere. **Test map**: 5 more characters (butterfly, crocodile, spider, tuco-tuco,
yo-yo monkey; with [TestMap] Enemies=1 also a native, a scorpion, a bomber and a pit monster).

## 0.22.0

**Crash fixed**: the custom-map slots (u01..u08) were copies of the gym's level description
that shared its data, so the game freed it twice when it rebuilt its level list (crash at
0x50AD2D after a cutscene); they are now built by the game's own constructor. **Screenshots** save on
Windows (its PNG encoder wanted another pixel format: the files were empty). **Item cross** in the
right corner with its bamboo. **Field of view**: culling always uses the widest field of view, so
nothing near Harry vanishes at a high offset; **cutscenes keep the original field of view** (F1 >
Display, on by default). **Feature tips**: turning on a feature with its own keys (developer keys,
speed control, items with the mouse, rope keys, timer...) shows them in the game's hint box. **Debug
and cheat features** (Cheats, noclip and position keys, object editor, command file) can be locked
from the launcher's System tab (unlocked by default while in development). **Test map**: a 3000-unit
**bhop runway** (F1 > Objects > Test map > Bhop runway) and an **animation test** that makes the cast
cycle through its animations. **Jiggle** springs are softer and ease into their reach instead of
stopping dead. Defaults: AO quality high, speed control keys on.

## 0.21.0

**HUD bamboo fixed**: the health bars are skinned (bone-animated) pieces and were left
behind when the HUD moved to the corners; they now follow the hearts as in the original layout.
**Launcher icon**: the launcher shows the game's own icon, read at run time from your Start.exe
(nothing from the game is shipped). **Screenshots** (F12, rebindable): saves the frame as a PNG in
Game\screenshots\, without the mod's menu or notes. **Hide HUD** (F10, rebindable): hides hearts,
items, counters and hint boxes for clean pictures. **Speedrun timer** (F1 > Display or the in-game
options book): in-game time at the top of the screen, paused while loading or in menus, with the time
spent in the current area under it and a Reset button.

## 0.20.1

Fixes for 0.20.0: the HUD-corner code kept its state into the next frame, so the first
draws of each frame (the water reflection, character shadows) were shifted like HUD pieces; the HUD
is now moved per widget (a row of hearts with its bar, the item cross) instead of per piece, so bars
no longer stretch and hint boxes stay whole. Items with the mouse: a button can turn the hands in a
circle (spins; default Mouse5).

## 0.20.0

**Direct3D 9 fixed**: on Windows' own d3d9 every new graphics feature was missing
(AO, bloom, sun shafts, SMAA, soft-body physics, the 4:3 HUD...) because Windows rewrites the
device's function table shortly after the game creates it, undoing most of the mod's hooks; they
are now checked and put back every few frames. **Cutscene watcher** (F1 > Cutscenes): play the
story movies inside the menu (pause, seek, replacements included) and replay any in-engine cutscene
of the current map. **HUD in the corners** (on by default): the hearts, items and counters keep their
4:3 size but sit in the screen's corners; menus stay centred. **Items with the mouse**: hold Left
Alt (rebindable) and a mouse button works Harry's hands like the item keys (hold to aim, let go to
throw the dynamite, drink, swing...). **Map edits**: F1 > Objects > Map file lists every story map
with saved edits and reverts them all at once; "Temporary edits" throws them away when the game
closes. Colour grading is now off by default.

## 0.19.0

**Cutscene skipping** (F1 > System, or the book menu's Display & Sound > CUTSCENES):
play them, skip the in-engine cutscenes automatically, or also end the story movies; Space
(`[Controls] SkipCutsceneKey`) skips the one playing whatever the setting. It uses the game's own
skip, so each scene's script still runs. **Rope keys**: W / S (rebindable) slide Harry up and down
vines (the game only climbed them with the item keys; while swinging, with the vine climb button
held). **Water momentum**: Harry keeps the speed he dives in with and glides on before the swim
strokes take over (F1 > Gameplay > Water). **Noclip fixed**: Harry no longer drifts upwards on his
own, the camera follows him and turns with the mouse again, and nothing kills him while flying.
**Cutscene crash fixed**: two of the game's threads could free the same sound at once (seen when
many sounds stop together in a cutscene); the sound channels are now locked.

## 0.18.1

**Objects in compiled maps**: the map compiler turns point entities into the map's
characters, enemies and objects (scorpions, monkeys, Micay, the chief, Leech, Bernard, natives,
porcupines, platforms, vines, ladders..., or any named object of a shipped level through
`template`), bringing their models, animations and sounds into the map; `mapc.py --fgd` writes the
entity definitions for TrenchBroom / J.A.C.K. / Hammer. Compiled maps get a soft default sun.

## 0.18.0

**Large Address Aware** (F1 / launcher > System, or the book menu's Display & Sound >
4 GB MEMORY): lets the game use up to 4 GB of memory on 64-bit Windows instead of 2 GB, by setting
the flag in the game's exe (a `.bak` copy of the original is kept); it works while the game runs and
applies from the next start, and the launcher asks for administrator rights if the game folder
needs them. **Movie and music replacements**: put a file in `Game\mods\movies\` (named like the
movie: `003.mp4`, `004.mp4`...) or `Game\mods\music\` (named like the track: `<hash>.mp3`) and the
game plays it instead: Bink files at any resolution through the game's own Bink, and `.mp4` (H.264),
`.wmv`, `.avi`, `.webm`, `.mkv`, `.mp3`, `.m4a`, `.wma`, `.wav`, `.flac` through Windows' Media
Foundation. `tools/media/movies.py` exports the originals (mp4/flac, or PNG frames + wav for
upscaling) and encodes replacements. **Map compiler** (`tools/mapc`): build the test map from a
TrenchBroom / J.A.C.K. `.map` or Hammer `.vmf` brush map (render meshes with baked vertex light,
working collision, the gym's materials by name; `tools/media/textures.py editor` exports them as
PNGs for the editor). The model, level, collision, texture and object-graph formats behind it are
written up in `docs/file-formats.md`.

## 0.17.0

**Diagnostic trace** (F1 > System, or [Debug] Trace=1): `ptlefix_trace.log` records frame
rate and frame times, Harry's states and animations, map loads, inputs, cutscenes, what AO and the
post-processing did each second and whether the Direct3D hooks are in place; send it with
`ptlefix.log`. **Native Direct3D 9**: the new graphics features vanished when the driver gave the
device another vtable (all hooks are now re-applied), and the water reflection came out empty with
MSAA (a mismatched depth buffer that strict drivers refuse). **AO speed**: where the driver can't
resolve MSAA depth (NVIDIA / Intel), AO used to draw the scene twice; MSAA now gives way to SMAA
while AO is on (Graphics > AO with MSAA), plus an AO distance. **Culling** uses the real widescreen
field of view (no more objects or water vanishing at the screen edges at a wide FOV) and an
**object draw distance** (2x by default). **Cutscene depth of field** focuses on the nearest subject
in the middle, glides between focus distances and only runs in real cutscenes. **Water**: the white
streak across some water was the sun glint of the improved shader (fixed; now a setting).
**Movement**: air strafing is Source's air acceleration exactly (any key mix; the game's own steering
only for slow jumps); Jump while rolling is the game's own ball hop again (the roll lasts until
Crouch is let go; let go in the air to fly out with the roll's speed); double jumps are no longer
swallowed near landing. **Vines**: hold Crouch (bindable) to climb up/down while swinging.
**Tip boxes** in the game's own hint box for the new controls. **Book menu**: Options > EXPANDED
EDITION now has Graphics, Display & Sound, Movement and Cheats pages. **Developer** (F1 > Cheats):
noclip (V), save/restore position (F6/F7), game speed, reload map. **Maps** are listed in story
order with their real names. Objects added to story maps now bring their models and data along.

## 0.16.0

**Map editing.** F1 > Objects can now save: move characters, enemies and platforms,
copy or remove any object, add objects from a palette, then *Save map and reload* (edits go to
`Game\mods\res\Levels\<map>.bin`; *Revert to original* undoes them). **New maps**: up to 8
(`u01`..`u08`) made from the test map's empty field, filled with the same palette (placed platforms
don't collide yet). The **test map** now has a cast of characters from other levels scattered
around (monkeys, Micay, the chief, Leech, Bernard; [TestMap] Enemies=1 adds a porcupine, a Pusca
minion, a renegade native, a mole and a snow bowler), built at start-up from your own game files
([TestMap] Cast=0 turns it off), an **animation player** (pick
any of the map's animations for a character) and a **jiggle-bone view**. **Enemies and NPCs have
jiggle bones** now: tails, ears, ponytails, cloth, bags (the table covers every skeleton in the
game). **Air dash**: with the shaman's Super Run, pressing it in the air dashes (once per jump) and
the next hop counts as a combo. Roll-jumps work at any roll speed again. The F1 menu puts itself
back in front when another program (an FPS counter, a recorder) takes over the game's Present.
Under the hood: a resource overlay that replaces or adds game data without copying any archive
(`Game\mods\res\<Section>\<name>.bin` works for any resource).

## 0.15.0

**Object editor** (F1 > Objects), the first step towards editing and building maps:
every object of the current map with its class, name and distance, labels in the world (also with
the menu closed; click one to select it), teleport Harry to any object, move characters and
platforms (exact position, nudges, "bring to Harry"), and copy the whole list as text. Static
objects (plants, ladders, triggers) can be inspected and visited; moving them needs saving the
level file, which comes next.

## 0.14.2

the map loader is also in F1 > Post FX, next to the look settings it is for.

## 0.14.1

**Test map**: the developers' flat "gym" level (blocks marked in feet), from the book
(Options > EXPANDED EDITION > PLAY TEST MAP, also from the title screen) and from F1 > Gameplay >
Maps, which can also load any map by name.

## 0.14.0

The game's own book menu has an **EXPANDED EDITION** page under Options (front end and
pause menu): shadowing (AO quality), bloom, sun shafts, colour grading, sharpening, cutscene focus,
FPS counter and master volume, with the book's page flips, Undo Changes and Default Values.
**Post-processing** on the 3D view (HUD and menus untouched): bloom, sun shafts and
colour grading (on by default), sharpening and depth of field in cutscenes (off by default),
**SMAA** as an alternative to FXAA (MSAA stays the default). Grading, bloom and the sun's position
are **per map**, tuned live in the new F1 > **Post FX** tab (shows the map's name, saves to
`[PostFX.<map>]`, "Copy parameters" puts the block on the clipboard). **Water reflection** up to
1024x1024 (512 by default; was 64x64): the game's render surfaces now get a depth buffer that fits
them, which is also what made the reflection vanish with MSAA or larger surfaces. The MSAA depth resolve
is now verified once per device, and the redraw copy takes over where it does nothing (Wine).

## 0.13.0

**MSAA + ambient occlusion fixed** (the default since 0.12): where the driver supports
the depth resolve (DXVK, AMD, Wine) the game's multisampled depth buffer was swapped for a
single-sample one, so parts of the scene, sometimes Harry himself, were drawn wrongly or not at all
(depth-tested shadows over the model, missing objects, slowdowns, the F1 menu on Direct3D 9).
**Cutscenes** no longer stretched sideways on widescreen: the letterbox was still sized
for a 4:3 screen (bars over a quarter of a 16:9 screen) around a picture widened to full width; it now
matches the display. **F1 menu on Direct3D 9**: the overlay draws from a clean device state (no depth
buffer, colour writes, clip planes, texture transforms and instancing reset, the game's state saved and
restored), follows a recreated device, and logs what it drew into. **Ambient occlusion is cheaper**:
quality setting (6 / 8 / 12 samples, medium by default), pixels past the fade distance are skipped in
both passes and unoccluded pixels are not blended (with 8x MSAA that blend touched every sample on
screen), FXAA "Auto" (the new default) no longer runs on top of MSAA, and AO no longer skips frames in
which the hi-res water renders its reflection. The water reflection keeps its original size (the
character shadow setting had raised it too). **Speed control keys** are bindable (any key, the wheel by
default; both keys together = full speed), **zoom steps** (smooth, or 0.1 / 0.25 / 0.5 per press;
both zoom keys together = back to 1.0x), **master volume** (launcher and F1, System tab). A crash now leaves one line in `ptlefix.log`
(exception, module + offset, return addresses) to attach to a report.

## 0.12.0 (Expanded Edition)

the mod is now **Pitfall: The Lost Expedition - Expanded Edition**:
in the launcher (under the game's banner), the F1 menu, the file properties, and on the game's own
main-menu book and title logo, written at load time onto the game's textures in the game's own
handwriting font. **Ambient occlusion**: no more line artifacts on ground and walls seen at grazing
angles (the blur now follows surfaces in 3D), far-away detail no longer flickers, AO fades at a fixed
distance, and with MSAA the depth copy uses the RESZ resolve where supported (DXVK, Wine, AMD) instead
of drawing the scene twice. **Hi-res water** on by default and fixed: water with flowing textures or
moving ripples (currents, creature effects) keeps the original water; improved water shader (sun
glint, Schlick Fresnel). **Speed wheel** (Splinter Cell style, Controls tab) and **camera zoom keys**
(Z / X by default).

## 0.11.0

**Plugins**: DLLs in `Game\mods\plugins\` are loaded at start and get a C API
(`sdk/ptlefix_sdk.h`): patch and detour game code, run every tick or frame, add their own F1 tab with
widgets, keep settings in ptlefix.ini. Example: `sdk/examples/harry_info`. **Sharper character
shadows**: the Detailed shadows texture goes from 64x64 to 1024x1024 by default ([Graphics]
ShadowResolution). **Show Harry status** (Display tab): state, speed (with % of run speed and recent
peak), position and hop chain in the bottom-left corner, like the FPS counter.

## 0.10.0

**AO with MSAA**: ambient occlusion no longer turns MSAA off; with MSAA on, opaque
geometry is drawn a second time, depth only, into a readable depth texture. FXAA is now Off / Auto
(only without MSAA) / Always (on top of MSAA, which doesn't smooth leaf cut-outs). **Soft body**:
subtle thighs (each follows its own thigh bone) and belly ([Jiggle] Thighs, Belly and strengths).
**Launcher**: its own icon, a Save button (save without starting or quitting), and file
properties (version, description) on `PTLE Launcher.exe` and `dinput8.dll`.

## 0.9.0

**Ambient occlusion** (SSAO, Graphics tab): contact shading under plants, in roots and
corners and around characters, read from the game's own depth buffer; FXAA replaces MSAA while it is
on. **Bhop**: a late Jump press near landing is kept for the hop instead of turning into a double
jump; a hop right after a double jump gets a bigger boost; Jump while ball-rolling leaps out with the
roll's speed and makes the next hop stronger (Gameplay tab > Momentum). **Mouse wheel** bindable as
WheelUp / WheelDown (each notch is one press, e.g. `Jump=Space, WheelDown`). **Soft body**: glutes
for the female models next to the chest ([Jiggle] Glutes). **Texture packs**: PNG replacements are
compressed to DXT at load and freed with the original (much less memory for large packs).
**Docs/tools**: `docs/how-it-works.md` walks through every technique used in the project;
`tools/restore` has texture-upscaling and audio-restoration pipelines.

## 0.8.0

**Engine**: frame-rate limit up to 360 fps (the game's 60 fps Sleep limiter and its time
step clamp are moved together, so the game still runs in real time), VSync switch, **Vulkan renderer**
(DXVK; copy the `dxvk` folder next to the game exe and pick Vulkan in Display), draw distance. **Modding**:
`Game\mods\data` overlays, `tools/arc/modpack.py`, a disassembler/assembler for the game's compiled
scripts and the full list of 1,043 script functions (`docs/modding.md`). **Hands**: the middle mouse
button now moves Harry's hands like the arrow keys (reach/grab follows the mouse). **Bunnyhop**: hold
Jump and a direction to chain hops; each hop keeps the landing speed and adds a little; no crouch between
hops; at speed the jump follows your direction. **Soft-body chest** for every female model (cutscene
Nicole, Nicole with the parachute, Micay) and hair/ponytail jiggle in cutscenes. Plain white FPS text.

## 0.7.0

**Momentum movement** ([Movement], Gameplay tab): Harry's air control used to snap every jump
back to run speed; now speed above a run is kept in the air, pure strafes follow Source air-strafing
rules (strafe + turn the camera to gain speed), holding Jump re-hops on landing, faster jumps go
higher, and the crouch-roll starts at and hands back your speed. **Mouse steer**: hold the middle
mouse button and move the mouse to move Harry (grab ledges/vines in the direction you move it); the
camera stays still meanwhile. **Soft-body chest** for Nicole (the model has no chest bones, so the
chest vertices themselves follow springs); jiggle bones now fall the right way (gravity was sideways).
**Journal UI**: the F1 menu and launcher look like the game's notebook (System tab: Menu style).

## 0.6.0

**Cheats** tab: the console cheat codes still exist in the PC game but nothing could
enter them; all 12 are now switches (optionally kept on between sessions). **Gameplay** tab: the
developers' tweak variables (meant for a `d:\tweak.txt` on their dev kits) are editable live, with
reset buttons; camera distance slider. **HD texture packs**: `[Textures] Dump=1` writes every
texture the game loads to `textures\dump\` as DDS; edited/upscaled `.dds` or `.png` files in
`textures\replace\` (named by the 8-digit hash) are drawn instead, at any resolution. The
"Load successful" box after loading a save is skipped.

## 0.5.0

HUD and menus drawn at their designed 4:3 shape (centred) instead of stretched, and every
3D view (world, menu book, HUD items) gets correct widescreen proportions; the mouse aims in
first-person Look / sling mode; experimental jiggle bones (Harry's hair, backpack flap, sling);
research tools for the game's data archives (`tools/arc`), QuickData tables and the Wii version.

## 0.4.0

real mouse look (the mouse turns the follow camera; it stays where you put it for
`CameraHold` seconds, then the game's auto-follow takes over again), native Xbox/XInput controller
support with a button map (right stick = camera), the four logo movies are skipped at startup.

## 0.3.0

music plays again (the no-CD exe built every music file name as `00000000.dee`; copy
CD 2's `Data\Dee` and `Data\Smo` folders into `Game\data`), the F1 menu can be moved and resized,
new launcher.

## 0.2.1

fixes the F1 menu not reacting to the mouse (and the mouse camera getting no input). The
game only processes window messages while `Kbhook.dll` is loaded; ptlefix makes it always do so.

**Buttons `0x100`/`0x400`** (originally both on Space, never labelled by the PC launcher) are the Xbox
pad's Back and right stick click: the Xbox build's pad reader maps Back to 0x100 and the right thumb
click to 0x400 (`default_debug.xbe` 0x3FFB68).
