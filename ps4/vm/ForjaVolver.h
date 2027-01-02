// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (675 to 679 in the app), coming back to a match (Joseph, 2026-12-31: "si se desconecta, poder volver a conectar ... así no pierde progreso,
// y que se guarde igual lo que se haga"). The room's side is in ForjaEnLinea.h. Here:
//  - what a console does at the common point, the same for the emulator and for the tests: EnElPunto;
//  - linea-billete.bin, a guest's: the match where it is, to come back to it without writing anything, even after closing Forja;
//  - partida-en-linea.bin, the host's: the match that was left, with the place where it was (partida-en-linea.p2s), to go on with it another day.
// With /data/ForjaSX2/vm-linea-volver-no none of it: as until the 1.15, whoever falls is out.
// Nothing of the PS4 nor of PCSX2: tools/en_linea/volver.cpp plays it in the PC.
#pragma once

#include "ForjaEnLinea.h"
#include "ForjaEnvio.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ForjaVolver
{
	constexpr const char* kApagado = "/data/ForjaSX2/vm-linea-volver-no";
	constexpr const char* kBillete = "/data/ForjaSX2/linea-billete.bin";
	constexpr const char* kPartida = "/data/ForjaSX2/partida-en-linea.bin";
	constexpr const char* kPunto = "/data/ForjaSX2/partida-en-linea.p2s"; // the match as it was the last time that everybody stood still, or when it was left
	constexpr int64_t kBilleteVale = 3 * 3600; // seconds after the last time that the guest was in it: it's written again while they play

	// What the common point asks of this console, from the game's thread with the EE out of its loop.
	struct Manos
	{
		uint32_t (*hace)() = nullptr; // this console's own point, made and loaded; the sum of its game then, 0: it can't be at this frame
		uint32_t (*trae)(ForjaEnvio::Paquete&& paquete) = nullptr; // the host's, loaded: the same
		void (*espera)(const ForjaEnLinea::Vista& v) = nullptr; // a moment, some ms: the picture and the controller
	};
	// True: everybody goes on from the frame "desde". False: the room ended, and this console goes on alone if its game was open.
	bool EnElPunto(const Manos& manos, uint32_t& desde);

	struct Recuerdo
	{
		ForjaEnLinea::Billete billete; // a guest's; of the host's only the secret
		ForjaEnLinea::Juego juego;
		std::string archivo; // the game's, in this console
		std::string nombres[ForjaEnLinea::kLugares]; // who was in it; empty: nobody
		int yo = 0, lugares = 2, multitap = 0;
		bool con_tarjeta = false;
		int64_t cuando = 0;
		std::string bios; // 702 in the app: the file of the one this console played it with
	};
	bool Guarda(const char* archivo, const Recuerdo& r, uint32_t compilacion); // whole or nothing
	// vale: seconds; 0: always. False: there's none, it's old, of another version or damaged; then it's deleted too.
	bool Lee(const char* archivo, Recuerdo& r, uint32_t compilacion, int64_t ahora, int64_t vale);
	void Borra(const char* archivo);

	// The emulator's (ForjaVolverPunto.cpp), from the CPU's thread with the EE out of its loop; the last one, from any thread while the game stands.
	// This console's own point; carga: and loaded, to go on from it as the others. Empty: done; ForjaPunto::kAMedias: at another frame.
	std::string HacePunto(const std::string& archivo, uint32_t compilacion, bool carga, uint32_t& suma);
	// The host's: tarjeta puts its card where this console's copy is (the emulator has it closed meanwhile). The game's sum; 0: it can't be.
	uint32_t TraePunto(ForjaEnvio::Paquete&& paquete, const std::string& archivo, uint32_t compilacion, bool (*tarjeta)(const std::vector<uint8_t>& imagen));
	bool PiezasPunto(const std::string& archivo, const std::string& tarjeta, std::vector<ForjaEnvio::Pieza>& piezas); // tarjeta: its file; empty: none
} // namespace ForjaVolver
