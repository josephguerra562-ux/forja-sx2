// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (651 in the app): the host's memory card going to the others before the match (ps4/vm/ForjaEnLinea.cpp with ForjaEnvio.cpp), each console a
// process of its own: it gets there whole, the host thinks better of it, somebody leaves halfway, the card can't be read, or it isn't the same one.
//   g++ -std=c++20 -O2 -pthread -Ips4/vm tools/en_linea/reparto.cpp ps4/vm/ForjaEnLinea.cpp ps4/vm/ForjaEnvio.cpp -lzstd -o reparto && ./reparto
#include "ForjaEnLinea.h"
#include "ForjaEnvio.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace ForjaEnLinea;
using Reloj = std::chrono::steady_clock;

struct Caso
{
	const char* nombre;
	int consolas = 2;
	double megas = 1; // that don't compress
	RedMala red;
	int cancela_ms = 0; // the host, and it begins again
	int se_va = 0, se_va_ms = 0; // that player
	bool falla = false; // the card can't be read
	bool sin = false; // the host wants none
	int otra = 0; // that player's copy isn't the same one
	const char* espera = "juegan"; // or "solo": the host is left in the room; "distinta"
};
static const Caso* s_caso;
static int s_yo = 0;
static bool s_habla = false;

static std::vector<uint8_t> Tarjeta(double megas)
{
	std::vector<uint8_t> v(8650752, 0xFF);
	uint32_t azar = 88172645;
	for (size_t i = 0; i < static_cast<size_t>(megas * 1048576) && i < v.size(); i++)
		v[i] = static_cast<uint8_t>((azar ^= azar << 13, azar ^= azar >> 17, azar ^= azar << 5) >> 9);
	return v;
}
static bool Piezas(const Juego& juego, std::vector<ForjaEnvio::Pieza>& piezas)
{
	usleep(30000);
	if (s_caso->falla || std::strcmp(juego.serie, "SLES-51511") != 0)
		return false;
	piezas.push_back({ForjaEnvio::Tipo::Tarjeta, "tarjeta", Tarjeta(s_caso->megas)});
	return true;
}
static uint32_t Suma(const uint8_t* d, size_t n)
{
	uint32_t s = 2166136261u;
	for (size_t i = 0; i < n; i++)
		s = (s ^ d[i]) * 16777619u;
	return s | 1;
}

struct Resultado
{
	int estado = -1, motivo = 0;
	uint32_t tarjeta = 0, cuadros = 0, fecha = 0;
	int tardo_ms = 0;
	bool fallo = false;
	int visto = 0; // the most out of 100 that this one saw of its own
};

static Resultado Juega(const Caso& caso, int codigo_r, int codigo_w)
{
	Resultado r;
	Ganchos g;
	g.mi_ip = [](uint8_t ip[4]) { const uint8_t a[4] = {127, 0, 0, 1}; std::memcpy(ip, a, 4); return true; };
	g.registro = [](const char* linea) { if (s_habla) std::printf("    [%d] %s\n", s_yo + 1, linea); };
	g.esperando = [](uint32_t ms, int) { return ms < 20000; };
	g.piezas = Piezas;
	Preparar(g);
	g_red_mala = caso.red;
	Juego juego;
	std::strcpy(juego.serie, "SLES-51511");
	Casa casa;
	casa.compilacion = 651, casa.bios = 1, casa.nombre = "Uno";
	if (s_yo == 0)
	{
		Crear(juego, caso.consolas, 0, casa);
		if (caso.sin)
			ConTarjeta(false);
		while (Ver().codigo.empty())
			usleep(1000);
		const std::string codigo = Ver().codigo;
		for (int i = 1; i < caso.consolas; i++)
			if (write(codigo_w, codigo.c_str(), 20) != 20)
				return r;
	}
	else
	{
		char codigo[21] = {};
		uint8_t ip[4];
		uint16_t puerto;
		uint32_t secreto;
		if (read(codigo_r, codigo, 20) != 20 || !LeerCodigo(codigo, ip, puerto, secreto))
			return r;
		usleep(static_cast<useconds_t>(15000 * s_yo));
		EntrarA(ip, puerto, secreto, casa);
		TengoElJuego(true);
	}
	const auto limite = Reloj::now() + std::chrono::seconds(60);
	Reloj::time_point empezo{};
	bool cancelado = false, pedido = false;
	for (;; usleep(1000))
	{
		const Vista v = Ver();
		r.visto = std::max(r.visto, v.persona[v.yo].reparto * (v.estado == Estado::Repartiendo));
		if (v.estado == Estado::Empezando || v.estado == Estado::Cerrado || Reloj::now() > limite)
			break;
		if (v.estado == Estado::Repartiendo && empezo == Reloj::time_point{})
			empezo = Reloj::now();
		const int lleva = empezo == Reloj::time_point{} ? 0 : static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Reloj::now() - empezo).count());
		if (s_yo && s_yo + 1 == caso.se_va && lleva >= caso.se_va_ms && v.estado == Estado::Repartiendo)
		{
			Salir();
			return r;
		}
		if (s_yo == 0 && caso.cancela_ms && !cancelado && lleva >= caso.cancela_ms)
		{
			NoEmpieces();
			cancelado = true;
			if (Ver().estado != Estado::Sala)
				return r;
			usleep(150000);
			continue;
		}
		if (s_yo == 0 && v.estado == Estado::Sala)
		{
			if (pedido && caso.se_va == 2 && caso.consolas == 2) // alone again
			{
				r.estado = static_cast<int>(v.estado);
				Salir();
				return r;
			}
			r.fallo |= v.tarjeta_fallo;
			if (v.personas == caso.consolas)
				pedido |= Empezar();
		}
	}
	r.tardo_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Reloj::now() - empezo).count());
	ForjaEnvio::Paquete paquete;
	if (Reparto(paquete))
	{
		std::vector<ForjaEnvio::Pieza> piezas;
		const std::vector<uint8_t> la_suya = Tarjeta(caso.megas);
		if (s_yo == 0)
			r.tarjeta = Suma(la_suya.data(), la_suya.size());
		else if (ForjaEnvio::Abre(std::move(paquete), piezas) && piezas.size() == 1)
			r.tarjeta = Suma(piezas[0].datos.data(), piezas[0].datos.size());
	}
	r.fecha = Ver().fecha;
	Acuerdo mio = {651, 1, 1, 3, 4, 5, r.tarjeta};
	if (s_yo + 1 == caso.otra)
		mio.tarjeta ^= 2;
	usleep(20000);
	if (AlJuego(mio))
		for (uint32_t c = 0; c < 120; c++)
		{
			Mando todos[kLugares];
			if (!Cuadro(c, {}, todos))
				break;
			Huella(c, 7);
			r.cuadros++;
			usleep(16000);
		}
	r.estado = static_cast<int>(Ver().estado);
	r.motivo = static_cast<int>(Ver().motivo);
	usleep(300000);
	Salir();
	return r;
}

int main(int argc, char** argv)
{
	const char* const solo = argc > 1 ? argv[1] : "";
	s_habla = argc > 2;
	const Caso casos[] = {
		{"dos, red buena", 2, 0.3, {0, 10, 2}},
		{"dos, 40 ms y 2 % perdido", 2, 1, {20, 20, 5}},
		{"dos, 150 ms, 3 % perdido, vaiven", 2, 2, {30, 75, 20}},
		{"cuatro, 1 % perdido", 4, 1, {10, 15, 5}},
		{"tres, entera de ruido", 3, 8.25, {2, 5, 2}},
		{"el anfitrion se arrepiente y empieza otra vez", 2, 4, {10, 40, 5}, 200},
		{"se va uno de tres a medio camino", 3, 4, {10, 40, 5}, 0, 3, 150},
		{"se va el unico invitado", 2, 4, {10, 40, 5}, 0, 2, 150, false, false, 0, "solo"},
		{"la memory card no se puede leer: sin ella", 2, 1, {0, 10, 2}, 0, 0, 0, true, false, 0, "sin"},
		{"el anfitrion la quita", 2, 1, {0, 10, 2}, 0, 0, 0, false, true, 0, "sin"},
		{"la de uno no quedo igual", 2, 0.1, {0, 10, 2}, 0, 0, 0, false, false, 2, "distinta"},
	};
	int malos = 0;
	for (const Caso& caso : casos)
	{
		if (!std::strstr(caso.nombre, solo))
			continue;
		int codigo[2], salida[4][2];
		if (pipe(codigo) != 0)
			return 1;
		std::vector<pid_t> hijos;
		std::fflush(stdout);
		for (int i = 0; i < caso.consolas; i++)
		{
			if (pipe(salida[i]) != 0)
				return 1;
			const pid_t hijo = fork();
			if (hijo == 0)
			{
				s_caso = &caso;
				s_yo = i;
				const Resultado r = Juega(caso, codigo[0], codigo[1]);
				if (write(salida[i][1], &r, sizeof(r)) != sizeof(r))
					return 1;
				std::fflush(stdout);
				_exit(0);
			}
			hijos.push_back(hijo);
		}
		std::vector<Resultado> r(static_cast<size_t>(caso.consolas));
		for (int i = 0; i < caso.consolas; i++)
		{
			close(salida[i][1]);
			if (read(salida[i][0], &r[static_cast<size_t>(i)], sizeof(Resultado)) != sizeof(Resultado))
				r[static_cast<size_t>(i)].estado = -2;
			close(salida[i][0]);
		}
		for (const pid_t h : hijos)
			waitpid(h, nullptr, 0);
		close(codigo[0]), close(codigo[1]);
		const std::string espera = caso.espera;
		bool bien = true;
		const std::vector<uint8_t> buena = Tarjeta(caso.megas);
		for (int i = 0; i < caso.consolas; i++)
		{
			const Resultado& x = r[static_cast<size_t>(i)];
			if (i + 1 == caso.se_va)
				continue;
			if (espera == "solo")
				bien &= x.estado == static_cast<int>(Estado::Sala);
			else if (espera == "distinta")
				bien &= x.cuadros == 0 && x.motivo == static_cast<int>(Motivo::OtraTarjeta);
			else
				bien &= x.cuadros == 120 && x.tarjeta == (espera == "sin" ? 0 : Suma(buena.data(), buena.size())) && x.fecha == r[0].fecha && (x.fecha != 0) == (espera != "sin");
		}
		bien &= !caso.falla || r[0].fallo;
		malos += !bien;
		std::printf("%s  %-48s", bien ? "BIEN" : "MAL ", caso.nombre);
		for (const Resultado& x : r)
			std::printf("  [estado %d motivo %d, %u cuadros, %d ms, vio %d %%]", x.estado, x.motivo, x.cuadros, x.tardo_ms > 1000000 ? 0 : x.tardo_ms, x.visto);
		std::printf("\n");
	}
	std::printf(malos ? "%d MAL\n" : "TODO BIEN\n", malos);
	return malos != 0;
}
