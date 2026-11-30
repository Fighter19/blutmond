/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */
#include "collision.h"

#include "pack.h"

#include <limits.h>

// Height profiles, docs/spec/room-format.md section 3.3: height of the solid part per pixel
// column, from the bottom. One table in ROM; flips mirror the lookup.
static const uint8_t s_heights[16][16] = {
  {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},                 // empty
  {16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16}, // full
  {8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8},                 // half top (with vflip)
  {8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8},                 // half bottom
  {16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 0, 0},         // half left
  {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16},          // slope 1:1
  {0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8},                 // slope 1:2 a
  {8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16},    // slope 1:2 b
  {0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4},                 // slope 1:4 a
  {4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8},                 // slope 1:4 b
  {8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12},        // slope 1:4 c
  {12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 16}, // slope 1:4 d
  {2, 4, 6, 8, 10, 12, 14, 16, 16, 16, 16, 16, 16, 16, 16, 16},     // slope 2:1 low
  {0, 0, 0, 0, 0, 0, 0, 0, 2, 4, 6, 8, 10, 12, 14, 16},             // slope 2:1 high
  {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},                 // custom (not yet)
  {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},                 // reserved
};

bool bmCollisionInit(BmCollision *pCollision, const uint8_t *pChunk, uint32_t size, bool edgesSolid)
{
  if (pChunk == NULL || size < 8)
  {
    return false;
  }
  pCollision->width = bmRead16(pChunk);
  pCollision->height = bmRead16(pChunk + 2);
  pCollision->cellSize = pChunk[4];
  pCollision->edgesSolid = edgesSolid ? 1 : 0;
  pCollision->pCells = pChunk + 8;
  pCollision->pOverrides = NULL;
  pCollision->overrideCount = 0;
  pCollision->pBoxes = NULL;
  pCollision->boxCount = 0;
  return (pCollision->cellSize == 16 || pCollision->cellSize == 8) &&
         size >= 8u + (uint32_t)pCollision->width * pCollision->height * 2u;
}

// Where cell (cx, cy) of the grid is (inside it). On the SNES a chunk of the pack is in one
// bank (at most 64 KB): the offset fits 16 bits, a quicker multiplication.
#ifdef BM_PLATFORM_SNES
typedef uint16_t BmCellIndex;
#else
typedef uint32_t BmCellIndex;
#endif
static inline BmCellIndex cellOffset(const BmCollision *pCollision, int32_t cx, int32_t cy)
{
  return (BmCellIndex)(((BmCellIndex)cy * pCollision->width + (BmCellIndex)cx) * 2u);
}

void bmCollisionCell(const BmCollision *pCollision, int32_t cx, int32_t cy, uint8_t *pShape, uint8_t *pMaterial)
{
  if (cx < 0 || cy < 0 || cx >= pCollision->width || cy >= pCollision->height)
  {
    // Outside: walls at the left, right and top edge when the room says so; open at the bottom.
    bool wall = pCollision->edgesSolid && cy < pCollision->height;
    *pShape = wall ? (uint8_t)(BM_SHAPE_FULL | BM_CELL_SOLID_TOP | BM_CELL_SOLID_SIDES) : 0;
    *pMaterial = 0;
    return;
  }
  for (uint8_t k = 0; k < pCollision->overrideCount; k++)
  {
    const BmCellOverride *o = &pCollision->pOverrides[k];
    if (cx >= o->x0 && cx < o->x1 && cy >= o->y0 && cy < o->y1)
    {
      *pShape = o->shape;
      *pMaterial = o->material;
      return;
    }
  }
  const uint8_t *p = pCollision->pCells + cellOffset(pCollision, cx, cy);
  *pShape = p[0];
  *pMaterial = p[1];
}

uint8_t bmShapeHeight(uint8_t cellByte0, int32_t lx)
{
  uint8_t shape = cellByte0 & 15;
  if (cellByte0 & BM_CELL_HFLIP)
  {
    lx = 15 - lx;
  }
  return s_heights[shape][lx & 15];
}

static int32_t floorDiv(int32_t v, int32_t d)
{
  // The cell sizes there are. A shift rounds down for negative values too, and none of the
  // processors this runs on has a division instruction.
  // (bmCollisionInit takes no other cell size.)
  return d == 16 ? v >> 4 : v >> 3;
}

// Scale a pixel column inside a cell to the 16-column profile.
static int32_t profileColumn(const BmCollision *pCollision, int32_t x)
{
  int32_t lx = x & (pCollision->cellSize - 1);   // (a cell size is a power of two)
  return pCollision->cellSize == 16 ? lx : lx * 2;
}

static int32_t scaledHeight(const BmCollision *pCollision, uint8_t b0, int32_t x)
{
  int32_t h = bmShapeHeight(b0, profileColumn(pCollision, x));
  return pCollision->cellSize == 16 ? h : h / 2;
}

static int32_t cellFloor(const BmCollision *pCollision, int32_t x, int32_t yFrom, int32_t yTo, bool jumpThrough);

#ifdef BM_PLATFORM_SNES
// In 16 bits (the SNES; the same results): places within NEAR of the room's origin, a copy for
// each cell size (8 << 1, 16 << 0: SHIFT 3 or 4), so that a place's cell is a shift by a
// constant, not by the cell size (a loop of 32-bit shifts).
#define NEAR 16384
static inline bool near16(int32_t v)
{
  return v >= -NEAR && v < NEAR;
}

// The cell's first byte at (cx, cy), as bmCollisionCell gives it.
static inline __attribute__((always_inline)) uint8_t cell16(const BmCollision *c, int16_t cx, int16_t cy)
{
  if (c->overrideCount == 0 && cx >= 0 && cy >= 0 && cx < (int16_t)c->width && cy < (int16_t)c->height)
    return c->pCells[(uint16_t)(((uint16_t)cy * c->width + (uint16_t)cx) * 2u)];
  uint8_t b0, material;
  bmCollisionCell(c, cx, cy, &b0, &material);
  return b0;
}

// The height of the cell's shape at pixel x (scaledHeight).
static inline __attribute__((always_inline)) int16_t height16(uint8_t b0, int16_t x, uint8_t shift)
{
  int16_t lx = (int16_t)(x & ((1 << shift) - 1));
  int16_t h = bmShapeHeight(b0, shift == 4 ? lx : lx * 2);
  return shift == 4 ? h : h >> 1;
}

static inline __attribute__((always_inline)) int32_t cellFloor16(const BmCollision *c, int16_t x, int16_t yFrom, int16_t yTo, bool jumpThrough,
                                                                 uint8_t shift)
{
  int16_t cs = (int16_t)(1 << shift), cx = (int16_t)(x >> shift), cyEnd = (int16_t)(yTo >> shift);
  for (int16_t cy = (int16_t)(yFrom >> shift); cy <= cyEnd; cy++)
  {
    uint8_t b0 = cell16(c, cx, cy);
    if ((b0 & 15) == BM_SHAPE_EMPTY || (b0 & BM_CELL_VFLIP)) continue;
    bool top = (b0 & BM_CELL_SOLID_TOP) != 0, sides = (b0 & BM_CELL_SOLID_SIDES) != 0;
    if (!top || (!sides && !jumpThrough)) continue;
    int16_t h = (b0 & 15) == BM_SHAPE_HALF_TOP ? 0 : height16(b0, x, shift);
    if (h == 0) continue;
    int16_t surface = (int16_t)((cy * cs) + cs - h);
    if (surface >= yFrom && surface <= yTo) return surface;
  }
  return INT32_MAX;
}

static inline __attribute__((always_inline)) bool solidSides16(const BmCollision *c, int16_t x, int16_t y, uint8_t shift)
{
  int16_t cs = (int16_t)(1 << shift), cy = (int16_t)(y >> shift);
  uint8_t b0 = cell16(c, (int16_t)(x >> shift), cy);
  if (!(b0 & BM_CELL_SOLID_SIDES) || (b0 & 15) == BM_SHAPE_EMPTY) return false;
  int16_t h = height16(b0, x, shift), ly = (int16_t)(y - (cy * cs));
  bool fromTop = (b0 & BM_CELL_VFLIP) != 0 || (b0 & 15) == BM_SHAPE_HALF_TOP;
  return fromTop ? ly < h : ly >= cs - h;
}

static inline __attribute__((always_inline)) bool solidPlatform16(const BmCollision *c, int16_t x, int16_t y, uint8_t shift)
{
  int16_t cs = (int16_t)(1 << shift), cy = (int16_t)(y >> shift);
  uint8_t b0 = cell16(c, (int16_t)(x >> shift), cy);
  if (!(b0 & BM_CELL_SOLID_TOP) || (b0 & BM_CELL_SOLID_SIDES) || (b0 & 15) == BM_SHAPE_EMPTY || (b0 & BM_CELL_VFLIP)) return false;
  return y - (cy * cs) >= cs - height16(b0, x, shift);
}
#endif

int32_t bmCollisionFloor(const BmCollision *pCollision, int32_t x, int32_t yFrom, int32_t yTo, bool jumpThrough)
{
  // The cells' floor, or a solid box's top in the column if that is higher.
#ifdef BM_PLATFORM_SNES
  int32_t floor = !(near16(x) && near16(yFrom) && near16(yTo)) ? cellFloor(pCollision, x, yFrom, yTo, jumpThrough)
                  : pCollision->cellSize == 16 ? cellFloor16(pCollision, (int16_t)x, (int16_t)yFrom, (int16_t)yTo, jumpThrough, 4)
                                               : cellFloor16(pCollision, (int16_t)x, (int16_t)yFrom, (int16_t)yTo, jumpThrough, 3);
#else
  int32_t floor = cellFloor(pCollision, x, yFrom, yTo, jumpThrough);
#endif
  for (uint8_t k = 0; k < pCollision->boxCount; k++)
  {
    const BmSolidBox *b = &pCollision->pBoxes[k];
    if (x >= b->x && x < b->x + b->w && b->y >= yFrom && b->y <= yTo && b->y < floor) floor = b->y;
  }
  return floor;
}

static int32_t cellFloor(const BmCollision *pCollision, int32_t x, int32_t yFrom, int32_t yTo, bool jumpThrough)
{
  int32_t cs = pCollision->cellSize;
  int32_t cx = floorDiv(x, cs);
  int32_t cyEnd = floorDiv(yTo, cs);
  // Inside the grid without overrides (the usual case) the cells are read straight from
  // their row, a row's step at a time.
  bool direct = pCollision->overrideCount == 0 && cx >= 0 && cx < pCollision->width;
  const uint8_t *row = NULL;
  for (int32_t cy = floorDiv(yFrom, cs); cy <= cyEnd; cy++)
  {
    uint8_t b0, material;
    if (direct && cy >= 0 && cy < pCollision->height)
    {
      if (row == NULL) row = pCollision->pCells + cellOffset(pCollision, cx, cy);
      b0 = row[0];
    }
    else
    {
      bmCollisionCell(pCollision, cx, cy, &b0, &material);
    }
    if (row != NULL) row += (BmCellIndex)(pCollision->width * 2u);
    if ((b0 & 15) == BM_SHAPE_EMPTY || (b0 & BM_CELL_VFLIP))
    {
      continue;  // ceiling shapes have no floor on top
    }
    bool top = (b0 & BM_CELL_SOLID_TOP) != 0;
    bool sides = (b0 & BM_CELL_SOLID_SIDES) != 0;
    if (!top || (!sides && !jumpThrough))
    {
      continue;
    }
    int32_t h = scaledHeight(pCollision, b0, x);
    if ((b0 & 15) == BM_SHAPE_HALF_TOP)
    {
      h = 0;  // a half_top cell without vflip is treated as having no floor
    }
    if (h == 0)
    {
      continue;
    }
    int32_t surface = cy * cs + cs - h;
    if (surface >= yFrom && surface <= yTo)
    {
      return surface;
    }
    // A surface above yFrom is out of reach (a wall for this column); keep looking below.
  }
  return INT32_MAX;
}

bool bmCollisionBoxAt(const BmCollision *pCollision, int32_t x, int32_t yTop, int32_t yBottom, BmSolidBox *pBox)
{
  for (uint8_t k = 0; k < pCollision->boxCount; k++)
  {
    const BmSolidBox *b = &pCollision->pBoxes[k];
    if (x >= b->x && x < b->x + b->w && yTop < b->y + b->h && yBottom >= b->y)
    {
      *pBox = *b;
      return true;
    }
  }
  return false;
}

bool bmCollisionSolidSides(const BmCollision *pCollision, int32_t x, int32_t y)
{
  for (uint8_t k = 0; k < pCollision->boxCount; k++)
  {
    const BmSolidBox *b = &pCollision->pBoxes[k];
    if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h) return true;
  }
#ifdef BM_PLATFORM_SNES
  if (near16(x) && near16(y))
    return pCollision->cellSize == 16 ? solidSides16(pCollision, (int16_t)x, (int16_t)y, 4) : solidSides16(pCollision, (int16_t)x, (int16_t)y, 3);
#endif
  int32_t cs = pCollision->cellSize;
  int32_t cx = floorDiv(x, cs), cy = floorDiv(y, cs);
  uint8_t b0, material;
  bmCollisionCell(pCollision, cx, cy, &b0, &material);
  if (!(b0 & BM_CELL_SOLID_SIDES) || (b0 & 15) == BM_SHAPE_EMPTY)
  {
    return false;
  }
  int32_t h = scaledHeight(pCollision, b0, x);
  int32_t ly = y - cy * cs;
  bool fromTop = (b0 & BM_CELL_VFLIP) != 0 || (b0 & 15) == BM_SHAPE_HALF_TOP;
  return fromTop ? ly < h : ly >= cs - h;
}

bool bmCollisionSolidPlatform(const BmCollision *pCollision, int32_t x, int32_t y)
{
#ifdef BM_PLATFORM_SNES
  if (near16(x) && near16(y))
    return pCollision->cellSize == 16 ? solidPlatform16(pCollision, (int16_t)x, (int16_t)y, 4) : solidPlatform16(pCollision, (int16_t)x, (int16_t)y, 3);
#endif
  int32_t cs = pCollision->cellSize;
  int32_t cx = floorDiv(x, cs), cy = floorDiv(y, cs);
  uint8_t b0, material;
  bmCollisionCell(pCollision, cx, cy, &b0, &material);
  if (!(b0 & BM_CELL_SOLID_TOP) || (b0 & BM_CELL_SOLID_SIDES) || (b0 & 15) == BM_SHAPE_EMPTY || (b0 & BM_CELL_VFLIP)) return false;
  int32_t h = scaledHeight(pCollision, b0, x);
  return y - cy * cs >= cs - h;
}

uint8_t bmCollisionMaterial(const BmCollision *pCollision, int32_t x, int32_t y)
{
  uint8_t b0, material;
#ifdef BM_PLATFORM_SNES
  if (near16(x) && near16(y))
  {
    int16_t cx = pCollision->cellSize == 16 ? (int16_t)((int16_t)x >> 4) : (int16_t)((int16_t)x >> 3);
    int16_t cy = pCollision->cellSize == 16 ? (int16_t)((int16_t)y >> 4) : (int16_t)((int16_t)y >> 3);
    if (pCollision->overrideCount == 0 && cx >= 0 && cy >= 0 && cx < (int16_t)pCollision->width && cy < (int16_t)pCollision->height)
      return pCollision->pCells[(uint16_t)(((uint16_t)cy * pCollision->width + (uint16_t)cx) * 2u) + 1] & 15;
    bmCollisionCell(pCollision, cx, cy, &b0, &material);
    return material & 15;
  }
#endif
  bmCollisionCell(pCollision, floorDiv(x, pCollision->cellSize), floorDiv(y, pCollision->cellSize), &b0, &material);
  return material & 15;
}
