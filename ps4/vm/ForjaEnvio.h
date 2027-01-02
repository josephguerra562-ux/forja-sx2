// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (650 in the app): big pieces from who made the room to the others, over the room's own datagrams (ForjaEnLinea.cpp signs them, sends
// them and hands them over): the host's memory card today; a save state for who comes into a game already begun can go the same way.
//
// Nothing of PCSX2 nor of the PS4, no sockets, no threads and no clock of its own: tools/en_linea/envio.cpp plays it in the PC against slow uplinks,
// losses and absurd datagrams. Everything that comes in is from a stranger: it's measured before it's used, and a name is only a word to show.
//
//   The host:   auto p = Prepara({{Tipo::Tarjeta, "Mcd001", bytes}});          // compresses; takes a while: from a loose thread
//               Emisor e(p, number_of_this_delivery, ping);                    // one for each guest; they share p
//               e.Turno(now, send) at every turn of the network's thread;       e.Recibe(body) for what comes from that guest
//   The guest:  Receptor r(number_of_this_delivery, Bit(Tipo::Tarjeta));       // and the kinds it takes: anything else is refused
//               r.Recibe(body, now); r.Turno(now, send);                       until r.Entero()
//               Abre(r.Toma(), pieces)                                         // expands and checks the sums; takes a while too
// "now" is in microseconds, of any steady clock. A body has up to kCuerpo bytes, and its first one says what it is.
//
// How fast: the host measures how much of what it sends really arrives (by the guest's clock) and how long the way takes with nobody in it, and sends
// at a bit less than that, trying a little more from time to time. What gets lost is sent again and doesn't slow it down (it's the wifi's), and the
// house's uplink doesn't fill up: whoever else is on the Internet there still can be.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ForjaEnvio
{
	enum class Tipo : uint8_t
	{
		Tarjeta = 1, // a PS2 memory card's file, whole, with its ECC
		Estado = 2, // a save state
	};
	constexpr uint32_t Bit(Tipo tipo) { return 1u << static_cast<unsigned>(tipo); }
	size_t Tope(Tipo tipo); // the most that a piece of this kind can have once expanded; 0: there's no such kind

	constexpr size_t kPiezas = 8; // in one delivery
	constexpr size_t kTodo = 200u << 20; // of all of them, expanded
	constexpr size_t kTrozo = 1200; // of the compressed bytes, in each datagram: with everything around, 1265 bytes on the wire
	constexpr size_t kCuerpo = 1240;

	struct Pieza
	{
		Tipo tipo = Tipo::Tarjeta;
		std::string nombre; // up to 31 letters, numbers, spaces, dots and dashes. Never a path: who receives it chooses where it goes
		std::vector<uint8_t> datos;
	};

	struct Ficha // what is said of each piece before its bytes
	{
		uint8_t tipo = 0;
		char nombre[32] = {};
		uint32_t entera = 0, viaja = 0; // bytes: expanded, compressed
		uint8_t suma[16] = {}; // SHA-256's first half, of the expanded ones
	};
	struct Paquete // the pieces one after another, compressed
	{
		std::vector<Ficha> fichas;
		std::vector<uint8_t> bytes;
	};
	std::shared_ptr<const Paquete> Prepara(const std::vector<Pieza>& piezas); // null: none, too many, too big, or there's no memory
	bool Abre(Paquete&& paquete, std::vector<Pieza>& piezas); // false: something in it isn't what it says

	using Suelta = std::function<void(const uint8_t* cuerpo, size_t n)>;

	class Emisor
	{
	public:
		Emisor(std::shared_ptr<const Paquete> paquete, uint32_t numero, int ping_ms);
		void Recibe(const uint8_t* cuerpo, size_t n, uint64_t ahora);
		uint32_t Turno(uint64_t ahora, const Suelta& suelta); // sends what fits now; in how many microseconds to come back
		bool Entero() const { return m_lista && m_primero >= m_bloques; }
		int Porciento() const { return m_bloques ? static_cast<int>(static_cast<uint64_t>(m_suyos) * 100 / m_bloques) : 0; }
		uint32_t KBs() const; // the last second
		uint32_t Enviados() const { return m_enviados; } // datagrams, with the ones sent again
		uint32_t Repetidos() const { return m_repetidos; }

	private:
		enum class Fase : uint8_t
		{
			Arranque, // doubles each time around until it stops arriving faster
			Vacia, // what the start left in the router's queue
			Crucero,
		};
		void Mide(uint32_t su_t, uint32_t recibidos, uint64_t ahora);
		void Repasa(uint64_t ahora); // which ones got lost
		double Ritmo() const; // datagrams a second

		std::shared_ptr<const Paquete> m_paquete;
		uint32_t m_tanda, m_bloques;
		std::vector<uint32_t> m_numero; // of each block: the last datagram that took it, from 1; 0: it isn't on its way
		std::vector<uint32_t> m_cuando; // ms
		std::vector<uint8_t> m_tiene;
		std::vector<uint32_t> m_perdidos; // to send again, the first ones at the end
		bool m_lista = false; // the guest has the list
		uint64_t m_lista_en = 0;
		uint32_t m_primero = 0, m_nuevo = 0, m_suyos = 0; // the first block it doesn't have, the first one never sent, how many it has
		uint32_t m_enviados = 0, m_mayor = 0, m_recibidos = 0, m_repetidos = 0;
		uint64_t m_oido = 0, m_turno = 0; // the last thing it said; the last turn
		double m_ficha = 0; // datagrams that can go now
		// The way: how much gets there, and how long it takes
		struct Muestra
		{
			uint32_t t, n;
		};
		Muestra m_muestras[64] = {};
		uint32_t m_cuantas = 0;
		struct Tasa
		{
			uint64_t en;
			double v;
		};
		std::vector<Tasa> m_tasas; // the best ones, each one lower and newer than the one before
		double m_tasa = 0; // datagrams a second that really arrive
		double m_ida_vuelta = 0, m_minima = 0, m_salta = 0, m_antes = 0; // ms: the usual one, the shortest, how much one differs from the next
		double m_perdida = 0; // of each one sent, lately
		uint64_t m_minima_en = 0;
		Fase m_fase = Fase::Arranque;
		double m_tasa_ronda = 0;
		uint32_t m_ronda = 0, m_igual = 0;
		uint32_t m_paso = 0;
		uint64_t m_paso_en = 0;
		uint32_t m_kb = 0, m_kb_antes = 0;
		uint64_t m_kb_en = 0;
	};

	class Receptor
	{
	public:
		Receptor(uint32_t numero, uint32_t tipos); // tipos: Bit()s
		void Recibe(const uint8_t* cuerpo, size_t n, uint64_t ahora);
		void Turno(uint64_t ahora, const Suelta& suelta); // what this one has, for the host
		uint32_t Numero() const { return m_tanda; }
		bool Rechazado() const { return m_rechazado; } // the list says something that this console doesn't take, or there's no memory for it
		bool Entero() const { return !m_paquete.fichas.empty() && m_tengo == m_bloques; }
		int Porciento() const { return m_bloques ? static_cast<int>(static_cast<uint64_t>(m_tengo) * 100 / m_bloques) : 0; }
		uint32_t Kilobytes() const { return static_cast<uint32_t>(m_viaja >> 10); } // all that comes; 0: not known yet
		Paquete Toma(); // once it's whole; it goes on answering to the host that it is

	private:
		void Lista(const uint8_t* cuerpo, size_t n);

		uint32_t m_tanda, m_tipos, m_bloques = 0, m_tengo = 0, m_primero = 0;
		size_t m_viaja = 0;
		Paquete m_paquete;
		std::vector<uint8_t> m_tiene;
		bool m_rechazado = false, m_nuevo = false;
		uint32_t m_mayor = 0, m_recibidos = 0, m_t = 0, m_mio = 0, m_sin_decir = 0;
		uint64_t m_t_en = 0, m_dicho = 0;
	};
} // namespace ForjaEnvio
