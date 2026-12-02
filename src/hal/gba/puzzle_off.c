/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The push blocks, gates and pressure plates (src/world/puzzle.c) left out of the multiboot
// image with native scripts (game_autoplay_native_mb): everything of one shares 256 KB, and
// the level's base it plays has none. Linked before the engine's library, this takes the place
// of puzzle.c, doing what it does in a room without them: no blocks, gates nor plates; the
// collision overrides are a broken wall's cells only.

#include "game.h"
#include "puzzle.h"
#include "sprite.h"

static const char *const s_animNames[4] = { "block", "gate", "plate", "plate_down" };

void bmPuzzleEnterRoom(BmGame *g, bool fresh)
{
  (void)fresh;
  BmPuzzle *p = &g->puzzle;
  p->blockCount = p->gateCount = p->plateCount = 0;
  p->sheet = bmGameSheetFind(g, 0xFFFF, "puzzle");
  for (uint8_t a = 0; a < 4; a++)
    p->anims[a] = (int8_t)(p->sheet >= 0 ? bmSpriteSheetAnim(&g->sheets[p->sheet], g->pPack, s_animNames[a]) : -1);
  bmPuzzleOverrides(g);
}

void bmPuzzleFrame(BmGame *g, int8_t dx)
{
  (void)dx;
  g->puzzle.pushing = 0;
}

bool bmPuzzleBlockAt(const BmGame *g, int32_t x, int32_t y, int32_t *pTop)
{
  (void)g;
  (void)x;
  (void)y;
  (void)pTop;
  return false;
}

void bmPuzzleOverrides(BmGame *g)
{
  uint8_t n = 0;
  for (uint8_t k = 0; k < g->breakCount && n < BM_GAME_MAX_OVERRIDES; k++) g->overrides[n++] = g->breakCells[k];
  g->collision.pOverrides = g->overrides;
  g->collision.overrideCount = n;
  g->collision.pBoxes = g->puzzle.boxes;
  g->collision.boxCount = 0;
}

uint8_t bmPuzzleDraw(BmGame *g, uint8_t firstOam, uint8_t maxOam)
{
  (void)g;
  (void)firstOam;
  (void)maxOam;
  return 0;
}
