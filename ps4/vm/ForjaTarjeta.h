// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (652 in the app): the memory card of a match in línea. Everybody plays with the host's (ForjaEnvio.h takes it to them), and never with the
// file itself: with a copy in memcards/en-linea. The host's goes back to its card when the game ends; if the app closed before, when it opens again.
// A guest's own card isn't touched: its copy stays there, and Memoria o USB > Importar una partida can take a save out of it.
// 677 in the app: and while they play, what the game has just finished saving is already in the host's card (Asegura).
//
// Nothing of PCSX2 here but the cards' format, which has none either: tools/memcard/en_linea.cpp plays it in the PC, cut at each step.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ForjaTarjeta
{
	inline constexpr const char* kCarpeta = "/data/ForjaSX2/memcards/en-linea";
	using Bytes = std::vector<uint8_t>;
	using Suma = uint8_t[16]; // SHA-256's first half: ForjaEnvio::Ficha's

	// The host's card, to take it to the others; a new or a blank one, formatted. False: it isn't a whole card's file, or it can't be read.
	bool Lee(const std::string& tarjeta, Bytes& imagen);

	// The copy to play with, in this console: its name for MemoryCards/Slot1_Filename. Empty: it couldn't be, and there's no card.
	// suma: of what the others have; the host's card is read again, and has to be the same.
	std::string DelAnfitrion(const std::string& tarjeta, const std::string& serie, const Suma& suma);
	std::string DelInvitado(const std::string& serie, const Bytes& imagen, const std::string& cual = {});
	// 677 in the app: a guest's has the game and the day; the same name when it comes back to that match (675), before the host's card gets here.
	std::string DeInvitado(const std::string& serie, const std::string& cual); // cual: free words

	enum class Vuelta
	{
		NoHabia,
		Igual, // nothing was saved
		Guardada, // the card has what was saved in the match
		AMedias, // 677 in the app: cut with something after the last save that got to the card: the card has that save, and the rest stays in kCarpeta
		Aparte, // the card changed meanwhile: what was saved in the match stays in kCarpeta
		Fallo, // it couldn't be written; it's tried again when the app opens
	};
	// With no game open. cerrada: the game closed its copy; false: the app was cut, and if there's something in the copy after the last save that got to
	// the card whole, that is half a save: the card stays as it is, and the copy apart.
	Vuelta Devuelve(bool cerrada = true);
	// 677 in the app, with the game open and from a loose thread: copia, as it is once a save ended, goes to the host's card, in one step. The card of
	// before the match is kept only once.
	Vuelta Asegura(const Bytes& copia);
} // namespace ForjaTarjeta
