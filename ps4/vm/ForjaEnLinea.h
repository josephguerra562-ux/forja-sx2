// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app), "Jugar en línea" (Joseph, 2026-12-26: "a través de forja, que puedan jugar los dos"; 2026-12-28: "debería valer
// todos los juegos, en dos o más consolas"): the games for several players in one console, each player in their own house. Every PS4 runs the
// whole game in "Parejo" (pcsx2/ForjaParejo.h) and only the controllers travel. Who makes the room is in the middle: the others talk to it.
//
// No server: the room's code is the address of who made it, a port, a secret number and a check, in 16 letters. The secret signs every
// datagram; nobody without the code is answered. Nothing of PCSX2 nor of the PS4 here: tools/en_linea/ plays it in the PC, with a bad network.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace ForjaEnLinea
{
	constexpr int kLugares = 4;
	constexpr uint16_t kPuerto = 41021;
	constexpr uint16_t kProtocolo = 1;

	// A controller at one frame: ForjaParejo::Mando, byte by byte.
	struct Mando
	{
		uint16_t botones = 0;
		uint8_t lx = 0x7f, ly = 0x7f, rx = 0x7f, ry = 0x7f, l2 = 0, r2 = 0;
		bool operator==(const Mando&) const = default;
	};
	static_assert(sizeof(Mando) == 8);

	struct Juego
	{
		char serie[16] = {};
		uint32_t crc = 0;
		uint32_t megas = 0; // its file's size: which one, when somebody has two copies
		char titulo[60] = {};
	};

	// ForjaParejo::Acuerdo and the build: what has to be the same before the first frame.
	struct Acuerdo
	{
		uint32_t compilacion = 0, procesador = 0, bios = 0, disco = 0, traductor = 0, idioma = 0;
	};

	// This console, for who meets it in a room. The BIOS goes first: two different ones aren't the same PS2, and the game would open for nothing.
	struct Casa
	{
		uint16_t compilacion = 0;
		uint32_t bios = 0;
		char bios_nombre[40] = {};
		std::string nombre; // the player's
	};

	enum class Estado : uint8_t
	{
		Cerrado,
		Abriendo, // looking for this console's address
		Sala, // the host's: waiting for people
		Llamando, // a guest's: no answer yet
		Dentro, // a guest's: in the room
		Empezando, // the game is opening in every console
		Jugando,
		Solo, // the room ended with the game running: it goes on with this console's controller
	};

	enum class Motivo : uint8_t
	{
		Ninguno,
		SinRed,
		CodigoMal,
		OtraVersion, // of Forja
		SalaLlena,
		YaEmpezo,
		SeFueLaSala, // who made it left, or its connection fell
		SeFueElOtro,
		OtrosAjustes, // these five: Acuerdo
		OtraBios,
		OtroDisco,
		OtraMemoria,
		OtroIdioma,
		TardoMucho, // to open the game
		SeSepararon, // the games aren't the same any more
		Salio, // this player
		TeSacaron, // whoever made the room took this player out
		SinJuego, // an open room keeps no place for who doesn't have its game
	};

	struct Persona
	{
		bool esta = false, tiene_juego = false, abrio = false, en_menu = false;
		int ping = -1; // to who made the room, in ms
		char nombre[20] = {};
		uint32_t quien = 0; // the host's, for Sacar: a place can be another one's a moment later
	};

	struct Vista
	{
		Estado estado = Estado::Cerrado;
		Motivo motivo = Motivo::Ninguno;
		int de_quien = -1; // whose fault, when it's another player's
		bool anfitrion = false;
		int yo = 0, lugares = 2, personas = 0, multitap = 0;
		Persona persona[kLugares];
		Juego juego;
		std::string codigo; // the room's; a guest's own, to send back when nobody answers
		uint8_t en_partida = 0; // bit i: the place i plays; the PS2's controllers go in this order
		char su_bios[40] = {}; // the room's, when that's why this console can't come in
		bool alcanzable = false; // the host's: the router opened the port, or it gives the same address to everybody
		bool solo_casa = false; // the code is this house's address: nothing outside answered yet
		bool abierta = false; // anybody can come in from the list (ForjaAbiertas.h)
		bool estuvo_abierta = false; // it is, or it was with this same code: there may be strangers, and they read the names
		bool dificil = false; // the router gives another address for each one that calls: it's better that another player makes the room
		int retraso = 0, llamando_s = 0;
		uint32_t separadas = 0; // the frame where the games stopped being the same (0: they are)
		uint32_t esperas = 0, esperado_ms = 0; // times the game waited for a controller of another house, and how long
		uint32_t frenado_ms = 0;
	};

	struct Ganchos
	{
		bool (*resolver)(const char* nombre, uint8_t ip[4]) = nullptr;
		bool (*mi_ip)(uint8_t ip[4]) = nullptr;
		void (*registro)(const char* linea) = nullptr;
		void (*abrir_puerto)(uint16_t puerto) = nullptr; // asks the router; it answers with PuertoAbierto from any thread
		void (*cerrar_puerto)(uint16_t puerto) = nullptr; // the host's room ended; from the network's thread, which doesn't wait
		void (*frenar)(uint32_t microsegundos) = nullptr; // the game's thread, inside Cuadro: this console is ahead of the others
		// The game's thread while it waits: how long so far and for whom. False: the player doesn't want to wait more.
		bool (*esperando)(uint32_t ms, int lugar) = nullptr;
		void (*hilo)() = nullptr; // the network's thread, when it begins: its name and its core
	};
	void Preparar(const Ganchos& ganchos);

	// multitap: the ports where the game wants it when there are three or four (bit 0, bit 1); with two there's none.
	bool Crear(const Juego& juego, int lugares, int multitap, const Casa& casa);
	bool Entrar(const std::string& codigo, const Casa& casa);
	bool EntrarA(const uint8_t ip[4], uint16_t puerto, uint32_t secreto, const Casa& casa); // tests
	bool Vuelta(const std::string& codigo); // the host's: a guest's code, to call it first
	void TengoElJuego(bool si); // a guest's, once the library has looked for it
	bool Empezar(); // the host's: everybody opens the game
	// The host's, before the match: that player goes out, and nobody comes back from that address while the room has this code.
	bool Sacar(int lugar, uint32_t quien);
	void Salir(Motivo motivo = Motivo::Salio);
	void PuertoAbierto(bool si);
	void EnMenu(bool si); // the player paused this console
	void Abierta(bool si); // the host's: the room is in the list
	// The host's: another secret, so that the code that strangers got is of no use any more. False: there's somebody inside, and it stays.
	bool CodigoNuevo();
	void Titulo(const std::string& titulo); // the host's: what the others read of the game from now on
	void MiNombre(const std::string& nombre); // what the others read of this player from now on
	Vista Ver();
	bool Activa(); // in a room, the game not started or already in it

	// The game's thread. AlJuego: everybody has opened the game and it's the same one (it waits for them); false: Ver().motivo.
	bool AlJuego(const Acuerdo& mio);
	// This console's controller for that frame goes to the others, and everybody's come. False: the room ended (Solo): only this one's.
	bool Cuadro(uint32_t cuadro, const Mando& mio, Mando de_todos[kLugares]);
	void Huella(uint32_t cuadro, uint32_t suma); // of the game at that frame, to know that they are still the same

	// The code: 16 letters or numbers with no I, L, O nor U, in fours.
	std::string HacerCodigo(const uint8_t ip[4], uint16_t puerto, uint32_t secreto);
	bool LeerCodigo(const std::string& codigo, uint8_t ip[4], uint16_t& puerto, uint32_t& secreto);

	// Tests: what the network does to each datagram that leaves (tools/en_linea/).
	struct RedMala
	{
		int perdidos = 0, ms = 0, vaiven_ms = 0; // of each 1000; one way
	};
	extern RedMala g_red_mala;
	extern uint32_t g_secreto_de_prueba; // Crear's, instead of a new one
	extern int g_sin_juego_ms; // how long an open room waits for a guest to have the game
	extern Mando (*g_guion)(uint32_t cuadro); // this console's controller by the frame it's for, whatever the delay is: two matches alike
} // namespace ForjaEnLinea
