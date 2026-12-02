/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The skating minigame's engine part (skate.h, docs/plans/skating.md; the game on the ice is the
// room's script, rink.ms). The skater moves on the floor of the
// rink, (u, v) in fix (24.8) floor pixels; the player's body is put where that is on screen each
// frame, so the camera, the player's figure and its animations work as everywhere else. The
// skates are modelled by a heading and a speed split into a part along the heading and one
// across it: pushing adds along the heading, the blades take away what goes across (more while
// the skater steers), the ice takes a little of all. Turning the heading toward the D-pad's
// direction a few steps a frame is what makes turning take time.

#include "skate.h"

#include "effects.h"
#include "figure.h"
#include "game.h"
#include "hal.h"
#include "script_api.h"
#include "sound.h"
#include "video.h"

#include <string.h>

#define MAX_GATES 12
#define MAX_ROCKS 8
#define MAX_SPRAY 6
#define SKATER_R 4            // the skater's foot on the ice, floor pixels
#define POST_R 2              // a flag's pole
#define ACCEL 14              // fix a frame: pushing on
#define TOP_SPEED 512         // fix: 2 floor pixels a frame (faster after a kick, for a while)
#define KICK 168              // fix: a kick's push
#define KICK_FRAMES 40        // between two kicks
#define HOP_FRAMES 14         // a kick's hop
#define FACING 40             // pushing on only while the heading is this close to the D-pad's way
#define BUMP_SOUND 96         // fix: a bounce at least this fast is heard

// Sprite tiles after the other built-in ones (game.c keeps T_COUNT of them free: BUILTIN_TILES),
// and the colours in the built-in palette bank 15 from colour 3 on (1 and 2 are the placeholder's
// and the snow's).
#define TILE_FIRST 13
enum { T_FLAG_NEXT_A = 0, T_FLAG_NEXT_B = 2, T_FLAG_WAIT = 4, T_FLAG_DONE = 6, T_ARROW = 8, T_SPRAY = 9, T_SHADOW = 10, T_COUNT = 12 };
#define BANK 15

typedef struct SkateGate
{
  int32_t u, v;           // fix
  int16_t du, dv;         // the way its line runs (256: one)
  int16_t width;          // half, floor pixels
  int32_t su, sv;         // from the middle to a flag: (du, dv) times the width (fix)
} SkateGate;

typedef struct SkateRock
{
  int32_t u, v;           // fix
  int16_t r;              // floor pixels
} SkateRock;

typedef struct Skate
{
  // Which room this is for: found again when another is entered.
  const uint8_t *pPackData;
  uint32_t room, changes;
  bool on;
  bool hudWas;            // whether the player's HUD was hidden before (the debug overlay)
  uint8_t rinkObject;     // the SkateRink's index in the room's objects
  // The rink, from its objects.
  int32_t ox, oy, size;
  int32_t startU, startV;
  uint8_t startHeading;
  uint8_t gateCount, rockCount;
  SkateGate gates[MAX_GATES];
  SkateRock rocks[MAX_ROCKS];
  // The skater (the script says what they do: mode).
  uint8_t mode;           // BmSkateMode
  int32_t u, v, vu, vv;   // fix
  uint8_t heading;
  uint8_t next;           // gates passed
  uint8_t kick, hop;
  bool pushing;
  bool braking;
  uint16_t bumps;
  // The skater's own sprite (the character's, "<name>_skate": Mitsuki's, from her 3D model),
  // found as the room is entered and a menu closes (the character may be another); -1: none,
  // the player's figure is drawn. Its animations by pose and direction drawn (SKATER_*).
  int8_t sheet;
  int8_t anims[4][5];
  uint16_t sheetFor;      // the figure it was found for (string id; 0xFFFF: none)
  // Ice sprayed by the skates (seen only): where (room pixels, fix), how fast, age (0: none).
  int32_t sprayX[MAX_SPRAY], sprayY[MAX_SPRAY];
  int16_t sprayVX[MAX_SPRAY], sprayVY[MAX_SPRAY];
  uint8_t sprayAge[MAX_SPRAY];
  uint8_t sprayNext;
} Skate;

static Skate s_skate BM_EWRAM_BSS;

// --- The rink from the room's objects ---------------------------------------------------------

static int32_t numberOr(const BmGame *g, const BmObjectView *o, const char *key, int32_t fallback)
{
  const char *t = bmGameObjectProperty(g, o, key);
  if (t == NULL || *t == 0) return fallback;
  int32_t v = 0, sign = 1;
  if (*t == '-') sign = -1, t++;
  for (; *t >= '0' && *t <= '9'; t++) v = v * 10 + (*t - '0');
  return v * sign;
}

// Room pixel (x, y) to floor (fix).
static void floorOf(const Skate *s, int32_t x, int32_t y, int32_t *pU, int32_t *pV)
{
  int32_t dy = (y - s->oy) * 256, dx = (x - s->ox) * 128;
  *pU = dy + dx;
  *pV = dy - dx;
}

// The sprite tiles: flags (8 x 16: a pole and a pennant, '5' and '6' its two colours), the
// marker over the next gate, a fleck of ice, the skater's shadow (16 x 8).
static const char s_flagA[16][9] = {
  ".33.....", ".34.....", ".3455...", ".345555.", ".3455556", ".345556.", ".3456...", ".34.....",
  ".34.....", ".34.....", ".34.....", ".34.....", ".34.....", ".34.....", ".34.....", "3333....",
};
static const char s_flagB[16][9] = {
  ".33.....", ".34.....", ".355....", ".35555..", ".355556.", ".3555566", ".3566...", ".34.....",
  ".34.....", ".34.....", ".34.....", ".34.....", ".34.....", ".34.....", ".34.....", "3333....",
};
static const char s_arrow[8][9] = {
  "..5556..", "..5556..", "..5556..", "55555566", ".555566.", "..5566..", "...56...", "........",
};
static const char s_fleck[8][9] = {
  "22......", "2.......", "........", "........", "........", "........", "........", "........",
};
static const char s_shadow[8][17] = {
  "................", "....d.d.d.d.....", "..d.ddddddd.d...", ".dddddddddddddd.",
  "..d.ddddddd.d...", "....d.d.d.d.....", "................", "................",
};

static uint8_t pixel(char c, uint8_t first)
{
  if (c == '5') return first;
  if (c == '6') return (uint8_t)(first + 1);
  if (c == 'd') return 13;
  if (c == '.') return 0;
  return (uint8_t)(c - '0');
}

// Rows of `w` pixels (8 or 16) and `h` (8 or 16) into 1D sprite tiles from `tile`.
static void loadPicture(const BmGame *g, uint16_t tile, const char *rows, int w, int h, int stride, uint8_t first)
{
  uint8_t data[4][32];
  memset(data, 0, sizeof(data));
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
    {
      uint8_t v = pixel(rows[y * stride + x], first);
      int t = (y / 8) * (w / 8) + x / 8;
      uint8_t *b = &data[t][(y % 8) * 4 + (x % 8) / 2];
      *b |= (x & 1) ? (uint8_t)(v << 4) : v;
    }
  bmTilesLoadObj((uint16_t)(g->builtinTile + TILE_FIRST + tile), data, (uint32_t)(w / 8) * (uint32_t)(h / 8) * 32u);
}

static void loadGraphics(const BmGame *g)
{
  loadPicture(g, T_FLAG_NEXT_A, &s_flagA[0][0], 8, 16, 9, 5);
  loadPicture(g, T_FLAG_NEXT_B, &s_flagB[0][0], 8, 16, 9, 5);
  loadPicture(g, T_FLAG_WAIT, &s_flagA[0][0], 8, 16, 9, 7);
  loadPicture(g, T_FLAG_DONE, &s_flagB[0][0], 8, 16, 9, 9);
  loadPicture(g, T_ARROW, &s_arrow[0][0], 8, 8, 9, 11);
  loadPicture(g, T_SPRAY, &s_fleck[0][0], 8, 8, 9, 0);
  loadPicture(g, T_SHADOW, &s_shadow[0][0], 16, 8, 17, 0);
  // Colours 3 to 13 of bank 15: the pole, red (the next gate), blue (gates to come), green
  // (passed), gold (the marker), the shadow.
  BmColor c[11] = {
    bmColorRGB(5, 5, 8), bmColorRGB(18, 16, 13), bmColorRGB(31, 6, 5), bmColorRGB(20, 2, 4), bmColorRGB(8, 15, 30),
    bmColorRGB(4, 8, 19), bmColorRGB(8, 26, 10), bmColorRGB(3, 15, 6), bmColorRGB(31, 27, 6), bmColorRGB(25, 16, 2),
    bmColorRGB(5, 8, 15),
  };
  bmPaletteLoadObj(BANK * 16 + 3, c, 11);
}

// The way a gate's line runs: along the diamond's sides (u, v), across the screen (x) or up it (y).
static void gateLine(const char *along, int16_t *pDu, int16_t *pDv)
{
  char c = along != NULL ? along[0] : 'x';
  *pDu = c == 'v' ? 0 : c == 'u' ? 256 : 181;
  *pDv = c == 'u' ? 0 : c == 'v' ? 256 : c == 'y' ? 181 : -181;
}

static void toStart(BmGame *g);
static void findSkater(BmGame *g);
static bool bind(BmGame *g);

static void enter(BmGame *g)
{
  Skate *s = &s_skate;
  bool was = s->on, hudWas = s->hudWas;
  memset(s, 0, sizeof(*s));
  s->pPackData = g->pPack->pData;
  s->room = g->roomIndex;
  s->changes = g->roomChanges;
  const BmObjectView *rink = NULL;
  for (uint16_t i = 0; i < g->objectCount && rink == NULL; i++)
    if (strcmp(g->objects[i].className, "SkateRink") == 0) rink = &g->objects[i];
  if (rink == NULL)
  {
    if (was)
    {
      // Out of the rink: what the minigame drew goes, the HUD comes back whole.
      bmUiClear(&g->ui);
      g->hudHidden = hudWas;
      g->hudDirty = true;
    }
    return;
  }
  // On the rink the minigame's HUD takes the place of the player's (health and mana do not
  // change here).
  s->hudWas = was ? hudWas : g->hudHidden;
  g->hudHidden = true;
  bmUiClear(&g->ui);
  g->hudDirty = true;
  s->on = true;
  s->rinkObject = (uint8_t)(rink - g->objects);
  for (uint16_t i = 0; i < g->objectCount; i++)
    if (g->objects[i].kind == BM_OBJECT_OTHER && strncmp(g->objects[i].className, "Skate", 5) == 0) g->objects[i].kind = BM_OBJECT_SKATE;
  s->ox = rink->x;
  s->oy = rink->y;
  s->size = numberOr(g, rink, "size", 240);
  // The gates by their order, the rocks, the start.
  for (uint16_t i = 0; i < g->objectCount; i++)
  {
    const BmObjectView *o = &g->objects[i];
    if (strcmp(o->className, "SkateRock") == 0 && s->rockCount < MAX_ROCKS)
    {
      SkateRock *r = &s->rocks[s->rockCount++];
      floorOf(s, o->x, o->y, &r->u, &r->v);
      r->r = (int16_t)numberOr(g, o, "radius", 8);
    }
    if (o->kind == BM_OBJECT_PLAYER_START) floorOf(s, o->x, o->y, &s->startU, &s->startV);
  }
  for (int32_t order = 1; order <= MAX_GATES; order++)
    for (uint16_t i = 0; i < g->objectCount; i++)
    {
      const BmObjectView *o = &g->objects[i];
      if (strcmp(o->className, "SkateGate") != 0 || numberOr(g, o, "order", 0) != order) continue;
      SkateGate *t = &s->gates[s->gateCount++];
      floorOf(s, o->x, o->y, &t->u, &t->v);
      gateLine(bmGameObjectProperty(g, o, "along"), &t->du, &t->dv);
      t->width = (int16_t)numberOr(g, o, "width", 20);
      t->su = (int32_t)t->du * t->width;
      t->sv = (int32_t)t->dv * t->width;
      break;
    }
  // Facing the first gate.
  s->startHeading = s->gateCount != 0 ? bmAngleOf(s->gates[0].u - s->startU, s->gates[0].v - s->startV) : 0;
  loadGraphics(g);
  findSkater(g);
  toStart(g);
}

// --- The skater -------------------------------------------------------------------------------

// Where the skater is on screen: the player's body there, standing (its figure animates as it
// would walking: running while pushing on, jumping in a kick's hop).
static void placePlayer(BmGame *g)
{
  Skate *s = &s_skate;
  int32_t hop = s->hop != 0 ? (int32_t)(HOP_FRAMES - s->hop) * s->hop * 256 / 8 : 0;
  g->player.x = s->ox * 256 + (s->u - s->v);
  g->player.y = s->oy * 256 + (s->u + s->v) / 2 - hop;
  int32_t hx = bmAngleCos(s->heading) - bmAngleSin(s->heading);   // the heading's way across the screen
  if (hx > 24) g->player.facing = 1;
  if (hx < -24) g->player.facing = -1;
  g->player.onGround = s->hop == 0;
  g->player.vy = s->hop > HOP_FRAMES / 2 ? -256 : s->hop != 0 ? 256 : 0;
  g->player.vx = s->pushing ? g->player.facing * 256 : 0;
  g->player.climbing = g->player.inWater = false;
}

static void toStart(BmGame *g)
{
  Skate *s = &s_skate;
  s->mode = BM_SKATE_START;
  s->u = s->startU;
  s->v = s->startV;
  s->vu = s->vv = 0;
  s->heading = s->startHeading;
  s->next = 0;
  s->kick = s->hop = 0;
  s->pushing = false;
  s->bumps = 0;
  s->braking = false;
  placePlayer(g);
}

static void spray(BmGame *g, int32_t count, int32_t speed)
{
  Skate *s = &s_skate;
  for (int32_t k = 0; k < count; k++)
  {
    uint8_t i = s->sprayNext;
    s->sprayNext = (uint8_t)((s->sprayNext + 1) % MAX_SPRAY);
    uint32_t r = (g->frame * 37u + (uint32_t)k * 101u) & 255u;
    s->sprayX[i] = g->player.x;
    s->sprayY[i] = g->player.y - 256;
    s->sprayVX[i] = (int16_t)(((int32_t)(r & 15) - 8) * speed / 4);
    s->sprayVY[i] = (int16_t)(-(int32_t)((r >> 4) & 7) * speed / 4 - 64);
    s->sprayAge[i] = 1;
  }
}

// Bounces off a circle of radius `r` (floor pixels) at (cu, cv): pushed out to its edge, the
// speed toward it turned back at half. Returns how fast the skater came at it (fix), 0 if they
// did not touch.
static int32_t bounceOff(int32_t cu, int32_t cv, int32_t r)
{
  Skate *s = &s_skate;
  int32_t reach = (r + SKATER_R) * 256;
  int32_t du = s->u - cu, dv = s->v - cv;
  if (du >= reach || du <= -reach || dv >= reach || dv <= -reach) return 0;
  int32_t du4 = du >> 4, dv4 = dv >> 4, reach4 = reach >> 4;
  int32_t d2 = du4 * du4 + dv4 * dv4;
  if (d2 >= reach4 * reach4) return 0;
  int32_t d = 1;
  while (d * d < d2) d++;   // (at most a few hundred steps: 1/16 pixels within the reach)
  if (d2 == 0) du4 = 16, d = 16;
  int32_t nu = du4 * 256 / d, nv = dv4 * 256 / d;   // the way out, 256: one
  s->u = cu + nu * reach / 256;
  s->v = cv + nv * reach / 256;
  int32_t toward = (s->vu * nu + s->vv * nv) / 256;
  if (toward >= 0) return 1;   // (touching, already moving away)
  s->vu -= nu * toward * 3 / 2 / 256;
  s->vv -= nv * toward * 3 / 2 / 256;
  return -toward;
}

static void bumped(BmGame *g, int32_t speed)
{
  Skate *s = &s_skate;
  if (s->bumps < 0xFFFF) s->bumps++;
  if (speed >= BUMP_SOUND)
  {
    bmSoundPlayEffect(&g->sound, "thud");
    spray(g, 3, speed / 64 + 2);
  }
}

// The D-pad's direction on the floor: the diagonals along the diamond's sides, the others
// between them (Right: up the screen's right, along -v and u at once). -1: none.
static int32_t padDirection(uint16_t keys)
{
  int dx = ((keys & BM_KEY_RIGHT) ? 1 : 0) - ((keys & BM_KEY_LEFT) ? 1 : 0);
  int dy = ((keys & BM_KEY_DOWN) ? 1 : 0) - ((keys & BM_KEY_UP) ? 1 : 0);
  static const int16_t angles[3][3] = {
    { 128, 160, 192 },   // up-left: -u; up: -u -v; up-right: -v
    { 96, -1, 224 },     // left: -u +v (as angle 96); right: +u -v
    { 64, 32, 0 },       // down-left: +v; down: +u +v; down-right: +u
  };
  return angles[dy + 1][dx + 1];
}

static void skate(BmGame *g, uint16_t keys, uint16_t pressed, bool steering)
{
  Skate *s = &s_skate;
  int32_t want = steering ? padDirection(keys) : -1;
  bool brake = steering && (keys & BM_KEY_B) != 0;
  int32_t c = bmAngleCos(s->heading), n = bmAngleSin(s->heading);
  int32_t along = (s->vu * c + s->vv * n) / 256, across = (s->vv * c - s->vu * n) / 256;
  int32_t speed = along < 0 ? -along : along;
  if (want >= 0)
  {
    // Slower turns at speed: 5 steps a frame standing, 3 at full speed.
    s->heading = bmAngleToward(s->heading, (uint8_t)want, (uint8_t)(5 - speed * 2 / TOP_SPEED));
    c = bmAngleCos(s->heading), n = bmAngleSin(s->heading);
    along = (s->vu * c + s->vv * n) / 256, across = (s->vv * c - s->vu * n) / 256;
  }
  int32_t off = (int32_t)(uint8_t)(s->heading - (uint8_t)want);
  if (off > 128) off = 256 - off;
  s->pushing = want >= 0 && !brake && off <= FACING && s->hop == 0;
  if (s->pushing && along < TOP_SPEED) along += ACCEL;
  if (s->kick != 0) s->kick--;
  if (s->hop != 0) s->hop--;
  if (steering && (pressed & BM_KEY_A) && s->kick == 0)
  {
    along += KICK;
    s->kick = KICK_FRAMES;
    s->hop = HOP_FRAMES;
    bmSoundPlayEffect(&g->sound, "jump");
  }
  // The blades hold across (more while steering, none in the air); the ice takes a little.
  if (s->hop == 0) across -= across / (want >= 0 ? 8 : 24);
  along -= along / 256 + (along > 0) - (along < 0);
  if (along > TOP_SPEED) along -= (along - TOP_SPEED) / 16;
  s->braking = brake && speed > 32;
  if (brake)
  {
    along -= along / 10;
    across -= across / 10;
    if (speed > 64 && (g->frame & 3) == 0) spray(g, 1, speed / 64);
  }
  s->vu = (along * c - across * n) / 256;
  s->vv = (along * n + across * c) / 256;
  // On, and off the edge and what stands on the ice.
  int32_t pu = s->u, pv = s->v;
  s->u += s->vu;
  s->v += s->vv;
  int32_t lo = SKATER_R * 256, hi = (s->size - SKATER_R) * 256;
  int32_t hit = 0;
  if (s->u < lo) { s->u = lo; if (s->vu < 0) hit = -s->vu, s->vu = -s->vu / 2; }
  if (s->u > hi) { s->u = hi; if (s->vu > 0) hit = s->vu, s->vu = -s->vu / 2; }
  if (s->v < lo) { s->v = lo; if (s->vv < 0) hit = -s->vv, s->vv = -s->vv / 2; }
  if (s->v > hi) { s->v = hi; if (s->vv > 0) hit = s->vv, s->vv = -s->vv / 2; }
  for (uint8_t k = 0; k < s->rockCount; k++)
  {
    int32_t h = bounceOff(s->rocks[k].u, s->rocks[k].v, s->rocks[k].r);
    if (h > hit) hit = h;
  }
  for (uint8_t k = 0; k < s->gateCount; k++)
  {
    const SkateGate *t = &s->gates[k];
    for (int side = -1; side <= 1; side += 2)
    {
      int32_t h = bounceOff(side < 0 ? t->u - t->su : t->u + t->su, side < 0 ? t->v - t->sv : t->v + t->sv, POST_R);
      if (h > hit) hit = h;
    }
  }
  // (Touching without coming at it, 1, is no bump.)
  if (hit > 1) bumped(g, hit);
  // Through the next gate: from one side of its line to the other between its flags.
  if (s->mode == BM_SKATE_ON && s->next < s->gateCount)
  {
    const SkateGate *t = &s->gates[s->next];
    int32_t ru = s->u - t->u, rv = s->v - t->v, pru = pu - t->u, prv = pv - t->v;
    int32_t side = (t->du * rv - t->dv * ru) / 256, sideBefore = (t->du * prv - t->dv * pru) / 256;
    int32_t on = (t->du * ru + t->dv * rv) / 256;
    if ((side < 0) != (sideBefore < 0) && on <= t->width * 256 && on >= -t->width * 256) s->next++;   // (the script hears of it)
  }
}

// --- Each frame -------------------------------------------------------------------------------

// Whether the player is on a rink: the rink found when a room was entered (the engine knows
// nothing of it but `skating`, set as a room is entered: grapple.c). A room is entered anew when
// another one is the player's, or when its objects were read again (a state loaded, a game
// started there again): enter() tags the rink's objects BM_OBJECT_SKATE (so that the engine does
// not draw them as objects of a class without graphics), which reading them undoes.

// --- The skater's sprite ------------------------------------------------------------------------

// Its animations: pose by direction drawn (the other three directions are these mirrored).
enum { SKATER_GLIDE, SKATER_PUSH, SKATER_HOP, SKATER_BRAKE };
static const char *const s_poses[4] = { "glide_", "push_", "hop_", "brake_" };
static const char *const s_ways[5] = { "s", "se", "e", "ne", "n" };

// The sprite "<character>_skate" of the player's figure ("player_mitsuki": "mitsuki_skate";
// "player": "player_skate"), with every animation; else none.
static void findSkater(BmGame *g)
{
  Skate *s = &s_skate;
  s->sheet = -1;
  s->sheetFor = g->playerFigure.layerCount != 0 ? g->playerFigure.nameId : 0xFFFF;
  const char *figure = g->playerFigure.layerCount != 0 ? bmPackString(g->pPack, g->playerFigure.nameId) : NULL;
  if (figure == NULL) return;
  if (strncmp(figure, "player_", 7) == 0) figure += 7;
  char name[40];
  size_t n = strlen(figure);
  if (n + 7 > sizeof(name)) return;
  memcpy(name, figure, n);
  memcpy(name + n, "_skate", 7);
  int8_t sheet = bmGameSheetFind(g, 0xFFFF, name);
  if (sheet < 0) return;
  for (int k = 0; k < 4; k++)
    for (int d = 0; d < 5; d++)
    {
      size_t a = strlen(s_poses[k]);
      memcpy(name, s_poses[k], a);
      memcpy(name + a, s_ways[d], strlen(s_ways[d]) + 1);
      int32_t anim = bmSpriteSheetAnim(&g->sheets[sheet], g->pPack, name);
      if (anim < 0) return;   // (one missing: none of it)
      s->anims[k][d] = (int8_t)anim;
    }
  s->sheet = sheet;
}

bool bmSkateDrawSkater(BmGame *g, uint8_t firstOam, uint8_t maxOam, uint8_t *pUsed)
{
  const Skate *s = &s_skate;
  if (!bind(g) || s->sheet < 0) return false;
  int8_t bank = bmGameSheetBank(g, s->sheet, 0);
  *pUsed = 0;
  if (bank < 0) return true;   // (not in sprite memory: none, rather than the walking figure)
  // The heading's eighth: s (toward the viewer) is a heading of 32; the others drawn are se 0,
  // e 224, ne 192, n 160; sw, w and nw mirrored.
  static const uint8_t way[8] = { 1, 0, 1, 2, 3, 4, 3, 2 };
  uint8_t eighth = (uint8_t)(((s->heading + 16) & 255) >> 5);
  bool flip = eighth >= 2 && eighth <= 4;
  int pose = s->hop != 0 ? SKATER_HOP : s->braking ? SKATER_BRAKE : s->pushing ? SKATER_PUSH : SKATER_GLIDE;
  const BmSpriteSheet *sheet = &g->sheets[s->sheet];
  uint16_t frame = bmAnimFrameAt(sheet, (uint8_t)s->anims[pose][way[eighth]], g->frame);
  *pUsed = bmSpriteSheetDrawFlipped(sheet, frame, BM_FIX_INT(g->player.x) - g->room.cameraX, BM_FIX_INT(g->player.y) - g->room.cameraY,
                                    flip, false, 1, (uint8_t)bank, firstOam, maxOam);
  return true;
}

static bool bind(BmGame *g)
{
  Skate *s = &s_skate;
  if (s->pPackData != g->pPack->pData || s->room != g->roomIndex || s->changes != g->roomChanges ||
      (s->on && (s->rinkObject >= g->objectCount || g->objects[s->rinkObject].kind != BM_OBJECT_SKATE)))
    enter(g);
  g->skating = s->on;
  return s->on;
}

bool bmSkateFrame(BmGame *g, uint16_t keys, uint16_t pressed)
{
  Skate *s = &s_skate;
  if (!bind(g)) return false;
  // The player is busy skating (as in a swing: owner_busy): the buttons do not attack, dash or
  // do a weapon's commands meanwhile.
  if (g->lockTimer < 2) g->lockTimer = 2;
  g->hudHidden = true;   // (the debug overlay, hidden again, gives it back)
  // A menu closed (the layer cleared), a state loaded, another character (set_character: the
  // built-in colours loaded again): the tiles and colours may be another's; the character's
  // skating sprite, if it has one.
  if (g->hudDirty || s->sheetFor != (g->playerFigure.layerCount != 0 ? g->playerFigure.nameId : 0xFFFF))
  {
    loadGraphics(g);
    findSkater(g);
  }
  switch (s->mode)
  {
  case BM_SKATE_ON:
    skate(g, keys, pressed, true);
    break;
  case BM_SKATE_GLIDE:
    // Gliding out, braking.
    skate(g, BM_KEY_B, 0, false);
    s->vu -= s->vu / 16;
    s->vv -= s->vv / 16;
    s->braking = (s->vu < 0 ? -s->vu : s->vu) + (s->vv < 0 ? -s->vv : s->vv) > 48;   // (seen stopping)
    break;
  default:
    break;
  }
  placePlayer(g);
  // The ice sprayed: flying, falling, gone after 16 frames.
  for (uint8_t i = 0; i < MAX_SPRAY; i++)
  {
    if (s->sprayAge[i] == 0) continue;
    s->sprayX[i] += s->sprayVX[i];
    s->sprayY[i] += s->sprayVY[i];
    s->sprayVY[i] = (int16_t)(s->sprayVY[i] + 24);
    if (++s->sprayAge[i] > 16) s->sprayAge[i] = 0;
  }
  return true;
}

int32_t bmSkateCall(BmGame *g, uint32_t api, const int32_t *args)
{
  Skate *s = &s_skate;
  if (!bind(g)) return 0;
  if (api == BM_SCRIPT_API_skate_gates) return args[0] != 0 ? s->gateCount : s->next;
  if (args[0] == BM_SKATE_START) toStart(g);
  else if (args[0] >= BM_SKATE_ON && args[0] <= BM_SKATE_STAND) s->mode = (uint8_t)args[0];
  if (s->mode == BM_SKATE_STAND) s->vu = s->vv = 0;
  return 0;
}

// --- Sprites ----------------------------------------------------------------------------------

static bool sprite(uint8_t oam, int32_t x, int32_t y, BmSpriteShape shape, uint8_t size, uint16_t tile, bool vflip)
{
  if (x < -16 || x > 240 || y < -16 || y > 160) return false;
  BmSprite sp = { .x = (int16_t)x, .y = (int16_t)y, .shape = shape, .size = size, .tile = tile, .paletteBank = BANK, .priority = 1,
                  .vflip = vflip, .visible = true };
  bmSpriteSet(oam, &sp);
  return true;
}

uint8_t bmSkateDraw(BmGame *g, uint8_t first, uint8_t max, bool front)
{
  const Skate *s = &s_skate;
  // (A room entered after this frame's bmSkateFrame, through a door, is looked at here: its
  // objects are tagged before the engine draws them.)
  if (!bind(g)) return 0;
  int32_t camX = g->room.cameraX, camY = g->room.cameraY;
  uint16_t base = (uint16_t)(g->builtinTile + TILE_FIRST);
  int32_t feet = (s->oy * 256 + (s->u + s->v) / 2) >> 8;   // the skater's depth: where the feet are on screen
  uint8_t n = 0;
  if (front)
  {
    // The marker over the next gate, bobbing; at the screen's edge while the gate is not on it.
    if (s->mode <= BM_SKATE_ON && s->next < s->gateCount && n < max)
    {
      const SkateGate *t = &s->gates[s->next];
      int32_t x = s->ox + ((t->u - t->v) >> 8) - 4 - camX, y = s->oy + ((t->u + t->v) >> 9) - 34 - camY;
      y += (int32_t)((g->frame >> 3) & 3) - 1;
      bool up = y < 0;
      if (x < 0) x = 0;
      if (x > 232) x = 232;
      if (y < 0) y = 0;
      if (y > 150) y = 150;
      n = (uint8_t)(n + sprite((uint8_t)(first + n), x, y, BM_SPRITE_SQUARE, 0, (uint16_t)(base + T_ARROW), up));
    }
    for (uint8_t i = 0; i < MAX_SPRAY && n < max; i++)
      if (s->sprayAge[i] != 0)
        n = (uint8_t)(n + sprite((uint8_t)(first + n), (s->sprayX[i] >> 8) - camX, (s->sprayY[i] >> 8) - camY, BM_SPRITE_SQUARE, 0,
                                 (uint16_t)(base + T_SPRAY), false));
  }
  else if (s->hop != 0 || g->player.onGround)
  {
    // The skater's shadow, just behind them.
    int32_t x = (s->ox * 256 + (s->u - s->v)) >> 8;
    n = (uint8_t)(n + sprite((uint8_t)(first + n), x - 8 - camX, feet - 4 - camY, BM_SPRITE_WIDE, 0, (uint16_t)(base + T_SHADOW), false));
  }
  // The flags: in front of the skater those that stand lower on screen. (Where they are on
  // the room is worked out once a frame: this draws twice, behind and in front.)
  static int16_t s_flagX[2 * MAX_GATES] BM_EWRAM_BSS, s_flagY[2 * MAX_GATES] BM_EWRAM_BSS;
  static uint32_t s_flagFrame = 0xFFFFFFFFu;
  if (s_flagFrame != g->frame)
  {
    s_flagFrame = g->frame;
    for (uint8_t k = 0; k < s->gateCount; k++)
    {
      const SkateGate *t = &s->gates[k];
      for (uint8_t side = 0; side < 2; side++)
      {
        int32_t pu = side == 0 ? t->u - t->su : t->u + t->su, pv = side == 0 ? t->v - t->sv : t->v + t->sv;
        s_flagX[k * 2 + side] = (int16_t)(s->ox + ((pu - pv) >> 8));
        s_flagY[k * 2 + side] = (int16_t)(s->oy + ((pu + pv) >> 9));
      }
    }
  }
  for (uint8_t k = 0; k < s->gateCount; k++)
  {
    uint16_t tile = (uint16_t)(base + (k < s->next ? T_FLAG_DONE : k > s->next ? T_FLAG_WAIT : (g->frame & 16) ? T_FLAG_NEXT_B : T_FLAG_NEXT_A));
    for (uint8_t side = 0; side < 2 && n < max; side++)
    {
      int16_t x = s_flagX[k * 2 + side], y = s_flagY[k * 2 + side];
      if ((y > feet) != front) continue;
      n = (uint8_t)(n + sprite((uint8_t)(first + n), x - 1 - camX, y - 15 - camY, BM_SPRITE_TALL, 0, tile, false));
    }
  }
  return n;
}

void bmSkateStatus(const BmGame *g, BmSkateStatus *out)
{
  const Skate *s = &s_skate;
  memset(out, 0, sizeof(*out));
  if (!s->on || s->pPackData != g->pPack->pData || s->room != g->roomIndex) return;
  out->on = true;
  out->mode = s->mode;
  out->gates = s->next;
  out->gateCount = s->gateCount;
  out->u = s->u >> 8;
  out->v = s->v >> 8;
  int32_t a = s->vu < 0 ? -s->vu : s->vu, b = s->vv < 0 ? -s->vv : s->vv;
  out->speed = a > b ? a + b / 2 : b + a / 2;   // (near enough)
  out->heading = s->heading;
  out->bumps = s->bumps;
}
