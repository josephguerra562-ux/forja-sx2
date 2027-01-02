// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app): the other console of a match, in the PC, without a game: it keeps the pace and sends the controller that a real one
// would send with the lab's ParejoAzar. A PS4 that plays against it has to make the same game as one that plays both controllers by itself
// (herramientas del laboratorio: comparar_parejo.py).
//
//   g++ -std=c++20 -O2 -pthread -Ips4/vm tools/en_linea/otro.cpp ps4/vm/ForjaEnLinea.cpp ps4/vm/ForjaEnvio.cpp -lzstd -o otro
//   ./otro entra <ip> <secreto> <serie> <settings> <bios> <disc> <translator> <language> <build> [hz] [semilla] [desde] [segundos] [perdidos/1000] [ms] [vaiven]
//   ./otro crea  <ip de la PS4> ... (the same: it calls the PS4, that is going into this room)
// settings, BIOS, disc, translator (hexadecimal) and language: the console's log, "Parejo (568): settings ...".
#include "ForjaEnLinea.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

using namespace ForjaEnLinea;
using Reloj = std::chrono::steady_clock;

enum { BIT_SELECT = 8, BIT_START = 9, BIT_L2 = 11, BIT_R2 = 13 }; // PadDualshock2::Inputs
static Reloj::time_point s_toca;
static uint32_t s_semilla = 7, s_desde = 600, s_puesto = 1;
static const char* s_ip = "";

static uint32_t Siguiente(uint32_t& azar)
{
	azar ^= azar << 13;
	azar ^= azar >> 17;
	azar ^= azar << 5;
	return azar;
}

// ForjaParejo.cpp, DelGuion
static Mando Azar(uint32_t cuadro)
{
	static uint32_t azar = ((s_semilla + s_puesto * 7919u) * 2654435761u) | 1, hasta = 0;
	static Mando suyo;
	if (cuadro < s_desde)
		return {};
	if (cuadro >= hasta)
	{
		hasta = cuadro + 8 + Siguiente(azar) % 50;
		const uint32_t a = Siguiente(azar);
		suyo = {};
		suyo.lx = static_cast<uint8_t>(a);
		suyo.ly = static_cast<uint8_t>(a >> 8);
		suyo.botones = static_cast<uint16_t>((a >> 16) & 0xFFFF & ~((1u << BIT_START) | (1u << BIT_SELECT)));
		suyo.l2 = suyo.botones & (1u << BIT_L2) ? 255 : 0;
		suyo.r2 = suyo.botones & (1u << BIT_R2) ? 255 : 0;
	}
	return suyo;
}

int main(int argc, char** argv)
{
	if (argc < 11)
		return std::printf("faltan datos: mira el principio de otro.cpp\n"), 2;
	const bool crea = !std::strcmp(argv[1], "crea");
	s_ip = argv[2];
	const uint32_t secreto = std::strtoul(argv[3], nullptr, 10);
	Juego juego;
	std::snprintf(juego.serie, sizeof(juego.serie), "%.10s", argv[4]); // SLES-51511 or SLES-51511:<its program's CRC>, for a console that comes in
	juego.crc = std::strlen(argv[4]) > 11 ? static_cast<uint32_t>(std::strtoul(argv[4] + 11, nullptr, 16)) : 0;
	std::snprintf(juego.titulo, sizeof(juego.titulo), "%s", argv[4]);
	const auto hex = [&](int i) { return static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 16)); };
	const Acuerdo acuerdo = {static_cast<uint32_t>(std::atoi(argv[10])), hex(5), hex(6), hex(7), hex(8), static_cast<uint32_t>(std::atoi(argv[9]))};
	const auto num = [&](int i, double otro) { return argc > i ? std::atof(argv[i]) : otro; };
	const double hz = num(11, 59.94), segundos = num(14, 60);
	s_semilla = static_cast<uint32_t>(num(12, 7));
	s_desde = static_cast<uint32_t>(num(13, 600));
	s_puesto = crea ? 0 : 1;
	g_red_mala = {static_cast<int>(num(15, 0)), static_cast<int>(num(16, 0)), static_cast<int>(num(17, 0))};

	Ganchos g;
	g.registro = [](const char* l) { std::printf("%s\n", l), std::fflush(stdout); };
	g.frenar = [](uint32_t us) { s_toca += std::chrono::microseconds(us), std::this_thread::sleep_for(std::chrono::microseconds(us)); };
	g.esperando = [](uint32_t ms, int) { return ms < 60000; };
	g.mi_ip = [](uint8_t ip[4]) { return ip[0] = 127, ip[1] = 0, ip[2] = 0, ip[3] = 1, true; };
	Preparar(g);
	Casa casa;
	casa.compilacion = static_cast<uint16_t>(acuerdo.compilacion);
	casa.bios = acuerdo.bios;
	casa.nombre = "Laptop";
	unsigned a[4] = {};
	std::sscanf(s_ip, "%u.%u.%u.%u", &a[0], &a[1], &a[2], &a[3]);
	const uint8_t ip[4] = {static_cast<uint8_t>(a[0]), static_cast<uint8_t>(a[1]), static_cast<uint8_t>(a[2]), static_cast<uint8_t>(a[3])};
	g_secreto_de_prueba = secreto;
	g_guion = Azar;
	if (crea)
		Crear(juego, 2, 3, casa);
	const auto empezo = Reloj::now();
	const auto pasaron = [&] { return std::chrono::duration<double>(Reloj::now() - empezo).count(); };
	bool llamo = crea;
	double llame = -10;
	while (Ver().estado != Estado::Empezando)
	{
		const Vista v = Ver();
		if (pasaron() > 240)
			return std::printf("nadie vino\n"), 1;
		if (!crea && (!llamo || v.estado == Estado::Cerrado)) // the PS4 opens its room when its step begins
		{
			if (pasaron() - llame > 2)
				EntrarA(ip, kPuerto, secreto, casa), llamo = true, llame = pasaron();
		}
		if (crea && v.estado == Estado::Sala)
		{
			if (v.personas < 2 && pasaron() - llame > 2)
				Vuelta(HacerCodigo(ip, kPuerto, secreto)), llame = pasaron();
			if (v.personas == 2)
				Empezar();
		}
		if (v.estado == Estado::Dentro)
			TengoElJuego(true);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	s_puesto = static_cast<uint32_t>(Ver().yo);
	std::printf("empezando a los %.1f s\n", pasaron());
	if (!AlJuego(acuerdo))
	{
		std::printf("no empezo: motivo %d\n", static_cast<int>(Ver().motivo));
		Salir();
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		return 1;
	}
	s_toca = Reloj::now();
	const auto juega = Reloj::now();
	uint32_t cuadro = 0;
	Mando todos[kLugares];
	while (std::chrono::duration<double>(Reloj::now() - juega).count() < segundos)
	{
		if (!Cuadro(cuadro, {}, todos))
			break;
		cuadro++;
		s_toca += std::chrono::nanoseconds(static_cast<int64_t>(1e9 / hz));
		const auto ahora = Reloj::now();
		if (s_toca < ahora - std::chrono::milliseconds(100))
			s_toca = ahora;
		std::this_thread::sleep_until(s_toca);
	}
	const Vista v = Ver();
	const double t = std::chrono::duration<double>(Reloj::now() - juega).count();
	std::printf("FIN: %u cuadros en %.1f s (%.1f por segundo), retraso %d, esperas %u (%u ms), frenado %u ms, motivo %d, ping %d\n", cuadro, t, cuadro / t,
		v.retraso, v.esperas, v.esperado_ms, v.frenado_ms, static_cast<int>(v.motivo), v.persona[crea ? 1 : 0].ping);
	Salir();
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
}
