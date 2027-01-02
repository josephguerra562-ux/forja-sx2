// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app), "Jugar en línea" (Joseph, 2026-12-26: "a través de forja, que puedan jugar los dos"; 2026-12-28: "debería valer
// todos los juegos, en dos o más consolas"): the games for several players in one console, each player in their own house. Every PS4 runs the
// whole game in "Parejo" (pcsx2/ForjaParejo.h) and only the controllers travel. Who makes the room is in the middle: the others talk to it, and to
// each other for their controllers when their routers let them (644).
//
// No server: the room's code is the address of who made it, a port, a secret number and a check, in 16 letters. The secret signs every
// datagram; nobody without the code is answered. Nothing of PCSX2 nor of the PS4 here: tools/en_linea/ plays it in the PC, with a bad network.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ForjaEnvio
{
	struct Paquete;
	struct Pieza;
} // namespace ForjaEnvio

namespace ForjaEnLinea
{
	constexpr int kLugares = 4;
	constexpr uint16_t kPuerto = 41021;
	constexpr uint16_t kProtocolo = 2; // 2 (631 in the app): the controllers' datagram says in ms how early they come. With a 1.15: Motivo::OtraVersion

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
		uint32_t tarjeta = 0; // 651 in the app: the memory card in the first slot, whole; 0: none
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
		Repartiendo, // 651 in the app: before Empezando, the host's memory card goes to the others (ForjaEnvio.h)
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
		OtraTarjeta, // 651 in the app: Acuerdo too; or the host's didn't get here
		SinPunto, // 672 in the app: it began from a place of the host's game, and that place couldn't be used, or this console doesn't take it
	};

	struct Persona
	{
		bool esta = false, tiene_juego = false, abrio = false, en_menu = false;
		int ping = -1; // to who made the room, in ms
		char nombre[20] = {};
		uint32_t quien = 0; // the host's, for Sacar: a place can be another one's a moment later
		int reparto = 0; // Repartiendo: how much of the card it has, out of 100; 675: or of the match's point
		bool vuelve = false; // 675 in the app: it fell, and it's coming back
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
		bool reabre = false; // 657 in the app: whoever made the room has begun the match from a game, and Forja is opening again there
		bool dificil = false; // the router gives another address for each one that calls: it's better that another player makes the room
		int retraso = 0, llamando_s = 0;
		double retraso_ms = 0; // 641 in the app: from when this console's controller is read to the frame it is for
		uint32_t separadas = 0; // the frame where the games stopped being the same (0: they are)
		uint32_t esperas = 0, esperado_ms = 0; // times the game waited for a controller of another house, and how long
		uint32_t frenado_ms = 0;
		bool con_tarjeta = false; // 651 in the app: the match is with the host's memory card; false: without any
		bool con_punto = false; // 672 in the app: it begins from where the host's game is (pcsx2/ForjaPunto.h), not from the beginning
		bool tarjeta_fallo = false; // the host's: it was going to be, and it couldn't be read
		uint32_t fecha = 0; // 654 in the app: the host's when it began (UTC, from 1970), with a card: what is saved in it has its date
		bool vuelven = false; // 675 in the app: whoever falls can come back to this match
		bool parada = false; // the match stands at a common point, for somebody who comes back
		bool vuelvo = false; // this console is the one that comes back
		bool despedida = false; // the room ended because whoever made it said so, and not because nothing comes from there: nobody can come back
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
		// 651 in the app, the host's: what the others need before the match (its memory card). From a loose thread: it can take its time. False: it
		// can't be. None: always without a card.
		bool (*piezas)(const Juego& juego, std::vector<ForjaEnvio::Pieza>& piezas) = nullptr;
		// 675 in the app, the host's, also from a loose thread: the match as it is at the common point where this console stands, for who comes back:
		// its place, and the card that is being played with. None: nobody can come back.
		bool (*piezas_vuelta)(const Juego& juego, std::vector<ForjaEnvio::Pieza>& piezas) = nullptr;
	};
	void Preparar(const Ganchos& ganchos);

	// 657 in the app: a room made with a game open. The match needs Forja to open again (main.cpp), so the host's room goes from one process to the
	// next: the same secret, the same port and the same people, who wait instead of giving it up. What it needs for that, and nothing else.
	struct Pase
	{
		uint32_t secreto = 0, bios = 0;
		uint16_t puerto = 0;
		uint8_t lugares = 2, multitap = 0, en_partida = 0, con_tarjeta = 0, estuvo_abierta = 0, con_punto = 0;
		uint32_t reparto = 0; // what the others are waiting for (ForjaEnvio.h); 0: nothing, they are opening the game
		Juego juego;
		struct
		{
			uint32_t id = 0; // 0: they left, or nobody was there
			uint8_t ip[4] = {};
			uint16_t puerto = 0, nada = 0;
			char nombre[20] = {};
		} persona[kLugares];
	};
	static_assert(sizeof(Pase) == 232);

	// 680 in the app: the voice (ForjaVoz.h), that the room only carries. From the network's thread, with the room's lock: none of them waits.
	struct GanchosVoz
	{
		// The next one of this console's, up to cabe bytes; 0: none. cual: another number, another room; estan: bit i, somebody else in that place.
		size_t (*sale)(uint32_t cual, bool dentro, bool abierta, int yo, uint8_t estan, uint8_t* d, size_t cabe) = nullptr;
		void (*llega)(int lugar, const uint8_t* d, size_t n) = nullptr; // whose it is, by its place and not by what it says
		void (*acaba)() = nullptr;
	};
	extern GanchosVoz g_voz; // before the first room

	// multitap: the ports where the game wants it when there are three or four (bit 0, bit 1); with two there's none.
	// secreto: the one of a room of another day, so that its code is the same if the address is (679 in the app); 0: a new one.
	bool Crear(const Juego& juego, int lugares, int multitap, const Casa& casa, uint32_t secreto = 0);
	bool Entrar(const std::string& codigo, const Casa& casa);
	bool EntrarA(const uint8_t ip[4], uint16_t puerto, uint32_t secreto, const Casa& casa); // tests
	bool Vuelta(const std::string& codigo); // the host's: a guest's code, to call it first
	void TengoElJuego(bool si); // a guest's, once the library has looked for it
	// The host's: everybody opens the game; with its memory card, once they all have it. reabre: this console has to open Forja again for it, and it's
	// the next process that sends the card.
	bool Empezar(bool reabre = false);
	bool Suspender(Pase& pase); // the host's, after Empezar(true): it closes with no goodbye. False: there's nobody left to play with
	// The host's, in the next process: Estado::Repartiendo or Empezando again. False: it's no good
	bool Reanudar(const Pase& pase, const Casa& casa);
	// 651 in the app, the host's memory card for everybody: Crear says yes when there's Ganchos::piezas.
	void ConTarjeta(bool si); // the host's, before Empezar
	// 672 in the app, "seguir donde vas": a place of the host's game goes too, and everybody opens it there. Ganchos::piezas brings it. Before
	// Empezar(true), and never in a room that is or was open to anybody: then it's no, whatever was asked.
	// guardado (679 in the app): it's a file of another day and not a game that is open: Empezar(false) takes it too.
	void ConPunto(bool si, bool guardado = false);
	// The guest's, before Entrar: it takes that place from this room. The program decides it: only when somebody gave this player the code. Without
	// it, a host that sends one ends in Motivo::SinPunto: a saved state is a stranger's program with the key to this emulator.
	void AceptaPunto(bool si);
	void NoEmpieces(); // the host's, while it goes out: the room as it was
	// Once the game is opening: a guest's, what came, whole (ForjaEnvio::Abre); the host's, only the list of what it sent. False: the match has none.
	bool Reparto(ForjaEnvio::Paquete& paquete);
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

	// 675 in the app, coming back to a match (Joseph, 2026-12-31: "si se desconecta, poder volver a conectar"). Whoever falls keeps their place, with
	// nothing pressed in it, and the others play on. When they are back with the game open, the host says a frame, and everybody stops right after
	// playing it. There each one that stayed makes the common point (pcsx2/ForjaPunto.h) and loads its own, which is the same game in all of them;
	// whoever comes back gets the host's, with the card. And once they all say the same sum, they go on from the next frame.
	//
	// The game's thread, with the EE out of its loop once Para says so (or after an AlJuego that leaves Ver().vuelvo):
	//    who stays: Hacer and Cargar, Parado(sum); then Ahora() until Sigue
	//    who comes: Ahora() until Trae; the card, Cargar, Parado(sum); then Ahora() until Sigue
	// sum: of the whole game once it's loaded; 0: it couldn't be at this frame, and the host looks for another one.
	extern bool g_volver; // this console can do all that: before the first room. Without it in any of them, as until now: the last one to go ends it
	bool Para(uint32_t cuadro); // after Cuadro: the EE has to leave its loop now
	void Parado(uint32_t suma);
	enum class Paso : uint8_t
	{
		Espera,
		Trae, // the host's point is here: to load it, and Parado
		Sigue, // everybody at the same place: desde is the next frame
		Fin, // the room ended: this console goes on alone with what it has
	};
	Paso Ahora(uint32_t& desde, ForjaEnvio::Paquete& paquete);
	void SigueSinEsperar(); // the host's, stopped: whoever is coming back can try again later

	// What a guest needs to come back to this match from a new process: the room's address and secret, and who it was.
	struct Billete
	{
		uint8_t ip[4] = {};
		uint16_t puerto = 0;
		uint32_t secreto = 0, id = 0;
	};
	bool MiBillete(Billete& billete); // false: it's no guest of a match where one can come back
	// As Entrar, and then as any other match: TengoElJuego, Estado::Empezando, AlJuego. abierto: this console still has the game open.
	bool Volver(const Billete& billete, const Casa& casa, bool abierto);
	uint32_t MiSecreto(); // the host's, to keep it with the match (ForjaVolver.h)

	// The code: 16 letters or numbers with no I, L, O nor U, in fours.
	std::string HacerCodigo(const uint8_t ip[4], uint16_t puerto, uint32_t secreto);
	bool LeerCodigo(const std::string& codigo, uint8_t ip[4], uint16_t& puerto, uint32_t& secreto);

	// 631 and 641 in the app: the delay in milliseconds and not in whole frames: each controller is read in the middle of a frame, just in time to
	// be in every console when its own begins, and sent once more a moment later. False (vm-linea-retraso-no): as the 1.15 did. Each console
	// decides its own delay: only one of them can have it off.
	extern bool g_retraso_fino;
	// 642 in the app: this console's controller right now, from the network's thread or the game's (with the lock: nothing of ForjaEnLinea can be
	// called there). False, or none: the last one that Cuadro was given, up to a frame old.
	extern bool (*g_leer)(Mando& mando);
	// 644 in the app: with three or four, the guests send their controllers to each other too, and not only through the host. In a room that was ever
	// open to anybody the host doesn't tell their addresses.
	extern bool g_vecinos;
	// 643 in the app: the game's thread, once a frame: the us that this console's screen wants this frame to begin later (ForjaPantalla.h).
	extern uint32_t (*g_pantalla)();

	// Tests: what the network does to each datagram that leaves (tools/en_linea/).
	struct RedMala
	{
		int perdidos = 0, ms = 0, vaiven_ms = 0; // of each 1000; one way
		bool sorda = false; // 675: and nothing comes in: with perdidos = 1000, the cable is out
		int torcidos = 0; // 675: of each 1000, with some of its bytes changed and signed all the same: somebody of the room who plays dirty
	};
	extern RedMala g_red_mala;
	extern uint32_t g_secreto_de_prueba; // Crear's, instead of a new one
	extern int g_sin_juego_ms; // how long an open room waits for a guest to have the game
	extern Mando (*g_guion)(uint32_t cuadro); // this console's controller by the frame it's for, whatever the delay is: two matches alike
} // namespace ForjaEnLinea
