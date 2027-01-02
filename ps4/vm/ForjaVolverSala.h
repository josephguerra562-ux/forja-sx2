// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (675 to 679 in the app): what coming back to a match (ForjaVolver.h) keeps in this PS4 and when, for the library and for the game.
#pragma once

#include "ForjaAbiertas.h"
#include "ForjaVolver.h"

#include <string>

namespace ForjaVolver
{
	// The match, from the game's thread. Empieza: it begins with that file of this console. Cuida, every few seconds: the guest's ticket is written again
	// while the match goes on, and it's deleted if whoever made the room closed it.
	void Empieza(const std::string& archivo);
	void Cuida(const ForjaEnLinea::Vista& v);
	bool HayVuelta(); // the game goes on alone, and this console can go back to its match
	bool Propia(); // this console made the room of the match that it's playing, or that it played until now

	// A guest's match to come back to. Empty: it's calling the room, as with a code; otherwise why not, in the player's language.
	bool Billete(Recuerdo& r);
	std::string Vuelve(const Recuerdo& r, int usuario, bool abierto, const ForjaAbiertas::MiBios* bios = nullptr);

	// The host's match, with its place in kPunto already made: to go on another day.
	void DejaPartida();
	bool Partida(Recuerdo& r);

	std::string Quienes(const Recuerdo& r); // the other ones, by their names
	std::string Dia(int64_t cuando); // 31/12

	// 677: what the game has just finished saving in the host's copy goes to its card, from a loose thread. Every second or so, from the game's.
	void AseguraTarjeta();
	void EsperaTarjeta(); // before ForjaSala::DevuelveTarjeta
} // namespace ForjaVolver
