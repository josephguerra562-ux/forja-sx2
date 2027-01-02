// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (657 in the app): a room made with a game open. Changing the game closes the emulator and opens it again (main.cpp's end:
// Vulkan can't start twice in one process), so what comes next goes through two small files that are read once and deleted:
//  - sala-reabre.bin: whoever made the room began the match. The new process goes on with the same room and opens the game without the library.
//  - ir-a-sala.txt: a player goes into somebody else's room, by its code or by its place in the list of open ones. The library does it.
// Nothing of the PS4 here: tools/en_linea/ tries them in the PC.
#pragma once

#include "ForjaEnLinea.h"

#include <cstdint>
#include <string>

namespace ForjaReabrir
{
	constexpr const char* kPase = "/data/ForjaSX2/sala-reabre.bin";
	constexpr const char* kDestino = "/data/ForjaSX2/ir-a-sala.txt";
	constexpr int64_t kVale = 180; // seconds: later than that nobody is waiting any more

	struct Partida
	{
		ForjaEnLinea::Pase pase;
		std::string juego; // the game's file
		// 672 in the app, "seguir donde vas": where the place of the game is that everybody begins from (pcsx2/ForjaPunto.h), for the new process to
		// send it (ForjaSala::MiPunto). Empty: from the game's beginning.
		std::string estado;
	};
	bool Guarda(const char* archivo, const Partida& partida, uint32_t compilacion, int64_t ahora);
	bool Toma(const char* archivo, Partida& partida, uint32_t compilacion, int64_t ahora); // it deletes the file, good or not

	struct Destino
	{
		std::string codigo; // the room's, 16 letters
		std::string id; // or an open one's, as ForjaAbiertas::Sala::id
	};
	bool GuardaDestino(const char* archivo, const Destino& destino, int64_t ahora);
	bool TomaDestino(const char* archivo, Destino& destino, int64_t ahora);
} // namespace ForjaReabrir

// 658 in the app, main.cpp, any thread: out of the game that is open, into a room: its code, or the id of one of the open ones. The player has
// already been told that what isn't saved is lost. False: nothing happens, it couldn't be written.
bool ForjaIrASala(const std::string& code, const std::string& id);

// 672 in the app, main.cpp, "seguir donde vas". The menu's thread, with the game still: the place where it is, to a file, for the match to begin there.
// Empty: it's done; otherwise why not, for the player. ForjaHayPunto: false with /data/ForjaSX2/vm-linea-punto-no.
std::string ForjaGuardaPunto();
bool ForjaHayPunto();
