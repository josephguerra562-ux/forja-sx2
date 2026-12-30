// SPDX-License-Identifier: GPL-3.0+
// 333 in the app (test version), "Pares juntos" ([Forja] GSParesJuntos): what pcsx2/GS/GSState.cpp counts and ps4/vm/HostVM.cpp writes
// in the "GS pares" line. Dragon Ball Z Budokai Tenkaichi 4 sends each piece of a fighter twice, an opaque pass with one context (A) and
// a pass that subtracts with the other (B), A1 B1 A2 B2 ...; here a run of them is drawn as two draws, every A and then every B.
#pragma once

#include <atomic>

#include "common/Pcsx2Defs.h"

namespace ForjaPares
{
	enum Counter : int
	{
		Pairs, // a B's palette loaded with its A waiting (counted on both sides of the A/B)
		Runs, // runs drawn (or, with mode 1, that would have been)
		Joined, // pairs drawn together (the same mesh, checked; those with nothing on screen don't count, here nor in Pairs)
		Saved, // draws left out
		Lone, // runs of one pair only: drawn as always
		MeshDiff, // a B whose indices or vertices aren't its A's
		Repeated, // a piece whose mesh is already in the run (the subtraction would count twice): the run ends before it
		// Why each run ended.
		CutUpload, // a transfer into the GS's memory
		CutPalette, // another texture or palette (TexA, PalB: whose)
		CutRegister, // another register, another kind of draw or order of them, the end of the frame
		CutMesh, // MeshDiff or Repeated
		CutLimit, // too many pieces or vertices
		TexA, // A's texture or palette changed
		PalB, // B's
		// Why a pair didn't start one.
		NoRule, // B isn't a second pass over A
		NoOverlap, // a texture or a palette inside what's being drawn
		NoSkipped, // this pair of textures failed lately
		NoMemory, // the GS's memory changed after the pending A's palette was loaded, or the palette loaded is another's
		OwnTicks, // the TSC's ticks this takes by itself, in one run of every 8
		OwnPairs, // the pairs in those runs
		Count
	};
}

// 545 in the app, "A/B por pasadas" (GS/GSState.cpp, ForjaAbFlush): runs drawn in two passes, their pieces and the draws made; then the runs whose
// slots aren't a pass and another over it, or read what's being drawn; the pairs with different triangles, and the batches a repeated
// piece ended.
enum ForjaAbPassCounter : int
{
	ForjaAbPassRuns,
	ForjaAbPassPieces,
	ForjaAbPassDraws,
	ForjaAbPassRule,
	ForjaAbPassReads,
	ForjaAbPassMesh,
	ForjaAbPassRepeated,
	ForjaAbPassKnown, // 573: runs whose registers said they can't be one draw, so nothing was prepared to find out
	ForjaAbPassLearned, // 573: times a set of registers was (still) found so
	ForjaAbPassWrong, // 573: runs that did join after their registers had been set aside
	ForjaAbPassAlone, // 573: runs of a single piece, drawn from their own buffers
	ForjaAbPassCount
};
// 579 in the app, "Material y luz en un dibujo" ([Forja] GSFunde; GS/ForjaGsFunde.h, GSState::ForjaAbFlush): the runs that went so, their pairs, the
// draws made for them, the runs prepared the short way; then the ones that couldn't (known already, the captures, the configurations), and the
// pieces without their pair (in the run's draw too, or on their own).
enum ForjaFundeCounter : int
{
	ForjaFundeRuns,
	ForjaFundePairs,
	ForjaFundeParts,
	ForjaFundeLights,
	ForjaFundeKnown,
	ForjaFundeNoCapture,
	ForjaFundeNoConf,
	ForjaFundeLeft,
	ForjaFundeCount
};
extern std::atomic<int> g_forja_gs_funde; // 0 off, 1 on (/data/ForjaSX2/vm-gs-funde-no turns it off)
extern std::atomic<int> g_forja_gs_funde_level; // each piece its own first mipmap level; 0: a sixteenth up for the whole run (its first version)
extern std::atomic<int> g_forja_gs_ab_light; // 0 as before (/data/ForjaSX2/vm-gs-ab-ligero-no)
extern u64 g_forja_funde_n[ForjaFundeCount]; // only the thread that draws touches them
extern u64 g_forja_funde_why[24]; // GSRendererHW::ForjaFundeMake's answers, and from 8 on ForjaFundeCapture's

extern std::atomic<bool> g_forja_gs_ab_regs; // 573: /data/ForjaSX2/vm-gs-firma-no turns both off
extern std::atomic<bool> g_forja_gs_ab_passes_auto; // 571: [Forja] GSABPorPasadas = 5, ps4/vm/HostVM.cpp turns the next one on when it's needed
extern std::atomic<bool> g_forja_gs_ab_passes_ceiling; // 571: it just came on by itself: the cycle skip takes a ceiling too (ps4/vm/main.cpp)
extern std::atomic<int> g_forja_gs_ab_passes; // [Forja] GSABPorPasadas: 0 off, 1 on, 2 (lab) without the exact blend of the joined second pass
extern u64 g_forja_ab_pass_n[ForjaAbPassCount]; // only the thread that draws touches them

extern std::atomic<int> g_forja_gs_pares; // the mode: 0 off, 1 measures (checks everything, draws piece by piece), 2 on, 3 A/B by windows
extern std::atomic<int> g_forja_gs_pares_side; // with 3: 0 as always (it only counts the pairs), 1 on
// Only the GS thread touches these (Host::OnPerformanceMetricsUpdated runs on it too).
extern u64 g_forja_pares_n[ForjaPares::Count];
extern bool g_forja_pares_off; // what was drawn didn't add up to what came: off until the app is opened again
