// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app): what "Jugar en línea" (ForjaEnLinea.h) needs of the PS4: its address, the router's port, the names, and what the
// player reads when a room ends. The library makes the rooms (GameMenu.cpp) and main.cpp plays them.
#pragma once

#include "ForjaEnLinea.h"

#include <string>

namespace ForjaSala
{
	void Preparar(void (*frenar)(uint32_t microsegundos), bool (*esperando)(uint32_t ms, int lugar));
	bool MiCasa(int usuario, ForjaEnLinea::Casa& casa); // false: there's no BIOS
	std::string Nombre(const ForjaEnLinea::Vista& v, int lugar);
	std::string PorQue(const ForjaEnLinea::Vista& v); // in the player's language
	ForjaEnLinea::Juego Ficha(const std::string& serie, uint32_t crc, const std::string& titulo, const std::string& archivo);
	uint32_t Megas(const std::string& archivo);
} // namespace ForjaSala
