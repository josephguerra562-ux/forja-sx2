// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <atomic>

// 347 in the app, "VU1 a mano (Bully)" ([Forja] VU1ManoBully, set at the game's start by ps4/vm/main.cpp; pcsx2/ForjaVU1Mano2120.cpp): Bully's
// hottest VU1 microcode by hand, the draws that start at 0x2120 and at its own 0x0000. 0 off, 1 compared (one run in 64 also done by hand on
// a copy and compared with microVU, whose result is kept), 2 used once 256 comparisons came out the same in everything (one in 256 still
// compared, one in 1024 after 4096; the first difference turns it off for the session), 3 A/B through "Copia A/B" (B with it).
extern std::atomic<int> g_forja_vu1_mano_bully;

// The VU thread, before a run that starts at 0x2120 or 0x0000 (MTVU.cpp). true: the run was done here (by hand, or by microVU inside a
// comparison) and VU1.cycle holds its cycles; false: run microVU as always.
bool ForjaVU1ManoBully(u32 run_cycles, u32 top, u32 itop, u32 start_pc);
