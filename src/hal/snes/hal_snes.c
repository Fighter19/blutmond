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
// bank has left. The large one is in the first bank, whose rest is little used (the second
// has the engine's tables).
static uint8_t s_ewram[0x8000];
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
// each. Background banks 8-15 are not there (packs cooked for the SNES use 8). The sprite
// palettes of the banks (bm_snes_obj_palette): the game's banks 0-5 (BM_GAME_BANKS) are
// palettes 7 to 2 (colour maths takes sprites of palettes 4-7 only: the game's first banks
// get them), the hit flash (13) and the built-in figure (14; only drawn without a player
// sprite, game.c loads the flash after it) palette 1, bank 15 (the placeholder, snow, the
// rink) palette 0. The colours go to a copy of the palette memory in RAM, which the
// vertical blank copies (bm_snes_palette_flush): palette memory cannot be written while the
// picture is drawn, and the light changes colours every frame.
const uint8_t bm_snes_obj_palette[16] = { 7, 6, 5, 4, 3, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0 };
uint16_t bm_snes_cgram[256];
uint8_t bm_snes_cgram_first = 255, bm_snes_cgram_last;

void bm_snes_ui_colour(uint8_t c, uint16_t colour);

// Background: bank 0 is the UI's here (rooms start at bank 1, profile snes; video_snes.c puts
// the UI's colours, bank 15, there); banks 1-7 are themselves. -1: nowhere.
static int16_t cgramIndex(uint16_t index)
{
  if (index < 16) return -1;
  if (index < 128) return (int16_t)index;
  if (index >= BM_HAL_PALETTE_OBJ_OFFSET && index < BM_HAL_PALETTE_OBJ_OFFSET + 256)
    return (int16_t)(128 + (bm_snes_obj_palette[(index - BM_HAL_PALETTE_OBJ_OFFSET) >> 4] << 4) + (index & 15));
  return -1;
}

void bm_snes_cgram_set(uint8_t i, uint16_t bgr555)
{
  bm_snes_cgram[i] = bgr555;
  if (i < bm_snes_cgram_first) bm_snes_cgram_first = i;
  if (i > bm_snes_cgram_last) bm_snes_cgram_last = i;
}

void bmHalPaletteWrite(uint16_t index, uint16_t bgr555)
{
  if (index >= 240 && index < 256)
  {
    bm_snes_ui_colour((uint8_t)(index - 240), bgr555);
    return;
  }
  // The backdrop (entry 0), and the room's first colour, which is the backdrop too.
  if (index == 0 || index == 16) bm_snes_cgram_set(0, bgr555);
  int16_t i = cgramIndex(index);
  if (i < 0) return;
  bm_snes_cgram[i] = bgr555;
  if ((uint8_t)i < bm_snes_cgram_first) bm_snes_cgram_first = (uint8_t)i;
  if ((uint8_t)i > bm_snes_cgram_last) bm_snes_cgram_last = (uint8_t)i;
}

void bmHalPaletteWriteBlock(uint16_t index, const uint16_t *pColours, uint16_t count)
{
  // A bank (16 entries) at a time: within one the entries follow each other here too.
  while (count != 0)
  {
    uint16_t n = (uint16_t)(16 - (index & 15));
    if (n > count) n = count;
    int16_t i = cgramIndex(index);
    if (index < 32 || (index >= 240 && index < 256))
    {
      for (uint16_t k = 0; k < n; k++) bmHalPaletteWrite((uint16_t)(index + k), pColours[k]);
    }
    else if (i >= 0)
    {
      uint16_t *to = &bm_snes_cgram[i];
      for (uint16_t k = 0; k < n; k++) to[k] = pColours[k];
      if ((uint8_t)i < bm_snes_cgram_first) bm_snes_cgram_first = (uint8_t)i;
      if ((uint8_t)(i + n - 1) > bm_snes_cgram_last) bm_snes_cgram_last = (uint8_t)(i + n - 1);
    }
    index = (uint16_t)(index + n);
    pColours += n;
    count = (uint16_t)(count - n);
  }
}

uint16_t bmHalPaletteRead(uint16_t index)
{
  if (index == 0) return bm_snes_cgram[0];
  int16_t i = cgramIndex(index);
  return i < 0 ? 0 : bm_snes_cgram[i];
}

// In the vertical blank (or with the screen off): the changed colours to palette memory.
void bm_snes_palette_flush(void)
{
  if (bm_snes_cgram_first > bm_snes_cgram_last) return;
  uint32_t source = (uint32_t)(uintptr_t)&bm_snes_cgram[bm_snes_cgram_first];
  REG_CGADD = bm_snes_cgram_first;
  REG_DMAP(0) = 0x02;   // one register, written twice per colour
  REG_BBAD(0) = 0x22;
  REG_A1T(0) = (uint16_t)source;
  REG_A1B(0) = (uint8_t)(source >> 16);
  REG_DAS(0) = (uint16_t)((bm_snes_cgram_last - bm_snes_cgram_first + 1u) * 2u);
  REG_MDMAEN = 0x01;
  bm_snes_cgram_first = 255;
  bm_snes_cgram_last = 0;
}

BmHalScreen bmHalScreen(void)
{
  // A television: no colour correction by default (it is for a GBA's own screen).
  return BM_HAL_SCREEN_PC;
}

// The 16-bit count of the library, carried on.
static uint32_t s_frames;
static uint16_t s_last;

uint32_t bmHalVideoWaitVBlank(void)
{
  uint16_t now = snes_wait_vblank();
  s_frames += (uint16_t)(now - s_last);
  s_last = now;
  return s_frames;
}

uint32_t bmHalVideoFrameCount(void)
{
  return s_frames + (uint16_t)(snes_frame_count() - s_last);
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

// Save memory: the cartridge's battery-backed RAM, 8 KB at $70:0000 in a LoROM, at $30:6000 in
// a HiROM (the header asks for it: tools/build_snes.sh). Bytes beyond it read as empty and are
// not kept.
#define SAVE_BYTES 0x2000u
#ifdef BM_SNES_LOROM
#  define SAVE_RAM ((volatile uint8_t *)0x700000UL)
#else
#  define SAVE_RAM ((volatile uint8_t *)0x306000UL)
#endif

void bmHalSaveRead(uint32_t offset, void *pData, uint32_t size)
{
  uint8_t *p = pData;
  for (uint32_t i = 0; i < size; i++) p[i] = offset + i < SAVE_BYTES ? SAVE_RAM[offset + i] : 0xFF;
}

void bmHalSaveWrite(uint32_t offset, const void *pData, uint32_t size)
{
  const uint8_t *p = pData;
  for (uint32_t i = 0; i < size && offset + i < SAVE_BYTES; i++) SAVE_RAM[offset + i] = p[i];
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
