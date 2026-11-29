/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The test level on the SNES: the game loop without what the GBA and PC versions have around
// it (live link, snapshots, autoplay).

#include "device.h"
#include "game.h"
#include "hal.h"
#include "pack.h"
#include "physical_device.h"
#include "video.h"

#include <stdio.h>

extern const uint8_t bm_embedded_pack[], bm_embedded_pack_end[];

static BmPack s_pack;
static BmGame s_game BM_EWRAM_BSS;

int main(void)
{
  BmDeviceHandle device;
  if (bmCreateDevice(bmGetPhysicalDevice(), &device) != BM_SUCCESS) return 1;
  uint32_t size = (uint32_t)(uint16_t)(bm_embedded_pack_end - bm_embedded_pack);
  if (bmPackOpen(&s_pack, bm_embedded_pack, size, false) != BM_PACK_OK) return 2;
  if (bmGameStart(&s_game, &s_pack, NULL) != BM_SUCCESS) return 3;
  printf("blutmond: room %s\n", bmGameRoomId(&s_game));

  for (;;)
  {
    uint32_t videoFrame = bmVideoWaitFrame();
    bmGameFrame(&s_game, bmHalInputKeys());
#ifdef BM_SNES_BENCH
    // For measuring: ends the run (in an emulator) after this many frames of the game.
    if (s_game.frame == BM_SNES_BENCH) return 0;
#endif
#ifdef BM_SNES_STATS
    // How many frames of the screen 64 frames of the game take (64: full speed), on the
    // debug console of an emulator.
    static uint32_t s_last;
    if ((s_game.frame & 63) == 0)
    {
      printf("frame %lu: 64 in %lu, x %ld\n", (unsigned long)s_game.frame,
             (unsigned long)(videoFrame - s_last), (long)(s_game.player.x >> 8));
      s_last = videoFrame;
    }
#else
    (void)videoFrame;
#endif
  }
}
