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
//     tiles) is laid into the SNES's 64 KB:
//       char blocks 0-1      0x0000-0x7FFF   1024 tiles
//       screen blocks 24-31  0x8000-0xBFFF
//       sprite tiles         0xC000-0xFFFF   512 tiles
//   - A sprite is put together from 8x8 hardware sprites, which keeps the GBA's way of
//     numbering a sprite's tiles one after the other. Sprite tiles come in the GBA's format
//     (the packs have them so) and are converted when they are loaded.

#include "video.h"

#include "hal.h"

#include <snes.h>
#include <string.h>

#define OFFSET_X 8
#define OFFSET_Y 32

// Map cells a frame can bring in (both layers of a room shown at once are 2 x 32 x 22), and
// those a vertical blank has time for.
#define MAP_QUEUE 2048
#define MAP_QUEUE_VBLANK 128
#define OAM_SPRITES 128

static uint8_t s_oam[OAM_SPRITES * 4 + OAM_SPRITES / 4] BM_EWRAM_BSS;
static BmSprite s_sprites[BM_SPRITE_COUNT] BM_EWRAM_BSS;
static bool s_spritesDirty;
// Sprites from here on have never been shown.
static uint8_t s_spriteEnd;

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
static uint16_t s_queueAddress[MAP_QUEUE] BM_EWRAM_BSS;
static uint16_t s_queueValue[MAP_QUEUE] BM_EWRAM_BSS;
static uint16_t s_queued;

// Columns of map cells waiting for the vertical blank, each written with one DMA transfer
// with the address stepping by 32 words. They are older than any cell in the queue above:
// before a cell is queued after a column, the columns become cells (see queueColumnsAsCells).
#define COLUMN_JOBS 8
static uint16_t s_columnAddress[COLUMN_JOBS];
static uint8_t s_columnCount[COLUMN_JOBS];
static uint16_t s_columnData[COLUMN_JOBS][32] BM_EWRAM_BSS;
static uint8_t s_columns;

// hal_snes.c: the colours written since the last time, to palette memory.
void bm_snes_palette_flush(void);

static void flushObjTiles(void);

// The screen is off until the next frame, so video memory can be written right away.
static bool s_blanked;

// Brightness per line: 32 dark lines, 160 lines of picture, dark to the end.
static const uint8_t s_brightnessTable[] = { 32, 0x00, 127, 0x0F, 33, 0x0F, 1, 0x00, 0 };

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
    REG_MDMAEN = 0x01;
  }
  s_columns = 0;
  REG_VMAIN = 0x80;
}

static void flushQueue(void)
{
  for (uint16_t i = 0; i < s_queued; i++)
  {
    REG_VMADD = s_queueAddress[i];
    REG_VMDATA = s_queueValue[i];
  }
  s_queued = 0;
}

static void blank(void)
{
  if (s_blanked) return;
  s_blanked = true;
  REG_HDMAEN = 0;
  REG_INIDISP = 0x80;
  REG_VMAIN = 0x80;
  flushQueue();
  flushColumns();
  flushObjTiles();
  bm_snes_palette_flush();
}

// The word address in the SNES's video memory of a byte offset in the GBA's background
// memory, or 0xFFFF where there is nothing.
static uint16_t bgAddress(uint32_t offset)
{
  if (offset < 0x8000u) return (uint16_t)(offset >> 1);
  if (offset >= 0xC000u && offset < 0x10000u) return (uint16_t)((offset - 0x4000u) >> 1);
  return 0xFFFF;
}

void bmVideoInit(void)
{
  s_blanked = false;
  blank();
  REG_BGMODE = 0x01;
  REG_OBSEL = 0x03;       // 8x8 and 16x16 sprites, tiles at word 0x6000
  REG_TM = 0;
  // Window 1 is the picture; outside of it nothing is drawn and the backdrop is black.
  REG_WH0 = OFFSET_X;
  REG_WH1 = OFFSET_X + BM_HAL_SCREEN_WIDTH - 1;
  REG_W12SEL = 0x33;
  REG_W34SEL = 0x03;
  REG_WOBJSEL = 0x23;
  REG_TMW = 0x17;
  REG_CGWSEL = 0x40;
  REG_CGADSUB = 0;

  REG_DMAP(7) = 0x00;
  REG_BBAD(7) = 0x00;
  REG_A1T(7) = (uint16_t)(uintptr_t)s_brightnessTable;
  REG_A1B(7) = (uint8_t)((uintptr_t)s_brightnessTable >> 16);

  for (int i = 0; i < BM_SPRITE_COUNT; i++) s_sprites[i].visible = false;
  s_spriteEnd = 0;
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
  uint16_t map = bgAddress(pInfo->screenBlock * 0x800u);
  if (pInfo->charBlock > 1 || pInfo->colors256 || map == 0xFFFF)
  {
    return BM_ERROR_INVALID_ARGUMENT;   // not on this hardware
  }
  s_configured[bg] = true;
  s_priority[bg] = pInfo->priority;
  s_screen[bg] = (uint8_t)(((map >> 8) & 0xFC) | (unsigned)pInfo->size);
  s_tileBase[bg] = (uint8_t)(pInfo->charBlock * 2);   // in units of 0x1000 words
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

BmResult bmTilesLoadBg(uint8_t charBlock, uint16_t tileIndex, const void *pData, uint32_t size)
{
  uint32_t offset = charBlock * 0x4000u + tileIndex * 32u;
  if (charBlock > 1 || pData == NULL || (size & 1) || offset + size > 0x8000u)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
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
#define OBJ_JOBS 24
#define OBJ_BUDGET 4096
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
    REG_MDMAEN = 0x01;
  }
  s_objJobs = 0;
  s_objStaged = 0;
  s_objBytes = 0;
}

// Whether a copy of `size` bytes can wait for the vertical blank.
static bool objCanWait(uint32_t size)
{
  return !s_blanked && s_objJobs < OBJ_JOBS && size <= (uint32_t)(OBJ_BUDGET - s_objBytes);
}

static void objJob(uint16_t address, uint32_t source, uint16_t size)
{
  uint8_t j = s_objJobs++;
  s_objJobAddress[j] = address;
  s_objJobSource[j] = source;
  s_objJobSize[j] = size;
  s_objBytes = (uint16_t)(s_objBytes + size);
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

// The queued columns as cells at the end of the cell queue, so that cells queued after them
// are written after them. Returns false if they do not fit.
static bool queueColumnsAsCells(void)
{
  for (uint8_t j = 0; j < s_columns; j++)
  {
    uint8_t n = s_columnCount[j];
    if (n > MAP_QUEUE - s_queued) return false;
    for (uint8_t i = 0; i < n; i++)
    {
      s_queueAddress[s_queued] = (uint16_t)(s_columnAddress[j] + 32u * i);
      s_queueValue[s_queued] = s_columnData[j][i];
      s_queued++;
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
  if (s_blanked)
  {
    REG_VMAIN = 0x81;
    REG_VMADD = (uint16_t)(0x4000u + ((uint16_t)(screenBlock - 24) << 10) + firstEntry);
    for (uint8_t i = 0; i < (uint8_t)count; i++) REG_VMDATA = pEntries[i];
    REG_VMAIN = 0x80;
    return BM_SUCCESS;
  }
  uint8_t j = s_columns++;
  s_columnAddress[j] = (uint16_t)(0x4000u + ((uint16_t)(screenBlock - 24) << 10) + firstEntry);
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
  uint16_t address = (uint16_t)(0x4000u + ((uint16_t)(screenBlock - 24) << 10) + firstEntry);
  uint16_t n = (uint16_t)count;
  if (s_columns != 0 && !queueColumnsAsCells()) blank();   // (writes the columns and cells)
  uint16_t queued = s_queued;
  if (n > MAP_QUEUE - queued || s_blanked)
  {
    // More than a frame should bring (a room shown anew, with the UI's map): the screen goes
    // off for this frame, and the cells are written now.
    blank();
    REG_VMAIN = 0x80;
    REG_VMADD = address;
    for (uint16_t i = 0; i < n; i++) REG_VMDATA = pEntries[i];
    return BM_SUCCESS;
  }
  for (uint16_t i = 0; i < n; i++)
  {
    s_queueAddress[queued] = (uint16_t)(address + i);
    s_queueValue[queued] = pEntries[i];
    queued++;
  }
  s_queued = queued;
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
  s_sprites[index] = *pSprite;
  if (index >= s_spriteEnd) s_spriteEnd = (uint8_t)(index + 1);
  s_spritesDirty = true;
  return BM_SUCCESS;
}

void bmSpriteHide(uint8_t index)
{
  if (index < s_spriteEnd && s_sprites[index].visible)
  {
    s_sprites[index].visible = false;
    s_spritesDirty = true;
  }
}

// Width and height in tiles by shape and size, as on the GBA.
static const uint8_t s_tilesWide[3][4] = { { 1, 2, 4, 8 }, { 2, 4, 4, 8 }, { 1, 1, 2, 4 } };
static const uint8_t s_tilesHigh[3][4] = { { 1, 2, 4, 8 }, { 1, 1, 2, 4 }, { 2, 4, 4, 8 } };

// Builds the hardware sprites from the sprites of the API.
static void buildOam(void)
{
  uint8_t used = 0;
  memset(s_oam + OAM_SPRITES * 4, 0, OAM_SPRITES / 4);
  const BmSprite *s = s_sprites;
  for (uint8_t i = 0; i < s_spriteEnd && used < OAM_SPRITES; i++, s++)
  {
    if (!s->visible || s->mode == BM_SPRITE_OBJ_WINDOW) continue;
    uint8_t wide = s_tilesWide[s->shape][s->size], high = s_tilesHigh[s->shape][s->size];
    // An affine sprite's box is twice its size around its centre; there are no rotated or
    // scaled sprites here, so it is drawn as it is, at that centre.
    int16_t sx = s->x, sy = s->y;
    if (s->affine != 0)
    {
      sx = (int16_t)(sx + wide * 4);
      sy = (int16_t)(sy + high * 4);
    }
    uint8_t attributes = (uint8_t)((s->vflip ? 0x80 : 0) | (s->hflip ? 0x40 : 0) | ((3 - s->priority) << 4) |
                                   ((s->paletteBank & 7) << 1));
    for (uint8_t ty = 0; ty < high && used < OAM_SPRITES; ty++)
    {
      int16_t y = (int16_t)(sy + OFFSET_Y + ty * 8);
      if (y <= -8 || y >= 224) continue;
      uint8_t row = s->vflip ? (uint8_t)(high - 1 - ty) : ty;
      for (uint8_t tx = 0; tx < wide && used < OAM_SPRITES; tx++)
      {
        int16_t x = (int16_t)(sx + OFFSET_X + tx * 8);
        if (x <= -8 || x >= 256) continue;
        uint8_t column = s->hflip ? (uint8_t)(wide - 1 - tx) : tx;
        uint16_t tile = (uint16_t)(s->tile + row * wide + column);
        uint8_t *o = &s_oam[used * 4];
        o[0] = (uint8_t)x;
        o[1] = (uint8_t)y;
        o[2] = (uint8_t)tile;
        o[3] = (uint8_t)(attributes | ((tile >> 8) & 1));
        if (x < 0) s_oam[OAM_SPRITES * 4 + (used >> 2)] |= (uint8_t)(1 << ((used & 3) * 2));
        used++;
      }
    }
  }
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

// --- Windows, colour effects, line tables (not yet) ------------------------------------------

void bmWindowSet(uint8_t window, uint8_t left, uint8_t top, uint8_t right, uint8_t bottom)
{
  (void)window, (void)left, (void)top, (void)right, (void)bottom;
}

void bmWindowEnable(uint8_t mask)
{
  (void)mask;
}

void bmWindowLayers(uint8_t inside0, uint8_t inside1, uint8_t outside, uint8_t objWindow)
{
  (void)inside0, (void)inside1, (void)outside, (void)objWindow;
}

void bmBlendSet(BmBlendEffect effect, uint8_t first, uint8_t second, uint8_t eva, uint8_t evb, uint8_t evy)
{
  (void)effect, (void)first, (void)second, (void)eva, (void)evb, (void)evy;
}

BmResult bmVideoSetLineTable(uint8_t slot, uint16_t reg, const uint16_t *pValues)
{
  (void)reg, (void)pValues;
  return slot < BM_HAL_LINE_TABLES ? BM_SUCCESS : BM_ERROR_INVALID_ARGUMENT;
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
  if (s_queued > MAP_QUEUE_VBLANK)
  {
    blank();
    REG_VMAIN = 0x80;
    flushQueue();
  }
  bool sprites = s_spritesDirty;
  if (sprites)
  {
    buildOam();
    s_spritesDirty = false;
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
    REG_MDMAEN = 0x01;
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
  if (s_blanked)
  {
    s_blanked = false;
    REG_INIDISP = 0x00;
  }
  REG_HDMAEN = 0x80;
  return frame;
}
