/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */
#include "actors.h"
#include "selftest.h"

#include <stddef.h>
#include <string.h>

#include "attachments.h"
#include "screens.h"
#include "body.h"
#include "data.h"
#include "effects.h"
#include "game.h"
#include "hal.h"
#include "hits.h"
#include "native.h"
#include "text.h"
#include "ui.h"
#include "video.h"

#ifdef BM_PLATFORM_HOST
#  include <stdio.h>
#endif

uint32_t bm_script_errors;
uint32_t bm_script_cycles;

// --- Helpers --------------------------------------------------------------------------------

// --- Script modules: the pack's classes, the modules open -----------------------------------

// The classes' directory (CLSD, pack-format.md): u16 count, u16 0, then for each class u32
// FNV-1a of its name, u8 kind, u8 its index in its module, u16 which MODB chunk (counting
// them). A class's index is its place there; NULL: none (a pack without scripts).
static const uint8_t *findDirectory(const BmPack *pPack, uint16_t *pCount)
{
  int32_t chunk = pPack != NULL ? bmPackFindChunk(pPack, BM_CHUNK_CLSD, 0) : -1;
  uint32_t size = 0;
  const uint8_t *p = chunk >= 0 ? bmPackChunkData(pPack, (uint32_t)chunk, &size) : NULL;
  if (p == NULL || size < 4 || size < 4u + bmRead16(p) * 8u) return NULL;
  *pCount = bmRead16(p);
  return p + 4;
}

// The directory as found when the room was entered (loadModules: looking for a chunk reads
// through the pack's table of chunks, in the cartridge, where that is slow).
static const uint8_t *directory(const BmActors *a, uint16_t *pCount)
{
  *pCount = a->classCount;
  return a->pDirectory;
}

// The `n`-th MODB chunk of the pack, opened into `m` (its hash in `pHash`); its chunk index,
// -1 if it has none such or it does not open.
static int32_t openNth(const BmActors *a, uint16_t n, BmVmModule *m, uint32_t *pHash)
{
  const BmPack *pPack = a->pPack;
  int32_t chunk = a->modbFirst;   // (the pack's MODB chunks follow each other: n looked at)
  for (uint16_t k = 0; k < n && chunk >= 0; k++) chunk = bmPackFindChunk(pPack, BM_CHUNK_MODB, (uint32_t)chunk + 1);
  BmChunkEntry entry;
  const uint8_t *p = chunk >= 0 ? bmPackChunkData(pPack, (uint32_t)chunk, NULL) : NULL;
  if (p == NULL || !bmPackGetChunk(pPack, (uint32_t)chunk, &entry) || entry.compression != BM_PACK_COMPRESSION_NONE ||
      !bmVmModuleOpenLazy(m, p, entry.size, NULL))
    return -1;
  *pHash = entry.hash;
  return chunk;
}

_Static_assert(BM_ACTORS_ATTACH_SLOTS == BM_ATTACH_SLOTS, "actors.h's count of attachment slots");
_Static_assert(BM_ACTORS_SCREEN_SLOTS == BM_SCREENS_MAX, "actors.h's count of screen slots");

// What is open changed: what was remembered of where (BmActorsOpenRef) is looked at again. (Its
// count is one byte: once round, all of it is forgotten, so that none is taken for new.)
static void bumpGen(BmActors *a)
{
  if (++a->openGen == 0)
  {
    a->openGen = 1;
    memset(a->actorRef, 0, sizeof(a->actorRef));
    memset(a->attachRef, 0, sizeof(a->attachRef));
    memset(a->screenRef, 0, sizeof(a->screenRef));
  }
}

// The pack's native code for the scripts (loadNative), NULL: none: a module opened gets its.
static const BmVmNativeImage *s_native;

// Whether the pack's `module`-th module was verified (remembered).
static bool wasVerified(const BmActors *a, uint16_t module)
{
  return module < BM_ACTORS_VERIFIED && (a->verifiedBits[module >> 3] & (1u << (module & 7)));
}

// Remembers that the pack's `module`-th module was verified.
static void noteVerified(BmActors *a, uint16_t module)
{
  if (module < BM_ACTORS_VERIFIED) a->verifiedBits[module >> 3] |= (uint8_t)(1u << (module & 7));
}

// Which of the pack's modules open module `slot` is (the directory says, by its first class).
static uint16_t moduleNumber(const BmActors *a, uint8_t slot)
{
  return bmRead16(a->pDirectory + a->openFirst[slot] * 8u + 6);
}

// Whether open module `slot` has a class something runs now: an object (also the one whose
// script runs, if it is gone), an attachment, a screen.
static bool openInUse(const BmActors *a, uint8_t slot)
{
  const BmGame *g = (const BmGame *)(const void *)((const char *)a - offsetof(BmGame, actors));
  uint16_t lo = a->openFirst[slot], hi = (uint16_t)(lo + a->modules[slot].classCount);
#define IN(c) ((c) >= lo && (c) < hi)
  for (uint8_t i = 0; i < a->count; i++)
    if ((!a->gone[i] || i == a->current) && IN(a->classIndex[i])) return true;
  for (uint8_t s = 0; s < BM_ATTACH_SLOTS; s++)
    if (g->attachments.classKey[s] != 0 && g->attachments.cls[s] >= 0 && IN((uint16_t)g->attachments.cls[s])) return true;
  for (uint8_t s = 0; s < g->screens.count; s++)
    if (g->screens.cls[s] >= 0 && IN((uint16_t)g->screens.cls[s])) return true;
#undef IN
  return false;
}

// The open module class `cls` is in (opened now if need be: in a free place, else in that of
// the one least recently asked for that nothing runs), and the class's index there; -1 if
// there is no such class or no place.
static int8_t openClassSlow(const BmActors *ca, uint16_t cls, uint16_t *pInModule)
{
  BmActors *a = (BmActors *)ca;   // (the cache changes; what it stands for does not)
  if (cls >= a->classCount) return -1;
  a->openTick++;
  for (uint8_t s = 0; s < BM_ACTORS_OPEN; s++)
    if (a->openChunk[s] >= 0 && cls >= a->openFirst[s] && cls < a->openFirst[s] + a->modules[s].classCount)
    {
      a->openUsed[s] = a->openTick;
      if (pInModule != NULL) *pInModule = (uint16_t)(cls - a->openFirst[s]);
      return (int8_t)s;
    }
  // Its module from the directory (left out of the pack, or refused: none).
  uint16_t count;
  const uint8_t *dir = directory(a, &count);
  if (dir == NULL) return -1;
  const uint8_t *e = dir + cls * 8u;
  struct { BmVmModule m; uint32_t hash; uint16_t first; int32_t chunk; } w;
  w.chunk = openNth(a, bmRead16(e + 6), &w.m, &w.hash);
  if (w.chunk < 0 || e[5] >= w.m.classCount) return -1;
  w.first = (uint16_t)(cls - e[5]);
  // A free place, else the least recently asked for, if nothing runs of it (else the next).
  int8_t place = -1;
  for (uint8_t s = 0; s < BM_ACTORS_OPEN && place < 0; s++)
    if (a->openChunk[s] < 0) place = (int8_t)s;
  uint32_t tried = 0;
  while (place < 0 && tried != ((uint32_t)1 << BM_ACTORS_OPEN) - 1)
  {
    int8_t oldest = -1;
    for (uint8_t s = 0; s < BM_ACTORS_OPEN; s++)
      if (!(tried & (1u << s)) &&
          (oldest < 0 || (uint16_t)(a->openTick - a->openUsed[s]) > (uint16_t)(a->openTick - a->openUsed[oldest])))
        oldest = (int8_t)s;
    tried |= 1u << oldest;
    if (!openInUse(a, (uint8_t)oldest)) place = oldest;
  }
  if (place < 0)
  {
    bm_script_errors++;   // more modules run at once than are kept open
    return -1;
  }
  a->modules[place] = w.m;
  a->openChunk[place] = (int16_t)w.chunk;
  a->openFirst[place] = w.first;
  a->openHash[place] = w.hash;
  a->openUsed[place] = a->openTick;
  if (wasVerified(a, bmRead16(e + 6))) a->modules[place].verified = 1;   // (verified before: not again)
  bumpGen(a);   // (what was remembered of where things are open is looked at again)
  // Its native code, if the pack has some for it (a script pushed since has none: interpreted).
  const BmVmNativeModule *pNative = s_native != NULL ? bmVmNativeFind(s_native, w.hash) : NULL;
  if (pNative != NULL && !bmVmModuleSetNative(&a->modules[place], pNative)) bm_script_errors++;
  if (pInModule != NULL) *pInModule = (uint16_t)(cls - w.first);
  return place;
}

static int8_t openClass(const BmActors *a, uint16_t cls, uint16_t *pInModule)
{
  return openClassSlow(a, cls, pInModule);
}

// The module of class `cls` by what `r` remembers of where it is open (looked up, and
// remembered, if that is not so any more); NULL if there is none. Its index there in
// `pInModule`.
static BmVmModule *refLookup(const BmActors *a, BmActorsOpenRef *r, uint16_t cls)
{
  uint16_t in = 0;
  int8_t s = openClass(a, cls, &in);
  if (s < 0) return NULL;
  r->slot = (uint8_t)s;
  r->cls = cls, r->in = (uint8_t)in, r->gen = a->openGen;
  return &((BmActors *)a)->modules[s];
}

static BmVmModule *refModule(const BmActors *a, BmActorsOpenRef *r, uint16_t cls, uint16_t *pInModule)
{
  BmVmModule *m = r->gen == a->openGen && r->cls == cls ? &((BmActors *)a)->modules[r->slot] : refLookup(a, r, cls);
  if (pInModule != NULL) *pInModule = r->in;
  return m;
}

// The module class `cls` is in (open) and its index there; NULL if there is none.
static BmVmModule *classModule(const BmActors *a, uint16_t cls, uint16_t *pInModule)
{
  int8_t s = openClass(a, cls, pInModule);
  return s < 0 ? NULL : &((BmActors *)a)->modules[s];   // (the cache's: its verification goes on in it)
}

// The module an actor's class is in; its instance names the class by its index there.
static inline BmVmModule *moduleOf(const BmActors *a, uint8_t i)
{
  const BmActorsOpenRef *r = &a->actorRef[i];
  if (r->gen == a->openGen && r->cls == a->classIndex[i]) return &((BmActors *)a)->modules[r->slot];   // (asked for often)
  return refLookup(a, &((BmActors *)a)->actorRef[i], a->classIndex[i]);
}

// The index of class `cls` in its module.
static uint16_t inModule(const BmActors *a, uint16_t cls)
{
  uint16_t in = 0;
  classModule(a, cls, &in);
  return in;
}

// The index of an actor's class in its module.
static inline uint16_t inModuleOf(const BmActors *a, uint8_t i)
{
  uint16_t in = 0;
  refModule(a, &((BmActors *)a)->actorRef[i], a->classIndex[i], &in);
  return in;
}

// The hash of the module an actor's class is in (a reload sees whether it changed).
static uint32_t openHashOf(const BmActors *a, uint8_t i)
{
  int8_t s = openClass(a, a->classIndex[i], NULL);
  return s < 0 ? 0 : a->openHash[s];
}

const BmVmModule *bmActorsModule(const BmActors *a, uint8_t i, uint16_t *pClassInModule)
{
  if (i >= a->count || a->classIndex[i] >= a->classCount) return NULL;
  return classModule(a, a->classIndex[i], pClassInModule);
}

// The room object of actor i; one made at run time (spawn) has none and gets a point without
// a name.
static const BmObjectView *objectOf(const BmGame *g, uint8_t i)
{
  static const BmObjectView s_none = { "", "", 0xFFFF, 0, 0, 0, 0, 0, NULL, BM_OBJECT_OTHER, 0xFFFF };
  uint8_t o = g->actors.object[i];
  return o < g->objectCount ? &g->objects[o] : &s_none;
}

// The fields an actor's class has (the rest of its BM_SCRIPT_MAX_FIELDS are not used): what is
// copied in and out of an instance, every frame for every actor.
static uint8_t fieldsOf(const BmActors *a, uint8_t i)
{
  const BmVmModule *m = moduleOf(a, i);
  uint8_t n = m != NULL ? bmVmClassFieldCount(m, a->actorRef[i].in) : BM_SCRIPT_MAX_FIELDS;
  return n < BM_SCRIPT_MAX_FIELDS ? n : BM_SCRIPT_MAX_FIELDS;
}

static void loadInstance(const BmActors *a, uint8_t i, BmVmInstance *inst)
{
  uint8_t n = fieldsOf(a, i);
  inst->classIndex = a->actorRef[i].in;   // (moduleOf asked first: it is up to date)
  inst->state = a->state[i];
  inst->wait = a->wait[i];
  inst->pc = a->pc[i];
  inst->timer = a->timer[i];
  // (Code reads only its class's fields: the verifier, bmVmModuleVerifySome, sees to it.)
  memcpy(inst->fields, &a->fields[i * BM_SCRIPT_MAX_FIELDS], n * sizeof(int32_t));
}

static void storeInstance(BmActors *a, uint8_t i, const BmVmInstance *inst)
{
  a->state[i] = inst->state;
  a->wait[i] = inst->wait;
  a->pc[i] = inst->pc;
  a->timer[i] = inst->timer;
  memcpy(&a->fields[i * BM_SCRIPT_MAX_FIELDS], inst->fields, fieldsOf(a, i) * sizeof(int32_t));
}

static uint32_t hashName(const char *s)
{
  uint32_t h = 2166136261u;
  for (; s != NULL && *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
  return h;
}

static int32_t absolute(int32_t v)
{
  return v < 0 ? -v : v;
}

// Distance without a square root: the longer side plus half the shorter (at most 12% off).
static int32_t distance(int32_t dx, int32_t dy)
{
  dx = absolute(dx);
  dy = absolute(dy);
  return dx > dy ? dx + dy / 2 : dy + dx / 2;
}

static BmAnimState animOf(const BmActors *a, uint8_t i)
{
  return (BmAnimState){ a->anim[i], a->animFinished[i], a->animStep[i], a->animTimer[i] };
}

static void setAnim(BmActors *a, uint8_t i, const BmAnimState *st)
{
  a->anim[i] = st->anim;
  a->animFinished[i] = st->finished;
  a->animStep[i] = st->step;
  a->animTimer[i] = st->timer;
}

// The object's box in room pixels: its rectangle, its sprite's hitbox, or 16x16 on the anchor.
static void boxOf(const BmGame *g, uint8_t i, int32_t *px, int32_t *py, int32_t *pw, int32_t *ph)
{
  const BmActors *a = &g->actors;
  const BmObjectView *o = objectOf(g, i);
  int32_t x = BM_FIX_INT(a->x[i]), y = BM_FIX_INT(a->y[i]);
  if (o->w != 0 && o->h != 0)
  {
    *px = x - o->w / 2;
    *py = y - o->h;
    *pw = o->w;
    *ph = o->h;
  }
  else if (a->sheet[i] >= 0)
  {
    const BmSpriteSheet *s = &g->sheets[a->sheet[i]];
    BmAnimState st = animOf(a, i);
    BmSpriteBox b = bmSpriteSheetHitbox(s, bmAnimFrame(s, &st), a->facing[i] < 0);
    *px = x + b.x;
    *py = y + b.y;
    *pw = b.w;
    *ph = b.h;
  }
  else
  {
    *px = x - 8;
    *py = y - 16;
    *pw = 16;
    *ph = 16;
  }
}

void bmActorsBox(const BmGame *g, uint8_t i, int32_t *px, int32_t *py, int32_t *pw, int32_t *ph)
{
  boxOf(g, i, px, py, pw, ph);
}

static bool touchesPlayer(const BmGame *g, uint8_t i)
{
  int32_t x, y, w, h;
  boxOf(g, i, &x, &y, &w, &h);
  int32_t px = BM_FIX_INT(g->player.x), py = BM_FIX_INT(g->player.y);
  int32_t hw = g->playerParams.halfWidth, ph = g->playerParams.height;
  return px - hw < x + w && x < px + hw && py - ph < y + h && y < py;
}

// The key of a `save` variable of the room's attachment in `slot`: like an object's, with
// 0xFFF0 + the room's slot number in place of the object's id.
static uint32_t roomSlotKey(const BmGame *g, uint8_t slot, uint16_t field)
{
  return ((g->roomIndex & 0xFF) << 24) | ((uint32_t)(0xFFF0u + slot - BM_ATTACH_ROOM_FIRST) << 8) | (field & 0xFF);
}

static uint32_t storeKey(const BmGame *g, uint8_t i, uint16_t field)
{
  return ((g->roomIndex & 0xFF) << 24) | ((uint32_t)objectOf(g, i)->persistentId << 8) | (field & 0xFF);
}

// --- What scripts call ------------------------------------------------------------------------

static int32_t classNamed(const BmGame *g, const char *name);
static void resetMotion(BmActors *a, uint8_t i);
// The angle the next object made starts with (spawn_at_point); 0: as its maker faces.
static uint8_t s_spawnAngle;

// The scripts' drawing on the UI layer (hostCall).
static void uiCall(BmGame *g, uint32_t api, const int32_t *args)
{
  switch (api)
  {
  case BM_SCRIPT_API_ui_frame:
    bmUiFrame(&g->ui, args[0], args[1], args[2], args[3]);
    break;
  case BM_SCRIPT_API_ui_label:
    bmUiLabel(&g->ui, args[0], args[1], bmText(g->pPack, g->language, (uint16_t)args[2]));
    break;
  case BM_SCRIPT_API_ui_number:
    bmUiNumber(&g->ui, args[0], args[1], args[2], (uint8_t)(args[3] < 1 ? 1 : args[3] > 11 ? 11 : args[3]));
    break;
  case BM_SCRIPT_API_ui_text:
    bmUiText(&g->ui, args[0], args[1], args[2], BM_UI_ROWS - args[1], (uint16_t)args[3], NULL, 0);
    break;
  case BM_SCRIPT_API_ui_gauge:
    bmUiGauge(&g->ui, args[0], args[1], args[2], args[3], 100);
    break;
  case BM_SCRIPT_API_ui_clear:
    bmUiClearRect(&g->ui, args[0], args[1], args[2], args[3]);
    break;
  case BM_SCRIPT_API_ui_map:
    bmMapDraw(g, args[0], args[1], args[2], args[3]);
    break;
  default:
    break;
  }
}

// Sheet `s`'s animation named by string `name`, or -1. Scripts play their animations by name,
// many every frame (the same again: nothing happens); names are compared letter by letter, so
// the last ones found are kept, for the pack they were found in.
static int32_t animNamed(const BmGame *g, const BmSpriteSheet *s, uint16_t name)
{
  static struct { const uint8_t *pAnims; uint16_t name; int16_t anim; } s_found[16];
  static const uint8_t *s_pack;
  static uint32_t s_crc;
  if (s_pack != g->pPack->pData || s_crc != g->pPack->header.crc32)
  {
    memset(s_found, 0, sizeof(s_found));
    s_pack = g->pPack->pData;
    s_crc = g->pPack->header.crc32;
  }
  uint8_t k = (uint8_t)((name ^ (uint16_t)(uintptr_t)s->pAnims ^ ((uint16_t)(uintptr_t)s->pAnims >> 4)) & 15);
  if (s_found[k].pAnims == s->pAnims && s->pAnims != NULL && s_found[k].name == name) return s_found[k].anim;
  int32_t anim = bmSpriteSheetAnim(s, g->pPack, bmPackString(g->pPack, name));
  s_found[k].pAnims = s->pAnims;
  s_found[k].name = name;
  s_found[k].anim = (int16_t)anim;
  return anim;
}

// The hash (FNV-1a) of pack string `name`, as hashName: the key of an item or record of that
// name (a flag's with "FLAG" mixed in, story.c). Scripts ask by name every frame (has_item,
// flag): the last names are kept, for the pack.
uint32_t bmActorsNameHash(const BmGame *g, uint16_t name)
{
  static uint16_t s_name[32];
  static uint32_t s_hash[32];
  static const uint8_t *s_pack;
  static uint32_t s_crc;
  if (s_pack != g->pPack->pData || s_crc != g->pPack->header.crc32)
  {
    s_pack = g->pPack->pData;
    s_crc = g->pPack->header.crc32;
    memset(s_name, 0xFF, sizeof(s_name));
  }
  // (A name in one of two places: names whose ids share their low bits do not push each other
  // out every frame.)
  uint8_t k = (uint8_t)((name ^ (name >> 5)) & 31);
  if (name != 0xFFFF && s_name[k] == name) return s_hash[k];
  if (name != 0xFFFF && s_name[k ^ 1] == name) return s_hash[k ^ 1];
  if (s_name[k] != 0xFFFF && s_name[k ^ 1] == 0xFFFF) k ^= 1;
  uint32_t h = hashName(bmPackString(g->pPack, name));
  s_name[k] = name;
  s_hash[k] = h;
  return h;
}

// Whether the button named by pack string `name` is held (held()): Up, Down, Left, Right, Fwd,
// Back (the way the player faces) and the buttons of attachments. The keys of the last names
// asked for are kept (names compared letter by letter).
#define HELD_FWD 0xFFFE
#define HELD_BACK 0xFFFD
static bool held(const BmGame *g, uint16_t name)
{
  static uint16_t s_name[8], s_key[8];
  static const uint8_t *s_pack;
  static uint32_t s_crc;
  if (s_pack != g->pPack->pData || s_crc != g->pPack->header.crc32)
  {
    s_pack = g->pPack->pData;
    s_crc = g->pPack->header.crc32;
    memset(s_name, 0xFF, sizeof(s_name));
  }
  uint8_t k = (uint8_t)(name & 7);
  uint16_t key;
  if (name != 0xFFFF && s_name[k] == name) key = s_key[k];
  else
  {
    const char *n = bmPackString(g->pPack, name);
    key = 0;
    if (n == NULL) return false;
    if (strcmp(n, "Up") == 0) key = BM_KEY_UP;
    else if (strcmp(n, "Down") == 0) key = BM_KEY_DOWN;
    else if (strcmp(n, "Left") == 0) key = BM_KEY_LEFT;
    else if (strcmp(n, "Right") == 0) key = BM_KEY_RIGHT;
    else if (strcmp(n, "Fwd") == 0) key = HELD_FWD;
    else if (strcmp(n, "Back") == 0) key = HELD_BACK;
#define X(button, bit) else if (strcmp(n, #button) == 0) key = bit;
    BM_ATTACH_BUTTONS(X)
#undef X
    s_name[k] = name;
    s_key[k] = key;
  }
  if (key == HELD_FWD) key = g->player.facing < 0 ? BM_KEY_LEFT : BM_KEY_RIGHT;
  else if (key == HELD_BACK) key = g->player.facing < 0 ? BM_KEY_RIGHT : BM_KEY_LEFT;
  return (g->keysPrevious & key) != 0;
}

static bool hostCallMore(void *pContext, BmVmInstance *inst, uint16_t api, const int32_t *args, int32_t *result);

// The calls scripts make most, every frame, answered here; the others by hostCallMore. (A
// small function: its entry and return cost little, where the large one keeps most of the
// compiler's registers.)
static bool hostCall(void *pContext, BmVmInstance *inst, uint16_t api, const int32_t *args, int32_t *result)
{
  BmGame *g = pContext;
  switch (api)
  {
  case BM_SCRIPT_API_flag:
    *result = bmGameStoryFlag(g, (uint16_t)args[0]);
    return false;
  case BM_SCRIPT_API_held:
    *result = held(g, (uint16_t)args[0]);
    return false;
  case BM_SCRIPT_API_has_item:
    *result = bmInventoryCount(&g->inventory, bmActorsNameHash(g, (uint16_t)args[0])) != 0;
    return false;
  case BM_SCRIPT_API_player_x:
    *result = g->player.x;
    return false;
  case BM_SCRIPT_API_player_y:
    *result = g->player.y;
    return false;
  case BM_SCRIPT_API_on_ground:
    *result = g->player.onGround;
    return false;
  case BM_SCRIPT_API_dialogue_done:
    *result = g->dialogue == 0;
    return false;
  default:
    return hostCallMore(pContext, inst, api, args, result);
  }
}

static __attribute__((noinline)) bool hostCallMore(void *pContext, BmVmInstance *inst, uint16_t api, const int32_t *args, int32_t *result)
{
  BmGame *g = pContext;
  BmActors *a = &g->actors;
  uint8_t i = a->current;
  // An attachment (current: BM_ACTORS_OWNER) has no object of its own. The compiler does not
  // let it call these; a module made by hand that does gets nothing done.
  if (i >= BM_ACTORS_MAX)
  {
    switch (api)
    {
#define X(name) case BM_SCRIPT_API_##name:
      BM_SCRIPT_ACTOR_ONLY(X)
#undef X
      return false;
    default:
      break;
    }
  }
  switch (api)
  {
  case BM_SCRIPT_API_sleep:
    inst->wait = BM_VM_SLEEPING;
    inst->timer = (uint16_t)(args[0] < 1 ? 1 : args[0] > 0xFFFF ? 0xFFFF : args[0]);
    return true;
  case BM_SCRIPT_API_finish_anim:
    inst->wait = BM_VM_FINISH_ANIM;
    return true;
  case BM_SCRIPT_API_play_anim:
    if (a->sheet[i] >= 0)
    {
      const BmSpriteSheet *s = &g->sheets[a->sheet[i]];
      int32_t anim = animNamed(g, s, (uint16_t)args[0]);
      if (anim >= 0)
      {
        BmAnimState st = animOf(a, i);
        bmAnimPlay(&st, (uint8_t)anim, false);
        setAnim(a, i, &st);
      }
    }
    break;
  case BM_SCRIPT_API_anim_done:
    *result = a->animFinished[i];
    break;
  case BM_SCRIPT_API_player_x:
    *result = g->player.x;
    break;
  case BM_SCRIPT_API_player_y:
    *result = g->player.y;
    break;
  case BM_SCRIPT_API_player_distance:
    // To the middle of the player.
    *result = distance(BM_FIX_INT(g->player.x - a->x[i]), BM_FIX_INT(g->player.y - a->y[i]) - g->playerParams.height / 2);
    break;
  case BM_SCRIPT_API_move_toward_player:
  case BM_SCRIPT_API_move_toward:
  {
    int32_t tx, ty, speed;
    if (api == BM_SCRIPT_API_move_toward_player)
    {
      tx = g->player.x;
      ty = g->player.y - BM_FIX(g->playerParams.height / 2);
      speed = args[0];
    }
    else
    {
      tx = args[0];
      ty = args[1];
      speed = args[2];
    }
    int32_t dx = tx - a->x[i], dy = ty - a->y[i];
    int32_t d = distance(dx, dy);
    if (speed <= 0) break;
    if (d <= speed)
    {
      a->x[i] = tx;
      a->y[i] = ty;
      *result = 1;
    }
    else
    {
      a->x[i] += (int32_t)(((int64_t)dx * speed) / d);
      a->y[i] += (int32_t)(((int64_t)dy * speed) / d);
      *result = 0;
    }
    break;
  }
  case BM_SCRIPT_API_hurt_player:
    // As a hazard does (pushed the way the player looks), but known as the striker.
    bmGameStrikePlayerWith(g, args[0], g->player.x + g->player.facing, 0, (uint8_t)(i + 1));
    break;
  case BM_SCRIPT_API_enter_door:
    a->pendingDoor = (uint8_t)(a->object[i] + 1);
    break;
  case BM_SCRIPT_API_hide:
    a->hidden[i] = 1;
    break;
  case BM_SCRIPT_API_show:
    a->hidden[i] = 0;
    break;
  case BM_SCRIPT_API_face_player:
    a->facing[i] = g->player.x < a->x[i] ? -1 : 1;
    break;
  case BM_SCRIPT_API_log:
#ifdef BM_PLATFORM_HOST
    printf("script: %s logs %d\n", objectOf(g, i)->className, (int)args[0]);
#endif
    break;
  case BM_SCRIPT_API_random:
    a->seed = a->seed * 1664525u + 1013904223u;
    *result = args[0] > 0 ? (int32_t)((a->seed >> 8) % (uint32_t)args[0]) : 0;
    break;
  case BM_SCRIPT_API_touching_player:
    *result = touchesPlayer(g, i);
    break;
  case BM_SCRIPT_API_give_item:
  case BM_SCRIPT_API_has_item:
  {
    // An item named #Key is the record Key's key: the same hash.
    uint32_t h = bmActorsNameHash(g, (uint16_t)args[0]);
    bool has = bmInventoryCount(&g->inventory, h) != 0;
    if (api == BM_SCRIPT_API_has_item) *result = has;
    else if (!has && bmInventoryGive(&g->inventory, h, 1) > 0)
    {
      bmGameNotice(g, h, (uint16_t)args[0], 1);
      g->pickupSound = 1;   // the pickup sound, next frame (game.c)
    }
    break;
  }
  case BM_SCRIPT_API_add_stat:
    if (i == BM_ACTORS_OWNER)
    {
      // From one of the player's attachments: a bonus while it is attached (it takes it away
      // again in detached()), not a change of the player's own value.
      if (args[0] >= 0 && args[0] < BM_INVENTORY_STATS)
      {
        int32_t v = g->inventory.statBonus[args[0]] + args[1];
        int16_t now = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
        // Kept per slot, to be taken away again when the attachment goes.
        BmAttachments *t = &g->attachments;
        uint8_t *of = &t->statOf[a->currentSlot * BM_ATTACH_STATS];
        int16_t *added = &t->statAdded[a->currentSlot * BM_ATTACH_STATS];
        for (int k = 0; k < BM_ATTACH_STATS && a->currentSlot < BM_ATTACH_SLOTS; k++)
          if (of[k] == args[0] + 1 || of[k] == 0)
          {
            of[k] = (uint8_t)(args[0] + 1);
            added[k] = (int16_t)(added[k] + (now - g->inventory.statBonus[args[0]]));
            break;
          }
        g->inventory.statBonus[args[0]] = now;
      }
      break;
    }
    bmInventoryScriptCall(&g->inventory, api, args, result);
    break;
  case BM_SCRIPT_API_item_count:
  case BM_SCRIPT_API_give:
  case BM_SCRIPT_API_take:
  case BM_SCRIPT_API_stat:
    bmInventoryScriptCall(&g->inventory, api, args, result);
    // An ability obtained or lost: its stats and its script.
    if ((api == BM_SCRIPT_API_give || api == BM_SCRIPT_API_take) && *result > 0) bmGameInventoryChanged(g);
    // What the player obtains is shown at the bottom left.
    if (api == BM_SCRIPT_API_give && *result > 0)
    {
      bmGameNotice(g, (uint32_t)args[0], 0xFFFF, *result);
      g->pickupSound = 1;
    }
    break;
  case BM_SCRIPT_API_attach:
  case BM_SCRIPT_API_attach_for:
  {
    uint16_t lifetime = api == BM_SCRIPT_API_attach_for ? (uint16_t)(args[2] < 1 ? 1 : args[2] > 0xFFFF ? 0xFFFF : args[2]) : 0;
    uint8_t current = a->current, slot = a->currentSlot;
    *result = args[0] >= 0 && args[0] < BM_ATTACH_PLAYER_SLOTS && bmAttachmentsAttach(g, (uint8_t)args[0], (uint16_t)args[1], lifetime);
    a->current = current;
    a->currentSlot = slot;
    break;
  }
  case BM_SCRIPT_API_detach:
  case BM_SCRIPT_API_room_detach:
  {
    int32_t first = api == BM_SCRIPT_API_detach ? 0 : BM_ATTACH_ROOM_FIRST;
    int32_t count = api == BM_SCRIPT_API_detach ? BM_ATTACH_PLAYER_SLOTS : BM_ATTACH_ROOM_SLOTS;
    if (args[0] >= 0 && args[0] < count)
    {
      uint8_t current = a->current, slot = a->currentSlot;
      bmAttachmentsDetach(g, (uint8_t)(first + args[0]));
      a->current = current;
      a->currentSlot = slot;
    }
    break;
  }
  case BM_SCRIPT_API_room_attach:
  {
    uint8_t current = a->current, slot = a->currentSlot;
    *result = args[0] >= 0 && args[0] < BM_ATTACH_ROOM_SLOTS && bmAttachmentsAttach(g, (uint8_t)(BM_ATTACH_ROOM_FIRST + args[0]), (uint16_t)args[1], 0);
    a->current = current;
    a->currentSlot = slot;
    break;
  }
  case BM_SCRIPT_API_arm:
  case BM_SCRIPT_API_disarm:
  case BM_SCRIPT_API_hit_box:
  {
    // The figure: the object itself, or for the player's attachments the player. The room has
    // no figure to hit from.
    if (i == BM_ACTORS_ROOM) break;
    uint8_t source = i < BM_ACTORS_MAX ? (uint8_t)(1 + i) : BM_HITS_PLAYER;
    uint8_t slot = i < BM_ACTORS_MAX ? BM_HITS_NO_SLOT : a->currentSlot;
    if (api == BM_SCRIPT_API_arm) bmHitsArm(g, source, slot, (uint16_t)args[0], args[1], (uint8_t)args[2], 0, 0);
    else if (api == BM_SCRIPT_API_disarm) bmHitsDisarm(g, source, (uint16_t)args[0]);
    else bmHitsArm(g, source, slot, 0xFFFF, args[2], (uint8_t)(args[3] > 0 && args[3] < BM_GAME_ELEMENTS ? args[3] : 0), args[0], args[1]);
    break;
  }
  case BM_SCRIPT_API_equip:
  {
    uint8_t current = a->current, slot = a->currentSlot;
    *result = args[0] >= 0 && args[0] < BM_INVENTORY_EQUIP && bmAttachmentsEquip(g, (uint8_t)args[0], (uint32_t)args[1]);
    a->current = current;
    a->currentSlot = slot;
    break;
  }
  case BM_SCRIPT_API_owner_lock:
  case BM_SCRIPT_API_owner_play_anim:
  case BM_SCRIPT_API_owner_busy:
    // Only attachments act on their owner: the player's, and the room's (a bench to sit on).
    if (i != BM_ACTORS_OWNER && i != BM_ACTORS_ROOM) break;
    if (api == BM_SCRIPT_API_owner_busy) *result = g->lockTimer != 0;
    else if (api == BM_SCRIPT_API_owner_lock)
    {
      g->lockTimer = (uint16_t)(args[0] < 0 ? 0 : args[0] > 0xFFFF ? 0xFFFF : args[0]);
      // The room's: a scene (game.h: sceneLock); the player's own: a swing.
      g->sceneLock = i == BM_ACTORS_ROOM;
      // An attack: no walking, the speed fades; steering in the air (lock_move changes it).
      g->lockGround = BM_LOCK_SLIDE;
      g->lockAir = BM_LOCK_STEER;
    }
    else bmGamePlayPlayerAnim(g, (uint16_t)args[0]);
    break;
  case BM_SCRIPT_API_ui_frame:
  case BM_SCRIPT_API_ui_label:
  case BM_SCRIPT_API_ui_number:
  case BM_SCRIPT_API_ui_text:
  case BM_SCRIPT_API_ui_gauge:
  case BM_SCRIPT_API_ui_clear:
  case BM_SCRIPT_API_ui_map:
    // A screen that opened another in this run draws no more (screens.h, runTop).
    if (i == BM_ACTORS_SCREEN && g->screens.count > g->screens.runTop) break;
    uiCall(g, api, args);
    break;
  case BM_SCRIPT_API_self_test:
    // The engine's self test (selftest.h), its lines on the UI layer from (col, row).
    if (i == BM_ACTORS_SCREEN && g->screens.count > g->screens.runTop) break;
    *result = bmSelfTest(&g->ui, args[0], args[1]);
    break;
  case BM_SCRIPT_API_ui_cleared:
    *result = g->hudDirty;
    break;
  case BM_SCRIPT_API_hit_option:
  case BM_SCRIPT_API_hit_knock:
  {
    // For the figure calling: the object, or the player for its attachments.
    if (i == BM_ACTORS_ROOM) break;
    uint8_t f = i < BM_ACTORS_MAX ? (uint8_t)(1 + i) : BM_HITS_PLAYER;
    if (api == BM_SCRIPT_API_hit_option) bmHitsOption(g, f, bmPackString(g->pPack, (uint16_t)args[0]), args[1]);
    else bmHitsKnock(g, f, args[0], args[1]);
    break;
  }
  case BM_SCRIPT_API_fly:
    a->vx[i] = args[0];
    a->vy[i] = args[1];
    break;
  case BM_SCRIPT_API_fall:
    a->fall[i] = args[0];
    break;
  case BM_SCRIPT_API_lifetime:
    a->life[i] = (uint16_t)(args[0] < 0 ? 0 : args[0] > 0xFFFF ? 0xFFFF : args[0]);
    break;
  case BM_SCRIPT_API_alive:
  {
    const char *name = bmPackString(g->pPack, (uint16_t)args[0]);
    int32_t cls = name != NULL ? classNamed(g, name) : -1;
    int32_t n = 0;
    for (uint8_t k = 0; cls >= 0 && k < a->count; k++) n += !a->gone[k] && a->classIndex[k] == (uint16_t)cls;
    *result = n;
    break;
  }
  case BM_SCRIPT_API_set_damage:
    g->filterAmount = args[0];
    break;
  case BM_SCRIPT_API_damage_is:
    *result = g->filterElement == (uint8_t)args[0];
    break;
  case BM_SCRIPT_API_owner_velocity:
    // Only attachments move their owner: the player's, and the room's (a scene walking her).
    if (i != BM_ACTORS_OWNER && i != BM_ACTORS_ROOM) break;
    g->player.vx = args[0];
    g->player.vy = args[1];
    break;
  case BM_SCRIPT_API_map_percent:
    *result = bmMapPercent(g);
    break;
  case BM_SCRIPT_API_map_reveal:
    *result = bmMapReveal(g, (uint16_t)args[0]);
    break;
  case BM_SCRIPT_API_ui_show:
    bmUiShow(&g->ui, args[0] != 0);
    break;
  case BM_SCRIPT_API_open_screen:
  {
    uint8_t current = a->current, slot = a->currentSlot;
    *result = bmScreensOpen(g, (uint16_t)args[0]);
    a->current = current;
    a->currentSlot = slot;
    break;
  }
  case BM_SCRIPT_API_close_screen:
  {
    uint8_t current = a->current, slot = a->currentSlot;
    bmScreensClose(g);
    a->current = current;
    a->currentSlot = slot;
    break;
  }
  case BM_SCRIPT_API_language:
    *result = g->language;
    break;
  case BM_SCRIPT_API_set_language:
    if (args[0] >= 0 && args[0] < bmTextLanguageCount(g->pPack) && args[0] != g->language)
    {
      uint8_t current = a->current, slot = a->currentSlot;
      bmGameSetLanguage(g, (uint8_t)args[0]);
      bmScreensRedraw(g);   // every open screen in the new language
      a->current = current;
      a->currentSlot = slot;
    }
    break;
  case BM_SCRIPT_API_color_correction:
    *result = bmGameColorCorrection(g);
    break;
  case BM_SCRIPT_API_set_color_correction:
    bmGameSetColorCorrection(g, args[0] != 0);
    break;
  case BM_SCRIPT_API_has_color_correction:
    *result = g->colorCorrectable;
    break;
  case BM_SCRIPT_API_character:
  case BM_SCRIPT_API_set_character:
  case BM_SCRIPT_API_has_character:
  case BM_SCRIPT_API_character_count:
    *result = bmGameCharacterCall(g, api, args[0]);
    break;
  case BM_SCRIPT_API_save_game:
    // As a save point does, from where the player stands.
    g->savedRoom = g->roomIndex;
    g->savedX = BM_FIX_INT(g->player.x);
    g->savedY = BM_FIX_INT(g->player.y);
    bmGameWriteSaveGame(g);
    break;
  case BM_SCRIPT_API_language_count:
    *result = bmTextLanguageCount(g->pPack);
    break;
  case BM_SCRIPT_API_language_name:
    *result = args[0] >= 0 && args[0] < 256 ? bmTextLanguageName(g->pPack, (uint8_t)args[0]) : 0xFFFF;
    break;
  case BM_SCRIPT_API_equipped:
    *result = args[0] >= 0 && args[0] < BM_INVENTORY_EQUIP ? (int32_t)g->inventory.equipped[args[0]] : 0;
    break;
  case BM_SCRIPT_API_record_text:
  case BM_SCRIPT_API_record_int:
  {
    // A field by name in the record's own table, whatever structure that is.
    BmDataTable table;
    const uint8_t *record;
    *result = api == BM_SCRIPT_API_record_text ? 0xFFFF : 0;
    if (!bmDataFindRecord(g->pPack, (uint32_t)args[0], &table, &record)) break;
    for (uint16_t f = 0; f < table.fieldCount; f++)
    {
      BmDataField field = bmDataTableField(&table, f);
      if (field.name != (uint16_t)args[1]) continue;
      *result = bmDataRead(&table, record, field.offset, (BmDataType)field.type);
      break;
    }
    break;
  }
  case BM_SCRIPT_API_heal:
  {
    int32_t health = g->health + (args[0] > 0 ? args[0] : 0), max = bmGameMaxHealth(g);
    g->health = (int16_t)(health > max ? max : health);
    break;
  }
  case BM_SCRIPT_API_max_health:
    *result = bmGameMaxHealth(g);
    break;
  case BM_SCRIPT_API_player_health:
    *result = g->health;
    break;
  case BM_SCRIPT_API_add_resist:
    if (args[0] > 0 && args[0] < BM_GAME_ELEMENTS)
    {
      int32_t n = g->resists[args[0]] + args[1];
      g->resists[args[0]] = (uint8_t)(n < 0 ? 0 : n > 255 ? 255 : n);
    }
    break;
  case BM_SCRIPT_API_set_knockback:
    a->steady[i] = (uint8_t)(100 - (args[0] < 0 ? 0 : args[0] > 100 ? 100 : args[0]));
    break;
  case BM_SCRIPT_API_set_affinity:
    a->affinity[i] = (uint8_t)((args[0] > 0 && args[0] < 4 ? 1u << args[0] : 0) | (args[1] > 0 && args[1] < 4 ? 16u << args[1] : 0));
    break;
  case BM_SCRIPT_API_strike_back:
  {
    uint8_t current = a->current, slot = a->currentSlot;
    *result = g->striker != 0xFF && g->striker != 0 && bmHitsStrikeObject(g, (uint8_t)(g->striker - 1), args[0], 0, g->player.x);
    a->current = current;
    a->currentSlot = slot;
    break;
  }
  case BM_SCRIPT_API_add_speed:
  {
    int32_t n = g->speedPercent + args[0];
    g->speedPercent = (int16_t)(n < -90 ? -90 : n > 300 ? 300 : n);
    break;
  }
  case BM_SCRIPT_API_mana:
    *result = g->mana;
    break;
  case BM_SCRIPT_API_max_mana:
    *result = bmGameMaxMana(g);
    break;
  case BM_SCRIPT_API_restore_mana:
  {
    int32_t mana = g->mana + (args[0] > 0 ? args[0] : 0), max = bmGameMaxMana(g);
    g->mana = (int16_t)(mana > max ? max : mana);
    break;
  }
  case BM_SCRIPT_API_spend_mana:
    *result = args[0] >= 0 && g->mana >= args[0];
    if (*result) g->mana = (int16_t)(g->mana - args[0]);
    break;
  case BM_SCRIPT_API_use_item:
    *result = bmAttachmentsUse(g, (uint32_t)args[0]);
    break;
  case BM_SCRIPT_API_return_to_save:
    bmGameReturnToSave(g);
    break;
  case BM_SCRIPT_API_lock_move:
    if (i != BM_ACTORS_OWNER && i != BM_ACTORS_ROOM) break;
    g->lockGround = (uint8_t)(args[0] >= 0 && args[0] <= BM_LOCK_WALK ? args[0] : BM_LOCK_SLIDE);
    g->lockAir = (uint8_t)(args[1] >= 0 && args[1] <= BM_LOCK_DRIFT ? args[1] : BM_LOCK_STEER);
    break;
  case BM_SCRIPT_API_aim:
  {
    if (i == BM_ACTORS_ROOM) break;
    int32_t aim = bmHitAimNamed(bmPackString(g->pPack, (uint16_t)args[0]));
    if (aim >= 0) bmHitsAim(g, i < BM_ACTORS_MAX ? (uint8_t)(1 + i) : BM_HITS_PLAYER, (uint8_t)aim);
    break;
  }
  case BM_SCRIPT_API_held:
    *result = held(g, (uint16_t)args[0]);
    break;
  case BM_SCRIPT_API_on_ground:
    *result = g->player.onGround;
    break;
  case BM_SCRIPT_API_bounce:
    // Up the way the player's gravity is (down when it is flipped).
    g->player.vy = g->player.flipped ? args[0] : -args[0];
    g->player.onGround = false;
    break;
  case BM_SCRIPT_API_flip_gravity:
    g->player.flipped = !g->player.flipped;
    g->player.vy = 0;
    g->player.onGround = false;
    g->player.coyote = 0;
    *result = g->player.flipped;
    break;
  case BM_SCRIPT_API_quick_slot:
    *result = args[0] >= 0 && args[0] < BM_INVENTORY_QUICK ? (int32_t)g->inventory.quick[args[0]] : 0;
    break;
  case BM_SCRIPT_API_set_quick_slot:
    if (args[0] >= 0 && args[0] < BM_INVENTORY_QUICK) g->inventory.quick[args[0]] = (uint32_t)args[1];
    break;
  case BM_SCRIPT_API_say:
    bmGameSay(g, (uint16_t)args[0], (uint16_t)args[1]);
    break;
  case BM_SCRIPT_API_teleport:
  {
    const char *id = bmPackString(g->pPack, (uint16_t)args[0]);
    int32_t index = id != NULL && strcmp(id, "here") == 0 ? (int32_t)g->roomIndex : bmGameFindRoom(g->pPack, id);
    *result = index >= 0 && bmEffectsTeleport(g, (uint32_t)index, args[1], args[2]);
    break;
  }
  case BM_SCRIPT_API_screen_effect:
  {
    int32_t kind = bmEffectNamed(bmPackString(g->pPack, (uint16_t)args[0]));
    bmEffectsSet(g, kind > 0 ? (BmEffect)kind : BM_EFFECT_NONE, args[1], args[2]);
    break;
  }
  case BM_SCRIPT_API_fade_music:
  {
    int32_t percent = args[0] < 0 ? 0 : args[0] > 100 ? 100 : args[0];
    bmSoundFadeMusic(&g->sound, (uint16_t)(percent * 256 / 100), (uint16_t)(args[1] < 0 ? 0 : args[1] > 0xFFFF ? 0xFFFF : args[1]), percent == 0);
    break;
  }
  case BM_SCRIPT_API_music_intensity:
    bmSoundSetIntensity(&g->sound, (uint8_t)(args[0] < 0 ? 0 : args[0] > 15 ? 15 : args[0]));
    break;
  case BM_SCRIPT_API_say_line:
    bmGameSayLine(g, (uint32_t)args[0]);
    break;
  case BM_SCRIPT_API_say_as:
  {
    int32_t name = 0xFFFF, portrait = 0xFFFF;
    uint32_t speaker = bmGameCharacterSpeaker(g, (uint32_t)args[0]);   // the character playing's own
    bmGameRecordField(g, speaker, "name", &name);
    bmGameRecordField(g, speaker, "portrait", &portrait);
    int32_t voice = 0xFFFF;
    bmGameRecordField(g, speaker, "voice", &voice);
    bmGameSpeak(g, (uint16_t)name, (uint16_t)args[1], (uint16_t)portrait, (uint16_t)voice);
    break;
  }
  case BM_SCRIPT_API_dialogue_done:
    *result = g->dialogue == 0;
    break;
  case BM_SCRIPT_API_player_lock:
    g->lockTimer = (uint16_t)(args[0] < 0 ? 0 : args[0] > 0xFFFF ? 0xFFFF : args[0]);
    g->sceneLock = true;
    // A scene: the player comes to a stand, no steering.
    g->lockGround = BM_LOCK_SLIDE;
    g->lockAir = BM_LOCK_DRIFT;
    break;
  case BM_SCRIPT_API_spawn:
  case BM_SCRIPT_API_spawn_with:
  {
    uint8_t current = a->current, slot = a->currentSlot;
    if (api == BM_SCRIPT_API_spawn) *result = bmActorsSpawn(g, (uint16_t)args[0], args[1], args[2], 0);
    else *result = bmActorsSpawn(g, (uint16_t)args[0], a->x[i], a->y[i], (uint32_t)args[1]);
    a->current = current;
    a->currentSlot = slot;
    break;
  }
  case BM_SCRIPT_API_destroy:
    bmActorsDestroy(g, i);
    break;
  case BM_SCRIPT_API_floor_y:
  {
    int32_t floor = bmCollisionFloor(&g->collision, BM_FIX_INT(a->x[i]), BM_FIX_INT(a->y[i]) - 1, g->room.heightPx, true);
    *result = BM_FIX(floor == INT32_MAX ? g->room.heightPx : floor);
    break;
  }
  case BM_SCRIPT_API_impulse:
    g->player.vx += args[0];
    g->player.vy += args[1];
    break;
  case BM_SCRIPT_API_abs:
    *result = absolute(args[0]);
    break;
  case BM_SCRIPT_API_sin:
    *result = bmAngleSin((uint8_t)args[0]);
    break;
  case BM_SCRIPT_API_cos:
    *result = bmAngleCos((uint8_t)args[0]);
    break;
  case BM_SCRIPT_API_angle_to_point:
  {
    int32_t fx = i < BM_ACTORS_MAX ? a->x[i] : g->player.x, fy = i < BM_ACTORS_MAX ? a->y[i] : g->player.y;
    *result = bmAngleOf(BM_FIX_INT(args[0] - fx), BM_FIX_INT(args[1] - fy));
    break;
  }
  case BM_SCRIPT_API_fly_angle:
    a->vx[i] = (int32_t)(((int64_t)args[1] * bmAngleCos((uint8_t)args[0])) >> 8);
    a->vy[i] = (int32_t)(((int64_t)args[1] * bmAngleSin((uint8_t)args[0])) >> 8);
    break;
  case BM_SCRIPT_API_layer_aim:
  case BM_SCRIPT_API_layer_turn:
  case BM_SCRIPT_API_layer_angle:
  case BM_SCRIPT_API_layer_play:
  case BM_SCRIPT_API_layer_show:
  case BM_SCRIPT_API_layer_hide:
  case BM_SCRIPT_API_layer_palette:
  case BM_SCRIPT_API_layer_point_x:
  case BM_SCRIPT_API_layer_point_y:
  case BM_SCRIPT_API_layer_point_angle:
    // The player's figure, from its attachments; an object's extra layer (#extra) from it.
    if (i == BM_ACTORS_OWNER) *result = bmGameLayerCall(g, api, args);
    else if (i < BM_ACTORS_MAX && (api == BM_SCRIPT_API_layer_hide || api == BM_SCRIPT_API_layer_show))
    {
      const char *layer = bmPackString(g->pPack, (uint16_t)args[0]);
      if (layer != NULL && strcmp(layer, "extra") == 0) a->extraHidden[i] = api == BM_SCRIPT_API_layer_hide;
    }
    break;
  case BM_SCRIPT_API_spawn_at_point:
  {
    if (i != BM_ACTORS_OWNER) break;
    int32_t x, y;
    uint8_t angle;
    bmGamePlayerPoint(g, bmGamePlayerLayer(g, (uint16_t)args[1]), (uint16_t)args[2], &x, &y, &angle);
    uint8_t current = a->current, slot = a->currentSlot;
    s_spawnAngle = angle;
    *result = bmActorsSpawn(g, (uint16_t)args[0], x, y, 0);
    s_spawnAngle = 0;
    a->current = current;
    a->currentSlot = slot;
    break;
  }
  case BM_SCRIPT_API_handle_valid:
    *result = bmActorsHandleIndex(g, (uint32_t)args[0]) >= 0;
    break;
  case BM_SCRIPT_API_self:
    *result = i < BM_ACTORS_MAX ? (int32_t)bmActorsHandle(g, i) : 0;
    break;
  case BM_SCRIPT_API_nearest_enemy:
  case BM_SCRIPT_API_distance_to:
  case BM_SCRIPT_API_angle_to:
  case BM_SCRIPT_API_owner_face:
  {
    // From the figure calling: an object, or the player (its attachments, the room's).
    int32_t fx, fy, facing = i < BM_ACTORS_MAX ? a->facing[i] : g->player.facing;
    uint8_t team = i < BM_ACTORS_MAX ? a->team[i] : BM_HITS_PLAYER_TEAM;
    if (i < BM_ACTORS_MAX) bmActorsCentre(g, i, &fx, &fy);
    else
    {
      fx = BM_FIX_INT(g->player.x);
      fy = BM_FIX_INT(g->player.y) - (g->player.flipped ? -1 : 1) * g->playerParams.height / 2;
    }
    if (api == BM_SCRIPT_API_nearest_enemy)
    {
      // The nearest object of another team that can be struck (health above 0), within
      // `range` (dist), and in front if #InFront.
      const char *how = bmPackString(g->pPack, (uint16_t)args[1]);
      bool inFront = how != NULL && strcmp(how, "InFront") == 0;
      int32_t best = -1, bestDistance = args[0] + 1;
      for (uint8_t k = 0; k < a->count; k++)
      {
        if (k == i || a->gone[k] || a->hidden[k] || a->team[k] == team || a->health[k] <= 0) continue;
        int32_t cx, cy;
        bmActorsCentre(g, k, &cx, &cy);
        if (inFront && (cx - fx) * facing < 0) continue;
        int32_t d = distance(cx - fx, cy - fy);
        if (d < bestDistance) best = k, bestDistance = d;
      }
      *result = best >= 0 ? (int32_t)bmActorsHandle(g, (uint8_t)best) : 0;
      break;
    }
    int32_t t = bmActorsHandleIndex(g, (uint32_t)args[0]);
    if (t < 0) break;
    int32_t tx, ty;
    bmActorsCentre(g, (uint8_t)t, &tx, &ty);
    if (api == BM_SCRIPT_API_distance_to) *result = distance(tx - fx, ty - fy);
    else if (api == BM_SCRIPT_API_angle_to) *result = bmAngleOf(tx - fx, ty - fy);
    else if (i == BM_ACTORS_OWNER && tx != fx) g->player.facing = (int8_t)(tx < fx ? -1 : 1);
    break;
  }
  case BM_SCRIPT_API_flag:
  case BM_SCRIPT_API_set_flag:
  case BM_SCRIPT_API_owner_turn:
  case BM_SCRIPT_API_set_light:
  case BM_SCRIPT_API_set_glow:
  case BM_SCRIPT_API_draw_in_front:
  case BM_SCRIPT_API_set_snow:
  case BM_SCRIPT_API_set_scale:
  case BM_SCRIPT_API_set_beam:
  case BM_SCRIPT_API_set_solid:
  case BM_SCRIPT_API_skate_mode:
  case BM_SCRIPT_API_skate_gates:
  case BM_SCRIPT_API_load_state:
  case BM_SCRIPT_API_debug_states:
    *result = bmGameStoryCall(g, i, api, args);
    break;
  case BM_SCRIPT_API_layer_track:
    if (i == BM_ACTORS_OWNER) *result = bmGameLayerCall(g, api, args);
    break;
  case BM_SCRIPT_API_marker_show:
    g->markerTarget = bmActorsHandleIndex(g, (uint32_t)args[0]) >= 0 ? (uint32_t)args[0] : 0;
    g->markerSprite = (uint16_t)args[1];
    break;
  case BM_SCRIPT_API_marker_hide:
    g->markerTarget = 0;
    break;
  case BM_SCRIPT_API_set_palette:
  {
    // A palette of its sprite by name; one it does not have: its own.
    int32_t palette = a->sheet[i] >= 0 ? bmSpriteSheetPalette(&g->sheets[a->sheet[i]], g->pPack, bmPackString(g->pPack, (uint16_t)args[0])) : -1;
    a->palette[i] = (uint8_t)(palette < 0 ? 0 : palette);
    break;
  }
  case BM_SCRIPT_API_flash:
    a->flash[i] = (uint8_t)(args[0] < 0 ? 0 : args[0] > 255 ? 255 : args[0]);
    break;
  case BM_SCRIPT_API_effect:
    bmGameEffect(g, (uint16_t)args[0], BM_FIX_INT(a->x[i]), BM_FIX_INT(a->y[i]));
    break;
  case BM_SCRIPT_API_play_sound:
    bmSoundPlayEffect(&g->sound, bmPackString(g->pPack, (uint16_t)args[0]));
    break;
  case BM_SCRIPT_API_play_music:
    bmSoundPlayMusic(&g->sound, bmPackString(g->pPack, (uint16_t)args[0]));
    break;
  default:
    bmDataScriptCall(g->pPack, api, args, result);   // record_get, record_count, record_at
    break;
  }
  return false;
}

static int32_t hostGetVar(void *pContext, BmVmInstance *inst, uint16_t var)
{
  (void)inst;
  BmGame *g = pContext;
  BmActors *a = &g->actors;
  uint8_t i = a->current;
  if (i == BM_ACTORS_ROOM)
  {
    // The room's attachments read the camera's position.
    if (var == BM_SCRIPT_VAR_x) return BM_FIX(g->room.cameraX);
    if (var == BM_SCRIPT_VAR_y) return BM_FIX(g->room.cameraY);
    if (var == BM_SCRIPT_VAR_facing) return 1;
    if (var == BM_SCRIPT_VAR_team) return BM_HITS_PLAYER_TEAM;
    return 0;
  }
  if (i >= BM_ACTORS_MAX)
  {
    // An attachment reads its owner's: the player's; so does a screen.
    if (var == BM_SCRIPT_VAR_x) return g->player.x;
    if (var == BM_SCRIPT_VAR_y) return g->player.y;
    if (var == BM_SCRIPT_VAR_facing) return g->player.facing;
    if (var == BM_SCRIPT_VAR_health) return g->health;
    if (var == BM_SCRIPT_VAR_team) return BM_HITS_PLAYER_TEAM;
    return 0;
  }
  switch (var)
  {
  case BM_SCRIPT_VAR_x: return a->x[i];
  case BM_SCRIPT_VAR_y: return a->y[i];
  case BM_SCRIPT_VAR_home_x: return a->homeX[i];
  case BM_SCRIPT_VAR_home_y: return a->homeY[i];
  case BM_SCRIPT_VAR_facing: return a->facing[i];
  case BM_SCRIPT_VAR_health: return a->health[i];
  case BM_SCRIPT_VAR_team: return a->team[i];
  case BM_SCRIPT_VAR_weight: return a->weight[i];
  case BM_SCRIPT_VAR_angle: return a->angle[i];
  default: return 0;
  }
}

static void hostSetVar(void *pContext, BmVmInstance *inst, uint16_t var, int32_t value)
{
  (void)inst;
  BmGame *g = pContext;
  BmActors *a = &g->actors;
  uint8_t i = a->current;
  if (i >= BM_ACTORS_MAX)
  {
    // An attachment cannot move its owner this way, but it can heal the player (to at least 1:
    // only a hit takes the last of it).
    if (i == BM_ACTORS_OWNER && var == BM_SCRIPT_VAR_health)
      g->health = (int16_t)(value < 1 ? 1 : value > BM_GAME_PLAYER_HEALTH ? BM_GAME_PLAYER_HEALTH : value);
    return;
  }
  switch (var)
  {
  case BM_SCRIPT_VAR_x: a->x[i] = value; break;
  case BM_SCRIPT_VAR_y: a->y[i] = value; break;
  case BM_SCRIPT_VAR_facing: a->facing[i] = (int8_t)(value < 0 ? -1 : 1); break;
  case BM_SCRIPT_VAR_health: a->health[i] = value; break;
  case BM_SCRIPT_VAR_team: a->team[i] = (uint8_t)value; break;
  case BM_SCRIPT_VAR_weight: a->weight[i] = (uint8_t)(value < 0 ? 0 : value > 255 ? 255 : value); break;
  case BM_SCRIPT_VAR_angle: a->angle[i] = (uint8_t)value; break;
  default: break;
  }
}

// `save` variables are kept by room, object and field, so they survive leaving the room.
static void hostFieldChanged(void *pContext, BmVmInstance *inst, uint16_t field)
{
  BmGame *g = pContext;
  BmActors *a = &g->actors;
  uint8_t flags = 0;
  uint32_t key;
  if (a->current == BM_ACTORS_ROOM)
  {
    // The room's attachments keep `save` variables by room, slot and field.
    int16_t c = g->attachments.cls[a->currentSlot];
    if (c < 0) return;
    bmVmClassField(refModule(a, &a->attachRef[a->currentSlot], (uint16_t)c, NULL), inst->classIndex, (uint8_t)field, NULL, NULL, &flags, NULL);
    if (!(flags & BM_SCRIPT_FIELD_SAVE)) return;
    key = roomSlotKey(g, a->currentSlot, field);
  }
  else
  {
    if (a->current >= BM_ACTORS_MAX) return;   // the player's attachments and screens keep no `save` variables yet
    if (a->spawned[a->current]) return;        // an object made at run time is gone with the room
    bmVmClassField(moduleOf(a, a->current), inst->classIndex, (uint8_t)field, NULL, NULL, &flags, NULL);
    if (!(flags & BM_SCRIPT_FIELD_SAVE)) return;
    key = storeKey(g, a->current, field);
  }
  for (uint8_t k = 0; k < a->storeCount; k++)
  {
    if (a->storeKey[k] == key)
    {
      a->storeValue[k] = inst->fields[field];
      return;
    }
  }
  if (a->storeCount < BM_ACTORS_STORE)
  {
    a->storeKey[a->storeCount] = key;
    a->storeValue[a->storeCount++] = inst->fields[field];
  }
  else
  {
    bm_script_errors++;  // more saved values than this version keeps
  }
}

static bool hostWaitOver(void *pContext, BmVmInstance *inst)
{
  (void)inst;
  BmGame *g = pContext;
  BmActors *a = &g->actors;
  uint8_t i = a->current;
  if (i >= BM_ACTORS_MAX || a->sheet[i] < 0) return true;
  // A looping animation never finishes: do not wait for it.
  const BmSpriteSheet *s = &g->sheets[a->sheet[i]];
  if (a->anim[i] >= s->animCount || (s->pAnims[a->anim[i] * 8 + 6] & 1)) return true;
  return a->animFinished[i] != 0;
}

static void hostError(void *pContext, BmVmInstance *inst, const char *pWhat, uint16_t function, uint16_t line)
{
  (void)inst;
  (void)function;
  BmGame *g = pContext;
  bm_script_errors++;
#ifdef BM_PLATFORM_HOST
  const char *who = g->actors.current == BM_ACTORS_SCREEN ? "a screen"
                  : g->actors.current == BM_ACTORS_ROOM  ? "a room attachment"
                  : g->actors.current >= BM_ACTORS_MAX   ? "an attachment"
                                                         : objectOf(g, g->actors.current)->className;
  printf("script error: %s, line %u: %s\n", who, (unsigned)line, pWhat);
#else
  (void)g;
  (void)pWhat;
  (void)line;
#endif
}

static const BmVmHost *hostOf(BmGame *g)
{
  // (Made once: on the SNES, building the seven pointers for every call into a script cost
  // more than some of the calls.)
  static BmVmHost s_host = { NULL, hostCall, hostGetVar, hostSetVar, hostFieldChanged, hostWaitOver, hostError };
  s_host.pContext = g;
  return &s_host;
}

// --- Rooms ----------------------------------------------------------------------------------

// The index of the class of `kind` named `name` (else, `name` NULL, whose name's hash is
// `key`); -1: none. The pack's modules are looked through as they are (none opened for it).
static int32_t findClass(const BmGame *g, uint8_t kind, const char *name, uint32_t key)
{
  int32_t found = -1;
  uint16_t count;
  const uint8_t *dir = directory(&g->actors, &count);
  // (By the hash of its name: two names of one hash in a pack are not told apart.)
  uint32_t want = name != NULL ? hashName(name) : key;
  for (uint16_t c = 0; dir != NULL && c < count && found < 0; c++)
    if (bmRead32(dir + c * 8u) == want && dir[c * 8u + 4] == kind) found = c;
  return found;
}

static int32_t classNamed(const BmGame *g, const char *name)
{
  return name != NULL ? findClass(g, BM_SCRIPT_KIND_ACTOR, name, 0) : -1;
}

// The sheet of the sprite `name` (any case), opened if need be (the game's cache of them).
static int8_t sheetNamed(const BmGame *g, const char *name)
{
  return name != NULL ? bmGameSheetFind((BmGame *)g, 0xFFFF, name) : -1;
}

// A decimal number ("3", "-1.5") as int or fix.
static int32_t parseNumber(const char *s, bool fix)
{
  bool negative = *s == '-';
  if (negative) s++;
  int32_t whole = 0, frac = 0, scale = 1;
  for (; *s >= '0' && *s <= '9'; s++) whole = whole * 10 + (*s - '0');
  if (*s == '.')
  {
    for (s++; *s >= '0' && *s <= '9' && scale < 10000; s++)
    {
      frac = frac * 10 + (*s - '0');
      scale *= 10;
    }
  }
  int32_t v = fix ? whole * 256 + (frac * 256 + scale / 2) / scale : whole;
  return negative ? -v : v;
}

// Object properties named like a var(...) of the class set its value.
static void applyProperties(BmGame *g, uint8_t i, BmVmInstance *inst)
{
  const BmActors *a = &g->actors;
  const BmObjectView *o = objectOf(g, i);
  const BmVmModule *m = moduleOf(a, i);
  for (uint8_t f = 0; f < bmVmClassFieldCount(m, inst->classIndex); f++)
  {
    uint16_t nameId;
    uint8_t type, flags;
    bmVmClassField(m, inst->classIndex, f, &nameId, &type, &flags, NULL);
    if (!(flags & BM_SCRIPT_FIELD_EDITABLE)) continue;
    // (The pack's strings are each in its table once: the same name is the same id.)
    for (uint16_t p = 0; p < o->propertyCount; p++)
    {
      if (bmRead16(o->pProperties + p * 4) != nameId) continue;
      uint16_t valueId = bmRead16(o->pProperties + p * 4 + 2);
      const char *value = bmPackString(g->pPack, valueId);
      if (value == NULL) break;
      if (type == BM_SCRIPT_NAME || type == BM_SCRIPT_TEXT) inst->fields[f] = valueId;
      else if (type == BM_SCRIPT_RECORD) inst->fields[f] = (int32_t)hashName(value);   // the record's key
      else if (type == BM_SCRIPT_BOOL) inst->fields[f] = strcmp(value, "true") == 0 || strcmp(value, "1") == 0;
      else inst->fields[f] = parseNumber(value, type == BM_SCRIPT_FIX);
      break;
    }
  }
}

static void findButtonNames(BmGame *g);

// The pack's native code for the scripts, if it has some for this machine: the functions of
// every module it has code for then run as native code instead of being interpreted (native.h).
static void loadNative(BmGame *g)
{
  BmActors *a = &g->actors;
  s_native = NULL;
  for (uint8_t m = 0; m < BM_ACTORS_OPEN; m++)
    if (a->openChunk[m] >= 0) bmVmModuleSetNative(&a->modules[m], NULL);
#ifdef BM_NATIVE_STATIC
  // The scripts compiled into the program itself (the SNES: its code runs from the ROM, there
  // is nothing to load). Modules it has no code for (a pack other than the one it was made
  // from) are interpreted.
  {
    extern const BmVmNativeImage bm_native_image;
    s_native = &bm_native_image;
    for (uint8_t m = 0; m < BM_ACTORS_OPEN; m++)
    {
      if (a->openChunk[m] < 0) continue;
      const BmVmNativeModule *pNative = bmVmNativeFind(s_native, a->openHash[m]);
      if (pNative != NULL && !bmVmModuleSetNative(&a->modules[m], pNative)) bm_script_errors++;
    }
    return;
  }
#endif
  int32_t chunk = bmPackFindChunk(g->pPack, BM_CHUNK_MODN, 0);
  if (chunk < 0) return;
  uint32_t size = 0, slotSize = 0;
  const uint8_t *p = bmPackChunkData(g->pPack, (uint32_t)chunk, &size);
  void *pSlot = bmVmNativeSlot(&slotSize);
  const char *why = NULL;
  bmHalDebugClearAll();   // breakpoints in the code that is about to be replaced
  const BmVmNativeImage *pImage = bmVmNativeLoad(p, size, pSlot, slotSize, &why);
  if (pImage == NULL)
  {
#if BM_NATIVE_TARGET != BM_NATIVE_TARGET_NONE
    // On a machine that could run it, an image that does not load is a fault of the pack.
    bm_script_errors++;
#endif
    return;
  }
  s_native = pImage;
  // A module the image has no code for (a script pushed since) is interpreted. (Those opened
  // later get theirs as they open: openClass.)
  for (uint8_t m = 0; m < BM_ACTORS_OPEN; m++)
  {
    if (a->openChunk[m] < 0) continue;
    const BmVmNativeModule *pNative = bmVmNativeFind(pImage, a->openHash[m]);
    if (pNative != NULL && !bmVmModuleSetNative(&a->modules[m], pNative)) bm_script_errors++;
  }
}

// Counts the pack's classes (its modules looked through: those that changed since the last
// time, or another pack, close what was open of them) and binds the attachments and screens.
// Returns a hash over all of the modules.
static uint32_t loadModules(BmGame *g)
{
  BmActors *a = &g->actors;
  bool changed = a->pPack != g->pPack;
  if (changed)
  {
    // (A first time: the cache is empty.)
    for (uint8_t m = 0; m < BM_ACTORS_OPEN; m++) a->openChunk[m] = -1;
    a->pPack = g->pPack;
  }
  // A hash over the modules (their chunks' hashes: none opened), and how many classes there
  // are: the directory says, else the modules (looked through).
  uint32_t hash = 0;
  uint16_t modules = 0;
  a->modbFirst = -1;
  for (int32_t chunk = bmPackFindChunk(g->pPack, BM_CHUNK_MODB, 0); chunk >= 0; chunk = bmPackFindChunk(g->pPack, BM_CHUNK_MODB, (uint32_t)chunk + 1))
  {
    if (a->modbFirst < 0) a->modbFirst = (int16_t)chunk;
    modules++;
    BmChunkEntry entry;
    if (bmPackChunkData(g->pPack, (uint32_t)chunk, NULL) != NULL && bmPackGetChunk(g->pPack, (uint32_t)chunk, &entry)) hash = hash * 31u + entry.hash;
  }
  uint16_t classes = 0;
  a->pDirectory = findDirectory(g->pPack, &classes);
  if (a->pDirectory == NULL) classes = 0;
  if (hash != a->moduleHash) changed = true;
  // The same modules, but elsewhere (a pack pushed over the link): what is open points there.
  for (uint8_t m = 0; m < BM_ACTORS_OPEN && !changed; m++)
    if (a->openChunk[m] >= 0 && bmPackChunkData(g->pPack, (uint32_t)a->openChunk[m], NULL) != a->modules[m].pData) changed = true;
  a->classCount = classes;
  a->moduleCount = modules;
  // What changed is opened again when it is asked for (its class indices may be others now).
  if (changed)
  {
    for (uint8_t m = 0; m < BM_ACTORS_OPEN; m++) a->openChunk[m] = -1;
    a->verifyModule = 0, a->probeModule = -1;
    memset(a->verifiedBits, 0, sizeof(a->verifiedBits));
    bumpGen(a);
  }
  a->pPack = g->pPack;
  if (changed) loadNative(g);
  a->hasModule = a->classCount != 0;
  if (changed) findButtonNames(g);
  bmAttachmentsBind(g);   // the player's attachments find their classes in the pack
  bmScreensBind(g);
  return hash;
}

// FNV-1a over the class's variables: names, types, flags. Equal means the values still fit.
static uint32_t layoutHash(const BmGame *g, const BmVmModule *m, uint16_t cls)
{
  uint32_t h = 2166136261u;
  for (uint8_t f = 0; f < bmVmClassFieldCount(m, cls); f++)
  {
    uint16_t nameId;
    uint8_t type, flags;
    bmVmClassField(m, cls, f, &nameId, &type, &flags, NULL);
    h = (h ^ hashName(bmPackString(g->pPack, nameId))) * 16777619u;
    h = (h ^ type) * 16777619u;
    h = (h ^ flags) * 16777619u;
  }
  return h;
}

static uint32_t stateHash(const BmGame *g, const BmVmModule *m, uint16_t cls, uint8_t state)
{
  return state == 0xFF || state >= bmVmClassStateCount(m, cls) ? 0 : hashName(bmPackString(g->pPack, bmVmStateName(m, cls, state)));
}

void bmActorsPrepareReload(BmGame *g)
{
  BmActors *a = &g->actors;
  a->keep = a->hasModule;
  a->keepCount = a->count;
  for (uint8_t i = 0; a->keep && i < a->count; i++)
  {
    uint16_t cls = inModuleOf(a, i);
    const BmVmModule *m = moduleOf(a, i);
    a->keepObject[i] = objectOf(g, i)->persistentId;
    a->keepClass[i] = hashName(bmPackString(g->pPack, bmVmClassName(m, cls)));
    a->keepModule[i] = openHashOf(a, i);
    a->keepLayout[i] = layoutHash(g, m, cls);
    a->keepState[i] = stateHash(g, m, cls, a->state[i]);
  }
}

// After a module reload: what of object i (already of its new class) can be kept.
// Returns false if it has to start anew.
static bool keepObject(BmGame *g, uint8_t i)
{
  BmActors *a = &g->actors;
  if (i >= a->keepCount) return false;
  uint16_t cls = inModuleOf(a, i);
  const BmVmModule *m = moduleOf(a, i);
  if (objectOf(g, i)->persistentId != a->keepObject[i] || hashName(bmPackString(g->pPack, bmVmClassName(m, cls))) != a->keepClass[i])
    return false;
  if (openHashOf(a, i) == a->keepModule[i]) return true;   // the same script
  if (layoutHash(g, m, cls) != a->keepLayout[i]) return false;
  // The variables fit; the code changed: the same state (by name) from its start, or the start
  // state if there is no such state any more.
  BmVmInstance fresh;
  bmVmInstanceInit(m, &fresh, cls);
  uint8_t state = fresh.state;
  for (uint8_t s = 0; s < bmVmClassStateCount(m, cls); s++)
    if (a->keepState[i] != 0 && stateHash(g, m, cls, s) == a->keepState[i]) state = s;
  a->state[i] = state;
  a->wait[i] = BM_VM_RUNNING;
  a->pc[i] = 0;
  a->timer[i] = 0;
  return true;
}

#define OPEN_WORDS 100   // what opening a module costs, in the verifier's words (its header read; some 7000 cycles)

bool bmActorsVerifySome(BmGame *g, uint32_t words)
{
  BmActors *a = &g->actors;
  bool more = false;
  // What is open first; then, in turn, the pack's other modules, opened (in a place of their
  // own) to be verified ahead of their use: a module verified in the middle of play costs
  // frames.
  for (uint8_t m = 0; m < BM_ACTORS_OPEN && words > 0; m++)
  {
    if (a->openChunk[m] < 0) continue;
    if (a->modules[m].verified == 0 && wasVerified(a, moduleNumber(a, m))) a->modules[m].verified = 1;   // (ahead)
    if (a->modules[m].verified == 0 && !bmVmModuleVerifySome(&a->modules[m], &words, NULL)) bm_script_errors++;
    if (a->modules[m].verified == 1) noteVerified(a, moduleNumber(a, m));
    more |= a->modules[m].verified == 0;
  }
  // (An open costs its time too: one only with time to spare, counted as OPEN_WORDS.)
  while (!more && words > 0 && (a->probeModule >= 0 || (a->verifyModule < a->moduleCount && words >= 2 * OPEN_WORDS)))
  {
    if (a->probeModule < 0)
    {
      uint16_t n = a->verifyModule++;
      uint32_t hash;
      words -= OPEN_WORDS;
      if (wasVerified(a, n) || openNth(a, n, &a->probe, &hash) < 0) continue;
      a->probeModule = (int16_t)n;
    }
    if (!bmVmModuleVerifySome(&a->probe, &words, NULL)) bm_script_errors++;
    if (a->probe.verified == 0) return true;   // (on next time)
    if (a->probe.verified == 1) noteVerified(a, (uint16_t)a->probeModule);
    a->probeModule = -1;
  }
  more |= a->probeModule >= 0 || a->verifyModule < a->moduleCount;
  return more;
}

// The code of what runs now is verified while the room loads (a load may take its time; a
// first use in the middle of play would cost a frame): the room's objects, the player's and
// the room's attachments, open screens.
void bmActorsVerifyInUse(BmGame *g)
{
  BmActors *a = &g->actors;
  for (uint8_t i = 0; i < a->count; i++)
    if (a->classIndex[i] < a->classCount && !bmVmModuleVerify(moduleOf(a, i), NULL)) bm_script_errors++;
  for (uint8_t s = 0; s < BM_ATTACH_SLOTS; s++)
  {
    int16_t c = g->attachments.cls[s];
    if (g->attachments.classKey[s] != 0 && c >= 0 && !bmVmModuleVerify(classModule(a, (uint16_t)c, NULL), NULL)) bm_script_errors++;
  }
}

// A field of a record by its name (any table), or `none` if the record has no such field.
static int32_t kindField(const BmGame *g, uint32_t kind, const char *name, int32_t none)
{
  BmDataTable table;
  const uint8_t *record;
  if (kind == 0 || !bmDataFindRecord(g->pPack, kind, &table, &record)) return none;
  for (uint16_t f = 0; f < table.fieldCount; f++)
  {
    BmDataField field = bmDataTableField(&table, f);
    const char *n = bmPackString(g->pPack, field.name);
    if (n != NULL && strcmp(n, name) == 0) return bmDataRead(&table, record, field.offset, (BmDataType)field.type);
  }
  return none;
}

// The class of a room object: its own, else the one its kind's record names (its first
// `attach` field, layered-sprites.md §5). `pKind`: the kind's record key (0: none).
static int32_t objectClass(const BmGame *g, const BmObjectView *v, uint32_t *pKind)
{
  const char *kindName = bmGameObjectProperty(g, v, "kind");
  *pKind = kindName != NULL ? hashName(kindName) : 0;
  int32_t cls = classNamed(g, v->className);
  BmDataTable table;
  const uint8_t *record;
  if (cls < 0 && *pKind != 0 && bmDataFindRecord(g->pPack, *pKind, &table, &record))
    cls = classNamed(g, bmPackString(g->pPack, bmDataRecordBehaviour(&table, record)));
  return cls;
}

// What an object's kind gives it to look like: its sprite (`look`), palette (`palette`) and
// extra layer (`extra` at the body's point `extra_at`).
static void applyKindLook(BmGame *g, uint8_t i)
{
  BmActors *a = &g->actors;
  a->extraSheet[i] = -1;
  a->extraPoint[i] = 0xFFFF;
  if (a->kind[i] == 0) return;
  int32_t look = kindField(g, a->kind[i], "look", 0xFFFF);
  if (look != 0xFFFF && sheetNamed(g, bmPackString(g->pPack, (uint16_t)look)) >= 0) a->sheet[i] = sheetNamed(g, bmPackString(g->pPack, (uint16_t)look));
  int32_t extra = kindField(g, a->kind[i], "extra", 0xFFFF);
  if (extra != 0xFFFF) a->extraSheet[i] = sheetNamed(g, bmPackString(g->pPack, (uint16_t)extra));
  a->extraPoint[i] = (uint16_t)kindField(g, a->kind[i], "extra_at", 0xFFFF);
}

// Its palette when it starts: the room object's property `palette`, else its kind's, else 0.
static uint8_t startPalette(BmGame *g, uint8_t i)
{
  BmActors *a = &g->actors;
  if (a->sheet[i] < 0) return 0;
  const BmSpriteSheet *s = &g->sheets[a->sheet[i]];
  int32_t p = bmSpriteSheetPalette(s, g->pPack, bmGameObjectProperty(g, objectOf(g, i), "palette"));
  if (p < 0)
  {
    int32_t named = kindField(g, a->kind[i], "palette", 0xFFFF);
    if (named != 0xFFFF) p = bmSpriteSheetPalette(s, g->pPack, bmPackString(g->pPack, (uint16_t)named));
  }
  return (uint8_t)(p < 0 ? 0 : p);
}

void bmActorsEnterRoom(BmGame *g, bool fresh)
{
  BmActors *a = &g->actors;
  a->ownedEpoch++;
  a->pendingDoor = 0;
  uint32_t hash = loadModules(g);
  // State made with other scripts does not fit these: start the objects anew - unless single
  // modules are being reloaded (bmActorsPrepareReload): then each object is looked at.
  bool perObject = a->keep && !fresh && hash != a->moduleHash;
  a->keep = false;
  if (hash != a->moduleHash && !perObject) fresh = true;
  a->moduleHash = hash;
  if (!a->hasModule)
  {
    a->count = 0;
    return;
  }

  // The room's objects whose class is scripted, in the room's order.
  uint8_t n = 0;
  for (uint16_t o = 0; o < g->objectCount && n < BM_ACTORS_MAX; o++)
  {
    uint32_t kind;
    int32_t cls = objectClass(g, &g->objects[o], &kind);
    if (cls < 0) continue;
    const BmObjectView *v = &g->objects[o];
    a->object[n] = (uint8_t)o;
    // The anchor: a point as it is, a rectangle at its bottom centre.
    // In 32 bits: with a 16-bit int (the SNES) the sum would be multiplied in 16.
    a->homeX[n] = BM_FIX((int32_t)v->x + v->w / 2);
    a->homeY[n] = BM_FIX((int32_t)v->y + v->h);
    uint16_t spriteId = bmVmClassSprite(classModule(a, cls, NULL), inModule(a, cls));
    const char *clsName = bmPackString(g->pPack, bmVmClassName(classModule(a, cls, NULL), inModule(a, cls)));
    a->sheet[n] = sheetNamed(g, spriteId != BM_VM_NONE ? bmPackString(g->pPack, spriteId) : clsName);
    a->kind[n] = kind;
    applyKindLook(g, n);
    if (perObject) a->classIndex[n] = (uint16_t)cls;   // the class table was made anew
    if (!fresh && !perObject && (n >= a->count || a->classIndex[n] != (uint16_t)cls)) fresh = true;  // not the room the state was made in
    if (fresh) a->classIndex[n] = (uint16_t)cls;
    n++;
  }
  a->roomCount = n;
  // Objects made at run time come after the room's: a state loaded in the room brings them
  // back (their classes by the state); a reload of single modules or a fresh start drops them.
  uint8_t total = n;
  while (!fresh && !perObject && total < a->count && a->spawned[total] && a->classIndex[total] < a->classCount)
  {
    a->object[total] = 0xFF;
    a->kind[total] = 0;
    a->extraSheet[total] = -1;
    // Its home (where it was made) comes with the state (spawnHome).
    a->homeX[total] = a->spawnHomeX[total];
    a->homeY[total] = a->spawnHomeY[total];
    uint16_t cls = a->classIndex[total];
    uint16_t spriteId = bmVmClassSprite(classModule(a, cls, NULL), inModule(a, cls));
    a->sheet[total] = sheetNamed(g, spriteId != BM_VM_NONE ? bmPackString(g->pPack, spriteId)
                                                          : bmPackString(g->pPack, bmVmClassName(classModule(a, cls, NULL), inModule(a, cls))));
    total++;
  }
  if (!fresh && !perObject && total != a->count) fresh = true;
  if (fresh || perObject)
  {
    a->count = n;
    for (uint8_t i = 0; i < BM_ACTORS_MAX; i++)
    {
      a->spawned[i] = a->gone[i] = 0;
      a->serial[i]++;   // handles held from before do not refer to these
    }
  }
  else a->count = total;
  if (!fresh && !perObject) return;

  const BmVmHost *host = hostOf(g);
  for (uint8_t i = 0; i < n; i++)
  {
    if (!fresh && keepObject(g, i)) continue;
    BmVmInstance inst;
    bmVmInstanceInit(moduleOf(a, i), &inst, inModuleOf(a, i));
    // A push block left where it starts (puzzle.h): on top of the block.
    int32_t top;
    if (bmPuzzleBlockAt(g, BM_FIX_INT(a->homeX[i]), BM_FIX_INT(a->homeY[i]), &top)) a->homeY[i] = BM_FIX(top);
    a->x[i] = a->homeX[i];
    a->y[i] = a->homeY[i];
    a->facing[i] = 1;
    a->hidden[i] = 0;
    a->touching[i] = 0;
    a->front[i] = 0;
    a->health[i] = 0;
  a->affinity[i] = 0;
  a->knock[i] = 0;
  a->steady[i] = 0;
    a->affinity[i] = 0;
  a->knock[i] = 0;
  a->steady[i] = 0;
    a->knock[i] = 0;
    a->steady[i] = 0;
    a->team[i] = 0;
    a->invulnerable[i] = 0;
    // Its palette: the room object's property `palette` (a palette of its sprite), else its
    // kind's, else its own.
    a->palette[i] = startPalette(g, i);
    a->flash[i] = 0;
    a->weight[i] = 1;
    a->angle[i] = 0;
    a->extraHidden[i] = 0;
    // Its kind: the class's first record<S> variable is that record (a property may say otherwise).
    for (uint8_t f = 0; a->kind[i] != 0 && f < bmVmClassFieldCount(moduleOf(a, i), inst.classIndex); f++)
    {
      uint8_t type;
      bmVmClassField(moduleOf(a, i), inst.classIndex, f, NULL, &type, NULL, NULL);
      if (type != BM_SCRIPT_RECORD) continue;
      inst.fields[f] = (int32_t)a->kind[i];
      break;
    }
    resetMotion(a, i);
    BmAnimState none = { 0, 0, 0, 0 };
    setAnim(a, i, &none);
    applyProperties(g, i, &inst);
    for (uint8_t k = 0; k < a->storeCount; k++)
    {
      uint8_t field = (uint8_t)a->storeKey[k];
      if ((a->storeKey[k] & ~0xFFu) == (storeKey(g, i, 0) & ~0xFFu) && field < BM_SCRIPT_MAX_FIELDS) inst.fields[field] = a->storeValue[k];
    }
    a->current = i;
    bmVmEvent(moduleOf(a, i), host, &inst, BM_SCRIPT_EVENT_spawn);
    storeInstance(a, i, &inst);
  }
}

// Whether an object's class handles touch() and leave() (bits 0, 1): asked every frame, kept
// per object for its module and class.
static const BmVmModule *s_handlesModule[BM_ACTORS_MAX];
static uint16_t s_handlesClass[BM_ACTORS_MAX];
static uint8_t s_handles[BM_ACTORS_MAX];
static uint8_t touchHandles(uint8_t i, const BmVmModule *m, uint16_t cls)
{
  if (s_handlesModule[i] != m || s_handlesClass[i] != cls)
  {
    s_handlesModule[i] = m;
    s_handlesClass[i] = cls;
    s_handles[i] = (uint8_t)((bmVmClassHandles(m, cls, BM_SCRIPT_EVENT_touch) ? 1 : 0) | (bmVmClassHandles(m, cls, BM_SCRIPT_EVENT_leave) ? 2 : 0));
  }
  return s_handles[i];
}

// press(button) and release(button) for the buttons in `changed` (this frame's against the
// last's), to an object's instance.
static void buttonEvents(BmGame *g, const BmVmModule *m, const BmVmHost *host, BmVmInstance *inst, uint16_t changed)
{
  static const uint16_t keys[] = {
#define X(name, key) key,
    BM_ATTACH_BUTTONS(X)
#undef X
  };
  const BmAttachments *t = &g->attachments;
  for (uint8_t b = 0; b < sizeof(keys) / sizeof(keys[0]); b++)
    if ((changed & keys[b]) && t->buttonName[b] != BM_VM_NONE)
      bmVmEventWith(m, host, inst, (g->keysNow & keys[b]) ? BM_SCRIPT_EVENT_press : BM_SCRIPT_EVENT_release, t->buttonName[b]);
}

void bmActorsFrame(BmGame *g)
{
  BmActors *a = &g->actors;
  if (!a->hasModule) return;
  const BmVmHost *host = hostOf(g);
  uint32_t started = bmHalCycles();
  uint16_t changed = (uint16_t)(g->keysNow ^ g->keysBefore);
  // (Modules opened again, another room's in the same places: touchHandles asks again.)
  static uint32_t s_gen;
  static const BmPack *s_pack;
  if (s_gen != a->openGen || s_pack != g->pPack)
  {
    memset(s_handlesModule, 0, sizeof(s_handlesModule));
    s_gen = a->openGen;
    s_pack = g->pPack;
  }
  for (uint8_t i = 0; i < a->count; i++)
  {
    if (a->gone[i]) continue;
    const BmVmModule *m = moduleOf(a, i);
    if (m == NULL) continue;
    BmVmInstance inst;
    loadInstance(a, i, &inst);
    a->current = i;
    // The buttons that went down or up (press, release), then tick().
    if (changed != 0) buttonEvents(g, m, host, &inst, changed);
    bmVmEvent(m, host, &inst, BM_SCRIPT_EVENT_tick);
    // (The box against the player's only for a class that handles touch() or leave().)
    uint8_t handles = touchHandles(i, m, inst.classIndex);
    bool leave = (handles & 2) != 0;
    bool touching = handles != 0 && touchesPlayer(g, i);
    if (touching && !a->touching[i]) bmVmEvent(m, host, &inst, BM_SCRIPT_EVENT_touch);
    else if (!touching && a->touching[i] && leave) bmVmEvent(m, host, &inst, BM_SCRIPT_EVENT_leave);
    a->touching[i] = touching;
    bmVmStep(m, host, &inst);
    storeInstance(a, i, &inst);
  }
  bm_script_cycles += bmHalCycles() - started;
  for (uint8_t i = 0; i < a->count; i++)
  {
    if (a->sheet[i] >= 0 && !a->gone[i])
    {
      BmAnimState st = animOf(a, i);
      bmAnimTick(&g->sheets[a->sheet[i]], &st);
      setAnim(a, i, &st);
    }
  }
}

// How far a frame's pieces reach from the anchor: at most an offset (-128 to 127) and a piece
// (64 pixels); a figure scaled up (set_scale) with pieces that far out might show late.
#define BM_ACTORS_DRAW_REACH (128 + 64)

uint8_t bmActorsDraw(BmGame *g, uint8_t firstOam, uint8_t maxOam, bool front)
{
  BmActors *a = &g->actors;
  uint8_t used = 0;
  for (uint8_t i = 0; a->hasModule && i < a->count && used < maxOam; i++)
  {
    if (a->hidden[i] || (a->front[i] != 0) != front) continue;
    if (a->sheet[i] < 0)
    {
      // No sprite: the placeholder frame, for objects placed as points.
      const BmObjectView *o = objectOf(g, i);
      int32_t sx = BM_FIX_INT(a->x[i]) - 8 - g->room.cameraX, sy = BM_FIX_INT(a->y[i]) - 16 - g->room.cameraY;
      if (o->w != 0 || o->h != 0 || sx < -16 || sx > 240 || sy < -16 || sy > 160) continue;
      BmSprite b = { .x = (int16_t)sx, .y = (int16_t)sy, .shape = BM_SPRITE_SQUARE, .size = 1, .tile = (uint16_t)(g->builtinTile + 8),
                     .paletteBank = 15, .priority = 1, .visible = true };
      bmSpriteSet((uint8_t)(firstOam + used), &b);
      used++;
      continue;
    }
    // Far off the screen (farther than a frame's pieces reach from its anchor): not drawn, and
    // no bank asked for (there are few: the SNES's).
    {
      int32_t sx = BM_FIX_INT(a->x[i]) - g->room.cameraX, sy = BM_FIX_INT(a->y[i]) - g->room.cameraY;
      if (sx < -BM_ACTORS_DRAW_REACH || sx > BM_HAL_SCREEN_WIDTH + BM_ACTORS_DRAW_REACH || sy < -BM_ACTORS_DRAW_REACH ||
          sy > BM_HAL_SCREEN_HEIGHT + BM_ACTORS_DRAW_REACH)
        continue;
    }
    // Its palette's bank (given out the first time in the room); one that does not fit: not drawn.
    int8_t bank = bmGameSheetBank(g, a->sheet[i], a->palette[i]);
    if (bank < 0) continue;
    const BmSpriteSheet *s = &g->sheets[a->sheet[i]];
    BmAnimState st = animOf(a, i);
    // Just struck, or flash(frames): drawn in the flash bank (hits.h).
    bool flash = a->invulnerable[i] > BM_HITS_INVULNERABLE - BM_HITS_FLASH_FRAMES || a->flash[i] != 0;
    uint16_t frame = bmAnimFrame(s, &st);
    // Its kind's extra layer first (in front): the animation named like the body's, at its
    // step, at the body's point (figure.h's sync mode).
    if (a->extraSheet[i] >= 0 && !a->extraHidden[i])
    {
      const BmSpriteSheet *xs = &g->sheets[a->extraSheet[i]];
      int32_t anim = bmFigureLayerAnim(s, st.anim, xs);
      int8_t xbank = bmGameSheetBank(g, a->extraSheet[i], 0);
      BmSpritePoint pt = { 0, 0, 0, false };
      if (anim >= 0 && xbank >= 0)
      {
        BmAnimState xst = st;
        xst.anim = (uint8_t)anim;
        if (a->extraPoint[i] != 0xFFFF) bmSpriteSheetPoint(s, frame, a->extraPoint[i], a->facing[i] < 0, false, &pt);
        used = (uint8_t)(used + bmSpriteSheetDrawBank(xs, bmAnimFrame(xs, &xst), BM_FIX_INT(a->x[i]) + pt.x - g->room.cameraX,
                                                      BM_FIX_INT(a->y[i]) + pt.y - g->room.cameraY, a->facing[i] < 0, 1,
                                                      flash ? BM_HITS_FLASH_BANK : (uint8_t)xbank, (uint8_t)(firstOam + used),
                                                      (uint8_t)(maxOam - used)));
      }
    }
    // (As it is, or larger: set_scale, story.c.)
    used = (uint8_t)(used + bmGameDrawActor(g, i, frame, flash ? BM_HITS_FLASH_BANK : (uint8_t)bank, (uint8_t)(firstOam + used),
                                            (uint8_t)(maxOam - used)));
    // Over a puddle (reflect.h): mirrored in it as the player is, behind the room's main layer.
    int32_t ax = BM_FIX_INT(a->x[i]), surface;
    uint8_t squash;
    bool left = a->facing[i] < 0;
    if (used < maxOam && bmReflectMirrors(g, ax - 16, ax + 16, BM_FIX_INT(a->y[i]), &surface, &squash))
      used = (uint8_t)(used + bmSpriteSheetDrawReflected(s, frame, ax - g->room.cameraX, BM_FIX_INT(a->y[i]) - g->room.cameraY, left, surface,
                                                         squash, BM_REFLECT_MATRIX(left), 2, flash ? BM_HITS_FLASH_BANK : (uint8_t)bank,
                                                         (uint8_t)(firstOam + used), (uint8_t)(maxOam - used)));
  }
  return used;
}

static void resetMotion(BmActors *a, uint8_t i)
{
  a->vx[i] = a->vy[i] = a->fall[i] = 0;
  a->life[i] = 0;
  a->madeBy[i] = BM_HITS_FREE;
  a->madeBySlot[i] = BM_HITS_NO_SLOT;
}

int32_t bmActorsStoreGet(const BmGame *g, uint32_t key, bool *pFound)
{
  const BmActors *a = &g->actors;
  for (uint8_t k = 0; k < a->storeCount; k++)
    if (a->storeKey[k] == key)
    {
      if (pFound) *pFound = true;
      return a->storeValue[k];
    }
  if (pFound) *pFound = false;
  return 0;
}

bool bmActorsStorePut(BmGame *g, uint32_t key, int32_t value)
{
  BmActors *a = &g->actors;
  for (uint8_t k = 0; k < a->storeCount; k++)
    if (a->storeKey[k] == key)
    {
      a->storeValue[k] = value;
      return true;
    }
  if (a->storeCount >= BM_ACTORS_STORE) return false;
  a->storeKey[a->storeCount] = key;
  a->storeValue[a->storeCount++] = value;
  return true;
}

static bool spawnNamed(BmGame *g, const char *name, int32_t x, int32_t y, uint32_t record);

bool bmActorsSpawn(BmGame *g, uint16_t className, int32_t x, int32_t y, uint32_t record)
{
  return spawnNamed(g, bmPackString(g->pPack, className), x, y, record);
}

bool bmActorsSpawnNamed(BmGame *g, const char *name, int32_t x, int32_t y, uint32_t record)
{
  // Made by the room (the engine): on no side, no maker to tell.
  uint8_t current = g->actors.current;
  g->actors.current = BM_ACTORS_ROOM;
  bool made = spawnNamed(g, name, x, y, record);
  g->actors.current = current;
  return made;
}

static bool spawnNamed(BmGame *g, const char *name, int32_t x, int32_t y, uint32_t record)
{
  BmActors *a = &g->actors;
  // Who makes it: an object, the player (one of its attachments), or the room.
  uint8_t maker = a->current < a->count ? (uint8_t)(1 + a->current) : a->current == BM_ACTORS_OWNER ? BM_HITS_PLAYER : BM_HITS_FREE;
  uint8_t makerSlot = a->current == BM_ACTORS_OWNER ? a->currentSlot : BM_HITS_NO_SLOT;
  uint8_t makerTeam = maker == BM_HITS_PLAYER ? BM_HITS_PLAYER_TEAM : maker != BM_HITS_FREE ? a->team[maker - 1] : 0;
  int32_t cls = name != NULL ? classNamed(g, name) : -1;
  if (!a->hasModule || cls < 0) return false;
  // A place after the room's objects: one destroyed (not the one running now: it is stored
  // again when its event ends), else a new one at the end.
  uint8_t i = BM_ACTORS_MAX;
  for (uint8_t k = a->roomCount; k < a->count && i == BM_ACTORS_MAX; k++)
    if (a->gone[k] && k != a->current) i = k;
  if (i == BM_ACTORS_MAX)
  {
    if (a->count >= BM_ACTORS_MAX) return false;
    i = a->count++;
  }
  a->classIndex[i] = (uint16_t)cls;
  a->object[i] = 0xFF;
  a->serial[i]++;
  a->spawned[i] = 1;
  a->gone[i] = 0;
  a->spawnHomeX[i] = a->homeX[i] = a->x[i] = x;
  a->spawnHomeY[i] = a->homeY[i] = a->y[i] = y;
  a->facing[i] = 1;
  a->hidden[i] = a->touching[i] = a->front[i] = 0;
  a->health[i] = 0;
  a->affinity[i] = 0;
  a->knock[i] = 0;
  a->steady[i] = 0;
  a->team[i] = makerTeam;   // its hits are on the side of who made it
  a->invulnerable[i] = 0;
  a->palette[i] = 0;
  a->flash[i] = 0;
  a->weight[i] = 1;
  a->kind[i] = 0;
  a->extraSheet[i] = -1;
  a->extraHidden[i] = 0;
  // spawn_at_point: the point's direction; else the maker's facing.
  a->angle[i] = s_spawnAngle;
  a->facing[i] = (int8_t)(s_spawnAngle > 64 && s_spawnAngle < 192 ? -1 : 1);
  s_spawnAngle = 0;
  resetMotion(a, i);
  a->madeBy[i] = maker;
  a->madeBySlot[i] = makerSlot;
  BmAnimState none = { 0, 0, 0, 0 };
  setAnim(a, i, &none);
  const BmVmModule *m = moduleOf(a, i);
  uint16_t spriteId = bmVmClassSprite(m, inModule(a, cls));
  a->sheet[i] = sheetNamed(g, spriteId != BM_VM_NONE ? bmPackString(g->pPack, spriteId) : name);
  BmVmInstance inst;
  bmVmInstanceInit(m, &inst, inModule(a, cls));
  if (record != 0)
  {
    for (uint8_t f = 0; f < bmVmClassFieldCount(m, inModule(a, cls)); f++)
    {
      uint8_t type;
      bmVmClassField(m, inModule(a, cls), f, NULL, &type, NULL, NULL);
      if (type != BM_SCRIPT_RECORD) continue;
      inst.fields[f] = (int32_t)record;
      break;
    }
  }
  storeInstance(a, i, &inst);
  bmActorsEvent(g, i, BM_SCRIPT_EVENT_spawn, 0);
  return true;
}

int32_t bmActorsClassNamed(const BmGame *g, const char *name)
{
  return classNamed(g, name);
}

void bmActorsMove(BmGame *g)
{
  BmActors *a = &g->actors;
  const bm_fix most = BM_FIX(16);   // faster ones could not be tested along their way
  for (uint8_t i = 0; a->hasModule && i < a->count; i++)
  {
    if (a->gone[i]) continue;
    if (a->life[i] != 0 && --a->life[i] == 0)
    {
      if (a->spawned[i]) bmActorsDestroy(g, i);
      else a->hidden[i] = 1;
      continue;
    }
    if (a->vx[i] == 0 && a->vy[i] == 0 && a->fall[i] == 0) continue;
    a->vy[i] += a->fall[i];
    if (a->vx[i] > most) a->vx[i] = most;
    if (a->vx[i] < -most) a->vx[i] = -most;
    if (a->vy[i] > most) a->vy[i] = most;
    if (a->vy[i] < -most) a->vy[i] = -most;
    a->x[i] += a->vx[i];
    a->y[i] += a->vy[i];
    int32_t bx, by, bw, bh;
    bmActorsBox(g, i, &bx, &by, &bw, &bh);
    if (bmCollisionSolidSides(&g->collision, bx + bw / 2, by + bh / 2)) bmActorsEvent(g, i, BM_SCRIPT_EVENT_wall, 0);
  }
}

int32_t bmActorsHandleIndex(const BmGame *g, uint32_t h)
{
  const BmActors *a = &g->actors;
  uint32_t i = (h & 0xFF) - 1;
  if (h == 0 || i >= a->count || a->gone[i] || a->serial[i] != (uint16_t)(h >> 8)) return -1;
  return (int32_t)i;
}

uint32_t bmActorsHandle(const BmGame *g, uint8_t i)
{
  return (uint32_t)g->actors.serial[i] << 8 | (uint32_t)(i + 1);
}

void bmActorsCentre(const BmGame *g, uint8_t i, int32_t *pX, int32_t *pY)
{
  int32_t x, y, w, h;
  boxOf(g, i, &x, &y, &w, &h);
  *pX = x + w / 2;
  *pY = y + h / 2;
}

void bmActorsDestroy(BmGame *g, uint8_t i)
{
  BmActors *a = &g->actors;
  if (i >= a->count) return;
  a->serial[i]++;
  a->gone[i] = 1;
  a->hidden[i] = 1;
  a->touching[i] = 0;
  a->health[i] = 0;
  a->affinity[i] = 0;
  a->knock[i] = 0;
  a->steady[i] = 0;
  for (uint8_t k = 0; k < BM_HITS_MAX; k++)
    if (g->hits.source[k] == 1 + i) bmHitsDisarm(g, (uint8_t)(1 + i), g->hits.name[k]);
}

void bmActorsEvent(BmGame *g, uint8_t i, BmScriptEvent event, int32_t arg)
{
  BmActors *a = &g->actors;
  if (!a->hasModule || i >= a->count || a->gone[i]) return;
  const BmVmModule *m = moduleOf(a, i);
  if (m == NULL) return;
  const BmVmHost *host = hostOf(g);
  BmVmInstance inst;
  loadInstance(a, i, &inst);
  uint8_t current = a->current, currentSlot = a->currentSlot;
  a->current = i;
  bmVmEventWith(m, host, &inst, event, arg);
  storeInstance(a, i, &inst);
  a->current = current;
  a->currentSlot = currentSlot;
}

bool bmActorsOwnObject(const BmGame *g, uint16_t objectIndex)
{
  const BmActors *a = &g->actors;
  if (!a->hasModule) return false;
  if (objectIndex >= sizeof(a->owned) * 8)
  {
    for (uint8_t i = 0; i < a->count; i++)
      if (a->object[i] == objectIndex) return true;
    return false;
  }
  // (The objects of the actors change as a room is entered and as actors are made, which adds
  // to the count or takes a place of one made at run time: none of the room's.)
  BmActors *w = (BmActors *)a;
  if (a->ownedFor != a->ownedEpoch || a->ownedCount != a->count)
  {
    memset(w->owned, 0, sizeof(w->owned));
    for (uint8_t i = 0; i < a->count; i++)
      if (a->object[i] < sizeof(a->owned) * 8) w->owned[a->object[i] >> 3] |= (uint8_t)(1u << (a->object[i] & 7));
    w->ownedFor = a->ownedEpoch;
    w->ownedCount = a->count;
  }
  return (a->owned[objectIndex >> 3] >> (objectIndex & 7)) & 1;
}

// --- Attachments (attachments.h) ------------------------------------------------------------

static int16_t attachmentClass(const BmGame *g, uint32_t key)
{
  return key != 0 ? (int16_t)findClass(g, BM_SCRIPT_KIND_ATTACHMENT, NULL, key) : -1;
}

// The string ids of `count` texts (BM_VM_NONE: not in the pack), in one pass over the pack's
// strings: a string is compared only with the texts of its first letter (with a pass per text
// and every string compared, a SNES took a quarter of a second for the buttons' names).
static void findStrings(const BmPack *pPack, const char *const *pTexts, uint8_t count, uint16_t *pIds)
{
  uint8_t left = count;
  for (uint8_t k = 0; k < count; k++) pIds[k] = BM_VM_NONE;
  for (uint32_t id = 0; id < 0xFFFF && left != 0; id++)
  {
    const char *s = bmPackString(pPack, (uint16_t)id);
    if (s == NULL) break;
    for (uint8_t k = 0; k < count; k++)
      if (pIds[k] == BM_VM_NONE && pTexts[k][0] == s[0] && strcmp(s, pTexts[k]) == 0)
      {
        pIds[k] = (uint16_t)id;
        left--;
      }
  }
}

// (Only the fields the class has: code reads no others, bmVmModuleVerifySome sees to it.)
static uint8_t slotFields(const BmVmModule *m, uint16_t classInModule)
{
  if (m == NULL) return BM_SCRIPT_MAX_FIELDS;   // (all of them: a new attachment)
  uint8_t n = bmVmClassFieldCount(m, classInModule);
  return n < BM_SCRIPT_MAX_FIELDS ? n : BM_SCRIPT_MAX_FIELDS;
}

static void loadSlot(const BmAttachments *t, uint8_t slot, const BmVmModule *m, uint16_t classInModule, BmVmInstance *inst)
{
  inst->classIndex = classInModule;
  inst->state = t->state[slot];
  inst->wait = t->wait[slot];
  inst->pc = t->pc[slot];
  inst->timer = t->timer[slot];
  memcpy(inst->fields, &t->fields[slot * BM_SCRIPT_MAX_FIELDS], slotFields(m, classInModule) * sizeof(int32_t));
}

static void storeSlot(BmAttachments *t, uint8_t slot, const BmVmModule *m, const BmVmInstance *inst)
{
  t->state[slot] = inst->state;
  t->wait[slot] = inst->wait;
  t->pc[slot] = inst->pc;
  t->timer[slot] = inst->timer;
  memcpy(&t->fields[slot * BM_SCRIPT_MAX_FIELDS], inst->fields, slotFields(m, inst->classIndex) * sizeof(int32_t));
}

static uint8_t ownerOf(uint8_t slot)
{
  return slot < BM_ATTACH_ROOM_FIRST ? BM_ACTORS_OWNER : BM_ACTORS_ROOM;
}

// Runs an event of the attachment in `slot`, if there is one with a class.
static void slotEvent(BmGame *g, uint8_t slot, BmScriptEvent event, int32_t arg)
{
  BmActors *a = &g->actors;
  BmAttachments *t = &g->attachments;
  if (t->classKey[slot] == 0 || t->cls[slot] < 0) return;
  uint16_t c = (uint16_t)t->cls[slot], in = 0;
  const BmVmModule *m = refModule(a, &a->attachRef[slot], c, &in);
  if (m == NULL) return;
  const BmVmHost *host = hostOf(g);
  BmVmInstance inst;
  loadSlot(t, slot, m, in, &inst);
  uint8_t current = a->current, currentSlot = a->currentSlot;
  a->current = ownerOf(slot);
  a->currentSlot = slot;
  bmVmEventWith(m, host, &inst, event, arg);
  a->current = current;
  a->currentSlot = currentSlot;
  // The event may have detached or replaced this very attachment.
  if (t->classKey[slot] != 0 && t->cls[slot] == (int16_t)c) storeSlot(t, slot, m, &inst);
}

// tick(), state code and the lifetime of the attachment in `slot`.
static void slotFrame(BmGame *g, uint8_t slot)
{
  BmActors *a = &g->actors;
  BmAttachments *t = &g->attachments;
  if (t->classKey[slot] == 0 || t->cls[slot] < 0) return;
  uint16_t c = (uint16_t)t->cls[slot], in = 0;
  BmVmModule *m = refModule(a, &a->attachRef[slot], c, &in);
  if (m == NULL) return;
  const BmVmHost *host = hostOf(g);
  BmVmInstance inst;
  // The instance copied in once for tick() and the state code (as slotEvent, then the step).
  loadSlot(t, slot, m, in, &inst);
  uint8_t current = a->current, currentSlot = a->currentSlot;
  a->current = ownerOf(slot);
  a->currentSlot = slot;
  bmVmEventWith(m, host, &inst, BM_SCRIPT_EVENT_tick, 0);
  a->current = current;
  a->currentSlot = currentSlot;
  if (t->classKey[slot] == 0 || t->cls[slot] < 0) return;
  if (t->cls[slot] != (int16_t)c)
  {
    // tick() replaced the attachment: the new one's code steps.
    c = (uint16_t)t->cls[slot];
    m = refModule(a, &a->attachRef[slot], c, &in);
    if (m == NULL) return;
    loadSlot(t, slot, m, in, &inst);
  }
  a->current = ownerOf(slot);
  a->currentSlot = slot;
  bmVmStep(m, host, &inst);
  if (t->classKey[slot] != 0 && t->cls[slot] == (int16_t)c) storeSlot(t, slot, m, &inst);
  // A lifetime ends after the frame's work.
  if (t->lifetime[slot] != 0 && --t->lifetime[slot] == 0)
  {
    t->lifetime[slot] = 1;   // detached() still sees it attached
    bmAttachmentsDetach(g, slot);
  }
}

void bmAttachmentsEvent(BmGame *g, uint8_t slot, BmScriptEvent event, int32_t arg)
{
  if (slot < BM_ATTACH_SLOTS) slotEvent(g, slot, event, arg);
}

int32_t bmAttachmentsFilter(BmGame *g, uint8_t event, int32_t amount, uint8_t element)
{
  BmAttachments *t = &g->attachments;
  if ((t->occupied & ((1u << BM_ATTACH_PLAYER_SLOTS) - 1)) == 0) return amount;
  int32_t outer = g->filterAmount;
  uint8_t outerElement = g->filterElement;
  g->filterAmount = amount;
  g->filterElement = element;
  for (uint8_t s = 0; s < BM_ATTACH_PLAYER_SLOTS; s++) slotEvent(g, s, event, g->filterAmount);
  amount = g->filterAmount;
  g->filterAmount = outer;
  g->filterElement = outerElement;
  return amount;
}

void bmAttachmentsEach(BmGame *g, uint8_t event, int32_t arg)
{
  BmAttachments *t = &g->attachments;
  if ((t->occupied & ((1u << BM_ATTACH_PLAYER_SLOTS) - 1)) == 0) return;
  for (uint8_t s = 0; s < BM_ATTACH_PLAYER_SLOTS; s++) slotEvent(g, s, (BmScriptEvent)event, arg);
}

void bmAttachmentsPlayerHit(BmGame *g, int32_t amount)
{
  BmAttachments *t = &g->attachments;
  if ((t->occupied & ((1u << BM_ATTACH_PLAYER_SLOTS) - 1)) == 0) return;
  for (uint8_t s = 0; s < BM_ATTACH_PLAYER_SLOTS; s++) slotEvent(g, s, BM_SCRIPT_EVENT_hit, amount);
}

void bmAttachmentsBind(BmGame *g)
{
  BmAttachments *t = &g->attachments;
  t->occupied = 0;
  for (uint8_t s = 0; s < BM_ATTACH_SLOTS; s++)
  {
    t->cls[s] = t->classKey[s] != 0 ? attachmentClass(g, t->classKey[s]) : -1;
    if (t->classKey[s] != 0) t->occupied |= (uint16_t)(1u << s);
  }
}

// The string ids of the game buttons' names, when the scripts changed (they may name others).
static void findButtonNames(BmGame *g)
{
  BmAttachments *t = &g->attachments;
  static const char *const names[] = {
#define X(name, key) #name,
    BM_ATTACH_BUTTONS(X)
#undef X
  };
  findStrings(g->pPack, names, (uint8_t)(sizeof(names) / sizeof(names[0])), t->buttonName);
  // And the names a screen's buttons have (screens.h).
  static const char *const screenNames[10] = { "Up", "Down", "Left", "Right", "A", "B", "Start", "Select", "L", "R" };
  findStrings(g->pPack, screenNames, 10, g->screens.buttonName);
}

// The room's own object (class "@room", written by the cooker from the map's properties).
static const BmObjectView *roomObject(const BmGame *g)
{
  for (uint16_t o = 0; o < g->objectCount; o++)
    if (strcmp(g->objects[o].className, "@room") == 0) return &g->objects[o];
  return NULL;
}

// A room attachment's variables: the room's `Class.variable` properties for its var(Category)
// variables, then what its `save` variables kept.
static void applyRoomValues(BmGame *g, uint8_t slot, uint16_t c, BmVmInstance *inst)
{
  BmActors *a = &g->actors;
  const BmVmModule *m = classModule(a, c, NULL);
  const char *cls = bmPackString(g->pPack, bmVmClassName(m, inModule(a, c)));
  const BmObjectView *o = roomObject(g);
  size_t clsLen = cls != NULL ? strlen(cls) : 0;
  for (uint8_t f = 0; f < bmVmClassFieldCount(m, inModule(a, c)); f++)
  {
    uint16_t nameId;
    uint8_t type, flags;
    bmVmClassField(m, inModule(a, c), f, &nameId, &type, &flags, NULL);
    const char *name = bmPackString(g->pPack, nameId);
    for (uint16_t p = 0; o != NULL && cls != NULL && name != NULL && (flags & BM_SCRIPT_FIELD_EDITABLE) && p < o->propertyCount; p++)
    {
      const char *key = bmPackString(g->pPack, bmRead16(o->pProperties + p * 4));
      if (key == NULL || strncmp(key, cls, clsLen) != 0 || key[clsLen] != '.' || strcmp(key + clsLen + 1, name) != 0) continue;
      uint16_t valueId = bmRead16(o->pProperties + p * 4 + 2);
      const char *value = bmPackString(g->pPack, valueId);
      if (value == NULL) break;
      if (type == BM_SCRIPT_NAME || type == BM_SCRIPT_TEXT) inst->fields[f] = valueId;
      else if (type == BM_SCRIPT_RECORD) inst->fields[f] = (int32_t)hashName(value);
      else if (type == BM_SCRIPT_BOOL) inst->fields[f] = strcmp(value, "true") == 0 || strcmp(value, "1") == 0;
      else inst->fields[f] = parseNumber(value, type == BM_SCRIPT_FIX);
      break;
    }
  }
  for (uint8_t k = 0; k < a->storeCount; k++)
  {
    uint8_t field = (uint8_t)a->storeKey[k];
    if ((a->storeKey[k] & ~0xFFu) == (roomSlotKey(g, slot, 0) & ~0xFFu) && field < BM_SCRIPT_MAX_FIELDS) inst->fields[field] = a->storeValue[k];
  }
}

static bool attachKey(BmGame *g, uint8_t slot, uint32_t key, uint16_t lifetime, uint32_t record)
{
  BmActors *a = &g->actors;
  BmAttachments *t = &g->attachments;
  if (slot >= BM_ATTACH_SLOTS) return false;
  int16_t c = attachmentClass(g, key);
  if (c < 0) return false;
  bmAttachmentsDetach(g, slot);
  BmVmInstance inst;
  bmVmInstanceInit(classModule(a, (uint16_t)c, NULL), &inst, inModule(a, (uint16_t)c));
  if (slot >= BM_ATTACH_ROOM_FIRST) applyRoomValues(g, slot, (uint16_t)c, &inst);
  if (record != 0)
  {
    // Equipped: its first record<S> variable is the record it came with.
    const BmVmModule *m = classModule(a, (uint16_t)c, NULL);
    for (uint8_t f = 0; f < bmVmClassFieldCount(m, inModule(a, (uint16_t)c)); f++)
    {
      uint8_t type;
      bmVmClassField(m, inModule(a, (uint16_t)c), f, NULL, &type, NULL, NULL);
      if (type != BM_SCRIPT_RECORD) continue;
      inst.fields[f] = (int32_t)record;
      break;
    }
  }
  t->classKey[slot] = key;
  t->cls[slot] = c;
  t->occupied |= (uint16_t)(1u << slot);
  t->lifetime[slot] = lifetime;
  storeSlot(t, slot, NULL, &inst);
  slotEvent(g, slot, BM_SCRIPT_EVENT_attached, 0);
  return true;
}

bool bmAttachmentsAttachRecord(BmGame *g, uint8_t slot, uint16_t className, uint16_t lifetime, uint32_t record)
{
  const char *cls = className != BM_DATA_NONE_ID ? bmPackString(g->pPack, className) : NULL;
  if (cls == NULL) return false;
  BmActors *a = &g->actors;
  uint8_t current = a->current, currentSlot = a->currentSlot;
  bool done = attachKey(g, slot, hashName(cls), lifetime, record);
  a->current = current;
  a->currentSlot = currentSlot;
  return done;
}

bool bmAttachmentsAttach(BmGame *g, uint8_t slot, uint16_t className, uint16_t lifetime)
{
  return attachKey(g, slot, hashName(bmPackString(g->pPack, className)), lifetime, 0);
}

bool bmAttachmentsEquip(BmGame *g, uint8_t slot, uint32_t key)
{
  if (slot >= BM_INVENTORY_EQUIP || slot >= BM_ATTACH_PLAYER_SLOTS) return false;
  if (key != 0 && bmInventoryCount(&g->inventory, key) == 0) return false;
  BmDataTable table;
  const uint8_t *record;
  bool found = key != 0 && bmDataFindRecord(g->pPack, key, &table, &record);
  // A structure with roles says where its records go: only equipment, and only into its slot
  // (data-format.md §6). Without roles anything goes anywhere.
  if (found && bmDataTableRoles(&table) != 0 && bmDataRecordSlot(&table, record) != slot) return false;
  g->inventory.equipped[slot] = key;
  bmGameEquipmentChanged(g);
  uint16_t behaviour = found ? bmDataRecordBehaviour(&table, record) : BM_DATA_NONE_ID;
  const char *cls = behaviour != BM_DATA_NONE_ID ? bmPackString(g->pPack, behaviour) : NULL;
  if (cls == NULL || !attachKey(g, slot, hashName(cls), 0, key)) bmAttachmentsDetach(g, slot);
  return true;
}

bool bmAttachmentsUse(BmGame *g, uint32_t key)
{
  if (key == 0 || bmInventoryCount(&g->inventory, key) == 0) return false;
  BmDataTable table;
  const uint8_t *record;
  uint16_t behaviour = bmDataFindRecord(g->pPack, key, &table, &record) ? bmDataRecordBehaviour(&table, record) : BM_DATA_NONE_ID;
  const char *cls = behaviour != BM_DATA_NONE_ID ? bmPackString(g->pPack, behaviour) : NULL;
  BmActors *a = &g->actors;
  uint8_t current = a->current, slot = a->currentSlot;
  bool used = cls != NULL && attachKey(g, BM_GAME_ITEM_SLOT, hashName(cls), 1, key);
  a->current = current;
  a->currentSlot = slot;
  return used;
}

void bmAttachmentsAbilities(BmGame *g)
{
  BmAttachments *t = &g->attachments;
  BmActors *a = &g->actors;
  uint32_t want[BM_ATTACH_ABILITY_SLOTS] = { 0 };
  uint16_t cls[BM_ATTACH_ABILITY_SLOTS] = { 0 };
  uint8_t n = 0;
  for (uint8_t i = 0; i < g->inventory.count && n < BM_ATTACH_ABILITY_SLOTS; i++)
  {
    BmDataTable table;
    const uint8_t *record;
    uint32_t key = g->inventory.key[i];
    if (!bmDataFindRecord(g->pPack, key, &table, &record) || !(bmDataTableRoles(&table) & BM_DATA_ROLE_ABILITY)) continue;
    uint16_t behaviour = bmDataRecordBehaviour(&table, record);
    if (behaviour == BM_DATA_NONE_ID) continue;
    want[n] = key;
    cls[n++] = behaviour;
  }
  uint8_t current = a->current, currentSlot = a->currentSlot;
  for (uint8_t k = 0; k < BM_ATTACH_ABILITY_SLOTS; k++)
  {
    uint8_t slot = (uint8_t)(BM_ATTACH_ABILITY_FIRST + k);
    if (t->abilityKey[k] == want[k] && (want[k] == 0 || t->classKey[slot] != 0)) continue;
    bmAttachmentsDetach(g, slot);
    t->abilityKey[k] = want[k];
    const char *name = want[k] != 0 ? bmPackString(g->pPack, cls[k]) : NULL;
    if (name != NULL && !attachKey(g, slot, hashName(name), 0, want[k])) t->abilityKey[k] = 0;
  }
  a->current = current;
  a->currentSlot = currentSlot;
}

void bmAttachmentsEquipAll(BmGame *g)
{
  for (uint8_t s = 0; s < BM_INVENTORY_EQUIP && s < BM_ATTACH_PLAYER_SLOTS; s++)
    if (g->inventory.equipped[s] != 0) bmAttachmentsEquip(g, s, g->inventory.equipped[s]);
}

void bmAttachmentsDetach(BmGame *g, uint8_t slot)
{
  BmAttachments *t = &g->attachments;
  if (slot >= BM_ATTACH_SLOTS || t->classKey[slot] == 0) return;
  uint32_t key = t->classKey[slot];
  slotEvent(g, slot, BM_SCRIPT_EVENT_detached, 0);
  if (t->classKey[slot] != key) return;   // detached() attached something else here
  // What its add_stat added goes with it.
  for (int k = 0; k < BM_ATTACH_STATS; k++)
  {
    uint8_t stat = t->statOf[slot * BM_ATTACH_STATS + k];
    if (stat != 0 && stat <= BM_INVENTORY_STATS)
    {
      int32_t v = g->inventory.statBonus[stat - 1] - t->statAdded[slot * BM_ATTACH_STATS + k];
      g->inventory.statBonus[stat - 1] = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
    }
    t->statOf[slot * BM_ATTACH_STATS + k] = 0;
    t->statAdded[slot * BM_ATTACH_STATS + k] = 0;
  }
  t->classKey[slot] = 0;
  t->cls[slot] = -1;
  t->occupied &= (uint16_t)~(1u << slot);
  t->state[slot] = t->wait[slot] = 0;
  t->pc[slot] = t->timer[slot] = t->lifetime[slot] = 0;
  memset(&t->fields[slot * BM_SCRIPT_MAX_FIELDS], 0, sizeof(int32_t) * BM_SCRIPT_MAX_FIELDS);
}

void bmAttachmentsFrame(BmGame *g, uint16_t keys, uint16_t previousKeys)
{
  BmAttachments *t = &g->attachments;
  if ((t->occupied & ((1u << BM_ATTACH_PLAYER_SLOTS) - 1)) == 0) return;
  static const uint16_t buttonKeys[] = {
#define X(name, key) key,
    BM_ATTACH_BUTTONS(X)
#undef X
  };
  uint16_t changed = (uint16_t)(keys ^ previousKeys);
  uint32_t started = bmHalCycles();
  for (uint8_t s = 0; s < BM_ATTACH_PLAYER_SLOTS; s++)
  {
    if (t->classKey[s] == 0 || t->cls[s] < 0) continue;
    for (uint8_t b = 0; b < sizeof(buttonKeys) / sizeof(buttonKeys[0]); b++)
      if ((changed & buttonKeys[b]) && t->buttonName[b] != BM_VM_NONE)
        slotEvent(g, s, (keys & buttonKeys[b]) ? BM_SCRIPT_EVENT_press : BM_SCRIPT_EVENT_release, t->buttonName[b]);
    slotFrame(g, s);
  }
  bm_script_cycles += bmHalCycles() - started;
}

void bmAttachmentsBodyEvents(BmGame *g, uint32_t bodyEvents)
{
  BmAttachments *t = &g->attachments;
  if ((t->occupied & ((1u << BM_ATTACH_PLAYER_SLOTS) - 1)) == 0 || (bodyEvents & (BM_BODY_JUMPED | BM_BODY_LANDED)) == 0) return;
  for (uint8_t s = 0; s < BM_ATTACH_PLAYER_SLOTS; s++)
  {
    if (t->classKey[s] == 0) continue;
    if (bodyEvents & BM_BODY_JUMPED) slotEvent(g, s, BM_SCRIPT_EVENT_jumped, 0);
    if (bodyEvents & BM_BODY_LANDED) slotEvent(g, s, BM_SCRIPT_EVENT_landed, 0);
  }
}

void bmAttachmentsRoomFrame(BmGame *g)
{
  BmAttachments *t = &g->attachments;
  if ((t->occupied >> BM_ATTACH_ROOM_FIRST) == 0) return;
  uint32_t started = bmHalCycles();
  static const uint16_t buttonKeys[] = {
#define X(name, key) key,
    BM_ATTACH_BUTTONS(X)
#undef X
  };
  uint16_t changed = (uint16_t)(g->keysNow ^ g->keysBefore);
  for (uint8_t s = BM_ATTACH_ROOM_FIRST; s < BM_ATTACH_SLOTS; s++)
  {
    if (t->classKey[s] == 0 || t->cls[s] < 0) continue;
    // The buttons that went down or up, as the player's attachments get them, then tick().
    for (uint8_t b = 0; b < sizeof(buttonKeys) / sizeof(buttonKeys[0]) && changed != 0; b++)
      if ((changed & buttonKeys[b]) && t->buttonName[b] != BM_VM_NONE && t->classKey[s] != 0)
        slotEvent(g, s, (g->keysNow & buttonKeys[b]) ? BM_SCRIPT_EVENT_press : BM_SCRIPT_EVENT_release, t->buttonName[b]);
    if (t->classKey[s] != 0 && t->cls[s] >= 0) slotFrame(g, s);
  }
  bm_script_cycles += bmHalCycles() - started;
}

// touched(object) and untouched(object) for the attachments: the room's named objects the
// player began or stopped touching (an object's box as for touch(), a Trigger's or other
// rectangle's). Only while an attachment handles one of them; the room's objects' names'
// string ids are the pack's (read with the room's objects).
typedef struct TouchCandidate
{
  uint16_t name;            // the object's name's string id
  int16_t x0, x1, y0, y1;   // a rectangle: touched while x0 < the player's x < x1, y0 < y < y1
  int8_t actor;             // or the actor whose object it is (-1: none)
  uint8_t object;
} TouchCandidate;
static TouchCandidate s_list[BM_GAME_MAX_OBJECTS] BM_GBA_EWRAM_BSS;
static uint8_t s_listCount, s_listActors;
static int16_t s_listHw, s_listPh;
static uint8_t s_touched[BM_GAME_MAX_OBJECTS] BM_GBA_EWRAM_BSS;   // s_list's touched last frame
static bool s_touchNames;                         // s_list made for this room
// Whether an attachment handles touched() or untouched(), for the classes attached then.
static int16_t s_wantCls[BM_ATTACH_SLOTS];
static uint16_t s_wantOccupied;
static bool s_want, s_wantKnown;

void bmAttachmentsTouchFrame(BmGame *g)
{
  BmAttachments *t = &g->attachments;
  BmActors *a = &g->actors;
  // (Looked at again when what is attached changed.)
  if (!s_wantKnown || s_wantOccupied != t->occupied || memcmp(s_wantCls, t->cls, sizeof(s_wantCls)) != 0)
  {
    s_want = false;
    s_wantOccupied = t->occupied;
    memcpy(s_wantCls, t->cls, sizeof(s_wantCls));
    for (uint8_t s = 0; s < BM_ATTACH_SLOTS; s++)
    {
      if (t->classKey[s] == 0 || t->cls[s] < 0) continue;
      uint16_t in = 0;
      const BmVmModule *m = refModule(a, &a->attachRef[s], (uint16_t)t->cls[s], &in);
      s_want |= m != NULL && (bmVmClassHandles(m, in, BM_SCRIPT_EVENT_touched) || bmVmClassHandles(m, in, BM_SCRIPT_EVENT_untouched));
    }
    s_wantKnown = true;
  }
  if (!s_want) return;
  // The room's named objects that can be touched, worked out when the room is entered, objects
  // are made, or the player's box changes: an actor's (its box, as touch()) or a rectangle's,
  // as the range of places of the player's middle that touch it.
  int16_t hw = g->playerParams.halfWidth, ph = g->playerParams.height;
  if (!s_touchNames || s_listActors != a->count || s_listHw != hw || s_listPh != ph)
  {
    uint16_t count = g->objectCount < BM_GAME_MAX_OBJECTS ? g->objectCount : BM_GAME_MAX_OBJECTS;
    s_listCount = 0;
    for (uint16_t o = 0; o < count; o++)
    {
      const BmObjectView *v = &g->objects[o];
      if (v->name == NULL || v->name[0] == 0) continue;
      TouchCandidate *c = &s_list[s_listCount];
      c->object = (uint8_t)o;
      c->actor = -1;
      for (uint8_t i = 0; i < a->count; i++)
        if (a->object[i] == o) c->actor = (int8_t)i;
      if (c->actor < 0)
      {
        if (!((v->kind == BM_OBJECT_TRIGGER || v->kind == BM_OBJECT_DOOR || v->kind == BM_OBJECT_OTHER) && v->w != 0 && v->h != 0)) continue;
        c->x0 = (int16_t)(v->x - hw), c->x1 = (int16_t)(v->x + (int16_t)v->w + hw);
        c->y0 = v->y, c->y1 = (int16_t)(v->y + (int16_t)v->h + ph);
      }
      c->name = v->nameId;   // (the pack's: no string looked for)
      if (c->name != BM_VM_NONE) s_listCount++;
    }
    if (!s_touchNames) memset(s_touched, 0, sizeof(s_touched));
    s_touchNames = true;
    s_listActors = a->count, s_listHw = hw, s_listPh = ph;
  }
  int16_t px = (int16_t)BM_FIX_INT(g->player.x), py = (int16_t)BM_FIX_INT(g->player.y);
  for (uint8_t k = 0; k < s_listCount; k++)
  {
    const TouchCandidate *c = &s_list[k];
    bool touching;
    if (c->actor >= 0)
    {
      uint8_t i = (uint8_t)c->actor;
      if (a->gone[i]) touching = false;
      // (bmActorsFrame asked this frame for a class with touch() or leave(): its answer.)
      else touching = s_handlesModule[i] != NULL && s_handles[i] != 0 ? a->touching[i] != 0 : touchesPlayer(g, i);   // (hidden too, as touch(): a pickup hides itself)
    }
    else touching = px > c->x0 && px < c->x1 && py > c->y0 && py < c->y1;
    if (touching == (s_touched[k] != 0)) continue;
    s_touched[k] = touching;
    uint32_t started = bmHalCycles();
    for (uint8_t s = 0; s < BM_ATTACH_SLOTS; s++)
      if (t->classKey[s] != 0 && t->cls[s] >= 0) slotEvent(g, s, touching ? BM_SCRIPT_EVENT_touched : BM_SCRIPT_EVENT_untouched, c->name);
    bm_script_cycles += bmHalCycles() - started;
  }
}

void bmAttachmentsLeaveRoom(BmGame *g)
{
  for (uint8_t s = BM_ATTACH_ROOM_FIRST; s < BM_ATTACH_SLOTS; s++) bmAttachmentsDetach(g, s);
}

void bmAttachmentsEnterRoom(BmGame *g)
{
  // A new room: its objects are not touched yet (touched() for those the player stands in).
  memset(s_touched, 0, sizeof(s_touched));
  s_touchNames = false;
  s_wantKnown = false;
  memset(s_handlesModule, 0, sizeof(s_handlesModule));
  const BmObjectView *o = roomObject(g);
  if (o == NULL) return;
  const char *list = bmGameObjectProperty(g, o, "attach");
  // "Wind, Rain": names separated by commas, in the room's slots in this order.
  uint8_t slot = BM_ATTACH_ROOM_FIRST;
  for (const char *p = list; p != NULL && *p != 0 && slot < BM_ATTACH_SLOTS;)
  {
    while (*p == ' ' || *p == ',') p++;
    const char *end = p;
    while (*end != 0 && *end != ',') end++;
    const char *last = end;
    while (last > p && last[-1] == ' ') last--;
    if (last > p)
    {
      uint32_t h = 2166136261u;
      for (const char *q = p; q < last; q++) h = (h ^ (uint8_t)*q) * 16777619u;
      if (attachKey(g, slot, h, 0, 0)) slot++;
      else bm_script_errors++;   // not an Attachment class of this pack
    }
    p = end;
  }
}

// --- Screens (screens.h) --------------------------------------------------------------------

static int16_t screenClass(const BmGame *g, uint32_t key)
{
  return key != 0 ? (int16_t)findClass(g, BM_SCRIPT_KIND_SCREEN, NULL, key) : -1;
}

static void loadScreen(const BmScreens *t, uint8_t s, uint16_t classInModule, BmVmInstance *inst)
{
  inst->classIndex = classInModule;
  inst->state = t->state[s];
  inst->wait = t->wait[s];
  inst->pc = t->pc[s];
  inst->timer = t->timer[s];
  memcpy(inst->fields, &t->fields[s * BM_SCRIPT_MAX_FIELDS], sizeof(inst->fields));
}

static void storeScreen(BmScreens *t, uint8_t s, const BmVmInstance *inst)
{
  t->state[s] = inst->state;
  t->wait[s] = inst->wait;
  t->pc[s] = inst->pc;
  t->timer[s] = inst->timer;
  memcpy(&t->fields[s * BM_SCRIPT_MAX_FIELDS], inst->fields, sizeof(inst->fields));
}

// An event (or, with `step`, the state code) of the screen at place s, if it is still there.
static void screenRun(BmGame *g, uint8_t s, BmScriptEvent event, int32_t arg, bool step)
{
  BmActors *a = &g->actors;
  BmScreens *t = &g->screens;
  if (s >= t->count || t->cls[s] < 0) return;
  uint16_t c = (uint16_t)t->cls[s], in = 0;
  uint32_t key = t->classKey[s];
  BmVmModule *m = refModule(a, &a->screenRef[s], c, &in);
  if (m == NULL) return;
  const BmVmHost *host = hostOf(g);
  BmVmInstance inst;
  loadScreen(t, s, in, &inst);
  uint8_t current = a->current, currentSlot = a->currentSlot, runTop = t->runTop;
  a->current = BM_ACTORS_SCREEN;
  a->currentSlot = s;
  t->runTop = t->count;
  if (step) bmVmStep(m, host, &inst);
  else bmVmEventWith(m, host, &inst, event, arg);
  t->runTop = runTop;
  a->current = current;
  a->currentSlot = currentSlot;
  // The screen may have closed itself (or opened another one in its place).
  if (s < t->count && t->classKey[s] == key && t->cls[s] == (int16_t)c) storeScreen(t, s, &inst);
}

// The room behind open screens is darkened; the UI layer (background 3) is not.
static void darkenRoom(bool on)
{
  if (on) bmBlendSet(BM_BLEND_DARKEN, BM_LAYER_BG(0) | BM_LAYER_BG(1) | BM_LAYER_BG(2) | BM_LAYER_OBJ | BM_LAYER_BACKDROP, 0, 0, 0, 9);
  else bmUiBlend();
}

bool bmScreensOpen(BmGame *g, uint16_t className)
{
  BmActors *a = &g->actors;
  BmScreens *t = &g->screens;
  uint32_t key = hashName(bmPackString(g->pPack, className));
  int16_t c = screenClass(g, key);
  if (c < 0 || t->count >= BM_SCREENS_MAX) return false;
  uint8_t s = t->count++;
  BmVmInstance inst;
  bmVmInstanceInit(classModule(a, (uint16_t)c, NULL), &inst, inModule(a, (uint16_t)c));
  t->classKey[s] = key;
  t->cls[s] = c;
  storeScreen(t, s, &inst);
  t->repeat = 0;
  if (s == 0) darkenRoom(true);
  bmUiShow(&g->ui, true);
  screenRun(g, s, BM_SCRIPT_EVENT_opened, 0, false);
  return true;
}

void bmScreensClose(BmGame *g)
{
  BmScreens *t = &g->screens;
  if (t->count == 0) return;
  uint8_t s = (uint8_t)(t->count - 1);
  uint32_t key = t->classKey[s];
  screenRun(g, s, BM_SCRIPT_EVENT_closed, 0, false);
  if (t->count == 0 || t->classKey[t->count - 1] != key) return;   // closed() closed it already
  t->count--;
  t->classKey[t->count] = 0;
  t->cls[t->count] = -1;
  if (t->count == 0)
  {
    bmUiClear(&g->ui);
    g->hudDirty = true;   // the HUD and a notice come back
    bmUiShow(&g->ui, g->dialogue != 0);
    darkenRoom(false);
    bmGameDrawDialogue(g);   // the dialogue box comes back, as far as its line had appeared
  }
  else bmScreensRedraw(g);   // the one below shows again
}

void bmScreensFrame(BmGame *g, uint16_t keys, uint16_t previousKeys)
{
  BmScreens *t = &g->screens;
  static const uint16_t keyOf[10] = { BM_KEY_UP, BM_KEY_DOWN, BM_KEY_LEFT, BM_KEY_RIGHT, BM_KEY_A, BM_KEY_B, BM_KEY_START, BM_KEY_SELECT, BM_KEY_L, BM_KEY_R };
  uint32_t started = bmHalCycles();
  // Buttons to the top screen; a direction held repeats after 15 frames, every 5.
  uint16_t pressed = (uint16_t)(keys & ~previousKeys), released = (uint16_t)(~keys & previousKeys);
  uint16_t directions = keys & (BM_KEY_UP | BM_KEY_DOWN | BM_KEY_LEFT | BM_KEY_RIGHT);
  if (directions != 0 && (pressed & directions) == 0)
  {
    t->repeat = (uint8_t)(t->repeat < 255 ? t->repeat + 1 : 255);
    if (t->repeat >= 15 && (t->repeat - 15) % 5 == 0) pressed |= directions;
  }
  else t->repeat = 0;
  for (uint8_t b = 0; b < 10 && t->count > 0; b++)
  {
    if (t->buttonName[b] == BM_VM_NONE) continue;
    if (pressed & keyOf[b]) screenRun(g, (uint8_t)(t->count - 1), BM_SCRIPT_EVENT_press, t->buttonName[b], false);
    else if (released & keyOf[b]) screenRun(g, (uint8_t)(t->count - 1), BM_SCRIPT_EVENT_release, t->buttonName[b], false);
  }
  for (uint8_t s = 0; s < t->count; s++)
  {
    screenRun(g, s, BM_SCRIPT_EVENT_tick, 0, false);
    screenRun(g, s, BM_SCRIPT_EVENT_tick, 0, true);
  }
  bm_script_cycles += bmHalCycles() - started;
}

void bmScreensRedraw(BmGame *g)
{
  BmScreens *t = &g->screens;
  if (t->count == 0) return;
  bmUiClear(&g->ui);
  bmUiShow(&g->ui, true);
  darkenRoom(true);
  for (uint8_t s = 0; s < t->count; s++) screenRun(g, s, BM_SCRIPT_EVENT_opened, 0, false);
}

void bmScreensBind(BmGame *g)
{
  BmScreens *t = &g->screens;
  for (uint8_t s = 0; s < BM_SCREENS_MAX; s++) t->cls[s] = s < t->count ? screenClass(g, t->classKey[s]) : -1;
}
