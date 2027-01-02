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
	bool UnaBios(const std::string& archivo, ForjaAbiertas::MiBios& bios); // 702 in the app: that file of the BIOS folder. False: it isn't there
	void MirarBios(); // the ones in the player's folder, once, from a thread of its own
	bool MisBios(std::vector<ForjaAbiertas::MiBios>& bios); // false: not yet
	std::string Nombre(const ForjaEnLinea::Vista& v, int lugar);
	std::string Titulo(const ForjaEnLinea::Vista& v); // the room's game, as whoever made it wrote it
	std::string PorQue(const ForjaEnLinea::Vista& v); // in the player's language
	ForjaEnLinea::Juego Ficha(const std::string& serie, uint32_t crc, const std::string& titulo, const std::string& archivo);
	uint32_t Megas(const std::string& archivo);

	// 653 in the app: the host's memory card in a match (ForjaTarjeta.h). With /data/ForjaSX2/vm-linea-tarjeta-no, the host's: without any, as the 1.15.
	std::string Tarjeta(const std::string& serie, uint32_t crc, const std::string& titulo = {}); // this console's copy of it, with the game already starting; empty: none
	bool TarjetaDeVuelta(const std::vector<uint8_t>& imagen); // 676 in the app, a guest's that comes back: the host's card, in that same copy
	// 672 in the app, "seguir donde vas": the host's, before ForjaEnLinea::Reanudar: its file. Tarjeta() above leaves everybody's ready.
	void MiPunto(const std::string& archivo);
	const std::string& Punto(); // where this console has it; empty: it isn't here
	void OlvidaPunto(); // it's loaded, or it won't be: a guest's copy is deleted, the host's stays
	void DevuelveTarjeta(bool cerrada = true); // cerrada, false: the app was cut (ForjaTarjeta.h); with no game: what was saved goes to the host's card. If it isn't so, the library says it (ultimo-error.txt)
	std::string AlQuedarSolo(const ForjaEnLinea::Vista& v); // where what is saved from there on goes

	// "Salas abiertas" (ForjaAbiertas.h): what this player is called there, and what they read.
	std::string NombreEnLinea(); // "Jugador 1234", or the one they wrote. Never the PS4's user
	std::string EnPantalla(const std::string& nombre); // that "Jugador" in this player's language
	bool PonNombre(const std::string& nombre); // empty: "Jugador 1234" again. False: it couldn't be saved
	bool Avisado(bool abre); // they already read what strangers can see of their house: going into a room, or with one of theirs open
	void YaAvisado(bool abre);
	std::string PorQue(ForjaAbiertas::Fallo fallo);
	std::string PorQueNo(const ForjaAbiertas::Fila& fila);

	// 645 in the app: the short code of the host's room, said at every turn of the menu. /data/ForjaSX2/vm-salas-corto-no: only the long ones, as the 1.15.
	bool HayCortos();
	void Invitar(const ForjaEnLinea::Vista& v, bool abierta);
	std::string PorQueCorto(ForjaAbiertas::Fallo fallo); // to whoever wrote one

	// 646 in the app: the notices of the rooms that others open. /data/ForjaSX2/vm-salas-aviso-no: never.
	bool ConAvisos(); // the player's setting; any thread
	bool PonAvisos(bool si); // false: it couldn't be saved
	void Avisar(std::vector<ForjaAbiertas::MiJuego>&& juegos); // the ones of the library, each time that it's read
	bool DiAviso(bool jugando); // if there's one: the console's own notice. True: it was given
	constexpr const char* kVolver = "/data/ForjaSX2/volver-salas"; // the library opens on the list (InGameMenuState.h, ROW_OPEN_ROOMS)
} // namespace ForjaSala
