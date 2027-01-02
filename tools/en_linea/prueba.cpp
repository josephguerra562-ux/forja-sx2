// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app): plays ps4/vm/ForjaEnLinea.cpp in the PC, each console a process of its own, with a network that loses, delays and
// mixes up the datagrams, consoles of different speeds, loads, pauses and people who leave. The "game" is a number that depends on every
// controller of every frame: all of them must end with the same one.
//   g++ -std=c++20 -O2 -pthread -Ips4/vm tools/en_linea/prueba.cpp ps4/vm/ForjaEnLinea.cpp ps4/vm/ForjaEnvio.cpp -lzstd -o /tmp/prueba && /tmp/prueba
#include "ForjaEnLinea.h"

#include <algorithm>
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

struct Consola
{
	double velocidad = 1.0; // 0.7: it only gets to 70 %
	int carga_cada = 0, carga_ms = 0; // frames; a frame that takes that long
	int se_va = 0, pausa = 0, pausa_ms = 0, se_equivoca = 0; // at that frame
	uint32_t bios = 1, bios_sala = 1; // the game's (it would be another image with the same name), and the one it says when it comes in
	uint16_t version = 569;
	int abre_ms = 50;
	int paciencia_ms = 60000; // waiting for another one: then it asks to go on without them (L3+R3)
};
struct Caso
{
	const char* nombre;
	RedMala red;
	std::vector<Consola> consolas;
	int cuadros = 1200, lugares = 0;
	const char* espera = "iguales";
};
struct Resultado
{
	bool entro = false, jugo = false;
	uint32_t cuadros = 0, suma = 0, esperas = 0, esperado_ms = 0, separadas = 0, frenado_ms = 0;
	int retraso = 0, motivo = 0, estado = 0, de_quien = -1;
	double retraso_ms = 0;
	double fps = 0, peor = 0; // peor: the longest frame, ms
	uint32_t largos = 0; // frames of more than 25 ms
};

static Reloj::time_point s_fin;
static void Frenar(uint32_t us)
{
	std::this_thread::sleep_for(std::chrono::microseconds(us));
	s_fin += std::chrono::microseconds(us);
}
static uint32_t s_paciencia = 60000;
static bool Esperando(uint32_t ms, int) { return ms < s_paciencia; }
static bool MiIp(uint8_t ip[4])
{
	const uint8_t a[4] = {127, 0, 0, 1};
	std::memcpy(ip, a, 4);
	return true;
}
// 642 in the app: the controller as it is when it goes, from the network's thread; now and then there is none, and it's Cuadro's.
static uint32_t s_vivo = 1;
static bool Leer(Mando& m)
{
	s_vivo ^= s_vivo << 13, s_vivo ^= s_vivo >> 17, s_vivo ^= s_vivo << 5;
	m.botones = static_cast<uint16_t>(s_vivo >> 9), m.ry = static_cast<uint8_t>(s_vivo >> 4);
	return s_vivo % 50 != 0;
}
static uint32_t Pantalla() // 643 in the app
{
	static uint32_t cuadro = 0;
	return ++cuadro % 400 < 40 ? 400 : 0;
}
static int s_quien = 0;
static bool s_habla = false;
static void Registro(const char* linea)
{
	if (s_habla)
		std::printf("    [%d] %s\n", s_quien + 1, linea);
}

static Resultado Juega(const Caso& caso, int yo, int codigo_r, int codigo_w)
{
	const Consola& c = caso.consolas[static_cast<size_t>(yo)];
	Resultado r;
	s_quien = yo;
	s_paciencia = static_cast<uint32_t>(c.paciencia_ms);
	Ganchos g;
	g.mi_ip = MiIp;
	g.frenar = Frenar;
	g.esperando = Esperando;
	g.registro = Registro;
	Preparar(g);
	s_vivo = 99991u * static_cast<uint32_t>(yo + 1);
	g_leer = Leer;
	g_pantalla = Pantalla;
	g_red_mala = caso.red;
	Juego juego;
	std::strcpy(juego.serie, "SLES-51511");
	std::strcpy(juego.titulo, "Prueba");
	const int todos = static_cast<int>(caso.consolas.size());
	Casa casa;
	casa.compilacion = c.version;
	casa.bios = c.bios_sala;
	casa.nombre = yo == 0 ? "Uno" : "Otro";
	if (yo == 0)
	{
		Crear(juego, caso.lugares ? caso.lugares : todos, 0, casa);
		while (Ver().codigo.empty())
			usleep(1000);
		const std::string codigo = Ver().codigo;
		for (int i = 1; i < todos; i++)
			if (write(codigo_w, codigo.c_str(), 20) != 20)
				return r;
	}
	else
	{
		char codigo[21] = {};
		if (read(codigo_r, codigo, 20) != 20)
			return r;
		uint8_t ip[4];
		uint16_t puerto;
		uint32_t secreto;
		if (!LeerCodigo(codigo, ip, puerto, secreto))
			return r;
		usleep(static_cast<useconds_t>(20000 * yo));
		EntrarA(ip, puerto, secreto, casa);
		TengoElJuego(true);
	}
	const auto limite = Reloj::now() + std::chrono::seconds(8);
	while (true)
	{
		const Vista v = Ver();
		r.entro |= v.estado == Estado::Dentro || v.estado == Estado::Empezando;
		if (v.estado == Estado::Empezando)
			break;
		if (yo == 0 && v.personas == (caso.lugares ? caso.lugares : todos) && Empezar())
			break;
		if (v.estado == Estado::Cerrado || Reloj::now() > limite)
		{
			Salir();
			r.motivo = static_cast<int>(Ver().motivo);
			return r;
		}
		usleep(2000);
	}
	usleep(static_cast<useconds_t>(c.abre_ms * 1000));
	r.jugo = AlJuego({c.version, 1, c.bios, 3, 4, 5});
	uint32_t azar = 1234567u * static_cast<uint32_t>(yo + 1), estado = 1;
	const auto empezo = Reloj::now();
	s_fin = empezo;
	auto antes = empezo;
	const auto periodo = std::chrono::microseconds(16683);
	Mando mio;
	for (uint32_t f = 0; r.jugo && f < static_cast<uint32_t>(caso.cuadros); f++)
	{
		if (c.se_va && f == static_cast<uint32_t>(c.se_va))
		{
			Salir();
			break;
		}
		if (c.pausa && f == static_cast<uint32_t>(c.pausa))
		{
			EnMenu(true);
			usleep(static_cast<useconds_t>(c.pausa_ms * 1000));
			EnMenu(false);
		}
		azar ^= azar << 13, azar ^= azar >> 17, azar ^= azar << 5;
		if (azar % 7 == 0)
			mio.botones = static_cast<uint16_t>(azar >> 8), mio.lx = static_cast<uint8_t>(azar >> 3);
		Mando de_todos[kLugares];
		const bool sigue = Cuadro(f, mio, de_todos);
		if (!sigue && caso.consolas.size() > 0 && r.cuadros == 0)
			r.cuadros = f;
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
		if (c.se_equivoca && f == static_cast<uint32_t>(c.se_equivoca))
			estado ^= 1;
		if (f % 60 == 0)
			Huella(f, estado);
		// The work of a frame, and the limiter
		std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int>(16683 / c.velocidad * 0.75) + static_cast<int>(azar % 3000)));
		if (c.velocidad < 1)
			std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int>(16683 / c.velocidad * 0.25) - 1500));
		if (c.carga_cada && f % static_cast<uint32_t>(c.carga_cada) == static_cast<uint32_t>(c.carga_cada - 1))
			usleep(static_cast<useconds_t>(c.carga_ms * 1000));
		s_fin += periodo;
		auto ahora = Reloj::now();
		if (ahora < s_fin)
			std::this_thread::sleep_until(s_fin);
		else if (ahora - s_fin > periodo)
			s_fin = ahora;
		ahora = Reloj::now();
		const double tardo = std::chrono::duration<double, std::milli>(ahora - antes).count();
		antes = ahora;
		if (f > 120)
		{
			r.peor = std::max(r.peor, tardo);
			r.largos += tardo > 25;
		}
	}
	const Vista v = Ver();
	const double s = std::chrono::duration<double>(Reloj::now() - empezo).count();
	if (r.cuadros == 0)
		r.cuadros = v.estado == Estado::Jugando ? static_cast<uint32_t>(caso.cuadros) : static_cast<uint32_t>(c.se_va);
	r.fps = r.cuadros / s;
	r.suma = estado;
	r.esperas = v.esperas;
	r.esperado_ms = v.esperado_ms;
	r.separadas = v.separadas;
	r.frenado_ms = v.frenado_ms;
	r.retraso = v.retraso;
	r.retraso_ms = v.retraso_ms;
	r.motivo = static_cast<int>(v.motivo);
	r.estado = static_cast<int>(v.estado);
	r.de_quien = v.de_quien;
	if (v.estado == Estado::Jugando)
		usleep(400000); // the last ones, for those behind
	Salir();
	return r;
}

static std::vector<Resultado> Corre(const Caso& caso)
{
	int codigo[2], salida[2];
	if (pipe(codigo) || pipe(salida))
		std::exit(2);
	const int n = static_cast<int>(caso.consolas.size());
	for (int i = 0; i < n; i++)
		if (fork() == 0)
		{
			const Resultado r = Juega(caso, i, codigo[0], codigo[1]);
			std::fflush(stdout);
			struct
			{
				int i;
				Resultado r;
			} s = {i, r};
			_exit(write(salida[1], &s, sizeof(s)) == static_cast<ssize_t>(sizeof(s)) ? 0 : 1);
		}
	std::vector<Resultado> todos(static_cast<size_t>(n));
	for (int i = 0; i < n; i++)
	{
		struct
		{
			int i;
			Resultado r;
		} s;
		if (read(salida[0], &s, sizeof(s)) == static_cast<ssize_t>(sizeof(s)))
			todos[static_cast<size_t>(s.i)] = s.r;
	}
	while (wait(nullptr) > 0)
		;
	close(codigo[0]), close(codigo[1]), close(salida[0]), close(salida[1]);
	return todos;
}

int main(int argc, char** argv)
{
	const char* solo = argc > 1 ? argv[1] : nullptr; // part of a case's name, or its number
	s_habla = argc > 2;
	int malos = 0;
	if (!solo) // the code: there and back, and one letter changed
	{
		int pasan = 0;
		srand(7);
		for (int i = 0; i < 20000; i++)
		{
			uint8_t ip[4] = {static_cast<uint8_t>(rand()), static_cast<uint8_t>(rand()), static_cast<uint8_t>(rand()), static_cast<uint8_t>(rand())}, ip2[4];
			const uint16_t p = static_cast<uint16_t>(rand() | 1);
			const uint32_t k = static_cast<uint32_t>(rand()) & 0xFFFFFFF;
			uint16_t p2;
			uint32_t k2;
			std::string c = HacerCodigo(ip, p, k);
			if (!LeerCodigo(c, ip2, p2, k2) || std::memcmp(ip, ip2, 4) || p != p2 || k != k2 || c.size() != 19)
				malos++, std::printf("MAL: el código %s no vuelve\n", c.c_str());
			for (char& l : c)
				l = static_cast<char>(l >= 'A' ? l + 32 : l == '-' ? ' ' : l);
			if (!LeerCodigo(c, ip2, p2, k2))
				malos++;
			const size_t donde = static_cast<size_t>(rand() % 19);
			if (c[donde] == ' ')
				continue;
			c[donde] = c[donde] == '7' ? '8' : '7';
			pasan += LeerCodigo(c, ip2, p2, k2);
		}
		std::printf("Código: 20000 idas y vueltas; con una letra mal pasan %.1f %% (lo esperado, 6 %%)\n", pasan / 200.0);
		malos += pasan > 1700;
	}
	const std::vector<Caso> casos = {
		{"dos, misma casa", {0, 1, 1}, {{}, {}}},
		{"dos, buena (60 ms ida y vuelta)", {5, 30, 5}, {{}, {}}},
		{"dos, regular (120 ms, 2 % perdido)", {20, 60, 15}, {{}, {}}},
		{"dos, mala (180 ms, 8 % perdido)", {80, 90, 30}, {{}, {}}},
		{"cuatro (60 ms, 1 %)", {10, 30, 8}, {{}, {}, {}, {}}},
		{"tres en una sala de cuatro", {5, 20, 5}, {{}, {}, {}}, 900, 3},
		{"una consola al 70 %", {5, 30, 5}, {{}, {0.7}}},
		{"el anfitrion al 80 %", {5, 30, 5}, {{0.8}, {}}},
		{"cargas largas en una", {5, 30, 5}, {{}, {1.0, 200, 350}}},
		{"abre 3 s despues", {5, 30, 5}, {{}, {.abre_ms = 3000}}, 600},
		{"una pausa de 4 s", {5, 30, 5}, {{}, {.pausa = 300, .pausa_ms = 4000}}, 600},
		{"el otro se va", {5, 30, 5}, {{}, {.se_va = 300}}, 600, 0, "se fue"},
		{"se va el anfitrion", {5, 30, 5}, {{.se_va = 300}, {}}, 600, 0, "se fue"},
		{"tres, uno se va y siguen dos", {5, 30, 5}, {{}, {}, {.se_va = 300}}, 900, 0, "siguen"},
		{"tres, el anfitrion sigue sin el que abrio el menu", {5, 30, 5}, {{.paciencia_ms = 2500}, {}, {.pausa = 300, .pausa_ms = 6000}}, 900, 0, "siguen"},
		{"cuatro, el anfitrion sigue sin los dos que abrieron el menu", {5, 30, 5},
			{{.paciencia_ms = 2500}, {}, {.pausa = 300, .pausa_ms = 9000}, {.pausa = 300, .pausa_ms = 9000}}, 900, 0, "siguen"},
		{"dos, el anfitrion sigue sin el que abrio el menu", {5, 30, 5}, {{.paciencia_ms = 2500}, {.pausa = 300, .pausa_ms = 6000}}, 600, 0, "se fue"},
		{"tres, un invitado se cansa y siguen dos", {5, 30, 5}, {{}, {.paciencia_ms = 2500}, {.pausa = 300, .pausa_ms = 6000}}, 900, 0, "se cansa"},
		{"se separan", {5, 30, 5}, {{}, {.se_equivoca = 200}}, 600, 0, "separadas"},
		{"otra BIOS", {0, 5, 1}, {{}, {.bios = 2}}, 300, 0, "bios"},
		{"otra BIOS, dicha al entrar", {0, 5, 1}, {{}, {.bios_sala = 2}}, 300, 0, "bios al entrar"},
		{"otra version", {0, 5, 1}, {{}, {.version = 568}}, 300, 0, "version"},
		{"sala llena", {0, 5, 1}, {{}, {}, {}}, 300, 2, "llena"},
	};
	for (const Caso& caso : casos)
	{
		const std::string cual = std::to_string(&caso - casos.data());
		if (solo && (solo[0] >= '0' && solo[0] <= '9' ? cual != solo : !std::strstr(caso.nombre, solo)))
			continue;
		const std::vector<Resultado> r = Corre(caso);
		bool bien = true;
		const std::string e = caso.espera;
		if (e == "iguales")
			for (const Resultado& x : r)
				bien &= x.jugo && x.cuadros == static_cast<uint32_t>(caso.cuadros) && x.suma == r[0].suma && x.separadas == 0;
		else if (e == "se fue")
			for (size_t i = 0; i < r.size(); i++)
				bien &= r[i].jugo && (caso.consolas[i].se_va || (r[i].estado == static_cast<int>(Estado::Solo) && r[i].cuadros < 330));
		else if (e == "se cansa") // the host and the one who was in the menu are together again
			bien = r[0].jugo && r[1].estado == static_cast<int>(Estado::Solo) && r[0].cuadros == static_cast<uint32_t>(caso.cuadros) &&
			       r[2].cuadros == r[0].cuadros && r[0].suma == r[2].suma && !r[0].separadas;
		else if (e == "siguen")
		{
			bien = r[0].jugo && r[0].cuadros == static_cast<uint32_t>(caso.cuadros) && r[1].cuadros == r[0].cuadros && r[0].suma == r[1].suma && !r[0].separadas;
			for (size_t i = 2; i < r.size(); i++) // and the ones left out know why
				bien &= caso.consolas[i].se_va ||
				        (r[i].estado == static_cast<int>(Estado::Solo) && r[i].motivo == static_cast<int>(Motivo::YaEmpezo));
		}
		else if (e == "separadas")
			for (const Resultado& x : r)
				bien &= x.separadas == 240 && x.motivo == static_cast<int>(Motivo::SeSepararon);
		else if (e == "bios")
			for (const Resultado& x : r)
				bien &= !x.jugo && x.motivo == static_cast<int>(Motivo::OtraBios) && x.de_quien == 1;
		else if (e == "bios al entrar")
			bien = r[1].motivo == static_cast<int>(Motivo::OtraBios) && !r[1].entro;
		else if (e == "version")
			bien = r[1].motivo == static_cast<int>(Motivo::OtraVersion) && !r[1].entro;
		else if (e == "llena")
			bien = r[0].jugo && r[1].jugo + r[2].jugo == 1 && (r[1].motivo == static_cast<int>(Motivo::SalaLlena) || r[2].motivo == static_cast<int>(Motivo::SalaLlena) || r[1].motivo == static_cast<int>(Motivo::YaEmpezo) || r[2].motivo == static_cast<int>(Motivo::YaEmpezo));
		malos += !bien;
		std::printf("%s  %s\n", bien ? "BIEN" : "MAL ", caso.nombre);
		for (size_t i = 0; i < r.size(); i++)
			std::printf("        %zu: %u cuadros, suma %08x, %.1f FPS, retraso %d (%.0f ms), espero %u veces (%u ms), freno %u ms, largos %u (peor %.0f ms), motivo %d\n", i + 1,
				r[i].cuadros, r[i].suma, r[i].fps, r[i].retraso, r[i].retraso_ms, r[i].esperas, r[i].esperado_ms, r[i].frenado_ms, r[i].largos, r[i].peor, r[i].motivo);
		std::fflush(stdout);
	}
	std::printf(malos ? "%d MAL\n" : "TODO BIEN\n", malos);
	return malos != 0;
}
