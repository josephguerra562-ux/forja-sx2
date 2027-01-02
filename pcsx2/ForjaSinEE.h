// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 344 in the app (test version), "Cadena sin el EE" ([Forja] VifCadenaSinEE; ForjaSinEE.cpp): a VIF1 DMA chain that starts is read by the
// copy thread (the 252's, core 0), which leaves it as steps for the VU1's thread, a script for the GS's and the registers at the ends of
// each run of DMA tags ("tramo", ForjaCadenaTramos.h). The EE then takes a whole tramo at once instead of walking its tags. 0 off, 1 check
// (the EE walks every chain as always; of one in two what it wrote in the two rings, its registers and its clock are compared with the
// lists), 2 use, 3 A/B by Performance windows (A A B B, B without the EE). A chain, or a part of it, the lists don't cover goes the usual way.

#pragma once

#if defined(PCSX2_PS4)
#include "ForjaCadenaTramos.h"
#include "common/Pcsx2Defs.h"
#include <atomic>

extern bool g_forja_sinee_viva; // EE (Vif1_Dma.cpp): the running chain has its lists asked for

namespace ForjaSinEE
{
	extern std::atomic<int> g_modo;
	extern std::atomic<int> g_lado; // mode 3: 1 B (HostVM.cpp, each two windows)
	extern std::atomic<u32> g_espera; // 366 in the app, [Forja] VifSinEEEspera: EE cycles a chain may be left waiting for its lists, the game going on (0: walked)
	// 721 in the app, "Tope de la espera". A game only leaves each tag of its list alone until that tag would have been read: Need for Speed Most
	// Wanted changes the second one (where the next frame's list is, half built) 0,3 ms after its chain starts. With the copy thread held up (a picture
	// taken, 0,28 s) the chain was left waiting up to g_espera, and then the VIF1 went into the other list and the game stopped for good (3 of 3
	// pictures, 2027-01-01). Now:
	// - the game is left to go on only while its list is being copied: with no tag read in 40.960 of its cycles (0,14 ms), or 65.536 at the same tag,
	//   the EE walks the rest of that chain;
	// - the copy thread leaves a list the EE is walking ahead of it in (or is done with);
	// - and in a chain that's only checked, a list copied that late may be different: it doesn't turn this off (64 times a session).
	// Not in a game with VifSinEEEspera in its profile (Shadow, Bully): as before.
	extern std::atomic<bool> g_tope_auto; // /data/ForjaSX2/vm-vif-tope-no
	extern std::atomic<bool> g_gif; // 408 in the app, [Forja] VifSinEEGif: tramos of programs also while PATH3 sends
	extern std::atomic<bool> g_bits_dt; // 448 in the app, [Forja] VifSinEEBitsDT: also in a game that sets the VU1's D or T bit
	extern bool g_espera_gif; // 411 in the app: a tramo waits for PATH3's packet to end (the EE's thread only)
	bool Armada(); // modes 2 and 3: the first chains checked without a difference (mode 3's windows count from there)
	bool Vetada(); // a difference this session
	void Rearma(); // a state loaded: its chains are checked first again

	constexpr u32 kBufs = ForjaTramos::Reparto::kBufs, kListas = ForjaTramos::Reparto::kListas; // the copy's three buffers and one more
	extern std::atomic<int> g_seguidas; // 579 in the app, "Listas seguidas": 0, one chain a buffer, as before (/data/ForjaSX2/vm-vif-seguidas-no). Not without g_chicas: Battlefield 2 stopped
	// 579 in the app, "Cadenas chicas": the EE walks a chain of up to this many tags (0: none, as before; /data/ForjaSX2/vm-vif-chicas-no). Its list
	// saves nothing, and made it last as long as its copy took to come: with the frame cap off, Battlefield 2 waits for one of 2 tags with its
	// interrupts disabled (on the console it's long done by then), and if it wasn't over the game never knew.
	extern std::atomic<int> g_chicas;

	// main.cpp, each time a game's profile is read (its start, and any row of the menu saved while it runs). juego: its CRC. A difference, the
	// chains checked and the clock's factor are forgotten only with another game or another mode.
	void Enciende(int modo, u32 juego);

	// Why a chain isn't asked for.
	enum Motivo : u32
	{
		NO_VU1, // the VU1 not on its thread, or not instant
		NO_FORMA, // to memory, normal mode, or with data already in the channel
		NO_DMAC, // MFIFO or stall control on the VIF1
		NO_A_MEDIAS, // a code, an interrupt, a stall or a queued program from before
		NO_OTRA_VIA, // VIF in its thread, in runs or without the copy
		NO_ARREGLO, // a game fix that changes how the DMA goes
		NO_BITS_DT, // the VU1's D or T bit asked for
		NO_HILO, // no copy thread or no memory
		NO_BUFER, // none free
		NO_CORTADA, // the last chain didn't reach its end
		NO_VETO, // a difference this session
		NO_LADO_A, // mode 3's A, or mode 1's other chains
		NO_CHICA, // 579: a small chain
		NO_MOTIVOS,
	};
	// EE, dmaVIF1: whether the chain about to start is asked for (1 to check, 2 to use, 0 no: counted).
	int Decide();
	void NoPuede(u32 motivo);
	bool Reserva(); // the lists, once
	void Libera(); // and back, before any chain used them (no memory for the copy's fourth buffer)
	bool Libre(u32 buf); // nobody reads that buffer's lists or copies any more
	void PonCopia(u32 buf, u32* copia, u32 words); // the copy's memory in it
	int Elige(u32 otros); // the list for the chain about to start, or -1: no room. otros: a bit for each buffer the copy's old way has
	void Encarga(u32 k, u32 seq, int que); // its request written; the chain is on from here
	// The copy thread: list k's chain. Returns ForjaCadCopy's states.
	u32 Copia(u32 k, u32 max_tags);

	// EE, vif1Interrupt, before a tag is read (its place in the chain): true: a tramo was taken instead and the next step scheduled.
	bool Etiqueta(u32 etiqueta);
	// Before the chain's end: true: part of the last tramo's cycle skip was still owed and went now; the end is asked for again.
	bool Debe();
	void Fin(u32 etiquetas); // the chain's end, before its last programs' notices go
	// Cut, reset or written by the game: the usual way until its end. paga: the skip still owed goes to the clock (not with a state loaded or a
	// reset: it's another machine's). Before VU_Thread::Reset it has to come ahead of the WaitVU (SaveState.cpp, PreLoadPrep): it writes in the ring.
	void Corta(bool paga = false);
	// 447 in the app: cut because the game wrote the VIF1 or its channel, or started another chain, with this one running. A game that keeps
	// doing it doesn't wait for its chains, and the copy could be of half-written data: the way turns off for the session.
	void Toca();

	// List k and its copy, for the VU1's thread (MTVU_FORJA_TRAMO) and the GS's (MTGS::Command::ForjaTramo).
	const ForjaTramos::Paso* Pasos(u32 k);
	const ForjaTramos::EntradaGS* Guion(u32 k);
	const u32* CopiaDe(u32 k);
	const u32* AparteDe(u32 k);
	void Mal(u32 que); // the VU1's thread: a step it doesn't know (never: the way turns off)

	// A chain's end reached by the VU1's thread (MTVU_FORJA_SUELTA; t_ee: when the EE got there, host ticks >> 8) and by the GS's: list k is
	// free of them. kSinBufer: nothing of the chain was sent from a buffer, only the clock.
	constexpr u32 kSinBufer = ~0u;
	void FinVU(u32 k, u32 seq, u32 t_ee);
	void FinGS(u32 k, u32 seq);
	// The rings emptied without reading them: VU_Thread::Reset (its thread still), MTGS::ResetGS (EE), the GS thread's exit (the EE waits).
	void ReinicioVU();
	void ReinicioGS();
	void CierraGS();

	extern u64 g_etiquetas; // EE: tags taken in tramos (they never went through vif1SetupTransfer)

	// The log's lines since the last call (n: which, from 0; false: no more).
	bool Linea(u32 n, char* out, size_t size, double segundos);
} // namespace ForjaSinEE

// ForjaCadCopy's address map (Vif1_Dma.cpp).
const u32* ForjaCadMap(u32 addr, u32 bytes, bool& spr);
#endif
