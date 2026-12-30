// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app), "Jugar en línea": see ForjaEnLinea.h.
//
// Every datagram: Cabeza, a body and 8 bytes of HMAC-SHA256 with the room's key. All of it little-endian, as the consoles are.
//   HOLA    guest->host  who it is, what it has open, its Acuerdo; four a second out of the game, one a second in it
//   SALA    host->guest  the answer: its place, the game, everybody in the room, and what comes now (Fase)
//   MANDOS  both ways    the controllers that the other doesn't have yet, frame by frame, and what this one has of each
//   ADIOS   both ways
//   PINCHO  host->guest  nothing: it opens the host's router for the guest whose code was typed there
#include "ForjaEnLinea.h"
#include "ForjaLanClave.h"

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace ForjaEnLinea
{
	RedMala g_red_mala;
	uint32_t g_secreto_de_prueba = 0;
	int g_sin_juego_ms = 25000; // the library looks for it as soon as it comes in
	Mando (*g_guion)(uint32_t cuadro) = nullptr;

	namespace
	{
		using Reloj = std::chrono::steady_clock;
		using Punto = Reloj::time_point;
		using ms = std::chrono::milliseconds;

		constexpr uint32_t kMagia = 0x314F4A46; // FJO1
		constexpr uint32_t kAnillo = 512, kPorPaquete = 40;
		constexpr int kSilencio = 12000; // ms with nothing from a console: it's gone
		constexpr int kAbrir = 180000; // the most a console can take to open the game
		constexpr int kRetrasoMax = 15;
		constexpr int kVecesSinJuego = 2; // that an address can come into an open room without the game

		enum Tipo : uint8_t
		{
			HOLA = 1,
			SALA,
			MANDOS,
			ADIOS,
			PINCHO,
		};
		enum Fase : uint8_t
		{
			kAbierta,
			kEmpieza,
			kJuega,
			kNo, // turned away, or closed: motivo
		};
		enum Bits : uint8_t
		{
			kEsta = 1,
			kTiene = 2,
			kAbrio = 4,
			kMenu = 8,
		};
		enum BitsAbierta : uint8_t
		{
			kEsAbierta = 1,
			kEstuvoAbierta = 2,
		};

#pragma pack(push, 1)
		struct Cabeza
		{
			uint32_t magia;
			uint8_t version, tipo, de, nada;
			uint32_t id; // the guest's, in both directions
		};
		struct Ecos
		{
			uint32_t t, eco, demora; // the sender's clock, the last one heard from the other, and how long ago
		};
		struct CuerpoHola
		{
			uint16_t protocolo, compilacion;
			uint32_t bios;
			Ecos ecos;
			uint8_t bits, nada[3];
			char nombre[20];
			Acuerdo acuerdo;
		};
		struct CuerpoSala
		{
			uint16_t protocolo, compilacion;
			uint8_t lugar, lugares, fase, multitap, motivo, de_quien, en_partida, abierta;
			char bios_nombre[40];
			Ecos ecos;
			Juego juego;
			struct
			{
				uint8_t bits, nada;
				int16_t ping;
				char nombre[20];
			} persona[kLugares];
		};
		struct CuerpoMandos
		{
			uint32_t cuadro; // the sender's
			uint32_t tengo[kLugares]; // the first frame it doesn't have, of each place
			int8_t holgura[kLugares]; // how many frames early each place's come, at worst; 127 not known
			uint32_t huella_cuadro, huella;
			uint8_t lugares, nada[3]; // bit i: the place i's follow: from (4), frames (1), runs (1), and each run: times (1), controller (8)
		};
#pragma pack(pop)

		struct Lugar
		{
			bool esta = false, ido = false, tiene_juego = false, abrio = false, en_menu = false;
			uint32_t id = 0;
			sockaddr_in dir{};
			Punto visto{}, saludado{}, mandado{};
			Punto con_juego{}; // the last time it had the game; when it came in, until then
			char nombre[20] = {};
			int ping = -1;
			uint32_t su_t = 0; // its clock, to give it back
			Punto su_t_en{};
			Acuerdo acuerdo;
			// In the game
			uint32_t hasta = 0; // the first frame of this place that isn't here
			uint32_t tienen[kLugares] = {}; // what this console says that it has of each place
			// Of this place's controllers here, how early they come: the window's worst and the next to it, and the next to the worst of the last
			// whole one. One that comes late alone is a jerk that nobody sees; the delay it would ask for is felt in every button.
			int holgura = 127, holgura_2 = 127, holgura_ultima = 127;
			void Llego(int cuanto)
			{
				if (cuanto < holgura)
					holgura_2 = holgura, holgura = cuanto;
				else if (cuanto < holgura_2)
					holgura_2 = cuanto;
			}
			int dicen[kLugares]; // what this console says of each place's
			uint32_t su_cuadro = 0;
			Punto su_cuadro_en{};
			uint32_t huella_cuadro = 0, huella = 0;
		};

		Ganchos s_ganchos;
		std::mutex s_llave;
		std::condition_variable s_aviso;
		std::thread s_hilo;
		int s_toma = -1;
		uint16_t s_puerto = 0; // the one it got
		bool s_cerrar = false; // the thread's
		ForjaLanClave::Digest s_clave{};
		uint32_t s_secreto = 0;

		Estado s_estado = Estado::Cerrado;
		Motivo s_motivo = Motivo::Ninguno;
		int s_de_quien = -1;
		bool s_anfitrion = false, s_en_menu = false, s_tengo = false, s_abri = false, s_abierta = false, s_estuvo_abierta = false;
		int s_yo = 0, s_lugares = 2, s_multitap = 0;
		uint16_t s_compilacion = 0;
		uint32_t s_bios = 0;
		char s_bios_nombre[40] = {}, s_su_bios[40] = {};
		uint8_t s_en_partida = 0;
		uint32_t s_id = 0;
		uint8_t s_fase = kAbierta;
		Juego s_juego;
		Acuerdo s_acuerdo;
		Lugar s_lugar[kLugares];
		std::string s_codigo;
		Punto s_desde{}; // when it began to look, or to call
		sockaddr_in s_llamo_a{}; // a guest's: the address in the code
		bool s_directo = false; // tests: only that address
		sockaddr_in s_pincho{};
		Punto s_pincho_hasta{};
		struct Fuera // who was taken out of this room
		{
			uint32_t id, ip;
			Motivo motivo;
		};
		std::vector<Fuera> s_fuera;

		// This console's address, as seen from outside
		struct Espejo
		{
			const char* nombre;
			uint16_t puerto;
			bool resuelto = false, dijo = false;
			sockaddr_in dir{};
			uint8_t pregunta[12] = {};
			uint8_t ip[4] = {};
			uint16_t puerto_fuera = 0;
			Punto preguntado{};
		};
		Espejo s_espejo[2] = {{"stun.cloudflare.com", 3478}, {"stun.l.google.com", 19302}};
		int s_puerto_abierto = -1; // -1 the router hasn't answered yet
		bool s_buscados = false; // the two were looked for
		bool s_solo_casa = false; // the code has this house's address
		uint32_t s_ronda = 0; // one more at each room and at each end

		Mando s_mandos[kLugares][kAnillo];
		uint32_t s_cuadro = 0; // the one being played
		int s_retraso = 3, s_ventanas_buenas = 0;
		uint32_t s_cuadro_ventana = 0, s_cuadro_retraso = 0;
		double s_periodo = 1000.0 / 59.94; // ms
		Punto s_cuadro_en{};
		double s_delante = 0; // frames ahead of the others
		uint32_t s_esperas = 0, s_esperado_ms = 0, s_separadas = 0;
		uint64_t s_frenado_us = 0;
		struct
		{
			uint32_t cuadro, suma;
		} s_huellas[64] = {};

		struct Tarde // RedMala
		{
			Punto cuando;
			sockaddr_in a;
			std::vector<uint8_t> datos;
		};
		std::vector<Tarde> s_tarde;

		void Registro(const char* formato, ...)
		{
			if (!s_ganchos.registro)
				return;
			char linea[400];
			va_list args;
			va_start(args, formato);
			std::vsnprintf(linea, sizeof(linea), formato, args);
			va_end(args);
			s_ganchos.registro(linea);
		}

		uint32_t Azar()
		{
			uint32_t v = 0;
			const int f = open("/dev/urandom", O_RDONLY);
			if (f >= 0)
			{
				if (read(f, &v, sizeof(v)) != static_cast<ssize_t>(sizeof(v)))
					v = 0;
				close(f);
			}
			if (v == 0)
				v = static_cast<uint32_t>(Reloj::now().time_since_epoch().count() * 2654435761ull >> 13);
			return v ? v : 1;
		}

		uint32_t Ahora() { return static_cast<uint32_t>(std::chrono::duration_cast<ms>(Reloj::now().time_since_epoch()).count()); }
		int Hace(Punto p) { return p == Punto{} ? 1 << 30 : static_cast<int>(std::min<int64_t>(std::chrono::duration_cast<ms>(Reloj::now() - p).count(), 1 << 30)); }

		sockaddr_in Direccion(const uint8_t ip[4], uint16_t puerto)
		{
			sockaddr_in d{};
			d.sin_family = AF_INET;
			std::memcpy(&d.sin_addr, ip, 4);
			d.sin_port = htons(puerto);
#ifndef __linux__
			d.sin_len = sizeof(d);
#endif
			return d;
		}

		void Copia(char (&a)[20], const char* b)
		{
			std::memset(a, 0, sizeof(a));
			std::strncpy(a, b, sizeof(a) - 1);
		}

		// Everything from here on, with s_llave.

		void Suelta(const sockaddr_in& a, const uint8_t* datos, size_t n)
		{
			if (s_toma < 0)
				return;
			if (g_red_mala.ms || g_red_mala.vaiven_ms || g_red_mala.perdidos)
			{
				static uint32_t azar = 88172645;
				const auto Dado = [] { azar ^= azar << 13, azar ^= azar >> 17, azar ^= azar << 5; return azar; };
				if (static_cast<int>(Dado() % 1000) < g_red_mala.perdidos)
					return;
				const int tarda = g_red_mala.ms + (g_red_mala.vaiven_ms ? static_cast<int>(Dado() % g_red_mala.vaiven_ms) : 0);
				s_tarde.push_back({Reloj::now() + ms(tarda), a, std::vector<uint8_t>(datos, datos + n)});
				return;
			}
			sendto(s_toma, datos, n, 0, reinterpret_cast<const sockaddr*>(&a), sizeof(a));
		}

		void Manda(const sockaddr_in& a, Tipo tipo, uint32_t id, const void* cuerpo, size_t n)
		{
			uint8_t d[1400];
			if (sizeof(Cabeza) + n + 8 > sizeof(d))
				return;
			const Cabeza c = {kMagia, static_cast<uint8_t>(kProtocolo), tipo, static_cast<uint8_t>(s_yo), 0, id};
			std::memcpy(d, &c, sizeof(c));
			if (n)
				std::memcpy(d + sizeof(c), cuerpo, n);
			const size_t todo = sizeof(c) + n;
			const ForjaLanClave::Digest firma = ForjaLanClave::Hmac(s_clave.data(), s_clave.size(), d, todo);
			std::memcpy(d + todo, firma.data(), 8);
			Suelta(a, d, todo + 8);
		}

		Ecos DeVuelta(const Lugar& l)
		{
			return {Ahora(), l.su_t, l.su_t ? static_cast<uint32_t>(Hace(l.su_t_en)) : 0};
		}

		void Escucha(Lugar& l, const Ecos& e)
		{
			l.visto = Reloj::now();
			l.su_t = e.t;
			l.su_t_en = l.visto;
			if (e.eco)
			{
				const int ping = static_cast<int>(Ahora() - e.eco - e.demora);
				if (ping >= 0 && ping < 5000)
					l.ping = l.ping < 0 ? ping : (l.ping * 3 + ping + 2) / 4;
			}
		}

		uint8_t MisBits()
		{
			return static_cast<uint8_t>(kEsta | (s_tengo || s_anfitrion ? kTiene : 0) | (s_abri ? kAbrio : 0) | (s_en_menu ? kMenu : 0));
		}

		void MandaHola(const sockaddr_in& a)
		{
			CuerpoHola h = {};
			h.protocolo = kProtocolo;
			h.compilacion = s_compilacion;
			h.bios = s_bios;
			h.ecos = DeVuelta(s_lugar[0]);
			h.bits = MisBits();
			std::memcpy(h.nombre, s_lugar[s_yo].nombre, sizeof(h.nombre));
			h.acuerdo = s_acuerdo;
			Manda(a, HOLA, s_id, &h, sizeof(h));
		}

		void MandaSala(int lugar)
		{
			Lugar& l = s_lugar[lugar];
			CuerpoSala c = {};
			c.protocolo = kProtocolo;
			c.compilacion = s_compilacion;
			c.lugar = static_cast<uint8_t>(lugar);
			c.lugares = static_cast<uint8_t>(s_lugares);
			c.fase = s_fase;
			c.multitap = static_cast<uint8_t>(s_multitap);
			c.motivo = static_cast<uint8_t>(s_motivo);
			c.de_quien = static_cast<uint8_t>(s_de_quien);
			c.en_partida = s_en_partida;
			c.abierta = static_cast<uint8_t>((s_abierta ? kEsAbierta : 0) | (s_estuvo_abierta ? kEstuvoAbierta : 0));
			c.ecos = DeVuelta(l);
			c.juego = s_juego;
			for (int i = 0; i < kLugares; i++)
			{
				const Lugar& p = s_lugar[i];
				if (!p.esta || p.ido)
					continue;
				c.persona[i].bits = i == 0 ? MisBits() :
				                             static_cast<uint8_t>(kEsta | (p.tiene_juego ? kTiene : 0) | (p.abrio ? kAbrio : 0) | (p.en_menu ? kMenu : 0));
				c.persona[i].ping = static_cast<int16_t>(std::clamp(p.ping, -1, 9999));
				std::memcpy(c.persona[i].nombre, p.nombre, 20);
			}
			Manda(l.dir, SALA, l.id, &c, sizeof(c));
			l.saludado = Reloj::now();
		}

		void Rechaza(const sockaddr_in& a, uint32_t id, Motivo motivo)
		{
			CuerpoSala c = {};
			c.protocolo = kProtocolo;
			c.compilacion = s_compilacion;
			c.fase = kNo;
			c.motivo = static_cast<uint8_t>(motivo);
			c.de_quien = 0xFF;
			std::memcpy(c.bios_nombre, s_bios_nombre, sizeof(c.bios_nombre));
			Manda(a, SALA, id, &c, sizeof(c));
		}

		void Echa(int lugar, Motivo motivo) // before the match: its place is free again
		{
			Lugar& l = s_lugar[lugar];
			Registro("En linea: player %d is taken out (%s)", lugar + 1, motivo == Motivo::TeSacaron ? "by the host" : "without the game");
			if (s_fuera.size() >= 64)
				s_fuera.erase(s_fuera.begin());
			s_fuera.push_back({l.id, l.dir.sin_addr.s_addr, motivo});
			Rechaza(l.dir, l.id, motivo); // if it gets lost, its next HOLA has the same answer
			l = {};
			s_aviso.notify_all();
		}

		Motivo NoVuelve(uint32_t id, const sockaddr_in& de) // Ninguno: it can come in
		{
			int veces = 0;
			for (const Fuera& f : s_fuera)
			{
				const bool suya = f.ip == de.sin_addr.s_addr;
				if (f.id == id || (suya && f.motivo == Motivo::TeSacaron))
					return f.motivo;
				veces += suya;
			}
			return veces >= kVecesSinJuego ? Motivo::SinJuego : Motivo::Ninguno;
		}

		void MandaMandos(int lugar)
		{
			Lugar& l = s_lugar[lugar];
			uint8_t d[1300];
			CuerpoMandos c = {};
			c.cuadro = s_cuadro;
			for (int i = 0; i < kLugares; i++)
			{
				c.tengo[i] = s_lugar[i].hasta;
				// The host says the worst of all: who plays in that place only hears the host.
				int peor = s_lugar[i].holgura_ultima;
				if (s_anfitrion)
					for (int j = 1; j < kLugares; j++)
						if (j != i && s_lugar[j].esta && !s_lugar[j].ido)
							peor = std::min(peor, s_lugar[j].dicen[i]);
				c.holgura[i] = static_cast<int8_t>(std::clamp(peor, -100, 127));
			}
			const auto& h = s_huellas[(s_cuadro / 60) % 64];
			const auto& antes = s_huellas[(s_cuadro / 60 + 63) % 64];
			c.huella_cuadro = h.cuadro >= antes.cuadro ? h.cuadro : antes.cuadro;
			c.huella = h.cuadro >= antes.cuadro ? h.suma : antes.suma;
			size_t n = sizeof(c);
			for (int i = 0; i < kLugares; i++)
			{
				const Lugar& p = s_lugar[i];
				if (!p.esta || i == lugar || (!s_anfitrion && i != s_yo))
					continue;
				const uint32_t desde = l.tienen[i];
				if (desde >= p.hasta || p.hasta - desde > kAnillo) // all that is still here: a guest can send up to half of it ahead
					continue;
				const uint32_t cuantos = std::min(p.hasta - desde, kPorPaquete);
				if (n + 6 + cuantos * 9 > sizeof(d))
					continue;
				c.lugares |= static_cast<uint8_t>(1 << i);
				std::memcpy(d + n, &desde, 4);
				d[n + 4] = static_cast<uint8_t>(cuantos);
				uint8_t& tramos = d[n + 5];
				tramos = 0;
				n += 6;
				for (uint32_t k = 0; k < cuantos;)
				{
					const Mando& m = s_mandos[i][(desde + k) % kAnillo];
					uint8_t veces = 0;
					while (k < cuantos && s_mandos[i][(desde + k) % kAnillo] == m)
						k++, veces++;
					d[n] = veces;
					std::memcpy(d + n + 1, &m, 8);
					n += 9;
					tramos++;
				}
			}
			std::memcpy(d, &c, sizeof(c));
			Manda(l.dir, MANDOS, s_anfitrion ? l.id : s_id, d, n);
			l.mandado = Reloj::now();
		}

		void MandosATodos()
		{
			if (!s_anfitrion)
				MandaMandos(0);
			else
				for (int i = 1; i < kLugares; i++)
					if (s_lugar[i].esta && !s_lugar[i].ido)
						MandaMandos(i);
		}

		// The room ends for this console. With the game running it goes on alone.
		void Termina(Motivo motivo, int de_quien = -1)
		{
			if (s_estado == Estado::Cerrado || s_estado == Estado::Solo)
				return;
			Registro("En linea: the room ends (reason %d, player %d, frame %u)", static_cast<int>(motivo), de_quien, s_cuadro);
			s_motivo = motivo;
			s_de_quien = de_quien;
			s_estado = s_estado == Estado::Jugando ? Estado::Solo : Estado::Cerrado;
			s_cerrar = true;
			s_aviso.notify_all();
		}

		void SeFue(int lugar)
		{
			Lugar& l = s_lugar[lugar];
			if (!l.esta || l.ido)
				return;
			Registro("En linea: player %d is gone (frame %u, had them up to %u)", lugar + 1, s_cuadro, l.hasta);
			if (s_fase == kAbierta)
				l = {}; // its place is free again
			else
			{
				l.ido = true;
				int quedan = 0;
				for (int i = 1; i < kLugares; i++)
					quedan += s_lugar[i].esta && !s_lugar[i].ido;
				if (quedan == 0)
					Termina(Motivo::SeFueElOtro, lugar);
			}
			s_aviso.notify_all();
		}

		void ComparaHuella(int lugar)
		{
			const Lugar& l = s_lugar[lugar];
			const auto& mia = s_huellas[(l.huella_cuadro / 60) % 64];
			if (s_separadas || l.huella_cuadro == 0 || mia.cuadro != l.huella_cuadro || mia.suma == l.huella)
				return;
			s_separadas = l.huella_cuadro;
			s_motivo = Motivo::SeSepararon;
			s_de_quien = lugar;
			Registro("En linea: the games are not the same any more at frame %u with player %d (%08x / %08x)", l.huella_cuadro, lugar + 1, mia.suma, l.huella);
		}

		void RecibeHola(const sockaddr_in& de, uint32_t id, const CuerpoHola& h)
		{
			if (!s_anfitrion || s_estado == Estado::Abriendo || id == 0)
				return;
			int lugar = -1;
			for (int i = 1; i < kLugares; i++)
				if (s_lugar[i].esta && s_lugar[i].id == id)
					lugar = i;
			if (lugar < 0)
			{
				if (h.protocolo != kProtocolo || h.compilacion != s_compilacion)
					return Rechaza(de, id, Motivo::OtraVersion);
				if (s_fase != kAbierta)
					return Rechaza(de, id, Motivo::YaEmpezo);
				if (const Motivo motivo = NoVuelve(id, de); motivo != Motivo::Ninguno)
					return Rechaza(de, id, motivo);
				if (h.bios != s_bios)
					return Rechaza(de, id, Motivo::OtraBios);
				for (int i = 1; i < s_lugares && lugar < 0; i++)
					if (!s_lugar[i].esta)
						lugar = i;
				if (lugar < 0)
					return Rechaza(de, id, Motivo::SalaLlena);
				s_lugar[lugar] = {};
				s_lugar[lugar].esta = true;
				s_lugar[lugar].id = id;
				s_lugar[lugar].con_juego = Reloj::now();
				Registro("En linea: player %d comes in", lugar + 1);
			}
			Lugar& l = s_lugar[lugar];
			if (l.ido)
				return Rechaza(de, id, Motivo::YaEmpezo);
			l.dir = de; // a router can give it another port halfway
			Escucha(l, h.ecos);
			l.tiene_juego = h.bits & kTiene;
			if (l.tiene_juego)
				l.con_juego = Reloj::now();
			l.en_menu = h.bits & kMenu;
			l.abrio = h.bits & kAbrio;
			Copia(l.nombre, std::string(h.nombre, strnlen(h.nombre, 19)).c_str());
			l.acuerdo = h.acuerdo;
			if (Hace(l.saludado) >= 100)
				MandaSala(lugar);
			s_aviso.notify_all();
		}

		void RecibeSala(const sockaddr_in& de, uint32_t id, const CuerpoSala& c)
		{
			if (s_anfitrion || id != s_id || s_estado == Estado::Cerrado || s_estado == Estado::Solo)
				return;
			std::memcpy(s_su_bios, c.bios_nombre, sizeof(s_su_bios) - 1);
			if (c.fase == kNo)
				return Termina(static_cast<Motivo>(c.motivo), c.de_quien < kLugares ? c.de_quien : -1);
			if (c.protocolo != kProtocolo || c.compilacion != s_compilacion)
				return Termina(Motivo::OtraVersion);
			if (c.lugar == 0 || c.lugar >= kLugares)
				return;
			Lugar& anfitrion = s_lugar[0];
			anfitrion.dir = de;
			Escucha(anfitrion, c.ecos);
			// Another place while the room is open: the host gave this console up and took it in again.
			if (s_estado == Estado::Llamando || s_estado == Estado::Abriendo || (s_estado == Estado::Dentro && c.fase == kAbierta && c.lugar != s_yo))
			{
				Registro("En linea: in the room, player %d of %d", c.lugar + 1, c.lugares);
				if (c.lugar != s_yo)
				{
					char nombre[20];
					std::memcpy(nombre, s_lugar[s_yo].nombre, 20);
					const bool tiene = s_lugar[s_yo].tiene_juego;
					s_lugar[s_yo].esta = false;
					s_yo = c.lugar;
					s_lugar[s_yo].tiene_juego = tiene;
					std::memcpy(s_lugar[s_yo].nombre, nombre, 20);
				}
				s_estado = Estado::Dentro;
			}
			s_lugares = std::clamp<int>(c.lugares, 2, kLugares);
			s_multitap = c.multitap & 3;
			s_en_partida = c.en_partida;
			s_abierta = c.abierta & kEsAbierta;
			s_estuvo_abierta |= c.abierta != 0;
			s_juego = c.juego;
			s_juego.serie[15] = s_juego.titulo[59] = 0;
			for (int i = 0; i < kLugares; i++)
			{
				Lugar& p = s_lugar[i];
				// From the start of the match its players are the ones who were in: the controller of who leaves stays, with nothing pressed.
				p.esta = c.fase >= kEmpieza ? (c.en_partida >> i) & 1 : (c.persona[i].bits & kEsta) != 0;
				p.ido = c.fase >= kEmpieza && !(c.persona[i].bits & kEsta);
				if (i == s_yo)
				{
					p.esta = true, p.ido = false;
					p.ping = anfitrion.ping;
					continue;
				}
				p.tiene_juego = c.persona[i].bits & kTiene;
				p.abrio = c.persona[i].bits & kAbrio;
				p.en_menu = c.persona[i].bits & kMenu;
				if (i != 0)
					p.ping = c.persona[i].ping;
				Copia(p.nombre, std::string(c.persona[i].nombre, strnlen(c.persona[i].nombre, 19)).c_str());
			}
			if (c.fase >= kEmpieza && s_estado == Estado::Dentro)
				s_estado = Estado::Empezando;
			s_fase = std::max<uint8_t>(s_fase, c.fase);
			s_aviso.notify_all();
		}

		void RecibeMandos(const sockaddr_in& de, uint32_t id, const uint8_t* d, size_t n)
		{
			int quien = 0;
			if (s_anfitrion)
			{
				quien = -1;
				for (int i = 1; i < kLugares; i++)
					if (s_lugar[i].esta && !s_lugar[i].ido && s_lugar[i].id == id)
						quien = i;
			}
			else if (id != s_id)
				return;
			if (quien < 0 || n < sizeof(CuerpoMandos) || (s_estado != Estado::Jugando && s_estado != Estado::Empezando))
				return;
			Lugar& l = s_lugar[quien];
			CuerpoMandos c;
			std::memcpy(&c, d, sizeof(c));
			l.dir = de;
			l.visto = Reloj::now();
			if (c.cuadro >= l.su_cuadro)
			{
				l.su_cuadro = c.cuadro;
				l.su_cuadro_en = l.visto;
			}
			for (int i = 0; i < kLugares; i++)
			{
				if (c.tengo[i] <= s_lugar[i].hasta) // it can't have what this one didn't send... of the places that go through here
					l.tienen[i] = std::max(l.tienen[i], c.tengo[i]);
				l.dicen[i] = c.holgura[i];
			}
			if (c.huella_cuadro > l.huella_cuadro)
			{
				l.huella_cuadro = c.huella_cuadro;
				l.huella = c.huella;
				ComparaHuella(quien);
			}
			size_t en = sizeof(c);
			bool nuevo = false;
			for (int i = 0; i < kLugares; i++)
			{
				if (!(c.lugares & (1 << i)))
					continue;
				if (en + 6 > n)
					return;
				uint32_t cual;
				std::memcpy(&cual, d + en, 4);
				const uint8_t tramos = d[en + 5];
				en += 6;
				Lugar& p = s_lugar[i];
				// From a guest only its own; from the host everybody's but this console's.
				const bool vale = p.esta && i != s_yo && (s_anfitrion ? i == quien : true) && cual <= p.hasta;
				for (int t = 0; t < tramos; t++)
				{
					if (en + 9 > n)
						return;
					Mando m;
					std::memcpy(&m, d + en + 1, 8);
					for (int v = d[en]; v > 0; v--, cual++)
						if (vale && cual == p.hasta && p.hasta < s_cuadro + kAnillo / 2)
						{
							s_mandos[i][cual % kAnillo] = m;
							p.hasta++;
							nuevo = true;
						}
					en += 9;
				}
			}
			if (nuevo)
			{
				s_aviso.notify_all();
				if (s_anfitrion) // the others wait for them
					for (int i = 1; i < kLugares; i++)
						if (i != quien && s_lugar[i].esta && !s_lugar[i].ido)
							MandaMandos(i);
			}
		}

		// "Which address do you see me with?" (RFC 5389): to know what goes in the code.
		void Pregunta(Espejo& e)
		{
			uint8_t d[20] = {0, 1, 0, 0, 0x21, 0x12, 0xA4, 0x42};
			if (e.pregunta[0] == 0 && e.pregunta[1] == 0)
				for (int i = 0; i < 3; i++)
				{
					const uint32_t v = Azar();
					std::memcpy(e.pregunta + i * 4, &v, 4);
				}
			std::memcpy(d + 8, e.pregunta, 12);
			e.preguntado = Reloj::now();
			if (s_toma >= 0)
				sendto(s_toma, d, sizeof(d), 0, reinterpret_cast<const sockaddr*>(&e.dir), sizeof(e.dir));
		}

		bool Respuesta(const uint8_t* d, size_t n)
		{
			static constexpr uint8_t marca[4] = {0x21, 0x12, 0xA4, 0x42};
			if (n < 20 || d[0] != 1 || d[1] != 1 || std::memcmp(d + 4, marca, 4) != 0)
				return false;
			for (Espejo& e : s_espejo)
			{
				if (e.preguntado == Punto{} || std::memcmp(d + 8, e.pregunta, 12) != 0) // nothing asked yet: it isn't an answer
					continue;
				for (size_t en = 20; en + 4 <= n;)
				{
					const unsigned cual = d[en] << 8 | d[en + 1], largo = d[en + 2] << 8 | d[en + 3];
					if (en + 4 + largo > n)
						break;
					const uint8_t* const v = d + en + 4;
					if ((cual == 0x20 || cual == 0x01) && largo >= 8 && v[1] == 1)
					{
						const bool x = cual == 0x20;
						e.puerto_fuera = static_cast<uint16_t>((v[2] << 8 | v[3]) ^ (x ? 0x2112 : 0));
						for (int i = 0; i < 4; i++)
							e.ip[i] = static_cast<uint8_t>(v[4 + i] ^ (x ? marca[i] : 0));
						e.dijo = true;
						if (x)
							break;
					}
					en += 4 + ((largo + 3) & ~3u);
				}
				s_aviso.notify_all();
			}
			return true;
		}

		bool Dificil() { return s_espejo[0].dijo && s_espejo[1].dijo && s_espejo[0].puerto_fuera != s_espejo[1].puerto_fuera; }

		// This console's code: the host's room, or the one that a guest sends back.
		void HazCodigo()
		{
			uint8_t ip[4] = {};
			uint16_t puerto = s_puerto;
			const Espejo* const e = s_espejo[0].dijo ? &s_espejo[0] : s_espejo[1].dijo ? &s_espejo[1] : nullptr;
			if (e)
			{
				std::memcpy(ip, e->ip, 4);
				if (!s_anfitrion || s_puerto_abierto != 1)
					puerto = e->puerto_fuera;
			}
			else if (!s_ganchos.mi_ip || !s_ganchos.mi_ip(ip)) // no way out: only in this house
				return Termina(Motivo::SinRed);
			s_codigo = HacerCodigo(ip, puerto, s_secreto);
			s_solo_casa = !e;
			Registro("En linea: the code is ready (%s, router's port %s%s)", e ? "from outside" : "only this house",
				s_puerto_abierto == 1 ? "open" : s_puerto_abierto == 0 ? "not opened" : "no answer", Dificil() ? ", another port for each one" : "");
		}

		void Recibe(const sockaddr_in& de, const uint8_t* d, size_t n)
		{
			if (Respuesta(d, n) || n < sizeof(Cabeza) + 8)
				return;
			Cabeza c;
			std::memcpy(&c, d, sizeof(c));
			if (c.magia != kMagia)
				return;
			const ForjaLanClave::Digest firma = ForjaLanClave::Hmac(s_clave.data(), s_clave.size(), d, n - 8);
			if (!ForjaLanClave::Same(firma.data(), d + n - 8, 8))
				return;
			const uint8_t* const cuerpo = d + sizeof(c);
			const size_t largo = n - 8 - sizeof(c);
			if (c.tipo == HOLA && largo >= sizeof(CuerpoHola))
			{
				CuerpoHola h;
				std::memcpy(&h, cuerpo, sizeof(h));
				RecibeHola(de, c.id, h);
			}
			else if (c.tipo == SALA && largo >= sizeof(CuerpoSala))
			{
				CuerpoSala s;
				std::memcpy(&s, cuerpo, sizeof(s));
				RecibeSala(de, c.id, s);
			}
			else if (c.tipo == MANDOS)
				RecibeMandos(de, c.id, cuerpo, largo);
			else if (c.tipo == PINCHO && !s_anfitrion && s_estado == Estado::Llamando)
				s_llamo_a = de; // the room calls this console, from an address that isn't the code's: its router gives another for each one
			else if (c.tipo == ADIOS)
			{
				if (!s_anfitrion && c.id == s_id && c.de == 0)
					Termina(Motivo::SeFueLaSala, 0);
				else if (s_anfitrion)
					for (int i = 1; i < kLugares; i++)
						if (s_lugar[i].esta && s_lugar[i].id == c.id)
							SeFue(i);
			}
		}

		void Cuida()
		{
			// The addresses, before the code: the host's room waits for the router too, up to 5 s.
			if (!s_directo && (s_estado == Estado::Abriendo || s_estado == Estado::Llamando || s_estado == Estado::Sala))
			{
				for (Espejo& e : s_espejo)
					if (e.resuelto && Hace(e.preguntado) >= (e.dijo ? 15000 : 400))
						Pregunta(e);
				const int lleva = Hace(s_desde);
				const bool dos = s_espejo[0].dijo && s_espejo[1].dijo, una = s_espejo[0].dijo || s_espejo[1].dijo;
				const bool nadie = s_buscados && !s_espejo[0].resuelto && !s_espejo[1].resuelto; // there's no way out of this house
				// This house's code was made because nobody outside answered: if somebody does, it's made again (the old one still opens the room at home).
				if (s_solo_casa && (dos || una))
					HazCodigo();
				if (s_codigo.empty() && (dos || nadie || (una && lleva > 2500) || lleva > 6000) && (!s_anfitrion || s_puerto_abierto >= 0 || lleva > 5000))
				{
					HazCodigo();
					if (s_estado == Estado::Abriendo)
						s_estado = Estado::Sala;
				}
			}
			if (s_anfitrion)
			{
				if (s_pincho.sin_port && Reloj::now() < s_pincho_hasta && s_fase == kAbierta)
				{
					static Punto ultimo;
					if (Hace(ultimo) >= 200)
					{
						ultimo = Reloj::now();
						Manda(s_pincho, PINCHO, 0, nullptr, 0);
					}
				}
				for (int i = 1; i < kLugares; i++)
				{
					if (!s_lugar[i].esta || s_lugar[i].ido)
						continue;
					if (Hace(s_lugar[i].visto) > kSilencio)
						SeFue(i);
					else if (s_abierta && s_fase == kAbierta && !s_lugar[i].tiene_juego && Hace(s_lugar[i].con_juego) > g_sin_juego_ms)
						Echa(i, Motivo::SinJuego); // otherwise nobody else comes in, and the match can't begin
					else if (Hace(s_lugar[i].saludado) >= (s_estado == Estado::Jugando ? 1000 : 250))
						MandaSala(i);
				}
			}
			else if (s_estado == Estado::Abriendo || s_estado == Estado::Llamando)
			{
				static Punto ultimo;
				if (Hace(ultimo) >= 250)
				{
					ultimo = Reloj::now();
					MandaHola(s_llamo_a);
					if (!s_directo) // the same house: a router seldom gives back what comes from inside for its own address
					{
						uint8_t ip[4];
						if (s_ganchos.mi_ip && s_ganchos.mi_ip(ip))
						{
							ip[3] = 255;
							MandaHola(Direccion(ip, kPuerto));
						}
						static constexpr uint8_t todos[4] = {255, 255, 255, 255};
						MandaHola(Direccion(todos, kPuerto));
					}
				}
			}
			else if (s_estado != Estado::Cerrado && s_estado != Estado::Solo)
			{
				if (Hace(s_lugar[0].visto) > kSilencio)
					Termina(Motivo::SeFueLaSala, 0);
				else if (Hace(s_lugar[0].saludado) >= (s_estado == Estado::Jugando ? 1000 : 250))
				{
					s_lugar[0].saludado = Reloj::now();
					MandaHola(s_lugar[0].dir);
				}
			}
			// Lost on the way: what the others don't say that they have, again.
			if (s_estado == Estado::Jugando)
				for (int i = 0; i < kLugares; i++)
				{
					Lugar& l = s_lugar[i];
					if (i == s_yo || !l.esta || l.ido || (!s_anfitrion && i != 0) || Hace(l.mandado) < 20)
						continue;
					bool falta = Hace(l.mandado) > 250;
					for (int j = 0; j < kLugares; j++)
						falta |= j != i && s_lugar[j].esta && (s_anfitrion || j == s_yo) && l.tienen[j] < s_lugar[j].hasta;
					if (falta)
						MandaMandos(i);
				}
		}

		// Loose: with no Internet a lookup takes 15 s, and neither the room nor who closes it waits for that.
		void BuscaEspejos(uint32_t ronda)
		{
			if (s_ganchos.hilo)
				s_ganchos.hilo();
			for (;;)
			{
				bool faltan = false;
				for (Espejo& e : s_espejo)
				{
					{
						std::lock_guard candado(s_llave);
						if (s_ronda != ronda)
							return;
						if (e.resuelto)
							continue;
					}
					uint8_t ip[4];
					const bool bien = s_ganchos.resolver(e.nombre, ip);
					std::lock_guard candado(s_llave);
					if (s_ronda != ronda)
						return;
					if (bien)
					{
						e.dir = Direccion(ip, e.puerto);
						e.resuelto = true;
						Pregunta(e);
					}
					faltan |= !bien;
				}
				{
					std::lock_guard candado(s_llave);
					if (s_ronda == ronda)
						s_buscados = true;
				}
				if (!faltan)
					return;
				usleep(3000000);
			}
		}

		void Hilo()
		{
			if (s_ganchos.hilo)
				s_ganchos.hilo();
			std::unique_lock candado(s_llave);
			if (!s_directo && s_ganchos.resolver)
				std::thread(BuscaEspejos, s_ronda).detach();
			else
				s_buscados = true;
			while (!s_cerrar)
			{
				Cuida();
				int espera = 5;
				for (size_t i = 0; i < s_tarde.size();)
				{
					const auto falta = std::chrono::duration_cast<ms>(s_tarde[i].cuando - Reloj::now()).count();
					if (falta <= 0)
					{
						sendto(s_toma, s_tarde[i].datos.data(), s_tarde[i].datos.size(), 0, reinterpret_cast<const sockaddr*>(&s_tarde[i].a),
							sizeof(sockaddr_in));
						s_tarde[i] = std::move(s_tarde.back());
						s_tarde.pop_back();
					}
					else
						espera = std::min<int>(espera, static_cast<int>(falta)), i++;
				}
				const int toma = s_toma;
				candado.unlock();
				pollfd p = {toma, POLLIN, 0};
				poll(&p, 1, espera);
				uint8_t d[1500];
				for (int i = 0; i < 64; i++)
				{
					sockaddr_in de{};
					socklen_t largo = sizeof(de);
					const ssize_t n = recvfrom(toma, d, sizeof(d), 0, reinterpret_cast<sockaddr*>(&de), &largo);
					if (n <= 0)
						break;
					std::lock_guard otro(s_llave);
					if (!s_cerrar)
						Recibe(de, d, static_cast<size_t>(n));
				}
				candado.lock();
			}
			// The goodbye, three times: nobody answers it.
			g_red_mala = {};
			for (int i = 0; i < 3; i++)
			{
				if (!s_anfitrion && s_lugar[0].dir.sin_port)
					Manda(s_lugar[0].dir, ADIOS, s_id, nullptr, 0);
				for (int j = 1; s_anfitrion && j < kLugares; j++)
					if (s_lugar[j].esta && !s_lugar[j].ido)
					{
						if (s_fase == kNo)
							MandaSala(j);
						else
							Manda(s_lugar[j].dir, ADIOS, s_lugar[j].id, nullptr, 0);
					}
				candado.unlock();
				usleep(15000);
				candado.lock();
			}
			close(s_toma);
			s_toma = -1;
			const uint16_t abierto = s_anfitrion ? s_puerto : 0;
			s_puerto_abierto = -1;
			candado.unlock();
			if (abierto && s_ganchos.cerrar_puerto) // whether the router did open it, who asked it knows
				s_ganchos.cerrar_puerto(abierto);
		}

		bool Abre(uint16_t puerto)
		{
			s_toma = socket(AF_INET, SOCK_DGRAM, 0);
			if (s_toma < 0)
				return false;
			fcntl(s_toma, F_SETFL, fcntl(s_toma, F_GETFL, 0) | O_NONBLOCK);
			const int uno = 1, sitio = 256 * 1024;
			setsockopt(s_toma, SOL_SOCKET, SO_BROADCAST, &uno, sizeof(uno));
			setsockopt(s_toma, SOL_SOCKET, SO_RCVBUF, &sitio, sizeof(sitio));
			setsockopt(s_toma, SOL_SOCKET, SO_SNDBUF, &sitio, sizeof(sitio));
			static constexpr uint8_t cualquiera[4] = {};
			for (int i = 0; i < 2; i++) // the usual port, or any: a guest doesn't need it
			{
				const sockaddr_in d = Direccion(cualquiera, i == 0 ? puerto : 0);
				if (bind(s_toma, reinterpret_cast<const sockaddr*>(&d), sizeof(d)) != 0)
					continue;
				sockaddr_in mia{};
				socklen_t largo = sizeof(mia);
				s_puerto = getsockname(s_toma, reinterpret_cast<sockaddr*>(&mia), &largo) == 0 && mia.sin_port ? ntohs(mia.sin_port) : puerto;
				return true;
			}
			close(s_toma);
			s_toma = -1;
			return false;
		}

		void PonSecreto(uint32_t secreto)
		{
			s_secreto = secreto & 0xFFFFFFF;
			char texto[16];
			std::snprintf(texto, sizeof(texto), "FJO1-%07x", s_secreto);
			s_clave = ForjaLanClave::Stretch(texto);
			s_abierta = s_estuvo_abierta = false;
			s_fuera.clear();
			s_pincho = {};
		}

		void Comienza(bool anfitrion, uint32_t secreto, const Casa& casa)
		{
			Salir();
			uint8_t ip[4];
			if (s_ganchos.mi_ip)
				s_ganchos.mi_ip(ip); // the PS4's network has to be up before the first socket
			std::lock_guard candado(s_llave);
			s_anfitrion = anfitrion;
			PonSecreto(secreto);
			s_compilacion = casa.compilacion;
			s_bios = casa.bios;
			std::memcpy(s_bios_nombre, casa.bios_nombre, sizeof(s_bios_nombre));
			s_bios_nombre[sizeof(s_bios_nombre) - 1] = 0;
			std::memset(s_su_bios, 0, sizeof(s_su_bios));
			s_en_partida = 0;
			s_id = Azar();
			s_yo = anfitrion ? 0 : 1; // until the host says which
			for (Lugar& l : s_lugar)
			{
				l = {};
				std::fill(std::begin(l.dicen), std::end(l.dicen), 127);
			}
			s_lugar[s_yo].esta = true;
			Copia(s_lugar[s_yo].nombre, casa.nombre.c_str());
			s_motivo = Motivo::Ninguno;
			s_de_quien = -1;
			s_en_menu = s_tengo = s_abri = s_directo = false;
			s_fase = kAbierta;
			s_acuerdo = {};
			s_codigo.clear();
			for (Espejo& e : s_espejo)
				e = {e.nombre, e.puerto};
			s_puerto_abierto = -1;
			s_buscados = s_solo_casa = false;
			s_ronda++;
			s_cuadro = s_cuadro_ventana = s_cuadro_retraso = 0;
			s_esperas = s_esperado_ms = s_separadas = 0;
			s_frenado_us = 0;
			s_delante = 0;
			s_ventanas_buenas = 0;
			s_cuadro_en = {};
			std::memset(s_huellas, 0, sizeof(s_huellas));
			s_tarde.clear();
			s_desde = Reloj::now();
			s_cerrar = false;
		}
	} // namespace

	void Preparar(const Ganchos& ganchos) { s_ganchos = ganchos; }

	static constexpr char kLetras[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

	static uint32_t Mezcla(uint32_t v)
	{
		v = (v ^ (v >> 15)) * 0x2C1B3C6Du;
		v = (v ^ (v >> 12)) * 0x297A2D39u;
		return v ^ (v >> 15);
	}

	std::string HacerCodigo(const uint8_t ip[4], uint16_t puerto, uint32_t secreto)
	{
		secreto &= 0xFFFFFFF;
		uint32_t donde;
		std::memcpy(&donde, ip, 4);
		donde ^= Mezcla(secreto + 1); // not to hide it, only so that nobody reads it at a glance: who has the code can call that address
		const uint16_t cual = puerto ^ static_cast<uint16_t>(Mezcla(secreto + 2));
		const uint32_t prueba = Mezcla(secreto ^ Mezcla(donde) ^ (cual * 65537u)) >> 28;
		uint8_t b[10];
		const uint32_t alto = secreto << 4 | prueba;
		std::memcpy(b, &alto, 4);
		std::memcpy(b + 4, &donde, 4);
		std::memcpy(b + 8, &cual, 2);
		std::string codigo;
		for (int i = 0; i < 16; i++)
		{
			unsigned v = 0;
			for (int k = 0; k < 5; k++)
				v = v << 1 | ((b[(i * 5 + k) / 8] >> ((i * 5 + k) % 8)) & 1);
			if (i && i % 4 == 0)
				codigo += '-';
			codigo += kLetras[v];
		}
		return codigo;
	}

	bool LeerCodigo(const std::string& codigo, uint8_t ip[4], uint16_t& puerto, uint32_t& secreto)
	{
		uint8_t b[10] = {};
		int n = 0;
		for (char c : codigo)
		{
			c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
			c = c == 'O' ? '0' : c == 'I' || c == 'L' ? '1' : c == 'U' ? 'V' : c; // as they are misread
			const char* const donde = c ? std::strchr(kLetras, c) : nullptr;
			if (!donde)
				continue; // a dash, a space
			if (n == 16)
				return false;
			const unsigned v = static_cast<unsigned>(donde - kLetras);
			for (int k = 0; k < 5; k++)
				if (v >> (4 - k) & 1)
					b[(n * 5 + k) / 8] |= static_cast<uint8_t>(1 << ((n * 5 + k) % 8));
			n++;
		}
		if (n != 16)
			return false;
		uint32_t alto, direccion;
		uint16_t cual;
		std::memcpy(&alto, b, 4);
		std::memcpy(&direccion, b + 4, 4);
		std::memcpy(&cual, b + 8, 2);
		secreto = alto >> 4;
		if (Mezcla(secreto ^ Mezcla(direccion) ^ (cual * 65537u)) >> 28 != (alto & 15))
			return false;
		direccion ^= Mezcla(secreto + 1);
		std::memcpy(ip, &direccion, 4);
		puerto = cual ^ static_cast<uint16_t>(Mezcla(secreto + 2));
		return puerto != 0;
	}

	bool Crear(const Juego& juego, int lugares, int multitap, const Casa& casa)
	{
		Comienza(true, g_secreto_de_prueba ? g_secreto_de_prueba : Azar(), casa);
		{
			std::lock_guard candado(s_llave);
			s_juego = juego;
			s_lugares = std::clamp(lugares, 2, kLugares);
			s_multitap = multitap & 3;
			if (!Abre(kPuerto))
			{
				s_motivo = Motivo::SinRed;
				return false;
			}
			s_estado = Estado::Abriendo;
			s_hilo = std::thread(Hilo);
		}
		Registro("En linea: a room for %d players", s_lugares);
		if (s_ganchos.abrir_puerto)
			s_ganchos.abrir_puerto(s_puerto);
		else
			PuertoAbierto(false);
		return true;
	}

	static bool Llama(const uint8_t ip[4], uint16_t puerto, uint32_t secreto, const Casa& casa, bool directo)
	{
		Comienza(false, secreto, casa);
		std::lock_guard candado(s_llave);
		s_directo = directo;
		s_llamo_a = Direccion(ip, puerto);
		if (!Abre(kPuerto))
		{
			s_motivo = Motivo::SinRed;
			return false;
		}
		s_estado = Estado::Llamando;
		s_hilo = std::thread(Hilo);
		return true;
	}

	bool Entrar(const std::string& codigo, const Casa& casa)
	{
		uint8_t ip[4];
		uint16_t puerto;
		uint32_t secreto;
		if (!LeerCodigo(codigo, ip, puerto, secreto))
		{
			Salir();
			std::lock_guard candado(s_llave);
			s_motivo = Motivo::CodigoMal;
			return false;
		}
		Registro("En linea: calling a room");
		return Llama(ip, puerto, secreto, casa, false);
	}

	bool EntrarA(const uint8_t ip[4], uint16_t puerto, uint32_t secreto, const Casa& casa)
	{
		return Llama(ip, puerto, secreto, casa, true);
	}

	bool Vuelta(const std::string& codigo)
	{
		uint8_t ip[4];
		uint16_t puerto;
		uint32_t secreto;
		std::lock_guard candado(s_llave);
		if (!s_anfitrion || !LeerCodigo(codigo, ip, puerto, secreto) || secreto != s_secreto)
			return false;
		s_pincho = Direccion(ip, puerto);
		s_pincho_hasta = Reloj::now() + std::chrono::seconds(120);
		return true;
	}

	void Abierta(bool si)
	{
		std::lock_guard candado(s_llave);
		if (!s_anfitrion)
			return;
		if (si && !s_abierta)
			for (Lugar& l : s_lugar) // who was already in has its time too
				l.con_juego = Reloj::now();
		s_abierta = si;
		s_estuvo_abierta |= si;
	}

	bool CodigoNuevo()
	{
		std::lock_guard candado(s_llave);
		if (!s_anfitrion || (s_estado != Estado::Sala && s_estado != Estado::Abriendo) ||
			std::any_of(s_lugar + 1, s_lugar + kLugares, [](const Lugar& l) { return l.esta; }))
			return false;
		PonSecreto(Azar());
		if (!s_codigo.empty())
			HazCodigo();
		return true;
	}

	bool Sacar(int lugar, uint32_t quien)
	{
		std::lock_guard candado(s_llave);
		if (!s_anfitrion || s_estado != Estado::Sala || lugar < 1 || lugar >= kLugares || !s_lugar[lugar].esta || s_lugar[lugar].id != quien)
			return false;
		Echa(lugar, Motivo::TeSacaron);
		return true;
	}

	void Titulo(const std::string& titulo)
	{
		std::lock_guard candado(s_llave);
		if (s_anfitrion)
			std::snprintf(s_juego.titulo, sizeof(s_juego.titulo), "%s", titulo.c_str());
	}

	void MiNombre(const std::string& nombre)
	{
		std::lock_guard candado(s_llave);
		Copia(s_lugar[s_yo].nombre, nombre.c_str());
	}

	void TengoElJuego(bool si)
	{
		std::lock_guard candado(s_llave);
		s_tengo = si;
		s_lugar[s_yo].tiene_juego = si;
	}

	bool Empezar()
	{
		std::lock_guard candado(s_llave);
		if (!s_anfitrion || s_estado != Estado::Sala)
			return false;
		int personas = 1;
		uint8_t quienes = 1;
		for (int i = 1; i < kLugares; i++)
		{
			if (!s_lugar[i].esta)
				continue;
			if (!s_lugar[i].tiene_juego)
				return false;
			personas++;
			quienes |= static_cast<uint8_t>(1 << i);
		}
		if (personas < 2)
			return false;
		s_en_partida = quienes;
		if (personas == 2)
			s_multitap = 0;
		s_fase = kEmpieza;
		s_estado = Estado::Empezando;
		s_desde = Reloj::now();
		for (int i = 1; i < kLugares; i++)
			if (s_lugar[i].esta)
				MandaSala(i);
		return true;
	}

	void Salir(Motivo motivo)
	{
		{
			std::lock_guard candado(s_llave);
			if (s_estado != Estado::Cerrado && s_estado != Estado::Solo)
				Termina(motivo);
			s_estado = Estado::Cerrado;
			s_cerrar = true;
			s_ronda++;
		}
		s_aviso.notify_all();
		if (s_hilo.joinable())
			s_hilo.join();
	}

	void PuertoAbierto(bool si)
	{
		std::lock_guard candado(s_llave);
		s_puerto_abierto = si ? 1 : 0;
	}

	void EnMenu(bool si)
	{
		std::lock_guard candado(s_llave);
		if (s_en_menu == si || s_estado != Estado::Jugando)
			return;
		s_en_menu = si;
		if (!s_anfitrion)
			MandaHola(s_lugar[0].dir);
		else
			for (int i = 1; i < kLugares; i++)
				if (s_lugar[i].esta && !s_lugar[i].ido)
					MandaSala(i);
	}

	bool Activa()
	{
		std::lock_guard candado(s_llave);
		return s_estado != Estado::Cerrado && s_estado != Estado::Solo;
	}

	Vista Ver()
	{
		std::lock_guard candado(s_llave);
		Vista v;
		v.estado = s_estado;
		v.motivo = s_motivo;
		v.de_quien = s_de_quien;
		v.anfitrion = s_anfitrion;
		v.yo = s_yo;
		v.lugares = s_lugares;
		v.multitap = s_multitap;
		v.juego = s_juego;
		v.codigo = s_codigo;
		v.en_partida = s_en_partida;
		std::memcpy(v.su_bios, s_su_bios, sizeof(v.su_bios));
		v.alcanzable = s_puerto_abierto == 1;
		v.abierta = s_abierta;
		v.estuvo_abierta = s_estuvo_abierta;
		v.dificil = Dificil();
		v.solo_casa = s_solo_casa;
		v.retraso = s_retraso;
		v.llamando_s = s_estado == Estado::Llamando || s_estado == Estado::Abriendo ? Hace(s_desde) / 1000 : 0;
		v.separadas = s_separadas;
		v.esperas = s_esperas;
		v.esperado_ms = s_esperado_ms;
		v.frenado_ms = static_cast<uint32_t>(s_frenado_us / 1000);
		for (int i = 0; i < kLugares; i++)
		{
			const Lugar& l = s_lugar[i];
			Persona& p = v.persona[i];
			p.esta = l.esta && !l.ido;
			p.tiene_juego = i == s_yo ? s_tengo || s_anfitrion : l.tiene_juego;
			p.abrio = i == s_yo ? s_abri : l.abrio;
			p.en_menu = i == s_yo ? s_en_menu : l.en_menu;
			p.ping = l.ping;
			std::memcpy(p.nombre, l.nombre, sizeof(p.nombre));
			p.quien = l.id;
			v.personas += p.esta;
		}
		return v;
	}

	bool AlJuego(const Acuerdo& mio)
	{
		std::unique_lock candado(s_llave);
		if (s_estado != Estado::Empezando)
			return false;
		s_acuerdo = mio;
		s_abri = true;
		if (!s_anfitrion)
			MandaHola(s_lugar[0].dir);
		const Punto empezo = Reloj::now();
		while (s_estado == Estado::Empezando)
		{
			int falta = -1;
			if (s_anfitrion)
			{
				for (int i = 1; i < kLugares; i++)
					if (s_lugar[i].esta && !s_lugar[i].ido && !s_lugar[i].abrio)
						falta = i;
				if (falta < 0)
				{
					Motivo motivo = Motivo::Ninguno;
					int peor = 0;
					for (int i = 1; i < kLugares; i++)
					{
						const Lugar& l = s_lugar[i];
						if (!l.esta || l.ido)
							continue;
						const Acuerdo& a = l.acuerdo;
						const Motivo m = a.compilacion != mio.compilacion ? Motivo::OtraVersion :
						                 a.bios != mio.bios               ? Motivo::OtraBios :
						                 a.disco != mio.disco             ? Motivo::OtroDisco :
						                 a.idioma != mio.idioma           ? Motivo::OtroIdioma :
						                 a.procesador != mio.procesador   ? Motivo::OtrosAjustes :
						                 a.traductor != mio.traductor     ? Motivo::OtraMemoria :
						                                                    Motivo::Ninguno;
						if (m != Motivo::Ninguno)
							motivo = m, s_de_quien = i;
						peor = std::max(peor, l.ping);
					}
					if (motivo != Motivo::Ninguno)
					{
						s_motivo = motivo;
						s_fase = kNo;
						Termina(motivo, s_de_quien);
						return false;
					}
					s_retraso = std::clamp(static_cast<int>(std::ceil((peor / 2.0 + 8.0) / s_periodo)) + 1, 2, 10);
					s_fase = kJuega;
					s_estado = Estado::Jugando;
					for (int i = 1; i < kLugares; i++)
						if (s_lugar[i].esta && !s_lugar[i].ido)
							MandaSala(i);
					break;
				}
			}
			else if (s_fase == kJuega)
			{
				s_retraso = std::clamp(static_cast<int>(std::ceil((std::max(s_lugar[0].ping, 0) / 2.0 + 8.0) / s_periodo)) + 1, 2, 10);
				s_estado = Estado::Jugando;
				break;
			}
			const int lleva = Hace(empezo);
			if (lleva > kAbrir)
			{
				Termina(Motivo::TardoMucho, falta);
				return false;
			}
			if (s_ganchos.esperando)
			{
				candado.unlock();
				const bool sigue = s_ganchos.esperando(static_cast<uint32_t>(lleva), falta < 0 ? 0 : falta);
				candado.lock();
				if (!sigue)
				{
					Termina(Motivo::Salio);
					return false;
				}
			}
			s_aviso.wait_for(candado, ms(50));
		}
		if (s_estado != Estado::Jugando)
			return false;
		Registro("En linea: the game starts, player %d, %d frames of delay, ping %d ms", s_yo + 1, s_retraso, s_anfitrion ? s_lugar[1].ping : s_lugar[0].ping);
		return true;
	}

	bool Cuadro(uint32_t cuadro, const Mando& mio, Mando de_todos[kLugares])
	{
		for (int i = 0; i < kLugares; i++)
			de_todos[i] = {};
		std::unique_lock candado(s_llave);
		de_todos[s_yo] = mio;
		if (s_estado != Estado::Jugando)
			return false;
		const Punto ahora = Reloj::now();
		if (s_cuadro_en != Punto{})
		{
			const double tardo = std::chrono::duration<double, std::milli>(ahora - s_cuadro_en).count();
			if (tardo > 8 && tardo < 60)
				s_periodo += (tardo - s_periodo) * 0.02;
		}
		s_cuadro_en = ahora;
		s_cuadro = cuadro;

		// This one's, for some frames from now: the time they take to arrive.
		Lugar& yo = s_lugar[s_yo];
		while (yo.hasta <= cuadro + static_cast<uint32_t>(s_retraso))
		{
			s_mandos[s_yo][yo.hasta % kAnillo] = g_guion ? g_guion(yo.hasta) : mio;
			yo.hasta++;
		}
		const auto Rellena = [&] { // who left plays with nothing pressed, and the host says so to the rest
			for (int i = 1; s_anfitrion && i < kLugares; i++)
				if (s_lugar[i].esta && s_lugar[i].ido)
					while (s_lugar[i].hasta <= cuadro + 60) // far ahead: with nothing pressed there's no delay to notice, and it never makes a far guest wait
						s_mandos[i][s_lugar[i].hasta++ % kAnillo] = {};
		};
		Rellena();
		MandosATodos();

		// The console that is ahead of the others waits a little at each frame: otherwise it's always short of theirs.
		{
			double delante = 0;
			bool alguien = false;
			for (int i = 0; i < kLugares; i++)
			{
				const Lugar& l = s_lugar[i];
				if (i == s_yo || !l.esta || l.ido || l.en_menu || (!s_anfitrion && i != 0) || l.su_cuadro_en == Punto{} || Hace(l.su_cuadro_en) > 500)
					continue;
				const double va = l.su_cuadro + (std::chrono::duration<double, std::milli>(ahora - l.su_cuadro_en).count() + std::max(l.ping, 0) / 2.0) / s_periodo;
				delante = alguien ? std::max(delante, cuadro - va) : cuadro - va;
				alguien = true;
			}
			s_delante = alguien ? s_delante + (std::clamp(delante, -20.0, 20.0) - s_delante) * 0.05 : 0;
			if (s_delante > 0.35 && s_ganchos.frenar)
			{
				// Two consoles at full speed: nobody sees it. One that can't keep up: this one goes at its pace, instead of in jerks.
				const uint32_t us = static_cast<uint32_t>(std::min(s_delante * s_periodo * (s_delante > 1.5 ? 200.0 : 30.0), s_periodo * 600.0));
				s_frenado_us += us;
				candado.unlock(); // the network's thread goes on meanwhile
				s_ganchos.frenar(us);
				candado.lock();
			}
		}

		bool larga = false;
		for (int i = 0; i < kLugares; i++)
		{
			Lugar& l = s_lugar[i];
			if (i == s_yo || !l.esta)
				continue;
			int holgura = static_cast<int>(l.hasta) - 1 - static_cast<int>(cuadro);
			if (holgura < 0)
			{
				const Punto empezo = Reloj::now();
				while (l.hasta <= cuadro && s_estado == Estado::Jugando)
				{
					s_aviso.wait_for(candado, ms(20));
					Rellena();
					const int lleva = Hace(empezo);
					if (lleva >= 100 && l.hasta <= cuadro && s_ganchos.esperando)
					{
						candado.unlock();
						const bool sigue = s_ganchos.esperando(static_cast<uint32_t>(lleva), i);
						candado.lock();
						if (!sigue)
						{
							// Whoever made the room, with somebody else still in it: only the one that doesn't come is left out. If not, this console goes.
							bool otro = false;
							for (int j = 1; s_anfitrion && j < kLugares; j++)
								otro |= j != i && s_lugar[j].esta && !s_lugar[j].ido;
							if (otro)
								SeFue(i);
							else
								Termina(Motivo::Salio);
						}
					}
				}
				const int lleva = Hace(empezo);
				s_esperas++;
				s_esperado_ms += static_cast<uint32_t>(lleva);
				larga |= lleva > 400 || l.en_menu;
				holgura = -static_cast<int>(std::ceil(lleva / s_periodo));
			}
			if (!larga)
				l.Llego(holgura);
		}
		if (larga) // a pause or a load: it says nothing of the network
			for (Lugar& l : s_lugar)
				l.holgura = l.holgura_2 = 127;
		if (s_estado != Estado::Jugando)
			return false;
		for (int i = 0; i < kLugares; i++)
			if (s_lugar[i].esta)
				de_todos[i] = s_mandos[i][cuadro % kAnillo];

		// Each half a second, how early everybody's come; and by what the others say of this one's, more or less delay for them. Each console
		// decides its own: the frame of each controller is written with it.
		if (cuadro - s_cuadro_ventana >= 30)
		{
			s_cuadro_ventana = cuadro;
			for (Lugar& l : s_lugar)
			{
				l.holgura_ultima = l.holgura_2;
				l.holgura = l.holgura_2 = 127;
			}
			int dicen = 127;
			for (int i = 0; i < kLugares; i++)
				if (i != s_yo && s_lugar[i].esta && !s_lugar[i].ido && (s_anfitrion || i == 0))
					dicen = std::min(dicen, s_lugar[i].dicen[s_yo]);
			s_ventanas_buenas = dicen >= 3 && dicen != 127 ? s_ventanas_buenas + 1 : 0;
			const int antes = s_retraso;
			if (cuadro < 240)
				s_ventanas_buenas = 0; // the PS2's start: each console opens the game at its own pace
			else if (dicen <= 0 && s_delante > -1.0 && cuadro - s_cuadro_retraso >= 60) // behind the others, it's not the network's fault
				s_retraso = std::min(kRetrasoMax, s_retraso + std::clamp(1 - dicen, 1, 3));
			else if (s_ventanas_buenas >= (dicen >= 5 ? 4 : 10) && s_retraso > 2)
				s_retraso--, s_ventanas_buenas = 0;
			if (s_retraso != antes)
			{
				s_cuadro_retraso = cuadro;
				Registro("En linea: delay %d -> %d frames at frame %u (they come %d early at worst)", antes, s_retraso, cuadro, dicen);
			}
		}
		return true;
	}

	void Huella(uint32_t cuadro, uint32_t suma)
	{
		std::lock_guard candado(s_llave);
		if (s_estado != Estado::Jugando || cuadro == 0)
			return;
		s_huellas[(cuadro / 60) % 64] = {cuadro, suma};
		for (int i = 0; i < kLugares; i++)
			if (i != s_yo && s_lugar[i].esta && s_lugar[i].huella_cuadro == cuadro)
				ComparaHuella(i);
	}
} // namespace ForjaEnLinea
