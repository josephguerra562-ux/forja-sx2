// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (655 and 657 in the app): the panel (L3+R3) in a match, and the room made with a game open, whose host has to open Forja again. As
// prueba.cpp: each console is a process, with a bad network; whoever opens Forja again does it for real, with execv, as sceSystemServiceLoadExec.
//   g++ -std=c++20 -O2 -pthread -Ips4/vm tools/en_linea/panel.cpp ps4/vm/ForjaEnLinea.cpp ps4/vm/ForjaEnvio.cpp ps4/vm/ForjaReabrir.cpp -lzstd -o /tmp/panel
//   /tmp/panel
//   /tmp/panel <part of a case's name> [talk]; the ones of minutes only with "largo" in the name: /tmp/panel largo
#include "ForjaEnLinea.h"
#include "ForjaEnvio.h"
#include "ForjaReabrir.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace ForjaEnLinea;
using Reloj = std::chrono::steady_clock;

struct Consola
{
	int abre = 0, cierra = 0; // the panel, by frames
	bool pausa = false; // as until the 1.15: the panel stops this console, and L3+R3 while waiting leaves the room
	int corte = 0, corte_ms = 0; // from that frame nothing of this console gets out for that long
	int se_va_ms = 0; // before the match: it closes the room at that moment
};
struct Caso
{
	const char* nombre;
	RedMala red;
	std::vector<Consola> consolas;
	int cuadros = 900;
	int reabre_ms = 0; // the host opens Forja again, and it takes that long; -1 it never comes back
	int cierra_ms = 300; // the old process' end, with the room still alive
	const char* espera = "iguales";
	// 672 in the app, "seguir donde vas": a place of the host's game goes to the others too, of that many MB
	double punto = 0;
	bool tarjeta = false; // and its card
	bool acepta = true, abierta = false, falla = false; // the guests take it; the room was open to anybody for a moment; it can't be read
};
struct Resultado
{
	int i = 0;
	bool jugo = false, puerto_igual = true, dijo_reabre = false;
	uint32_t cuadros = 0, suma = 0, esperado_ms = 0, separadas = 0;
	int motivo = 0, estado = 0, tardo_ms = 0; // until the first frame
	uint32_t punto = 0, tarjeta = 0; // the sums of what this one opens the game with
	double peor = 0; // the longest frame, ms
};

static std::vector<Caso> Casos();
static int s_yo = 0;
static bool s_habla = false, s_sale = false, s_vio_reabre = false;
static const char* s_yo_mismo = nullptr;
static Reloj::time_point s_fin;

static void Frenar(uint32_t us)
{
	std::this_thread::sleep_for(std::chrono::microseconds(us));
	s_fin += std::chrono::microseconds(us);
}
static bool Esperando(uint32_t ms, int)
{
	s_vio_reabre |= Ver().reabre;
	return !(s_sale && ms >= 1000);
}
static bool MiIp(uint8_t ip[4])
{
	static constexpr uint8_t a[4] = {127, 0, 0, 1};
	std::memcpy(ip, a, 4);
	return true;
}
static void Registro(const char* linea)
{
	if (s_habla)
		std::printf("    [%d] %s\n", s_yo + 1, linea);
	std::fflush(stdout);
}
static std::vector<uint8_t> Ruido(double megas, uint32_t azar)
{
	std::vector<uint8_t> v(static_cast<size_t>(megas * 1048576));
	for (uint8_t& b : v)
		b = static_cast<uint8_t>((azar ^= azar << 13, azar ^= azar >> 17, azar ^= azar << 5) >> 9);
	return v;
}
static uint32_t Suma(const std::vector<uint8_t>& d)
{
	uint32_t s = 2166136261u;
	for (const uint8_t b : d)
		s = (s ^ b) * 16777619u;
	return s | 1;
}
static const Caso* s_caso;
static bool Piezas(const Juego&, std::vector<ForjaEnvio::Pieza>& piezas)
{
	const Vista v = Ver();
	if (v.con_tarjeta)
		piezas.push_back({ForjaEnvio::Tipo::Tarjeta, "tarjeta", Ruido(0.2, 77)});
	if (v.con_punto && !s_caso->falla)
		piezas.push_back({ForjaEnvio::Tipo::Estado, "punto", Ruido(s_caso->punto, 99)});
	return !piezas.empty();
}
static void Recoge(Resultado& r) // with the game opening: what came, or what this one sent
{
	ForjaEnvio::Paquete paquete;
	std::vector<ForjaEnvio::Pieza> piezas;
	if (!Reparto(paquete))
		return;
	if (Ver().anfitrion)
	{
		for (const ForjaEnvio::Ficha& f : paquete.fichas)
			(f.tipo == 2 ? r.punto : r.tarjeta) = Suma(f.tipo == 2 ? Ruido(s_caso->punto, 99) : Ruido(0.2, 77));
		return;
	}
	if (ForjaEnvio::Abre(std::move(paquete), piezas))
		for (const ForjaEnvio::Pieza& p : piezas)
			(p.tipo == ForjaEnvio::Tipo::Estado ? r.punto : r.tarjeta) = Suma(p.datos);
}
static void Ganchillos(const Caso& caso)
{
	s_caso = &caso;
	Ganchos g;
	if (caso.punto > 0)
		g.piezas = Piezas;
	g.mi_ip = MiIp;
	g.frenar = Frenar;
	g.esperando = Esperando;
	g.registro = Registro;
	Preparar(g);
}
static Casa MiCasa(int yo)
{
	Casa casa;
	casa.compilacion = 655;
	casa.bios = 1;
	casa.nombre = "Consola " + std::to_string(yo + 1);
	return casa;
}

static void Juega(const Caso& caso, Resultado& r)
{
	const Consola& c = caso.consolas[static_cast<size_t>(s_yo)];
	const auto empezo_a_abrir = Reloj::now();
	usleep(50000);
	Recoge(r);
	r.jugo = AlJuego({655, 1, 1, 3, 4, 5});
	r.dijo_reabre = s_vio_reabre;
	r.tardo_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Reloj::now() - empezo_a_abrir).count());
	uint32_t azar = 1234567u * static_cast<uint32_t>(s_yo + 1), estado = 1;
	auto antes = Reloj::now();
	s_fin = antes;
	const auto periodo = std::chrono::microseconds(16683);
	const RedMala red = g_red_mala;
	Reloj::time_point vuelve{};
	Mando mio;
	uint32_t f = 0;
	for (; r.jugo && f < static_cast<uint32_t>(caso.cuadros); f++)
	{
		const int cuadro = static_cast<int>(f);
		if (c.corte && cuadro == c.corte)
			g_red_mala.perdidos = 1000, vuelve = Reloj::now() + std::chrono::milliseconds(c.corte_ms);
		std::thread corta;
		if (vuelve != Reloj::time_point{} && cuadro == c.corte) // the game stands still meanwhile: another thread brings it back
			corta = std::thread([&] { std::this_thread::sleep_until(vuelve); g_red_mala = red; });
		const bool panel = c.abre && cuadro >= c.abre && cuadro < c.cierra;
		azar ^= azar << 13, azar ^= azar >> 17, azar ^= azar << 5;
		if (panel)
			mio = {}; // the panel has the buttons
		else if (azar % 7 == 0)
			mio.botones = static_cast<uint16_t>(azar >> 8), mio.lx = static_cast<uint8_t>(azar >> 3);
		// Until the 1.15: whoever wants the panel while waiting for the other one's leaves the room.
		s_sale = c.pausa && panel;
		if (c.pausa && cuadro == c.abre)
		{
			EnMenu(true);
			std::this_thread::sleep_for(periodo * (c.cierra - c.abre));
			EnMenu(false);
		}
		Mando de_todos[kLugares];
		const bool sigue = Cuadro(f, mio, de_todos);
		if (corta.joinable())
			corta.detach();
		if (!sigue)
			break;
		for (const Mando& m : de_todos)
		{
			uint32_t a, b;
			std::memcpy(&a, &m, 4);
			std::memcpy(&b, reinterpret_cast<const char*>(&m) + 4, 4);
			estado = (estado ^ a) * 2654435761u + b;
			estado ^= estado >> 15;
		}
		if (f % 60 == 0)
			Huella(f, estado);
		std::this_thread::sleep_for(std::chrono::microseconds(9000 + static_cast<int>(azar % 3000)));
		s_fin += periodo;
		if (Reloj::now() < s_fin)
			std::this_thread::sleep_until(s_fin);
		else if (Reloj::now() - s_fin > periodo)
			s_fin = Reloj::now();
		const auto ahora = Reloj::now();
		if (f > 120)
			r.peor = std::max(r.peor, std::chrono::duration<double, std::milli>(ahora - antes).count());
		antes = ahora;
	}
	const Vista v = Ver();
	r.cuadros = f;
	r.suma = estado;
	r.esperado_ms = v.esperado_ms;
	r.separadas = v.separadas;
	r.motivo = static_cast<int>(v.motivo);
	r.estado = static_cast<int>(v.estado);
	if (v.estado == Estado::Jugando)
		usleep(400000);
	Salir();
}

static std::string Archivo(int caso) { return "/tmp/forja-panel-" + std::to_string(caso) + "-" + std::to_string(getppid()) + ".bin"; }

// The host's first process: the room, with "a game open", and the start from there.
static void Anfitrion(int cual, const Caso& caso, int codigo_w, int salida_w, Resultado& r)
{
	Juego juego;
	std::strcpy(juego.serie, "SLES-51511");
	std::strcpy(juego.titulo, "Prueba");
	const int todos = static_cast<int>(caso.consolas.size());
	Crear(juego, todos, 0, MiCasa(0));
	if (caso.punto > 0)
	{
		ConTarjeta(caso.tarjeta);
		if (caso.abierta)
			Abierta(true), Abierta(false);
		ConPunto(true);
	}
	while (Ver().codigo.empty())
		usleep(1000);
	const std::string codigo = Ver().codigo;
	for (int i = 1; i < todos; i++)
		if (write(codigo_w, codigo.c_str(), 20) != 20)
			return;
	const auto limite = Reloj::now() + std::chrono::seconds(8);
	while (!(Ver().personas == todos && Empezar(caso.reabre_ms != 0)))
	{
		if (Reloj::now() > limite)
			return Salir();
		usleep(2000);
	}
	if (!caso.reabre_ms)
		return Juega(caso, r);
	usleep(static_cast<useconds_t>(caso.cierra_ms * 1000));
	ForjaReabrir::Partida p;
	if (!Suspender(p.pase))
	{
		r.motivo = static_cast<int>(Ver().motivo);
		Salir();
		return;
	}
	p.juego = "/data/ForjaSX2/roms/prueba.iso";
	if (caso.reabre_ms < 0 || !ForjaReabrir::Guarda(Archivo(cual).c_str(), p, 655, std::time(nullptr)))
		_exit(9);
	usleep(static_cast<useconds_t>(caso.reabre_ms * 1000));
	const std::string a = std::to_string(cual), b = std::to_string(salida_w), h = s_habla ? "1" : "0";
	execl(s_yo_mismo, s_yo_mismo, "--reabre", a.c_str(), b.c_str(), h.c_str(), Archivo(cual).c_str(), nullptr);
	_exit(8);
}

static void Invitado(const Caso& caso, int codigo_r, Resultado& r)
{
	const Consola& c = caso.consolas[static_cast<size_t>(s_yo)];
	char codigo[21] = {};
	if (read(codigo_r, codigo, 20) != 20)
		return;
	uint8_t ip[4];
	uint16_t puerto;
	uint32_t secreto;
	if (!LeerCodigo(codigo, ip, puerto, secreto))
		return;
	usleep(static_cast<useconds_t>(20000 * s_yo));
	AceptaPunto(caso.acepta);
	EntrarA(ip, puerto, secreto, MiCasa(s_yo));
	TengoElJuego(true);
	const auto limite = Reloj::now() + std::chrono::seconds(caso.punto > 0 ? 60 : 12);
	while (Ver().estado != Estado::Empezando)
	{
		s_vio_reabre |= Ver().reabre;
		if (Ver().estado == Estado::Cerrado || Reloj::now() > limite)
		{
			r.motivo = static_cast<int>(Ver().motivo);
			return Salir();
		}
		usleep(2000);
	}
	if (c.se_va_ms)
	{
		usleep(static_cast<useconds_t>(c.se_va_ms * 1000));
		return Salir();
	}
	Juega(caso, r);
}

static void Dice(int salida_w, const Resultado& r)
{
	std::fflush(stdout);
	_exit(write(salida_w, &r, sizeof(r)) == static_cast<ssize_t>(sizeof(r)) ? 0 : 1);
}

int main(int argc, char** argv)
{
	s_yo_mismo = "/proc/self/exe";
	if (argc == 6 && !std::strcmp(argv[1], "--reabre")) // the host's new process
	{
		const Caso caso = Casos()[static_cast<size_t>(std::atoi(argv[2]))];
		s_habla = argv[4][0] == '1';
		Resultado r;
		Ganchillos(caso);
		g_red_mala = caso.red;
		ForjaReabrir::Partida p;
		if (ForjaReabrir::Toma(argv[5], p, 655, std::time(nullptr)) && Reanudar(p.pase, MiCasa(0)))
		{
			while (Ver().estado == Estado::Repartiendo)
				usleep(2000);
			if (Ver().estado == Estado::Empezando)
				Juega(caso, r);
			else
				r.motivo = static_cast<int>(Ver().motivo), Salir();
		}
		Dice(std::atoi(argv[3]), r);
	}
	const char* const solo = argc > 1 ? argv[1] : nullptr;
	s_habla = argc > 2;
	const std::vector<Caso> casos = Casos();
	int malos = 0;
	for (size_t cual = 0; cual < casos.size(); cual++)
	{
		const Caso& caso = casos[cual];
		if (solo ? !std::strstr(caso.nombre, solo) : std::strstr(caso.nombre, "largo") != nullptr)
			continue;
		int codigo[2], salida[2];
		if (pipe(codigo) || pipe(salida))
			return 2;
		const int n = static_cast<int>(caso.consolas.size());
		for (int i = 0; i < n; i++)
			if (fork() == 0)
			{
				s_yo = i;
				Resultado r;
				r.i = i;
				Ganchillos(caso);
				g_red_mala = caso.red;
				if (i == 0)
					Anfitrion(static_cast<int>(cual), caso, codigo[1], salida[1], r);
				else
					Invitado(caso, codigo[0], r);
				Dice(salida[1], r);
			}
		std::vector<Resultado> r(static_cast<size_t>(n));
		for (int i = 0; i < n - (caso.reabre_ms < 0); i++)
		{
			Resultado uno;
			if (read(salida[0], &uno, sizeof(uno)) == static_cast<ssize_t>(sizeof(uno)))
				r[static_cast<size_t>(uno.i)] = uno;
		}
		while (wait(nullptr) > 0)
			;
		for (const int f : {codigo[0], codigo[1], salida[0], salida[1]})
			close(f);
		bool bien = true;
		const std::string e = caso.espera;
		for (size_t i = 0; i < r.size(); i++)
		{
			if (e == "iguales")
				bien &= r[i].jugo && r[i].cuadros == static_cast<uint32_t>(caso.cuadros) && r[i].suma == r[0].suma && !r[i].separadas;
			else if (e == "solos") // the match is cut, and each one goes on alone
				bien &= r[i].jugo && r[i].cuadros < static_cast<uint32_t>(caso.cuadros);
			else if (e == "no vuelve")
				bien &= i == 0 || (!r[i].jugo && r[i].motivo == static_cast<int>(Motivo::SeFueLaSala) && r[i].tardo_ms > 100000 && r[i].tardo_ms < 130000);
			else if (e == "nadie") // the guest left while the host was opening
				bien &= !r[i].jugo && (i != 0 || r[i].motivo == static_cast<int>(Motivo::SeFueElOtro));
			else if (e == "quedan") // the last one left meanwhile: the others play
				bien &= i + 1 == r.size() ? !r[i].jugo :
				                            r[i].jugo && r[i].cuadros == static_cast<uint32_t>(caso.cuadros) && r[i].suma == r[0].suma && !r[i].separadas;
			else if (e == "sin punto") // nobody plays, and a guest knows why
				bien &= !r[i].jugo && (i == 0 || r[i].motivo == static_cast<int>(Motivo::SinPunto));
			if (caso.punto > 0 && r[i].jugo)
				bien &= r[i].punto == (caso.abierta ? 0 : Suma(Ruido(caso.punto, 99))) && r[i].tarjeta == (caso.tarjeta ? Suma(Ruido(0.2, 77)) : 0);
			if (caso.reabre_ms > 0 && i > 0 && r[i].jugo && caso.reabre_ms > 1000)
				bien &= r[i].dijo_reabre;
		}
		malos += !bien;
		std::printf("%s  %s\n", bien ? "BIEN" : "MAL ", caso.nombre);
		for (const Resultado& x : r)
			std::printf("        %d: %s, %u cuadros, suma %08x, espero %u ms en total, peor cuadro %.0f ms, hasta el primero %d ms, motivo %d\n", x.i + 1,
				x.jugo ? "jugo" : "no jugo", x.cuadros, x.suma, x.esperado_ms, x.peor, x.tardo_ms, x.motivo);
		std::fflush(stdout);
	}
	std::printf(malos ? "%d MAL\n" : "TODO BIEN\n", malos);
	return malos != 0;
}

static std::vector<Caso> Casos()
{
	const RedMala buena = {5, 30, 5}, mala = {80, 90, 30};
	return {
		// As until the 1.15: this is the failure that the players saw.
		{"antes: uno abre el panel 5 s y el otro tambien", buena, {{.abre = 300, .cierra = 600, .pausa = true}, {.abre = 400, .cierra = 500, .pausa = true}}, 900, 0, 0, "solos"},
		{"antes: los dos a la vez, 3 s", buena, {{.abre = 300, .cierra = 480, .pausa = true}, {.abre = 303, .cierra = 340, .pausa = true}}, 900, 0, 0, "solos"},
		{"panel 1 s", buena, {{.abre = 300, .cierra = 360}, {}}},
		{"panel 30 s", buena, {{}, {.abre = 200, .cierra = 2000}}, 2200},
		{"panel 5 minutos (largo)", buena, {{.abre = 200, .cierra = 18200}, {}}, 18500},
		{"los dos a la vez, 5 s", buena, {{.abre = 300, .cierra = 600}, {.abre = 300, .cierra = 600}}},
		{"cuatro, todos a la vez", buena, {{.abre = 300, .cierra = 600}, {.abre = 310, .cierra = 640}, {.abre = 300, .cierra = 500}, {.abre = 290, .cierra = 600}}},
		{"cuatro, uno 5 minutos con red mala (largo)", mala, {{}, {}, {.abre = 200, .cierra = 18200}, {}}, 18500},
		{"panel 10 s con red mala", mala, {{.abre = 300, .cierra = 900}, {.abre = 500, .cierra = 700}}, 1100},
		{"cuatro con red mala, sin panel", mala, {{}, {}, {}, {}}, 1500}, // to compare with the next one
		{"cuatro con red mala, uno con el panel", mala, {{}, {}, {.abre = 300, .cierra = 1300}, {}}, 1500},
		{"15 s sin internet en uno", buena, {{}, {.corte = 300, .corte_ms = 15000}}, 600},
		{"15 s sin internet en el anfitrion, con el panel abierto", buena, {{.abre = 250, .cierra = 500, .corte = 300, .corte_ms = 15000}, {}}, 600},
		{"40 s sin internet en uno (largo)", buena, {{}, {.corte = 300, .corte_ms = 40000}}, 600, 0, 0, "solos"},
		{"reabre en 1 s", buena, {{}, {}}, 600, 1000},
		{"reabre en 15 s", buena, {{}, {}}, 600, 15000},
		{"reabre en 60 s (largo)", buena, {{}, {}}, 600, 60000},
		{"cuatro, reabre en 8 s con red mala", mala, {{}, {}, {}, {}}, 600, 8000},
		{"no vuelve nunca (largo)", buena, {{}, {}, {}}, 600, -1, 300, "no vuelve"},
		{"el invitado se va mientras cierra", buena, {{}, {.se_va_ms = 100}}, 600, 2000, 600, "nadie"},
		{"el invitado se va mientras reabre", buena, {{}, {.se_va_ms = 1500}}, 600, 4000, 300, "nadie"},
		{"tres, uno se va mientras reabre", buena, {{}, {}, {.se_va_ms = 1500}}, 600, 4000, 300, "quedan"},
		{"tres, uno se va mientras cierra", buena, {{}, {}, {.se_va_ms = 100}}, 600, 2000, 600, "quedan"},
		// 672 in the app
		{"donde vas: con la tarjeta", buena, {{}, {}}, 300, 2000, 300, "iguales", 6, true},
		{"donde vas: cuatro, sin tarjeta", buena, {{}, {}, {}, {}}, 300, 2000, 300, "iguales", 3, false},
		{"donde vas: red mala", mala, {{}, {}}, 300, 3000, 300, "iguales", 2, true},
		{"donde vas: el invitado no lo acepta", buena, {{}, {}}, 300, 1000, 300, "sin punto", 1, true, false},
		{"donde vas: la sala estuvo abierta a todos", buena, {{}, {}}, 300, 1000, 300, "iguales", 1, true, true, true},
		{"donde vas: no se puede leer", buena, {{}, {}}, 300, 1000, 300, "sin punto", 1, true, true, false, true},
		{"donde vas: uno se va mientras reabre", buena, {{}, {}, {.se_va_ms = 1}}, 300, 2000, 300, "quedan", 1, true},
	};
}
