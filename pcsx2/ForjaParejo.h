// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (541 in the app), "Parejo" ([Forja] Parejo): two runs of a game that are the same, picture by picture. It is what playing with
// someone from Forja to Forja stands on (Joseph, 2026-12-26: "a través de forja, que puedan jugar los dos"): each PS4 runs the whole game and
// only the pads travel, so with the same pads at the same frame both games must stay the same for hours. 0 no; 1 one console, with a line of
// checksums at each frame to compare two runs (herramientas/autoprueba/comparar_parejo.py in the lab). 2 will be the two consoles.
#pragma once

#include "common/Pcsx2Defs.h"

class SettingsInterface;

namespace ForjaParejo
{
	enum Modo : int
	{
		kNo = 0,
		kHuellas = 1,
	};
	extern int g_modo; // set before VMManager::Initialize; it doesn't change while the game runs
	inline bool On() { return g_modo != kNo; }

	// A controller at one frame, in the DualShock 2's own values: what will travel.
	struct Mando
	{
		u16 botones = 0; // bit i: PadDualshock2::Inputs i, 0 PAD_UP ... 15 PAD_R3
		u8 lx = 0x7f, ly = 0x7f, rx = 0x7f, ry = 0x7f;
		u8 l2 = 0, r2 = 0;
	};
	static_assert(sizeof(Mando) == 8);

	// One touch of the test's script, in frames.
	struct Toque
	{
		enum Tipo : u8
		{
			kBoton,
			kIzquierda,
			kDerecha,
		};
		u32 desde, hasta;
		u8 puerto, tipo, boton, x, y;
	};

	void Preparar(int modo, const char* registro, u32 crc_juego, u32 compilacion);
	void Guion(const Toque& toque);
	// A player at random from that frame on, always the same one for a seed; 563: in each of those places (bit i: Pad::GetPad's i).
	void Azar(u32 semilla, u32 desde, u32 puestos = 1);
	void Local(u32 puerto, const Mando& mando); // this console's own controller, only kept
	void Cuadro(); // VMManager's PollInputOnCPUThread: the EE's thread, once a vsync, with the IOP still
	void Reinicio(); // the PS2 starts over, or a state was loaded: from frame 0
	u32 Cuadros();
	void Ajustes(SettingsInterface& si, const std::string& serial); // PCSX2's own keys, over the player's and under the lab's
	void Cerrar();
} // namespace ForjaParejo
