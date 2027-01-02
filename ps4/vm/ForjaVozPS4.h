// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (681 in the app): the voice of a room (ForjaVoz.h) in the PS4, for the menus.
#pragma once

#include <string>

namespace ForjaVoz
{
	// Before the first room. Nothing is opened, nor does any thread begin, until there's one. /data/ForjaSX2/vm-voz-no: there's no voice.
	void Preparar();

	struct Vista
	{
		bool hay = false; // in a room, with the voice on
		bool micro = false; // this console's
		bool abierta = false; // the room: strangers can listen
		bool sin_micro = false; // it's on, and nothing is plugged in
		int fallo = 0; // the PS4's, if it doesn't let the microphone be used
		bool frenada = false; // keeping quiet for a while: the network or the console have no room for it
		int volumen = 100;
		struct Persona
		{
			bool habla = false, micro = false, callado = false;
			bool operator==(const Persona&) const = default;
		} persona[4];
		bool operator==(const Vista&) const = default;
	};
	Vista Ver(); // any thread; no lock
	void Micro(bool si);
	void Volumen(int pasos); // up or down, around
	void Callar(int lugar);
	bool SeAbrio(); // once: the microphone went off because the room is open to everybody now

	// The rows, the same in the room (GameMenu.cpp) and in the game's menu (main.cpp).
	std::string TextoMicro(const Vista& v); // Sí, No...
	std::string AyudaMicro(const Vista& v);
	const char* AyudaVolumen();
} // namespace ForjaVoz
