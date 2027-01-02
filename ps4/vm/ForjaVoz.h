// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (680 in the app), the voice in a room (Joseph, 2026-12-31: "y un chat de voz al entrar a la sala"): whoever has a microphone talks to
// the others, in the room and during the match. The PS4's own party asks for PSN.
//
// It goes beside everything else: datagrams of its own through ForjaEnLinea.h's room, after the controllers; a sound port of its own, so neither the
// SPU2 nor what the game works out (Parejo) ever sees it. The microphone starts off. Nothing of what is said is kept, logged or reported.
//
// ForjaVoz.cpp has Nucleo, with nothing of the PS4: tools/en_linea/voz.cpp plays it in the PC. ForjaVozPS4.cpp, the microphone, the loudspeaker and
// what the menus use. /data/ForjaSX2/vm-voz-no turns all of it off.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

struct OpusEncoder;
struct OpusDecoder;

namespace ForjaVoz
{
	constexpr int kPersonas = 4;
	constexpr int kMicro = 16000, kAltavoz = 48000; // Hz
	constexpr int kTramo = kMicro / 50, kTramoSale = kAltavoz / 50; // 20 ms of each
	constexpr size_t kCabeza = 5, kMaxOpus = 119, kMaximo = kCabeza + kMaxOpus; // a datagram's body

	// What the network's thread says of the room at each turn.
	struct Sala
	{
		uint32_t cual = 0; // another number, another room
		bool dentro = false; // and not looking for it, nor out of it
		bool abierta = false; // there may be strangers
		int yo = 0;
		uint8_t estan = 0; // bit i: there's somebody else in the place i
	};

	// From one thread to one other, without a lock: the voice's threads have the lowest priority, and the network's, that carries the controllers,
	// never waits for them.
	template <class T, uint32_t N>
	class Cinta
	{
	public:
		T* Hueco() { return m_entra.load(std::memory_order_relaxed) - m_sale.load(std::memory_order_acquire) < N ? &m_de[m_entra.load(std::memory_order_relaxed) % N] : nullptr; }
		void Puesto() { m_entra.store(m_entra.load(std::memory_order_relaxed) + 1, std::memory_order_release); }
		T* Primero() { return m_sale.load(std::memory_order_relaxed) != m_entra.load(std::memory_order_acquire) ? &m_de[m_sale.load(std::memory_order_relaxed) % N] : nullptr; }
		void Sacado() { m_sale.store(m_sale.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

	private:
		std::array<T, N> m_de{};
		std::atomic<uint32_t> m_entra{0}, m_sale{0};
	};

	class Nucleo
	{
	public:
		Nucleo();
		~Nucleo();
		Nucleo(const Nucleo&) = delete;
		Nucleo& operator=(const Nucleo&) = delete;
		bool Lista() const { return m_lista; }

		// ---- The microphone's thread. us: when the last of those samples was heard.
		void Micro(const int16_t* muestras, int cuantas, int64_t us);
		void MicroCerrado();
		void Tardo(int64_t us_de_reloj); // what each 20 ms cost: with the console short of time it costs less, and then it keeps quiet for a while

		// ---- The network's thread
		size_t Sale(const Sala& sala, uint8_t* d, size_t cabe, int64_t us); // the next one to send; 0: none
		void Llega(int lugar, const uint8_t* d, size_t n, int64_t us); // from a stranger, maybe: anything can come
		void Acaba(); // the room did

		// ---- The loudspeaker's thread. False: silence.
		bool Mezcla(int16_t* mono, int cuantas, int64_t us);
		bool Hay(int64_t us) const { return us - m_llego.load(std::memory_order_relaxed) < 700000; } // somebody has just talked

		// ---- Any thread
		std::atomic<bool> recuerda{false}; // what the player chose for the rooms with a code
		std::atomic<bool> micro{false}; // now
		std::atomic<int> volumen{100}; // %
		std::atomic<bool> audifonos{false}; // the voices come out through headphones: the microphone doesn't hear them
		std::atomic<bool> se_abrio{false}; // the microphone went off because strangers can come in now
		std::array<std::atomic<bool>, kPersonas> callado{};
		void PonMicro(bool si);
		bool Abierta() const { return m_abierta.load(std::memory_order_relaxed); }
		bool Dentro() const { return m_dentro.load(std::memory_order_relaxed); }
		bool Habla(int lugar, int64_t us) const; // that one, or this console's player
		bool SuMicro(int lugar, int64_t us) const; // on, over there
		bool Frenada(int64_t us) const { return us < m_freno_red.load(std::memory_order_relaxed) || us < m_freno_cpu.load(std::memory_order_relaxed); }

		// Tests
		struct Medida
		{
			uint32_t tramos = 0, arreglados = 0, inventados = 0, tarde = 0, saltados = 0, comienzos = 0; // played, by the next one's copy, out of nothing...
			double espera_ms = 0; // from when a frame could have sounded at best to when it did, all of them
			float objetivo = 0;
		};
		Medida Mide(int lugar) const;
		uint32_t enviados = 0;

	private:
		enum Bits : uint8_t
		{
			kPrendido = 1, // the microphone is on
			kVoz = 2, // it has 20 ms of it
			kPrimero = 4, // of a phrase: the decoder starts again
			kAntes = 8, // the one before the voice was noticed: it leaves late on purpose
			kUltimo = 16,
		};
		struct Datagrama
		{
			int64_t us = 0; // when it came
			uint8_t lugar = 0, largo = 0, d[kMaximo] = {};
		};
		struct Oida;

		uint32_t Numero(int64_t us) const { return static_cast<uint32_t>(us / 20000); }
		void Tramo(int64_t us);
		void Manda(const float* x, int64_t numero, uint8_t bits);
		void Ajusta();

		bool m_lista = false;

		// The microphone's thread
		OpusEncoder* m_codifica = nullptr;
		float m_paso[4] = {}; // the filter's
		std::array<float, kTramo> m_tramo{}, m_antes{};
		int m_van = 0, m_cola = 0, m_complejidad = 5, m_pierden = -1;
		bool m_abierto = false, m_hay_antes = false;
		int64_t m_numero = -1;
		uint8_t m_fase = 0;
		uint32_t m_tramos = 0, m_ecos = 0;
		float m_suave = 0, m_acople = 0; // dB, both; how much of what the loudspeaker says comes back
		std::array<float, 6> m_quieto{};
		std::array<float, 17> m_fuerte{};
		std::array<float, 251> m_eco{};
		double m_costo = 0;
		int m_caro = 0;

		Cinta<Datagrama, 16> m_salen; // microphone -> network
		Cinta<Datagrama, 64> m_llegan; // network -> loudspeaker

		// The network's thread
		uint32_t m_sala = 0;
		int64_t m_latido = 0;
		int m_malos = 0, m_frenos = 0, m_pierden_ellos[kPersonas] = {};
		bool m_dije = false; // that the microphone is on
		std::atomic<int> m_yo{0};

		std::atomic<bool> m_dentro{false}, m_abierta{false};
		std::atomic<uint32_t> m_vez{0}; // one more at each room
		std::atomic<int64_t> m_llego{-1000000000}, m_hablo{-1000000000}, m_freno_red{0}, m_freno_cpu{0};
		std::array<std::atomic<int64_t>, kPersonas> m_habla{}, m_prendido{};
		std::array<std::atomic<uint8_t>, kPersonas> m_pierdo{}, m_atasco{}; // of each one's voice here: % lost, and 4 ms units that it comes late
		std::atomic<int> m_me_pierden{0};
		std::atomic<float> m_suena{-100}; // dB
		std::atomic<int64_t> m_suena_en{0};

		// The loudspeaker's thread
		Oida* m_oida[kPersonas] = {};
		uint32_t m_mi_vez = 0;
		float m_tope = 1;
		std::array<std::pair<int64_t, float>, 40> m_sono{};
		uint32_t m_sonidos = 0;
	};
} // namespace ForjaVoz
