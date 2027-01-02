// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (670 in the app), "Punto común": a place of the game that every console of a room loads, the one that made it too, to go on from there
// all the same ("seguir donde vas": the match begins where the host's game was). It's a saved state with who it is at the end. Joseph, 2026-12-31:
// "crear la sala dentro del juego para que se unan".
//
//   One console:  Hacer(file, build, frame)   with its game as it is, in "Parejo" or not
//   All of them:  Cargar(file, build, frame)  with "Parejo" on, the same disc, the same memory card and the same bytes of that file
//   and then the same controllers at the same frames give the same game (tools/en_linea/punto.md: how it was measured in the PC).
//
// The same pair is for the middle of a match: whoever made it loads it too, because a saved state doesn't keep what "Parejo" counts on its own
// (VU_Thread::ParejoAtender's notices, the semaphores' and the threads' tables): loading it leaves all that at zero in every console.
// Both with the EE out of its loop (main.cpp: paused, from the outer loop; or before the first instruction), in the CPU thread.
//
// A state is read into PCSX2's own structures as it is, and a room's comes from somebody else. Cargar only takes one from this same build, and looks
// at the size of every part, and at every index and pointer that the emulator uses without looking, before the game runs one instruction.
// That makes an absurd one end in a message. It doesn't make safe one from somebody who wants to do harm: only in rooms with a code.
#pragma once

#include "common/Pcsx2Defs.h"

#include <string>

class Error;

namespace ForjaPunto
{
	constexpr const char* kApagado = "/data/ForjaSX2/vm-linea-punto-no"; // without it, and its row isn't there

	// Empty: done. Otherwise why, for the log. Hacer's kAMedias: not at this frame, at another one.
	constexpr const char* kAMedias = "the VU1's drawing is halfway";
	std::string Hacer(const std::string& archivo, u32 compilacion, u32 cuadro);
	std::string Cargar(const std::string& archivo, u32 compilacion, u32 cuadro);

	inline bool Cerca(u64 a, u64 b) { return a - b + 40'000'000 <= 80'000'000; } // a state's clocks: in a real one, less than a frame
	extern bool g_con_tarjeta; // Hacer's and Cargar's: the card goes with the point, whole, and "busy" is only for who doesn't take it (Sio.cpp)
	extern bool g_cargando; // Cargar's: SaveState.cpp asks the two below
	const char* Torcido(); // what is out of place in what was just read; null: nothing
	bool TorcidoElSonido(); // SPU2.bin's, apart: it is read later
} // namespace ForjaPunto
