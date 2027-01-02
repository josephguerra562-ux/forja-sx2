// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app), "Jugar en línea": see ForjaEnLinea.h.
//
// Every datagram: Cabeza, a body and 8 bytes of HMAC-SHA256 with the room's key. All of it little-endian, as the consoles are.
//   HOLA    guest->host  who it is, what it has open, its Acuerdo; four a second out of the game, one a second in it
//   SALA    host->guest  the answer: its place, the game, everybody in the room, and what comes now (Fase)
//   MANDOS  both ways    the controllers that the other doesn't have yet, frame by frame, and what this one has of each
//   ADIOS   both ways
//   PINCHO  host->guest  nothing: it opens the host's router for the guest whose code was typed there
//   ENVIO   both ways    651 in the app: a piece of the host's memory card, or what the guest has of it (ForjaEnvio.h)
//   VOZ     both ways    680: the voice (ForjaVoz.h); the host hands each guest's on to the rest
#include "ForjaEnLinea.h"
#include "ForjaEnvio.h"
#include "ForjaLanClave.h"

#include <algorithm>
#include <arpa/inet.h>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <random>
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
	bool g_retraso_fino = true;
	bool (*g_leer)(Mando& mando) = nullptr;
	uint32_t (*g_pantalla)() = nullptr;
	bool g_vecinos = true;
	Mando (*g_guion)(uint32_t cuadro) = nullptr;
	GanchosVoz g_voz;
	bool g_volver = false;

	namespace
	{
		using Reloj = std::chrono::steady_clock;
		using Punto = Reloj::time_point;
		using ms = std::chrono::milliseconds;

		constexpr uint32_t kMagia = 0x314F4A46; // FJO1
		constexpr uint32_t kAnillo = 512, kPorPaquete = 40;
		constexpr int kSilencio = 12000; // ms with nothing from a console: it's gone
		constexpr int kSilencioJugando = 25000; // 655 in the app: the same in the match, where who waits can go on without it from the menu
		constexpr int kReabrir = 120000; // 657 in the app: the host's Forja is opening again
		constexpr int kAbrir = 180000; // the most a console can take to open the game
		// 675 in the app, in a match that one can come back to: nothing is lost by giving somebody up soon, and a wait under this costs less than a
		// point. A guest waits for the host much more: without it there's no match.
		constexpr int kSilencioVuelven = 10000, kSilencioAnfitrion = 90000;
		constexpr int kPara = 240000; // the most that everybody stands still for who comes back
		constexpr int kSeEsperan = 15000; // two come back at once, and one of them is still opening the game: one stop for both
		constexpr int kHueco = 60000; // after that long, a place can be somebody else's, who has the code
		constexpr int kPincha = 30 * 60000; // for how long the host goes on calling who left
		constexpr int kRetrasoMax = 15;
		constexpr int kVecesSinJuego = 2; // that an address can come into an open room without the game

		// 631 and 641 in the app: the delay in ms, by what the others say that this console's controllers needed (Ajusta).
		constexpr int kVentana = 30; // frames
		constexpr uint32_t kRecuerda = 1800, kReciente = 600, kArranque = 240; // frames; the last one: the PS2's start, each console at its own pace
		constexpr uint32_t kPedidos = 256;
		constexpr double kJusto = 1.0; // over the second worst of the last ones
		constexpr double kMinimo = 1.0, kMaximo = 250.0; // ms
		constexpr int kCopias[] = {3, 8}; // ms after a controller is read: it goes again, before knowing whether it got lost
		constexpr int16_t kNoSeSabe = INT16_MIN; // CuerpoMandos::pide's

		enum Tipo : uint8_t
		{
			HOLA = 1, // each one with its number: two of the 1.16 had the same
			SALA,
			MANDOS,
			ADIOS,
			PINCHO,
			VECINO = 6, // 644 in the app: from a guest to another one
			ENVIO = 7, // 651
			VOZ = 0x56, // 680 in the app
		};
		enum Fase : uint8_t
		{
			kAbierta,
			kReparte, // 651 in the app: the card goes to the others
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
			kSabe = 16, // 675 in the app: HOLA's, this console can come back, and stop for others to; SALA's persona: it's coming back
		};
		enum BitsAbierta : uint8_t
		{
			kEsAbierta = 1,
			kEstuvoAbierta = 2,
			kReabre = 4, // 657 in the app
			kPunto = 8, // 672 in the app
			kVuelven = 16, // 675 in the app
		};
		enum Como : uint8_t // 675 in the app: CuerpoSala::como
		{
			kSigue,
			kDeNuevo, // this console was given up: it comes back from the point that it's sent
			kOtroPunto, // it stands with the others, but its game isn't the same: it takes the host's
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
			// 675 in the app: the last common point where this console stands, its game's sum there, and the last delivery of the host's that it loaded
			uint32_t parada, suma, tomado;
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
				uint8_t bits, reparto;
				int16_t ping;
				char nombre[20];
			} persona[kLugares];
			uint32_t reparto; // 651 in the app: kReparte's, the number of what is coming
			uint8_t con_tarjeta, nada[3];
			uint32_t fecha;
			struct // 644 in the app: where the host hears the other guests from, to call them without it; 0: not told
			{
				uint8_t ip[4];
				uint16_t puerto;
			} vecino[kLugares];
			// 675 in the app: the last frame before the common point; the last one that is over, and the host's sum there; for who came back at it,
			// the first frame of its own controller that isn't played yet.
			uint32_t parada, sigue, suma, desde;
			uint8_t como, nada_2[3];
		};
		struct CuerpoVecino
		{
			uint16_t demora, nada; // and then its controllers, as in CuerpoMandos: from, frames, runs, and each run
		};
		// Up to where they reached in the 1.15: a shorter one is of another version, and it's answered all the same, to say so.
		constexpr size_t kHolaDeAntes = offsetof(CuerpoHola, acuerdo) + sizeof(Acuerdo) - sizeof(uint32_t), kSalaDeAntes = offsetof(CuerpoSala, reparto);
		struct CuerpoMandos
		{
			uint32_t cuadro; // the sender's
			uint32_t tengo[kLugares]; // the first frame it doesn't have, of each place
			int8_t holgura[kLugares]; // how many frames early each place's come, at worst; 127 not known
			// 641 in the app, all in tenths of ms: how long ago that frame began, with which delay each place's newest controllers were read, and
			// the delay that each place's would have needed in the last window, by the worst one and by the next to it. ventana: another one.
			uint16_t edad, demora[kLugares];
			int16_t pide[kLugares][2];
			uint32_t huella_cuadro, huella;
			uint32_t parada; // 675 in the app: CuerpoSala's: whoever has the host's controllers up to it has it too
			uint8_t ventana, lugares, idos, nada; // idos: the places that this console knows are out; lugares: bit i: the place i's follow: from (4), frames (1), runs (1), and each run: times (1), controller (8)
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
			// 644 in the app, the host's: the places that this guest knows are out, and how far it has their controllers: it may have got some, straight
			// from them, that never came here. relleno: of who left, everybody has the same ones and the host goes on with nothing pressed.
			uint8_t idos = 0;
			uint32_t dice[kLugares] = {};
			bool relleno = false;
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
			// 641 in the app, in ms: the delay that this place's controllers needed to be here in time: the window's worst, the next to it and how
			// many were late; those of the last whole one, and what this console says of each place's. -1e9 not known.
			double pide[2] = {-1e9, -1e9}, pide_ultima[2] = {-1e9, -1e9}, dicen_pide[kLugares][2];
			int tardes = 0;
			uint16_t demora = 0; // what its newest ones came with
			uint8_t su_ventana = 0;
			uint32_t copias = 0; // of this frame's, already sent
			void Pidio(double cuanto)
			{
				if (cuanto > pide[0])
					pide[1] = pide[0], pide[0] = cuanto;
				else if (cuanto > pide[1])
					pide[1] = cuanto;
			}
			uint32_t su_cuadro = 0;
			Punto su_cuadro_en{};
			uint32_t huella_cuadro = 0, huella = 0;
			// 651 in the app: the card on its way to it
			std::shared_ptr<ForjaEnvio::Emisor> emisor;
			int reparto = 0;
			sockaddr_in vecino{}; // 644 in the app: a guest's for another
			Punto vecino_en{}; // when it was last heard from there, or first called
			bool vecino_oido = false;
			// 675 in the app, coming back
			bool sabe = false, vuelve = false; // vuelve: it takes the host's point; with ido, it's who fell
			Punto ido_en{};
			uint32_t parada = 0, suma = 0, tomado = 0; // what it says: HOLA's
			uint32_t desde = 0; // CuerpoSala's
			Motivo no = Motivo::Ninguno; // why it couldn't come back, and when: for a while it has the same answer, or the match would stop again and again
			Punto no_en{};
			void Limpia(uint32_t cuadro) // a console that begins at that frame
			{
				holgura = holgura_2 = holgura_ultima = 127;
				pide[0] = pide[1] = pide_ultima[0] = pide_ultima[1] = -1e9;
				std::fill(std::begin(dicen), std::end(dicen), 127);
				std::fill(&dicen_pide[0][0], &dicen_pide[0][0] + kLugares * 2, -1e9);
				tardes = 0;
				copias = 0;
				su_cuadro = huella_cuadro = cuadro;
				su_cuadro_en = {};
				en_menu = false;
			}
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
		bool s_reanudada = false; // this process goes on with the room of another one
		bool s_reabre = false, s_callado = false; // 657 in the app: the host's Forja opens again; the thread ends with no goodbye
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
		// 651 in the app: the host's memory card for everybody
		bool s_con_tarjeta = false, s_tarjeta_fallo = false;
		bool s_con_punto = false, s_acepto_punto = false; // 672 in the app: and the place of its game where everybody begins
		bool Reparten() { return s_con_tarjeta || s_con_punto; }
		uint32_t s_fecha = 0;
		uint32_t s_reparto = 0, s_sala_t = 0; // which delivery; the clock of the last SALA, so that an old one doesn't bring back the one before
		std::shared_ptr<const ForjaEnvio::Paquete> s_paquete; // the host's
		std::unique_ptr<ForjaEnvio::Receptor> s_receptor; // a guest's

		// 675 in the app, coming back: see ForjaEnLinea.h. s_parada: the last frame before the common point; the match is stopped while s_sigue isn't it.
		uint32_t s_parada = 0, s_sigue = 0;
		bool s_parado = false; // the host's: it is there already
		uint32_t s_parado_en = 0, s_mi_suma = 0; // where this console stands, and its sum
		Punto s_para_en{}, s_listo_en{};
		uint32_t s_otra_vez = 0; // the host's: no other point before this frame
		int s_fallos = 0, s_juntadas = 0;
		bool s_junta = false; // the games aren't the same any more: a common point puts them together again
		bool s_cargando = false; // CargaVuelta is at it
		bool s_punto_guardado = false; // 679
		bool s_despedida = false;
		bool s_vuelven = false, s_vuelvo = false; // a guest's: the host says that one can come back; this console is coming back
		uint32_t s_trae_parada = 0, s_tomado = 0, s_cargo = 0; // a guest's: which point is coming, the last delivery that it took, and its point
		uint32_t s_suma_sigue = 0; // the host's: s_sigue's sum
		struct
		{
			uint8_t como;
			uint32_t sigue, suma, desde;
		} s_dijo = {}; // the host, in the last SALA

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
		Punto s_llego[kLugares][kAnillo]; // 631 in the app: when each one came
		uint16_t s_vino_con[kLugares][kAnillo]; // 641: and with how much delay it was read
		uint32_t s_cuadro = 0; // the one being played
		int s_retraso = 3, s_ventanas_buenas = 0;
		uint32_t s_cuadro_ventana = 0, s_cuadro_retraso = 0;
		// 641 in the app (g_retraso_fino). The network's thread reads the controller of a frame s_demora ms before that frame begins here.
		double s_demora = 50.0, s_demora_dicha = 0;
		Punto s_linea{}; // when this frame had to begin, by the pace of the ones before: one frame that takes long doesn't move it much
		Mando s_mio; // the last one that Cuadro was given
		uint8_t s_ventana = 0;
		uint32_t s_largas[3] = {}; // 641: the frames of the last three long waits (Larga)
		uint32_t s_sin_medir = 0; // until this frame, what comes late does because a console stopped (a load, the menu), and not for the network
		double s_espero = 0; // ms that the last frames waited for the others' controllers, each of them
		struct Pedido // Ajusta's: the delay that one window needed, for its worst and for the next to it. It's the same whatever the delay was.
		{
			uint32_t cuadro;
			float pide[2];
		};
		Pedido s_pedidos[kPedidos] = {};
		uint32_t s_cuantos_pedidos = 0;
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
			if (g_red_mala.torcidos && n) // tests
			{
				static std::minstd_rand azar(77);
				if (static_cast<int>(azar() % 1000) < g_red_mala.torcidos)
					for (unsigned k = 1 + azar() % 4; k > 0; k--)
						d[sizeof(c) + azar() % n] = static_cast<uint8_t>(azar() % 3 ? azar() >> 7 : 0xFF);
			}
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
			return static_cast<uint8_t>(kEsta | (s_tengo || s_anfitrion ? kTiene : 0) | (s_abri ? kAbrio : 0) | (s_en_menu ? kMenu : 0) |
				(g_volver && s_acepto_punto ? kSabe : 0));
		}

		// 675 in the app, the host's: whoever falls can come back. Only in a room with a code: what they get is a saved state, and its people are who the
		// player gave the code to. All of them have to know how: everybody stops at the same point.
		bool Vuelven()
		{
			if (!s_anfitrion || !g_volver || !s_ganchos.piezas_vuelta || s_abierta || s_estuvo_abierta || (s_estado != Estado::Empezando && s_estado != Estado::Jugando))
				return false;
			for (int i = 1; i < kLugares; i++)
				if (s_lugar[i].esta && s_lugar[i].id && !s_lugar[i].sabe)
					return false;
			return true;
		}
		bool Parados() { return s_parada != s_sigue; } // the host's

		int Tiene(int lugar) // of the card, out of 100
		{
			const Lugar& l = s_lugar[lugar];
			return lugar == 0 ? 100 : s_anfitrion ? (l.emisor ? l.emisor->Porciento() : 0) : lugar == s_yo ? (s_receptor ? s_receptor->Porciento() : 0) : l.reparto;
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
			h.parada = s_parado_en;
			h.suma = s_mi_suma;
			h.tomado = s_tomado;
			Manda(a, HOLA, s_id, &h, sizeof(h));
		}

		// 644 in the app. Which kind of address: one of a house is no good to another house, and nobody has to call where a stranger says.
		int Clase(const sockaddr_in& a)
		{
			uint8_t ip[4];
			std::memcpy(ip, &a.sin_addr, 4);
			if (ip[0] == 0 || ip[0] >= 224)
				return -1;
			return ip[0] == 127 ? 0 :
			       ip[0] == 10 || (ip[0] == 192 && ip[1] == 168) || (ip[0] == 172 && (ip[1] & 0xF0) == 16) || (ip[0] == 169 && ip[1] == 254) ? 1 : 2;
		}

		void MandaSala(int lugar)
		{
			Lugar& l = s_lugar[lugar];
			CuerpoSala c = {};
			c.protocolo = kProtocolo;
			c.compilacion = s_compilacion;
			c.lugar = static_cast<uint8_t>(lugar);
			c.lugares = static_cast<uint8_t>(s_lugares);
			c.como = !l.vuelve ? kSigue : l.ido ? kDeNuevo : kOtroPunto; // 675 in the app
			c.fase = c.como == kDeNuevo && s_fase == kJuega ? static_cast<uint8_t>(kEmpieza) : s_fase;
			c.multitap = static_cast<uint8_t>(s_multitap);
			c.motivo = static_cast<uint8_t>(s_motivo);
			c.de_quien = static_cast<uint8_t>(s_de_quien);
			c.en_partida = s_en_partida;
			c.abierta = static_cast<uint8_t>((s_abierta ? kEsAbierta : 0) | (s_estuvo_abierta ? kEstuvoAbierta : 0) | (s_reabre ? kReabre : 0) |
				(s_con_punto ? kPunto : 0) | (Vuelven() ? kVuelven : 0));
			c.ecos = DeVuelta(l);
			c.juego = s_juego;
			for (int i = 0; i < kLugares; i++)
			{
				const Lugar& p = s_lugar[i];
				if (p.esta && p.ido && s_fase >= kEmpieza) // 675 in the app: who it is that left, and whether it's coming back
				{
					c.persona[i].bits = p.vuelve ? kSabe : 0;
					std::memcpy(c.persona[i].nombre, p.nombre, 20);
					c.persona[i].reparto = static_cast<uint8_t>(Tiene(i));
				}
				if (!p.esta || p.ido)
					continue;
				c.persona[i].bits = i == 0 ? static_cast<uint8_t>(MisBits() & ~kSabe) :
				                             static_cast<uint8_t>(kEsta | (p.tiene_juego ? kTiene : 0) | (p.abrio ? kAbrio : 0) | (p.en_menu ? kMenu : 0));
				c.persona[i].ping = static_cast<int16_t>(std::clamp(p.ping, -1, 9999));
				std::memcpy(c.persona[i].nombre, p.nombre, 20);
				c.persona[i].reparto = static_cast<uint8_t>(Tiene(i));
				if (g_vecinos && !s_abierta && !s_estuvo_abierta && s_fase >= kEmpieza && i != 0 && i != lugar && Clase(p.dir) == Clase(l.dir))
				{
					std::memcpy(c.vecino[i].ip, &p.dir.sin_addr, 4);
					c.vecino[i].puerto = ntohs(p.dir.sin_port);
				}
			}
			c.reparto = s_fase == kReparte || (l.vuelve && s_paquete && Parados()) ? s_reparto : 0;
			c.con_tarjeta = s_con_tarjeta;
			c.fecha = s_fecha;
			c.parada = s_parada;
			c.sigue = s_sigue;
			c.suma = s_suma_sigue;
			c.desde = l.desde;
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

		// 641 in the app
		double Desde(Punto p) { return std::chrono::duration<double, std::milli>(Reloj::now() - p).count(); }
		double MiDemora() { return g_retraso_fino ? s_demora : s_retraso * s_periodo; }

		// cuantos of a place's controllers, and how many times each one is repeated.
		size_t PonMandos(uint8_t* d, size_t n, int de, uint32_t desde, uint32_t cuantos)
		{
			std::memcpy(d + n, &desde, 4);
			d[n + 4] = static_cast<uint8_t>(cuantos);
			uint8_t& tramos = d[n + 5];
			tramos = 0;
			n += 6;
			for (uint32_t k = 0; k < cuantos;)
			{
				const Mando& m = s_mandos[de][(desde + k) % kAnillo];
				uint8_t veces = 0;
				while (k < cuantos && s_mandos[de][(desde + k) % kAnillo] == m)
					k++, veces++;
				d[n] = veces;
				std::memcpy(d + n + 1, &m, 8);
				n += 9;
				tramos++;
			}
			return n;
		}

		// The next ones of a place, in order. en: where they are, and then where they end. False: cut short.
		bool SacaMandos(const uint8_t* d, size_t& en, size_t n, int de, bool vale, uint16_t demora, bool& nuevo)
		{
			if (en + 6 > n)
				return false;
			uint32_t cual;
			std::memcpy(&cual, d + en, 4);
			const uint8_t tramos = d[en + 5];
			en += 6;
			Lugar& p = s_lugar[de];
			vale = vale && p.esta && de != s_yo && cual <= p.hasta;
			const Punto ahora = Reloj::now();
			for (int t = 0; t < tramos; t++)
			{
				if (en + 9 > n)
					return false;
				Mando m;
				std::memcpy(&m, d + en + 1, 8);
				for (int v = d[en]; v > 0; v--, cual++)
					if (vale && cual == p.hasta && p.hasta < s_cuadro + kAnillo / 2)
					{
						s_mandos[de][cual % kAnillo] = m;
						s_llego[de][cual % kAnillo] = ahora;
						s_vino_con[de][cual % kAnillo] = p.demora = demora;
						p.hasta++;
						nuevo = true;
					}
				en += 9;
			}
			return true;
		}

		// 644 in the app: this guest's last controllers, to another guest. Nobody answers it: what gets lost comes by the host as always. Without a
		// word from there for a while (a router that doesn't let it in), nothing else goes.
		void MandaVecinos()
		{
			if (s_anfitrion || !g_retraso_fino)
				return;
			const Lugar& yo = s_lugar[s_yo];
			const uint32_t cuantos = std::min(yo.hasta, 8u);
			uint8_t d[sizeof(CuerpoVecino) + 6 + 8 * 9];
			const CuerpoVecino c = {static_cast<uint16_t>(std::lround(MiDemora() * 10.0)), 0};
			std::memcpy(d, &c, sizeof(c));
			size_t n = 0;
			for (Lugar& l : s_lugar)
			{
				if (!l.vecino.sin_port || !l.esta || l.ido || cuantos == 0)
					continue;
				if (l.vecino_en == Punto{})
					l.vecino_en = Reloj::now();
				if (Hace(l.vecino_en) > 15000)
					continue;
				if (n == 0)
					n = PonMandos(d, sizeof(c), s_yo, yo.hasta - cuantos, cuantos);
				Manda(l.vecino, VECINO, 0, d, n);
			}
		}

		bool ConVecinos() { return g_vecinos && !s_abierta && !s_estuvo_abierta; } // the guests of this room talk to each other

		// 644 in the app, a guest's: the last controllers of who left may have come only here, straight from them.
		bool DeQuienSeFue(int i) { return !s_anfitrion && g_vecinos && i != 0 && i != s_yo && s_lugar[i].esta && s_lugar[i].ido; }

		void MandaMandos(int lugar)
		{
			Lugar& l = s_lugar[lugar];
			uint8_t d[1300];
			CuerpoMandos c = {};
			c.cuadro = s_cuadro;
			for (int i = 0; i < kLugares; i++)
			{
				c.tengo[i] = s_lugar[i].hasta;
				c.idos |= static_cast<uint8_t>((s_lugar[i].esta && s_lugar[i].ido) << i);
				// The host says the worst of all: who plays in that place only hears the host.
				int peor = s_lugar[i].holgura_ultima;
				if (s_anfitrion)
					for (int j = 1; j < kLugares; j++)
						if (j != i && s_lugar[j].esta && !s_lugar[j].ido)
							peor = std::min(peor, s_lugar[j].dicen[i]);
				c.holgura[i] = static_cast<int8_t>(std::clamp(peor, -100, 127));
				for (int k = 0; k < 2; k++)
				{
					double pide = s_lugar[i].pide_ultima[k];
					if (s_anfitrion)
						for (int j = 1; j < kLugares; j++)
							if (j != i && s_lugar[j].esta && !s_lugar[j].ido)
								pide = std::max(pide, s_lugar[j].dicen_pide[i][k]);
					c.pide[i][k] = pide < -1e6 ? kNoSeSabe : static_cast<int16_t>(std::clamp(std::ceil(pide * 10.0), -9999.0, 9999.0));
				}
				c.demora[i] = i == s_yo ? static_cast<uint16_t>(std::lround(MiDemora() * 10.0)) : s_lugar[i].demora;
			}
			c.edad = static_cast<uint16_t>(std::clamp(Desde(g_retraso_fino ? s_linea : s_cuadro_en) * 10.0, 0.0, 65535.0));
			c.ventana = s_ventana;
			c.parada = s_parada;
			const auto& h = s_huellas[(s_cuadro / 60) % 64];
			const auto& antes = s_huellas[(s_cuadro / 60 + 63) % 64];
			c.huella_cuadro = h.cuadro >= antes.cuadro ? h.cuadro : antes.cuadro;
			c.huella = h.cuadro >= antes.cuadro ? h.suma : antes.suma;
			size_t n = sizeof(c);
			for (int i = 0; i < kLugares; i++)
			{
				const Lugar& p = s_lugar[i];
				if (!p.esta || i == lugar || (!s_anfitrion && i != s_yo && !DeQuienSeFue(i))) // 644: the last ones of who left, too
					continue;
				const uint32_t desde = l.tienen[i];
				if (desde >= p.hasta || p.hasta - desde > kAnillo) // all that is still here: a guest can send up to half of it ahead
					continue;
				const uint32_t cuantos = std::min(p.hasta - desde, kPorPaquete);
				if (n + 6 + cuantos * 9 > sizeof(d))
					continue;
				c.lugares |= static_cast<uint8_t>(1 << i);
				n = PonMandos(d, n, i, desde, cuantos);
			}
			std::memcpy(d, &c, sizeof(c));
			Manda(l.dir, MANDOS, s_anfitrion ? l.id : s_id, d, n);
			l.mandado = Reloj::now();
		}

		void MandosATodos()
		{
			if (!s_anfitrion)
			{
				MandaMandos(0);
				MandaVecinos();
			}
			else
				for (int i = 1; i < kLugares; i++)
					if (s_lugar[i].esta && !s_lugar[i].ido)
						MandaMandos(i);
		}

		// 641 in the app: this console's controllers whose time has come, read now and sent. Returns the ms to the next one. The delay was in whole
		// frames until here, of the controller that there was when a frame began: with 20 ms of network, 33 or 50 ms of delay.
		double Lee()
		{
			Lugar& yo = s_lugar[s_yo];
			const double va = Desde(s_linea);
			// No more than what is due before the next frame begins: a console that stops (a load, the menu) doesn't go on alone.
			const uint32_t tope = s_cuadro + 1 + static_cast<uint32_t>(s_demora / s_periodo);
			const auto Falta = [&] { return (static_cast<double>(yo.hasta) - static_cast<double>(s_cuadro)) * s_periodo - s_demora - va; };
			if (yo.hasta > s_cuadro && (yo.hasta > tope || Falta() > 0.05))
				return yo.hasta > tope ? 1e9 : Falta();
			Mando mando = s_mio;
			if (!g_guion && g_leer && !g_leer(mando))
				mando = s_mio;
			while (yo.hasta <= s_cuadro || (yo.hasta <= tope && Falta() <= 0.05))
			{
				s_mandos[s_yo][yo.hasta % kAnillo] = g_guion ? g_guion(yo.hasta) : mando;
				yo.hasta++;
			}
			for (Lugar& l : s_lugar)
				l.copias = 0;
			MandosATodos();
			return yo.hasta > tope ? 1e9 : Falta();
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
			if (s_fase < kEmpieza)
				l = {}; // its place is free again
			else
			{
				const bool vuelven = s_estado == Estado::Jugando && Vuelven();
				l.ido = true;
				l.ido_en = Reloj::now();
				l.vuelve = false;
				l.relleno = false;
				l.emisor.reset();
				int quedan = 0;
				for (int i = 1; i < kLugares; i++)
				{
					s_lugar[i].idos &= static_cast<uint8_t>(~(1 << lugar));
					s_lugar[i].dice[lugar] = 0;
					if (!s_lugar[i].esta || s_lugar[i].ido)
						continue;
					quedan++;
					if (s_anfitrion && s_estado == Estado::Jugando)
						MandaSala(i); // they take no more of its controllers, and say how far they have them (Rellena)
				}
				if (quedan == 0 && !vuelven) // 675 in the app: otherwise the room stays, for them to come back
					Termina(Motivo::SeFueElOtro, lugar);
			}
			s_aviso.notify_all();
		}

		Motivo NoCuadra(const Acuerdo& a, const Acuerdo& mio, bool antes) // antes: 675, before the point is loaded: it brings the game's own and its card
		{
			return a.compilacion != mio.compilacion         ? Motivo::OtraVersion :
			       a.bios != mio.bios                       ? Motivo::OtraBios :
			       a.disco != mio.disco                     ? Motivo::OtroDisco :
			       !antes && a.tarjeta != mio.tarjeta       ? Motivo::OtraTarjeta :
			       a.idioma != mio.idioma                   ? Motivo::OtroIdioma :
			       !antes && a.procesador != mio.procesador ? Motivo::OtrosAjustes :
			       a.traductor != mio.traductor             ? Motivo::OtraMemoria :
			                                                  Motivo::Ninguno;
		}

		// 675 in the app: the place for somebody that this room doesn't know, with the match begun: of who has the same name and is out, or has been
		// out for a while. -1: none.
		int Hueco(const char* nombre)
		{
			for (const bool suyo : {true, false})
				for (int i = 1; i < kLugares && Vuelven(); i++)
				{
					const Lugar& l = s_lugar[i];
					if (!l.esta || l.vuelve)
						continue;
					if (suyo ? l.nombre[0] && std::strncmp(l.nombre, nombre, 19) == 0 && (l.ido || Hace(l.visto) > 3000) : l.ido && Hace(l.ido_en) > kHueco)
						return i;
				}
			return -1;
		}

		void ComparaHuella(int lugar)
		{
			const Lugar& l = s_lugar[lugar];
			const auto& mia = s_huellas[(l.huella_cuadro / 60) % 64];
			if (s_separadas || l.huella_cuadro == 0 || mia.cuadro != l.huella_cuadro || mia.suma == l.huella)
				return;
			if (s_anfitrion ? Vuelven() && s_juntadas < 3 : s_vuelven) // 675 in the app: a common point puts them together again, and nobody has to notice
			{
				if (s_anfitrion && !s_junta && !Parados())
				{
					s_junta = true;
					s_juntadas++;
					Registro("En linea: the games are not the same at frame %u with player %d: to a common point", l.huella_cuadro, lugar + 1);
				}
				return;
			}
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
				const int hueco = s_fase == kJuega && (h.bits & kSabe) ? Hueco(std::string(h.nombre, strnlen(h.nombre, 19)).c_str()) : -1;
				if (s_fase != kAbierta && hueco < 0)
					return Rechaza(de, id, Motivo::YaEmpezo);
				if (const Motivo motivo = NoVuelve(id, de); motivo != Motivo::Ninguno)
					return Rechaza(de, id, motivo);
				if (h.bios != s_bios)
					return Rechaza(de, id, Motivo::OtraBios);
				lugar = hueco;
				for (int i = 1; i < s_lugares && lugar < 0; i++)
					if (!s_lugar[i].esta)
						lugar = i;
				if (lugar < 0)
					return Rechaza(de, id, Motivo::SalaLlena);
				if (hueco < 0)
					s_lugar[lugar] = {};
				else
				{
					SeFue(lugar); // nothing, if it's out already
					s_lugar[lugar].su_t = 0; // another console, another clock
				}
				s_lugar[lugar].esta = true;
				s_lugar[lugar].id = id;
				s_lugar[lugar].con_juego = Reloj::now();
				Registro("En linea: player %d comes in%s", lugar + 1, hueco < 0 ? "" : " to the match, in a place that was left");
			}
			Lugar& l = s_lugar[lugar];
			if (const int32_t despues = static_cast<int32_t>(h.ecos.t - l.su_t); s_fase == kJuega && l.su_t && despues < 0 && despues > -5000)
				return; // 675 in the app: an old one, that says how this console was before
			if (!l.ido && s_fase == kJuega && l.abrio && !(h.bits & kAbrio) && h.ecos.t != l.su_t) // not one of the same ms that came the other way round; 675 in the app: its Forja closed and is back before anybody missed it
			{
				SeFue(lugar);
				if (s_estado != Estado::Jugando)
					return;
			}
			if (l.ido)
			{
				if (s_estado == Estado::Empezando && g_volver && (h.bits & kSabe))
					return; // once the match is going on
				if (!Vuelven() || !(h.bits & kSabe))
					return Rechaza(de, id, Motivo::YaEmpezo);
				if (l.no != Motivo::Ninguno && Hace(l.no_en) < 15000)
					return Rechaza(de, id, l.no);
				l.no = Motivo::Ninguno;
				if (!l.vuelve)
				{
					Registro("En linea: player %d is coming back (frame %u)", lugar + 1, s_cuadro);
					l.vuelve = true;
					l.parada = 0;
					l.ping = -1;
					l.emisor.reset();
					l.saludado = {};
				}
				if (const Motivo motivo = h.bits & kAbrio ? NoCuadra(h.acuerdo, s_acuerdo, true) : Motivo::Ninguno; motivo != Motivo::Ninguno)
				{
					l.vuelve = false;
					return Rechaza(de, id, motivo);
				}
			}
			l.sabe = h.bits & kSabe;
			l.parada = h.parada;
			l.suma = h.suma;
			l.tomado = h.tomado;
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

		void RecibeVuelta(const CuerpoSala& c);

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
			const int32_t despues = static_cast<int32_t>(c.ecos.t - s_sala_t);
			const bool vieja = s_sala_t && despues < 0 && despues > -5000; // much older: another clock, the one of the process that goes on with the room
			if (!vieja)
				s_sala_t = c.ecos.t;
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
				s_vuelvo = c.como == kDeNuevo; // 675 in the app: the match is already going on
			}
			s_lugares = std::clamp<int>(c.lugares, 2, kLugares);
			s_multitap = c.multitap & 3;
			s_en_partida = c.en_partida;
			s_abierta = c.abierta & kEsAbierta;
			s_estuvo_abierta |= (c.abierta & (kEsAbierta | kEstuvoAbierta)) != 0;
			s_reabre = c.abierta & kReabre;
			s_vuelven = (c.abierta & kVuelven) && g_volver && s_acepto_punto;
			s_juego = c.juego;
			s_juego.serie[15] = s_juego.titulo[59] = 0;
			bool alguno_menos = false;
			for (int i = 0; i < kLugares; i++)
			{
				Lugar& p = s_lugar[i];
				// From the start of the match its players are the ones who were in: the controller of who leaves stays, with nothing pressed.
				p.esta = c.fase >= kEmpieza ? (c.en_partida >> i) & 1 : (c.persona[i].bits & kEsta) != 0;
				const bool faltaba = p.ido;
				p.ido = c.fase >= kEmpieza && !(c.persona[i].bits & kEsta);
				p.vuelve = p.ido && (c.persona[i].bits & kSabe); // 675 in the app
				alguno_menos |= !faltaba && p.ido && i != s_yo;
				if (faltaba && !p.ido)
					p.vecino_oido = false, p.vecino = {}, p.vecino_en = {};
				if (i == s_yo)
				{
					p.esta = true, p.ido = false;
					p.ping = anfitrion.ping;
					continue;
				}
				p.tiene_juego = c.persona[i].bits & kTiene;
				p.abrio = c.persona[i].bits & kAbrio;
				p.en_menu = c.persona[i].bits & kMenu;
				p.reparto = std::min<int>(c.persona[i].reparto, 100);
				if (i != 0)
					p.ping = c.persona[i].ping;
				Copia(p.nombre, std::string(c.persona[i].nombre, strnlen(c.persona[i].nombre, 19)).c_str());
				if (g_vecinos && i != 0 && c.fase >= kEmpieza) // 644 in the app
				{
					const sockaddr_in a = Direccion(c.vecino[i].ip, c.vecino[i].puerto);
					if (!c.vecino[i].puerto || Clase(a) != Clase(de))
						p.vecino.sin_port = 0;
					else if (!p.vecino_oido || std::memcmp(&a.sin_addr, &p.vecino.sin_addr, 4) != 0) // its router may give this console another port
						p.vecino = a;
				}
			}
			if (c.fase < kEmpieza && s_fase < kEmpieza && !vieja) // 651 in the app: it begins to come, or the host thought better of it
			{
				s_con_tarjeta = c.con_tarjeta;
				s_con_punto = c.abierta & kPunto;
				// 672 in the app: a place of somebody's game only from a room with a code, that was never open to anybody
				const bool punto = s_con_punto && s_acepto_punto && !s_estuvo_abierta;
				if (c.fase == kReparte && s_con_punto && !punto)
					return Termina(Motivo::SinPunto);
				if (c.fase != kReparte || c.reparto == 0)
					s_receptor.reset();
				else if (!s_receptor || s_receptor->Numero() != c.reparto)
					s_receptor = std::make_unique<ForjaEnvio::Receptor>(c.reparto,
						(s_con_tarjeta ? ForjaEnvio::Bit(ForjaEnvio::Tipo::Tarjeta) : 0) | (punto ? ForjaEnvio::Bit(ForjaEnvio::Tipo::Estado) : 0));
				if (s_estado == Estado::Dentro || s_estado == Estado::Repartiendo)
					s_estado = s_receptor ? Estado::Repartiendo : Estado::Dentro;
				s_fase = c.fase;
			}
			if (!vieja && (s_vuelven || s_vuelvo))
				RecibeVuelta(c);
			if (c.fase >= kEmpieza && (s_estado == Estado::Dentro || s_estado == Estado::Repartiendo) && (!s_vuelvo || s_tengo))
				s_estado = Estado::Empezando, s_fecha = c.fecha;
			s_fase = std::max<uint8_t>(s_fase, c.fase);
			if (alguno_menos && s_estado == Estado::Jugando)
				MandaMandos(0); // 644 in the app: the host waits for how far this console has theirs
			s_aviso.notify_all();
		}

		// 675 in the app, a guest's: where the others are, and what it has to take.
		void RecibeVuelta(const CuerpoSala& c)
		{
			// Sent in the same millisecond as the one that said to go on from here, and here after it: this console is in the match already. Going back
			// for the point again would leave both waiting for frames that nobody sends any more.
			if (c.como == kDeNuevo && s_estado == Estado::Jugando && s_parado_en && s_dijo.como == kSigue && s_dijo.sigue == s_parado_en && c.sigue < s_parado_en)
				return;
			s_dijo = {c.como, c.sigue, c.suma, c.desde};
			s_con_tarjeta = s_estado == Estado::Jugando ? s_con_tarjeta : c.con_tarjeta != 0;
			if (c.fase == kJuega && s_estado == Estado::Jugando)
				s_parada = std::max(s_parada, c.parada);
			if (c.como == kDeNuevo)
			{
				if (s_estado == Estado::Jugando) // the host gave this console up while the network was down: its game is open, and it goes for the point
				{
					Registro("En linea: this console was given up at frame %u, and comes back", s_cuadro);
					s_estado = Estado::Empezando;
					s_vuelvo = s_abri = s_tengo = true;
				}
				if (!s_vuelvo)
					return;
				s_fase = kEmpieza;
			}
			if (c.como == kSigue || !c.reparto || c.reparto == s_tomado || (s_receptor && s_receptor->Numero() == c.reparto))
				return;
			if (!s_acepto_punto || s_estuvo_abierta)
				return Termina(Motivo::SinPunto);
			s_receptor = std::make_unique<ForjaEnvio::Receptor>(c.reparto,
				(s_con_tarjeta ? ForjaEnvio::Bit(ForjaEnvio::Tipo::Tarjeta) : 0) | ForjaEnvio::Bit(ForjaEnvio::Tipo::Estado));
			s_trae_parada = c.parada;
			s_parado_en = 0; // it isn't at the common point until it loads this one
		}

		uint8_t Quienes() // bit i: the place i has somebody
		{
			uint8_t quienes = 1;
			for (int i = 1; i < kLugares; i++)
				quienes |= static_cast<uint8_t>((s_lugar[i].esta && !s_lugar[i].ido) << i);
			return quienes;
		}

		// Everybody opens the game: the ones who are in now.
		void Abran()
		{
			s_en_partida = Quienes();
			if (std::popcount(s_en_partida) == 2)
				s_multitap = 0;
			s_fecha = s_con_tarjeta ? static_cast<uint32_t>(std::time(nullptr)) : 0;
			s_fase = kEmpieza;
			s_estado = Estado::Empezando;
			s_desde = Reloj::now();
			for (int i = 1; i < kLugares; i++)
				if (s_lugar[i].esta)
					MandaSala(i);
			s_aviso.notify_all();
		}

		// 651 in the app: the host's card isn't going out any more: the room as it was.
		void Detiene()
		{
			s_paquete.reset();
			s_fase = kAbierta;
			s_estado = Estado::Sala;
			for (int i = 1; i < kLugares; i++)
			{
				s_lugar[i].emisor.reset();
				if (s_lugar[i].esta)
					MandaSala(i);
			}
			s_aviso.notify_all();
		}

		// Loose: it reads the card and compresses it.
		void Carga(uint32_t ronda, uint32_t reparto, Juego juego)
		{
			if (s_ganchos.hilo)
				s_ganchos.hilo();
			std::shared_ptr<const ForjaEnvio::Paquete> paquete;
			bool tarjeta = false, punto = false;
			{
				std::vector<ForjaEnvio::Pieza> piezas;
				if (s_ganchos.piezas && s_ganchos.piezas(juego, piezas))
					paquete = ForjaEnvio::Prepara(piezas);
				for (const ForjaEnvio::Pieza& p : piezas)
					(p.tipo == ForjaEnvio::Tipo::Tarjeta ? tarjeta : punto) = true;
			}
			std::lock_guard candado(s_llave);
			if (s_ronda != ronda || s_reparto != reparto || s_estado != Estado::Repartiendo)
				return;
			if (s_con_punto && (!paquete || !punto)) // 672 in the app: from the beginning would be another match, and nobody asked for it
			{
				Registro("En linea: the place where the match was going to begin can't go to the others");
				s_fase = kNo; // they are told why
				return Termina(Motivo::SinPunto);
			}
			if (paquete && s_con_tarjeta && !tarjeta) // the place goes without the card
			{
				s_con_tarjeta = false;
				s_tarjeta_fallo = true;
				for (int i = 1; i < kLugares; i++)
					if (s_lugar[i].esta && !s_lugar[i].ido)
						MandaSala(i);
			}
			if (paquete)
			{
				Registro("En linea: %s the others, %u KB", !punto ? "the card goes to" : tarjeta ? "the card and the place of the game go to" : "the place of the game goes to",
					static_cast<unsigned>(paquete->bytes.size() >> 10));
				s_paquete = std::move(paquete);
				return;
			}
			Registro("En linea: the card can't go to the others");
			s_con_tarjeta = false;
			s_tarjeta_fallo = true;
			if (s_reanudada) // there's no room to go back to: the match goes on without it
				Abran();
			else
				Detiene();
		}

		// 675 in the app, loose: the match's common point, compressed for who comes back.
		void CargaVuelta(uint32_t ronda, uint32_t reparto, Juego juego)
		{
			if (s_ganchos.hilo)
				s_ganchos.hilo();
			std::shared_ptr<const ForjaEnvio::Paquete> paquete;
			{
				std::vector<ForjaEnvio::Pieza> piezas;
				if (s_ganchos.piezas_vuelta(juego, piezas))
					paquete = ForjaEnvio::Prepara(piezas);
			}
			std::lock_guard candado(s_llave);
			if (s_ronda != ronda || s_reparto != reparto || !Parados())
				return;
			s_cargando = false;
			Registro("En linea: the match's point is ready: %u KB, %d ms since it stopped", paquete ? static_cast<unsigned>(paquete->bytes.size() >> 10) : 0, Hace(s_para_en));
			if (paquete)
				s_paquete = std::move(paquete);
			else
				s_mi_suma = 0; // at another frame
		}

		// The host's: everybody goes on from here. Who has the same game as the host is in.
		void Reanuda()
		{
			for (int i = 1; i < kLugares; i++)
			{
				Lugar& l = s_lugar[i];
				if (l.vuelve && l.parada == s_parada && l.suma == s_mi_suma && s_mi_suma)
				{
					if (l.ido)
					{
						l.desde = l.hasta; // up to there its place has nothing pressed, and the others know it already
						for (int j = 0; j < kLugares; j++)
							l.tienen[j] = j == i ? l.hasta : s_parada + 1;
						l.Limpia(s_parada);
						l.mandado = {};
					}
					Registro("En linea: player %d is back in the match at frame %u, %d ms after it stopped", i + 1, s_parada + 1, Hace(s_para_en));
					l.ido = l.vuelve = false;
				}
				l.emisor.reset();
				l.huella_cuadro = std::max(l.huella_cuadro, s_parada);
			}
			if (s_mi_suma)
			{
				std::memset(s_huellas, 0, sizeof(s_huellas));
				s_separadas = 0;
				s_junta = false;
				s_fallos = 0;
			}
			s_sigue = s_parada;
			s_suma_sigue = s_mi_suma;
			s_paquete.reset();
			s_cargando = false;
			s_listo_en = {};
			s_otra_vez = s_parada + (s_mi_suma ? 120 : 20);
			for (int i = 1; i < kLugares; i++)
				if (s_lugar[i].esta && (!s_lugar[i].ido || s_lugar[i].vuelve))
					MandaSala(i);
			s_aviso.notify_all();
		}

		void NoEntra(int lugar, Motivo motivo) // who was coming back; or who can't go on with the others
		{
			Lugar& l = s_lugar[lugar];
			Registro("En linea: player %d can't come back (reason %d)", lugar + 1, static_cast<int>(motivo));
			Rechaza(l.dir, l.id, motivo);
			l.vuelve = false;
			l.no = motivo;
			l.no_en = Reloj::now();
			if (!l.ido)
				SeFue(lugar);
		}

		// The host's, at every turn of the network's thread: when the match stops for somebody, and when it goes on.
		void CuidaVuelta()
		{
			if (!s_anfitrion || s_estado != Estado::Jugando || (!Parados() && !Vuelven()))
				return;
			if (!Parados())
			{
				bool listo = s_junta, otro = false;
				for (int i = 1; i < kLugares; i++)
					if (const Lugar& l = s_lugar[i]; l.esta && l.vuelve)
						(l.abrio || !l.ido ? listo : otro) = true;
				if (!listo || s_cuadro_en == Punto{})
				{
					s_listo_en = {};
					return;
				}
				if (s_listo_en == Punto{})
					s_listo_en = Reloj::now();
				if (s_cuadro < s_otra_vez || (otro && Hace(s_listo_en) < kSeEsperan))
					return;
				// No controller of this console has gone out for that frame yet: with it goes that it's the last one, and nobody can play it without knowing.
				s_parada = std::max(s_lugar[0].hasta, s_cuadro + 1) + 2;
				s_parado = s_cargando = false;
				s_paquete.reset(); // the ones of the match's start
				for (Lugar& l : s_lugar)
					l.emisor.reset();
				s_para_en = Reloj::now();
				Registro("En linea: the match will stop after frame %u", s_parada);
				return;
			}
			if (!s_parado)
				return; // the game's thread is on its way
			if (!s_mi_suma)
			{
				if (++s_fallos >= 60)
					for (int i = 1; i < kLugares; i++)
						if (s_lugar[i].vuelve)
							NoEntra(i, Motivo::SinPunto);
				return Reanuda();
			}
			bool todos = true, quieren = false;
			for (int i = 1; i < kLugares; i++)
			{
				Lugar& l = s_lugar[i];
				if (!l.esta || (l.ido && (!l.vuelve || !l.abrio)))
					continue;
				if (l.parada == s_parada && l.suma == s_mi_suma)
					continue;
				if (l.parada == s_parada && !l.vuelve)
				{
					Registro("En linea: player %d isn't at the same point (%08x / %08x): it gets the host's", i + 1, l.suma, s_mi_suma);
					l.vuelve = true;
					MandaSala(i);
				}
				else if (l.parada == s_parada && s_paquete && l.tomado == s_reparto) // it loaded the host's, and it isn't the same
				{
					NoEntra(i, Motivo::SinPunto);
					if (s_estado != Estado::Jugando)
						return;
					continue;
				}
				todos = false;
				quieren |= l.vuelve;
			}
			if (quieren && !s_paquete && !s_cargando)
			{
				s_cargando = true;
				s_reparto = Azar();
				std::thread(CargaVuelta, s_ronda, s_reparto, s_juego).detach();
			}
			if (todos)
				Reanuda();
			else if (Hace(s_para_en) > kPara)
			{
				for (int i = 1; i < kLugares; i++)
					if (s_lugar[i].esta && (s_lugar[i].vuelve || (!s_lugar[i].ido && s_lugar[i].parada != s_parada)))
						NoEntra(i, Motivo::TardoMucho);
				if (s_estado == Estado::Jugando)
					Reanuda();
			}
		}

		int ReparteVuelta()
		{
			const uint64_t ahora = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Reloj::now().time_since_epoch()).count());
			if (!s_anfitrion)
			{
				if (!s_receptor || (s_estado != Estado::Jugando && s_estado != Estado::Empezando) || s_dijo.como == kSigue)
					return 5;
				if (s_receptor->Rechazado())
					Termina(Motivo::SinPunto, 0);
				else
					s_receptor->Turno(ahora, [](const uint8_t* d, size_t n) { Manda(s_lugar[0].dir, ENVIO, s_id, d, n); });
				return 2;
			}
			uint32_t vuelve = 5000;
			for (int i = 1; s_paquete && Parados() && i < kLugares; i++)
			{
				Lugar& l = s_lugar[i];
				if (!l.esta || !l.vuelve || (l.ido && !l.abrio))
					continue;
				if (!l.emisor)
				{
					l.emisor = std::make_shared<ForjaEnvio::Emisor>(s_paquete, s_reparto, l.ping);
					MandaSala(i);
				}
				vuelve = std::min(vuelve, l.emisor->Turno(ahora, [&l](const uint8_t* d, size_t n) { Manda(l.dir, ENVIO, l.id, d, n); }));
			}
			return static_cast<int>(std::max(vuelve / 1000, 1u));
		}

		int Reparte() // in how many ms to come back
		{
			if (s_estado == Estado::Jugando || s_estado == Estado::Empezando)
				return ReparteVuelta(); // 675 in the app; 5 with nothing to take
			if (s_estado != Estado::Repartiendo)
				return 20; // 656: a game may be going on meanwhile
			const uint64_t ahora = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Reloj::now().time_since_epoch()).count());
			if (!s_anfitrion)
			{
				if (!s_receptor)
					return 5;
				if (s_receptor->Rechazado())
					Termina(s_con_punto ? Motivo::SinPunto : Motivo::OtraTarjeta, 0);
				else
					s_receptor->Turno(ahora, [](const uint8_t* d, size_t n) { Manda(s_lugar[0].dir, ENVIO, s_id, d, n); });
				return 2;
			}
			uint32_t vuelve = 5000;
			int quedan = 0, enteros = 0;
			for (int i = 1; i < kLugares; i++)
			{
				Lugar& l = s_lugar[i];
				if (!l.esta)
					continue;
				quedan++;
				if (!s_paquete) // it's still being read
					continue;
				if (!l.emisor)
					l.emisor = std::make_shared<ForjaEnvio::Emisor>(s_paquete, s_reparto, l.ping);
				vuelve = std::min(vuelve, l.emisor->Turno(ahora, [&l](const uint8_t* d, size_t n) { Manda(l.dir, ENVIO, l.id, d, n); }));
				enteros += l.emisor->Entero();
			}
			if (quedan == 0)
				Detiene();
			else if (enteros == quedan)
			{
				for (int i = 1; i < kLugares; i++)
					if (const auto& e = s_lugar[i].emisor)
						Registro("En linea: player %d has the card: %d ms, %u datagrams, %u again", i + 1, Hace(s_desde), e->Enviados(), e->Repetidos());
				Abran();
			}
			return static_cast<int>(std::max(vuelve / 1000, 1u));
		}

		void RecibeEnvio(uint32_t id, const uint8_t* d, size_t n)
		{
			if (s_estado != Estado::Repartiendo && s_estado != Estado::Jugando && s_estado != Estado::Empezando) // 675: in a match too
				return;
			const uint64_t ahora = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Reloj::now().time_since_epoch()).count());
			if (!s_anfitrion)
			{
				if (id == s_id && s_receptor)
					s_receptor->Recibe(d, n, ahora);
				return;
			}
			for (int i = 1; i < kLugares; i++)
				if (s_lugar[i].esta && s_lugar[i].id == id && s_lugar[i].emisor)
					s_lugar[i].emisor->Recibe(d, n, ahora);
		}

		// 644 in the app: only from where the host said that this guest is; the port may be another one, if its router gives one to each.
		void RecibeVecino(const sockaddr_in& de, int quien, const uint8_t* d, size_t n)
		{
			if (s_anfitrion || s_estado != Estado::Jugando || quien <= 0 || quien >= kLugares || quien == s_yo || n < sizeof(CuerpoVecino))
				return;
			Lugar& l = s_lugar[quien];
			if (!l.esta || l.ido || !l.vecino.sin_port || std::memcmp(&de.sin_addr, &l.vecino.sin_addr, 4) != 0)
				return;
			if (!l.vecino_oido)
				Registro("En linea: player %d's controllers come without going through the host", quien + 1);
			l.vecino = de;
			l.vecino_oido = true;
			l.vecino_en = Reloj::now();
			CuerpoVecino c;
			std::memcpy(&c, d, sizeof(c));
			size_t en = sizeof(c);
			bool nuevo = false;
			SacaMandos(d, en, n, quien, true, c.demora, nuevo);
			if (nuevo)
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
			if (!s_anfitrion && s_vuelvo) // 675 in the app: none of them is for it yet
				return;
			if (!s_anfitrion && s_vuelven)
				s_parada = std::max(s_parada, c.parada);
			if (g_retraso_fino ? c.cuadro > l.su_cuadro || l.su_cuadro_en == Punto{} : c.cuadro >= l.su_cuadro) // 631: when it got there, not its copies
			{
				l.su_cuadro = c.cuadro;
				l.su_cuadro_en = l.visto - std::chrono::microseconds(g_retraso_fino ? c.edad * 100 : 0); // 641: when that frame began
			}
			const bool otra = c.ventana != l.su_ventana;
			l.su_ventana = c.ventana;
			for (int i = 0; i < kLugares; i++)
			{
				if (c.tengo[i] <= s_lugar[i].hasta) // it can't have what this one didn't send... of the places that go through here
					l.tienen[i] = std::max(l.tienen[i], c.tengo[i]);
				else if (!s_anfitrion && s_lugar[i].ido) // 644: the host has all that this one has of who left
					l.tienen[i] = s_lugar[i].hasta;
				if (s_anfitrion && (c.idos >> i) & 1) // and it takes no more of them but from here
				{
					l.idos |= static_cast<uint8_t>(1 << i);
					l.dice[i] = std::max<uint32_t>(l.dice[i], uint32_t(c.tengo[i]));
				}
				l.dicen[i] = c.holgura[i];
				for (int k = 0; k < 2; k++)
					l.dicen_pide[i][k] = c.pide[i][k] == kNoSeSabe ? -1e9 : c.pide[i][k] / 10.0;
			}
			if (otra && s_cuadro >= kVentana && l.dicen_pide[s_yo][0] > -1e6)
				s_pedidos[s_cuantos_pedidos++ % kPedidos] = {s_cuadro, {static_cast<float>(l.dicen_pide[s_yo][0]), static_cast<float>(l.dicen_pide[s_yo][1])}};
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
				// From a guest only its own, and the last ones of who left; from the host everybody's but this console's.
				const bool suyos = i == quien || (ConVecinos() && i != 0 && s_lugar[i].ido && !s_lugar[i].relleno);
				if (!SacaMandos(d, en, n, i, !s_anfitrion || suyos, c.demora[i], nuevo))
					return;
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

		// 680 in the app, the voice. It goes after everything else, and it has its own measure: nobody can fill the host's network with it.
		constexpr size_t kVozMax = 124;
		constexpr double kVozPorSegundo = 60, kVozBytes = 45000; // datagrams of one player; bytes of all of them that leave from here
		struct
		{
			int de = 0;
			size_t largo = 0;
			uint8_t d[kVozMax];
		} s_voz_pasa[24]; // of a guest, for the other guests
		size_t s_voz_pasan = 0;
		double s_voz_fichas[kLugares] = {}, s_voz_bytes = 0;
		Punto s_voz_en{};

		void RecibeVoz(uint32_t id, const uint8_t* d, size_t n)
		{
			if (!g_voz.llega || n < 5 || n > kVozMax || s_estado == Estado::Abriendo || s_estado == Estado::Llamando || s_estado == Estado::Cerrado || s_estado == Estado::Solo)
				return;
			int quien = d[0];
			if (s_anfitrion)
			{
				quien = -1;
				for (int i = 1; i < kLugares; i++)
					if (s_lugar[i].esta && !s_lugar[i].ido && s_lugar[i].id == id)
						quien = i;
			}
			else if (id != s_id || quien == s_yo)
				return;
			if (quien < 0 || quien >= kLugares || !s_lugar[quien].esta || s_lugar[quien].ido || s_voz_fichas[quien] < 1)
				return;
			s_voz_fichas[quien]--;
			g_voz.llega(quien, d, n);
			if (s_anfitrion && s_voz_pasan < std::size(s_voz_pasa))
			{
				auto& p = s_voz_pasa[s_voz_pasan++];
				p.de = quien;
				p.largo = n;
				std::memcpy(p.d, d, n);
				p.d[0] = static_cast<uint8_t>(quien);
			}
		}

		void CuidaVoz()
		{
			if (!g_voz.sale)
				return;
			const Punto ahora = Reloj::now();
			const double pasaron = std::clamp(std::chrono::duration<double>(ahora - s_voz_en).count(), 0.0, 1.0);
			s_voz_en = ahora;
			for (double& f : s_voz_fichas)
				f = std::min(15.0, f + pasaron * kVozPorSegundo);
			s_voz_bytes = std::min(4000.0, s_voz_bytes + pasaron * kVozBytes);
			const auto Va = [](int lugar, const uint8_t* d, size_t n) {
				if (s_voz_bytes < 0)
					return;
				s_voz_bytes -= static_cast<double>(n + sizeof(Cabeza) + 8 + 28);
				Manda(s_lugar[lugar].dir, VOZ, s_anfitrion ? s_lugar[lugar].id : s_id, d, n);
			};
			uint8_t estan = 0;
			for (int i = 0; i < kLugares; i++)
				estan |= static_cast<uint8_t>((i != s_yo && s_lugar[i].esta && !s_lugar[i].ido) << i);
			const bool dentro = s_estado == Estado::Sala || s_estado == Estado::Dentro || s_estado == Estado::Repartiendo || s_estado == Estado::Empezando || s_estado == Estado::Jugando;
			uint8_t d[kVozMax];
			while (const size_t n = g_voz.sale(s_id, dentro, s_estuvo_abierta, s_yo, estan, d, sizeof(d)))
				for (int i = 0; i < (s_anfitrion ? kLugares : 1); i++)
					if ((estan >> i) & 1)
						Va(i, d, n);
			for (size_t k = 0; k < s_voz_pasan; k++)
				for (int i = 1; i < kLugares; i++)
					if (((estan >> i) & 1) && i != s_voz_pasa[k].de)
						Va(i, s_voz_pasa[k].d, s_voz_pasa[k].largo);
			s_voz_pasan = 0;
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
			if (c.tipo == HOLA && largo >= kHolaDeAntes)
			{
				CuerpoHola h = {};
				std::memcpy(&h, cuerpo, std::min(largo, sizeof(h)));
				RecibeHola(de, c.id, h);
			}
			else if (c.tipo == SALA && largo >= kSalaDeAntes)
			{
				CuerpoSala s = {};
				std::memcpy(&s, cuerpo, std::min(largo, sizeof(s)));
				RecibeSala(de, c.id, s);
			}
			else if (c.tipo == VECINO)
				RecibeVecino(de, c.de, cuerpo, largo);
			else if (c.tipo == MANDOS)
				RecibeMandos(de, c.id, cuerpo, largo);
			else if (c.tipo == ENVIO)
				RecibeEnvio(c.id, cuerpo, largo);
			else if (c.tipo == VOZ)
				RecibeVoz(c.id, cuerpo, largo);
			else if (c.tipo == PINCHO && !s_anfitrion && s_estado == Estado::Llamando)
				s_llamo_a = de; // the room calls this console, from an address that isn't the code's: its router gives another for each one
			else if (c.tipo == PINCHO && !s_anfitrion && c.id == s_id && (s_estado == Estado::Jugando || s_estado == Estado::Empezando) &&
			         Hace(s_lugar[0].visto) > 2000)
				s_lugar[0].dir = de; // 675 in the app: the host's network came back with another address
			else if (c.tipo == ADIOS)
			{
				if (!s_anfitrion && c.id == s_id && c.de == 0)
				{
					s_despedida = s_estado != Estado::Cerrado && s_estado != Estado::Solo;
					Termina(Motivo::SeFueLaSala, 0);
				}
				else if (s_anfitrion)
					for (int i = 1; i < kLugares; i++)
						if (s_lugar[i].esta && s_lugar[i].id == c.id)
							SeFue(i);
			}
		}

		bool Ignora(int lugar) // 644 in the app: the host waits for this one to know that somebody left
		{
			for (int i = 1; i < kLugares; i++)
				if (const Lugar& l = s_lugar[i]; i != lugar && l.esta && l.ido && !l.relleno && ConVecinos() && Hace(l.ido_en) < 2000 && !((s_lugar[lugar].idos >> i) & 1))
					return true;
			return false;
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
				CuidaVuelta(); // 675 in the app
				const int silencio = s_estado != Estado::Jugando ? kSilencio : Vuelven() ? kSilencioVuelven : kSilencioJugando;
				for (int i = 1; i < kLugares; i++)
				{
					if (Lugar& l = s_lugar[i]; l.esta && l.ido && s_estado == Estado::Jugando) // 675 in the app
					{
						if (l.vuelve && Hace(l.visto) > kSilencio)
						{
							Registro("En linea: player %d was coming back, and is gone again", i + 1);
							l.vuelve = false;
							l.emisor.reset();
						}
						else if (l.vuelve && Hace(l.saludado) >= 250)
							MandaSala(i);
						else if (!l.vuelve && l.id && Hace(l.saludado) >= 2000 && Hace(l.ido_en) < kPincha && Vuelven())
						{
							l.saludado = Reloj::now();
							Manda(l.dir, PINCHO, l.id, nullptr, 0); // the way to it stays open, and it knows where the room is
						}
						continue;
					}
					if (!s_lugar[i].esta || s_lugar[i].ido)
						continue;
					if (Hace(s_lugar[i].visto) > silencio)
						SeFue(i);
					else if (s_abierta && s_fase == kAbierta && !s_lugar[i].tiene_juego && Hace(s_lugar[i].con_juego) > g_sin_juego_ms)
						Echa(i, Motivo::SinJuego); // otherwise nobody else comes in, and the match can't begin
					else if (Hace(s_lugar[i].saludado) >= (s_estado == Estado::Jugando && !Parados() ? (Ignora(i) ? 60 : 1000) : 250))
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
				const bool vuelta = s_vuelvo || (s_vuelven && s_estado == Estado::Jugando); // 675 in the app
				const bool quieta = s_vuelvo || s_dijo.como != kSigue || (s_parado_en && s_parado_en != s_dijo.sigue);
				if (Hace(s_lugar[0].visto) > (vuelta ? kSilencioAnfitrion : s_estado == Estado::Jugando ? kSilencioJugando :
													s_reabre && s_fase >= kReparte                     ? kReabrir :
																										 kSilencio))
					Termina(Motivo::SeFueLaSala, 0);
				else if (Hace(s_lugar[0].saludado) >= (quieta ? 100 : s_estado == Estado::Jugando ? 1000 : 250))
				{
					s_lugar[0].saludado = Reloj::now();
					MandaHola(s_lugar[0].dir);
				}
			}
			// Lost on the way: what the others don't say that they have, again. 631 and 641 in the app: some ms after each one, before knowing it. A
			// datagram has some hundred bytes, and one that gets lost costs those ms instead of a whole frame.
			if (s_estado == Estado::Jugando)
				for (int i = 0; i < kLugares; i++)
				{
					Lugar& l = s_lugar[i];
					if (i == s_yo || !l.esta || l.ido || (!s_anfitrion && i != 0))
						continue;
					const bool copia = g_retraso_fino && l.copias < (s_lugares > 2 ? 1 : std::size(kCopias)); // the host of four sends to three
					if (Hace(l.mandado) < (copia ? kCopias[l.copias] - (l.copias ? kCopias[l.copias - 1] : 0) : 20))
						continue;
					l.copias++;
					bool falta = Hace(l.mandado) > 250;
					for (int j = 0; j < kLugares; j++)
						falta |= j != i && s_lugar[j].esta && (s_anfitrion || j == s_yo || DeQuienSeFue(j)) && l.tienen[j] < s_lugar[j].hasta;
					if (falta)
						MandaMandos(i);
					if (copia)
						MandaVecinos();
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
				int espera = Reparte();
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
				if (g_retraso_fino && s_estado == Estado::Jugando && s_cuadro_en != Punto{}) // 641 in the app
				{
					const double falta = Lee();
					espera = std::min(espera, std::clamp(static_cast<int>(falta), 0, 3)); // 3: the copies
					if (falta < 1.0)
					{
						candado.unlock();
						usleep(static_cast<useconds_t>(std::max(falta, 0.05) * 1000.0));
						candado.lock();
						continue;
					}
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
					if (!s_cerrar && !g_red_mala.sorda)
						Recibe(de, d, static_cast<size_t>(n));
				}
				candado.lock();
				CuidaVoz(); // 680 in the app
			}
			if (g_voz.acaba)
				g_voz.acaba();
			// The goodbye, three times: nobody answers it.
			g_red_mala = {};
			for (int i = 0; i < 3 && !s_callado; i++)
			{
				if (!s_anfitrion && s_lugar[0].dir.sin_port)
					Manda(s_lugar[0].dir, ADIOS, s_id, nullptr, 0);
				for (int j = 1; s_anfitrion && j < kLugares; j++)
					if (s_lugar[j].esta && (!s_lugar[j].ido || s_lugar[j].vuelve))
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
			const uint16_t abierto = s_anfitrion && !s_callado ? s_puerto : 0;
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
				std::fill(&l.dicen_pide[0][0], &l.dicen_pide[0][0] + kLugares * 2, -1e9);
			}
			s_lugar[s_yo].esta = true;
			Copia(s_lugar[s_yo].nombre, casa.nombre.c_str());
			s_motivo = Motivo::Ninguno;
			s_de_quien = -1;
			s_en_menu = s_tengo = s_abri = s_directo = s_reabre = s_callado = s_reanudada = false;
			s_fase = kAbierta;
			s_acuerdo = {};
			s_con_tarjeta = anfitrion && s_ganchos.piezas;
			s_con_punto = false;
			s_tarjeta_fallo = false;
			s_reparto = s_sala_t = s_fecha = 0;
			s_paquete.reset();
			s_receptor.reset();
			s_parada = s_sigue = s_parado_en = s_mi_suma = s_otra_vez = s_trae_parada = s_tomado = s_cargo = s_suma_sigue = 0; // 675 in the app
			s_fallos = s_juntadas = 0;
			s_parado = s_junta = s_cargando = s_vuelven = s_vuelvo = s_punto_guardado = s_despedida = false;
			s_para_en = s_listo_en = {};
			s_dijo = {};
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
			s_cuantos_pedidos = 0;
			std::fill(std::begin(s_largas), std::end(s_largas), 0u);
			s_demora_dicha = s_espero = 0;
			s_sin_medir = 0;
			s_mio = {};
			s_cuadro_en = s_linea = {};
			std::memset(s_huellas, 0, sizeof(s_huellas));
			s_tarde.clear();
			s_desde = Reloj::now();
			s_cerrar = false;
		}

		// 631 and 641 in the app: the delay in ms that this console's controllers need, by what the others say that the last ones did. Each console
		// decides its own, and the frame of each controller is written with it: all of them play the same one in the same frame, whatever the delays
		// are, and their sum is what the network takes there and back. The 1.15 counted whole frames: it kept between one and three of them for nothing.
		void Ajusta()
		{
			double quiere = -1e9;
			for (uint32_t k = 1; k <= std::min(s_cuantos_pedidos, kPedidos); k++)
			{
				const Pedido& p = s_pedidos[(s_cuantos_pedidos - k) % kPedidos];
				if (s_cuadro - p.cuadro > kRecuerda || (p.cuadro < kArranque && s_cuadro >= kArranque))
					break;
				quiere = std::max<double>(quiere, p.pide[0]);
				if (s_cuadro - p.cuadro <= kReciente) // when it gets worse, more than what has been seen
					quiere = std::max(quiere, p.pide[1] + kJusto);
			}
			if (quiere < -1e6)
				return;
			quiere = std::clamp(quiere, kMinimo, kMaximo);
			if (quiere > s_demora)
			{
				if (s_delante > -1.0 || s_espero > 0.3) // a console that can't keep up is behind the others, and it's not the network's fault
					s_demora = quiere;
			}
			else if (s_cuadro >= kArranque * 2)
				s_demora = std::max(quiere, s_demora - 0.5 - (s_demora - quiere) * 0.1);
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

	bool Crear(const Juego& juego, int lugares, int multitap, const Casa& casa, uint32_t secreto)
	{
		Comienza(true, g_secreto_de_prueba ? g_secreto_de_prueba : secreto ? secreto : Azar(), casa);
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

	static bool Llama(const uint8_t ip[4], uint16_t puerto, uint32_t secreto, const Casa& casa, bool directo, uint32_t id = 0, bool abierto = false)
	{
		Comienza(false, secreto, casa);
		std::lock_guard candado(s_llave);
		if (id) // 675 in the app: who it was in that match
			s_id = id, s_acepto_punto = true;
		s_tengo = s_lugar[s_yo].tiene_juego = abierto;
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
		s_con_punto &= !si; // 672 in the app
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

	bool Empezar(bool reabre)
	{
		std::lock_guard candado(s_llave);
		if (!s_anfitrion || s_estado != Estado::Sala)
			return false;
		int personas = 1;
		for (int i = 1; i < kLugares; i++)
		{
			if (!s_lugar[i].esta)
				continue;
			if (!s_lugar[i].tiene_juego)
				return false;
			personas++;
		}
		if (personas < 2)
			return false;
		if ((!reabre && !s_punto_guardado) || s_abierta || s_estuvo_abierta)
			s_con_punto = false;
		if (!Reparten() && !reabre)
		{
			Abran();
			return true;
		}
		s_reparto = Reparten() ? Azar() : 0;
		s_paquete.reset();
		s_reabre = reabre;
		s_estado = Estado::Repartiendo;
		if (reabre) // 657 in the app: with a card, the next process sends it: this one's game still has it open
		{
			s_en_partida = Quienes();
			if (personas == 2)
				s_multitap = 0;
			s_estado = Estado::Empezando;
		}
		s_fase = Reparten() ? kReparte : kEmpieza;
		s_desde = Reloj::now();
		for (int i = 1; i < kLugares; i++)
		{
			s_lugar[i].emisor.reset();
			if (s_lugar[i].esta)
				MandaSala(i);
		}
		if (!reabre)
			std::thread(Carga, s_ronda, s_reparto, s_juego).detach();
		return true;
	}

	void ConTarjeta(bool si)
	{
		std::lock_guard candado(s_llave);
		if (!s_anfitrion || s_fase != kAbierta)
			return;
		s_con_tarjeta = si && s_ganchos.piezas;
		s_tarjeta_fallo = false;
	}

	void ConPunto(bool si, bool guardado)
	{
		std::lock_guard candado(s_llave);
		if (!s_anfitrion || s_fase != kAbierta)
			return;
		s_con_punto = si && s_ganchos.piezas && !s_abierta && !s_estuvo_abierta;
		s_punto_guardado = s_con_punto && guardado;
	}

	void AceptaPunto(bool si)
	{
		std::lock_guard candado(s_llave);
		s_acepto_punto = si;
	}

	void NoEmpieces()
	{
		std::lock_guard candado(s_llave);
		if (s_anfitrion && s_estado == Estado::Repartiendo)
			Detiene();
	}

	bool Reparto(ForjaEnvio::Paquete& paquete)
	{
		std::lock_guard candado(s_llave);
		paquete = {};
		if (s_estado != Estado::Empezando || !Reparten())
			return false;
		if (s_anfitrion && s_paquete)
			paquete.fichas = s_paquete->fichas;
		else if (s_receptor)
			paquete = s_receptor->Toma();
		// It takes up what the game is going to need.
		s_paquete.reset();
		s_receptor.reset();
		for (Lugar& l : s_lugar)
			l.emisor.reset();
		return !paquete.fichas.empty();
	}

	void Salir(Motivo motivo)
	{
		{
			std::lock_guard candado(s_llave);
			if (motivo == Motivo::SinPunto) // 672 in the app: the others are told why
				s_fase = kNo;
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

	bool Suspender(Pase& pase)
	{
		pase = {};
		{
			std::lock_guard candado(s_llave);
			if (!s_anfitrion || !s_reabre || s_estado != Estado::Empezando)
				return false;
			pase.secreto = s_secreto;
			pase.bios = s_bios;
			pase.puerto = s_puerto;
			pase.lugares = static_cast<uint8_t>(s_lugares);
			pase.multitap = static_cast<uint8_t>(s_multitap);
			pase.en_partida = s_fase == kReparte ? Quienes() : s_en_partida; // who left before the game opened doesn't count
			pase.con_tarjeta = s_con_tarjeta;
			pase.con_punto = s_con_punto;
			pase.estuvo_abierta = s_estuvo_abierta; // 644: the others aren't told where strangers are
			pase.reparto = s_fase == kReparte ? s_reparto : 0;
			pase.juego = s_juego;
			for (int i = 0; i < kLugares; i++)
			{
				const Lugar& l = s_lugar[i];
				std::memcpy(pase.persona[i].nombre, l.nombre, sizeof(l.nombre));
				if (i == 0 || !l.esta || l.ido)
					continue;
				pase.persona[i].id = l.id;
				std::memcpy(pase.persona[i].ip, &l.dir.sin_addr, 4);
				pase.persona[i].puerto = ntohs(l.dir.sin_port);
			}
			for (int i = 1; i < kLugares; i++) // the last word before the silence: it has to get there
				if (s_lugar[i].esta && !s_lugar[i].ido)
					for (int veces = 0; veces < 3; veces++)
						MandaSala(i);
			Registro("En linea: the room waits for Forja to open again");
			s_estado = Estado::Cerrado;
			s_callado = s_cerrar = true;
			s_ronda++;
		}
		s_aviso.notify_all();
		if (s_hilo.joinable())
			s_hilo.join();
		return true;
	}

	static bool Vale(const Pase& p) // it comes from a file
	{
		const uint8_t caben = static_cast<uint8_t>((1 << std::clamp<int>(p.lugares, 0, kLugares)) - 1);
		if (p.puerto == 0 || p.secreto == 0 || p.secreto > 0xFFFFFFF || p.lugares < 2 || p.lugares > kLugares || p.multitap > 3 || !(p.en_partida & 1) ||
			(p.en_partida & ~caben) || p.juego.serie[0] == 0 || p.con_tarjeta > 1 || p.estuvo_abierta > 1 || p.con_punto > 1 ||
			(p.con_punto && p.estuvo_abierta) || (p.con_tarjeta || p.con_punto) != (p.reparto != 0))
			return false;
		int personas = 0;
		for (int i = 1; i < kLugares; i++)
		{
			const auto& q = p.persona[i];
			if (q.id == 0)
				continue;
			if (!((p.en_partida >> i) & 1) || q.puerto == 0 || q.ip[0] == 0 || q.ip[0] >= 224)
				return false;
			for (int j = 1; j < i; j++)
				if (p.persona[j].id == q.id)
					return false;
			personas++;
		}
		return personas > 0;
	}

	bool Reanudar(const Pase& pase, const Casa& casa)
	{
		if (!Vale(pase) || casa.bios != pase.bios)
			return false;
		Comienza(true, pase.secreto, casa);
		{
			std::lock_guard candado(s_llave);
			s_directo = s_reanudada = true; // everybody is in: nobody asks for a code any more
			s_juego = pase.juego;
			s_juego.serie[sizeof(s_juego.serie) - 1] = s_juego.titulo[sizeof(s_juego.titulo) - 1] = 0;
			s_lugares = pase.lugares;
			s_multitap = pase.multitap;
			s_en_partida = pase.en_partida;
			s_estuvo_abierta = pase.estuvo_abierta;
			s_con_tarjeta = pase.con_tarjeta && s_ganchos.piezas;
			s_con_punto = pase.con_punto;
			s_reparto = pase.reparto;
			for (int i = 0; i < kLugares; i++)
			{
				Lugar& l = s_lugar[i];
				Copia(l.nombre, std::string(pase.persona[i].nombre, strnlen(pase.persona[i].nombre, 19)).c_str());
				if (i == 0 || !((pase.en_partida >> i) & 1) || (s_reparto && pase.persona[i].id == 0))
					continue;
				l.esta = l.tiene_juego = true;
				l.ido = pase.persona[i].id == 0; // the others still count that place
				l.id = pase.persona[i].id;
				l.dir = Direccion(pase.persona[i].ip, pase.persona[i].puerto);
				l.visto = l.con_juego = Reloj::now();
			}
			// The same port: it's the one that the others call, and the one that the router lets in.
			for (int i = 0; i < 20 && s_toma < 0; i++)
			{
				if (!Abre(pase.puerto))
					break;
				if (s_puerto == pase.puerto || i == 19)
					continue;
				close(s_toma);
				s_toma = -1;
				usleep(100000);
			}
			if (s_toma < 0)
			{
				s_motivo = Motivo::SinRed;
				return false;
			}
			s_desde = Reloj::now();
			s_fase = s_reparto ? kReparte : kEmpieza;
			s_estado = s_reparto ? Estado::Repartiendo : Estado::Empezando;
			for (int i = 1; i < kLugares; i++)
				if (s_lugar[i].esta && !s_lugar[i].ido)
					MandaSala(i);
			s_hilo = std::thread(Hilo);
			if (s_reparto)
				std::thread(Carga, s_ronda, s_reparto, s_juego).detach();
		}
		Registro("En linea: the room goes on in the new process (%s port)", s_puerto == pase.puerto ? "the same" : "another");
		if (s_ganchos.abrir_puerto)
			s_ganchos.abrir_puerto(s_puerto);
		return true;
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
		v.reabre = s_reabre;
		v.dificil = Dificil();
		v.solo_casa = s_solo_casa;
		v.retraso = s_retraso;
		v.retraso_ms = MiDemora();
		v.llamando_s = s_estado == Estado::Llamando || s_estado == Estado::Abriendo ? Hace(s_desde) / 1000 : 0;
		v.separadas = s_separadas;
		v.esperas = s_esperas;
		v.esperado_ms = s_esperado_ms;
		v.frenado_ms = static_cast<uint32_t>(s_frenado_us / 1000);
		v.con_tarjeta = s_con_tarjeta;
		v.con_punto = s_con_punto;
		v.tarjeta_fallo = s_tarjeta_fallo;
		v.fecha = s_fecha;
		v.vuelvo = s_vuelvo;
		v.despedida = s_despedida;
		v.vuelven = s_anfitrion ? Vuelven() : s_vuelven || s_vuelvo;
		v.parada = s_estado == Estado::Jugando && (s_anfitrion ? Parados() : s_dijo.como != kSigue || (s_parado_en && s_parado_en != s_dijo.sigue));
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
			p.reparto = Tiene(i);
			p.vuelve = l.ido && l.vuelve;
			v.personas += p.esta;
		}
		return v;
	}

	static void PrimerRetraso() // by the pings: until there's something measured. With s_llave
	{
		if (!g_retraso_fino)
			return;
		int peor = 0; // of the ones at the other side of the host, to it
		for (int i = 1; i < kLugares; i++)
			if (i != s_yo && s_lugar[i].esta && !s_lugar[i].ido)
				peor = std::max(peor, s_lugar[i].ping);
		s_demora = std::clamp((peor + (s_anfitrion ? 0 : std::max(s_lugar[0].ping, 0))) / 2.0 + 12.0, kMinimo, kMaximo);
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
		if (s_vuelvo) // 675 in the app: the match is going on, and Ahora says when this console is in it
			return true;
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
						const Motivo m = NoCuadra(l.acuerdo, mio, false);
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
		PrimerRetraso();
		Registro("En linea: the game starts, player %d, %.0f ms of delay, ping %d ms", s_yo + 1, MiDemora(), s_anfitrion ? s_lugar[1].ping : s_lugar[0].ping);
		return true;
	}

	// 641 in the app. Over this many ms, what's late is a console that stopped (a load, the menu), and it says nothing of the network. But a network
	// that gets this slow in the middle of the match makes everybody wait that much every few frames, and nobody would measure it, nor raise the delay:
	// three of them in a second, and what the ping can explain is the network's.
	static int Larga()
	{
		if (!g_retraso_fino || s_largas[0] == 0 || s_cuadro - s_largas[0] >= 60)
			return 120;
		int peor = 60;
		for (const Lugar& l : s_lugar)
			if (l.esta && !l.ido)
				peor = std::max(peor, l.ping);
		return 60 + std::min(peor, 400);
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
			if (tardo > 8 && tardo < 60 && (!g_retraso_fino || s_espero < 2.0))
				s_periodo += (tardo - s_periodo) * 0.02;
			if (tardo > Larga())
				s_sin_medir = cuadro + kVentana;
			// 641 in the app: a frame begins late, never early: the pace goes with those that are in time.
			s_linea += std::chrono::nanoseconds(static_cast<int64_t>((cuadro - s_cuadro) * s_periodo * 1e6));
			const double tarde = std::chrono::duration<double, std::milli>(ahora - s_linea).count();
			if (std::abs(tarde) > s_periodo)
				s_linea = ahora;
			else
				s_linea += std::chrono::nanoseconds(static_cast<int64_t>(tarde * (tarde < 0 ? 0.5 : 0.1) * 1e6));
		}
		else
			s_linea = ahora;
		s_cuadro_en = ahora;
		s_cuadro = cuadro;
		s_mio = mio;

		// This one's, for some frames from now: the time they take to arrive.
		Lugar& yo = s_lugar[s_yo];
		while (!g_retraso_fino && yo.hasta <= cuadro + static_cast<uint32_t>(s_retraso))
		{
			s_mandos[s_yo][yo.hasta % kAnillo] = g_guion ? g_guion(yo.hasta) : mio;
			yo.hasta++;
		}
		// 644 in the app: but first, the last ones that it pressed: a guest may have got more of them than the host, and played them already.
		const auto Cuadran = [&](int i) {
			Lugar& l = s_lugar[i];
			if (!l.relleno && ConVecinos() && Hace(l.ido_en) < 2000)
				for (int j = 1; j < kLugares; j++)
					if (const Lugar& otro = s_lugar[j]; j != i && otro.esta && !otro.ido && (!((otro.idos >> i) & 1) || otro.dice[i] > l.hasta))
						return false;
			return l.relleno = true;
		};
		const auto Rellena = [&] { // who left plays with nothing pressed, and the host says so to the rest
			for (int i = 1; s_anfitrion && i < kLugares; i++)
				if (s_lugar[i].esta && s_lugar[i].ido && Cuadran(i))
					while (s_lugar[i].hasta <= cuadro + 60) // far ahead: with nothing pressed there's no delay to notice, and it never makes a far guest wait
						s_mandos[i][s_lugar[i].hasta++ % kAnillo] = {};
		};
		Rellena();
		if (g_retraso_fino)
			Lee(); // the network's thread did it already, but for the first ones
		else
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
			// Two consoles at full speed: nobody sees it. One that can't keep up: this one goes at its pace, instead of in jerks. 643 in the app: each
			// one goes by its own TV's refreshes, up to half a frame away from the others': who has less delay is as much as the other has more.
			uint32_t us = 0;
			if (s_delante > (g_pantalla ? 0.6 : 0.35))
				us = static_cast<uint32_t>(std::min(s_delante * s_periodo * (s_delante > 1.5 ? 200.0 : 30.0), s_periodo * 600.0));
			if (g_pantalla)
				us = std::max(us, g_pantalla());
			if (us > 0 && s_ganchos.frenar)
			{
				s_frenado_us += us;
				candado.unlock(); // the network's thread goes on meanwhile
				s_ganchos.frenar(us);
				candado.lock();
				s_linea += std::chrono::microseconds(us);
			}
		}

		bool larga = false;
		const Punto listo = Reloj::now();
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
							bool otro = Vuelven(); // 675 in the app: and the room stays for them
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
				if (lleva > 120 && !l.en_menu && s_largas[2] != cuadro)
					s_largas[0] = s_largas[1], s_largas[1] = s_largas[2], s_largas[2] = cuadro;
				larga |= lleva > (g_retraso_fino ? Larga() : 400) || l.en_menu;
				holgura = -static_cast<int>(std::ceil(lleva / s_periodo));
			}
			if (!larga)
				l.Llego(holgura);
			if (!larga && !l.ido && l.hasta > cuadro && cuadro >= s_sin_medir)
			{
				const double sobra = std::chrono::duration<double, std::milli>(listo - s_llego[i][cuadro % kAnillo]).count();
				l.Pidio(s_vino_con[i][cuadro % kAnillo] / 10.0 - sobra);
				if (sobra < 0 && ++l.tardes == 2) // it's told now, and not at the end of the window
				{
					std::copy(std::begin(l.pide), std::end(l.pide), l.pide_ultima);
					l.pide[0] = l.pide[1] = -1e9;
					l.tardes = 0;
					s_ventana++;
				}
			}
		}
		if (larga) // a pause or a load: it says nothing of the network
			for (Lugar& l : s_lugar)
				l.holgura = l.holgura_2 = 127, l.pide[0] = l.pide[1] = -1e9, l.tardes = 0;
		if (s_estado != Estado::Jugando)
			return false;
		for (int i = 0; i < kLugares; i++)
			if (s_lugar[i].esta)
				de_todos[i] = s_mandos[i][cuadro % kAnillo];

		// Each half a second, how early everybody's come; and by what the others say of this one's, more or less delay for them. Each console
		// decides its own: the frame of each controller is written with it.
		if (g_retraso_fino) // 641 in the app
		{
			s_espero += (std::chrono::duration<double, std::milli>(Reloj::now() - listo).count() - s_espero) * 0.05;
			Ajusta();
			s_retraso = std::clamp(static_cast<int>(std::ceil(s_demora / s_periodo)), 1, kRetrasoMax);
			if (std::abs(s_demora - s_demora_dicha) >= 8.0)
			{
				Registro("En linea: delay %.0f -> %.0f ms at frame %u", s_demora_dicha, s_demora, cuadro);
				s_demora_dicha = s_demora;
			}
		}
		if (cuadro - s_cuadro_ventana >= kVentana)
		{
			s_cuadro_ventana = cuadro;
			s_ventana++;
			for (Lugar& l : s_lugar)
			{
				l.holgura_ultima = l.holgura_2;
				l.holgura = l.holgura_2 = 127;
				std::copy(std::begin(l.pide), std::end(l.pide), l.pide_ultima);
				l.pide[0] = l.pide[1] = -1e9;
				l.tardes = 0;
			}
			if (g_retraso_fino)
				return true;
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

	// 675 in the app, coming back: what ForjaEnLinea.h says.
	bool Para(uint32_t cuadro)
	{
		std::lock_guard candado(s_llave);
		return (s_vuelvo && s_estado == Estado::Empezando) || (s_estado == Estado::Jugando && s_parada == cuadro && s_parada && s_sigue != s_parada);
	}

	void Parado(uint32_t suma)
	{
		std::lock_guard candado(s_llave);
		if (s_estado != Estado::Jugando && s_estado != Estado::Empezando)
			return;
		s_mi_suma = suma;
		s_parado_en = s_cargo ? s_cargo : s_parada;
		s_cargo = 0;
		s_parado = true;
		if (!s_anfitrion)
			MandaHola(s_lugar[0].dir);
	}

	// A console that comes back, with the host's point loaded: its place in the match, and the frames that come.
	static bool Entra(uint32_t cuadro, uint32_t mios)
	{
		if (mios <= cuadro || mios > cuadro + 1 + kAnillo / 2)
			return false;
		s_cuadro = s_cuadro_ventana = s_cuadro_retraso = cuadro;
		s_cuadro_en = s_linea = {};
		s_cuantos_pedidos = 0;
		std::fill(std::begin(s_largas), std::end(s_largas), 0u);
		s_espero = s_delante = 0;
		for (Lugar& l : s_lugar)
		{
			l.hasta = cuadro + 1;
			l.Limpia(cuadro);
			std::fill(std::begin(l.tienen), std::end(l.tienen), cuadro + 1);
			l.tienen[s_yo] = mios;
		}
		for (Lugar& yo = s_lugar[s_yo]; yo.hasta < mios;)
			s_mandos[s_yo][yo.hasta++ % kAnillo] = {};
		s_mio = {};
		s_vuelvo = false;
		s_estado = Estado::Jugando;
		s_retraso = std::clamp(static_cast<int>(std::ceil((std::max(s_lugar[0].ping, 0) / 2.0 + 8.0) / s_periodo)) + 1, 2, 10);
		PrimerRetraso();
		Registro("En linea: back in the match at frame %u, player %d, %.0f ms of delay", cuadro + 1, s_yo + 1, MiDemora());
		return true;
	}

	Paso Ahora(uint32_t& desde, ForjaEnvio::Paquete& paquete)
	{
		std::lock_guard candado(s_llave);
		paquete = {};
		if (s_estado != Estado::Jugando && s_estado != Estado::Empezando)
			return Paso::Fin;
		if (s_anfitrion)
		{
			desde = s_cuadro + 1;
			return Parados() ? Paso::Espera : Paso::Sigue;
		}
		if (s_receptor && s_receptor->Entero() && s_receptor->Numero() != s_tomado && s_dijo.como != kSigue)
		{
			s_tomado = s_receptor->Numero();
			s_cargo = s_trae_parada;
			paquete = s_receptor->Toma(); // and it stays: it goes on telling the host that it has it all
			return Paso::Trae;
		}
		if (s_dijo.como != kSigue || s_dijo.sigue != s_parado_en || !s_parado_en || (s_vuelvo && (s_fase != kJuega || s_dijo.suma != s_mi_suma)))
			return Paso::Espera;
		if (s_vuelvo && !Entra(s_parado_en, s_dijo.desde))
		{
			Termina(Motivo::SeFueLaSala, 0);
			return Paso::Fin;
		}
		desde = s_parado_en + 1;
		s_receptor.reset();
		std::memset(s_huellas, 0, sizeof(s_huellas));
		s_lugar[0].huella_cuadro = std::max(s_lugar[0].huella_cuadro, s_parado_en);
		s_separadas = 0;
		s_sin_medir = desde + kVentana;
		return Paso::Sigue;
	}

	void SigueSinEsperar()
	{
		std::lock_guard candado(s_llave);
		if (!s_anfitrion || s_estado != Estado::Jugando || !Parados() || !s_parado)
			return;
		for (int i = 1; i < kLugares; i++)
			if (s_lugar[i].esta && (s_lugar[i].vuelve || (!s_lugar[i].ido && s_lugar[i].parada != s_parada)))
				NoEntra(i, Motivo::TardoMucho);
		if (s_estado == Estado::Jugando)
			Reanuda();
	}

	bool MiBillete(Billete& b)
	{
		std::lock_guard candado(s_llave);
		b = {};
		if (s_anfitrion || s_estado != Estado::Jugando || !s_vuelven || s_estuvo_abierta || !s_lugar[0].dir.sin_port)
			return false;
		std::memcpy(b.ip, &s_lugar[0].dir.sin_addr, 4);
		b.puerto = ntohs(s_lugar[0].dir.sin_port);
		b.secreto = s_secreto;
		b.id = s_id;
		return true;
	}

	bool Volver(const Billete& b, const Casa& casa, bool abierto)
	{
		if (!b.puerto || !b.id || !b.secreto || b.secreto > 0xFFFFFFF || Clase(Direccion(b.ip, b.puerto)) < 0) // it comes from a file
			return false;
		Registro("En linea: calling the room of before");
		return Llama(b.ip, b.puerto, b.secreto, casa, false, b.id, abierto);
	}

	uint32_t MiSecreto()
	{
		std::lock_guard candado(s_llave);
		return s_anfitrion ? s_secreto : 0;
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
