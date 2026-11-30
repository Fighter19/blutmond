/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// Plays the test level with the autopilot (and now and then random buttons) and prints the
// state of the player and the scripted objects every 8 frames. The output is the same on
// every machine if the engine is compiled right and does not depend on the width of int:
// tools/check_snes_trace.sh compares the SNES build with the PC's.
#include "device.h"
#include "game.h"
#include "hal.h"
#include "pack.h"
#include "physical_device.h"
#include "video.h"
#include "autopilot.h"
#include <stdio.h>

#ifdef BM_PLATFORM_SNES
extern const uint8_t bm_embedded_pack[];
extern const uint32_t bm_embedded_pack_size;   // (embed_pack.s: a LoROM has the pack in pieces)
#else
#include <stdlib.h>
#endif

static BmPack s_pack;

// A checksum (FNV-1a) of everything printed, printed last: what a runner that only sees the
// end of the output compares (other emulators: snes-dk's retrorun).
static uint32_t s_sum = 2166136261u;
static void sum(const char *text)
{
  for (; *text; text++) s_sum = (s_sum ^ (uint8_t)*text) * 16777619u;
}
#define OUT(...) do { char line_[96]; snprintf(line_, sizeof line_, __VA_ARGS__); sum(line_); printf("%s", line_); } while (0)
static BmGame s_game BM_EWRAM_BSS;
static BmAutopilot s_pilot;

int main(int argc, char **argv)
{
  const uint8_t *data;
  uint32_t size;
#ifdef BM_PLATFORM_SNES
  (void)argc; (void)argv;
  data = bm_embedded_pack;
  size = bm_embedded_pack_size;
#else
  FILE *f = fopen(argv[1], "rb");
  static uint8_t buf[1 << 21];
  size = (uint32_t)fread(buf, 1, sizeof(buf), f);
  data = buf;
  (void)argc;
#endif
  BmDeviceHandle device;
  if (bmCreateDevice(bmGetPhysicalDevice(), &device) != BM_SUCCESS) return 1;
  if (bmPackOpen(&s_pack, data, size, false) != BM_PACK_OK) return 2;
  if (bmGameStart(&s_game, &s_pack, NULL) != BM_SUCCESS) return 3;
  uint32_t seed = 1;
  uint16_t keys = 0;
  for (uint32_t frame = 0; frame < 4000; frame++)
  {
    // The engine's autopilot plays the level; every 600 frames some random keys for a while.
    keys = bmAutopilotKeys(&s_pilot, &s_game);
    if (frame % 600 >= 560)
    {
      seed = seed * 1664525u + 1013904223u;
      if (frame % 8 == 0) keys = (uint16_t)(seed >> 16);
    }
#ifdef BM_TRACE_SKIP
    // Every other frame not shown (apps/game_snes when behind): the game must play the same.
    s_game.presentSkip = (frame & 1) != 0;
#endif
    bmGameFrame(&s_game, keys);
    if (frame % 8 == 0)
    {
      OUT("%lu p %ld %ld %ld %ld r %lu d %lu", (unsigned long)frame, (long)s_game.player.x,
             (long)s_game.player.y, (long)s_game.player.vx, (long)s_game.player.vy,
             (unsigned long)s_game.roomIndex, (unsigned long)s_game.deaths);
      for (uint8_t k = 0; k < s_game.actors.count; k++)
        OUT(" a %ld %ld %u", (long)s_game.actors.x[k], (long)s_game.actors.y[k],
               (unsigned)s_game.actors.hidden[k]);
      OUT("\n");
    }
  }
  printf("checksum %08lx\n", (unsigned long)s_sum);
  return 0;
}
