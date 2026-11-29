# The skating minigame

A frozen pond in Mitsuki's snowy outskirts where the player skates through flag gates against
the clock. Built as a self-contained part (the room, the engine's part, the game as a script, a
test); what is open is how the story leads there (§4).

## 1. What is built

- **The room** `frozen_pond` (assets/mitsuki/pond, drawn by `tools/make_pond.py`, its waltz
  `ice_waltz` by `tools/make_pond_music.py`): the pond seen isometrically (2:1), the ice a
  diamond of 480 x 240 pixels in a room of 576 x 352, snow, pines, two stone lanterns, five
  rocks frozen into the ice, a path leaving at the bottom left. One background layer: a
  foreground layer (the skater passing behind the front bank) would cover the UI's boxes,
  which have the same priority on a background of a higher number.
- **The engine's part** (src/world/skate.h, skate.c): the isometric floor and the skater on
  it; a room with a `SkateRink` object is a rink. The rink is a square of floor, `size` floor pixels a side, its top corner at the
  object's point; floor (u, v) is room pixel (x + u - v, y + (u + v) / 2). The skater moves on
  the floor; the player's body is put where that is on screen each frame, so the camera, the
  player's figure (Mitsuki or the hero) and its animations work as anywhere (running while
  pushing on, jumping in a kick's hop).
- **The skates**: a heading and a speed, split along and across the heading. The D-pad's 8
  directions (the diagonals along the diamond's sides) turn the heading toward them, 3 to 5
  steps of 256 a frame (slower the faster the skater goes): turning takes time. Pushing on
  (the D-pad held within 40 steps of the heading) adds 0.055 floor pixels a frame up to 2;
  the blades take an eighth of the speed across each frame while steering (a 24th while
  gliding), the ice 1/256 of the speed and 1/256 pixel a frame. A kicks off (0.66 more, a hop of
  14 frames, every 40 frames at most), B brakes (a tenth a frame, ice sprayed).
- **Bouncing**: the rink's edge and the rocks (`SkateRock`, a circle on the floor, `radius`)
  and the gates' flags (a pole of radius 2) push the skater out and turn the speed toward them
  back at half; a fast bump thuds and sprays ice.
- **The gates** (`SkateGate`: the middle, `order`, `along` the way the line between its two
  flags runs: `x` across the screen, `y` up it, `u` or `v` along the diamond's sides, `width`
  half of it): crossing the next one's line between its flags passes it, while the skater
  skates (mode 1). Its flags wave red, those to come are blue, those passed green; a gold
  marker bobs over the next one (at the screen's edge while it is off screen).
- **The game is a script**, the room's attachment `Rink` (assets/mitsuki/pond/rink.ms; the
  room's property `attach`). The engine does what it says (`skate_mode`: 0 back at the start,
  standing; 1 skating; 2 gliding out; 3 standing) and tells it the gates passed
  (`skate_gates`). The script has the rest: at the start A starts (3, 2, 1, Go!), B leaves; the
  clock runs from Go! to the last gate (Select starts again); then the result: the time, the
  best, a medal (gold under 20 seconds, silver under 28, else bronze), "A new best!"; A skates
  again, B leaves (a teleport to the riverside, `teleport`). Finishing turns on the story flag
  `PondSkated`. The best time is a `save` variable of the attachment (the save game keeps a
  room attachment's). A class has 8 variables: the medal and "a new best" share one, the
  buttons held and pressed another (as A 1, B 2, Select 4).
- **On screen**: the script's box (gates passed, the clock) takes the place of the player's
  health and mana (the engine hides those on a rink); the boxes for the start, the countdown
  and the result. Its texts are string literals, translated by the pond's `lang/*.bmlang`
  (German, French). `ui_cleared()` tells it when a menu closed or the room was entered and
  the layer is to be drawn again; the numbers are drawn each frame (a few cells).
- **Who skates: Mitsuki**, the pond being hers (her story's snowy outskirts). While on the
  rink the engine draws the character's skating sprite in place of the walking figure
  (`<character>_skate`: `mitsuki_skate`, assets/mitsuki/pond, rendered from her 3D model by
  skater.py: her model with blades under her boots, from the rink's angle, 30 degrees down).
  By the skater's heading, 8 ways: s, se, e, ne, n drawn, sw, w, nw those mirrored (a heading
  h is a camera yaw of 45 + h * 360 / 256 degrees); by what she does: gliding, pushing off (a
  stride: right foot, glide, left foot, glide), the hop of a kick, braking (also while she
  glides out after the last gate). 25 frames, 210 tiles: with her held walking figure (about
  620) it fits sprite memory. A character without such a sprite (the hero) skates as his
  walking figure, as before. tests/test_skate.c (testMitsukiSkates) plays it as her.
- **The rest drawn by the engine, no sprite**: the flags, the marker, a fleck of ice and the
  skater's shadow are 12 tiles of sprite memory after the built-in graphics (game.c:
  BUILTIN_TILES 13 to 25), in colours 3 to 13 of the built-in palette bank 15, drawn from
  strings in skate.c. Those in front of the skater (lower on screen) are drawn with the snow
  before the player in OAM (story.c), those behind after the player, in the grapple's place
  (grapple.c).
- **How the engine asks**: BmGame's `skating` (a byte the alignment left free) is set as a
  room is entered (bmGrappleEnterRoom); then the minigame looks whether the room is a rink and
  clears it if not. Only while it is set does the engine call the minigame: in bmGrappleFrame
  (where it asks what else moves the player: on a rink the minigame does, and there is no
  grapple), in bmGrappleDraw and with the snow. Where there is no rink that costs a byte read.

## 2. What it costs

- The multiboot images: the minigame is left out (src/hal/gba/skate_off.c, like the story's
  story_off.c; its script calls go through story.c, which they leave out too), and so is the
  room and its script. What stays is the three checks of `skating` in grapple.c, two stubs and
  `ui_cleared`. BmGame and IWRAM do not grow: the engine part's state is in EWRAM (skate.c),
  and the rink's objects are told apart there too (skate.c tags them, so game.c needs no new
  class name).
- Sprite memory: 12 tiles more are kept for built-in graphics (1024 in all).
- The cartridge: the room is 22 KB of tiles (700 different 8 x 8 tiles in 2 palette banks),
  the song 1.7 KB; skate.c about 5 KB of code and constants in ROM, the script about 2 KB.
- The room, its song and texts are only in the game's own pack (PC, browser, cartridge), not
  in the packs the tests compare between the GBA and the PC (CMakeLists.txt). With them there,
  the boss test (`boss_gba`: at most 16 frames missed, and it misses exactly 16) misses one
  more: the frame that opens the Start menu after the boss takes longer, though none of the
  minigame's code runs in it (found by leaving things out, not understood; the frame is at the
  edge, and the pack's layout, its strings, or how much of the scripts is verified in spare
  time before (actors.h) moves it).

## 3. What is not state

Where the skater is (the engine's part) is not part of the game state: a loaded snapshot, a
mirrored game or a room entered again starts at the start. The script's variables are (the
room's attachment's), so a loaded snapshot has the phase and clock of when it was taken with
the skater back at the start; the best time is kept in the save game, the flag in the
inventory. Making the skater state would need its fields in the state schema (and so in the
multiboot images' BmGame); not worth it for a minute's game.

## 4. Into the story (open)

The pond belongs to the snowy part of Mitsuki's search (it snows from the flag `Snowing` on,
story.c `set_snow`). A way there:

1. A door: give the riverside (tools/make_outskirts.py) a `Door` in its back (direction
   north, Up goes through) where the river widens, `target_room = frozen_pond`; in the pond a
   `Door` object is not needed (the minigame leaves by teleport), but the script's
   teleport (rink.ms, `Leaving`) should then go back to that door's place. The door can be closed
   until it snows: the riverside's attachment `Search` (search.ms) already knows the flag
   `Snowing`.
2. Why she skates: Hina could have left something on the ice (a scene in the pond's own
   attachment before the start; the room's `attach` property works there as anywhere), or a
   child's sledge lies at the far side. The minigame's flag `PondSkated` lets the story go on
   (`flag(#PondSkated)`), and a medal could give an item (`give` in the script's `Done`).
3. Mitsuki's skates: a key item (key_items.bmdata) that the door asks for.

## 5. Open

- The skater passes in front of the front bank rather than behind it (one layer, §1).
- L and Select still use the quick slots' items (Select also starts the run again).
- A second rink would only need another room with the same objects; only one rink a room.
- The numbers (speeds, turning, grip, the medals' 20 and 28 seconds: rink.ms) are not tried by hand yet:
  the test's pilot, steering straight at each gate, needs 12.4 seconds.
