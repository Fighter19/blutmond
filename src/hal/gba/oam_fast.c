/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The shadow OAM copied to the hardware as words by ARM code in IWRAM: in place of hal_gba.c's
// copy (a halfword at a time from ROM, about 15 000 cycles a frame for the whole OAM; this one
// about 2 000, bound by reading EWRAM). The cartridge images only: the multiboot images keep the
// smaller one, since their size decides how much of a pack sent to them fits. No DMA: all four
// channels are taken (sound, line tables).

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
