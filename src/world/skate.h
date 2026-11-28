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
// off; the gates (`SkateGate`) are passed in their `order`.
//
// This is the engine's part: the skater, the ice, the gates and what is drawn of them. The
// game on it (the start, the countdown, the clock, the result, leaving) is a script, the room's
// attachment (assets/mitsuki/pond/rink.ms), which says what the skater does (skate_mode) and
// asks how many gates were passed (skate_gates).
//
// Where the skater is is not part of the game state: a loaded state or a room entered again
// starts at the start. The cartridge game and the PC have it; the multiboot images do not
// (src/hal/gba/skate_off.c: no room of theirs has a rink).

#include "shared.h"

struct BmGame;

/// What the skater does (skate_mode).
typedef enum BmSkateMode {
  BM_SKATE_START = 0,    // back at the start, standing
  BM_SKATE_ON,           // skating: steered, the gates count
  BM_SKATE_GLIDE,        // gliding out, slowing, not steered
  BM_SKATE_STAND,        // standing where they are
} BmSkateMode;

/// What a test (or an overlay) can see of it.
typedef struct BmSkateStatus
{
  bool on;                // the player is on a rink
  uint8_t mode;           // BmSkateMode
  uint8_t gates, gateCount;   // passed, in all
  int32_t u, v;           // where the skater is on the rink (floor pixels)
  int32_t speed;          // fix (24.8), floor pixels a frame
  uint8_t heading;        // the way the skater faces: 0 along u, 64 along v (256 a turn)
  uint16_t bumps;         // how often the skater bounced off something since the start
} BmSkateStatus;

// The engine calls the functions below only while BmGame's `skating` is set: on a rink, or a
// room just entered (bmGrappleEnterRoom sets it: the next call looks whether it is a rink);
// through the grapple's (grapple.c: what else moves the player, what is drawn after them) and
// the snow's (story.c: drawn before them). Where there is no rink they so cost nothing but
// reading that byte: on the GBA, where they run from the cartridge's ROM, even calls that
// return at once cost some hundred cycles a frame, and every line less of spare time is twelve
// words less of the scripts verified in it (actors.h).

/// One frame of the minigame, in place of the player's body step (grapple.c): false if the
/// player is not in a rink. It moves the player and keeps them busy (the lock: no attacks, no
/// commands).
bool bmSkateFrame(struct BmGame *pGame, uint16_t keys, uint16_t pressed);

/// The gates' flags, the marker over the next gate and the ice sprayed by the skates: those in
/// front of the skater (`front`: before the player in OAM) or behind (after the player). Returns
/// the OAM entries used from `firstOam`.
uint8_t bmSkateDraw(struct BmGame *pGame, uint8_t firstOam, uint8_t maxOam, bool front);

/// The skater in place of the player's figure (game.c, where the player is drawn): the
/// character's skating sprite ("<name>_skate": Mitsuki's, assets/mitsuki/pond/skater.py) by the
/// skater's heading (8 ways, 3 of them mirrored) and what they do (gliding, pushing off, the
/// hop of a kick, braking). False if the player is not on a rink or the character has no such
/// sprite: the figure is drawn as anywhere. `*pUsed`: the OAM entries used from `firstOam`.
bool bmSkateDrawSkater(struct BmGame *pGame, uint8_t firstOam, uint8_t maxOam, uint8_t *pUsed);

/// skate_mode(mode), skate_gates(all) (script_api.h): from story.c, which the multiboot images
/// leave out.
int32_t bmSkateCall(struct BmGame *pGame, uint32_t api, const int32_t *args);

/// What the minigame shows now (`on` false outside a rink).
void bmSkateStatus(const struct BmGame *pGame, BmSkateStatus *pStatus);
