// The skating minigame (src/world/skate.h, and its game: assets/mitsuki/pond/rink.ms) on the frozen pond of the cooked test level (the path
// to the pack as the first argument): the start, how the skates move, bouncing off the edge and
// a rock, a whole run through the gates to the result, skating again, leaving.
#include "attachments.h"
#include "device.h"
#include "figure.h"
#include "game.h"
#include "hal_host.h"
#include "physical_device.h"
#include "ppu.h"
#include "skate.h"
#include "test.h"
#include "video.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *s_data;
static uint32_t s_size;
static BmPack s_pack;
static BmGame s_game;

static uint8_t *readFile(const char *path, uint32_t *pSize)
{
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); return NULL; }
  fseek(f, 0, SEEK_END);
  *pSize = (uint32_t)ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *data = malloc(*pSize);
  if (fread(data, 1, *pSize, f) != *pSize) { fclose(f); free(data); return NULL; }
  fclose(f);
  return data;
}

static void startOnThePond(void)
{
  bmHalHostReset();
  BmDeviceHandle device = NULL;
  bmCreateDevice(bmGetPhysicalDevice(), &device);
  g_defaultDevice = device;
  bmPackOpen(&s_pack, s_data, s_size, true);
  bmGameStart(&s_game, &s_pack, "frozen_pond");
}

static void frames(int n, uint16_t keys)
{
  for (int i = 0; i < n; i++)
  {
    bmVideoWaitFrame();
    bmGameFrame(&s_game, keys);
  }
}

// The game on the ice (the room's attachment Rink, assets/mitsuki/pond/rink.ms): its phase.
enum { PH_OFF = 0, PH_READY, PH_COUNTDOWN, PH_RUN, PH_DONE, PH_LEAVING };

// What the engine's part tells (skate.h) and the script's variables (rink.ms, in their order:
// Phase, Clock, Best, Result: the medal and 4 for a new best).
typedef struct Seen
{
  int phase, gates, gateCount, medal;
  bool newBest;
  uint32_t frames, best;
  int32_t u, v, speed;
  uint8_t heading, mode;
  uint16_t bumps;
} Seen;

static Seen status(void)
{
  BmSkateStatus e;
  bmSkateStatus(&s_game, &e);
  Seen s = { 0 };
  s.gates = e.gates, s.gateCount = e.gateCount, s.u = e.u, s.v = e.v, s.speed = e.speed, s.heading = e.heading, s.mode = e.mode;
  s.bumps = e.bumps;
  const BmAttachments *t = &s_game.attachments;
  uint32_t rink = 2166136261u;
  for (const char *p = "Rink"; *p; p++) rink = (rink ^ (uint8_t)*p) * 16777619u;
  for (int slot = BM_ATTACH_ROOM_FIRST; e.on && slot < BM_ATTACH_SLOTS; slot++)
  {
    if (t->classKey[slot] != rink) continue;
    const int32_t *f = &t->fields[slot * BM_SCRIPT_MAX_FIELDS];
    s.phase = f[0], s.frames = (uint32_t)f[1], s.best = (uint32_t)f[2], s.medal = f[3] % 4, s.newBest = f[3] >= 4;
  }
  return s;
}

static bool flagOn(const char *name)
{
  uint32_t h = 2166136261u;
  for (const char *p = name; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  return bmInventoryCount(&s_game.inventory, h ^ 0x464C4147u) != 0;
}

// Through the countdown into the run.
static void startRun(void)
{
  frames(1, BM_KEY_A);
  frames(1, 0);
  for (int i = 0; i < 200 && status().phase == PH_COUNTDOWN; i++) frames(1, 0);
}

// --- A pilot: skates through the gates in order --------------------------------------------------

typedef struct Gate { int32_t u, v, nu, nv; } Gate;   // the middle (floor pixels), the way through (256: one)
static Gate s_gates[12];
static int s_gateCount;

// The gates from the room's objects, as the engine reads them (skate.c: the diamond's top corner
// is the SkateRink's point; floor (u, v) is room pixel (x + u - v, y + (u + v) / 2)).
static void readGates(void)
{
  int32_t ox = 0, oy = 0;
  BmObjectView o;
  for (uint16_t i = 0; bmGameObject(&s_game, i, &o); i++)
    if (strcmp(o.className, "SkateRink") == 0) ox = o.x, oy = o.y;
  s_gateCount = 0;
  for (int order = 1; order <= 12; order++)
    for (uint16_t i = 0; bmGameObject(&s_game, i, &o); i++)
    {
      const char *n = bmGameObjectProperty(&s_game, &o, "order");
      if (strcmp(o.className, "SkateGate") != 0 || n == NULL || atoi(n) != order) continue;
      const char *along = bmGameObjectProperty(&s_game, &o, "along");
      int32_t du = along[0] == 'v' ? 0 : along[0] == 'u' ? 256 : 181;
      int32_t dv = along[0] == 'u' ? 0 : along[0] == 'v' ? 256 : along[0] == 'y' ? 181 : -181;
      Gate *g = &s_gates[s_gateCount++];
      g->u = (o.y - oy) + (o.x - ox) / 2;
      g->v = (o.y - oy) - (o.x - ox) / 2;
      g->nu = -dv;
      g->nv = du;
    }
}

// The D-pad keys for a direction on the floor (an angle, 256 a turn: 0 along u).
static uint16_t keysFor(uint8_t angle)
{
  static const uint16_t keys[8] = {
    BM_KEY_DOWN | BM_KEY_RIGHT, BM_KEY_DOWN, BM_KEY_DOWN | BM_KEY_LEFT, BM_KEY_LEFT,
    BM_KEY_UP | BM_KEY_LEFT, BM_KEY_UP, BM_KEY_UP | BM_KEY_RIGHT, BM_KEY_RIGHT,
  };
  return keys[((angle + 16) & 255) / 32];
}

// One frame's keys: toward a point before the next gate on the skater's side of it, then on
// through it; against the speed that does not go there (steering is pushing where one wants to
// be going); braking when coming in too fast.
static uint16_t pilot(int32_t *pLastU, int32_t *pLastV)
{
  Seen s = status();
  int32_t vu = (s.u - *pLastU) * 256, vv = (s.v - *pLastV) * 256;   // fix, a frame
  *pLastU = s.u;
  *pLastV = s.v;
  if (s.gates >= s_gateCount) return 0;
  const Gate *g = &s_gates[s.gates];
  int32_t side = (s.u - g->u) * g->nu + (s.v - g->v) * g->nv;
  int32_t sign = side >= 0 ? 1 : -1;
  // Before the gate (on this side) while far from its line, else through it.
  int32_t ahead = (side < 0 ? -side : side) / 256 > 14 ? 14 : -30;
  int32_t tu = g->u + g->nu * sign * ahead / 256, tv = g->v + g->nv * sign * ahead / 256;
  int32_t du = (tu - s.u) * 256, dv = (tv - s.v) * 256;
  int32_t dist = abs(du) > abs(dv) ? abs(du) + abs(dv) / 2 : abs(dv) + abs(du) / 2;
  // The speed wanted: toward the target, slower near it.
  int32_t want = dist / 24 < 120 ? 120 : dist / 24 > 420 ? 420 : dist / 24;
  int32_t su = dist != 0 ? (int32_t)((int64_t)du * want / dist) - vu : 0, sv = dist != 0 ? (int32_t)((int64_t)dv * want / dist) - vv : 0;
  uint16_t keys = keysFor(bmAngleOf(su, sv));
  int32_t speed = abs(vu) > abs(vv) ? abs(vu) + abs(vv) / 2 : abs(vv) + abs(vu) / 2;
  if (speed > want + 160) keys |= BM_KEY_B;
  return keys;
}

// Plays a run to its end; returns the frames it took (0: not finished in a minute and a half).
static uint32_t playRun(void)
{
  int32_t lastU = status().u, lastV = status().v;
  for (int i = 0; i < 90 * 60; i++)
  {
    frames(1, pilot(&lastU, &lastV));
    if (status().phase != PH_RUN) return status().frames;
  }
  return 0;
}

// --- The tests -----------------------------------------------------------------------------------

// The pond is a rink: the player stands at the start, the gates wait; nothing moves until A, and
// the countdown takes two seconds. The waltz plays; the minigame's box takes the place of the
// player's health and mana.
static void testTheStart(void)
{
  startOnThePond();
  frames(2, 0);
  Seen s = status();
  TEST_ASSERT(strcmp(bmGameRoomId(&s_game), "frozen_pond") == 0);
  TEST_ASSERT(s.phase == PH_READY && s.gates == 0 && s.gateCount == 8 && s.frames == 0);
  TEST_ASSERT(s_game.sound.players[0].playing && strcmp(bmPackString(&s_pack, s_game.sound.players[0].nameId), "ice_waltz") == 0);
  TEST_ASSERT(s_game.hudHidden);
  int32_t u = s.u, v = s.v;
  // Not a walk: the player stands where the skater is, and the D-pad does nothing yet.
  frames(30, BM_KEY_UP);
  TEST_ASSERT(status().u == u && status().v == v && status().phase == PH_READY);
  int32_t ox = 288, oy = 72;   // the rink's top corner (tools/make_pond.py)
  TEST_ASSERT(BM_FIX_INT(s_game.player.x) == ox + u - v && BM_FIX_INT(s_game.player.y) == oy + (u + v) / 2);
  startRun();
  TEST_ASSERT(status().phase == PH_RUN && status().frames <= 1);
  TEST_ASSERT(s_game.frame >= 2 + 30 + 120);
}

// Pushing on speeds the skater up the way they face; let go, the ice keeps most of the speed;
// braking stops them soon. Turning around takes time: going on the old way meanwhile.
static void testTheSkates(void)
{
  startOnThePond();
  frames(1, 0);
  startRun();
  Seen s0 = status();
  frames(40, BM_KEY_UP);   // up the screen: along -u and -v
  Seen s1 = status();
  TEST_ASSERT(s1.u < s0.u - 10 && s1.v < s0.v - 10);
  TEST_ASSERT(s1.speed > 256);
  // Gliding: after half a second still most of the speed.
  frames(30, 0);
  Seen s2 = status();
  TEST_ASSERT(s2.speed > s1.speed * 3 / 4 && s2.u < s1.u && s2.v < s1.v);
  // Turning back down: a few frames later the heading has not come round, the skater still
  // goes up.
  frames(6, BM_KEY_DOWN);
  Seen s3 = status();
  uint8_t turned = (uint8_t)(s3.heading - s2.heading);
  TEST_ASSERT(turned != 0 && turned != 128);
  TEST_ASSERT(s3.u < s2.u && s3.v < s2.v);
  // Braking: soon (nearly) standing.
  frames(40, BM_KEY_B);
  TEST_ASSERT(status().speed < 32);
  // A kick: a burst of speed and a hop (the figure jumps).
  int32_t before = status().speed;
  frames(1, BM_KEY_A);
  frames(3, 0);
  TEST_ASSERT(status().speed > before + 100);
  TEST_ASSERT(!s_game.player.onGround);
  frames(20, 0);
  TEST_ASSERT(s_game.player.onGround);
}

// The rink's edge and its rocks bounce the skater off.
static void testBouncing(void)
{
  startOnThePond();
  frames(1, 0);
  startRun();
  // Down-right: along +u, to the front right edge.
  for (int i = 0; i < 400 && status().bumps == 0; i++) frames(1, BM_KEY_DOWN | BM_KEY_RIGHT);
  Seen s = status();
  TEST_ASSERT(s.bumps >= 1);
  TEST_ASSERT(s.u <= 240 - 4 && s.u > 200);
  frames(4, 0);
  TEST_ASSERT(status().u < s.u);   // back off the edge
  // The rock in the middle (room pixels 292, 160: floor 90, 86): from below it, straight up.
  startOnThePond();
  frames(1, 0);
  startRun();
  uint16_t bumps = status().bumps;
  for (int i = 0; i < 300 && status().bumps == bumps; i++) frames(1, BM_KEY_UP);
  s = status();
  TEST_ASSERT(s.bumps > bumps);
  int32_t du = s.u - 90, dv = s.v - 86;
  TEST_ASSERT(du * du + dv * dv <= 17 * 17);   // at the rock (its radius 10 and the skater's 4)
  TEST_ASSERT(du * du + dv * dv >= 13 * 13);   // not in it
}

// A whole run: through the eight gates in order; the result shows the time, it is the best,
// a medal, and the story hears of it (the flag PondSkated). A skates again (the best kept),
// Select during a run starts again, B at the start leaves for the riverside.
static void testARunToTheEnd(void)
{
  startOnThePond();
  frames(1, 0);
  readGates();
  TEST_ASSERT(s_gateCount == 8);
  TEST_ASSERT(!flagOn("PondSkated"));
  startRun();
  uint32_t time = playRun();
  Seen s = status();
  printf("    a run of %u.%u s, %u bumps, medal %u\n", (unsigned)(time / 60), (unsigned)(time % 60 / 6), (unsigned)s.bumps,
         (unsigned)s.medal);
  TEST_ASSERT(time != 0);
  TEST_ASSERT(s.phase == PH_DONE && s.gates == 8);
  TEST_ASSERT(s.best == time && !s.newBest && s.medal >= 1 && s.medal <= 3);
  TEST_ASSERT(flagOn("PondSkated"));
  // The clock stopped; the result waits for A or B.
  frames(60, 0);
  TEST_ASSERT(status().frames == time && status().phase == PH_DONE);
  // Again: straight into the countdown, the best time kept.
  frames(1, BM_KEY_A);
  frames(1, 0);
  TEST_ASSERT(status().phase == PH_COUNTDOWN && status().gates == 0 && status().best == time);
  for (int i = 0; i < 200 && status().phase == PH_COUNTDOWN; i++) frames(1, 0);
  // Select during a run: back to the start.
  frames(30, BM_KEY_UP);
  frames(1, BM_KEY_SELECT);
  frames(1, 0);
  TEST_ASSERT(status().phase == PH_READY && status().frames == 0);
  // B leaves: a teleport to the riverside, where the player walks again.
  frames(1, BM_KEY_B);
  frames(80, 0);
  TEST_ASSERT(strcmp(bmGameRoomId(&s_game), "riverside") == 0);
  TEST_ASSERT(status().phase == PH_OFF && !s_game.hudHidden);
  int32_t x = BM_FIX_INT(s_game.player.x);
  frames(30, BM_KEY_LEFT);
  TEST_ASSERT(BM_FIX_INT(s_game.player.x) < x - 20 && s_game.player.onGround);
  // The best time stays in the save game's store: back on the pond, it is there.
  bmGameMovePlayer(&s_game, (uint32_t)bmGameFindRoom(&s_pack, "frozen_pond"), 288, 286);
  frames(2, 0);
  TEST_ASSERT(status().phase == PH_READY && status().best == time);
}

// --- Who skates ----------------------------------------------------------------------------------

static uint16_t stringId(const char *text)
{
  for (uint32_t id = 0; id < 0xFFFF; id++)
  {
    const char *s = bmPackString(&s_pack, (uint16_t)id);
    if (s == NULL) break;
    if (strcmp(s, text) == 0) return (uint16_t)id;
  }
  return 0xFFFF;
}

// The hardware sprites drawn from the sheet `name`'s tiles: how many, how many mirrored, and the
// first one's tile (which picture it is).
static int piecesOf(const char *name, int *pMirrored, int *pTile)
{
  int8_t k = bmGameSheetFind(&s_game, 0xFFFF, name);
  const BmPpuState *ppu = bmHalHostGetPpu();
  int n = 0;
  *pMirrored = 0;
  *pTile = -1;
  for (int i = 0; k >= 0 && s_game.sheetTile[k] != BM_GAME_NO_TILES && i < 128; i++)
  {
    uint16_t a0 = ppu->oam[i * 4], a1 = ppu->oam[i * 4 + 1], tile = ppu->oam[i * 4 + 2] & 0x3FF;
    if ((a0 & 0x300) == 0x200 || tile < s_game.sheetTile[k] || tile >= s_game.sheetTile[k] + s_game.sheets[k].tileCount) continue;
    if (*pTile < 0) *pTile = tile;
    n++;
    *pMirrored += (a1 & 0x1000) != 0;
  }
  return n;
}

// Mitsuki skates as herself: her skating sprite (assets/mitsuki/pond/skater.py, from her 3D
// model) in place of her walking figure, turned the way she skates (going left: the sprite
// drawn to the right mirrored), pushing off, gliding, braking and hopping each a picture of its
// own. A character without a skating sprite (the hero) skates as his figure.
static void testMitsukiSkates(void)
{
  startOnThePond();
  frames(1, 0);
  TEST_ASSERT(bmGameSetCharacter(&s_game, stringId("player_mitsuki")));
  frames(2, 0);
  int mirrored, tile, legsMirrored, legsTile;
  TEST_ASSERT(piecesOf("mitsuki_skate", &mirrored, &tile) >= 1);
  TEST_ASSERT(piecesOf("mitsuki_legs", &legsMirrored, &legsTile) == 0);   // (not her walking figure)
  int standing = tile;
  startRun();
  // Left along the screen (heading 96: mirrored), pushing off: a stride (right foot, glide, left
  // foot, glide: three pictures in 40 frames).
  frames(30, BM_KEY_LEFT);
  int n = piecesOf("mitsuki_skate", &mirrored, &tile);
  TEST_ASSERT(n >= 1 && mirrored == n);
  int stride[3] = { tile, -1, -1 }, seen = 1;
  for (int i = 0; i < 40; i++)
  {
    frames(1, BM_KEY_LEFT);
    piecesOf("mitsuki_skate", &mirrored, &tile);
    if (seen < 3 && tile != stride[0] && tile != stride[1]) stride[seen++] = tile;
  }
  TEST_ASSERT(seen == 3);
  // Right: not mirrored.
  for (int i = 0; i < 60 && status().heading != 224; i++) frames(1, BM_KEY_RIGHT);
  frames(10, BM_KEY_RIGHT);
  n = piecesOf("mitsuki_skate", &mirrored, &tile);
  TEST_ASSERT(status().heading == 224 && n >= 1 && mirrored == 0);
  // Gliding (let go), braking (B) and a kick's hop: each its own picture.
  frames(2, 0);
  piecesOf("mitsuki_skate", &mirrored, &tile);
  int gliding = tile;
  frames(2, BM_KEY_B);
  piecesOf("mitsuki_skate", &mirrored, &tile);
  int braking = tile;
  for (int i = 0; i < 40 && status().speed > 20; i++) frames(1, BM_KEY_B);
  frames(1, BM_KEY_A);
  frames(2, 0);
  piecesOf("mitsuki_skate", &mirrored, &tile);
  int hopping = tile;
  TEST_ASSERT(gliding != braking && gliding != hopping && braking != hopping && standing != braking);
  // The hero has no skating sprite: his figure.
  TEST_ASSERT(bmGameSetCharacter(&s_game, stringId("player")));
  frames(2, 0);
  TEST_ASSERT(piecesOf("mitsuki_skate", &mirrored, &tile) == 0 && piecesOf("player_legs", &legsMirrored, &legsTile) >= 1);
}

int main(int argc, char **argv)
{
  if (argc < 2)
  {
    fprintf(stderr, "usage: test_skate <pack>\n");
    return 2;
  }
  s_data = readFile(argv[1], &s_size);
  if (s_data == NULL) return 1;
  RUN_TEST(testTheStart);
  RUN_TEST(testTheSkates);
  RUN_TEST(testBouncing);
  RUN_TEST(testARunToTheEnd);
  RUN_TEST(testMitsukiSkates);
  free(s_data);
  return TEST_RESULT();
}
