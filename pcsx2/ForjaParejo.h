// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (541 in the app), "Parejo" ([Forja] Parejo): two runs of a game that are the same, picture by picture. It is what playing with
// someone from Forja to Forja stands on (Joseph, 2026-12-26: "a través de forja, que puedan jugar los dos"): each PS4 runs the whole game and
// only the pads travel, so with the same pads at the same frame both games must stay the same for hours. 0 no; 1 one console, with a line of
// checksums at each frame to compare two runs (herramientas/autoprueba/comparar_parejo.py in the lab). 2 (569): several consoles, with the
// controllers that come by the network (ps4/vm/ForjaEnLinea.h).
#pragma once

#include "common/Pcsx2Defs.h"

#include <atomic>
#include <string>

class SettingsInterface;

namespace ForjaParejo
{
	enum Modo : int
	{
		kNo = 0,
		kHuellas = 1,
		kEnLinea = 2,
	};
	extern int g_modo; // set before VMManager::Initialize; it doesn't change while the game runs
	inline bool On() { return g_modo != kNo; }
	// 568 in the app: this start will have it. main.cpp knows it from the moment the game is chosen, a while before On(): what each console has
	// of its own (the player's file and patches, the settings center's copies, the language, a test's files) is left out from there on.
	extern int g_pedido; // the mode; 0 none
	inline bool Pedido() { return g_pedido != 0 || On(); }
	bool Marca(const char* archivo); // a test's file (/data/ForjaSX2/vm-...) is there: never in "Parejo", it would be there in one console only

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

	extern u32 g_eventos_desde; // the lab's ParejoDetalle over 1: from that frame, 140 frames with each event test (<file>.eve)
	extern bool g_anota;
	void Anota(u32 donde);
	extern bool g_detalle; // 569, the lab's [Forja] ParejoDetalle: the EE's events and counters as they are, not only their checksum
	void Preparar(int modo, const char* registro, u32 crc_juego, u32 compilacion);
	void Guion(const Toque& toque);
	// A player at random from that frame on, always the same one for a seed; 563: in each of those places (bit i: Pad::GetPad's i).
	void Azar(u32 semilla, u32 desde, u32 puestos = 1);
	void Local(u32 puerto, const Mando& mando); // this console's own controller, only kept
	Mando Escrito(u32 puesto, u32 cuadro); // what the test's script and Azar press there; the frames of a place in order

	// 569 in the app: with several consoles. main.cpp sets them before the first frame, with ForjaEnLinea behind. The frame is counted from the
	// start and never goes back. g_red gives this console's controller and gets everybody's, by the PS2's places (Pad::GetPad); it can wait.
	extern void (*g_red)(u32 cuadro, const Mando& mio, Mando* puestos);
	extern void (*g_red_huella)(u32 cuadro, u32 suma); // once a second, to know that the games are still the same one
	extern std::atomic<bool> g_esperando_red; // the game is stopped waiting for another console: it isn't a hang
	u32 Suma(const void* datos, size_t n);
	void Cuadro(); // VMManager's PollInputOnCPUThread: the EE's thread, once a vsync, with the IOP still
	void Reinicio(); // the PS2 starts over, or a state was loaded: from frame 0
	u32 Cuadros();
	void Ajustes(SettingsInterface& si, const std::string& serial); // PCSX2's own keys, over the player's and under the lab's
	void Cerrar();

	// 568 in the app: what has to be the same in every console before the first frame, by parts: what they will compare when they meet, and
	// what tells two of them apart in a test. How the picture looks isn't in it.
	struct Acuerdo
	{
		u32 procesador = 0; // [EmuCore/CPU], [Speedhacks] and [Gamefixes] as they are in use
		u32 bios = 0; // all of it, not only its version
		u32 disco = 0; // its blocks, its kind and its first sectors: the CRC of a game is only its program's
		u32 traductor = 0; // bit 0 fastmem, 1 its guards, 2 the quads, 3 the code near the program: they decide where a block of code ends
		u32 idioma = 0;
	};
	Acuerdo Acordar(); // after VMManager::Initialize and before the first instruction: nothing else is reading the disc then
	Acuerdo Empezar(); // there: it goes to the log and to the test's file
} // namespace ForjaParejo
