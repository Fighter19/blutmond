/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */
#include "light.h"

#include <stddef.h>
#include <string.h>

#include "game.h"
#include "hal.h"
#include "ppu.h"
#include "ui.h"
#include "video.h"

#define LITE_HEAD 20

// The kernels below run from ROM: IWRAM has no room for them in every image (the native
// script slot takes it), and from ROM a lit room costs about a sixth of a GBA frame.
#define LIGHT_KERNEL

// Sprite lighting in 16 bits (below): the SNES's processor multiplies 32-bit values slowly.
#ifndef BM_LIGHT_NARROW
#ifdef BM_PLATFORM_SNES
#define BM_LIGHT_NARROW 1
#else
#define BM_LIGHT_NARROW 0
#endif
#endif

// A figure is lit again (and its shadow looked for) when it moves to another square of this
// many pixels (as a power of 2): 4 pixels, on the SNES 8, which halves how often a walking
// figure is lit; the light changes little over either.
#define PLACE_SHIFT (BM_LIGHT_NARROW ? 3 : 2)

#if !BM_LIGHT_NARROW
static uint32_t isqrt(uint32_t v)
{
  uint32_t r = 0, bit = (uint32_t)1 << 30;
  while (bit > v) bit >>= 2;
  while (bit != 0)
  {
    if (v >= r + bit)
    {
      v -= r + bit;
      r = (r >> 1) + bit;
    }
    else
    {
      r >>= 1;
    }
    bit >>= 2;
  }
  return r;
}
#endif

// -256..256 from a step of the noise.
static int32_t noiseAt(uint32_t k)
{
  uint32_t h = k * 2654435761u;
  h ^= h >> 15;
  h *= 2246822519u;
  h ^= h >> 13;
  return (int32_t)((h >> 8) & 511) - 256;
}

// Smoothed value noise: steps of `speed` frames, eased between them.
static int32_t smoothNoise(uint32_t frame, uint32_t speed, uint32_t seed)
{
  if (speed == 0) speed = 1;
  uint32_t k = frame / speed, t = frame % speed;
  int32_t a = noiseAt(k + seed), b = noiseAt(k + 1 + seed);
  int32_t s = (int32_t)(t * 256 / speed);
  s = s * s * (768 - 2 * s) / 65536;   // smoothstep, 0..256
  return a + (b - a) * s / 256;
}

int32_t bmLightIntensity(const BmLight *l, uint32_t frame)
{
  int32_t base = (int32_t)l->intensity * 4;   // /64 to /256
  if (l->flicker == 0) return base;
  int32_t n = (smoothNoise(frame, l->flickerSpeed, 0) * 4 + smoothNoise(frame, (l->flickerSpeed + 1) / 2, 7919)) / 5;
  return base + base * (int32_t)l->flicker / 255 * n / 256;
}

// Layer mode: per region bank and normal, how much it faces the light (4096 = 1.0).
static int16_t s_faces[15][15] BM_EWRAM_BSS;

// Palette mode: the room's banks per intensity step (presentPalette).
static uint16_t s_paletteCache[BM_LIGHT_CACHE_STEPS][16 * 16] BM_EWRAM_BSS __attribute__((aligned(4)));   // (aligned: written a word at a time)

// The last shadow rays, by where they started (in 4 pixel steps) and the light: a figure that
// stays put (or moves within 4 pixels) does not cast its rays again.
#define RAY_CACHE 8
static struct { int16_t x, y; uint8_t source, shadowed, used; } s_rays[RAY_CACHE] BM_EWRAM_BSS;
static uint8_t s_rayNext BM_EWRAM_BSS;
static bool s_weightTable BM_EWRAM_BSS;   // line table slot 0 holds a hybrid light's weights
static bool s_uiWindows BM_EWRAM_BSS;     // windows 0 and 1 keep the light layer from behind the UI
#if BM_LIGHT_EXPERIMENTAL
static uint16_t s_weights[BM_HAL_SCREEN_HEIGHT] BM_EWRAM_BSS;   // that table
static int32_t s_builtRow BM_EWRAM_BSS, s_builtScale BM_EWRAM_BSS;   // what it was built for (-1: nothing)
#endif

// With the colour correction on (video.h): the room's colours and the sprite banks' mixed once
// (bmColorCorrectMix), so that every frame only the curve goes over what was lit.
static uint8_t s_roomMixed[16 * 32] BM_EWRAM_BSS;
static uint8_t s_objMixed[BM_GAME_BANKS][32] BM_EWRAM_BSS;
static uint8_t s_objMixedSheet[BM_GAME_BANKS] BM_EWRAM_BSS, s_objMixedPalette[BM_GAME_BANKS] BM_EWRAM_BSS;   // for (0xFF: none)

static void mixColours(uint8_t *out, const uint8_t *src, uint32_t count, const BmColorCorrection *c)
{
  for (uint32_t i = 0; i < count; i++)
  {
    uint16_t m = bmColorCorrectMix(c, (uint16_t)(src[i * 2] | src[i * 2 + 1] << 8));
    out[i * 2] = (uint8_t)m;
    out[i * 2 + 1] = (uint8_t)(m >> 8);
  }
}


uint32_t bm_light_banks BM_EWRAM_BSS;   // sprite banks lit in the last frame (tests read it)

void bmLightGlow(BmGame *g, int32_t percent)
{
  BmLight *l = &g->light;
  int32_t v = percent * 255 / 100;
  uint8_t glow = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
  if (l->mode == BM_LIGHT_NONE || glow == l->glow) return;
  l->glow = glow;
  l->fresh = true;
}

void bmLightSet(BmGame *g, int32_t colour, int32_t intensity, int32_t ambient)
{
  BmLight *l = &g->light;
  if (l->mode == BM_LIGHT_NONE) return;
  int32_t i = intensity * 64 / 100, a = ambient * 255 / 100;
  uint8_t r = (uint8_t)((colour >> 19) & 31), gr = (uint8_t)((colour >> 11) & 31), b = (uint8_t)((colour >> 3) & 31);
  uint8_t in = (uint8_t)(i < 0 ? 0 : i > 255 ? 255 : i), am = (uint8_t)(a < 0 ? 0 : a > 255 ? 255 : a);
  if (r == l->red && gr == l->green && b == l->blue && in == l->intensity && am == l->ambient) return;
  l->red = r;
  l->green = gr;
  l->blue = b;
  l->intensity = in;
  l->ambient = am;
  l->fresh = true;   // shaded anew, every bank and the sprites
}

bool bmLightOn(const BmGame *g)
{
  return g->light.mode != BM_LIGHT_NONE;
}

// The sprite banks' own colours again (after a lit room).
static void restoreSprites(BmGame *g)
{
  for (uint8_t b = 0; b < BM_GAME_BANKS; b++)
    if (g->bankSheet[b] != 0xFF) bmSpriteSheetLoadPalette(&g->sheets[g->bankSheet[b]], g->bankPalette[b], b);
}

void bmLightEnterRoom(BmGame *g)
{
  BmLight *l = &g->light;
  bool wasLit = l->wasLit;
  memset(l, 0, sizeof(*l));
  l->layerBg = 0xFF;
  l->wasLit = wasLit;
  bmUiSetLightLayer(-1);
  bmUiSetLightWeight(16, true);
  bmVideoSetPaletteStream(0, 0, NULL);
  if (s_weightTable) bmVideoSetLineTable(0, 0, NULL);   // the last room's weights per line
  if (s_uiWindows) bmWindowEnable(0);
  s_uiWindows = false;
  s_weightTable = false;
#if BM_LIGHT_EXPERIMENTAL
  s_builtRow = -1;
#endif
  memset(s_rays, 0, sizeof(s_rays));   // another room's collision
  uint32_t size = 0;
  const uint8_t *p = g->room.liteChunk != 0 ? bmPackChunkData(g->pPack, g->room.liteChunk, &size) : NULL;
  if (p == NULL || size < LITE_HEAD || (p[0] != BM_LIGHT_PALETTE && p[0] != BM_LIGHT_LAYER))
  {
    if (l->wasLit) restoreSprites(g);
    l->wasLit = false;
    return;
  }
  l->mode = p[0];
  l->pLite = p;
  l->liteSize = size;
  l->levels = p[1];
  l->firstBank = p[2];
  l->bankCount = p[3];
  l->x = (int16_t)bmRead16(p + 4);
  l->y = (int16_t)bmRead16(p + 6);
  l->radius = p[8];
  l->height = p[9];
  uint16_t c = bmRead16(p + 10);
  l->red = c & 31;
  l->green = (c >> 5) & 31;
  l->blue = (c >> 10) & 31;
  l->ambient = p[12];
  l->glow = 255;   // switched glowing colours (glow_switch) on until set_glow says otherwise
  l->flicker = p[13];
  l->flickerSpeed = p[14];
  l->intensity = p[15];
  l->gain = p[16];
  l->shadows = p[17];
  // More lights (flickering with the first): their places at the chunk's end.
  l->sourceCount = 1;
  l->sx[0] = l->x;
  l->sy[0] = l->y;
  for (uint8_t k = 0; k < p[18] && l->sourceCount < BM_LIGHT_MAX_SOURCES && size >= LITE_HEAD + (uint32_t)p[18] * 4; k++)
  {
    const uint8_t *q = p + size - (uint32_t)(p[18] - k) * 4;
    l->sx[l->sourceCount] = (int16_t)bmRead16(q);
    l->sy[l->sourceCount++] = (int16_t)bmRead16(q + 2);
  }
  if (l->mode == BM_LIGHT_PALETTE)
  {
    // Bit 7 of the count: each level's light follows the levels (u8, 255 = 1.0); else even steps.
    bool curve = (l->levels & 0x80) != 0;
    l->levels &= 0x7F;
    uint32_t need = LITE_HEAD + (uint32_t)l->bankCount * 16 + (curve ? l->levels : 0);
    if (l->levels < 2 || l->levels > 16 || l->bankCount > 16 || size < need) l->mode = BM_LIGHT_NONE;
    l->pLevelLight = curve ? p + LITE_HEAD + (uint32_t)l->bankCount * 16 : NULL;
    // The banks with lit colours (the others are set once); a level out of range: not lit.
    for (uint32_t i = 0; l->mode != BM_LIGHT_NONE && i < (uint32_t)l->bankCount * 16; i++)
    {
      uint8_t k = p[LITE_HEAD + i];
      // `levels` itself: emissive, as drawn; + 1 with the light's flicker; + 2 as set_glow says.
      if (k > l->levels + 2) l->mode = BM_LIGHT_NONE;
      else if (k != 0) l->litBanks |= (uint16_t)(1u << (i / 16));
    }
  }
  else
  {
    // Bit 7 of the count: the values are fitted levels of light (15 per bank) instead of
    // normals; bit 6: the light is streamed (rows of colours after the head).
    l->fitted = (l->levels & 0x80) != 0;
    l->hybrid = (l->levels & 0x20) != 0;   // bit 5: some banks streamed, the others fixed
    l->stream = (l->levels & 0x60) != 0;
    l->normalCount = l->levels & 0x1F;
#if !BM_LIGHT_EXPERIMENTAL
    // Normals, streamed and hybrid light layers are not built in (BM_LIGHT_EXPERIMENTAL): such a
    // room is not lit.
    if (l->stream || !l->fitted) l->mode = BM_LIGHT_NONE;
#endif
    uint32_t need = l->fitted ? LITE_HEAD + (uint32_t)l->bankCount * 30 : LITE_HEAD + 60 + (uint32_t)l->bankCount * 8;
#if BM_LIGHT_EXPERIMENTAL
    if (l->stream && size >= LITE_HEAD + 8)
    {
      l->streamRows = bmRead16(p + LITE_HEAD);
      l->streamStride = bmRead16(p + LITE_HEAD + 2);
      l->pStream = (const uint16_t *)(const void *)(p + LITE_HEAD + 8);
      l->fixedBanks = l->hybrid ? (uint8_t)bmRead16(p + LITE_HEAD + 6) : 0;
      need = LITE_HEAD + 8 + (uint32_t)l->streamRows * l->streamStride * 2 + (uint32_t)l->fixedBanks * 32 + (l->hybrid ? l->streamRows : 0);
      l->pFixed = (const uint8_t *)l->pStream + (uint32_t)l->streamRows * l->streamStride * 2;
      l->pWeights = l->pFixed + (uint32_t)l->fixedBanks * 32;
      if (l->streamStride + (uint32_t)l->fixedBanks * 16 != (uint32_t)l->bankCount * 16 || l->streamRows < BM_HAL_SCREEN_HEIGHT + 1 ||
          ((uintptr_t)l->pStream & 1))
        need = 0xFFFFFFFFu;
    }
#endif
    if (l->normalCount > 15 || l->bankCount == 0 || l->firstBank + l->bankCount > 15 || size < need) l->mode = BM_LIGHT_NONE;
    for (uint8_t i = 0; i < g->room.layerCount; i++)
      if (g->room.layers[i].role == BM_ROOM_ROLE_LIGHT) l->layerBg = g->room.layers[i].bg;
    if (l->layerBg == 0xFF) l->mode = BM_LIGHT_NONE;
  }
  if (l->mode == BM_LIGHT_NONE)
  {
    if (wasLit) restoreSprites(g);
    l->wasLit = false;
    return;
  }
  {
    uint32_t palSize = 0;
    const uint8_t *pal = bmPackChunkData(g->pPack, g->room.paletteChunk, &palSize);
    if (pal == NULL || palSize < 4 || palSize < 4u + pal[2] * 32u) l->mode = BM_LIGHT_NONE;
    else
    {
      l->pPalette = pal + 4;
      l->paletteFirst = pal[1];
      l->paletteBanks = pal[2];
    }
  }
  if (l->mode == BM_LIGHT_LAYER && l->stream)
  {
    // Nothing to work out: the rows are streamed as they are.
  }
  else if (l->mode == BM_LIGHT_LAYER && l->fitted)
  {
    // The levels as they are (4096 = 1.0).
    for (uint8_t r = 0; r < l->bankCount; r++)
      for (uint8_t n = 0; n < 15; n++) s_faces[r][n] = (int16_t)bmRead16(p + LITE_HEAD + (r * 15 + n) * 2);
  }
#if BM_LIGHT_EXPERIMENTAL
  else if (l->mode == BM_LIGHT_LAYER)
  {
    // Per region and normal how much it faces the light (constant: only the strength changes).
    const int8_t *normals = (const int8_t *)(p + LITE_HEAD);
    const uint8_t *regions = p + LITE_HEAD + 60;
    for (uint8_t r = 0; r < l->bankCount; r++)
    {
      int32_t fx = (int16_t)bmRead16(regions + r * 8), fy = (int16_t)bmRead16(regions + r * 8 + 2), fz = (int16_t)bmRead16(regions + r * 8 + 4);
      for (uint8_t n = 0; n < 15; n++)
      {
        const int8_t *v = normals + n * 4;
        int32_t d = n < l->normalCount ? (v[0] * fx + v[1] * fy + v[2] * fz) >> 7 : 0;   // 4096 = 1.0 (127 taken as 128)
        s_faces[r][n] = (int16_t)(d < 0 ? 0 : d > 32767 ? 32767 : d);
      }
    }
  }
#endif
  if (l->mode == BM_LIGHT_NONE)
  {
    if (wasLit) restoreSprites(g);
    l->wasLit = false;
    return;
  }
  l->wasLit = true;
  l->fresh = true;
  l->shownStep = -1;
  bmLightPresent(g);
}

static int32_t clamp256(int32_t v)
{
  return v < 0 ? 0 : v > 256 ? 256 : v;
}

// --- Kernels: one bank of 16 colours each, run every frame (on the GBA from IWRAM, in ARM code;
// they divide nothing).

// Palette mode: each colour (little endian in `src`) × the factors of its level (256 = 1.0, at
// most 256, so no channel passes 31).
// `k`: the colour correction's curve over each channel (NULL: none); always inlined, so the
// kernels without it are what they were.
static inline __attribute__((always_inline)) void shadeLevelsWith(uint16_t *out, const uint8_t *src, const uint8_t *levels, const int16_t *fac,
                                                                  const uint8_t *k)
{
  for (int32_t i = 0; i < 16; i++)
  {
    uint32_t c = (uint32_t)src[i * 2] | (uint32_t)src[i * 2 + 1] << 8;
    const int16_t *f = fac + levels[i] * 3;
    uint32_t r = ((c & 31) * (uint32_t)f[0] + 128) >> 8;
    uint32_t gr = (((c >> 5) & 31) * (uint32_t)f[1] + 128) >> 8;
    uint32_t b = (((c >> 10) & 31) * (uint32_t)f[2] + 128) >> 8;
    if (k != NULL) r = k[r], gr = k[gr], b = k[b];
    out[i] = (uint16_t)(r | gr << 5 | b << 10);
  }
}

static void LIGHT_KERNEL shadeLevels(uint16_t *out, const uint8_t *src, const uint8_t *levels, const int16_t *fac)
{
  shadeLevelsWith(out, src, levels, fac, NULL);
}

static void LIGHT_KERNEL shadeLevelsCurved(uint16_t *out, const uint8_t *src, const uint8_t *levels, const int16_t *fac, const uint8_t *k)
{
  shadeLevelsWith(out, src, levels, fac, k);
}

// Layer mode: per normal the light added in a region, `faces` how much each normal faces it
// (4096 = 1.0); `cr`, `cg`, `cb` the light's colour × its strength (31 × 256 = full).
static void LIGHT_KERNEL regionBank(uint16_t *out, const int16_t *faces, int32_t cr, int32_t cg, int32_t cb)
{
  out[0] = 0;
  for (int32_t n = 0; n < 15; n++)
  {
    int32_t d = faces[n];
    int32_t r = ((d * cr >> 12) + 128) >> 8, gr = ((d * cg >> 12) + 128) >> 8, b = ((d * cb >> 12) + 128) >> 8;
    out[n + 1] = (uint16_t)((r > 31 ? 31 : r) | (gr > 31 ? 31 : gr) << 5 | (b > 31 ? 31 : b) << 10);
  }
}

#if !BM_LIGHT_NARROW
// A sprite bank's light in two parts: what depends on where the figure is and how it is drawn
// (each slot's N·L and highlight per light, LitGeom: two square roots and four divisions a
// light, the products of every slot), kept per bank; and the colours from those and the
// lights' strength (litShade). A flickering light changes only the strength: a figure standing
// is lit again from what was kept.
typedef struct LitGeom
{
  int32_t x, y;                  // the figure's middle it was found for
  uint8_t sheet, palette;        // the bank's sheet and palette (0xFF: nothing kept)
  uint8_t flip;                  // bit 0 mirrored, bit 1 upside down
  uint8_t sources;               // bit k: light k reaches the figure (its terms below)
  int16_t nl[BM_LIGHT_MAX_SOURCES][16];   // max(0, N·L) per slot, 256 = 1.0
  int16_t sp[BM_LIGHT_MAX_SOURCES][16];   // a shiny slot's highlight (N·H)^8 before the strength; 0: none
  // The bank's colours as shaded from these, for the intensities a flickering light is shown at
  // (presentSprites: its steps), the intensity each was for (-1: none).
  int16_t shadedNow[BM_LIGHT_CACHE_STEPS];
  uint8_t shadedNext;
  uint16_t shaded[BM_LIGHT_CACHE_STEPS][16] __attribute__((aligned(4)));
} LitGeom;

static LitGeom s_geom[BM_GAME_BANKS] BM_EWRAM_BSS;

// Per slot N·L and the highlight, for the lights in `sources`. `normals` NULL: every slot faces
// the viewer.
static void litGeom(LitGeom *pGeom, const BmLight *l, const uint8_t *normals, int32_t x, int32_t y, bool mirrored, bool upsideDown,
                    uint8_t sources)
{
  for (uint8_t k = 0; k < l->sourceCount; k++)
  {
    if (!(sources & (1u << k))) continue;
    int32_t dx = mirrored ? x - l->sx[k] : l->sx[k] - x, dy = upsideDown ? y - l->sy[k] : l->sy[k] - y, dz = l->height;
    int32_t len = (int32_t)isqrt((uint32_t)(dx * dx + dy * dy + dz * dz));
    int32_t inv = 65536 / (len == 0 ? 1 : len);
    int32_t hx = dx * inv >> 8, hy = dy * inv >> 8, hz = (dz * inv >> 8) + 256;
    int32_t hl = (int32_t)isqrt((uint32_t)(hx * hx + hy * hy + hz * hz));
    int32_t invH = 65536 / (hl == 0 ? 1 : hl);
    pGeom->nl[k][0] = pGeom->sp[k][0] = 0;
    for (int32_t i = 1; i < 16; i++)
    {
      int32_t nx = 0, ny = 0, nz = 127, flags = 0;
      if (normals != NULL)
      {
        nx = (int8_t)normals[i * 4];
        ny = (int8_t)normals[i * 4 + 1];
        nz = (int8_t)normals[i * 4 + 2];
        flags = normals[i * 4 + 3];
      }
      int32_t nl = (nx * dx + ny * dy + nz * dz) * inv >> 15;   // 256 = 1.0
      pGeom->nl[k][i] = (int16_t)(nl > 0 ? nl : 0);
      int32_t sp = 0;
      if (flags & BM_SPRITE_SLOT_SHINY)
      {
        int32_t nh = (nx * hx + ny * hy + nz * hz) * invH >> 15;   // 256 = 1.0
        if (nh > 0)
        {
          sp = nh;
          for (int32_t e = 0; e < 3; e++) sp = sp * sp >> 8;   // ^8
        }
      }
      pGeom->sp[k][i] = (int16_t)sp;
    }
  }
}

// A sprite bank: per slot albedo × (ambient + light × max(0, N·L)), shiny slots a highlight,
// emissive ones as drawn; `strength[k]`: light k reaching the figure (256 = 1.0). `k` the colour
// correction's curve, or NULL.
static void LIGHT_KERNEL litShade(uint16_t *out, const uint8_t *pal, const uint8_t *normals, const LitGeom *pGeom, const BmLight *l,
                                  const int32_t *strength, const int32_t *pColour, const uint8_t *curve)
{
  int32_t lr = pColour[0], lg = pColour[1], lb = pColour[2];   // the light's colour, 256 = full
  out[0] = 0;
  for (int32_t i = 1; i < 16; i++)
  {
    uint32_t c = (uint32_t)pal[i * 2] | (uint32_t)pal[i * 2 + 1] << 8;
    int32_t flags = normals != NULL ? normals[i * 4 + 3] : 0;
    if (flags & BM_SPRITE_SLOT_EMISSIVE)
    {
      out[i] = (uint16_t)(curve != NULL ? (uint32_t)(curve[c & 31] | curve[(c >> 5) & 31] << 5 | curve[(c >> 10) & 31] << 10) : c);
      continue;
    }
    int32_t t = 0;
    for (uint8_t k = 0; k < l->sourceCount; k++)
      if (pGeom->sources & (1u << k)) t += pGeom->nl[k][i] * strength[k] >> 8;
    int32_t fr = l->ambient + (t * lr >> 8), fg = l->ambient + (t * lg >> 8), fb = l->ambient + (t * lb >> 8);
    fr = fr > 256 ? 256 : fr;
    fg = fg > 256 ? 256 : fg;
    fb = fb > 256 ? 256 : fb;
    int32_t r = (int32_t)(((c & 31) * (uint32_t)fr + 128) >> 8), gr = (int32_t)((((c >> 5) & 31) * (uint32_t)fg + 128) >> 8),
            b = (int32_t)((((c >> 10) & 31) * (uint32_t)fb + 128) >> 8);
    if (flags & BM_SPRITE_SLOT_SHINY)
      for (uint8_t k = 0; k < l->sourceCount; k++)
      {
        if (!(pGeom->sources & (1u << k))) continue;
        int32_t sp = pGeom->sp[k][i] * strength[k] >> 8;
        r += l->red * sp >> 8;
        gr += l->green * sp >> 8;
        b += l->blue * sp >> 8;
      }
    r = r > 31 ? 31 : r;
    gr = gr > 31 ? 31 : gr;
    b = b > 31 ? 31 : b;
    if (curve != NULL) r = curve[r], gr = curve[gr], b = curve[b];
    out[i] = (uint16_t)(r | gr << 5 | b << 10);
  }
}
#endif

// The same in 16 bits (BM_LIGHT_NARROW): the light's and the half vector's directions as unit
// vectors of length 128, so that a normal's dot product with them fits into 16 bits; the
// strength, the light reaching a slot and its colour's share in 8 bits. The scales are those
// above: only the rounding differs.
#if BM_LIGHT_NARROW
typedef struct NarrowSource
{
  int16_t lx, ly, lz;            // toward the light, length 128
  int16_t hx, hy, hz;            // the half vector, length 128
  uint16_t s4;                   // the light reaching the figure, 64 = 1.0 (0..255)
} NarrowSource;

// (In this order, all 16-bit: src/hal/snes/light_kernel.s reads it.)
typedef struct NarrowArgs
{
  uint16_t count;
  uint16_t ambient;
  uint16_t light[3];             // the light's colour, 256 = full
  uint16_t red, green, blue;     // 0..31
  NarrowSource s[BM_LIGHT_MAX_SOURCES];
} NarrowArgs;
_Static_assert(sizeof(NarrowSource) == 14 && offsetof(NarrowSource, s4) == 12, "light_kernel.s");
_Static_assert(offsetof(NarrowArgs, ambient) == 2 && offsetof(NarrowArgs, light) == 4 && offsetof(NarrowArgs, s) == 16, "light_kernel.s");

// Every slot facing the viewer: a sheet without normals.
static const uint8_t s_flatNormals[16 * 4] = {
  0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0,
  0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 127, 0,
};

#ifdef BM_PLATFORM_SNES
// The same kernel in assembly (light_kernel.s), for banks without shiny slots and without the
// colour correction.
void bm_snes_lit_slots(uint16_t *out, const uint8_t *pal, const uint8_t *normals, const NarrowArgs *a);
#endif

// (dx, dy, dz) * 128 / its length (dx and dy within the light's radius, below 256; dz the
// light's height).
static void unit128(int16_t dx, int16_t dy, int16_t dz, int16_t *pX, int16_t *pY, int16_t *pZ)
{
  uint16_t ax = (uint16_t)(dx < 0 ? -dx : dx), ay = (uint16_t)(dy < 0 ? -dy : dy), az = (uint16_t)(dz < 0 ? -dz : dz);
  uint32_t len2 = (uint32_t)(uint16_t)(ax * ax) + (uint16_t)(ay * ay) + (az == 256 ? 65536u : (uint16_t)(az * az));
  // The square root in 16 bits: of a quarter, doubled, above 65535 (a length's last bit).
  uint16_t v = (uint16_t)(len2 >> 16 ? len2 >> 2 : len2), root = 0;
  for (uint16_t bit = 1u << 14; bit != 0; bit >>= 2)
  {
    if (v >= root + bit)
    {
      v = (uint16_t)(v - (root + bit));
      root = (uint16_t)((root >> 1) + bit);
    }
    else
    {
      root >>= 1;
    }
  }
  int16_t len = (int16_t)(len2 >> 16 ? root << 1 : root);
  if (len == 0) len = 1;
  *pX = (int16_t)(dx * 128 / len);
  *pY = (int16_t)(dy * 128 / len);
  *pZ = (int16_t)(dz * 128 / len);
}

// In passes, each with one factor for every slot (bmHalMulSet: on the SNES the PPU's multiplier,
// which then takes one write and one read a product).
static inline __attribute__((always_inline)) void litSlotsNarrowWith(uint16_t *out, const uint8_t *pal, const uint8_t *normals,
                                                                     const NarrowArgs *a, const uint8_t *k)
{
  const uint8_t *n = normals != NULL ? normals : s_flatNormals;
  int16_t dot[16];
  uint16_t t[16], f[3][16];
  for (uint8_t i = 1; i < 16; i++) t[i] = 0;
  for (uint8_t j = 0; j < a->count; j++)
  {
    const NarrowSource *q = &a->s[j];
    bmHalMulSet(q->lx);
    for (uint8_t i = 1; i < 16; i++) dot[i] = bmHalMulBy((int8_t)n[i * 4]);
    bmHalMulSet(q->ly);
    for (uint8_t i = 1; i < 16; i++) dot[i] = (int16_t)(dot[i] + bmHalMulBy((int8_t)n[i * 4 + 1]));
    bmHalMulSet(q->lz);
    for (uint8_t i = 1; i < 16; i++) dot[i] = (int16_t)(dot[i] + bmHalMulBy((int8_t)n[i * 4 + 2]));
    bmHalMulSet((int16_t)q->s4);
    for (uint8_t i = 1; i < 16; i++)
    {
      int16_t nl = (int16_t)(dot[i] >> 6);   // 256 = 1.0
      if (nl <= 0) continue;
      if (nl > 255) nl = 255;
      t[i] = (uint16_t)(t[i] + ((uint16_t)bmHalMulBy((int8_t)(nl >> 1)) >> 5));
    }
  }
  // Each colour's share: the ambient and the light's colour × what reaches the slot (256 = 1.0).
  for (uint8_t ch = 0; ch < 3; ch++)
  {
    bmHalMulSet((int16_t)a->light[ch]);
    for (uint8_t i = 1; i < 16; i++)
    {
      uint16_t tl = t[i] > 1023 ? 255 : t[i] >> 2;
      uint16_t v = (uint16_t)(a->ambient + ((uint16_t)bmHalMulBy((int8_t)(tl >> 1)) >> 5));
      f[ch][i] = v > 256 ? 256 : v;
    }
  }
  out[0] = 0;
  for (uint8_t i = 1; i < 16; i++)
  {
    uint16_t c = (uint16_t)(pal[i * 2] | pal[i * 2 + 1] << 8);
    uint8_t flags = normals != NULL ? normals[i * 4 + 3] : 0;
    if (flags & BM_SPRITE_SLOT_EMISSIVE)
    {
      out[i] = (uint16_t)(k != NULL ? (uint16_t)(k[c & 31] | k[(c >> 5) & 31] << 5 | k[(c >> 10) & 31] << 10) : c);
      continue;
    }
    uint16_t ch[3];
    for (uint8_t e = 0; e < 3; e++)
    {
      bmHalMulSet((int16_t)f[e][i]);
      ch[e] = (uint16_t)((uint16_t)(bmHalMulBy((int8_t)((c >> (5 * e)) & 31)) + 128) >> 8);
    }
    for (uint8_t j = 0; j < a->count && (flags & BM_SPRITE_SLOT_SHINY); j++)
    {
      const NarrowSource *q = &a->s[j];
      bmHalMulSet(q->hx);
      int16_t d = bmHalMulBy((int8_t)n[i * 4]);
      bmHalMulSet(q->hy);
      d = (int16_t)(d + bmHalMulBy((int8_t)n[i * 4 + 1]));
      bmHalMulSet(q->hz);
      d = (int16_t)(d + bmHalMulBy((int8_t)n[i * 4 + 2]));
      int16_t nh = (int16_t)(d >> 6);   // 256 = 1.0
      if (nh <= 0) continue;
      uint16_t sp = nh > 255 ? 255 : (uint16_t)nh;
      for (uint8_t e = 0; e < 3; e++)   // ^8
      {
        bmHalMulSet((int16_t)sp);
        sp = (uint16_t)bmHalMulBy((int8_t)(sp >> 1)) >> 7;
      }
      bmHalMulSet((int16_t)q->s4);
      sp = (uint16_t)bmHalMulBy((int8_t)(sp >> 1)) >> 5;
      bmHalMulSet((int16_t)sp);
      ch[0] = (uint16_t)(ch[0] + ((uint16_t)bmHalMulBy((int8_t)a->red) >> 8));
      ch[1] = (uint16_t)(ch[1] + ((uint16_t)bmHalMulBy((int8_t)a->green) >> 8));
      ch[2] = (uint16_t)(ch[2] + ((uint16_t)bmHalMulBy((int8_t)a->blue) >> 8));
    }
    uint16_t r = ch[0] > 31 ? 31 : ch[0], gr = ch[1] > 31 ? 31 : ch[1], b = ch[2] > 31 ? 31 : ch[2];
    if (k != NULL) r = k[r], gr = k[gr], b = k[b];
    out[i] = (uint16_t)(r | gr << 5 | b << 10);
  }
}

static void LIGHT_KERNEL litSlotsNarrow(uint16_t *out, const uint8_t *pal, const uint8_t *normals, const NarrowArgs *a)
{
  litSlotsNarrowWith(out, pal, normals, a, NULL);
}

static void LIGHT_KERNEL litSlotsNarrowCurved(uint16_t *out, const uint8_t *pal, const uint8_t *normals, const NarrowArgs *a, const uint8_t *k)
{
  litSlotsNarrowWith(out, pal, normals, a, k);
}

// The last directions worked out (litBank), and for what; valid within one presentSprites.
static NarrowArgs s_narrowArgs BM_EWRAM_BSS;
static int32_t s_argsX, s_argsY, s_argsFall[BM_LIGHT_MAX_SOURCES], s_argsNow;
static uint8_t s_argsFlip;
static bool s_argsValid;
#endif

#if defined(BM_PLATFORM_SNES) && defined(BM_LIGHT_KERNEL_TEST) && BM_LIGHT_NARROW
// (A test build: the assembly kernel against the C one, on random lights, normals and colours.)
#include <stdio.h>
static void kernelTest(void)
{
  uint32_t seed = 12345, bad = 0, runs = 0;
#define RND() (seed = seed * 1103515245u + 12345u, (uint16_t)(seed >> 12))
  for (uint16_t run = 0; run < 300; run++, runs++)
  {
    static NarrowArgs a;
    uint8_t pal[32], normals[64];
    a.count = (uint16_t)(1 + RND() % 2);
    for (uint8_t j = 0; j < a.count; j++)
    {
      NarrowSource *q = &a.s[j];
      unit128((int16_t)(RND() % 511 - 255), (int16_t)(RND() % 511 - 255), (int16_t)(RND() % 200), &q->lx, &q->ly, &q->lz);
      unit128(q->lx, q->ly, (int16_t)(q->lz + 128), &q->hx, &q->hy, &q->hz);
      q->s4 = RND() % 256;
    }
    a.ambient = RND() % 256;
    for (uint8_t c = 0; c < 3; c++) a.light[c] = RND() % 257;
    a.red = RND() % 32, a.green = RND() % 32, a.blue = RND() % 32;
    for (uint8_t i = 0; i < 32; i++) pal[i] = (uint8_t)RND();
    for (uint8_t i = 0; i < 16; i++)
    {
      int16_t x, y, z;
      unit128((int16_t)(RND() % 255 - 127), (int16_t)(RND() % 255 - 127), (int16_t)(RND() % 255 - 127), &x, &y, &z);
      normals[i * 4] = (uint8_t)(x > 127 ? 127 : x < -127 ? -127 : x);
      normals[i * 4 + 1] = (uint8_t)(y > 127 ? 127 : y < -127 ? -127 : y);
      normals[i * 4 + 2] = (uint8_t)(z > 127 ? 127 : z < -127 ? -127 : z);
      normals[i * 4 + 3] = (uint8_t)(RND() % 8 == 0 ? BM_SPRITE_SLOT_EMISSIVE : 0);
    }
    uint16_t c1[16], c2[16];
    litSlotsNarrow(c1, pal, normals, &a);
    bm_snes_lit_slots(c2, pal, normals, &a);
    for (uint8_t i = 0; i < 16; i++)
      if (c1[i] != c2[i])
      {
        if (bad < 5) printf("kernel run %u slot %u: C %04x asm %04x\n", (unsigned)run, (unsigned)i, (unsigned)c1[i], (unsigned)c2[i]);
        bad++;
      }
  }
  printf("kernel test: %lu runs, %lu colours differ\n", (unsigned long)runs, (unsigned long)bad);
#undef RND
}
#endif

// --- The room ----------------------------------------------------------------------------------

// Palette mode: the banks that have lit colours every frame; with `all` (entering the room) the
// others too, which only the ambient darkens.
// Palette mode: the room's banks for intensity `now` into `out` (16 entries a bank).
static void shadePalette(BmGame *g, int32_t now, uint16_t *out)
{
  const BmLight *l = &g->light;
  uint32_t banks = l->paletteBanks < l->bankCount ? l->paletteBanks : l->bankCount;
  const BmColorCorrection *cc = bmPaletteCorrection();
  const uint8_t *src = cc != NULL ? s_roomMixed : l->pPalette;
  // Per level the factor of each channel: ambient + light × level (two divisions in all).
  int16_t fac[19 * 3];
  int32_t step = (now << 8) / (l->levels - 1);   // a level's light, 65536 = 1.0
  // One past the last level: emissive entries (a lamp's glass, a lit window), as drawn.
  fac[l->levels * 3] = fac[l->levels * 3 + 1] = fac[l->levels * 3 + 2] = 256;
  // Glowing with the light (a lamp's glass: room property glow_light): as drawn at the
  // flicker's brightest, darker as the light dims. Switched (a window: glow_switch): set_glow.
  int32_t base = (int32_t)l->intensity * 4, most = base + base * l->flicker / 255;
  int16_t with = (int16_t)(most > 0 ? clamp256(now * 256 / most) : 256);
  fac[(l->levels + 1) * 3] = fac[(l->levels + 1) * 3 + 1] = fac[(l->levels + 1) * 3 + 2] = with;
  fac[(l->levels + 2) * 3] = fac[(l->levels + 2) * 3 + 1] = fac[(l->levels + 2) * 3 + 2] = (int16_t)(l->glow + (l->glow >> 7));
  int32_t lr = l->red * 256 / 31, lg = l->green * 256 / 31, lb = l->blue * 256 / 31;
  for (uint8_t k = 0; k < l->levels; k++)
  {
    // 256 = 1.0: even steps, or the room's own light per level (`light_curve`).
    int32_t t = l->pLevelLight != NULL ? (now * l->pLevelLight[k] * 257) >> 16 : step * k >> 8;
    fac[k * 3] = (int16_t)clamp256(l->ambient + (t * lr >> 8));
    fac[k * 3 + 1] = (int16_t)clamp256(l->ambient + (t * lg >> 8));
    fac[k * 3 + 2] = (int16_t)clamp256(l->ambient + (t * lb >> 8));
  }
  const uint8_t *levelOf = l->pLite + LITE_HEAD;
  for (uint32_t b = 0; b < banks; b++)
  {
    if (cc != NULL) shadeLevelsCurved(out + b * 16, src + b * 32, levelOf + b * 16, fac, cc->curve);
    else shadeLevels(out + b * 16, src + b * 32, levelOf + b * 16, fac);
    // Under snow (story.c): what the light shades; not what glows (a lamp's glass as it is).
    if (g->snowLevel != 0)
      for (uint32_t i = 0; i < 16; i++)
        if (levelOf[b * 16 + i] < l->levels) out[b * 16 + i] = bmGameSnowColourAt(g, (uint8_t)(l->paletteFirst + b), (uint8_t)i, out[b * 16 + i]);
  }
}

// The intensity of cache step k: the flicker's range in even steps (the middle one the light's
// own intensity).
static int32_t stepIntensity(const BmLight *l, uint8_t k)
{
  int32_t base = (int32_t)l->intensity * 4;
  if (l->cacheSteps < 2) return base;
  int32_t span = base * (int32_t)l->flicker / 255;   // as far as bmLightIntensity goes either way
  return base - span + 2 * span * k / (l->cacheSteps - 1);
}

// Palette mode: with `all` (a room entered, the correction changed) the cache shaded anew and
// every bank written; else the lit banks of the step nearest this frame's intensity, if another
// one is shown.
static void presentPalette(BmGame *g, bool all)
{
  BmLight *l = &g->light;
  uint32_t first = l->paletteFirst, banks = l->paletteBanks < l->bankCount ? l->paletteBanks : l->bankCount;
  if (all)
  {
    l->cacheSteps = l->flicker != 0 ? BM_LIGHT_CACHE_STEPS : 1;
    for (uint8_t k = 0; k < l->cacheSteps; k++) shadePalette(g, l->stepAt[k] = stepIntensity(l, k), s_paletteCache[k]);
    l->shownStep = -1;
  }
  int8_t k = 0;
  for (uint8_t i = 1; i < l->cacheSteps; i++)
  {
    int32_t d = l->stepAt[i] - l->now, e = l->stepAt[k] - l->now;
    if ((d < 0 ? -d : d) < (e < 0 ? -e : e)) k = (int8_t)i;
  }
  if (k == l->shownStep) return;
  // (Banks next to each other in one write.)
  for (uint32_t b = 0; b < banks;)
  {
    uint32_t end = b;
    while (end < banks && (l->shownStep < 0 || (l->litBanks & (1u << end)))) end++;
    if (end > b) bmPaletteWriteRaw((uint16_t)((first + b) * 16), s_paletteCache[k] + b * 16, (uint16_t)((end - b) * 16));
    b = end + 1;
  }
  l->shownStep = k;
}

// Layer mode: the light layer's banks every frame; with `all` the room's own, darkened.
static void presentLayer(BmGame *g, bool all)
{
  const BmLight *l = &g->light;
  uint16_t out[16];
  if (all)
  {
    uint32_t first = l->paletteFirst, banks = l->paletteBanks;
    const uint8_t *src = l->pPalette;
    int16_t fac[3] = {(int16_t)l->ambient, (int16_t)l->ambient, (int16_t)l->ambient};
    static const uint8_t level0[16] = {0};
    for (uint32_t b = 0; b < banks; b++)
    {
      shadeLevels(out, src + b * 32, level0, fac);
      bmPaletteWrite((uint16_t)((first + b) * 16), out, 16);
    }
  }
#if BM_LIGHT_EXPERIMENTAL
  if (l->stream)
  {
    // Streamed (bmLightPresent); hybrid: the fixed banks after the streamed ones, once.
    if (all)
      for (uint8_t b = 0; b < l->fixedBanks; b++)
      {
        for (uint32_t i = 0; i < 16; i++) out[i] = bmRead16(l->pFixed + (b * 16 + i) * 2);
        bmPaletteWriteRaw((uint16_t)((l->firstBank + l->streamStride / 16 + b) * 16), out, 16);
      }
    return;
  }
#endif
  int32_t strength = l->now * l->gain >> 6;   // 256 = 1.0
  int32_t cr = l->red * strength, cg = l->green * strength, cb = l->blue * strength;
  for (uint8_t r = 0; r < l->bankCount; r++)
  {
    regionBank(out, s_faces[r], cr, cg, cb);
    bmPaletteWriteRaw((uint16_t)((l->firstBank + r) * 16), out, 16);
  }
}

// --- Sprites -----------------------------------------------------------------------------------

// Whether a straight line from (x, y) to the light crosses a solid cell (other than the ones
// it starts and ends in). Stepped in 16.16 fixed point, 8 pixels a step.
static bool shadowed(const BmGame *g, int32_t x, int32_t y, int32_t lightX, int32_t lightY)
{
  const BmLight *l = &g->light;
  if (!l->shadows) return false;
  int32_t shift = g->room.collisionCell == 8 ? 3 : 4;
  int32_t dx = lightX - x, dy = lightY - y;
  int32_t steps = ((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy)) / 8 + 1;
  int32_t stepX = (dx << 16) / steps, stepY = (dy << 16) / steps;
  int32_t sx = x >> shift, sy = y >> shift, lx = lightX >> shift, ly = lightY >> shift;
  int32_t px = x << 16, py = y << 16;
  for (int32_t k = 1; k < steps; k++)
  {
    px += stepX;
    py += stepY;
    if (px < 0 || py < 0) continue;
    int32_t cx = (px >> 16) >> shift, cy = (py >> 16) >> shift;
    if ((cx == sx && cy == sy) || (cx == lx && cy == ly)) continue;
    uint8_t shape = 0, material = 0;
    bmCollisionCell(&g->collision, cx, cy, &shape, &material);
    if ((shape & 0x0F) == 1 && (shape & 0xC0) == 0xC0) return true;
  }
  return false;
}

// How much of the light reaches a figure whose middle is at (x, y): the falloff, 0 in shadow
// (256 = 1.0).
static bool shadowedCached(const BmGame *g, int32_t x, int32_t y, uint8_t source)
{
  int16_t kx = (int16_t)(x >> PLACE_SHIFT), ky = (int16_t)(y >> PLACE_SHIFT);
  for (int32_t i = 0; i < RAY_CACHE; i++)
    if (s_rays[i].used && s_rays[i].x == kx && s_rays[i].y == ky && s_rays[i].source == source) return s_rays[i].shadowed != 0;
  const BmLight *l = &g->light;
  bool shadow = shadowed(g, x, y, l->sx[source], l->sy[source]);
  s_rays[s_rayNext].x = kx;
  s_rays[s_rayNext].y = ky;
  s_rays[s_rayNext].source = source;
  s_rays[s_rayNext].shadowed = shadow;
  s_rays[s_rayNext].used = 1;
  s_rayNext = (uint8_t)((s_rayNext + 1) % RAY_CACHE);
  return shadow;
}

static int32_t reach(const BmGame *g, int32_t x, int32_t y, uint8_t source);

// What reached a figure last, per sprite bank (and the player, after them), by its place: one
// that stays put is not measured again (the lights stay where the room put them).
static int32_t s_fallX[BM_GAME_BANKS + 1] BM_EWRAM_BSS, s_fallY[BM_GAME_BANKS + 1] BM_EWRAM_BSS;
static int32_t s_fallOf[BM_GAME_BANKS + 1][BM_LIGHT_MAX_SOURCES] BM_EWRAM_BSS;
static uint16_t s_fallKept BM_EWRAM_BSS;   // bit per slot: s_fallOf holds its place's

static void fallAt(const BmGame *g, uint8_t slot, int32_t x, int32_t y, int32_t *pFall)
{
  const BmLight *l = &g->light;
  if (!(s_fallKept & (1u << slot)) || s_fallX[slot] != x || s_fallY[slot] != y)
  {
    for (uint8_t k = 0; k < l->sourceCount; k++) s_fallOf[slot][k] = reach(g, x, y, k);
    s_fallX[slot] = x;
    s_fallY[slot] = y;
    s_fallKept = (uint16_t)(s_fallKept | 1u << slot);
  }
  for (uint8_t k = 0; k < l->sourceCount; k++) pFall[k] = s_fallOf[slot][k];
}

static int32_t reach(const BmGame *g, int32_t x, int32_t y, uint8_t source)
{
  const BmLight *l = &g->light;
  int32_t dx = l->sx[source] - x, dy = l->sy[source] - y;
  // Out of the square around the light: out of its circle, without multiplying. Within it the
  // distances are below 256 (the radius is a byte), their squares 16-bit.
  uint16_t ax = (uint16_t)(dx < 0 ? -dx : dx), ay = (uint16_t)(dy < 0 ? -dy : dy);
  if (dx <= -(int32_t)l->radius || dx >= l->radius || dy <= -(int32_t)l->radius || dy >= l->radius) return 0;
  int32_t d2 = (int32_t)(uint16_t)(ax * ax) + (uint16_t)(ay * ay), r2 = (int32_t)(uint16_t)(l->radius * l->radius);
  if (d2 >= r2 || shadowedCached(g, x, y, source)) return 0;
  int32_t f = 256 - d2 * 256 / r2;
  return f * f >> 8;
}

// One sprite bank lit for a figure whose middle is at (x, y), `fall[k]` of light k reaching it.
// `mirrored`, `upsideDown`: how the figure it is lit for is drawn. Its slots' normals are as
// the sheet is drawn, so the light's direction is taken into the drawing's own: mirrored with it.
static void litBank(BmGame *g, uint8_t bank, int32_t x, int32_t y, const int32_t *fall, bool mirrored, bool upsideDown)
{
  const BmLight *l = &g->light;
  const BmSpriteSheet *s = &g->sheets[g->bankSheet[bank]];
  uint8_t palette = g->bankPalette[bank] < s->paletteCount ? g->bankPalette[bank] : 0;
#if BM_LIGHT_NARROW
  // The figures that share a place (the player's layers) share the light's directions, within
  // one frame's lighting (presentSprites: the lights may move between frames).
  #define a s_narrowArgs
  uint8_t flip = (uint8_t)(mirrored | upsideDown << 1);
  bool fresh = !s_argsValid || s_argsX != x || s_argsY != y || s_argsFlip != flip || s_argsNow != l->now;
  for (uint8_t k = 0; k < l->sourceCount && !fresh; k++) fresh = s_argsFall[k] != fall[k];
  if (fresh)
  {
    s_argsValid = true;
    s_argsX = x, s_argsY = y, s_argsFlip = flip, s_argsNow = l->now;
    a.count = 0;
    for (uint8_t k = 0; k < l->sourceCount; k++)
    {
      s_argsFall[k] = fall[k];
      if (fall[k] == 0) continue;
      NarrowSource *q = &a.s[a.count++];
      int16_t dx = (int16_t)(mirrored ? x - l->sx[k] : l->sx[k] - x), dy = (int16_t)(upsideDown ? y - l->sy[k] : l->sy[k] - y);
      dx = dx > 255 ? 255 : dx < -255 ? -255 : dx;
      dy = dy > 255 ? 255 : dy < -255 ? -255 : dy;
      unit128(dx, dy, (int16_t)l->height, &q->lx, &q->ly, &q->lz);
      unit128(q->lx, q->ly, (int16_t)(q->lz + 128), &q->hx, &q->hy, &q->hz);
      int32_t strength = fall[k] * l->now >> 8;
      q->s4 = (uint16_t)(strength >= 1023 ? 255 : strength < 0 ? 0 : strength >> 2);
    }
    a.light[0] = (uint16_t)(l->red * 256 / 31);
    a.light[1] = (uint16_t)(l->green * 256 / 31);
    a.light[2] = (uint16_t)(l->blue * 256 / 31);
    a.ambient = l->ambient;
    a.red = l->red;
    a.green = l->green;
    a.blue = l->blue;
  }
#else
  // What the figure's place and drawing give, kept while they stay (litGeom).
  LitGeom *geom = &s_geom[bank];
  uint8_t sources = 0, flip = (uint8_t)(mirrored | upsideDown << 1);
  int32_t strength[BM_LIGHT_MAX_SOURCES];
  for (uint8_t k = 0; k < l->sourceCount; k++)
  {
    strength[k] = fall[k] * l->now >> 8;
    if (fall[k] != 0) sources |= (uint8_t)(1u << k);
  }
  if (geom->sheet != g->bankSheet[bank] || geom->palette != palette || geom->x != x || geom->y != y || geom->flip != flip || geom->sources != sources)
  {
    litGeom(geom, l, s->pNormals, x, y, mirrored, upsideDown, sources);
    geom->sheet = g->bankSheet[bank];
    geom->palette = palette;
    geom->x = x;
    geom->y = y;
    geom->flip = flip;
    geom->sources = sources;
    for (uint8_t j = 0; j < BM_LIGHT_CACHE_STEPS; j++) geom->shadedNow[j] = -1;
  }
#endif
  uint16_t out[16];
  const BmColorCorrection *cc = bmPaletteCorrection();
  const uint8_t *pal = s->pPalette + palette * 32;
  if (cc != NULL)
  {
    if (s_objMixedSheet[bank] != g->bankSheet[bank] || s_objMixedPalette[bank] != palette)
    {
      mixColours(s_objMixed[bank], pal, 16, cc);
      s_objMixedSheet[bank] = g->bankSheet[bank];
      s_objMixedPalette[bank] = palette;
    }
    pal = s_objMixed[bank];
  }
#if BM_LIGHT_NARROW
  bool shiny = false;
  for (uint8_t i = 1; i < 16 && s->pNormals != NULL && !shiny; i++) shiny = (s->pNormals[i * 4 + 3] & BM_SPRITE_SLOT_SHINY) != 0;
  if (cc != NULL) litSlotsNarrowCurved(out, pal, s->pNormals, &a, cc->curve);
#ifdef BM_PLATFORM_SNES
  else if (!shiny) bm_snes_lit_slots(out, pal, s->pNormals != NULL ? s->pNormals : s_flatNormals, &a);
#endif
  else litSlotsNarrow(out, pal, s->pNormals, &a);
#undef a
#else
  // The colours for this intensity kept (a standing figure under a flickering light), else shaded.
  const uint16_t *kept = NULL;
  for (uint8_t j = 0; j < BM_LIGHT_CACHE_STEPS && kept == NULL; j++)
    if (geom->shadedNow[j] == (int16_t)l->now) kept = geom->shaded[j];
  if (kept != NULL)
  {
    bmPaletteWriteRaw((uint16_t)(BM_HAL_PALETTE_OBJ_OFFSET + bank * 16), kept, 16);
    return;
  }
  int32_t colour[3] = { l->red * 256 / 31, l->green * 256 / 31, l->blue * 256 / 31 };
  litShade(out, pal, s->pNormals, geom, l, strength, colour, cc != NULL ? cc->curve : NULL);
  memcpy(geom->shaded[geom->shadedNext], out, sizeof(out));
  geom->shadedNow[geom->shadedNext] = (int16_t)l->now;
  geom->shadedNext = (uint8_t)((geom->shadedNext + 1) % BM_LIGHT_CACHE_STEPS);
#endif
  bmPaletteWriteRaw((uint16_t)(BM_HAL_PALETTE_OBJ_OFFSET + bank * 16), out, 16);
}

// What each sprite bank was last lit for (its place, sheet, palette, facing and the light's
// intensity): the same again, it is not lit again. 0xFFFFFFFF: nothing yet.
static uint32_t s_objLitAt[BM_GAME_BANKS] BM_EWRAM_BSS, s_objLitFor[BM_GAME_BANKS] BM_EWRAM_BSS;

// Whether a bank's sheet has only emissive slots (s_glow), and for which sheet (0xFF: none yet).
static uint8_t s_glowSheet[BM_GAME_BANKS] BM_EWRAM_BSS;
static bool s_glow[BM_GAME_BANKS] BM_EWRAM_BSS;

// The flicker's steps for the sprites (in every mode; the palette mode's are the same).
static int32_t s_spriteStepAt[BM_LIGHT_CACHE_STEPS] BM_EWRAM_BSS;

// Where the next frame's lighting of sprite banks starts: when more figures moved than are lit in
// one frame, the ones left are lit first in the next.
static uint8_t s_litFrom BM_EWRAM_BSS;

// At most this many banks lit in the light a frame (each some thousand cycles: a layered figure
// walking would light all its layers in one frame), but every one on entering a room.
#define LIT_A_FRAME 2

static void presentSprites(BmGame *g, bool all)
{
  BmLight *l = &g->light;
#if BM_LIGHT_NARROW
  s_argsValid = false;
#endif
  // A flickering light lights the sprites in the steps the palette mode shows the room in (in
  // every mode, so they are lit alike): a bank is lit again only when the step changes.
  int32_t now = l->now;
  if (l->flicker != 0)
  {
    int32_t best = 0;
    for (uint8_t k = 0; k < BM_LIGHT_CACHE_STEPS; k++)
    {
      // (An intensity is below 1024: 16 bits.)
      int16_t at = (int16_t)s_spriteStepAt[k];
      int16_t d = (int16_t)(at - now), e = (int16_t)(best - now);
      if (k == 0 || (d < 0 ? -d : d) < (e < 0 ? -e : e)) best = at;
    }
    l->now = best;
  }
  int32_t px = BM_FIX_INT(g->player.x), py = BM_FIX_INT(g->player.y) - 14;
  int32_t playerFall[BM_LIGHT_MAX_SOURCES], fall[BM_LIGHT_MAX_SOURCES];   // the player's: once for all its banks
  fallAt(g, BM_GAME_BANKS, px, py, playerFall);
  // Per sheet, once a frame: whether the player is drawn with it, and how many actors are shown
  // with it (up to 2) and the last of them (rather than looking through them for every bank).
  uint32_t playerSheets = 0;
  for (uint8_t i = 0; i < g->playerSheetCount; i++)
    if (g->playerSheets[i] >= 0 && g->playerSheets[i] < 32) playerSheets |= 1u << g->playerSheets[i];
  uint8_t shownWith[BM_GAME_MAX_SHEETS], onlyWith[BM_GAME_MAX_SHEETS];
  memset(shownWith, 0, sizeof(shownWith));
  {
    const BmActors *a = &g->actors;
    for (uint8_t i = 0; i < a->count; i++)
    {
      int8_t sh = a->sheet[i];
      if (sh < 0 || sh >= BM_GAME_MAX_SHEETS || a->hidden[i]) continue;
      if (shownWith[sh] < 2) shownWith[sh]++;
      if (shownWith[sh] == 1) onlyWith[sh] = i;
    }
  }
  uint32_t lit = 0, inLight = 0;
  int32_t deferred = -1;
  uint8_t b = (uint8_t)(s_litFrom < BM_GAME_BANKS ? s_litFrom : 0);
  for (uint8_t n = 0; n < BM_GAME_BANKS; n++, b = (uint8_t)(b + 1 == BM_GAME_BANKS ? 0 : b + 1))
  {
    if (g->bankSheet[b] == 0xFF) continue;
    int8_t sheet = (int8_t)g->bankSheet[b];
    bool player = sheet >= 0 && sheet < 32 && (playerSheets & (1u << sheet)) != 0;
    int32_t x = px, y = py;
    bool mirrored = g->player.facing < 0, upsideDown = g->player.flipped;
    bool dark = true;
    for (uint8_t k = 0; k < l->sourceCount; k++) fall[k] = playerFall[k];
    if (!player)
    {
      // The nearest actor drawn with this bank's sheet (figures sharing a bank share its light).
      int32_t best = -1;
      const BmActors *a = &g->actors;
      // (One actor drawn with the sheet, the usual: it, without measuring.)
      uint8_t shown = sheet >= 0 && sheet < BM_GAME_MAX_SHEETS ? shownWith[sheet] : 0, only = shown != 0 ? onlyWith[sheet] : 0;
      if (shown == 1)
        best = 0, x = BM_FIX_INT(a->x[only]), y = BM_FIX_INT(a->y[only]) - 8, mirrored = a->facing[only] < 0, upsideDown = false;
      for (uint8_t i = 0; i < a->count && shown > 1; i++)
      {
        if (a->sheet[i] != sheet || a->hidden[i]) continue;
        int32_t ax = BM_FIX_INT(a->x[i]), ay = BM_FIX_INT(a->y[i]) - 8;
        int32_t d = 0x7FFFFFFF;
        for (uint8_t k = 0; k < l->sourceCount; k++)
        {
          // Each side's distance at most 255, its square 16-bit: one farther on a side is out of
          // every light (the radius is a byte), and farther than any one within.
          int32_t ex = ax - l->sx[k], ey = ay - l->sy[k];
          uint16_t ux = (uint16_t)(ex < -255 || ex > 255 ? 255 : ex < 0 ? -ex : ex);
          uint16_t uy = (uint16_t)(ey < -255 || ey > 255 ? 255 : ey < 0 ? -ey : ey);
          int32_t e = (int32_t)(uint16_t)(ux * ux) + (uint16_t)(uy * uy);
          if (e < d) d = e;
        }
        if (best < 0 || d < best) best = d, x = ax, y = ay, mirrored = a->facing[i] < 0, upsideDown = false;
      }
      // Else the nearest effect drawn with it (a splash in a puddle under a lamp).
      for (uint8_t k = 0; k < BM_GAME_EFFECTS && best < 0; k++)
        if (g->effectAge[k] != 0 && g->effectSheet[k] == sheet) best = 0, x = g->effectX[k], y = g->effectY[k] - 4, mirrored = false, upsideDown = false;
      if (best < 0)
        for (uint8_t k = 0; k < l->sourceCount; k++) fall[k] = 0;   // nothing shows it: ambient only
      else
        fallAt(g, b, x, y, fall);
    }
    // Out of the light a bank's colours are only darkened: written once while that lasts.
    bool same = l->objSheet[b] == (uint8_t)sheet && l->objPalette[b] == g->bankPalette[b];
    for (uint8_t k = 0; k < l->sourceCount; k++) dark &= fall[k] == 0;
    // A sheet whose every slot is emissive (a flame) is as drawn whatever the light: like a
    // bank out of the light, written once.
    // (Looked at when the bank's sheet changes.)
    if (s_glowSheet[b] != (uint8_t)sheet)
    {
      const BmSpriteSheet *sh = &g->sheets[sheet];
      bool glow = sh->pNormals != NULL;
      for (uint8_t i = 1; i < 16 && glow; i++) glow = (sh->pNormals[i * 4 + 3] & BM_SPRITE_SLOT_EMISSIVE) != 0;
      s_glowSheet[b] = (uint8_t)sheet;
      s_glow[b] = glow;
    }
    dark |= s_glow[b];
    if (dark && same && (l->objDark & (1u << b))) continue;
    // (The place in steps of 4 pixels, PLACE_SHIFT: the light changes too little over fewer to
    // be seen, and a figure running is lit again every other frame, not every one.)
    uint32_t at = (uint32_t)(uint16_t)(x >> PLACE_SHIFT) | (uint32_t)(uint16_t)(y >> PLACE_SHIFT) << 16;
    uint32_t forWhat = (uint32_t)(uint8_t)sheet | (uint32_t)(uint8_t)g->bankPalette[b] << 8 | (uint32_t)mirrored << 16 |
                       (uint32_t)upsideDown << 17 | (uint32_t)(l->now & 0x3FFF) << 18;
    if (same && !dark && s_objLitAt[b] == at && s_objLitFor[b] == forWhat) continue;
    if (!dark && !all && inLight >= LIT_A_FRAME)
    {
      if (deferred < 0) deferred = b;   // lit next frame, first
      continue;
    }
    if (!dark) inLight++;
    s_objLitAt[b] = at;
    s_objLitFor[b] = forWhat;
    litBank(g, b, x, y, fall, mirrored, upsideDown);
    lit++;
    l->objSheet[b] = (uint8_t)sheet;
    l->objPalette[b] = g->bankPalette[b];
    if (dark) l->objDark |= (uint16_t)(1u << b);
    else l->objDark &= (uint16_t)~(1u << b);
  }
  s_litFrom = (uint8_t)(deferred >= 0 ? deferred : 0);
  bm_light_banks = lit;
  l->now = now;
}

uint8_t bmLightLevelOf(const BmGame *g, uint8_t bank, uint8_t index)
{
  const BmLight *l = &g->light;
  if (l->mode != BM_LIGHT_PALETTE || bank < l->paletteFirst || bank >= l->paletteFirst + l->bankCount || index > 15) return 0xFE;
  uint8_t level = l->pLite[LITE_HEAD + (bank - l->paletteFirst) * 16u + index];
  return level < l->levels ? level : 0xFF;
}

// Processor cycles the last frame's light took, per part (tests read them: tools/bmlink check).
uint32_t bm_light_cycles[3] BM_EWRAM_BSS;

void bmLightPresent(BmGame *g)
{
  BmLight *l = &g->light;
#if defined(BM_PLATFORM_SNES) && defined(BM_LIGHT_KERNEL_TEST) && BM_LIGHT_NARROW
  static bool s_tested;
  if (!s_tested) s_tested = true, kernelTest();
#endif
  if (l->mode == BM_LIGHT_NONE) return;
  uint32_t t0 = bmHalCycles();
  l->now = bmLightIntensity(l, g->frame);
  if (l->fresh)
  {
    // A room entered or the correction changed: the mixed sources again.
    const BmColorCorrection *cc = bmPaletteCorrection();
    if (cc != NULL && l->mode == BM_LIGHT_PALETTE)
      mixColours(s_roomMixed, l->pPalette, (uint32_t)(l->paletteBanks < 16 ? l->paletteBanks : 16) * 16, cc);
    memset(s_objMixedSheet, 0xFF, sizeof(s_objMixedSheet));
    memset(s_glowSheet, 0xFF, sizeof(s_glowSheet));
    memset(s_objLitAt, 0xFF, sizeof(s_objLitAt));
    memset(s_objLitFor, 0xFF, sizeof(s_objLitFor));
    s_fallKept = 0;
#if !BM_LIGHT_NARROW
    for (uint8_t b = 0; b < BM_GAME_BANKS; b++) s_geom[b].sheet = 0xFF;
#endif
    int32_t base = (int32_t)l->intensity * 4, span = base * (int32_t)l->flicker / 255;
    for (int32_t k = 0; k < BM_LIGHT_CACHE_STEPS; k++) s_spriteStepAt[k] = base - span + 2 * span * k / (BM_LIGHT_CACHE_STEPS - 1);
  }
  bool all = l->fresh;
  if (l->mode == BM_LIGHT_PALETTE) presentPalette(g, all);
  else presentLayer(g, all);
  l->fresh = false;
  uint32_t t1 = bmHalCycles();
  presentSprites(g, all);
  uint32_t t2 = bmHalCycles();
  bm_light_cycles[0] = t1 - t0;
  bm_light_cycles[1] = t2 - t1;
  if (l->mode == BM_LIGHT_LAYER)
  {
    // The light layer is added over the room while nothing else uses the colour effect; with a
    // screen open or a room effect it is hidden (its colours alone are not a picture).
    bool free = g->screens.count == 0 && g->fxKind == 0 && g->teleTimer == 0;
#if BM_LIGHT_EXPERIMENTAL
    if (l->stream)
    {
      // The rows from the camera's on, a line each; the flicker is the light layer's blend
      // weight against the rows' most intensity (the UI then is not blended: one weight).
      int32_t row = g->room.cameraY;
      if (row < 0) row = 0;
      if (row > (int32_t)l->streamRows - (BM_HAL_SCREEN_HEIGHT + 1)) row = (int32_t)l->streamRows - (BM_HAL_SCREEN_HEIGHT + 1);
      if (free && l->streamStride != 0) bmVideoSetPaletteStream((uint16_t)(l->firstBank * 16), l->streamStride, l->pStream + (uint32_t)row * l->streamStride);
      else bmVideoSetPaletteStream(0, 0, NULL);
      int32_t base = (int32_t)l->intensity * 4, most = base + base * l->flicker / 255;
      int32_t eva = most > 0 ? (16 * l->now + most / 2) / most : 16;
      bmUiSetLightWeight((uint8_t)(eva < 0 ? 0 : eva > 16 ? 16 : eva), false);
      if (l->hybrid)
      {
        // The vertical falloff and the flicker together: the light layer's blend weight per
        // line (line table slot 0; lit rooms have no screen effect that would use it).
        // One division a frame: the weight is the row's byte times a 16.16 factor. Built anew
        // only when the camera's row or the flicker changed.
        int32_t scale = most > 0 ? (16 * 65536 * l->now) / (255 * most) : 16 * 65536 / 255;
        if (row != s_builtRow || scale != s_builtScale)
        {
          s_builtRow = row;
          s_builtScale = scale;
          // EVA has 17 steps only: the rounding error is carried on to the next line (error
          // diffusion), so neighbouring lines alternate between two steps and average out to
          // the exact weight instead of showing as horizontal bands.
          const uint8_t *pRow = l->pWeights + row;
          int32_t err = 0;
          for (int32_t y = 0; y < BM_HAL_SCREEN_HEIGHT; y++)
          {
            int32_t want = pRow[y] * scale + err;
            int32_t w = (want + 0x8000) >> 16;
            w = w < 0 ? 0 : w > 16 ? 16 : w;
            err = want - (w << 16);
            s_weights[y] = (uint16_t)(w | 16 << 8);
          }
        }
        if (free) bmVideoSetLineTable(0, BM_PPU_BLDALPHA, s_weights);
        else bmVideoSetLineTable(0, 0, NULL);
        s_weightTable = free;
      }
    }
#endif
    bmUiSetLightLayer(free ? (int8_t)l->layerBg : -1);
    if (free) bmUiBlend();
    bmVideoShowBg(l->layerBg, free);
    // Behind the UI's boxes the light layer is left out (a window each), so they are blended
    // with the room alone and look the same all over: else the light shines through where its
    // layer is empty and is covered where it is not.
    uint8_t boxes[2][4];
    uint8_t count = free ? bmUiBoxes(&g->ui, boxes) : 0;
    if (count > 0)
    {
      uint8_t all = (uint8_t)(BM_LAYER_BG(0) | BM_LAYER_BG(1) | BM_LAYER_BG(2) | BM_LAYER_BG(3) | BM_LAYER_OBJ | BM_LAYER_EFFECTS);
      uint8_t inside = (uint8_t)(all & ~BM_LAYER_BG(l->layerBg));
      for (uint8_t i = 0; i < count; i++) bmWindowSet(i, boxes[i][0], boxes[i][1], boxes[i][2], boxes[i][3]);
      bmWindowLayers(inside, inside, all, all);
      bmWindowEnable(count == 2 ? 3 : 1);
      s_uiWindows = true;
    }
    else if (s_uiWindows)
    {
      bmWindowEnable(0);
      s_uiWindows = false;
    }
  }
  bm_light_cycles[2] = bmHalCycles() - t2;
}
