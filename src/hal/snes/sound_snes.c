/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The sound engine's interface on the SNES. Its sound processor plays the songs itself
// (sound_spc.s): the image tools/snes_sound.py made of the program and every song of the pack
// is loaded at start-up through the processor's boot program; then a command a call, through
// the four ports. Songs are numbered by the order of their SONG chunks in the pack.

#include "sound.h"

#include <snes.h>
#include <string.h>

#include "pack.h"

extern const uint8_t *const bm_snes_sound_pieces[];   // (embed_sound.s) PIECE bytes each
extern const uint16_t bm_snes_sound_size;
extern const uint16_t bm_snes_sound_start[2];          // load address, entry

#define PIECE 2046   // a multiple of 3; the last piece padded to one

static bool s_loaded;
static uint8_t s_seq;
static int16_t s_music = -1, s_effect = -1;   // the song numbers last asked for
static uint8_t s_volume = 255;                // the music's volume as last asked for (0-255)

// Waits until port 0 reads `value` (with a limit: a sound processor that does not answer must
// not stop the game).
static bool waitPort0(uint8_t value)
{
  for (uint16_t n = 0; n < 60000u; n++)
    if (REG_APUIO0 == value) return true;
  return false;
}

// A loader for the image, placed at $0200 through the boot program: it takes three bytes a
// handshake (ports 1-3, a count in port 0 that it answers with) where the boot program takes
// one; then it starts the image. (tools/spcasm.py from this source:
//   mov $00,#lo(dest) / mov $01,#hi(dest) / mov $02,#lo(groups) / mov $03,#hi(groups)
//   mov y,#0 / mov a,#first
//   .wait: cmp a,$f4 / bne .wait / mov x,a
//   3x: mov a,$f5+i / mov [$00]+y,a / incw $00
//   mov a,x / mov $f4,a / inc a / decw $02 / bne .wait / jmp !entry)
static const uint8_t s_loader[50] = {
  0x8F, 0x00, 0x00, 0x8F, 0x04, 0x01, 0x8F, 0x00, 0x02, 0x8F, 0x00, 0x03, 0x8D, 0x00, 0xE8, 0x00,
  0x64, 0xF4, 0xD0, 0xFC, 0x5D, 0xE4, 0xF5, 0xD7, 0x00, 0x3A, 0x00, 0xE4, 0xF6, 0xD7, 0x00, 0x3A,
  0x00, 0xE4, 0xF7, 0xD7, 0x00, 0x3A, 0x00, 0x7D, 0xC4, 0xF4, 0xBC, 0x1A, 0x02, 0xD0, 0xE1, 0x5F,
  0x00, 0x04,
};
#define LOADER_AT 0x0200

// The loader through the boot program (its protocol: the address, then each byte with a count
// in port 0 that the processor answers with; at the end the entry); then the image through the
// loader.
static void load(void)
{
  if (!waitPort0(0xAA) || REG_APUIO1 != 0xBB) return;
  uint16_t groups = (uint16_t)((bm_snes_sound_size + 2u) / 3u);
  uint8_t loader[sizeof(s_loader)];
  memcpy(loader, s_loader, sizeof(loader));
  loader[1] = (uint8_t)bm_snes_sound_start[0];
  loader[4] = (uint8_t)(bm_snes_sound_start[0] >> 8);
  loader[7] = (uint8_t)groups;
  loader[10] = (uint8_t)(groups >> 8);
  loader[15] = (uint8_t)(sizeof(loader) + 3);   // the first count after the jump's
  loader[48] = (uint8_t)bm_snes_sound_start[1];
  loader[49] = (uint8_t)(bm_snes_sound_start[1] >> 8);
  REG_APUIO2 = (uint8_t)LOADER_AT;
  REG_APUIO3 = (uint8_t)(LOADER_AT >> 8);
  REG_APUIO1 = 1;
  REG_APUIO0 = 0xCC;
  if (!waitPort0(0xCC)) return;
  uint8_t count = 0;
  for (uint8_t i = 0; i < sizeof(loader); i++)
  {
    REG_APUIO1 = loader[i];
    REG_APUIO0 = count;
    if (!waitPort0(count)) return;
    count++;
  }
  // The jump: a count that differs from the last by more than one.
  count = (uint8_t)(count + 2);
  REG_APUIO2 = (uint8_t)LOADER_AT;
  REG_APUIO3 = (uint8_t)(LOADER_AT >> 8);
  REG_APUIO1 = 0;
  REG_APUIO0 = count;
  if (!waitPort0(count)) return;
  for (uint16_t k = 0, left = groups; left != 0; k++)
  {
    const uint8_t *p = bm_snes_sound_pieces[k];
    uint16_t n = left < PIECE / 3 ? left : PIECE / 3;
    left = (uint16_t)(left - n);
    for (; n != 0; n--, p += 3)
    {
      REG_APUIO1 = p[0];
      REG_APUIO2 = p[1];
      REG_APUIO3 = p[2];
      count++;
      REG_APUIO0 = count;
      while (REG_APUIO0 != count) {}
    }
  }
  // The image takes the last count as its last command, and says when it listens.
  for (uint16_t n = 0; n < 60000u && REG_APUIO2 != 0xA5; n++) {}
  s_seq = count;
  s_loaded = REG_APUIO2 == 0xA5;
}

// Command `command` with two arguments. The sound processor reads the ports between its ticks;
// a command waits only for the answer to the one before (most come frames apart).
static void send(uint8_t command, uint8_t a, uint8_t b)
{
  if (!s_loaded) return;
  waitPort0(s_seq);
  REG_APUIO2 = a;
  REG_APUIO3 = b;
  REG_APUIO1 = command;
  s_seq = (uint8_t)(s_seq + 1);
  REG_APUIO0 = s_seq;
}

// Port 1 of the sound processor (bit 0: an effect plays, bit 1: music), as the last command left it.
static uint8_t status(void)
{
  waitPort0(s_seq);
  return REG_APUIO1;
}

// The number of the song called `pName`, or -1; *ppSong its chunk.
static int16_t songNumber(const BmPack *pPack, const char *pName, const uint8_t **ppSong)
{
  if (pPack == NULL || pName == NULL) return -1;
  int16_t n = 0;
  for (int32_t c = bmPackFindChunk(pPack, BM_CHUNK_SONG, 0); c >= 0; c = bmPackFindChunk(pPack, BM_CHUNK_SONG, (uint32_t)c + 1), n++)
  {
    uint32_t size = 0;
    const uint8_t *p = bmPackChunkData(pPack, (uint32_t)c, &size);
    if (p == NULL || size < BM_SOUND_SONG_HEADER) continue;
    const char *name = bmPackString(pPack, (uint16_t)(p[0] | p[1] << 8));
    if (name != NULL && strcmp(name, pName) == 0)
    {
      if (ppSong) *ppSong = p;
      return n;
    }
  }
  return -1;
}

void bmSoundInit(BmSound *pSound, const BmPack *pPack, int8_t *pEcho)
{
  (void)pEcho;
  memset(pSound, 0, sizeof(*pSound));
  pSound->pPack = pPack;
  pSound->musicVolume = pSound->musicTarget = 256;
  pSound->intensity = BM_SOUND_LAYERS - 1;
  if (!s_loaded) load();
  s_music = s_effect = -1;
  send(4, 0, 0);
  send(3, 0, 0);
  send(5, pSound->intensity, 0);
}

static bool playMusic(BmSound *pSound, const char *pName, bool ownMode)
{
  const uint8_t *p = NULL;
  int16_t n = songNumber(pSound->pPack, pName, &p);
  if (n < 0) return false;
  if (n == s_music && (status() & 2))
  {
    // Already playing: it goes on, back to full volume if it was fading.
    bmSoundFadeMusic(pSound, 256, 30, false);
    return true;
  }
  if (ownMode) bmSoundSetIntensity(pSound, BM_SOUND_SONG_INTENSITY(p[2] | p[3] << 8));
  s_music = n;
  s_volume = 255;
  pSound->musicVolume = pSound->musicTarget = 256;
  send(1, (uint8_t)n, 0);
  return true;
}

bool bmSoundPlayMusic(BmSound *pSound, const char *pName)
{
  return playMusic(pSound, pName, false);
}

bool bmSoundPlayRoomMusic(BmSound *pSound, const char *pName)
{
  return playMusic(pSound, pName, true);
}

void bmSoundStopMusic(BmSound *pSound)
{
  (void)pSound;
  s_music = -1;
  send(4, 0, 0);
}

bool bmSoundPlayEffectAt(BmSound *pSound, const char *pName, int8_t semitones)
{
  int16_t n = songNumber(pSound->pPack, pName, NULL);
  if (n < 0) return false;
  s_effect = n;
  send(2, (uint8_t)n, (uint8_t)semitones);
  return true;
}

bool bmSoundPlayEffect(BmSound *pSound, const char *pName)
{
  return bmSoundPlayEffectAt(pSound, pName, 0);
}

void bmSoundSetEffectEcho(BmSound *pSound, int8_t *pEcho)
{
  (void)pSound;
  (void)pEcho;
}

void bmSoundStopEffect(BmSound *pSound)
{
  (void)pSound;
  s_effect = -1;
  send(3, 0, 0);
}

bool bmSoundEffectIs(const BmSound *pSound, const char *pName)
{
  // The effect last started, while the sound processor says an effect plays.
  if (s_effect < 0 || !s_loaded || !(status() & 1)) return false;
  return songNumber(pSound->pPack, pName, NULL) == s_effect;
}

void bmSoundFadeMusic(BmSound *pSound, uint16_t volume, uint16_t frames, bool stop)
{
  pSound->musicTarget = volume > 256 ? 256 : volume;
  uint8_t target = (uint8_t)(pSound->musicTarget >= 256 ? 255 : pSound->musicTarget);
  uint8_t distance = (uint8_t)(target > s_volume ? target - s_volume : s_volume - target);
  uint16_t step = frames == 0 ? 255 : (uint16_t)((distance + frames - 1) / frames);
  if (step == 0) step = 1;
  if (step > 255) step = 255;
  s_volume = target;
  if (stop && target == 0) s_music = -1;
  send(stop ? 7 : 6, target, (uint8_t)step);
}

void bmSoundSetIntensity(BmSound *pSound, uint8_t level)
{
  pSound->intensity = level >= BM_SOUND_LAYERS ? BM_SOUND_LAYERS - 1 : level;
  send(5, pSound->intensity, 0);
}

void bmSoundSetRoom(BmSound *pSound, const BmSoundRoom *pRoom)
{
  // A room's acoustics are not played here (the DSP has one echo: the music's song's).
  (void)pSound;
  (void)pRoom;
}

void bmSoundFrame(BmSound *pSound, int8_t *pLeft, int8_t *pRight, uint32_t count)
{
  // The sound processor keeps its own time.
  (void)pLeft;
  (void)pRight;
  (void)count;
  pSound->frame++;
}

void bmHalAudioBuffers(int8_t **ppLeft, int8_t **ppRight)
{
  *ppLeft = *ppRight = NULL;
}
