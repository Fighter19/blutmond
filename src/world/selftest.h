/*-
 * SPDX-License-Identifier: BSD-2-Clause OR MIT
 * Copyright (C) 2025 Blutmond contributors
 */

#pragma once

#include <stdint.h>

#include "ui.h"

/// Runs the engine's self test (selftest.c; the script function self_test, the Debug menu's
/// Self test row): a line on the UI layer for each test from (`col`, `row`) on, its name and
/// "ok" or F and how many of its checks failed. Returns how many tests failed.
int32_t bmSelfTest(BmUi *pUi, int col, int row);
