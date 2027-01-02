// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (675 to 679 in the app): who falls out of a match comes back to it, in the PC. As panel.cpp: each console is a process, with the same
// ForjaEnLinea.cpp and ForjaVolver.cpp as the app and a bad network; the "game" is a number that every controller changes, and its common point can't
// be made at one of each four frames, as the real one sometimes can't. Every console that gets to the end has to have the same number.
//   g++ -std=c++20 -O2 -pthread -Ips4/vm tools/en_linea/volver.cpp ps4/vm/ForjaEnLinea.cpp ps4/vm/ForjaEnvio.cpp ps4/vm/ForjaVolver.cpp -lzstd -o /tmp/volver
//   /tmp/volver                                 all the cases at once, each one with its own port
//   /tmp/volver <part of a case's name> [talk]
#include "ForjaEnLinea.h"
#include "ForjaEnvio.h"
#include "ForjaVolver.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <poll.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace ForjaEnLinea;
using Reloj = std::chrono::steady_clock;

struct Suceso
{
	enum Que
	{
		kCorte, // its network falls for that long, both ways
		kMuere, // its process dies with no goodbye, and another one comes back after that long
		kSale, // its player leaves the room and the game goes on; after that long, "Volver a la partida"
		kTuerce, // its game stops being the same: something that shouldn't happen
		kEnMedio, // its network falls for that long (or it dies, -1) with the host's point halfway, once: after the thing of before this one
	} que;
	uint32_t cuadro;
	int ms = 0;
};
struct Consola
{
	std::vector<Suceso> sucesos;
	int abre_ms = 800; // the game, each time
	int torcidos = 0; // RedMala's: what it sends, signed and changed
};
struct Caso
{
	const char* nombre;
	std::vector<Consola> consolas;
	uint32_t cuadros = 1800;
	RedMala red = {5, 15, 5};
	double megas = 3; // the point
	const char* espera = "iguales";
	bool sin = false; // without coming back: vm-linea-volver-no
	bool aparte = false; // on its own: it needs the same port twice
};
struct Resultado
{
	int i = 0;
	bool llego = false; // to the last frame, in the match
	uint32_t cuadros = 0, estado = 0, separadas = 0;
	int motivo = 0, vueltas = 0, paradas = 0, peor_ms = 0, punto_ms = 0; // the longest stop, and the last one
	int a_medias = 0; // how much of the point had arrived at the cut
};

static const Caso* s_caso;
static int s_yo = 0;
static bool s_habla = false;
static Resultado s_r;

// The "game"
static uint32_t s_estado = 1;
static std::vector<uint8_t> s_ruido;
static uint32_t Mezcla(uint32_t a, uint32_t b)
{
	a = (a ^ b) * 2654435761u;
	return a ^ (a >> 15);
}
static uint32_t Suma(const std::vector<uint8_t>& d)
{
	uint32_t s = 2166136261u;
	for (size_t i = 0; i + 4 <= d.size(); i += 4)
	{
		uint32_t v;
		std::memcpy(&v, &d[i], 4);
		s = Mezcla(s, v);
	}
	return s | 1;
}
static std::vector<uint8_t> s_punto;
static uint32_t Carga() // it isn't the same game once it's loaded, as the real one
{
	std::memcpy(&s_estado, s_punto.data(), 4);
	s_estado = Mezcla(s_estado, 0xCA76A);
	return Mezcla(Suma(s_punto), s_estado) | 1;
}
static uint32_t Hace()
{
	usleep(60000);
	s_r.paradas++;
	s_estado = Mezcla(s_estado, 0x9A2A); // making it changes something too
	if (s_estado % 4 == 0)
		return 0;
	s_punto = s_ruido;
	std::memcpy(s_punto.data(), &s_estado, 4);
	return Carga();
}
static uint32_t Trae(ForjaEnvio::Paquete&& paquete)
{
	std::vector<ForjaEnvio::Pieza> piezas;
	if (!ForjaEnvio::Abre(std::move(paquete), piezas) || piezas.size() != 2)
		return 0;
	usleep(60000);
	s_punto = piezas[0].tipo == ForjaEnvio::Tipo::Estado ? piezas[0].datos : piezas[1].datos;
	return Carga();
}
static pid_t s_padre = 0; // the case's process
static std::string Nota(int yo) { return "/tmp/forja-volver-" + std::to_string(s_padre) + "-" + std::to_string(yo); } // its ticket
static void Muere(size_t viejos);
static size_t s_viejos = 0; // how many of its things have already happened
static void Espera(const Vista& v)
{
	usleep(5000);
	const std::vector<Suceso>& sucesos = s_caso->consolas[static_cast<size_t>(s_yo)].sucesos;
	if (s_viejos >= sucesos.size() || sucesos[s_viejos].que != Suceso::kEnMedio || v.persona[s_yo].reparto < 20 || v.persona[s_yo].reparto > 90)
		return;
	const Suceso& s = sucesos[s_viejos++];
	s_r.a_medias = v.persona[s_yo].reparto;
	if (s.ms < 0)
		Muere(s_viejos);
	g_red_mala.perdidos = 1000, g_red_mala.sorda = true;
	std::thread([ms = s.ms] { usleep(static_cast<useconds_t>(ms) * 1000); g_red_mala = s_caso->red; }).detach();
}
static bool PiezasVuelta(const Juego&, std::vector<ForjaEnvio::Pieza>& piezas)
{
	piezas.push_back({ForjaEnvio::Tipo::Tarjeta, "tarjeta", std::vector<uint8_t>(100000, 7)});
	piezas.push_back({ForjaEnvio::Tipo::Estado, "punto", s_punto});
	return true;
}
static bool Piezas(const Juego&, std::vector<ForjaEnvio::Pieza>& piezas)
{
	piezas.push_back({ForjaEnvio::Tipo::Tarjeta, "tarjeta", std::vector<uint8_t>(100000, 7)});
	return true;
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
		std::printf("    %6.1f [%d] %s\n", std::chrono::duration<double>(Reloj::now().time_since_epoch()).count(), s_yo + 1, linea);
	std::fflush(stdout);
}
static Casa MiCasa()
{
	Casa casa;
	casa.compilacion = 655;
	casa.bios = 1;
	casa.nombre = "Consola " + std::to_string(s_yo + 1);
	return casa;
}
static const Acuerdo kAcuerdo = {655, 1, 1, 3, 4, 5};

static void Muere(size_t viejos)
{
	const std::string n = std::to_string(viejos) + " " + std::to_string(s_r.vueltas) + " " + std::to_string(s_r.a_medias);
	if (std::FILE* const x = std::fopen((Nota(s_yo) + ".n").c_str(), "w"))
		std::fputs(n.c_str(), x), std::fclose(x);
	_exit(77); // the parent opens it again
}

// From the first frame, or from where it comes back.
static void Juega(uint32_t f)
{
	size_t& viejos = s_viejos;
	const Caso& caso = *s_caso;
	const std::vector<Suceso>& sucesos = caso.consolas[static_cast<size_t>(s_yo)].sucesos;
	const ForjaVolver::Manos manos = {Hace, Trae, Espera};
	static uint32_t azar;
	if (!azar)
		azar = 1234567u * static_cast<uint32_t>(s_yo + 1);
	const auto periodo = std::chrono::microseconds(16683);
	auto fin = Reloj::now();
	Mando mio;
	bool solo = false;
	Reloj::time_point vuelve{};
	const RedMala red = caso.red;
	while (f < caso.cuadros)
	{
		if (viejos < sucesos.size() && f >= sucesos[viejos].cuadro && !solo && sucesos[viejos].que != Suceso::kEnMedio)
		{
			const Suceso& s = sucesos[viejos++];
			if (s.que == Suceso::kCorte)
			{
				g_red_mala.perdidos = 1000, g_red_mala.sorda = true;
				std::thread([red, ms = s.ms] { usleep(static_cast<useconds_t>(ms) * 1000); g_red_mala = red; }).detach();
			}
			else if (s.que == Suceso::kMuere)
				Muere(viejos);
			else if (s.que == Suceso::kTuerce)
				s_estado ^= 0x100;
			else
			{
				Salir();
				solo = true;
				vuelve = Reloj::now() + std::chrono::milliseconds(s.ms);
			}
		}
		if (solo && vuelve != Reloj::time_point{} && Reloj::now() >= vuelve)
		{
			vuelve = {};
			ForjaVolver::Recuerdo r;
			if (ForjaVolver::Lee(Nota(s_yo).c_str(), r, 655, std::time(nullptr), ForjaVolver::kBilleteVale))
				Volver(r.billete, MiCasa(), true);
			g_red_mala = red;
		}
		if (solo && Ver().vuelvo && Ver().estado == Estado::Empezando && AlJuego(kAcuerdo))
			solo = false;
		azar ^= azar << 13, azar ^= azar >> 17, azar ^= azar << 5;
		if (azar % 7 == 0)
			mio.botones = static_cast<uint16_t>(azar >> 8), mio.lx = static_cast<uint8_t>(azar >> 3);
		Mando de_todos[kLugares];
		const auto antes = Reloj::now();
		const bool juntos = Cuadro(f, mio, de_todos);
		for (const Mando& m : de_todos)
		{
			uint32_t a, b;
			std::memcpy(&a, &m, 4);
			std::memcpy(&b, reinterpret_cast<const char*>(&m) + 4, 4);
			s_estado = Mezcla(Mezcla(s_estado, a), b);
		}
		if (f % 60 == 0)
			Huella(f, s_estado);
		if (Para(f))
		{
			const bool yo = Ver().vuelvo;
			uint32_t desde = 0;
			if (ForjaVolver::EnElPunto(manos, desde))
			{
				f = desde;
				s_r.vueltas += yo;
				s_r.punto_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Reloj::now() - antes).count());
				s_r.peor_ms = std::max(s_r.peor_ms, s_r.punto_ms);
				fin = Reloj::now();
				continue;
			}
		}
		else if (!juntos && !solo)
		{
			s_r.motivo = static_cast<int>(Ver().motivo);
			solo = true;
		}
		if (f == 30)
		{
			ForjaVolver::Recuerdo r;
			std::strcpy(r.juego.serie, "SLES-51511");
			r.archivo = "/data/ForjaSX2/roms/prueba.iso";
			r.cuando = std::time(nullptr);
			if (s_yo == 0)
				r.billete.secreto = MiSecreto();
			if (s_yo == 0 || MiBillete(r.billete))
				ForjaVolver::Guarda(Nota(s_yo).c_str(), r, 655);
		}
		f++;
		if (solo && f >= caso.cuadros && vuelve != Reloj::time_point{})
			f--; // it waits for its moment
		fin += periodo;
		if (Reloj::now() < fin)
			std::this_thread::sleep_until(fin);
		else if (Reloj::now() - fin > periodo)
			fin = Reloj::now();
	}
	const Vista v = Ver();
	s_r.cuadros = f;
	s_r.estado = s_estado;
	s_r.separadas = v.separadas;
	s_r.llego = !solo && v.estado == Estado::Jugando;
	usleep(700000); // the others' last controllers
	Salir();
}

static void Abre(Estado hasta)
{
	const auto limite = Reloj::now() + std::chrono::seconds(20);
	while (Ver().estado != hasta && Ver().estado != Estado::Cerrado && Reloj::now() < limite)
		usleep(2000);
	usleep(static_cast<useconds_t>(s_caso->consolas[static_cast<size_t>(s_yo)].abre_ms) * 1000);
}

static void Empieza(int codigo_r, int codigo_w)
{
	const int todos = static_cast<int>(s_caso->consolas.size());
	if (s_yo == 0)
	{
		Juego juego;
		std::strcpy(juego.serie, "SLES-51511");
		Crear(juego, todos, 0, MiCasa());
		while (Ver().codigo.empty())
			usleep(1000);
		for (int i = 1; i < todos; i++)
			if (write(codigo_w, Ver().codigo.c_str(), 20) != 20)
				return;
		const auto limite = Reloj::now() + std::chrono::seconds(8);
		while (!(Ver().personas == todos && Empezar()))
		{
			if (Reloj::now() > limite)
				return;
			usleep(2000);
		}
	}
	else
	{
		char codigo[21] = {};
		if (read(codigo_r, codigo, 20) != 20)
			return;
		uint8_t ip[4];
		uint16_t puerto;
		uint32_t secreto;
		if (!LeerCodigo(codigo, ip, puerto, secreto))
			return;
		usleep(static_cast<useconds_t>(20000 * s_yo));
		EntrarA(ip, puerto, secreto, MiCasa());
		TengoElJuego(true);
	}
	Abre(Estado::Empezando);
	if (AlJuego(kAcuerdo))
		Juega(0);
	else
		s_r.motivo = static_cast<int>(Ver().motivo);
}

static void Vuelve() // the new process, with the game closed
{
	// All of them are in the same machine here: the host has to open first, or a guest would take its port.
	const int tarda = s_caso->consolas[static_cast<size_t>(s_yo)].sucesos[s_viejos - 1].ms;
	usleep(static_cast<useconds_t>(std::max(tarda, 500)) * 1000);
	ForjaVolver::Recuerdo r;
	if (!ForjaVolver::Lee(Nota(s_yo).c_str(), r, 655, std::time(nullptr), ForjaVolver::kBilleteVale))
		return;
	if (s_yo == 0) // "Seguir la partida": the same room, from its file; who was in it calls it with what it has
	{
		Crear(r.juego, static_cast<int>(s_caso->consolas.size()), 0, MiCasa(), r.billete.secreto);
		while (!(Ver().personas == static_cast<int>(s_caso->consolas.size()) && Empezar()) && Ver().estado != Estado::Cerrado)
			usleep(5000);
		Abre(Estado::Empezando);
		if (AlJuego(kAcuerdo))
			s_r.vueltas++, Juega(0);
		return;
	}
	if (!Volver(r.billete, MiCasa(), false))
		return;
	while (Ver().estado != Estado::Dentro && Ver().estado != Estado::Cerrado)
		usleep(5000);
	usleep(100000); // the library looks for the game
	TengoElJuego(true);
	Abre(Estado::Empezando);
	uint32_t desde = 0;
	const ForjaVolver::Manos manos = {Hace, Trae, Espera};
	if (Ver().estado == Estado::Empezando && Ver().vuelvo && AlJuego(kAcuerdo) && ForjaVolver::EnElPunto(manos, desde))
	{
		s_r.vueltas++;
		return Juega(desde);
	}
	if (Ver().estado == Estado::Empezando && !Ver().vuelvo && AlJuego(kAcuerdo)) // the match begins again
		return s_r.vueltas++, Juega(0);
	s_r.motivo = static_cast<int>(Ver().motivo);
}

static std::vector<Caso> Casos();

// The notes that stay in the disk: whole or nothing, and nothing of them out of its limits though their sum is right.
static bool Billetes()
{
	const std::string nota = "/tmp/forja-volver-billete-" + std::to_string(getpid());
	ForjaVolver::Recuerdo r;
	std::strcpy(r.juego.serie, "SLES-51511");
	r.archivo = "/data/ForjaSX2/roms/prueba.iso";
	r.billete.secreto = 1234, r.billete.id = 5, r.billete.puerto = 19425;
	r.nombres[0] = "Ana", r.nombres[1] = "Un nombre mas largo que lo que cabe";
	r.yo = 1;
	r.bios = "ps2_0160_eur.bin"; // 702
	r.cuando = 1000000;
	ForjaVolver::Recuerdo l;
	const auto Lee = [&](int64_t ahora, int64_t vale, uint32_t de = 655) { return ForjaVolver::Lee(nota.c_str(), l, de, ahora, vale); };
	const auto Pon = [&](const std::vector<uint8_t>& d) {
		std::FILE* const f = std::fopen(nota.c_str(), "wb");
		std::fwrite(d.data(), 1, d.size(), f);
		std::fclose(f);
	};
	int malos = !ForjaVolver::Guarda(nota.c_str(), r, 655) || !Lee(1000100, 10800) || l.archivo != r.archivo || l.nombres[0] != "Ana" || l.nombres[1].size() != 19 || l.billete.id != 5 || l.bios != r.bios;
	std::vector<uint8_t> bueno(4000);
	std::FILE* const f = std::fopen(nota.c_str(), "rb");
	bueno.resize(std::fread(bueno.data(), 1, bueno.size(), f));
	std::fclose(f);
	malos += Lee(1000000 + 10801, 10800) || access(nota.c_str(), F_OK) == 0; // old: and it's gone
	Pon(bueno), malos += !Lee(1000000 + 10801, 0);
	Pon(bueno), malos += Lee(1000100, 10800, 656); // of another version
	Pon(bueno), malos += Lee(1000000 - 301, 10800); // from the future
	for (size_t i = 0; i < bueno.size(); i++) // a byte changed, and cut there
	{
		std::vector<uint8_t> d = bueno;
		d[i] ^= 0x41;
		Pon(d), malos += Lee(1000100, 10800);
		d = bueno;
		d.resize(i);
		Pon(d), malos += Lee(1000100, 10800);
	}
	constexpr size_t kSuma = 16 + sizeof(Billete) + sizeof(Juego) + kLugares * 20 + 8 + 128 + 4; // where the note keeps it
	uint32_t azar = 88172645;
	const auto Dado = [&azar] { return azar ^= azar << 13, azar ^= azar >> 17, azar ^= azar << 5; };
	int pasan = 0;
	for (int n = 0; n < 60000; n++) // with its sum right
	{
		std::vector<uint8_t> d = bueno;
		if (Dado() % 8 == 0)
			d.resize(216 + Dado() % 1400, static_cast<uint8_t>(Dado()));
		for (uint32_t k = 1 + Dado() % 6; k > 0; k--)
			d[8 + Dado() % (std::min<size_t>(d.size(), 300) - 8)] = Dado() % 3 ? static_cast<uint8_t>(Dado()) : 0xFF;
		std::memset(&d[kSuma], 0, 4);
		uint32_t s = 2166136261u;
		for (const uint8_t b : d)
			s = (s ^ b) * 16777619u;
		std::memcpy(&d[kSuma], &s, 4);
		Pon(d);
		if (!Lee(0, 0))
			continue;
		pasan++;
		malos += l.archivo.empty() || l.archivo.size() > 1000 || l.archivo[0] != '/' || l.yo < 0 || l.yo >= kLugares || l.lugares < 2 || l.lugares > kLugares || l.multitap > 3 ||
		         l.billete.secreto == 0 || l.billete.secreto > 0xFFFFFFF || strnlen(l.juego.serie, 16) == 16 || strnlen(l.juego.titulo, 60) == 60;
		for (const std::string& x : l.nombres)
			malos += x.size() > 19;
	}
	ForjaVolver::Borra(nota.c_str());
	malos += pasan == 0;
	std::printf("%s  el billete y la partida guardada: cortados, cambiados, viejos y con la suma bien (%d de 60000 valen, dentro de sus limites)\n", malos ? "MAL " : "BIEN", pasan);
	std::fflush(stdout);
	return malos == 0;
}

static bool UnCaso(const Caso& caso)
{
	s_caso = &caso;
	s_padre = getpid();
	s_ruido.resize(static_cast<size_t>(caso.megas * 1048576));
	for (uint32_t azar = 88172645; uint8_t& b : s_ruido)
		b = static_cast<uint8_t>((azar ^= azar << 13, azar ^= azar >> 17, azar ^= azar << 5) >> 9);
	int codigo[2], salida[2];
	if (pipe(codigo) || pipe(salida))
		return false;
	const int n = static_cast<int>(caso.consolas.size());
	std::vector<pid_t> quien(static_cast<size_t>(n));
	const auto Lanza = [&](int i, size_t viejos, int vueltas, int a_medias) {
		const pid_t p = fork();
		if (p)
			return void(quien[static_cast<size_t>(i)] = p);
		s_yo = i;
		s_r.i = i;
		s_r.vueltas = vueltas;
		s_r.a_medias = a_medias;
		s_viejos = viejos;
		Ganchos g;
		g.mi_ip = MiIp;
		g.registro = Registro;
		g.piezas = Piezas;
		g.piezas_vuelta = PiezasVuelta;
		g.frenar = [](uint32_t us) { usleep(us); };
		g.esperando = [](uint32_t, int) { return true; };
		Preparar(g);
		g_volver = !caso.sin;
		AceptaPunto(true);
		g_red_mala = caso.red;
		g_red_mala.torcidos = caso.consolas[static_cast<size_t>(i)].torcidos;
		if (viejos)
			Vuelve();
		else
			Empieza(codigo[0], codigo[1]);
		std::fflush(stdout);
		_exit(write(salida[1], &s_r, sizeof(s_r)) == static_cast<ssize_t>(sizeof(s_r)) ? 0 : 1);
	};
	for (int i = 0; i < n; i++)
		Lanza(i, 0, 0, 0);
	bool cayo = false; // a crash, or what the sanitizers say
	for (int vivos = n; vivos > 0;)
	{
		int como = 0;
		const pid_t p = wait(&como);
		const int i = static_cast<int>(std::find(quien.begin(), quien.end(), p) - quien.begin());
		size_t viejos = 0;
		int vueltas = 0, a_medias = 0;
		if (WIFEXITED(como) && WEXITSTATUS(como) == 77 && i < n)
		{
			if (std::FILE* const x = std::fopen((Nota(i) + ".n").c_str(), "r"))
			{
				unsigned v = 0;
				if (std::fscanf(x, "%u %d %d", &v, &vueltas, &a_medias) == 3)
					viejos = v;
				std::fclose(x);
			}
			if (const std::vector<Suceso>& s = caso.consolas[static_cast<size_t>(i)].sucesos; viejos && (s[viejos - 1].ms >= 0 || s[viejos - 1].que == Suceso::kEnMedio))
			{
				Lanza(i, viejos, vueltas, a_medias);
				continue;
			}
		}
		cayo |= !WIFEXITED(como) || (WEXITSTATUS(como) != 0 && WEXITSTATUS(como) != 77);
		vivos--;
	}
	std::vector<Resultado> r(static_cast<size_t>(n));
	pollfd p = {salida[0], POLLIN, 0};
	while (poll(&p, 1, 0) > 0 && (p.revents & POLLIN))
	{
		Resultado uno;
		if (read(salida[0], &uno, sizeof(uno)) != static_cast<ssize_t>(sizeof(uno)))
			break;
		r[static_cast<size_t>(uno.i)] = uno;
	}
	bool bien = !cayo;
	const std::string e = caso.espera;
	for (size_t i = 0; i < r.size(); i++)
	{
		int vueltas = 0;
		bool medio = true;
		for (const Suceso& s : caso.consolas[i].sucesos)
			medio &= s.que != Suceso::kEnMedio || r[i].a_medias >= 20,
			vueltas += s.que == Suceso::kMuere || s.que == Suceso::kSale || (s.que == Suceso::kCorte && s.ms > 12000 && i > 0);
		if (e == "iguales")
			bien &= r[i].llego && r[i].cuadros == caso.cuadros && r[i].estado == r[0].estado && !r[i].separadas && r[i].vueltas >= vueltas && medio;
		else if (e == "sin anfitrion") // it never comes back: the guests go on alone
			bien &= i == 0 ? !r[i].llego : !r[i].llego && r[i].cuadros == caso.cuadros && r[i].motivo == static_cast<int>(Motivo::SeFueLaSala);
		else if (e == "como antes") // the room ends with the first one that falls
			bien &= !r[i].llego && r[i].vueltas == 0;
		else if (e == "sigue") // the last one doesn't come back, and the others get to the end
			bien &= i + 1 == r.size() ? !r[i].llego : r[i].llego && r[i].cuadros == caso.cuadros && r[i].estado == r[0].estado;
	}
	for (int i = 0; i < n; i++)
		unlink(Nota(i).c_str()), unlink((Nota(i) + ".n").c_str());
	std::string linea = std::string(bien ? "BIEN  " : "MAL   ") + caso.nombre + "\n";
	for (const Resultado& x : r)
	{
		char t[240];
		std::snprintf(t, sizeof(t), "        %d: %s, %u cuadros, estado %08x, volvio %d, paradas %d, la mas larga %d ms, motivo %d, a medias %d%s\n", x.i + 1,
			x.llego ? "hasta el final" : "fuera", x.cuadros, x.estado, x.vueltas, x.paradas, x.peor_ms, x.motivo, x.a_medias, x.separadas ? ", SEPARADAS" : "");
		linea += t;
	}
	std::fputs(linea.c_str(), stdout);
	std::fflush(stdout);
	return bien;
}

int main(int argc, char** argv)
{
	const char* const solo = argc > 1 ? argv[1] : nullptr;
	s_habla = argc > 2;
	int n = 0;
	static std::vector<Caso> casos = Casos();
	int malos = 0, como = 0;
	if (!solo || std::strstr("billete", solo))
		malos += !Billetes(), n++;
	for (const bool aparte : {false, true})
	{
		for (const Caso& caso : casos)
		{
			if (caso.aparte != aparte || (solo && !std::strstr(caso.nombre, solo)))
				continue;
			n++;
			if (fork() == 0)
				_exit(UnCaso(caso) ? 0 : 1);
			usleep(150000);
		}
		while (wait(&como) > 0)
			malos += !WIFEXITED(como) || WEXITSTATUS(como) != 0;
	}
	std::printf("%s: %d mal de %d\n", malos ? "MAL" : "TODO BIEN", malos, n);
	return malos != 0;
}

static std::vector<Caso> Casos()
{
	using S = Suceso;
	const RedMala mala = {60, 60, 25};
	return {
		{"corte de 5 s de un invitado: nadie vuelve, solo esperan", {{}, {{{S::kCorte, 300, 5000}}}}, 1500},
		{"corte de 5 s del anfitrion", {{{{S::kCorte, 300, 5000}}}, {}}, 1500},
		{"corte de 60 s del invitado", {{}, {{{S::kCorte, 300, 60000}}}}, 4800},
		{"corte de 60 s del anfitrion", {{{{S::kCorte, 300, 60000}}}, {}}, 4800},
		{"corte de 60 s del anfitrion, cuatro", {{{{S::kCorte, 300, 60000}}}, {}, {}, {}}, 4800},
		{"cierre brusco del invitado", {{}, {{{S::kMuere, 300, 3000}}}}, 2400},
		{"cierre brusco del invitado, vuelve en 20 s", {{}, {{{S::kMuere, 300, 20000}}}}, 3000},
		{"cierre brusco de uno de tres", {{}, {{{S::kMuere, 300, 3000}}}, {}}, 2400},
		{"cierre brusco de uno de cuatro, red mala", {{}, {}, {{{S::kMuere, 300, 3000}}}, {}}, 2400, mala},
		{"cierre brusco del anfitrion: los demas siguen solos", {{{{S::kMuere, 300, -1}}}, {}, {}}, 2400, {5, 15, 5}, 1, "sin anfitrion"},
		{"vuelve dos veces seguidas", {{}, {{{S::kMuere, 300, 1000}, {S::kMuere, 400, 1000}}}, {}}, 3000},
		{"dos vuelven a la vez", {{}, {{{S::kMuere, 300, 3000}}}, {{{S::kMuere, 320, 3000}}}, {}}, 3000},
		{"dos vuelven a la vez, uno tarda en abrir", {{}, {{{S::kMuere, 300, 3000}}}, {{{S::kMuere, 320, 3000}}, 6000}}, 3000},
		{"los tres vuelven a la vez", {{}, {{{S::kMuere, 300, 2000}}}, {{{S::kMuere, 310, 2500}}}, {{{S::kSale, 320, 3000}}}}, 3000},
		{"sale de la sala y vuelve sin cerrar el juego", {{}, {{{S::kSale, 300, 4000}}}, {}}, 2400},
		{"se corta 4 s en medio del envio", {{}, {{{S::kMuere, 300, 1000}, {S::kEnMedio, 0, 4000}}}, {}}, 3000, {5, 15, 5}, 24},
		{"se corta 25 s en medio del envio", {{}, {{{S::kMuere, 300, 1000}, {S::kEnMedio, 0, 25000}}}, {}}, 4800, {5, 15, 5}, 24},
		{"se cierra en medio del envio", {{}, {{{S::kMuere, 300, 1000}, {S::kEnMedio, 0, -1}}}, {}}, 3600, {5, 15, 5}, 24},
		{"al anfitrion se le corta 15 s en medio del envio", {{{{S::kCorte, 400, 15000}}}, {{{S::kMuere, 300, 500}}}}, 3000, {5, 15, 5}, 24},
		{"los juegos se separan solos y se vuelven a juntar", {{}, {{{S::kTuerce, 400}}}, {}}, 1800},
		{"no vuelve nunca: los demas siguen", {{}, {}, {{{S::kMuere, 300, -1}}}}, 1800, {5, 15, 5}, 1, "sigue"},
		{"el anfitrion se cierra y sigue otro rato: la misma sala, y los otros vuelven con su billete", {{{{S::kMuere, 300, 500}}}, {{{S::kMuere, 299, 9000}}}, {{{S::kMuere, 299, 3000}}}}, 900,
			{5, 15, 5}, 1, "iguales", false, true},
		{"un invitado juega sucio", {{}, {{{S::kMuere, 300, 1000}}, 300, 150}, {{{S::kMuere, 400, 1000}}, 300}}, 1800, {5, 15, 5}, 1, "vivos"},
		{"uno juega sucio en todo lo que manda", {{}, {{{S::kSale, 200, 1000}}, 300, 1000}, {}}, 1500, {5, 15, 5}, 1, "vivos"},
		{"el anfitrion juega sucio", {{{}, 300, 150}, {{{S::kMuere, 300, 1000}}, 300}, {{{S::kCorte, 400, 14000}}, 300}}, 1800, {5, 15, 5}, 1, "vivos"},
		{"con el interruptor: como antes", {{}, {{{S::kSale, 300, 2000}}}}, 1200, {5, 15, 5}, 1, "como antes", true},
	};
}
