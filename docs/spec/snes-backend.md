# The SNES back end

Version 0.2: the cartridge game's rooms, lit, in an emulator; it has not run on a console.
`tools/build_snes.sh` builds it with the compiler and the development kit of
[snes-dk](https://github.com/Fighter19/snes-dk) from a host build of this project, whose
target `game_snes_pack` cooks the pack.

```
tools/build_snes.sh <snes-dk>/build/sdk build        # build-snes/game.sfc
<snes-dk>/build/sdk/bin/snesrun --frames 600 --screenshot shot.ppm build-snes/game.sfc
BM_SNES_FLAGS='-DBM_SNES_ROOM="rural_street"' tools/build_snes.sh ...   # start in a room
```

## 1. Where it joins the engine

Not at the HAL's video functions. Those speak the GBA's registers, video memory and OAM
([gba-backend.md](gba-backend.md)), and the SNES differs in each. The video API
(`src/graphics/public/video.h`) is what the engine draws through, so
`src/hal/snes/video_snes.c` implements that API in place of `graphics/public/video.c`.
`src/hal/snes/hal_snes.c` has the rest of the HAL, and `apps/game_snes/main.c` the game loop
without live link, snapshots and autoplay.

Packs are cooked with `--profile snes`: background and sprite tiles as bit planes (sprite
tiles unpacked, sprite-format.md), map entries in the SNES's layout, 8 palette banks, two
16-colour layers, maps and collision not compressed (no RAM to unpack into), and no chunk
across a 32 KB boundary. The ROM is a 2 MB LoROM (`BM_SNES_HIROM=1`: a HiROM): code and
constants in its first 44 banks of 32 KB, the pack (about 570 KB) in the 20 after them, a
piece in each (`tools/snes_embed_pack.py`, `snes-genld lorom 64 20`); pack.c finds byte k of
it at bank + (k >> 15), address $8000 + (k & $7FFF), since pointer arithmetic stays within a
bank. (In a HiROM the pack is one region, and the offset is added as a number.)

## 2. How the API is mapped

| API | SNES |
|---|---|
| picture of 240x160 | centred on 256x224: window 1 cuts the sides off, an HDMA table on the brightness the top and bottom |
| background layers | mode 1; the two 16-colour layers, given to the API's layers in the order of their priorities. A third layer is not shown |
| char blocks 0-1 | words 0x0000-0x3FFF (1024 tiles) |
| char block 2 (the UI's) | 0x4000-0x47FF, BG3's 256 tiles of 4 colours |
| screen blocks 25-30 | 0x4800-0x5FFF; 64x32 maps as on the GBA (25 the UI's, 26-29 the room's two layers) |
| sprite tiles | 0x6000-0x7FFF (512 tiles); packs have them in the SNES's format, the engine's own in the GBA's (`bmTilesLoadObj` converts) |
| a sprite | 8x8 hardware sprites, one per tile, so that a sprite's tiles are numbered one after the other as with the GBA's 1D mapping |
| palette banks | 8 for backgrounds, 8 for sprites (sprite bank n is palette 7 - n modulo 8: the game gives out banks 0-4; the hit flash 13 and the built-in 14-15 are banks 5-7, palettes 2-0) |
| palette writes | into a copy in RAM, which the vertical blank copies by DMA (the light changes colours every frame) |
| sprite tiles | 512 (the hardware's most). The player's sheets are streamed: only the frame shown is in sprite memory (`bmSpriteSheetStream`), copied by DMA from the ROM; the rest of sprite memory is the room's |
| scroll, OAM | kept in RAM and written in the vertical blank |
| map entries | queued in RAM (2048) in runs of neighbouring cells, a DMA transfer each in the vertical blank; more than 512 cells or 24 runs in a frame switch the screen off for that frame, as does a queue that is full. `bmMapLoad` touches no hardware register, so that the loops that call it can be optimized |
| map columns (`bmMapLoadColumn`) | one DMA transfer each in the vertical blank, with the address stepping by 32 words (up to 8 a frame, more become cells) |
| picture rows | SNES lines 33 to 192; an HDMA table on the brightness keeps the lines above and below dark |
| line tables | scroll registers: HDMA channels 4-6, a table built during the frame into the half not shown; WIN0H: window 1's table; BLDY: the brightness table (a darkening of the whole picture) or one grey for all; BLDALPHA: not there |
| windows | the API's window 0 is window 1 (HDMA channel 3 for its rows); window 1 and the OBJ window are not there. Window 2 cuts the sides off; with a window of the API's on, the sides show the backdrop colour |
| colour effects | DARKEN of all backgrounds and the backdrop: the brightness, which multiplies as the GBA's does; else colour maths: DARKEN halves and takes a grey away, BRIGHTEN adds a grey, ALPHA adds the sub screen (the second targets), halved where the weights are near even. Sprites take part with palettes 4-7 only: the game's sprite banks 0-4 are palettes 7-3 |
| the UI (ui.h: BG 3, char block 2, screen block 25, bank 15) | mode 1's BG3, in front of everything: 4 colours a tile, each tile converted as it comes with one of four BG3 palettes made of the UI's colours (text, frames, then as tiles ask); its new glyphs copied in the vertical blank. Rooms start at palette bank 1 (profile snes, 7 banks), so bank 0's entries are BG3's; entry 0 (the backdrop) is the room's first colour. Sprites in front of everything (priority 0: a speaker's portrait, a marker) would be behind the UI: window 1 cuts the UI out around them (when no effect uses it) |
| save memory | the cartridge's battery-backed RAM: 8 KB at $70:0000 (a LoROM's; a HiROM's at $30:6000), asked for in the header (`tools/build_snes.sh`); the game continues from its last save point as on the GBA. `-DBM_SNES_SAVE_TEST` builds a check that counts starts in it (snes-dk's `retrorun --sram` keeps it between runs) |
| affine sprites | drawn as they are, at the same centre (the SNES has no rotated or scaled sprites) |

Buttons: B and A jump (the GBA's A), Y and X are the GBA's B.

## 3. The light

Rooms lit by their palettes (lighting.md) work as on the GBA: the cooker bakes each pixel's
level of light into the room's colours, and every frame the light's flicker picks one of the
cached palettes. The SNES has 8 background palette banks against the GBA's 15, so the cooker
takes fewer levels of light where the (colour, level) pairs do not fit (rural street 3 instead
of 6, Mitsuki's home 2 instead of 3, the park and the shrine path 3 instead of 4; the report
says so). A light layer (`lighting = layer`) needs a third 16-colour background and blending
with weights, which mode 1 does not have: those rooms are baked into the palettes instead.
Sprites are lit by the direction they face, as on the GBA.

## 4. What is missing

- **Speed.** The game merged from `develop` (scripts for everything, figures, the light) runs
  at about 20 frames a second in the rural street and in the test level (64 game frames in
  192 to 194 of the screen's), up from 12: the scripts are compiled into the ROM as C (the
  cooker's `--script-c`, `BM_NATIVE_STATIC`), story flags keep their names' hashes, the light
  works out its flicker steps once a room, and the compiler and runtime multiply and copy
  faster. Sprites are lit in 16 bits (light.c, `BM_LIGHT_NARROW`: directions as vectors of
  length 128, products by one factor at a time with the PPU's multiplier, `bmHalMulSet`; the
  kernel in assembly, `light_kernel.s`), again when a figure moves 8 pixels, a bank lit again
  costing about a tenth of a frame where it cost two; the PC's exact lighting and this one
  differ by at most two steps of 31 in a few colours. While the game is behind, every other
  frame is not shown (`presentSkip`: its sprites, effects and light are left out, the next
  one is drawn without waiting for the blank). The runtime divides by 8-bit divisors with the
  CPU's divider and takes short ways for 32- and 64-bit division. Video frames for 64 game
  frames, standing (NTSC; PAL in Mesen): test level 97 (96), rural street 161 (129), torch hall
  129 (107), shrine path 138 (106), Mitsuki's home 163 (160), riverside 160-176 (140-148),
  park 172-180 (140-148). What is left is spread thin: the scripts and their host, building
  the sprites (each an 8x8 hardware sprite per tile), the player's physics, saving and
  restoring the compiler's registers at calls (about 7%). `snesrun --profile` with `snesprof`,
  and a build with `-g` and `llvm-symbolizer`, show where (`--calls` adds who calls what, but
  slows the program it measures: its cycles are not the game's).
- **Sound.** The sound processor plays the songs itself: `src/hal/snes/sound_spc.s` (SPC700,
  assembled by `tools/spcasm.py`) is the engine's sequencer, envelopes, layers and fades, and
  `tools/snes_sound.py` makes the image it runs from: the program, the samples as BRR (the
  engine's waves and noise sampled), every song of the pack as data for it, the echo buffer at
  the top. `sound_snes.c` loads it once at start-up (the boot program places a 50-byte loader
  that takes three bytes a handshake: about 0.9 s) and sends commands through the four ports.
  Pitches and timing are the PC's (checked on a recording from bsnes). Not played: a room's
  acoustics and the effects' echo (the DSP has one echo, the music song's), the editor's preview.
- The live link, the debugger: stubs.
- **Puddles** reflect through a background of their own: not shown; the puddle is a dark hole.
- Line scroll. A room's third layer, a foreground, is painted over its main layer by the
  cooker, its cells in front of the sprites (the SNES map entries' priority bit): the part of
  the main layer in those cells is in front of the sprites too.
- More than 5 sprite palettes in a room: the rest are not drawn (the engine no longer reloads
  sprite memory every frame trying). The cooker lets sprites of one palette and no light share
  palettes (15 sprites share 5 in the game), and the engine draws sprites of the same colours
  with one bank.
- The UI's mini-map has more colours than BG3's palettes hold: drawn with the nearest ones.

## 5. Checking the build

### Other emulators

`tools/check_snes_emulators.sh` (after `tools/check_snes_trace.sh`) runs the build in
snes9x and bsnes-mercury (libretro cores, through snes-dk's `retrorun`), and with
`BSNES_CORE` and `MESEN` set in byuu's bsnes v115 (accurate settings, power-on state at
random) and Mesen 2 (power-on state at random; snes-dk's docs/EMULATORS.md says how to build
both): the trace's checksum over 4000 frames of play must be the PC's, and the game must
run. All four agree with the PC, and Mesen reports no access to video memory, the palette or
the sprites while the picture is drawn (in the trace, standing in the rural street, and
scrolling through the test level). Its reports of uninitialized reads are all byte loads
that read the byte after (the compiler's `lda`, `and #$ff`). Pictures look the same in
LakeSnes, snes9x, bsnes-mercury, bsnes v115, Mesen 2 and Mednafen. MAME needs the sound
processor's boot ROM, which is not free.

The vertical blank's work (sprites, palette, map cells, sprite tiles) has to end before the
picture starts, or a console ignores what comes after: map cells go in runs, a DMA transfer
each, and a build with `-DBM_SNES_STATS` prints the line the work ended on (at most 254 of
262 while the map scrolls) and how many frames ran over.


`tools/check_snes_trace.sh` plays the test level on the PC and on the SNES (in the emulator of
snes-dk) with the same buttons and compares the state of the player and the scripted objects
every 8 frames. It found the one difference of the 16-bit int so far (see below).

## 6. What it took in the engine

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
- `BM_FIX` multiplies by a 32-bit 256; shifts of `1u` by 16 or more are `(uint32_t)1`
  (`ui.c`, `game.c`, `actors.c`, `grapple.c`, `light.c`); `labs` for 32-bit values
  (`puzzle.c`).
- `ppu.h`: the software PPU's state is left out on the SNES (larger than an object may be).
- `color.c`: colour correction and `bmPaletteWrite` moved out of `video.c`, which the SNES
  replaces.
- `game.h`: 5 sprite palette banks and 512 tiles on the SNES; the player's sheets streamed.
- `game.c`: a sheet that misses a palette bank while every bank holds one drawn this frame or
  the last stays missing instead of forgetting and reloading all of sprite memory.

The compiler has a 16-bit `int`. The engine's fixed-width types made that a non-event, with
one thing to remember: `32 * 1024` is an overflow there.
