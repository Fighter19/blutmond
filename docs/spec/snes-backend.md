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
| map entries | queued and written in the vertical blank (128 a frame); more than that, or tiles, switch the screen off until the next frame |
| line scroll (`bmBgSetLineScrollX`) | not yet |

Buttons: B and A jump (the GBA's A), Y and X are the GBA's B.

## 3. What is missing

- **Speed.** Standing still the game runs at full speed (60 frames a second). While the map
  scrolls it misses the vertical blank in about one frame of three (64 frames of the game
  take 88 of the screen). `snesrun --profile` and `snesprof` show where the time goes: the
  32-bit positions, the collision checks on them, and the map cells that scrolling brings
  in. The build uses `-O3 -flto`, which is a fifth of the speed.
- **Sound.** `src/hal/snes/sound_snes.c` is the sound engine's interface doing nothing. The
  engine mixes samples for the GBA; the SNES needs a player for its sound processor.
- **Save memory**, the live link, the debugger: stubs.
- The third background layer (4 colours on the SNES) and line scroll.

## 4. What it took in the engine

- `shared.h`: `BM_PLATFORM_SNES` puts the large tables into the second bank of RAM.
- `floorDiv` in `collision.c` and `body.c` shifts for the cell sizes 8 and 16 instead of
  dividing.

The compiler has a 16-bit `int`. The engine's fixed-width types made that a non-event, with
one thing to remember: `32 * 1024` is an overflow there.
