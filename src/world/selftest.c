/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

// The engine's self test (selftest.h): the arithmetic and memory routines the engine relies on
// (on the SNES the runtime's own), work RAM and save memory, then the device's own tests
// (bmHalSelfTest: on the SNES video and palette memory). Each a line: its name, "ok" or how
// many checks failed.

#include "selftest.h"

#include <string.h>

#include "hal.h"
#include "ui.h"

// (volatile: worked out while the game runs, not by the compiler.)
static volatile int32_t s_a = -123456, s_b = 789, s_c = 7;
static volatile uint32_t s_u = 0xDEADBEEFu, s_v = 0x01234567u, s_w = 1000u;
static volatile int16_t s_h = -1234, s_k = 321;

static int32_t testMultiply(void)
{
  int32_t bad = 0;
  bad += s_a * s_b != -123456 * 789;
  bad += s_u * s_v != 0xDEADBEEFu * 0x01234567u;
  bad += (int16_t)(s_h * s_k) != (int16_t)(-1234 * 321);
  bad += (int64_t)s_a * s_b * s_c != (int64_t)-123456 * 789 * 7;
  bad += (s_u >> 13) * s_w != (0xDEADBEEFu >> 13) * 1000u;
  return bad;
}

static int32_t testDivide(void)
{
  int32_t bad = 0;
  bad += s_a / s_c != -123456 / 7;
  bad += s_a % s_c != -123456 % 7;
  bad += s_u / s_w != 0xDEADBEEFu / 1000u;
  bad += s_u % s_w != 0xDEADBEEFu % 1000u;
  bad += s_v / s_u != 0x01234567u / 0xDEADBEEFu;
  bad += s_h / s_k != -1234 / 321;
  bad += s_u / (uint32_t)s_c != 0xDEADBEEFu / 7u;
  return bad;
}

static uint8_t s_ram[1024] BM_EWRAM_BSS;

static int32_t testMemory(void)
{
  int32_t bad = 0;
  uint8_t a[37], b[37];
  for (uint8_t i = 0; i < sizeof(a); i++) a[i] = (uint8_t)(i * 7 + 3);
  for (uint8_t n = 0; n <= 33; n += 3)
  {
    memset(b, 0xEE, sizeof(b));
    memcpy(b + 1, a + 2, n);
    bad += memcmp(b + 1, a + 2, n) != 0;
    bad += b[0] != 0xEE || b[1 + n] != 0xEE;
    if (n != 0)
    {
      b[n] ^= 1;   // the last byte copied differs
      bad += memcmp(b + 1, a + 2, n) == 0;
    }
  }
  memset(b, 0x5A, 9);
  for (uint8_t i = 0; i < 9; i++) bad += b[i] != 0x5A;
  memmove(a + 1, a, 20);
  for (uint8_t i = 1; i <= 20; i++) bad += a[i] != (uint8_t)((i - 1) * 7 + 3);
  return bad;
}

static int32_t testRam(void)
{
  int32_t bad = 0;
  static const uint8_t fills[3] = { 0x55, 0xAA, 0x00 };
  for (uint8_t f = 0; f < 3; f++)
  {
    for (uint16_t i = 0; i < sizeof(s_ram); i++) ((volatile uint8_t *)s_ram)[i] = (uint8_t)(fills[f] ^ (f == 2 ? i : 0));
    for (uint16_t i = 0; i < sizeof(s_ram); i++) bad += ((volatile uint8_t *)s_ram)[i] != (uint8_t)(fills[f] ^ (f == 2 ? i : 0));
  }
  return bad;
}

// The last byte of save memory written and read back, then put back as it was.
static int32_t testSave(void)
{
  uint8_t was = 0, got = 0;
  bmHalSaveRead(0x1FFF, &was, 1);
  uint8_t want = (uint8_t)~was;
  bmHalSaveWrite(0x1FFF, &want, 1);
  bmHalSaveRead(0x1FFF, &got, 1);
  bmHalSaveWrite(0x1FFF, &was, 1);
  return got != want;
}

static const struct
{
  const char *name;
  int32_t (*run)(void);
} s_tests[] = {
  { "multiply", testMultiply }, { "divide", testDivide }, { "memcpy memcmp", testMemory },
  { "work RAM", testRam },       { "save memory", testSave },
};

static void line(BmUi *ui, int col, int row, const char *name, int32_t failed)
{
  bmUiLabel(ui, col, row, name);
  if (failed == 0) bmUiLabel(ui, col + 21, row, "  ok");
  else
  {
    bmUiLabel(ui, col + 21, row, "F");
    bmUiNumber(ui, col + 22, row, failed, 3);
  }
}

int32_t bmSelfTest(BmUi *ui, int col, int row)
{
  int32_t failed = 0;
  uint8_t n = 0;
  for (uint8_t t = 0; t < sizeof(s_tests) / sizeof(s_tests[0]); t++, n++)
  {
    int32_t f = s_tests[t].run();
    failed += f != 0;
    line(ui, col, row + n, s_tests[t].name, f);
  }
  const char *name;
  int32_t f;
  for (uint8_t t = 0; bmHalSelfTest(t, &name, &f); t++, n++)
  {
    failed += f != 0;
    line(ui, col, row + n, name, f);
  }
  return failed;
}
