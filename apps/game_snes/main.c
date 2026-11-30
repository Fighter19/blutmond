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

#ifdef BM_SNES_SPIKES
#include <snes.h>
#endif

#include <stdio.h>

extern const uint8_t bm_embedded_pack[];
extern const uint32_t bm_embedded_pack_size;   // (embed_pack.s: a LoROM has the pack in pieces)

static BmPack s_pack;
static BmGame s_game BM_EWRAM_BSS;

int main(void)
{
  BmDeviceHandle device;
  if (bmCreateDevice(bmGetPhysicalDevice(), &device) != BM_SUCCESS) return 1;
  uint32_t size = bm_embedded_pack_size;
  if (bmPackOpen(&s_pack, bm_embedded_pack, size, false) != BM_PACK_OK) return 2;
#ifdef BM_SNES_ROOM
  if (bmGameStart(&s_game, &s_pack, BM_SNES_ROOM) != BM_SUCCESS) return 3;
#else
  if (bmGameStart(&s_game, &s_pack, NULL) != BM_SUCCESS) return 3;
#endif
#ifdef BM_SNES_SAVE_TEST
  // For checking the save memory: a count kept in it, one more every start.
  {
    uint8_t n = 0;
    bmHalSaveRead(0x1F00, &n, 1);
    printf("save test: %u\n", n);
    n++;
    bmHalSaveWrite(0x1F00, &n, 1);
    uint8_t m = 0;
    bmHalSaveRead(0x1F00, &m, 1);
    printf("save test: wrote %u, read %u\n", n, m);
    return 0;
  }
#endif
  // Where the last save point was, as on the GBA.
  bmGameReadSaveGame(&s_game);
  printf("blutmond: room %s\n", bmGameRoomId(&s_game));

  // Behind (the frames since the last vertical blank waited for took more than one each), a
  // game frame is not shown: the next one runs at once and is (bmGame presentSkip). Two frames
  // of the game then cost two of its logic and one of its drawing.
  uint32_t videoFrame = 0, waitedAt = 0;
  uint8_t sinceWait = 1;
  for (;;)
  {
    bool skip = false;
    if (!s_game.presentSkip)
    {
      videoFrame = bmVideoWaitFrame();
#ifndef BM_SNES_NO_SKIP
      skip = videoFrame - waitedAt > sinceWait;
#endif
      waitedAt = videoFrame;
      sinceWait = 0;
    }
    s_game.presentSkip = skip;
    sinceWait++;
#ifdef BM_SNES_STATS
    static uint32_t s_lastVideo;
#endif
    bmGameFrame(&s_game, bmHalInputKeys());
#ifdef BM_SNES_BENCH
    // For measuring: ends the run (in an emulator) after this many frames of the game.
    if (s_game.frame == BM_SNES_BENCH) return 0;
#endif
#ifdef BM_SNES_STATS
    // How many frames of the screen 64 frames of the game take (64: full speed), and the
    // highest and the average load of a frame in lines (160 lines of picture and 68 of blank
    // make 228; past 228 a frame was missed), on the debug console of an emulator.
    static uint32_t s_last, s_lines, s_peak;
    uint32_t lines = (uint32_t)(bmHalVideoLine() + 228 - 160) % 228;
    if (videoFrame - s_lastVideo > 1) lines += 228;   // the frame took longer than one
    s_lastVideo = videoFrame;
    s_lines += lines;
#ifdef BM_SNES_SPIKES
    // The load of each frame from game frame 160 on, in lines: the blanks since this frame's
    // started times 228 plus the line now; printed in one go.
    static uint16_t s_load[48];
    uint16_t blanks = (uint16_t)(snes_frame_count() - (uint16_t)videoFrame);
    if (s_game.frame >= 160 && s_game.frame < 208)
      s_load[s_game.frame - 160] = (uint16_t)(blanks * 228u + (bmHalVideoLine() + 228u - 160u) % 228u);
    if (s_game.frame == 208)
      for (uint8_t k = 0; k < 48; k++) printf("  game frame %u: %u lines\n", (unsigned)(160 + k), (unsigned)s_load[k]);
#endif
    if (lines > s_peak) s_peak = lines;
    if ((s_game.frame & 63) == 0)
    {
      extern uint16_t bm_snes_vblank_overruns, bm_snes_vblank_last, bm_snes_blanks;
      printf("frame %lu: 64 in %lu, load peak %lu average %lu, x %ld, blank work to line %u, over %u, sprite misses %u, screen off %u\n",
             (unsigned long)s_game.frame, (unsigned long)(videoFrame - s_last), (unsigned long)s_peak,
             (unsigned long)(s_lines / 64), (long)(s_game.player.x >> 8), (unsigned)bm_snes_vblank_last,
             (unsigned)bm_snes_vblank_overruns, (unsigned)s_game.spriteMisses, (unsigned)bm_snes_blanks);
      bm_snes_vblank_last = 0;
      s_last = videoFrame;
      s_lines = s_peak = 0;
    }
#else
    (void)videoFrame;
#endif
  }
}
