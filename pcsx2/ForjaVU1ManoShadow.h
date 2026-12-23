// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <atomic>

// 362 in the app, "VU1 a mano (Shadow)" ([Forja] VU1ManoShadow, set at the game's start by ps4/vm/main.cpp; pcsx2/ForjaVU1ManoShadow.cpp):
// the other VU1 programs of Shadow of the Colossus by hand (0x05b0, the hottest, is ForjaVU1Mano.cpp's). 0 off, 1 only compared (one run in
// 64 also done by hand on a copy and compared with microVU, whose result is kept), 2 each program used once 256 of its comparisons came
// out the same in everything (one in 256 still compared, one in 4096 of the ones that only copy; the first difference turns that program
// off for the session), 3 A/B through "Copia A/B" (B with it). 4 is the bench's: every run compared.
extern std::atomic<int> g_forja_vu1_mano_shadow;

// The VU thread, before a run (MTVU.cpp), with the key on. true: the run was done here (by hand, or by microVU inside a comparison or a
// measurement) and VU1.cycle holds its cycles; false: run microVU as always.
bool ForjaVU1ManoShadow(u32 run_cycles, u32 top, u32 itop, u32 start_pc);
