/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The music's echo's delay lines (game.c, bmSoundInitSized): BM_SOUND_ECHO_MAX samples a side,
// the longest echo a song or room may have. On its own, so that a program short of memory
// gives its own, shorter (the multiboot images: src/hal/gba/echo_mb.c): linked before the
// engine's library, its definition takes the place of this one.

#include "shared.h"
#include "sound.h"

int8_t bm_echo_line[2 * BM_SOUND_ECHO_MAX] BM_EWRAM_BSS;
const uint16_t bm_echo_line_samples = BM_SOUND_ECHO_MAX;
