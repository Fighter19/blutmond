/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */
#include "room.h"

#include "hal.h"
#include "video.h"

// Hardware map per layer: 64x32 entries (512x256 pixels) in two screen blocks.
#define HW_COLS 64
#define HW_ROWS 32
// Cells that must be present to cover the screen at any sub-tile scroll position.
#define WINDOW_COLS 32
#define WINDOW_ROWS 22
// Screen blocks 26-31 (the top of char block 3) hold the maps; tiles use char blocks 0-1.
#define FIRST_SCREEN_BLOCK 26

#define ROOM_HEADER_SIZE 44
#define ROOM_LAYER_SIZE 12

uint32_t bmRoomCount(const BmPack *pPack)
{
  uint32_t count = 0;
  for (int32_t i = bmPackFindChunk(pPack, BM_CHUNK_ROOM, 0); i >= 0; i = bmPackFindChunk(pPack, BM_CHUNK_ROOM, (uint32_t)i + 1))
  {
    count++;
  }
  return count;
}

BmResult bmRoomOpen(BmRoom *pRoom, const BmPack *pPack, uint32_t index)
{
  int32_t chunk = -1;
  for (uint32_t n = 0; n <= index; n++)
  {
    chunk = bmPackFindChunk(pPack, BM_CHUNK_ROOM, (uint32_t)(chunk + 1));
    if (chunk < 0)
    {
      return BM_ERROR_INVALID_ARGUMENT;
    }
  }
  uint32_t size = 0;
  const uint8_t *p = bmPackChunkData(pPack, (uint32_t)chunk, &size);
  if (p == NULL || size < ROOM_HEADER_SIZE || p[5] > BM_ROOM_MAX_LAYERS || size < ROOM_HEADER_SIZE + (uint32_t)p[5] * ROOM_LAYER_SIZE)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }

  *pRoom = (BmRoom){0};
  pRoom->pPack = pPack;
  pRoom->widthPx = bmRead16(p + 0);
  pRoom->heightPx = bmRead16(p + 2);
  pRoom->collisionCell = p[4];
  pRoom->layerCount = p[5];
  pRoom->flags = bmRead16(p + 6);
  pRoom->gravity = (int32_t)bmRead32(p + 8);
  pRoom->maxFallSpeed = (int32_t)bmRead32(p + 12);
  pRoom->waterGravity = (int32_t)bmRead32(p + 16);
  pRoom->waterMaxFallSpeed = (int32_t)bmRead32(p + 20);
  pRoom->musicId = bmRead16(p + 24);
  pRoom->objectCount = bmRead16(p + 26);
  pRoom->tilesChunk = bmRead16(p + 30);
  pRoom->paletteChunk = bmRead16(p + 32);
  pRoom->collisionChunk = bmRead16(p + 34);
  pRoom->objectsChunk = bmRead16(p + 36);

  for (uint8_t i = 0; i < pRoom->layerCount; i++)
  {
    const uint8_t *l = p + ROOM_HEADER_SIZE + i * ROOM_LAYER_SIZE;
    BmRoomLayer *pLayer = &pRoom->layers[i];
    pLayer->role = l[0];
    pLayer->priority = l[1] & 3;
    pLayer->bg = i;
    pLayer->parallaxX = (int32_t)bmRead32(l + 4);
    pLayer->parallaxY = (int32_t)bmRead32(l + 8);

    uint32_t mapSize = 0;
    const uint8_t *m = bmPackChunkData(pPack, bmRead16(l + 2), &mapSize);
    if (m == NULL || mapSize < 8)
    {
      return BM_ERROR_INVALID_ARGUMENT;
    }
    pLayer->width8 = bmRead16(m + 0);
    pLayer->height8 = bmRead16(m + 2);
    if (mapSize < 8u + (uint32_t)pLayer->width8 * pLayer->height8 * 2u)
    {
      return BM_ERROR_INVALID_ARGUMENT;
    }
    pLayer->pEntries = m + 8;
  }
  return BM_SUCCESS;
}


// The cells of a column or a row of a layer, written to their places in the hardware ring map:
// a column with up to two bmMapLoadColumn calls (the ring's rows wrap after 32), a row with up
// to three bmMapLoad calls (a row is two screen blocks wide). The fields of the layer are read
// once and the offset into the room map follows the cells. Outside the room the cells are 0.
static void writeColumn(const BmRoomLayer *pLayer, int32_t x)
{
  int32_t y0 = pLayer->windowY;
  uint16_t column[WINDOW_ROWS];
  // The rows of the window that are in the room: first to end; the others are 0.
  int32_t first = 0, end = 0;
  if (x >= 0 && x < pLayer->width8)
  {
    first = y0 < 0 ? -y0 : 0;
    end = pLayer->height8 - y0;
    if (end > WINDOW_ROWS) end = WINDOW_ROWS;
    if (first > end) first = end;
  }
  uint8_t n = 0;
  for (; n < first; n++) column[n] = 0;
  if (n < end)
  {
    uint32_t stride = (uint32_t)pLayer->width8 * 2u;
    const uint8_t *p = pLayer->pEntries + ((uint32_t)(y0 + n) * pLayer->width8 + (uint32_t)x) * 2u;
    for (; n < end; n++, p += stride) column[n] = bmRead16(p);
  }
  for (; n < WINDOW_ROWS; n++) column[n] = 0;

  uint32_t hx = (uint32_t)x & (HW_COLS - 1);
  uint8_t block = (uint8_t)(FIRST_SCREEN_BLOCK + pLayer->bg * 2 + (hx >= 32 ? 1 : 0));
  uint32_t hy = (uint32_t)y0 & (HW_ROWS - 1);
  uint32_t run = HW_ROWS - hy < WINDOW_ROWS ? HW_ROWS - hy : WINDOW_ROWS;
  bmMapLoadColumn(block, (uint16_t)(hy * 32 + (hx & 31)), column, run);
  if (run < WINDOW_ROWS)
  {
    bmMapLoadColumn(block, (uint16_t)(hx & 31), column + run, WINDOW_ROWS - run);
  }
}

static void writeRow(const BmRoomLayer *pLayer, int32_t y)
{
  uint32_t width = pLayer->width8;
  const uint8_t *pEntries = pLayer->pEntries;
  bool inside = y >= 0 && y < pLayer->height8;
  int32_t x0 = pLayer->windowX;
  uint16_t row[WINDOW_COLS];
  uint32_t offset = (uint32_t)y * width + (uint32_t)x0;
  int32_t x = x0;
  for (uint8_t n = 0; n < WINDOW_COLS; n++, x++, offset++)
  {
    row[n] = inside && x >= 0 && (uint32_t)x < width ? bmRead16(pEntries + offset * 2u) : 0;
  }

  uint32_t hy = (uint32_t)y & (HW_ROWS - 1);
  for (uint32_t n = 0; n < WINDOW_COLS;)
  {
    uint32_t hx = (uint32_t)(x0 + (int32_t)n) & (HW_COLS - 1);
    uint32_t run = 32 - (hx & 31);
    if (run > WINDOW_COLS - n) run = WINDOW_COLS - n;
    uint8_t block = (uint8_t)(FIRST_SCREEN_BLOCK + pLayer->bg * 2 + (hx >= 32 ? 1 : 0));
    bmMapLoad(block, (uint16_t)(hy * 32 + (hx & 31)), row + n, run);
    n += run;
  }
}

static int32_t floorDiv8(int32_t v)
{
  return v >= 0 ? v / 8 : -((-v + 7) / 8);
}

static void updateLayer(BmRoomLayer *pLayer, int32_t cameraX, int32_t cameraY)
{
  // Layer scroll from the camera and the parallax factor (fix 24.8).
  int32_t lx = (int32_t)(((int64_t)cameraX * pLayer->parallaxX) >> 8);
  int32_t ly = (int32_t)(((int64_t)cameraY * pLayer->parallaxY) >> 8);
  int32_t wx = floorDiv8(lx);
  int32_t wy = floorDiv8(ly);

  int32_t dx = wx - pLayer->windowX;
  int32_t dy = wy - pLayer->windowY;
  if (!pLayer->loaded || dx >= WINDOW_COLS || dx <= -WINDOW_COLS || dy >= WINDOW_ROWS || dy <= -WINDOW_ROWS)
  {
    pLayer->windowX = wx;
    pLayer->windowY = wy;
    for (int32_t y = wy; y < wy + WINDOW_ROWS; y++)
    {
      writeRow(pLayer, y);
    }
    pLayer->loaded = true;
  }
  else
  {
    // Move the window one column/row at a time, writing what comes into view.
    while (pLayer->windowX < wx)
    {
      pLayer->windowX++;
      writeColumn(pLayer, pLayer->windowX + WINDOW_COLS - 1);
    }
    while (pLayer->windowX > wx)
    {
      pLayer->windowX--;
      writeColumn(pLayer, pLayer->windowX);
    }
    while (pLayer->windowY < wy)
    {
      pLayer->windowY++;
      writeRow(pLayer, pLayer->windowY + WINDOW_ROWS - 1);
    }
    while (pLayer->windowY > wy)
    {
      pLayer->windowY--;
      writeRow(pLayer, pLayer->windowY);
    }
  }
  bmBgSetScroll(pLayer->bg, (int16_t)(lx & 511), (int16_t)(ly & 255));
}

static int32_t clampCamera(int32_t v, int32_t roomSize, int32_t screenSize)
{
  int32_t max = roomSize - screenSize;
  if (max < 0) max = 0;
  return v < 0 ? 0 : (v > max ? max : v);
}

void bmRoomSetCamera(BmRoom *pRoom, int32_t cameraX, int32_t cameraY)
{
  pRoom->cameraX = clampCamera(cameraX, pRoom->widthPx, BM_HAL_SCREEN_WIDTH);
  pRoom->cameraY = clampCamera(cameraY, pRoom->heightPx, BM_HAL_SCREEN_HEIGHT);
  for (uint8_t i = 0; i < pRoom->layerCount; i++)
  {
    updateLayer(&pRoom->layers[i], pRoom->cameraX, pRoom->cameraY);
  }
}

BmResult bmRoomShow(BmRoom *pRoom, int32_t cameraX, int32_t cameraY)
{
  // Palettes
  uint32_t size = 0;
  const uint8_t *pal = bmPackChunkData(pRoom->pPack, pRoom->paletteChunk, &size);
  if (pal == NULL || size < 4 || size < 4u + pal[2] * 32u)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  for (uint32_t i = 0; i < pal[2] * 16u; i++)
  {
    BmColor c = { bmRead16(pal + 4 + i * 2) };
    bmPaletteLoadBg((uint16_t)(pal[1] * 16u + i), &c, 1);
  }

  // Tiles (4 bpp) into char block 0 and following.
  const uint8_t *tiles = bmPackChunkData(pRoom->pPack, pRoom->tilesChunk, &size);
  if (tiles == NULL || size < 4 || tiles[2] != 4)
  {
    return BM_ERROR_INVALID_ARGUMENT;
  }
  uint32_t tileBytes = bmRead16(tiles) * 32u;
  if (size < 4 + tileBytes || bmTilesLoadBg(0, 0, tiles + 4, tileBytes) != BM_SUCCESS)
  {
    return BM_ERROR_OUT_OF_MEMORY;
  }

  uint8_t mask = 0;
  for (uint8_t i = 0; i < pRoom->layerCount; i++)
  {
    BmRoomLayer *pLayer = &pRoom->layers[i];
    bmBgSetup(pLayer->bg, &(BmBgInfo){
      .charBlock = 0,
      .screenBlock = (uint8_t)(FIRST_SCREEN_BLOCK + pLayer->bg * 2),
      .size = BM_BG_SIZE_512x256,
      .priority = pLayer->priority,
    });
    pLayer->loaded = false;
    mask |= (uint8_t)(1u << pLayer->bg);
  }
  bmRoomSetCamera(pRoom, cameraX, cameraY);
  bmVideoSetLayers(mask, true);
  return BM_SUCCESS;
}
