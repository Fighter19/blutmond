/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// Copies for the cartridge images, as words by ARM code in IWRAM (not DMA: all four channels
// are taken, by the sound and the line tables). Not in the multiboot images, which keep
// hal_gba.c's smaller copies, a halfword at a time: their size decides how much of a pack sent
// to them fits.
//
// The shadow OAM: about 2 000 cycles a frame for the whole OAM instead of 15 000 (bound by
// reading EWRAM). The line tables: a table set this frame is copied into a buffer of its own
// (one the vertical blank does not show, so it is never torn), 160 values from EWRAM to EWRAM,
// about 1 000 cycles instead of 2 000 to 2 500; the street sets two to three a frame.

#include "hal.h"
#include "hal_gba_regs.h"
#include "ppu.h"
#include "shared.h"

#include <stdint.h>

// Copies `words` words (both addresses on a word), 8 at a time.
__attribute__((naked)) BM_IWRAM_CODE static void copyWords(__attribute__((unused)) volatile void *pTo,
                                                           __attribute__((unused)) const void *pFrom, __attribute__((unused)) uint32_t words)
{
  __asm__ volatile(
    "push {r4-r10}\n"
    "1: subs r2, r2, #8\n"
    "  blt 4f\n"
    "  ldmia r1!, {r3-r10}\n"
    "  stmia r0!, {r3-r10}\n"
    "  b 1b\n"
    "4: adds r2, r2, #8\n"
    "  beq 3f\n"
    "2: ldr r3, [r1], #4\n"
    "  str r3, [r0], #4\n"
    "  subs r2, r2, #1\n"
    "  bne 2b\n"
    "3: pop {r4-r10}\n"
    "  bx lr\n");
}

void bmHalOamWrite(uint32_t first, const uint16_t *pData, uint32_t count)
{
  if (first >= BM_PPU_OAM_SIZE || count > BM_PPU_OAM_SIZE - first)
  {
    return;
  }
  if (((first | count) & 1) == 0 && ((uintptr_t)pData & 3) == 0)
  {
    copyWords(&GBA_OAM[first], pData, count / 2);   // (OAM takes words)
    return;
  }
  for (uint32_t i = 0; i < count; i++)
  {
    GBA_OAM[first + i] = pData[i];
  }
}

// Each slot's two buffers (hal_gba.c's are dropped from the image with its copy). 164 values
// apiece, so that each starts on a word: a table is written one value in when its own start is
// not on a word (effects.c's second table, reflect.c's scroll), so that both sides go word by
// word; 161 are used (the extra one for the last H-blank transfer).
#define LINE_STRIDE (GBA_SCREEN_HEIGHT + 4)
static uint16_t s_lineBuffers[3][2][LINE_STRIDE] BM_EWRAM_BSS __attribute__((aligned(4)));

uint16_t *bmHalGbaLineCopy(uint32_t slot, const uint16_t *pShown, const uint16_t *pValues)
{
  uint16_t *pFirst = s_lineBuffers[slot][0];
  uint16_t *pBuffer = pShown >= pFirst && pShown < pFirst + LINE_STRIDE ? s_lineBuffers[slot][1] : pFirst;
  uint16_t *pTo = pBuffer + (((uintptr_t)pValues >> 1) & 1);
  uint16_t *p = pTo;
  const uint16_t *pFrom = pValues;
  uint32_t n = GBA_SCREEN_HEIGHT;
  if ((uintptr_t)pFrom & 2)
  {
    *p++ = *pFrom++;
    n--;
  }
  copyWords(p, pFrom, n / 2);
  if (n & 1)
  {
    p[n - 1] = pFrom[n - 1];
  }
  pTo[GBA_SCREEN_HEIGHT] = pValues[GBA_SCREEN_HEIGHT - 1];
  return pTo;
}
