/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The music's echo's delay lines of the multiboot images (src/world/echo_line.c): everything
// of one shares 256 KB, and what the engine leaves free is the room for a pack pushed over the
// link. 2560 samples a side (141 ms) instead of 4096: the castle's echo (140 ms) whole; a
// longer one (the boss's, 180 ms) comes back sooner.

#include "shared.h"

#define SAMPLES 2560

int8_t bm_echo_line[2 * SAMPLES] BM_EWRAM_BSS;
const uint16_t bm_echo_line_samples = SAMPLES;
