// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app): what "Jugar en línea" (ForjaEnLinea.h) needs of the PS4: its address, the router's port, the names, and what the
// player reads when a room ends. The library makes the rooms (GameMenu.cpp) and main.cpp plays them.
#pragma once

#include "ForjaAbiertas.h"
#include "ForjaEnLinea.h"

#include <string>
#include <vector>

namespace ForjaSala
{
	void Preparar(void (*frenar)(uint32_t microsegundos), bool (*esperando)(uint32_t ms, int lugar));
	// False: there's no BIOS. con: another one of the player's, for a room that plays with it; until BiosDeSiempre, and only its game.
	bool MiCasa(int usuario, ForjaEnLinea::Casa& casa, const ForjaAbiertas::MiBios* con = nullptr);
	void BiosDeSiempre();
	void MirarBios(); // the ones in the player's folder, once, from a thread of its own
	bool MisBios(std::vector<ForjaAbiertas::MiBios>& bios); // false: not yet
	std::string Nombre(const ForjaEnLinea::Vista& v, int lugar);
	std::string Titulo(const ForjaEnLinea::Vista& v); // the room's game, as whoever made it wrote it
	std::string PorQue(const ForjaEnLinea::Vista& v); // in the player's language
	ForjaEnLinea::Juego Ficha(const std::string& serie, uint32_t crc, const std::string& titulo, const std::string& archivo);
	uint32_t Megas(const std::string& archivo);

	// "Salas abiertas" (ForjaAbiertas.h): what this player is called there, and what they read.
	std::string NombreEnLinea(); // "Jugador 1234", or the one they wrote. Never the PS4's user
	std::string EnPantalla(const std::string& nombre); // that "Jugador" in this player's language
	bool PonNombre(const std::string& nombre); // empty: "Jugador 1234" again. False: it couldn't be saved
	bool Avisado(bool abre); // they already read what strangers can see of their house: going into a room, or with one of theirs open
	void YaAvisado(bool abre);
	std::string PorQue(ForjaAbiertas::Fallo fallo);
	std::string PorQueNo(const ForjaAbiertas::Fila& fila);
} // namespace ForjaSala
