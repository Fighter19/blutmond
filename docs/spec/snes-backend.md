# The SNES back end

Version 0.1: a first one. It shows the test level and lets the player walk through it, in an
emulator; it has not run on a console. `tools/build_snes.sh` builds it with the compiler and
the development kit of [snes-dk](https://github.com/Fighter19/snes-dk).

```
tools/build_snes.sh <snes-dk>/build/sdk build/bmcook     # build-snes/game.sfc
<snes-dk>/build/sdk/bin/snesrun --frames 300 --screenshot shot.ppm build-snes/game.sfc
```

## 1. Where it joins the engine

Not at the HAL's video functions. Those speak the GBA's registers, video memory and OAM
([gba-backend.md](gba-backend.md)), and the SNES differs in each. The video API
(`src/graphics/public/video.h`) is what the engine draws through, so
`src/hal/snes/video_snes.c` implements that API in place of `graphics/public/video.c`.
`src/hal/snes/hal_snes.c` has the rest of the HAL, and `apps/game_snes/main.c` the game loop
without live link, snapshots and autoplay.

Packs are cooked with `--profile snes`: background tiles as bit planes, map entries in the
SNES's layout, 8 palette banks, two 16-colour layers.

## 2. How the API is mapped

| API | SNES |
|---|---|
| picture of 240x160 | centred on 256x224: window 1 cuts the sides off, an HDMA table on the brightness the top and bottom |
| background layers | mode 1; the two 16-colour layers, given to the API's layers in the order of their priorities. A third layer is not shown |
| char blocks 0-1 | video memory 0x0000-0x7FFF (1024 tiles) |
| screen blocks 24-31 | 0x8000-0xBFFF; 64x32 maps as on the GBA |
| sprite tiles | 0xC000-0xFFFF (512 tiles); packs and the engine have them in the GBA's format, `bmTilesLoadObj` converts |
| a sprite | 8x8 hardware sprites, one per tile, so that a sprite's tiles are numbered one after the other as with the GBA's 1D mapping |
| palette banks | 8 for backgrounds, 8 for sprites (a bank number counts modulo 8) |
| scroll, OAM | kept in RAM and written in the vertical blank |
| map entries | queued in RAM (2048) and written in the vertical blank; more than 128 in a frame switch the screen off for that frame. `bmMapLoad` touches no hardware register, so that the loops that call it can be optimized |
| map columns (`bmMapLoadColumn`) | one DMA transfer each in the vertical blank, with the address stepping by 32 words (up to 8 a frame, more become cells) |
| line scroll (`bmBgSetLineScrollX`) | not yet |

Buttons: B and A jump (the GBA's A), Y and X are the GBA's B.

## 3. What is missing

- **Speed.** Full speed (60 frames a second) standing still and while the map scrolls, in the
  emulator. The worst frame of the scrolling test, where both layers bring in a column, takes
  214 of 228 lines; the average is 153. A build with `-DBM_SNES_STATS` prints the load every
  64 frames (that frame then misses its blank), `-DBM_SNES_SPIKES` the load of each frame
  from game frame 160 to 207. `snesrun --profile` and `snesprof` show where the time goes.
- **Sound.** `src/hal/snes/sound_snes.c` is the sound engine's interface doing nothing. The
  engine mixes samples for the GBA; the SNES needs a player for its sound processor.
- **Save memory**, the live link, the debugger: stubs.
- The third background layer (4 colours on the SNES) and line scroll.

## 4. Checking the build

`tools/check_snes_trace.sh` plays the test level on the PC and on the SNES (in the emulator of
snes-dk) with the same buttons and compares the state of the player and the scripted objects
every 8 frames. It found the one difference of the 16-bit int so far (see below).

## 4. What it took in the engine

- `shared.h`: `BM_PLATFORM_SNES` puts the large tables into the second bank of RAM.
- `floorDiv` in `collision.c` and `body.c` shifts for the cell sizes 8 and 16 instead of
  dividing.
- `actors.c`: the anchor of a scripted object was multiplied by 256 in `int`. With 16 bits,
  a door at x = 1016 came out at x = 248, and the player went through it from the other end
  of the room.
- `room.c`: a column is read into a buffer, with a pointer stepping down the map over the rows
  that are in the room, and written with `bmMapLoadColumn`; a row is written in up to three
  runs with `bmMapLoad`. `bmMapLoadColumn` is new in the video API; on the GBA and the PC it
  writes the cells one by one, as before.
- `bmHalVideoLine` on the SNES reads the PPU's line counter.

The compiler has a 16-bit `int`. The engine's fixed-width types made that a non-event, with
one thing to remember: `32 * 1024` is an overflow there.
