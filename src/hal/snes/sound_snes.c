/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The sound engine's interface without sound. The engine mixes samples for the two channels
// of the GBA; the SNES has a sound processor of its own that wants a player written for it,
// and mixing on the main processor would take most of a frame and be heard by nobody.

#include "sound.h"

void bmSoundInit(BmSound *pSound, const BmPack *pPack, int8_t *pEcho)
{
  (void)pEcho;
  pSound->pPack = pPack;
}

bool bmSoundPlayMusic(BmSound *pSound, const char *pName)
{
  (void)pSound;
  (void)pName;
  return false;
}

bool bmSoundPlayEffect(BmSound *pSound, const char *pName)
{
  (void)pSound;
  (void)pName;
  return false;
}

void bmSoundSetEffectEcho(BmSound *pSound, int8_t *pEcho)
{
  (void)pSound;
  (void)pEcho;
}

bool bmSoundPlayRoomMusic(BmSound *pSound, const char *pName)
{
  (void)pSound;
  (void)pName;
  return false;
}

bool bmSoundPlayEffectAt(BmSound *pSound, const char *pName, int8_t semitones)
{
  (void)pSound;
  (void)pName;
  (void)semitones;
  return false;
}

void bmSoundStopEffect(BmSound *pSound)
{
  (void)pSound;
}

bool bmSoundEffectIs(const BmSound *pSound, const char *pName)
{
  (void)pSound;
  (void)pName;
  return false;
}

void bmSoundFadeMusic(BmSound *pSound, uint16_t volume, uint16_t frames, bool stop)
{
  (void)pSound;
  (void)volume;
  (void)frames;
  (void)stop;
}

void bmSoundSetIntensity(BmSound *pSound, uint8_t level)
{
  (void)pSound;
  (void)level;
}

void bmSoundSetRoom(BmSound *pSound, const BmSoundRoom *pRoom)
{
  (void)pSound;
  (void)pRoom;
}

void bmSoundFrame(BmSound *pSound, int8_t *pLeft, int8_t *pRight, uint32_t count)
{
  (void)pSound;
  (void)pLeft;
  (void)pRight;
  (void)count;
}

void bmHalAudioBuffers(int8_t **ppLeft, int8_t **ppRight)
{
  *ppLeft = *ppRight = NULL;
}
