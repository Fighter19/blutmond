/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The skating minigame (src/world/skate.c) left out of the multiboot images: everything of one
// shares 256 KB, and their packs have no rink (the frozen pond is Mitsuki's, left out with her
// story). Linked before the engine's library, this takes the place of skate.c: no room is a
// rink, the player walks. (Nothing of theirs asks bmSkateStatus.)

#include "game.h"
#include "skate.h"

// (Asked once as a room is entered, grapple.c: no rink.)

bool bmSkateFrame(struct BmGame *pGame, uint16_t keys, uint16_t pressed)
{
  (void)keys;
  (void)pressed;
  pGame->skating = 0;
  return false;
}

uint8_t bmSkateDraw(struct BmGame *pGame, uint8_t firstOam, uint8_t maxOam, bool front)
{
  pGame->skating = 0;
  (void)firstOam;
  (void)maxOam;
  (void)front;
  return 0;
}

bool bmSkateDrawSkater(struct BmGame *pGame, uint8_t firstOam, uint8_t maxOam, uint8_t *pUsed)
{
  (void)pGame;
  (void)firstOam;
  (void)maxOam;
  (void)pUsed;
  return false;
}
