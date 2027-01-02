// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, "Salas abiertas" (Joseph, 2026-12-29: "salas abiertas para que cualquier persona se pueda unir sin ningún código, y te pueda asomar
// ahí qué juego está jugando"): the list of the rooms that anybody can go into. A small server keeps it; the game goes on from console to console
// (ForjaEnLinea.h) and without the server the rooms with a code are as always. The routes: PROTOCOLO.md, in the server's folder.
//
// What comes from the server was written by strangers: every size, number and letter is looked at here before anything else sees it. Nothing of
// PCSX2 nor of the PS4: tools/en_linea/abiertas.cpp plays it in the PC, with broken answers and with the server itself.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ForjaAbiertas
{
	constexpr size_t kMaxLista = 96 * 1024, kMaxRespuesta = 8 * 1024; // the most that is read of an answer
	constexpr size_t kMaxSalas = 200;
	constexpr size_t kNombre = 19; // letters' bytes: ForjaEnLinea::Persona::nombre

	enum class Fallo : uint8_t
	{
		Ninguno,
		SinServidor, // there's none yet, or it's another thing
		NoContesta,
		Despacio, // too many requests from this house
		OtraDireccion, // this house's address on the web isn't the one in the code
		LlaveMala,
		NoEsta,
		Llena,
		YaEmpezo,
		OtraVersion,
		YaTienesDos,
		Lleno,
		Nuestro, // this program asked wrong: it isn't asked again
	};

	// Of the list, already clean. The game's title doesn't travel: each console puts its own, and nobody writes in everybody's menu. The only words
	// that a stranger can choose are the player's name.
	struct Sala
	{
		std::string id, serie, nombre, bios_nombre, pais;
		uint32_t crc = 0, megas = 0, bios = 0;
		int compilacion = 0, lugares = 2, personas = 1, hace_s = 0;
		bool jugando = false;
	};

	// ------------------------------------------------------------------------------------------------------------- the server's answers

	// Letters that can be drawn, in whole ones and up to that many bytes: no controls, no marks that turn the writing around, no quotes nor <>.
	std::string Limpia(std::string_view texto, size_t bytes);
	bool EsSerie(std::string_view texto); // "SLES-53443": a game without one can't be in the list
	bool EsBios(std::string_view texto); // "Europe v2.20"
	// salas.txt: its first line that isn't empty nor a "#" comment; https, the name of a site and nothing else. prueba: also http, a number and a
	// port, of this house. False: there's none.
	bool LeerDireccion(std::string_view texto, bool prueba, std::string& base);

	struct Dicho // what any of them can say
	{
		Fallo fallo = Fallo::NoContesta;
		int espera_s = 0; // before asking the same again
		std::string campo; // Nuestro: the one that is wrong, for the log
	};
	Dicho LeerSalas(int http, std::string_view cuerpo, std::vector<Sala>& salas);
	Dicho LeerAbrir(int http, std::string_view cuerpo, std::string& id, std::string& llave, int& caduca_s, int& cada_s);
	Dicho LeerSigo(int http, std::string_view cuerpo, int& caduca_s, int& cada_s, std::vector<std::string>& llaman);
	Dicho LeerEntrar(int http, std::string_view cuerpo, std::string& codigo);
	Dicho LeerBien(int http, std::string_view cuerpo); // the ones that only say yes
	Dicho LeerCorto(int http, std::string_view cuerpo, std::string& corto, std::string& llave, int& caduca_s, int& cada_s);
	Dicho LeerNuevas(int http, std::string_view cuerpo, std::vector<Sala>& salas, int& cada_s);
	// 645 in the app: five letters, as people read and write them: the short code of a room, and not its own one of sixteen.
	bool EsCorto(std::string_view texto, std::string& corto);

	// ------------------------------------------------------------------------------------------------------- which ones this console can go into

	struct MiJuego
	{
		std::string serie, titulo;
		uint32_t crc = 0, megas = 0;
		std::string base; // its name in Forja's database, the same for the disc of another region
	};
	struct MiBios
	{
		uint32_t suma = 0;
		std::string nombre; // "Europe v2.20"
		std::string archivo;
	};
	struct Yo
	{
		int compilacion = 0;
		std::vector<MiJuego> juegos;
		std::vector<MiBios> bios; // the player's own first
	};
	enum class Puede : uint8_t
	{
		Si,
		YaEmpezo,
		Llena,
		SinJuego,
		OtraCopia, // of another region, or another version of it
		OtraVersion, // of Forja
		OtraBios,
	};
	struct Fila
	{
		Sala sala;
		Puede puede = Puede::SinJuego;
		int juego = -1, bios = -1; // of Yo's; bios: the one to go in with
		std::string titulo; // this console's name for it; empty: nobody here knows that game
	};
	Fila Mira(const Sala& sala, const Yo& yo, const std::string& titulo_de_la_base);
	// The ones it can go into first, then the ones waiting, the full ones and the ones playing; each group as the server gives it.
	void Ordena(std::vector<Fila>& filas);
	bool MismoTitulo(std::string_view a, std::string_view b); // without what tells the editions apart

	// -------------------------------------------------------------------------------------------------- this player's name in the list, saved

	struct Mio
	{
		int numero = 0; // "Jugador 1234": thrown once, it says nothing of the player nor of the console
		std::string nombre; // the one that they wrote; empty: the other
		bool guardado = false; // the number was already in the file
		int avisado = 0; // what they know that strangers can see of their house: 1 going into a room, 2 with a room of theirs open too
		bool hermana = false; // BiosTools.h's test of two BIOS that only differ in their region: only by hand, in the file
		bool avisos = true; // 646 in the app: to be told of the new rooms
	};
	Mio LeerMio(const char* archivo, uint32_t azar); // numero is never 0
	bool GuardarMio(const char* archivo, const Mio& mio);

	// ------------------------------------------------------------------------------------- the thread that talks to the server; the menu never waits

	struct Ganchos
	{
		// One request of that thread; post null: GET. False: no whole answer.
		bool (*pedir)(const std::string& url, const std::string* post, int& http, std::string& cuerpo, size_t maximo) = nullptr;
		void (*soltar)() = nullptr; // nothing to ask for a while: the connection can go
		void (*registro)(const char* linea) = nullptr; // never codes, addresses, keys nor names
		void (*hilo)() = nullptr; // when it begins: its name and its core
		bool (*de_prueba)(std::string& base) = nullptr; // the lab's own server, instead of salas.txt
		void (*vuelta)(const std::string& codigo) = nullptr; // a guest whose router needs the room to call first (ForjaEnLinea::Vuelta)
		bool (*bios)(std::vector<MiBios>& bios) = nullptr; // 646: this player's, for the notices. False: not yet
		const char* avisadas = nullptr; // 646: the file with the rooms that they were already told of
	};
	struct Plazos // ms; tests shorten them
	{
		int lista = 12000, sigo = 20000, minimo = 5000, otra_vez = 15000, ocioso = 8000, entre_vueltas = 6000, segundo = 1000;
		int quieto = 300000, lista_quieto = 120000; // 700: the list left on the screen with nobody at the controller is asked for ten times less
		int primer_aviso = 15000, entre_avisos = 300000; // 646: the first question after opening the app; the least between two notices
	};
	void Preparar(const Ganchos& ganchos, const std::string& donde, const Plazos& plazos = {}); // donde: salas.txt's address
	void Parar(); // tests: the thread ends

	void Buscar(); // whether there is a server and it answers: Servidor() and HayLista() say it later
	void Mirar(bool si); // the list is on the screen: only then it's asked for
	void Toco(); // 700: a button, with the list on the screen
	struct Lista
	{
		bool buscando = true; // nothing has come yet
		Fallo fallo = Fallo::Ninguno; // the last time's; what came before stays
		uint32_t vez = 0; // one more at each change
		std::vector<Sala> salas;
	};
	uint32_t VezLista();
	Lista VerLista();
	Fallo Servidor(); // Ninguno: there is one, or it isn't known yet
	bool HayLista(); // it answered the last time: a room can be offered to everybody

	void Pedir(const std::string& id, int compilacion); // a room's code
	enum class Entrada : uint8_t
	{
		Nada,
		Pidiendo,
		Codigo,
		No,
	};
	Entrada VerEntrada(std::string& codigo, Fallo& fallo); // Codigo and No, only once
	void PedirCorto(const std::string& corto); // 645: the code of the room with that short one; VerEntrada says it too
	// This guest's own, for the room to call it: it's told once, until Pedir. corto: id is a short code.
	void Llamar(const std::string& id, const std::string& codigo, bool corto = false);

	// 645 in the app: the short code of this console's room, open or not. The server keeps the long one ciphered while the room is here, and nobody
	// finds it in the list. It can be said at every turn of the menu; empty: there's no room any more, or it has begun.
	void Invitar(const std::string& codigo, bool abierta);
	struct Invitacion
	{
		std::string corto; // empty: there's none, and the long one is as good as always
		bool pidiendo = false; // it's a matter of a moment: it isn't worth showing the long one yet
		Fallo fallo = Fallo::Ninguno;
	};
	Invitacion VerInvitacion(const std::string& codigo); // of the room with that code

	struct Anuncio // the host's, as its room is now
	{
		std::string serie, bios_nombre, nombre, codigo;
		uint32_t crc = 0, megas = 0, bios = 0;
		int lugares = 2, personas = 1, compilacion = 0;
		bool jugando = false;
	};
	void Anunciar(const Anuncio& a); // it can be said at every turn of the menu: only what changes goes out
	void Retirar(); // out of the list
	bool Despedir(int espera_ms); // what Retirar said, gone; for who is about to close the program
	struct EnLista
	{
		bool quiere = false, esta = false;
		Fallo fallo = Fallo::Ninguno;
		std::string id;
	};
	EnLista VerAnuncio();

	// 646 in the app: somebody opened a room of a game that this player has. The server says how often it can be asked: the free requests of a day are
	// for every console. Only what this console can go into; each room once, though the app opens again.
	void Avisar(bool si, const Yo& yo = {}); // yo.bios comes from the hook
	void AvisosQuietos(bool si); // in a room or in a match: nothing is asked nor told
	struct Aviso
	{
		std::string nombre, titulo; // who and the game, as it's called here
		int cuantas = 1;
	};
	bool VerAviso(Aviso& a); // once each; it can be asked at every frame
	bool LaUnica(Sala& sala, std::string& titulo); // the one that this console can go into, when there's only one: who opened it, its id and the game
	int ParaMi(); // the open rooms that this console can go into, the last time that it looked; any thread

	// ------------------------------------------------------------------------------------------------------------------------- for the tests

	std::string CuerpoAbrir(const Anuncio& a);
	std::string CuerpoSigo(const std::string& id, const std::string& llave, int personas, bool jugando);
	std::string CuerpoCerrar(const std::string& id, const std::string& llave);
	std::string CuerpoEntrar(const std::string& id, int compilacion);
	std::string CuerpoLlamar(const std::string& id, const std::string& codigo);
	std::string CuerpoCorto(const std::string& codigo);
	std::string CuerpoDeCorto(const std::string& corto, const char* que = nullptr, const std::string& valor = {});
} // namespace ForjaAbiertas
