/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */
#pragma once

// The skating minigame (docs/plans/skating.md): a room with a `SkateRink` object is a frozen
// pond seen isometrically (2:1), and the player skates on it instead of walking. The rink is a
// square of floor, `size` floor pixels on a side, shown as a diamond whose top corner is the
// SkateRink's point: floor (u, v) is room pixel (x + u - v, y + (u + v) / 2). The player
// glides with momentum: the D-pad turns the skater toward one of 8 directions (the diagonals
// along the diamond's sides) and pushes on while the skater faces about that way, A kicks off
// (a burst of speed and a little hop), B brakes; turning takes time, and the ice keeps most of
// the speed. The rink's edge, its rocks (`SkateRock`) and the gates' flags bounce the skater
// off. The goal: through the gates (`SkateGate`) in their `order`, against the clock. Before
// the start the player chooses to start (A, a countdown) or to leave (B); at the end the time,
// the best time (kept in the save game) and a medal are shown, and A skates again, B leaves
// (a teleport to the rink's `exit_room` at `exit_x`, `exit_y`). Finishing turns on the story
// flag the rink's `flag` names.
//
// What the minigame holds (where the skater is, the gates passed, the clock) is not part of
// the game state: a loaded state or a room entered again starts at the start. Only the best
// time is kept (in the save game, as a `save` variable is). The cartridge game and the PC have
// it; the multiboot images do not (src/hal/gba/skate_off.c: no room of theirs has a rink).

#include "shared.h"

struct BmGame;

/// The minigame's phases.
typedef enum BmSkatePhase {
  BM_SKATE_OFF = 0,      // not in a rink
  BM_SKATE_READY,        // at the start: A starts, B leaves
  BM_SKATE_COUNTDOWN,    // 3, 2, 1, go
  BM_SKATE_RUN,          // the clock runs
  BM_SKATE_DONE,         // through the last gate: the result
  BM_SKATE_LEAVING,      // teleported out
} BmSkatePhase;

/// What a test (or an overlay) can see of it.
typedef struct BmSkateStatus
{
  uint8_t phase;          // BmSkatePhase
  uint8_t gates, gateCount;   // passed, in all
  uint8_t medal;          // at the end: 1 gold, 2 silver, 3 bronze
  bool newBest;
  uint32_t frames;        // the clock (60 a second)
  uint32_t best;          // the best time in frames, 0 none yet
  int32_t u, v;           // where the skater is on the rink (floor pixels)
  int32_t speed;          // fix (24.8), floor pixels a frame
  uint8_t heading;        // the way the skater faces: 0 along u, 64 along v (256 a turn)
  uint16_t bumps;         // how often the skater bounced off something this run
} BmSkateStatus;

// The engine calls the functions below only while BmGame's `skating` is set: on a rink, or a
// room just entered (bmGrappleEnterRoom sets it: the next call looks whether it is a rink);
// through the grapple's (grapple.c: what else moves the player, what is drawn after them) and
// the snow's (story.c: drawn before them). Where there is no rink they so cost nothing but
// reading that byte: on the GBA, where they run from the cartridge's ROM, even calls that
// return at once cost some hundred cycles a frame, and every line less of spare time is twelve
// words less of the scripts verified in it (actors.h).

/// One frame of the minigame, in place of the player's body step (grapple.c): false if the
/// player is not in a rink. It moves the player, keeps them busy (the lock: no attacks, no commands)
/// and draws its part of the UI layer.
bool bmSkateFrame(struct BmGame *pGame, uint16_t keys, uint16_t pressed);

/// The gates' flags, the marker over the next gate and the ice sprayed by the skates: those in
/// front of the skater (`front`: before the player in OAM) or behind (after the player). Returns
/// the OAM entries used from `firstOam`.
uint8_t bmSkateDraw(struct BmGame *pGame, uint8_t firstOam, uint8_t maxOam, bool front);

/// What the minigame shows now (phase BM_SKATE_OFF outside a rink).
void bmSkateStatus(const struct BmGame *pGame, BmSkateStatus *pStatus);
