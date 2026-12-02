/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */
#pragma once

// Scripted objects (docs/spec/mondskript.md): the objects of a room whose class is defined by
// a script in the pack's module. Each has a position, an animation and the interpreter's state
// (current state, place in the state code, fields). Everything that matters is kept in plain
// arrays so it is part of the game state: save states and link transfers continue scripts in
// the middle of a sleep.
//
// Limits of this version: 8 scripted objects per room, 8 variables per class, 16 values kept
// across rooms and saves (`save` variables). Items are in the inventory (inventory.h).

#include "shared.h"
#include "sprite.h"
#include "state.h"
#include "vm.h"

#define BM_ACTORS_MAX 8
#define BM_ACTORS_STORE 32
#define BM_ACTORS_VERIFIED 256  // modules (the first so many of a pack) whose verified code is remembered (not verified again when opened again)
#define BM_ACTORS_OPEN 16       // script modules open at once: a cache (those in use stay open: objects, attachments, screens); a pack has any number
#define BM_ACTORS_OWNER 0xFF   // `current` while an attachment of the player runs
#define BM_ACTORS_ROOM 0xFE    // `current` while an attachment of the room runs
#define BM_ACTORS_SCREEN 0xFD  // `current` while a screen runs (currentSlot: its place on the stack)

struct BmGame;

#define BM_ACTORS_ATTACH_SLOTS 16   // attachments.h's BM_ATTACH_SLOTS (that header includes this one)
#define BM_ACTORS_SCREEN_SLOTS 4    // screens.h's BM_SCREENS_MAX

// Where a class's module is open (actors.c): valid while `gen` is the cache's and `cls` the class.
typedef struct BmActorsOpenRef
{
  uint16_t cls;
  uint8_t slot;                // in the cache (BmActors.modules)
  uint8_t in;                  // the class's index in it
  uint8_t gen;
} BmActorsOpenRef;

typedef struct BmActors
{
  // Derived: rebuilt when a room is entered. A class is known by its index: its place in the
  // pack's directory of classes (CLSD, pack-format.md; a pack without one has none). The modules in
  // use are open in a cache (actors.c: openClass): opened when a class of theirs is first
  // asked for, given up for another when nothing that runs is of their classes, least
  // recently asked for first.
  bool hasModule;                      // there is at least one class
  uint16_t classCount;                 // in the whole pack
  const BmPack *pPack;                 // the pack they are from
  const uint8_t *pDirectory;           // its classes' directory (CLSD, past its count); NULL: none
  int16_t modbFirst;                   // its first MODB chunk; -1: none
  BmVmModule modules[BM_ACTORS_OPEN];
  int16_t openChunk[BM_ACTORS_OPEN];   // the pack's chunk that module is; -1: none
  uint16_t openFirst[BM_ACTORS_OPEN];  // the index of its first class
  uint32_t openHash[BM_ACTORS_OPEN];   // the chunk's hash (a reload sees what changed)
  uint16_t openUsed[BM_ACTORS_OPEN];   // when it was last asked for (openTick)
  uint16_t openTick;
  uint8_t openGen;                     // changes when what is open changes (an OpenRef from before is looked up again)
  // Where the module of each object's, attachment's and screen's class is open (asked for
  // every step and event: the code runs from the cartridge, where a lookup costs).
  BmActorsOpenRef actorRef[BM_ACTORS_MAX];
  BmActorsOpenRef attachRef[BM_ACTORS_ATTACH_SLOTS];
  BmActorsOpenRef screenRef[BM_ACTORS_SCREEN_SLOTS];
  // The modules verified (a bit each, by their place among the pack's MODB chunks), and which
  // of them the spare time of frames verifies next, ahead of their use (bmActorsVerifySome).
  uint8_t verifiedBits[BM_ACTORS_VERIFIED / 8];   // by the module's place among the pack's
  uint16_t moduleCount;                // the pack's MODB chunks
  uint16_t verifyModule;               // the next of them to verify ahead (moduleCount: all done)
  int16_t probeModule;                 // the one in `probe`, being verified; -1: none
  BmVmModule probe;                    // (its own place: the cache keeps what is in use)
  // A reload of single modules (bmActorsPrepareReload): what each object was before, by
  // hashes of names, since string ids change from pack to pack.
  bool keep;
  uint8_t keepCount;
  uint16_t keepObject[BM_ACTORS_MAX];  // the object's persistent id
  uint32_t keepClass[BM_ACTORS_MAX], keepModule[BM_ACTORS_MAX], keepLayout[BM_ACTORS_MAX], keepState[BM_ACTORS_MAX];
  uint8_t object[BM_ACTORS_MAX];       // index into the game's objects; 0xFF: made at run time
  uint8_t roomCount;                   // the room's objects; those made at run time come after
  // Which of the game's objects an actor has (bmActorsOwnObject), worked out once for the
  // actors there are: ownedEpoch counts the rooms entered, ownedFor is it and the count it was
  // worked out for.
  uint8_t owned[(64 + 7) / 8];
  uint16_t ownedEpoch, ownedFor;
  uint8_t ownedCount;
  int8_t sheet[BM_ACTORS_MAX];         // sprite sheet, or -1
  int32_t homeX[BM_ACTORS_MAX], homeY[BM_ACTORS_MAX];
  uint8_t pendingDoor;                 // object index + 1 of a door to go through after the frame
  uint8_t current;                     // the actor whose script is running
  uint8_t currentSlot;                 // while an attachment runs: its slot

  // State.
  uint32_t moduleHash;                 // the modules the state below belongs to
  uint8_t count;
  uint16_t classIndex[BM_ACTORS_MAX];  // into the class table
  uint8_t state[BM_ACTORS_MAX], wait[BM_ACTORS_MAX];
  uint16_t pc[BM_ACTORS_MAX], timer[BM_ACTORS_MAX];
  int32_t fields[BM_ACTORS_MAX * BM_SCRIPT_MAX_FIELDS];
  int32_t x[BM_ACTORS_MAX], y[BM_ACTORS_MAX];   // fix 24.8, the anchor
  int8_t facing[BM_ACTORS_MAX];
  uint8_t hidden[BM_ACTORS_MAX], touching[BM_ACTORS_MAX];
  uint8_t front[BM_ACTORS_MAX];        // drawn in front of the player (draw_in_front)
  uint8_t anim[BM_ACTORS_MAX], animFinished[BM_ACTORS_MAX];
  uint16_t animStep[BM_ACTORS_MAX], animTimer[BM_ACTORS_MAX];
  int32_t health[BM_ACTORS_MAX];       // struck only while above 0 (hits.h)
  uint8_t team[BM_ACTORS_MAX];         // 0: enemies
  uint8_t invulnerable[BM_ACTORS_MAX]; // frames until it can be struck again
  uint8_t palette[BM_ACTORS_MAX];      // which palette of its sprite (0: its own; set_palette)
  uint8_t weight[BM_ACTORS_MAX];       // the grapple pulls light ones (grapple.h); 1 unless set
  uint8_t angle[BM_ACTORS_MAX];        // a direction (script_api.h): spawn_at_point's point's
  // Its kind (layered-sprites.md §5): the record its room object's property `kind` names (0:
  // none), and the extra layer the record gives it: a sprite drawn in step with the body at a
  // point of the body's frame (-1: none). Derived from the room object, not state; whether the
  // extra layer is hidden (layer_hide(#extra)) is.
  uint32_t kind[BM_ACTORS_MAX];
  int8_t extraSheet[BM_ACTORS_MAX];
  uint16_t extraPoint[BM_ACTORS_MAX];
  uint8_t extraHidden[BM_ACTORS_MAX];
  // Handles (mondskript.md §6): a script holds an object as serial << 8 | (index + 1); the
  // serial of a place changes when another object takes it, it is destroyed, or a room is
  // entered, so an old handle never refers to another object.
  uint16_t serial[BM_ACTORS_MAX];
  // Where an object made at run time was made: its home_x/home_y, kept in the state (a room
  // object's home is its place in the room).
  int32_t spawnHomeX[BM_ACTORS_MAX], spawnHomeY[BM_ACTORS_MAX];
  uint8_t flash[BM_ACTORS_MAX];        // frames it is drawn all white (flash)
  uint8_t affinity[BM_ACTORS_MAX];     // elements it is weak to (bits 0-3) and resists (4-7)
  int32_t knock[BM_ACTORS_MAX];        // fix: pixels per frame it is pushed by the last hit
  uint8_t steady[BM_ACTORS_MAX];       // percent of a push it does not take (set_knockback)
  uint8_t spawned[BM_ACTORS_MAX];      // made at run time (spawn): no room object, gone with the room
  uint8_t gone[BM_ACTORS_MAX];         // destroyed: the place can be taken by the next spawn
  // Moved by the engine (fly, fall; hitboxes.md §5): speed and gravity (fix), frames left to
  // live (0: for ever); who made it (a figure, hits.h; 0xFF the room) and the attachment that did.
  int32_t vx[BM_ACTORS_MAX], vy[BM_ACTORS_MAX], fall[BM_ACTORS_MAX];
  uint16_t life[BM_ACTORS_MAX];
  uint8_t madeBy[BM_ACTORS_MAX], madeBySlot[BM_ACTORS_MAX];
  uint32_t seed;
  // `save` variables, by room, object and field.
  uint8_t storeCount;
  uint32_t storeKey[BM_ACTORS_STORE];
  int32_t storeValue[BM_ACTORS_STORE];
} BmActors;

/// The module of an actor's class and the class's index in it (for tests and tools).
const BmVmModule *bmActorsModule(const BmActors *pActors, uint8_t actor, uint16_t *pClassInModule);

/// Before a pack whose scripts may differ in single classes is put in place (reload mode
/// `module`): notes each object's class, module, variables and state, so that the next
/// bmActorsEnterRoom keeps every object whose module did not change, keeps the variables of
/// one whose class still has the same variables (its state's code starts over), and starts
/// only the others anew.
void bmActorsPrepareReload(struct BmGame *pGame);

/// Called when a room was entered. `fresh`: objects start anew (a room change or a restart);
/// otherwise the state was just loaded and only what is derived is rebuilt - unless the scripts
/// are not the ones the state was made with, then the objects start anew too.
/// Verifies the script code of what runs now (the room's objects, the attachments), so its
/// first use in play costs nothing: while a room loads.
void bmActorsVerifyInUse(struct BmGame *pGame);

/// Verifies a little more of the pack's script code not verified yet (modules are opened
/// lazily, vm.h): functions of `words` code words at most in all (one too long for that waits).
/// False when all is verified.
bool bmActorsVerifySome(struct BmGame *pGame, uint32_t words);
/// The hash of a pack string (an item's or record's key by its name), kept for names asked often.
uint32_t bmActorsNameHash(const struct BmGame *pGame, uint16_t name);

void bmActorsEnterRoom(struct BmGame *pGame, bool fresh);

/// One frame: tick and touch events, state code, animations.
void bmActorsFrame(struct BmGame *pGame);

/// Draws the scripted objects from OAM entry `firstOam`, those in front of the player (`front`,
/// draw_in_front) or the others; returns how many entries it used.
uint8_t bmActorsDraw(struct BmGame *pGame, uint8_t firstOam, uint8_t maxOam, bool front);

/// The box of scripted object `actor` in room pixels: its rectangle, its sprite's body box, or
/// 16x16 above its anchor.
void bmActorsBox(const struct BmGame *pGame, uint8_t actor, int32_t *pX, int32_t *pY, int32_t *pW, int32_t *pH);

/// A new object of the Actor class named `className` (string id) at (x, y) (fix), in a free
/// place (one destroyed, or after the room's objects); its first record<S> variable is set to
/// `record` if that is not 0. It gets spawn(). False if there is no such class or no place.
bool bmActorsSpawn(struct BmGame *pGame, uint16_t className, int32_t x, int32_t y, uint32_t record);

/// The same for the engine, by the class's name: made by the room.
bool bmActorsSpawnNamed(struct BmGame *pGame, const char *pClassName, int32_t x, int32_t y, uint32_t record);

/// The values kept in the save game (`save` variables, broken walls) by key: room << 24 |
/// persistent id << 8 | field (0xFF: the engine's own, a Breakable broken). Get: 0 and
/// *pFound false if there is none. Put: false when all BM_ACTORS_STORE are in use.
int32_t bmActorsStoreGet(const struct BmGame *pGame, uint32_t key, bool *pFound);
bool bmActorsStorePut(struct BmGame *pGame, uint32_t key, int32_t value);

/// Object `actor` is gone: not drawn, not run, its hits end; its place is free.
/// The index in the class table of the scripted class with this name, or -1.
int32_t bmActorsClassNamed(const struct BmGame *pGame, const char *name);

/// Once a frame after the scripts: objects the engine moves (fly, fall) go on, get wall()
/// when their middle enters a solid cell, and those with a lifetime count it down (destroyed,
/// or hidden if they belong to the room, at 0).
void bmActorsMove(struct BmGame *pGame);

/// The object a handle refers to, or -1 (null, gone, or another object there now).
int32_t bmActorsHandleIndex(const struct BmGame *pGame, uint32_t handle);
/// A handle to object `i`.
uint32_t bmActorsHandle(const struct BmGame *pGame, uint8_t i);
/// The middle of object `i`'s hitbox (room pixels): where aiming and markers point.
void bmActorsCentre(const struct BmGame *pGame, uint8_t i, int32_t *pX, int32_t *pY);

void bmActorsDestroy(struct BmGame *pGame, uint8_t actor);

/// Runs an event of scripted object `actor` (hit, struck).
void bmActorsEvent(struct BmGame *pGame, uint8_t actor, BmScriptEvent event, int32_t arg);

/// Whether an object of the room is scripted (then the engine leaves it alone).
bool bmActorsOwnObject(const struct BmGame *pGame, uint16_t objectIndex);

/// Script errors since the start (for tests and the status display).
extern uint32_t bm_script_errors;
/// Processor cycles spent running scripts since the start (bmHalCycles).
extern uint32_t bm_script_cycles;
