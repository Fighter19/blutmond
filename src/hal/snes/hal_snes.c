/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The HAL on the SNES. The video functions that speak the GBA's registers are not here: the
// video API has its own implementation for the SNES (video_snes.c).

#include "hal.h"
#include "shared.h"

#include <snes.h>
#include <string.h>

// The engine's heaps. The SNES has 128 KB of RAM in two banks; a heap is at most what one
// bank has left.
static uint8_t s_ewram[0x8000] BM_EWRAM_BSS;
static uint8_t s_iwram[0x1000];

const char *bmHalPlatformName(void)
{
  return "snes";
}

void bmHalGetMemoryRanges(BmHalMemoryRange *pRanges, uint32_t count)
{
  const BmHalMemoryRange ranges[2] = {
    { s_ewram, sizeof(s_ewram) },
    { s_iwram, sizeof(s_iwram) },
  };
  for (uint32_t i = 0; i < count; i++)
  {
    pRanges[i] = i < 2 ? ranges[i] : (BmHalMemoryRange){ NULL, 0 };
  }
}

void bmHalVideoInit(void)
{
  snes_screen_off();
}

// Entries 0-255 are the background colours, 256-511 the sprite colours; the SNES has 128 of
// each (video_snes.c folds the banks).
static uint16_t s_backdrop;

void bmHalPaletteWrite(uint16_t index, uint16_t bgr555)
{
  if (index == 0) s_backdrop = bgr555;
  if (index < 128)
    snes_palette_set((uint8_t)index, bgr555);
  else if (index >= BM_HAL_PALETTE_OBJ_OFFSET && index < BM_HAL_PALETTE_OBJ_OFFSET + 128)
    snes_palette_set((uint8_t)(128 + index - BM_HAL_PALETTE_OBJ_OFFSET), bgr555);
}

uint16_t bmHalPaletteRead(uint16_t index)
{
  return index == 0 ? s_backdrop : 0;   // the only one that is asked for
}

uint32_t bmHalVideoWaitVBlank(void)
{
  // The 16-bit count of the library, carried on.
  static uint32_t s_frames;
  static uint16_t s_last;
  uint16_t now = snes_wait_vblank();
  s_frames += (uint16_t)(now - s_last);
  s_last = now;
  return s_frames;
}

uint16_t bmHalInputKeys(void)
{
  uint16_t pad = snes_pad(0);
  uint16_t keys = 0;
  // The lower button jumps, as A does on the GBA; either of the others next to it is B.
  if (pad & (SNES_PAD_B | SNES_PAD_A)) keys |= BM_KEY_A;
  if (pad & (SNES_PAD_Y | SNES_PAD_X)) keys |= BM_KEY_B;
  if (pad & SNES_PAD_SELECT) keys |= BM_KEY_SELECT;
  if (pad & SNES_PAD_START) keys |= BM_KEY_START;
  if (pad & SNES_PAD_RIGHT) keys |= BM_KEY_RIGHT;
  if (pad & SNES_PAD_LEFT) keys |= BM_KEY_LEFT;
  if (pad & SNES_PAD_UP) keys |= BM_KEY_UP;
  if (pad & SNES_PAD_DOWN) keys |= BM_KEY_DOWN;
  if (pad & SNES_PAD_R) keys |= BM_KEY_R;
  if (pad & SNES_PAD_L) keys |= BM_KEY_L;
  return keys;
}

// No save memory yet: reads give an empty one, writes are lost.
void bmHalSaveRead(uint32_t offset, void *pData, uint32_t size)
{
  (void)offset;
  memset(pData, 0xFF, (size_t)size);
}

void bmHalSaveWrite(uint32_t offset, const void *pData, uint32_t size)
{
  (void)offset;
  (void)pData;
  (void)size;
}

void bmHalLineTableSet(uint32_t slot, uint16_t reg, const uint16_t *pValues)
{
  (void)slot;
  (void)reg;
  (void)pValues;
}

// The line the PPU draws, mapped to the GBA's numbering that the engine expects: the picture
// is lines 32 to 191 of the SNES's (video_snes.c), which become 0 to 159; the lines after it
// and the vertical blank follow, up to 227.
uint16_t bmHalVideoLine(void)
{
  (void)REG_SLHV;                       // latches the counters
  uint16_t line = REG_OPVCT;
  line = (uint16_t)(line | ((REG_OPVCT & 1) << 8));
  (void)REG_STAT78;                     // resets the read order of OPHCT and OPVCT
  // 262 lines; the picture starts at line 32.
  uint16_t gba = (uint16_t)((line + 262 - 32) % 262);
  return (uint16_t)((uint32_t)gba * 228 / 262);
}

uint32_t bmHalCycles(void)
{
  return 0;
}

void bmHalAudioStart(void)
{
}

// Nothing can be debugged this way here.
bool bmHalDebugInit(BmHalDebugHandler handler, void *pContext)
{
  (void)handler;
  (void)pContext;
  return false;
}

void bmHalDebugClearAll(void)
{
}
