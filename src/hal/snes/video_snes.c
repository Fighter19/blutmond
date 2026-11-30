/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The video API (video.h) on the SNES. The GBA version describes the GBA's video registers
// to the HAL; the SNES is different enough that this file implements the API itself:
//
//   - Mode 1, of which the two 16-colour layers are used. The hardware draws its first layer
//     in front of its second; the layers of the API go to them in the order of their
//     priorities.
//   - The picture is the GBA's 240x160, centred on the SNES's 256x224: windows cut the sides
//     off, a line table on the brightness the top and the bottom.
//   - Video memory can only be written while the picture is not drawn. Map cells wait in a
//     queue in RAM, which the vertical blank writes; when there are more than the blank has
//     time for (a room being shown), the screen goes off for a frame. bmMapLoad itself
//     touches no hardware register: it is called for every cell of a map column, and a
//     volatile access in that loop would keep the compiler from keeping anything in
//     registers across it. Tiles are larger and switch the screen off at once.
//   - The video memory of the GBA as the API sees it (char blocks, screen blocks, sprite
//     tiles) is laid into the SNES's 64 KB (word addresses):
//       char blocks 0-1      0x0000-0x3FFF   1024 tiles of 16 colours
//       char block 2         0x4000-0x47FF   the UI's 256 tiles, as BG3's of 4 colours
//       screen blocks 25-30  0x4800-0x5FFF   (25 the UI's, 26-29 the room's two layers)
//       sprite tiles         0x6000-0x7FFF   512 tiles
//   - The UI (ui.h: background 3, char block 2, screen block 25, palette bank 15) is mode 1's
//     BG3, in front of everything. Its tiles have 4 colours each here: they are converted as
//     they come, each with the BG3 palette that holds its colours (four palettes, made of the
//     UI's 15 colours as the tiles ask for them, in palette entries 1-15). Rooms' palettes
//     start at bank 1 (profile snes), so bank 0 is the UI's; entry 16, the room's first
//     colour, is the backdrop, entry 0.
//   - A sprite is put together from 8x8 hardware sprites, which keeps the GBA's way of
//     numbering a sprite's tiles one after the other. Sprite tiles come in the GBA's format
//     (the packs have them so) and are converted when they are loaded.

#include "video.h"

#include "hal.h"
#include "ppu.h"

#include <snes.h>
#include <stddef.h>
#include <string.h>

#define OFFSET_X 8
#define OFFSET_Y 32

// Map cells a frame can bring in (both layers of a room shown at once are 2 x 32 x 22), and
// those a vertical blank has time for.
#define MAP_QUEUE 2048
#define MAP_RUNS 96
// What the vertical blank has time for: cells (two bytes of DMA each) and runs (one DMA
// transfer each).
// (NTSC: 37 lines of vertical blank. A PAL console has 87: twice as much is written in it
// there, s_pal.)
#define MAP_QUEUE_VBLANK (s_pal ? 1024 : 512)
#define MAP_RUNS_VBLANK (s_pal ? 48 : 24)
static bool s_pal;
#define OAM_SPRITES 128

// A hardware sprite's place (x in the low byte, y in the high) and its tile and attributes.
typedef struct { uint16_t place, tile; } OamEntry;
// (bm_snes_oam: oam_build.s writes it.)
union BmSnesOam { uint8_t b[OAM_SPRITES * 4 + OAM_SPRITES / 4]; OamEntry e[OAM_SPRITES]; } bm_snes_oam BM_EWRAM_BSS;
#define s_oam bm_snes_oam.b
#define s_oamEntries bm_snes_oam.e
static BmSprite s_sprites[BM_SPRITE_COUNT] BM_EWRAM_BSS;
static bool s_spritesDirty;
// Sprites from here on have never been shown.
static uint8_t s_spriteEnd, s_visibleCount;   // (sprites from s_spriteEnd on are hidden)

// Per layer of the API: the hardware layer it is on, and its registers' values.
#define HW_LAYERS 2
#define NO_LAYER 0xFF
static uint8_t s_hw[BM_BG_COUNT];
static uint8_t s_priority[BM_BG_COUNT];
static uint8_t s_screen[BM_BG_COUNT];
static uint8_t s_tileBase[BM_BG_COUNT];
static bool s_configured[BM_BG_COUNT];
static uint8_t s_layerMask;
static bool s_spritesOn;

static uint16_t s_scrollX[BM_BG_COUNT], s_scrollY[BM_BG_COUNT];
static bool s_scrollDirty;

// Map cells waiting for the vertical blank: word address and value.
// The cells in runs of neighbouring addresses (a row of a room's map is one), each written
// with one DMA transfer.
static uint16_t s_queueValue[MAP_QUEUE] BM_EWRAM_BSS;
static uint16_t s_queued;
static uint16_t s_runAddress[MAP_RUNS], s_runStart[MAP_RUNS], s_runCount[MAP_RUNS];
static uint8_t s_runs;

// Columns of map cells waiting for the vertical blank, each written with one DMA transfer
// with the address stepping by 32 words. They are older than any cell in the queue above:
// before a cell is queued after a column, the columns become cells (see queueColumnsAsCells).
#define COLUMN_JOBS 8
static uint16_t s_columnAddress[COLUMN_JOBS];
static uint8_t s_columnCount[COLUMN_JOBS];
static uint16_t s_columnData[COLUMN_JOBS][32] BM_EWRAM_BSS;
static uint8_t s_columns;

// Frames whose vertical blank work ran into the picture, and the latest line it ended on
// (262 and up: the next frame's lines).
uint16_t bm_snes_vblank_overruns, bm_snes_vblank_last;
uint16_t bm_snes_blanks;   // frames the screen was switched off in (blank(); for BM_SNES_STATS)

// The box (picture pixels: left, top, right, bottom; left == right: none) around the sprites in
// front of everything (priority 0: a speaker's portrait, a marker). The UI is in front of all
// sprites here (BG3's high priority), so it is cut out there with window 1 (buildEffects).
static uint8_t s_front[4], s_frontShown[4];

// The BG3 palette (0-3) each of the UI's tiles is drawn with (uiTiles).
static uint8_t s_uiTilePalette[256];

// hal_snes.c: the colours written since the last time, to palette memory.
void bm_snes_palette_flush(void);

static void flushObjTiles(void);
static void buildEffects(void);
static void startHdma(void);
static uint8_t s_winEnable;
static BmBlendEffect s_effect;
static uint16_t s_lineReg[3];
static const uint16_t *s_win0h;
static bool s_bldyTable, s_effectsDirty;

// The screen is off until the next frame, so video memory can be written right away.
static bool s_blanked;


// Writes the queued columns (in the vertical blank, or with the screen off).
static void flushColumns(void)
{
  for (uint8_t j = 0; j < s_columns; j++)
  {
    uint32_t source = (uint32_t)(uintptr_t)s_columnData[j];
    REG_VMAIN = 0x81;                 // the address steps by 32 words
    REG_VMADD = s_columnAddress[j];
    REG_DMAP(0) = 0x01;
    REG_BBAD(0) = 0x18;
    REG_A1T(0) = (uint16_t)source;
    REG_A1B(0) = (uint8_t)(source >> 16);
    REG_DAS(0) = (uint16_t)(s_columnCount[j] * 2u);
    snes_dma_run(0);
  }
  s_columns = 0;
  REG_VMAIN = 0x80;
}

static void flushQueue(void)
{
  for (uint8_t r = 0; r < s_runs; r++)
  {
    uint32_t source = (uint32_t)(uintptr_t)&s_queueValue[s_runStart[r]];
    REG_VMADD = s_runAddress[r];
    REG_DMAP(0) = 0x01;
    REG_BBAD(0) = 0x18;
    REG_A1T(0) = (uint16_t)source;
    REG_A1B(0) = (uint8_t)(source >> 16);
    REG_DAS(0) = (uint16_t)(s_runCount[r] * 2u);
    snes_dma_run(0);
  }
  s_queued = 0;
  s_runs = 0;
}

// The line the picture is at (0 to 261, PAL 311; from 225 on the vertical blank).
static uint16_t currentLine(void)
{
  (void)REG_SLHV;
  uint16_t line = REG_OPVCT;
  line = (uint16_t)(line | ((REG_OPVCT & 1) << 8));
  (void)REG_STAT78;
  return line;
}

// Waits for the next line to begin.
static void nextLine(void)
{
  uint16_t line = currentLine();
  while (currentLine() == line) {}
}

static void brightTableBlank(bool on);

static void blank(void)
{
  if (s_blanked) return;
  s_blanked = true;
  bm_snes_blanks++;
  // The screen off for the rest of the frame. The brightness line table (HDMA channel 7) would
  // switch it on again: its values get the forced blank bit instead. (HDMA is not switched off
  // in the picture: on a console that spoils a later DMA copy, which emulators do not show;
  // the engine's self test found it.)
  brightTableBlank(true);
  REG_INIDISP = 0x80;
  // Video memory takes writes from the next line on: on a console what is written in the rest
  // of this one may be lost (emulators take it at once). The engine's self test checks it
  // (bmHalSelfTest).
  nextLine();
  REG_VMAIN = 0x80;
  flushQueue();
  flushColumns();
  flushObjTiles();
  bm_snes_palette_flush();
}

// The word address in the SNES's video memory of a byte offset in the GBA's background
// memory, or 0xFFFF where there is nothing.

// The word address of screen block `block` (see the top of the file), 0xFFFF if it has none.
#define UI_SCREEN_BLOCK 25
#define UI_CHAR_BLOCK 2
#define UI_TILES 0x4000u
static uint16_t mapAddress(uint8_t block)
{
  if (block < 25 || block > 30) return 0xFFFF;
  return (uint16_t)(0x4800u + ((uint16_t)(block - 25) << 10));
}

void bmVideoInit(void)
{
  s_pal = (REG_STAT78 & 0x10) != 0;   // ($213F bit 4: a PAL console)
  s_blanked = false;
  blank();
  REG_BGMODE = 0x09;      // mode 1, BG3's tiles of high priority in front of everything
  REG_BG34NBA = (uint8_t)(UI_TILES >> 12);
  REG_OBSEL = 0x03;       // 8x8 and 16x16 sprites, tiles at word 0x6000
  REG_TM = 0;
  // Window 2 is the picture; outside of it nothing is drawn, and (without a window of the
  // API's) the colour window clips the sides to black. The rest: buildEffects.
  REG_WH2 = OFFSET_X;
  REG_WH3 = OFFSET_X + BM_HAL_SCREEN_WIDTH - 1;
  REG_W34SEL = 0x0C;      // BG3 (the UI): off outside window 2 as well
  REG_WBGLOG = 0;
  REG_WOBJLOG = 0;
  REG_TMW = 0x17;
  REG_TSW = 0x17;
  REG_DMAP(7) = 0x00;
  REG_BBAD(7) = 0x00;
  s_winEnable = 0;
  s_effect = BM_BLEND_NONE;
  for (uint8_t i = 0; i < 3; i++) s_lineReg[i] = 0;
  s_win0h = NULL;
  s_bldyTable = false;
  buildEffects();
  s_effectsDirty = false;

  for (int i = 0; i < BM_SPRITE_COUNT; i++) s_sprites[i].visible = false;
  s_spriteEnd = 0;
  s_visibleCount = 0;
  s_spritesDirty = true;
  for (int i = 0; i < BM_BG_COUNT; i++)
  {
    s_scrollX[i] = s_scrollY[i] = 0;
    s_configured[i] = false;
    s_hw[i] = NO_LAYER;
  }
  s_layerMask = 0;
  s_spritesOn = false;
  s_scrollDirty = true;
  s_queued = 0;
  s_runs = 0;
  s_columns = 0;
  snes_enable_vblank();
}

// Gives the layers that are set up their hardware layers, the one with the lowest priority
// number first, and writes the registers.
static void assignLayers(void)
{
  uint8_t next = 0, tileBases = 0, shown = 0;
  for (uint8_t priority = 0; priority < 4; priority++)
  {
    for (uint8_t bg = 0; bg < BM_BG_COUNT; bg++)
    {
      if (!s_configured[bg] || s_priority[bg] != priority) continue;
      if (s_tileBase[bg] == 0xFF)
      {
        // The UI: BG3.
        s_hw[bg] = 2;
        REG_BG3SC = s_screen[bg];
        if (s_layerMask & (1 << bg)) shown |= 0x04;
        continue;
      }
      if (next == HW_LAYERS)
      {
        s_hw[bg] = NO_LAYER;
        continue;
      }
      s_hw[bg] = next;
      SNES_REG8(0x2107 + next) = s_screen[bg];
      tileBases |= (uint8_t)(s_tileBase[bg] << (next * 4));
      if (s_layerMask & (1 << bg)) shown |= (uint8_t)(1 << next);
      next++;
    }
  }
  REG_BG12NBA = tileBases;
  REG_TM = (uint8_t)(shown | (s_spritesOn ? 0x10 : 0));
  s_scrollDirty = true;
}

void bmVideoSetLayers(uint8_t bgMask, bool sprites)
{
  s_layerMask = bgMask;
  s_spritesOn = sprites;
  assignLayers();
}

void bmVideoShowBg(uint8_t bg, bool shown)
{
  if (bg >= BM_BG_COUNT) return;
  uint8_t mask = shown ? (uint8_t)(s_layerMask | (1u << bg)) : (uint8_t)(s_layerMask & ~(1u << bg));
  if (mask == s_layerMask) return;
  s_layerMask = mask;
  assignLayers();
}

void bmVideoSetSpriteMapping1D(bool oneDimensional)
{
  (void)oneDimensional;   // always: see the top of the file
}

BmResult bmBgSetup(uint8_t bg, const BmBgInfo *pInfo)
{
  if (bg >= BM_BG_COUNT || pInfo == NULL || pInfo->charBlock > 3 || pInfo->screenBlock > 31 ||
      pInfo->priority > 3 || (unsigned)pInfo->size > 3)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  uint16_t map = mapAddress(pInfo->screenBlock);
  bool ui = pInfo->charBlock == UI_CHAR_BLOCK && pInfo->screenBlock == UI_SCREEN_BLOCK;
  if ((pInfo->charBlock > 1 && !ui) || pInfo->colors256 || map == 0xFFFF)
  {
    return BM_ERROR_INVALID_ARGUMENT;   // not on this hardware
  }
  s_configured[bg] = true;
  s_priority[bg] = pInfo->priority;
  s_screen[bg] = (uint8_t)(((map >> 8) & 0xFC) | (unsigned)pInfo->size);
  s_tileBase[bg] = ui ? 0xFF : (uint8_t)(pInfo->charBlock * 2);   // in units of 0x1000 words; 0xFF: the UI
  assignLayers();
  return BM_SUCCESS;
}

void bmBgSetScroll(uint8_t bg, int16_t x, int16_t y)
{
  if (bg < BM_BG_COUNT)
  {
    s_scrollX[bg] = (uint16_t)(x - OFFSET_X);
    // The first line drawn is line 1 of the layer.
    s_scrollY[bg] = (uint16_t)(y - OFFSET_Y - 1);
    s_scrollDirty = true;
  }
}

BmResult bmBgSetLineScrollX(uint8_t bg, const int16_t *pOffsets)
{
  (void)pOffsets;
  // Not yet: it needs a second line table.
  return bg < BM_BG_COUNT ? BM_SUCCESS : BM_ERROR_INVALID_ARGUMENT;
}

void bmPaletteLoadBg(uint16_t first, const BmColor *pColors, uint16_t count)
{
  if (first >= 256) return;
  if (first + count > 256) count = (uint16_t)(256 - first);
  bmPaletteWrite(first, &pColors[0].color, count);
}

void bmPaletteLoadObj(uint16_t first, const BmColor *pColors, uint16_t count)
{
  if (first >= 256) return;
  if (first + count > 256) count = (uint16_t)(256 - first);
  bmPaletteWrite((uint16_t)(BM_HAL_PALETTE_OBJ_OFFSET + first), &pColors[0].color, count);
}

static BmResult uiTiles(uint16_t tileIndex, const uint8_t *pData, uint32_t size);

static bool stageTiles(uint16_t address, const void *pData, uint32_t size);

BmResult bmTilesLoadBg(uint8_t charBlock, uint16_t tileIndex, const void *pData, uint32_t size)
{
  if (charBlock == UI_CHAR_BLOCK) return uiTiles(tileIndex, pData, size);
  uint32_t offset = charBlock * 0x4000u + tileIndex * 32u;
  if (charBlock > 1 || pData == NULL || (size & 1) || offset + size > 0x8000u)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  // A few tiles (snow on the ground, story.c) wait for the vertical blank as sprite tiles do;
  // more (a room's) are written at once with the screen off.
  if (size <= 256 && stageTiles((uint16_t)(offset >> 1), pData, size)) return BM_SUCCESS;
  blank();
  snes_vram_write((uint16_t)(offset >> 1), pData, (uint16_t)size);
  return BM_SUCCESS;
}

// A tile of 4-bit pixels, low nibble left, as rows of bit planes 0 and 1 followed by rows of
// bit planes 2 and 3.
static void convertTile(const uint8_t *pIn, uint8_t *pOut)
{
  for (uint8_t y = 0; y < 8; y++)
  {
    uint8_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
    for (uint8_t b = 0; b < 4; b++)
    {
      uint8_t two = pIn[y * 4 + b];
      for (uint8_t half = 0; half < 2; half++)
      {
        uint8_t v = half ? two >> 4 : two & 15;
        p0 = (uint8_t)((p0 << 1) | (v & 1));
        p1 = (uint8_t)((p1 << 1) | ((v >> 1) & 1));
        p2 = (uint8_t)((p2 << 1) | ((v >> 2) & 1));
        p3 = (uint8_t)((p3 << 1) | (v >> 3));
      }
    }
    pOut[y * 2] = p0;
    pOut[y * 2 + 1] = p1;
    pOut[16 + y * 2] = p2;
    pOut[16 + y * 2 + 1] = p3;
  }
}

// Sprite tiles that change while the game runs (animation frames streamed from the pack, the
// engine's own) are copied by DMA in the vertical blank: tiles in the SNES's format straight
// from where they are, tiles in the GBA's converted into a buffer first. What is more than the
// blank has time for (OBJ_BUDGET bytes) switches the screen off and is written at once, as
// background tiles are.
#define OBJ_STAGE 2048
#define OBJ_JOBS 48
#define OBJ_JOBS_VBLANK (s_pal ? 48 : 24)
#define OBJ_BUDGET (s_pal ? 6144 : 3072)
static uint8_t s_objStage[OBJ_STAGE] BM_EWRAM_BSS;
static uint16_t s_objStaged, s_objBytes;
static uint32_t s_objJobSource[OBJ_JOBS];
static uint16_t s_objJobAddress[OBJ_JOBS], s_objJobSize[OBJ_JOBS];
static uint8_t s_objJobs;

static void flushObjTiles(void)
{
  for (uint8_t j = 0; j < s_objJobs; j++)
  {
    uint32_t source = s_objJobSource[j];
    REG_VMADD = s_objJobAddress[j];
    REG_DMAP(0) = 0x01;
    REG_BBAD(0) = 0x18;
    REG_A1T(0) = (uint16_t)source;
    REG_A1B(0) = (uint8_t)(source >> 16);
    REG_DAS(0) = s_objJobSize[j];
    snes_dma_run(0);
  }
  s_objJobs = 0;
  s_objStaged = 0;
  s_objBytes = 0;
}

// Whether a copy of `size` bytes can wait for the vertical blank.
static bool objCanWait(uint32_t size)
{
  return !s_blanked && s_objJobs < OBJ_JOBS_VBLANK && size <= (uint32_t)(OBJ_BUDGET - s_objBytes);
}

static void objJob(uint16_t address, uint32_t source, uint16_t size)
{
  uint8_t j = s_objJobs++;
  s_objJobAddress[j] = address;
  s_objJobSource[j] = source;
  s_objJobSize[j] = size;
  s_objBytes = (uint16_t)(s_objBytes + size);
}

// Tiles copied into the stage, written in the vertical blank. False if they do not fit there.
static bool stageTiles(uint16_t address, const void *pData, uint32_t size)
{
  if (!objCanWait(size) || size > (uint32_t)(OBJ_STAGE - s_objStaged)) return false;
  uint8_t *to = s_objStage + s_objStaged;
  memcpy(to, pData, size);
  objJob(address, (uint32_t)(uintptr_t)to, (uint16_t)size);
  s_objStaged = (uint16_t)(s_objStaged + size);
  return true;
}

BmResult bmTilesLoadObj(uint16_t tileIndex, const void *pData, uint32_t size)
{
  uint32_t offset = tileIndex * 32u;
  if (pData == NULL || (size & 31) || offset + size > 0x4000u)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  const uint8_t *p = pData;
  uint16_t address = (uint16_t)(0x6000u + (offset >> 1));
  if (objCanWait(size) && size <= (uint32_t)(OBJ_STAGE - s_objStaged))
  {
    uint8_t *to = s_objStage + s_objStaged;
    for (uint16_t t = 0; t < (uint16_t)size; t += 32) convertTile(p + t, to + t);
    objJob(address, (uint32_t)(uintptr_t)to, (uint16_t)size);
    s_objStaged = (uint16_t)(s_objStaged + size);
    return BM_SUCCESS;
  }
  blank();
  static uint8_t s_tiles[8 * 32] BM_EWRAM_BSS;
  while (size != 0)
  {
    uint16_t n = size > sizeof(s_tiles) ? (uint16_t)sizeof(s_tiles) : (uint16_t)size;
    for (uint16_t t = 0; t < n; t += 32) convertTile(p + t, s_tiles + t);
    snes_vram_write(address, s_tiles, n);
    address = (uint16_t)(address + n / 2);
    p += n;
    size -= n;
  }
  return BM_SUCCESS;
}

BmResult bmTilesLoadObjNative(uint16_t tileIndex, const void *pData, uint32_t size)
{
  uint32_t offset = tileIndex * 32u;
  if (pData == NULL || (size & 31) || offset + size > 0x4000u)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  uint16_t address = (uint16_t)(0x6000u + (offset >> 1));
  if (objCanWait(size))
  {
    objJob(address, (uint32_t)(uintptr_t)pData, (uint16_t)size);
    return BM_SUCCESS;
  }
  blank();
  snes_vram_write(address, pData, (uint16_t)size);
  return BM_SUCCESS;
}

// --- The UI's tiles and colours ---------------------------------------------------------------
//
// BG3 has 4 colours a tile, the UI 15. Four BG3 palettes (entries 1-3 of palette entries 0-15)
// hold UI colours as the tiles need them: text (ink, shadow, a frame's inside) and frames
// (inside, borders) first; the others when a tile asks for colours no palette has.

static uint16_t s_uiColour[16];
static uint8_t s_uiSlot[4][3] = { { 1, 2, 3 }, { 3, 4, 5 }, { 0, 0, 0 }, { 0, 0, 0 } };

void bm_snes_cgram_set(uint8_t index, uint16_t colour);

static void uiSlotsWritten(uint8_t p)
{
  for (uint8_t k = 0; k < 3; k++) bm_snes_cgram_set((uint8_t)(p * 4 + 1 + k), s_uiColour[s_uiSlot[p][k]]);
}

// hal_snes.c: colour `c` of the UI's palette bank was written.
void bm_snes_ui_colour(uint8_t c, uint16_t colour)
{
  s_uiColour[c & 15] = colour;
  for (uint8_t p = 0; p < 4; p++)
    for (uint8_t k = 0; k < 3; k++)
      if (s_uiSlot[p][k] == (c & 15) && c != 0) bm_snes_cgram_set((uint8_t)(p * 4 + 1 + k), colour);
}

// The palette for a tile with the colours `used` (bit c: colour c), made room for if need be.
static uint8_t uiPalette(uint16_t used)
{
  used &= 0xFFFE;
  uint8_t best = 0, bestHas = 0;
  for (uint8_t p = 0; p < 4; p++)
  {
    uint16_t has = 0;
    uint8_t free = 0;
    for (uint8_t k = 0; k < 3; k++)
    {
      if (s_uiSlot[p][k] == 0) free++;
      else has |= (uint16_t)(1u << s_uiSlot[p][k]);
    }
    if ((used & ~has) == 0) return p;
    // Room for the colours it lacks.
    uint16_t lack = used & ~has;
    uint8_t lacking = 0;
    for (uint16_t m = lack; m; m &= (uint16_t)(m - 1)) lacking++;
    if (lacking <= free)
    {
      for (uint8_t c = 1; c < 16; c++)
        if (lack & (1u << c))
          for (uint8_t k = 0; k < 3; k++)
            if (s_uiSlot[p][k] == 0)
            {
              s_uiSlot[p][k] = c;
              break;
            }
      uiSlotsWritten(p);
      return p;
    }
    uint8_t n = 0;
    for (uint16_t m = used & has; m; m &= (uint16_t)(m - 1)) n++;
    if (n > bestHas) best = p, bestHas = n;
  }
  return best;   // (the colours it lacks are drawn with the palette's first)
}

static BmResult uiTiles(uint16_t tileIndex, const uint8_t *p, uint32_t size)
{
  if (p == NULL || (size & 31) || tileIndex + size / 32 > 256) return BM_ERROR_INVALID_ARGUMENT;
  for (; size != 0; size -= 32, p += 32, tileIndex++)
  {
    uint16_t used = 0;
    for (uint8_t i = 0; i < 32; i++) used |= (uint16_t)(1u << (p[i] & 15) | 1u << (p[i] >> 4));
    uint8_t pal = uiPalette(used);
    s_uiTilePalette[tileIndex] = pal;
    // Each colour to its slot in the palette; one the palette lacks to the slot nearest to it
    // in colour.
    uint8_t look[16];
    look[0] = 0;
    for (uint8_t c = 1; c < 16; c++)
    {
      if (!(used & (1u << c))) continue;
      uint16_t want = s_uiColour[c];
      uint8_t best = 1;
      uint16_t bestDistance = 0xFFFF;
      for (uint8_t k = 0; k < 3; k++)
      {
        uint8_t slotColour = s_uiSlot[pal][k];
        if (slotColour == 0) continue;
        if (slotColour == c)
        {
          best = (uint8_t)(k + 1);
          break;
        }
        uint16_t have = s_uiColour[slotColour], d = 0;
        for (uint8_t shift = 0; shift < 15; shift += 5)
        {
          int16_t e = (int16_t)((want >> shift) & 31) - (int16_t)((have >> shift) & 31);
          d = (uint16_t)(d + (uint16_t)(e * e));
        }
        if (d < bestDistance) bestDistance = d, best = (uint8_t)(k + 1);
      }
      look[c] = best;
    }
    uint8_t tile[16];
    for (uint8_t y = 0; y < 8; y++)
    {
      uint8_t p0 = 0, p1 = 0;
      for (uint8_t b = 0; b < 4; b++)
      {
        uint8_t two = p[y * 4 + b];
        uint8_t l = look[two & 15], r = look[two >> 4];
        p0 = (uint8_t)(p0 << 2 | (l & 1) << 1 | (r & 1));
        p1 = (uint8_t)(p1 << 2 | (l >> 1) << 1 | (r >> 1));
      }
      tile[y * 2] = p0;
      tile[y * 2 + 1] = p1;
    }
    uint16_t address = (uint16_t)(UI_TILES + tileIndex * 8u);
    if (objCanWait(16) && 16 <= OBJ_STAGE - s_objStaged)
    {
      uint8_t *to = s_objStage + s_objStaged;
      memcpy(to, tile, 16);
      objJob(address, (uint32_t)(uintptr_t)to, 16);
      s_objStaged = (uint16_t)(s_objStaged + 16);
    }
    else
    {
      blank();
      snes_vram_write(address, tile, 16);
    }
  }
  return BM_SUCCESS;
}

// The queued columns as cells at the end of the cell queue, so that cells queued after them
// are written after them. Returns false if they do not fit.
static bool queueColumnsAsCells(void)
{
  for (uint8_t j = 0; j < s_columns; j++)
  {
    uint8_t n = s_columnCount[j];
    if (n > MAP_QUEUE - s_queued || n > MAP_RUNS - s_runs) return false;
    for (uint8_t i = 0; i < n; i++)
    {
      uint8_t r = s_runs++;
      s_runAddress[r] = (uint16_t)(s_columnAddress[j] + 32u * i);
      s_runStart[r] = s_queued;
      s_runCount[r] = 1;
      s_queueValue[s_queued++] = s_columnData[j][i];
    }
  }
  s_columns = 0;
  return true;
}

BmResult bmMapLoadColumn(uint8_t screenBlock, uint16_t firstEntry, const uint16_t *pEntries, uint32_t count)
{
  if (screenBlock < 24 || screenBlock > 31 || pEntries == NULL || firstEntry >= 32u * 32u ||
      count > 32u - firstEntry / 32u)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  if (s_columns == COLUMN_JOBS && !queueColumnsAsCells()) blank();   // (writes the columns and cells)
  if (mapAddress(screenBlock) == 0xFFFF) return BM_SUCCESS;   // (not on this hardware)
  if (s_blanked)
  {
    REG_VMAIN = 0x81;
    REG_VMADD = (uint16_t)(mapAddress(screenBlock) + firstEntry);
    for (uint8_t i = 0; i < (uint8_t)count; i++) REG_VMDATA = pEntries[i];
    REG_VMAIN = 0x80;
    return BM_SUCCESS;
  }
  uint8_t j = s_columns++;
  s_columnAddress[j] = (uint16_t)(mapAddress(screenBlock) + firstEntry);
  s_columnCount[j] = (uint8_t)count;
  memcpy(s_columnData[j], pEntries, count * 2u);
  return BM_SUCCESS;
}

BmResult bmMapLoad(uint8_t screenBlock, uint16_t firstEntry, const uint16_t *pEntries, uint32_t count)
{
  // Screen blocks 24-31 only (see the top of the file); a block is 0x400 words.
  if (screenBlock < 24 || screenBlock > 31 || pEntries == NULL ||
      count > 0x2000u - ((screenBlock - 24u) << 10) - firstEntry || firstEntry >= 0x2000u)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  if (mapAddress(screenBlock) == 0xFFFF || firstEntry + count > 0x400u * (31u - screenBlock)) return BM_SUCCESS;   // (not on this hardware)
  uint16_t address = (uint16_t)(mapAddress(screenBlock) + firstEntry);
  uint16_t n = (uint16_t)count;
  uint16_t uiRow[32];
  if (screenBlock == UI_SCREEN_BLOCK)
  {
    // The UI's cells: the GBA's layout (palette bank 15) to BG3's, with the tile's palette, in
    // front (the priority bit).
    if (n > 32) n = 32;
    for (uint16_t i = 0; i < n; i++)
    {
      uint16_t e = pEntries[i], t = e & 0x3FF;
      uiRow[i] = t == 0 ? 0 : (uint16_t)(t | (uint16_t)s_uiTilePalette[t & 0xFF] << 10 | 0x2000u | (e & 0x400u ? 0x4000u : 0) | (e & 0x800u ? 0x8000u : 0));
    }
    pEntries = uiRow;
  }
  if (s_columns != 0 && !queueColumnsAsCells()) blank();   // (writes the columns and cells)
  uint16_t queued = s_queued;
  // A run of its own, unless it goes on from the last one.
  bool joins = s_runs != 0 && s_runAddress[s_runs - 1] + s_runCount[s_runs - 1] == address;
  if (n > MAP_QUEUE - queued || s_blanked || (!joins && s_runs == MAP_RUNS))
  {
    // More than a frame should bring (a room shown anew, with the UI's map): the screen goes
    // off for this frame, and the cells are written now.
    blank();
    REG_VMAIN = 0x80;
    REG_VMADD = address;
    for (uint16_t i = 0; i < n; i++) REG_VMDATA = pEntries[i];
    return BM_SUCCESS;
  }
  if (joins) s_runCount[s_runs - 1] = (uint16_t)(s_runCount[s_runs - 1] + n);
  else
  {
    uint8_t r = s_runs++;
    s_runAddress[r] = address;
    s_runStart[r] = queued;
    s_runCount[r] = n;
  }
  for (uint16_t i = 0; i < n; i++) s_queueValue[queued + i] = pEntries[i];
  s_queued = (uint16_t)(queued + n);
  return BM_SUCCESS;
}

BmResult bmSpriteSet(uint8_t index, const BmSprite *pSprite)
{
  if (index >= BM_SPRITE_COUNT || pSprite == NULL || pSprite->shape > BM_SPRITE_TALL || pSprite->size > 3 ||
      pSprite->priority > 3)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  if (!pSprite->visible)
  {
    bmSpriteHide(index);
    return BM_SUCCESS;
  }
  if (index >= s_spriteEnd || !s_sprites[index].visible) s_visibleCount++;
  s_sprites[index] = *pSprite;
  if (index >= s_spriteEnd) s_spriteEnd = (uint8_t)(index + 1);
  s_spritesDirty = true;
  return BM_SUCCESS;
}

void bmSpriteHide(uint8_t index)
{
  if (index < s_spriteEnd && s_sprites[index].visible)
  {
    s_visibleCount--;
    s_sprites[index].visible = false;
    s_spritesDirty = true;
  }
}

// Width and height in tiles by shape and size, as on the GBA.
static const uint8_t s_tilesWide[3][4] = { { 1, 2, 4, 8 }, { 2, 4, 4, 8 }, { 1, 1, 2, 4 } };
static const uint8_t s_tilesHigh[3][4] = { { 1, 2, 4, 8 }, { 1, 1, 2, 4 }, { 2, 4, 4, 8 } };

// Builds the hardware sprites from the sprites of the API: each tile of a sprite is an 8x8
// one. (Tile numbers and places step from tile to tile; two bytes are stored at a time.)
extern const uint8_t bm_snes_obj_palette[16];   // (hal_snes.c)

// (oam_build.s: the entries. It reads BmSprite at these places.)
uint16_t bm_snes_build_oam(const BmSprite *pSprites, uint16_t end, uint16_t visible, uint8_t *pOam);
_Static_assert(offsetof(BmSprite, y) == 2 && offsetof(BmSprite, shape) == 4 && offsetof(BmSprite, size) == 6 &&
               offsetof(BmSprite, tile) == 7 && offsetof(BmSprite, paletteBank) == 9 && offsetof(BmSprite, priority) == 10 &&
               offsetof(BmSprite, hflip) == 12 && offsetof(BmSprite, vflip) == 13 && offsetof(BmSprite, visible) == 14 &&
               offsetof(BmSprite, mode) == 15 && offsetof(BmSprite, affine) == 17 && sizeof(BmSprite) == 18, "oam_build.s");

#ifdef BM_OAM_TEST
#include <stdio.h>
// (A test build: the C version of oam_build.s, compared every frame.)
static uint8_t buildOamC(void)
{
  uint8_t used = 0;
  memset(s_oam + OAM_SPRITES * 4, 0, OAM_SPRITES / 4);
  int16_t fl = 255, ft = 255, fr = 0, fb = 0;
  const BmSprite *s = s_sprites;
  // (Up to the last sprite shown: those after it are hidden.)
  uint8_t left = s_visibleCount;
  for (uint8_t i = 0; left != 0 && i < s_spriteEnd && used < OAM_SPRITES; i++, s++)
  {
    if (!s->visible) continue;
    left--;
    if (s->mode == BM_SPRITE_OBJ_WINDOW) continue;
    uint8_t wide = s_tilesWide[s->shape][s->size], high = s_tilesHigh[s->shape][s->size];
    // An affine sprite's box is twice its size around its centre; there are no rotated or
    // scaled sprites here, so it is drawn as it is, at that centre.
    int16_t sx = (int16_t)(s->x + OFFSET_X), sy = (int16_t)(s->y + OFFSET_Y);
    if (s->affine != 0)
    {
      sx = (int16_t)(sx + wide * 4);
      sy = (int16_t)(sy + high * 4);
    }
    if (sx <= -8 * (int16_t)wide || sx >= 256 || sy <= -8 * (int16_t)high || sy >= 224) continue;
    if (s->priority == 0)
    {
      int16_t l = (int16_t)(sx - OFFSET_X), t = (int16_t)(sy - OFFSET_Y), r = (int16_t)(l + wide * 8), b = (int16_t)(t + high * 8);
      if (l < fl) fl = l;
      if (t < ft) ft = t;
      if (r > fr) fr = r;
      if (b > fb) fb = b;
    }
    uint16_t attributes = (uint16_t)(((s->vflip ? 0x80 : 0) | (s->hflip ? 0x40 : 0) | ((3 - s->priority) << 4) |
                                      (bm_snes_obj_palette[s->paletteBank & 15] << 1)) << 8);
    int16_t rowStep = s->vflip ? -(int16_t)wide : (int16_t)wide, tileStep = s->hflip ? -1 : 1;
    uint16_t rowTile = (uint16_t)(s->tile + (s->vflip ? (high - 1) * wide : 0) + (s->hflip ? wide - 1 : 0));
    // All of its columns on the screen (most sprites): no test per tile.
    bool inside = sx >= 0 && sx + 8 * (int16_t)wide <= 256;
    int16_t y = sy;
    for (uint8_t ty = 0; ty < high; ty++, y = (int16_t)(y + 8), rowTile = (uint16_t)(rowTile + rowStep))
    {
      if (y <= -8 || y >= 224) continue;
      uint16_t place = (uint16_t)((uint16_t)y << 8), tile = rowTile;
      if (inside)
      {
        uint16_t n = wide;
        if (n > (uint16_t)(OAM_SPRITES - used)) n = (uint16_t)(OAM_SPRITES - used);
        uint16_t e = used, end = (uint16_t)(used + n);
        // (x: from 0 to 248, the place's low byte.)
        place = (uint16_t)(place | (uint16_t)sx);
        tile = (uint16_t)(tile & 0x1FF);
        for (; e != end; e++, place = (uint16_t)(place + 8), tile = (uint16_t)((tile + tileStep) & 0x1FF))
        {
          s_oamEntries[e].place = place;
          s_oamEntries[e].tile = (uint16_t)(attributes | tile);
        }
        used = (uint8_t)end;
        if (used == OAM_SPRITES) break;
        continue;
      }
      int16_t x = sx;
      for (uint8_t tx = 0; tx < wide; tx++, x = (int16_t)(x + 8), tile = (uint16_t)(tile + tileStep))
      {
        if (x <= -8 || x >= 256) continue;
        if (used == OAM_SPRITES) break;
        s_oamEntries[used].place = (uint16_t)(place | (uint8_t)x);
        s_oamEntries[used].tile = (uint16_t)(attributes | (tile & 0x1FF));
        if (x < 0) s_oam[OAM_SPRITES * 4 + (used >> 2)] |= (uint8_t)(1 << ((used & 3) * 2));
        used++;
      }
    }
  }
  (void)fl; (void)ft; (void)fr; (void)fb;
  return used;
}
#endif

static void buildOam(void)
{
  memset(s_oam + OAM_SPRITES * 4, 0, OAM_SPRITES / 4);
  uint8_t used = (uint8_t)bm_snes_build_oam(s_sprites, s_spriteEnd, s_visibleCount, s_oam);
#ifdef BM_OAM_TEST
  {
    static uint8_t s_asm[OAM_SPRITES * 4 + OAM_SPRITES / 4];
    static uint32_t s_frames, s_bad;
    memcpy(s_asm, s_oam, sizeof(s_asm));
    memset(s_oam + OAM_SPRITES * 4, 0, OAM_SPRITES / 4);
    uint8_t usedC = buildOamC();
    bool same = usedC == used && memcmp(s_asm, s_oam, (size_t)used * 4) == 0 && memcmp(s_asm + 512, s_oam + 512, 32) == 0;
    if (!same && s_bad++ < 3) printf("oam test: frame %lu differs (C %u entries, asm %u)\n", (unsigned long)s_frames, (unsigned)usedC, (unsigned)used);
    if ((++s_frames & 255) == 0) printf("oam test: %lu frames, %lu differ\n", (unsigned long)s_frames, (unsigned long)s_bad);
  }
#endif
  // Where the sprites in front of the UI are (priority 0): a box around them.
  int16_t fl = 255, ft = 255, fr = 0, fb = 0;
  const BmSprite *s = s_sprites;
  uint8_t left = s_visibleCount;
  for (uint8_t i = 0; left != 0 && i < s_spriteEnd; i++, s++)
  {
    if (!s->visible) continue;
    left--;
    if (s->priority != 0 || s->mode == BM_SPRITE_OBJ_WINDOW) continue;
    uint8_t wide = s_tilesWide[s->shape][s->size], high = s_tilesHigh[s->shape][s->size];
    int16_t sx = (int16_t)(s->x + OFFSET_X), sy = (int16_t)(s->y + OFFSET_Y);
    if (s->affine != 0)
    {
      sx = (int16_t)(sx + wide * 4);
      sy = (int16_t)(sy + high * 4);
    }
    if (sx <= -8 * (int16_t)wide || sx >= 256 || sy <= -8 * (int16_t)high || sy >= 224) continue;
    int16_t l = (int16_t)(sx - OFFSET_X), t = (int16_t)(sy - OFFSET_Y), r = (int16_t)(l + wide * 8), b = (int16_t)(t + high * 8);
    if (l < fl) fl = l;
    if (t < ft) ft = t;
    if (r > fr) fr = r;
    if (b > fb) fb = b;
  }
  if (fr <= fl) fl = fr = ft = fb = 0;
  s_front[0] = (uint8_t)(fl < 0 ? 0 : fl > 240 ? 240 : fl);
  s_front[1] = (uint8_t)(ft < 0 ? 0 : ft > 160 ? 160 : ft);
  s_front[2] = (uint8_t)(fr < 0 ? 0 : fr > 240 ? 240 : fr);
  s_front[3] = (uint8_t)(fb < 0 ? 0 : fb > 160 ? 160 : fb);
  if (memcmp(s_front, s_frontShown, 4) != 0) s_effectsDirty = true;
  // Hardware sprites of the frame before that are left over go below the picture.
  static uint8_t s_usedBefore = OAM_SPRITES;
  for (uint8_t i = used; i < s_usedBefore; i++)
  {
    s_oam[i * 4 + 1] = 240;
  }
  s_usedBefore = used;
}

void bmSpriteSetMatrix(uint8_t matrix, int16_t pa, int16_t pb, int16_t pc, int16_t pd)
{
  (void)matrix, (void)pa, (void)pb, (void)pc, (void)pd;
}

// --- Windows, colour effects, line tables --------------------------------------------------
//
// The picture is SNES lines 33 to 192 (the line a value of line y of a line table goes to:
// 33 + y). HDMA does the per-line work:
//   channel 7  the brightness: dark above and below the picture; a darkening of the whole
//              picture (the GBA's DARKEN on every layer, also per line with BLDY) is a lower
//              brightness there, which multiplies as the GBA's does
//   channel 3  window 1 (the API's window 0): its left and right per line, empty outside its
//              rows (a WIN0H line table gives the left and right of each line)
//   channels 4-6  line tables 0-2 of the scroll registers
// Tables are built while the frame is drawn into the half that is not shown and switched in
// the vertical blank. Window 2 cuts the picture's sides off. Other colour effects are the
// SNES's colour maths: DARKEN and BRIGHTEN subtract or add a grey (the GBA's go a share of
// the way to black or white), ALPHA adds the second targets (the sub screen) at half where
// the weights are near even, else whole. Sprites take part only with palettes 4-7 there.

#define PICTURE_LINE 33
#define LINE_TABLE_BYTES (3 + 1 + 80 * 2 + 1 + 80 * 2 + 3 + 1)

static uint8_t s_lineTable[3][2][LINE_TABLE_BYTES] BM_EWRAM_BSS;
static uint8_t s_lineHalf[3];
static uint16_t s_bldy[BM_HAL_SCREEN_HEIGHT] BM_EWRAM_BSS;   // a BLDY line table's values
static uint16_t s_win0hValues[BM_HAL_SCREEN_HEIGHT] BM_EWRAM_BSS;

static uint8_t s_brightTable[2][3 + 1 + 80 + 1 + 80 + 2 + 1] BM_EWRAM_BSS;
static uint8_t s_brightHalf;
static uint8_t *s_brightShown;   // the table HDMA reads this frame (startHdma)

// The forced blank bit on (or off again) in each value of the brightness table shown (count,
// value; or 0x80 | count, then count values; 0 ends it). Brightnesses never have it.
static void brightTableBlank(bool on)
{
  uint8_t *t = s_brightShown;
  if (t == NULL) return;
  for (uint16_t i = 0; t[i] != 0 && i < sizeof(s_brightTable[0]);)
  {
    uint8_t n = (t[i] & 0x80) ? (uint8_t)(t[i] & 0x7F) : 1;
    i++;
    for (uint8_t k = 0; k < n; k++, i++) t[i] = on ? (uint8_t)(t[i] | 0x80) : (uint8_t)(t[i] & 0x7F);
  }
}
static uint8_t s_windowTable[2][LINE_TABLE_BYTES] BM_EWRAM_BSS;
static uint8_t s_windowHalf;

static uint8_t s_winLeft[2], s_winTop[2], s_winRight[2], s_winBottom[2];
static uint8_t s_winInside0 = 0x3F, s_winOutside = 0x3F;
static uint8_t s_first, s_second, s_eva, s_evb, s_evy;
// The registers buildEffects worked out, written in the vertical blank.
static uint8_t s_regW12, s_regW34 = 0x0C, s_regWobj, s_regTs, s_regCgwsel, s_regCgadsub, s_regColdata = 0xE0;

void bmWindowSet(uint8_t window, uint8_t left, uint8_t top, uint8_t right, uint8_t bottom)
{
  if (window > 1) return;
  s_winLeft[window] = left, s_winTop[window] = top, s_winRight[window] = right, s_winBottom[window] = bottom;
  s_effectsDirty = true;
}

void bmWindowEnable(uint8_t mask)
{
  if (mask == s_winEnable) return;
  s_winEnable = mask;
  s_effectsDirty = true;
}

void bmWindowLayers(uint8_t inside0, uint8_t inside1, uint8_t outside, uint8_t objWindow)
{
  // Window 1 (the API's) and the OBJ window are not there: what shows inside the first.
  (void)inside1, (void)objWindow;
  s_winInside0 = inside0;
  s_winOutside = outside;
  s_effectsDirty = true;
}

void bmBlendSet(BmBlendEffect effect, uint8_t first, uint8_t second, uint8_t eva, uint8_t evb, uint8_t evy)
{
  if (effect == s_effect && first == s_first && second == s_second && eva == s_eva && evb == s_evb && evy == s_evy) return;
  s_effect = effect, s_first = first, s_second = second, s_eva = eva, s_evb = evb, s_evy = evy;
  s_effectsDirty = true;
}

// A line table of 2-byte values: the first for the lines above the picture, one a line for
// it, the last below it.
static void buildTable(uint8_t *t, const uint16_t *values, uint16_t add, uint16_t mask)
{
  // (Words stored as words: the processor does not care for their alignment.)
  t[0] = PICTURE_LINE;
  *(uint16_t *)(t + 1) = (uint16_t)((values[0] + add) & mask);
  uint16_t *w = (uint16_t *)(t + 4);
  t[3] = 0x80 | 80;
  for (uint8_t y = 0; y < 80; y++) w[y] = (uint16_t)((values[y] + add) & mask);
  w = (uint16_t *)(t + 4 + 160 + 1);
  t[4 + 160] = 0x80 | 80;
  for (uint8_t y = 0; y < 80; y++) w[y] = (uint16_t)((values[80 + y] + add) & mask);
  uint8_t *end = t + 4 + 160 + 1 + 160;
  end[0] = 1;
  *(uint16_t *)(end + 1) = w[79];
  end[3] = 0;
}

static uint8_t hwLayerOf(uint8_t bg)
{
  return bg < BM_BG_COUNT ? s_hw[bg] : NO_LAYER;
}

BmResult bmVideoSetLineTable(uint8_t slot, uint16_t reg, const uint16_t *pValues)
{
  if (slot >= BM_HAL_LINE_TABLES) return BM_ERROR_INVALID_ARGUMENT;
  // Off where it was a window's or a BLDY table.
  if (s_lineReg[slot] == BM_PPU_WIN0H) s_win0h = NULL, s_effectsDirty = true;
  if (s_lineReg[slot] == BM_PPU_BLDY) s_bldyTable = false, s_effectsDirty = true;
  s_lineReg[slot] = 0;
  if (pValues == NULL) return BM_SUCCESS;
  if (reg == BM_PPU_WIN0H)
  {
    memcpy(s_win0hValues, pValues, sizeof(s_win0hValues));
    s_win0h = s_win0hValues;
    s_lineReg[slot] = reg;
    s_effectsDirty = true;
    return BM_SUCCESS;
  }
  if (reg == BM_PPU_BLDY)
  {
    memcpy(s_bldy, pValues, sizeof(s_bldy));
    s_bldyTable = true;
    s_lineReg[slot] = reg;
    s_effectsDirty = true;
    return BM_SUCCESS;
  }
  if (reg < BM_PPU_BG0HOFS || reg >= BM_PPU_BG0HOFS + 16) return BM_SUCCESS;   // (not here: BLDALPHA and the like)
  uint8_t bg = (uint8_t)((reg - BM_PPU_BG0HOFS) / 4);
  if (hwLayerOf(bg) == NO_LAYER) return BM_SUCCESS;   // (a background not shown)
  bool vertical = (reg & 2) != 0;
  uint8_t half = (uint8_t)(s_lineHalf[slot] ^ 1);
  buildTable(s_lineTable[slot][half], pValues, (uint16_t)(vertical ? -(OFFSET_Y + 1) : -OFFSET_X), 0x3FF);
  s_lineHalf[slot] = half;
  s_lineReg[slot] = reg;
  return BM_SUCCESS;
}

// The brightness for a darkening by evy sixteenths.
static uint8_t brightnessFor(uint16_t evy)
{
  if (evy > 16) evy = 16;
  return (uint8_t)(15 - (evy * 15 + 8) / 16);
}

// The registers of the windows and colour effects, and their tables (into the halves not
// shown; bmVideoWaitFrame switches them in).
static void buildEffects(void)
{
  // Which of the SNES's layers the API's layers in a mask are (bit 0 BG1, 1 BG2, 4 OBJ, 5
  // the backdrop).
  uint8_t shownBgs = 0;
  for (uint8_t bg = 0; bg < BM_BG_COUNT; bg++)
    if (hwLayerOf(bg) != NO_LAYER && (s_layerMask & (1u << bg))) shownBgs |= (uint8_t)(1u << bg);
#define HW_MASK(m) ((uint8_t)((((m) & BM_LAYER_OBJ) ? 0x10 : 0) | (((m) & BM_LAYER_BACKDROP) ? 0x20 : 0) | \
                              ((hwLayerOf(0) != NO_LAYER && ((m) & 1)) ? 1u << hwLayerOf(0) : 0) | \
                              ((hwLayerOf(1) != NO_LAYER && ((m) & 2)) ? 1u << hwLayerOf(1) : 0) | \
                              ((hwLayerOf(2) != NO_LAYER && ((m) & 4)) ? 1u << hwLayerOf(2) : 0) | \
                              ((hwLayerOf(3) != NO_LAYER && ((m) & 8)) ? 1u << hwLayerOf(3) : 0)))
  bool window = (s_winEnable & 1) != 0;
  // Without a window of the API's, window 1 cuts the UI out around the sprites in front.
  memcpy(s_frontShown, s_front, 4);
  uint8_t uiHw = 0xFF;
  for (uint8_t bg = 0; bg < BM_BG_COUNT; bg++)
    if (hwLayerOf(bg) == 2 && (s_layerMask & (1u << bg))) uiHw = 2;
  bool front = !window && uiHw == 2 && s_front[2] > s_front[0];

  // Window 1: rows top to bottom, each line's left and right.
  if (window || front)
  {
    uint8_t half = (uint8_t)(s_windowHalf ^ 1);
    uint8_t *t = s_windowTable[half];
    t[0] = PICTURE_LINE, t[1] = 255, t[2] = 0;
    uint16_t at = 3;
    for (uint8_t h = 0; h < 2; h++)
    {
      t[at++] = 0x80 | 80;
      for (uint8_t i = 0; i < 80; i++)
      {
        uint8_t y = (uint8_t)(h * 80 + i);
        uint16_t left = s_winLeft[0], right = s_winRight[0];
        uint8_t top = s_winTop[0], bottom = s_winBottom[0];
        if (front) left = s_front[0], right = s_front[2], top = s_front[1], bottom = s_front[3];
        else if (s_win0h != NULL) left = s_win0h[y] >> 8, right = s_win0h[y] & 0xFF;
        if (y < top || y >= bottom || left >= right) t[at++] = 255, t[at++] = 0;
        else t[at++] = (uint8_t)(left + OFFSET_X), t[at++] = (uint8_t)(right + OFFSET_X - 1);
      }
    }
    t[at++] = 1, t[at++] = 255, t[at++] = 0;
    t[at] = 0;
    s_windowHalf = half;
  }

  // Masks: each layer outside window 2 (the picture's sides) off; with window 1 on, inside or
  // outside it as asked (a nibble a layer: window 1 on, inverted, window 2 on, inverted).
  uint8_t sel[5];
  for (uint8_t l = 0; l < 5; l++)
  {
    uint8_t bit = l == 4 ? 0x10 : (uint8_t)(1u << l);
    uint8_t in = HW_MASK(s_winInside0) & bit, out = HW_MASK(s_winOutside) & bit;
    sel[l] = 0xC;                                    // window 2 on, inverted
    if (window && in && !out) sel[l] |= 0x3;         // window 1 on, inverted: off outside it
    else if (window && !in && out) sel[l] |= 0x2;    // window 1 on: off inside it
  }
  s_regW12 = (uint8_t)(sel[0] | sel[1] << 4);
  // BG3 (the UI): off outside window 2; with the API's window, as asked; around the sprites in
  // front, off inside window 1.
  {
    uint8_t in = HW_MASK(s_winInside0) & 4, out = HW_MASK(s_winOutside) & 4;
    uint8_t sel3 = 0xC;
    if (front) sel3 |= 0x2;
    else if (window && in && !out) sel3 |= 0x3;
    else if (window && !in && out) sel3 |= 0x2;
    s_regW34 = sel3;
  }
  s_regWobj = (uint8_t)(sel[4] | (window ? 0x20 : 0x80));   // colour window: window 1, else 2

  // Colour maths. Everywhere, or where window 1 says (the effects bit inside and outside it).
  uint8_t region = 0;   // where maths is kept from happening: 0 nowhere, 1 outside the colour window, 2 inside
  bool clip = !window;  // the sides black (the colour window is window 2 then); else the backdrop
  if (window)
  {
    bool in = (s_winInside0 & BM_LAYER_EFFECTS) != 0, out = (s_winOutside & BM_LAYER_EFFECTS) != 0;
    region = in && out ? 0 : in ? 1 : out ? 2 : 3;
  }
  uint8_t targets = HW_MASK(s_first);
  uint8_t bright = 15;
  bool brightTable = false;
  uint8_t cgadsub = 0, cgwsel = 0, ts = 0;
  // (The sprites need not be among the targets: a darkening of the room's backgrounds takes
  // them along here.)
  bool whole = (targets & 0x20) && (HW_MASK(shownBgs) & ~targets) == 0 && region == 0;
  if (s_effect == BM_BLEND_DARKEN && whole)
  {
    // The whole picture darker: the brightness (a BLDY table: a brightness a line).
    if (s_bldyTable) brightTable = true;
    else bright = brightnessFor(s_evy);
  }
  else if (s_effect == BM_BLEND_DARKEN)
  {
    // c (16 - evy) / 16 from what the maths has: halving, and taking a grey away (from dark
    // colours too much: a halving does most of it from 5 sixteenths on).
    uint16_t evy = s_bldyTable ? s_bldy[80] : s_evy;
    if (evy > 16) evy = 16;
    uint8_t k = evy < 5 ? (uint8_t)(evy * 31 / 16) : evy > 8 ? (uint8_t)((evy - 8) * 2) : 0;
    s_regColdata = (uint8_t)(0xE0 | k);
    cgadsub = (uint8_t)(0x80 | (evy >= 5 ? 0x40 : 0) | targets);
  }
  else if (s_effect == BM_BLEND_BRIGHTEN)
  {
    uint16_t evy = s_bldyTable ? s_bldy[80] : s_evy;
    s_regColdata = (uint8_t)(0xE0 | (evy > 16 ? 16 : evy) * 31 / 16);
    cgadsub = targets;
  }
  else if (s_effect == BM_BLEND_ALPHA && s_eva < 12)
  {
    ts = (uint8_t)(HW_MASK(s_second) & 0x13);
    bool even = s_eva >= 4 && s_eva <= 12 && s_evb >= 4 && s_evb <= 12;
    cgadsub = (uint8_t)((even ? 0x40 : 0) | targets);
    cgwsel = 0x02;   // the sub screen, not the fixed colour
  }
  s_regTs = ts;
  s_regCgwsel = (uint8_t)((clip ? 0x40 : 0) | region << 4 | cgwsel);
  s_regCgadsub = cgadsub;
  if (!cgadsub) s_regColdata = 0xE0;

  // The brightness: dark above and below the picture.
  uint8_t half = (uint8_t)(s_brightHalf ^ 1);
  uint8_t *t = s_brightTable[half];
  uint16_t at = 0;
  t[at++] = PICTURE_LINE, t[at++] = 0x00;
  if (brightTable)
  {
    for (uint8_t h = 0; h < 2; h++)
    {
      t[at++] = 0x80 | 80;
      for (uint8_t i = 0; i < 80; i++) t[at++] = brightnessFor(s_bldy[h * 80 + i]);
    }
  }
  else
  {
    t[at++] = 127, t[at++] = bright;
    t[at++] = 33, t[at++] = bright;
  }
  t[at++] = 1, t[at++] = 0x00;
  t[at] = 0;
  s_brightHalf = half;
#undef HW_MASK
}

// In the vertical blank: the HDMA channels to this frame's tables.
static void startHdma(void)
{
  REG_W12SEL = s_regW12;
  REG_W34SEL = s_regW34;
  REG_WOBJSEL = s_regWobj;
  REG_TS = s_regTs;
  REG_CGWSEL = s_regCgwsel;
  REG_CGADSUB = s_regCgadsub;
  REG_COLDATA = s_regColdata;
  uint8_t on = 0x80;
  s_brightShown = s_brightTable[s_brightHalf];
  uint32_t a = (uint32_t)(uintptr_t)s_brightShown;
  REG_A1T(7) = (uint16_t)a;
  REG_A1B(7) = (uint8_t)(a >> 16);
  if ((s_winEnable & 1) || s_frontShown[2] > s_frontShown[0])
  {
    a = (uint32_t)(uintptr_t)s_windowTable[s_windowHalf];
    REG_DMAP(3) = 0x01;   // two registers: WH0, WH1
    REG_BBAD(3) = 0x26;
    REG_A1T(3) = (uint16_t)a;
    REG_A1B(3) = (uint8_t)(a >> 16);
    on |= 0x08;
  }
  else
  {
    REG_WH0 = 255;
    REG_WH1 = 0;
  }
  for (uint8_t slot = 0; slot < 3; slot++)
  {
    uint16_t reg = s_lineReg[slot];
    if (reg < BM_PPU_BG0HOFS || reg >= BM_PPU_BG0HOFS + 16) continue;
    uint8_t hw = hwLayerOf((uint8_t)((reg - BM_PPU_BG0HOFS) / 4));
    if (hw == NO_LAYER) continue;
    uint8_t ch = (uint8_t)(4 + slot);
    a = (uint32_t)(uintptr_t)s_lineTable[slot][s_lineHalf[slot]];
    REG_DMAP(ch) = 0x02;   // one register, written twice
    REG_BBAD(ch) = (uint8_t)(0x0D + hw * 2 + ((reg & 2) ? 1 : 0));
    REG_A1T(ch) = (uint16_t)a;
    REG_A1B(ch) = (uint8_t)(a >> 16);
    on |= (uint8_t)(1u << ch);
  }
  REG_HDMAEN = on;
}

void bmVideoSetPaletteStream(uint16_t first, uint16_t count, const uint16_t *pRows)
{
  // Only the light modes that were tried and not kept stream palettes (hal.h).
  (void)first, (void)count, (void)pRows;
}

uint32_t bmVideoWaitFrame(void)
{
  // More map cells than the vertical blank has time for: write them now, with the screen off
  // until the next frame.
  if (s_queued > MAP_QUEUE_VBLANK || s_runs > MAP_RUNS_VBLANK)
  {
    blank();
    REG_VMAIN = 0x80;
    flushQueue();
  }
  bool sprites = s_spritesDirty;
  if (sprites)
  {
    buildOam();   // (first: where the sprites in front are, for buildEffects)
    s_spritesDirty = false;
  }
  if (s_effectsDirty)
  {
    buildEffects();
    s_effectsDirty = false;
  }
  uint32_t frame = bmHalVideoWaitVBlank();

  // The vertical blank: what could not be written while the picture was drawn.
  if (sprites)
  {
    REG_OAMADDL = 0;
    REG_OAMADDH = 0;
    REG_DMAP(0) = 0x00;
    REG_BBAD(0) = 0x04;
    REG_A1T(0) = (uint16_t)(uintptr_t)s_oam;
    REG_A1B(0) = (uint8_t)((uintptr_t)s_oam >> 16);
    REG_DAS(0) = sizeof(s_oam);
    snes_dma_run(0);
  }
  if (s_scrollDirty)
  {
    for (uint8_t bg = 0; bg < BM_BG_COUNT; bg++)
    {
      uint8_t hw = s_hw[bg];
      if (hw == NO_LAYER) continue;
      SNES_REG8(0x210d + hw * 2) = (uint8_t)s_scrollX[bg];
      SNES_REG8(0x210d + hw * 2) = (uint8_t)(s_scrollX[bg] >> 8);
      SNES_REG8(0x210e + hw * 2) = (uint8_t)s_scrollY[bg];
      SNES_REG8(0x210e + hw * 2) = (uint8_t)(s_scrollY[bg] >> 8);
    }
    s_scrollDirty = false;
  }
  REG_VMAIN = 0x80;
  flushQueue();
  flushColumns();
  flushObjTiles();
  bm_snes_palette_flush();
  bool s_wasBlanked = s_blanked;
  if (s_blanked)
  {
    s_blanked = false;
    brightTableBlank(false);
    REG_INIDISP = 0x00;
  }
  startHdma();
  {
    // Where the vertical blank's work ended: past line 261 (into the next picture) the PPU
    // would have ignored some of it on a console. Counted for BM_SNES_STATS.
    (void)REG_SLHV;
    uint16_t line = REG_OPVCT;
    line = (uint16_t)(line | ((REG_OPVCT & 1) << 8));
    (void)REG_STAT78;
    if (line < 200 && !s_wasBlanked) bm_snes_vblank_overruns++;
    if (line < 200 || line > bm_snes_vblank_last) bm_snes_vblank_last = line < 200 ? (uint16_t)(line + 262) : line;
  }
  return frame;
}

// --- Self test (hal.h: bmHalSelfTest) -------------------------------------------------------
//
// What a console may do differently from emulators. Video memory is tested at the end of
// sprite memory (64 words, put back afterwards): written in the vertical blank; in the picture
// right after the screen is switched off (as blank() did before it waited); and in the picture
// from the next line on (as blank() does). Then palette memory.

extern uint16_t bm_snes_cgram[256];   // (hal_snes.c)

#define TEST_WORDS 64
#define TEST_ADDRESS 0x7FC0u
static uint16_t s_testSave[TEST_WORDS], s_testPattern[TEST_WORDS], s_testRead[TEST_WORDS + 1];
static uint8_t s_readTwice = 1;   // the first word read comes twice (as bsnes has it): found by testRead
static char s_testName[22];

// Builds a test's name in s_testName: text, numbers, characters (testPut*).
static uint8_t s_testAt;
static void testPutText(const char *text)
{
  while (*text && s_testAt < sizeof(s_testName) - 1) s_testName[s_testAt++] = *text++;
  s_testName[s_testAt] = 0;
}
static void testPutNumber(uint16_t number)
{
  char digits[6];
  uint8_t d = 0;
  do digits[d++] = (char)('0' + number % 10); while ((number /= 10) != 0 && d < 5);
  while (d && s_testAt < sizeof(s_testName) - 1) s_testName[s_testAt++] = digits[--d];
  s_testName[s_testAt] = 0;
}

// What was read back: the first word that is not the pattern, and what it is: o the old
// contents (not written), s a neighbour's word of the pattern (shifted), x something else.
static void testPutWrong(void)
{
  for (uint16_t i = 0; i < TEST_WORDS; i++)
  {
    if (s_testRead[i] == s_testPattern[i]) continue;
    testPutText(" @");
    testPutNumber(i);
    uint16_t v = s_testRead[i];
    char kind[2] = { 'x', 0 };
    if (v == s_testSave[i]) kind[0] = 'o';
    else if ((i > 0 && v == s_testPattern[i - 1]) || (i + 1 < TEST_WORDS && v == s_testPattern[i + 1])) kind[0] = 's';
    testPutText(kind);
    return;
  }
}

static void vramReadRaw(uint16_t address, uint16_t *out, uint16_t n)
{
  REG_VMAIN = 0x80;
  REG_VMADD = address;
  for (uint16_t i = 0; i < n; i++)
  {
    uint16_t lo = REG_RDVRAML;
    out[i] = (uint16_t)(lo | (uint16_t)REG_RDVRAMH << 8);
  }
}

static void vramRead(uint16_t address, uint16_t *out, uint16_t n)
{
  vramReadRaw(address, s_testRead, (uint16_t)(n + s_readTwice));
  for (uint16_t i = 0; i < n; i++) out[i] = s_testRead[i == 0 || !s_readTwice ? i : i + 1];
}

static void fillPattern(uint8_t mode)
{
  for (uint16_t i = 0; i < TEST_WORDS; i++) s_testPattern[i] = (uint16_t)(0xA5C3u ^ (i * 0x1357u) ^ ((uint16_t)mode << 12));
}

static int32_t countBad(void)
{
  int32_t bad = 0;
  for (uint16_t i = 0; i < TEST_WORDS; i++) bad += s_testRead[i] != s_testPattern[i];
  return bad;
}

// After a test: the screen stays off until the tests are over (testsOver), so that it does not
// flicker between them.
static void testDone(void)
{
  snes_wait_vblank();
  REG_INIDISP = 0x80;
}

// The screen as the game has it again.
static void testsOver(void)
{
  snes_wait_vblank();
  if (!s_blanked)
  {
    REG_INIDISP = 0x00;
    startHdma();
  }
}

// How video memory reads: written with the screen off, read back as it comes.
static int32_t testRead(const char **pName)
{
  fillPattern(7);
  snes_wait_vblank();
  REG_HDMAEN = 0;   // (in the vertical blank: see blank())
  REG_INIDISP = 0x80;
  vramRead(TEST_ADDRESS, s_testSave, TEST_WORDS);
  snes_vram_write(TEST_ADDRESS, s_testPattern, TEST_WORDS * 2);
  int32_t once = 0, twice = 0;
  vramReadRaw(TEST_ADDRESS, s_testRead, TEST_WORDS + 1);
  for (uint16_t i = 0; i < TEST_WORDS; i++)
  {
    once += s_testRead[i] != s_testPattern[i];
    twice += s_testRead[i == 0 ? 0 : i + 1] != s_testPattern[i];
  }
  // Only a reading without a wrong word says how it reads (else as bsnes: the first twice).
  if (twice == 0) s_readTwice = 1;
  else if (once == 0) s_readTwice = 0;
  s_testAt = 0;
  testPutText(s_readTwice ? "read 2x" : "read 1x");
  int32_t bad = once < twice ? once : twice;
  if (bad != 0)
  {
    for (uint16_t i = 0; i < TEST_WORDS; i++) s_testRead[i] = s_testRead[!s_readTwice || i == 0 ? i : i + 1];
    testPutWrong();
    snes_wait_vblank();
    REG_INIDISP = 0x80;
    vramRead(TEST_ADDRESS, s_testRead, TEST_WORDS);
    testPutText(" r");
    testPutNumber((uint16_t)countBad());
  }
  snes_vram_write(TEST_ADDRESS, s_testSave, TEST_WORDS * 2);
  testDone();
  *pName = s_testName;
  return bad;
}

// The test's write: by DMA on channel `channel` (0: as the game writes), or (channel 8) by the
// CPU, a word at a time.
static uint8_t s_dmaLeft;   // tries whose DMA copy had bytes left after it was started

static void testWrite(uint8_t channel)
{
  if (channel == 8)
  {
    REG_VMAIN = 0x80;
    REG_VMADD = TEST_ADDRESS;
    for (uint16_t i = 0; i < TEST_WORDS; i++) REG_VMDATA = s_testPattern[i];
    return;
  }
  bool retry = channel >= 16;
  channel &= 7;
  uint32_t source = (uint32_t)(uintptr_t)s_testPattern;
  REG_VMAIN = 0x80;
  REG_VMADD = TEST_ADDRESS;
  REG_DMAP(channel) = 0x01;
  REG_BBAD(channel) = 0x18;
  REG_A1T(channel) = (uint16_t)source;
  REG_A1B(channel) = (uint8_t)(source >> 16);
  REG_DAS(channel) = TEST_WORDS * 2;
  REG_MDMAEN = (uint8_t)(1u << channel);
  // A copy that ran counts its size down to 0: bytes left say it did not (all of it).
  if (REG_DAS(channel) != 0) s_dmaLeft++;
  // (16 + channel: started again while bytes are left; the registers go on where it stopped.)
  for (uint8_t k = 0; retry && k < 8 && REG_DAS(channel) != 0; k++) REG_MDMAEN = (uint8_t)(1u << channel);
}

// Where a write that did not arrive went: all of video memory searched for the pattern's first
// four words (the screen off meanwhile). 0xFFFF: nowhere.
static uint16_t s_lostAt = 0;
static bool s_lostSearched;
static uint16_t findPattern(void)
{
  static uint16_t chunk[64];
  REG_INIDISP = 0x80;
  for (uint16_t base = 0; base < 0x8000u; base = (uint16_t)(base + 60))
  {
    vramRead(base, chunk, 64);
    for (uint8_t i = 0; i + 4 <= 64; i++)
      if (chunk[i] == s_testPattern[0] && chunk[i + 1] == s_testPattern[1] && chunk[i + 2] == s_testPattern[2] &&
          chunk[i + 3] == s_testPattern[3] && (uint16_t)(base + i) != TEST_ADDRESS)
        return (uint16_t)(base + i);
  }
  return 0xFFFF;
}

// One try: `when` 0 right as the vertical blank starts, 1 ten lines into it, 2 in the picture
// a line after the screen is switched off (as blank() writes); by `channel` (testWrite).
// True if every word arrived.
static bool testTry(uint8_t when, uint8_t channel, uint8_t round)
{
  fillPattern((uint8_t)(round * 3 + (channel & 7) + when * 16));
  snes_wait_vblank();
  REG_HDMAEN = 0;   // (in the vertical blank: see blank())
  REG_INIDISP = 0x80;
  vramRead(TEST_ADDRESS, s_testSave, TEST_WORDS);
  REG_INIDISP = 0x00;
  snes_wait_vblank();
  if (when == 1)
  {
    uint16_t first = currentLine();
    while ((uint16_t)(currentLine() - first) < 10) {}
  }
  if (when == 2)
  {
    uint16_t line;
    do line = currentLine(); while (line < 100 || line > 160);
    REG_INIDISP = 0x80;
    nextLine();
  }
  testWrite(channel);
  REG_INIDISP = 0x80;
  vramRead(TEST_ADDRESS, s_testRead, TEST_WORDS);
  bool ok = countBad() == 0;
  if (!ok && !s_lostSearched)
  {
    s_lostSearched = true;
    s_lostAt = findPattern();
  }
  snes_vram_write(TEST_ADDRESS, s_testSave, TEST_WORDS * 2);
  testDone();
  return ok;
}

#define TEST_TRIES 8

// How many of TEST_TRIES tries did not arrive; the name says how the test wrote and when.
static int32_t testVramTries(uint8_t when, uint8_t channel)
{
  int32_t failed = 0;
  s_dmaLeft = 0;
  for (uint8_t round = 0; round < TEST_TRIES; round++) failed += !testTry(when, channel, round);
  s_testAt = 0;
  testPutText(channel == 8 ? "cpu " : channel >= 16 ? "dma0r " : channel == 0 ? "dma0 " : "dma1 ");
  testPutText(when == 0 ? "vbl" : when == 1 ? "vbl+10" : "off+1");
  if (channel != 8)
  {
    testPutText(" L");
    testPutNumber(s_dmaLeft);
  }
  return failed;
}

// Palette memory: a sprite colour written and read back with the screen off (put back).
static int32_t testCgram(void)
{
  int32_t bad = 0;
  snes_wait_vblank();
  REG_INIDISP = 0x80;
  for (uint8_t k = 0; k < 4; k++)
  {
    uint8_t index = (uint8_t)(200 + k);
    uint16_t want = (uint16_t)(0x1234u * (k + 1) & 0x7FFF);
    REG_CGADD = index;
    REG_CGDATA = (uint8_t)want;
    REG_CGDATA = (uint8_t)(want >> 8);
    REG_CGADD = index;
    uint16_t lo = REG_RDCGRAM;
    uint16_t got = (uint16_t)((lo | (uint16_t)REG_RDCGRAM << 8) & 0x7FFF);
    bad += got != want;
    REG_CGADD = index;
    REG_CGDATA = (uint8_t)bm_snes_cgram[index];
    REG_CGDATA = (uint8_t)(bm_snes_cgram[index] >> 8);
  }
  testDone();
  return bad;
}

bool bmHalSelfTest(uint8_t index, const char **pName, int32_t *pFailed)
{
  if (index == 0) s_lostSearched = false, s_lostAt = 0;
  switch (index)
  {
  case 0:
    // (Not a test: which console. $213F bit 4: PAL.)
    *pName = (REG_STAT78 & 0x10) ? "console: PAL" : "console: NTSC";
    *pFailed = 0;
    return true;
  case 1: *pFailed = testRead(pName); return true;
  case 2: *pFailed = testVramTries(0, 0); *pName = s_testName; return true;
  case 3: *pFailed = testVramTries(1, 0); *pName = s_testName; return true;
  case 4: *pFailed = testVramTries(2, 0); *pName = s_testName; return true;
  case 5: *pFailed = testVramTries(0, 1); *pName = s_testName; return true;
  case 6: *pFailed = testVramTries(1, 8); *pName = s_testName; return true;
  case 7: *pFailed = testVramTries(1, 16); *pName = s_testName; return true;
  case 10: *pFailed = testVramTries(2, 16); *pName = s_testName; return true;
  case 8:
    // (Not a test: where the first write that did not arrive went.)
    s_testAt = 0;
    if (!s_lostSearched) testPutText("lost: none");
    else if (s_lostAt == 0xFFFF) testPutText("lost: nowhere");
    else
    {
      testPutText("lost: at ");
      static const char hex[] = "0123456789ABCDEF";
      char h[5] = { hex[s_lostAt >> 12], hex[(s_lostAt >> 8) & 15], hex[(s_lostAt >> 4) & 15], hex[s_lostAt & 15], 0 };
      testPutText(h);
    }
    *pName = s_testName;
    *pFailed = 0;
    return true;
  case 9: *pName = "CGRAM"; *pFailed = testCgram(); return true;
  default:
    testsOver();
    return false;
  }
}
