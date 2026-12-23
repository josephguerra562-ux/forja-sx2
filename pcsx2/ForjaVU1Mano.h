// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <atomic>

// 235 in the app, "VU1 a mano" ([Forja] VU1AMano, set at the game's start by ps4/vm/main.cpp; pcsx2/ForjaVU1Mano.cpp):
// 0 off, 1 "comprobar" (one run in 64 of Shadow of the Colossus's program 0x05b0 also done by hand on a copy and compared with
// microVU; microVU's result is kept), 2 "usar" (the first 256 eligible runs compared, then done by hand, one in 256 still
// compared; the first mismatch that matters turns it off for the session).
extern std::atomic<int> g_forja_vu1_mano;
// 266 in the app, "Recorte a mano" ([Forja] VU1AManoRecorte): with "VU1 a mano" in 2, the runs with a triangle for the clip routine
// done by hand too when no triangle needs the real clipper. 0 off, 1 on, 2 A/B through "Copia A/B" (B with it). Its own comparisons:
// armed after 64 clean ones; a mismatch turns off only this part.
extern std::atomic<int> g_forja_vu1_mano_recorte;
// 331 in the app, "Recortador a mano" ([Forja] VU1RecorteMano): over that one, the runs with a triangle for the real clipper by hand
// too. 0 off, 1 only compared with microVU (whose result is kept), 2 used once 256 of them came out the same in everything (memory,
// registers, XGKICKs and cycles), one run in 256 still compared, 3 A/B through "Copia A/B" (B with it). The first difference turns off
// only this part.
extern std::atomic<int> g_forja_vu1_recorte_real;
// 331: null but inside a comparison: mVU_XGKICK_ calls it with the address before it sends the packet.
extern void (*g_forja_vu1_kick_hook)(u32 addr);

// The VU thread, before a run that starts at 0x05b0 (MTVU.cpp). true: the run was done here (by hand, or by microVU inside a
// comparison) and VU1.cycle holds its cycles; false: run microVU as always.
bool ForjaVU1Mano(u32 run_cycles, u32 top);
