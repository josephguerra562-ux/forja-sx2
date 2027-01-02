// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (656, 657 and 658 in the app): the room made with a game open, with the menu's own class (GameMenu.cpp, OnlineRoom: sala_juego.sh takes
// it out of there), the real rooms (ForjaEnLinea.cpp, the guest is another process) and the real list, with a server made here. What the player
// would press goes in, and what they would read comes out.
#include "ForjaAbiertas.h"
#include "ForjaEnLinea.h"
#include "ForjaEnvio.h"
#include "ForjaJugadores.h"
#include "ForjaLang.h"
#include "ForjaReabrir.h"
#include "ForjaSala.h"
#include "ForjaSettings.h"
#include "ForjaVolverSala.h"
#include "ForjaVozPS4.h"

#include <algorithm>
#include <atomic>
#include <arpa/inet.h>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

// ------------------------------------------------------------------------------------------------------------- what the class has around it

using u32 = uint32_t;
using ForjaLang::T;
using ForjaLang::TF;
using OrbisUserServiceUserId = int;
constexpr int ORBIS_USER_SERVICE_USER_ID_INVALID = -1;
constexpr u32 ORBIS_PAD_BUTTON_UP = 0x10, ORBIS_PAD_BUTTON_DOWN = 0x40, ORBIS_PAD_BUTTON_CIRCLE = 0x2000, ORBIS_PAD_BUTTON_CROSS = 0x4000;
#define FORJA_BUILD_NUMBER 211
static void sceUserServiceGetInitialUser(int* user) { *user = 1; }
template <class... A> static void ProbeLog(const char*, A...) {}
enum class GamePlatform { Unknown, PS1, PS2 };
struct CoverImage;
struct Item
{
	std::string name, path;
	std::shared_ptr<CoverImage> cover;
	bool favorite = false;
	std::string serial;
	GamePlatform platform = GamePlatform::Unknown;
	u32 crc = 0;
};
struct ImportRow
{
	std::string label, value, help;
	bool arrows = false;
};
enum class RoomHere { Nothing, Changed, Start, GoTo };
constexpr unsigned ROW_ROOM = 1;
namespace GameDatabase
{
	struct Juego { std::string name; };
	static const Juego* findGame(const std::string&) { return nullptr; }
}
static struct { struct { std::string Bios; } BaseFilenames; } EmuConfig;
namespace Path { static std::string GetFileName(const std::string& p) { return p.substr(p.rfind('/') + 1); } }
namespace PS4DiscCopy { static bool Busy() { return false; } }
namespace MTGS { template <class C> static void RunOnGSThread(C c) { c(); } }
static std::string s_online_name_gs, s_back_gs, s_saved_gs, s_saved_help_gs;
static std::atomic<unsigned> s_online_more{0};

struct Pantalla
{
	bool se_ve = false;
	std::string titulo, sub;
	std::vector<ImportRow> filas;
	size_t foco = 0;
} s_pantalla;
static void PublishImportDialog(bool visible, const std::string& t, const std::string& s, const std::string&, const std::vector<ImportRow>& filas, size_t foco)
{
	s_pantalla = {visible, t, s, filas, foco};
}
static std::vector<std::string> s_avisos;
static bool ForjaNotify(const std::string& que, const char*)
{
	s_avisos.push_back(que);
	return true;
}
static std::string s_fila, s_fila_ayuda, s_escrito;
static bool s_teclado = false;
static void SetRowText(unsigned, const std::string& a, const std::string& b) { s_fila = a, s_fila_ayuda = b; }
static bool ForjaKeyboardOpen(const char*, const std::string&, int = 0) { return s_teclado = true; }
static bool ForjaKeyboardBusy(std::string& texto, bool& hecho)
{
	texto = s_escrito;
	return hecho = std::exchange(s_teclado, false);
}

namespace ForjaSala
{
	static std::vector<ForjaAbiertas::MiBios> s_tiene = {{7, "Japan v2.20", "/b/usa.bin"}}; // 702: the ones in the folder, the first one is the usual
	static uint32_t s_la_suya = 0; // the last house's
	bool MiCasa(int, ForjaEnLinea::Casa& casa, const ForjaAbiertas::MiBios* con)
	{
		casa.nombre = "Ana", casa.compilacion = FORJA_BUILD_NUMBER, casa.bios = s_la_suya = con ? con->suma : 7;
		return true;
	}
	bool UnaBios(const std::string& archivo, ForjaAbiertas::MiBios& bios)
	{
		for (const ForjaAbiertas::MiBios& una : s_tiene)
			if (una.archivo == "/b/" + archivo)
			{
				bios = una;
				return true;
			}
		return false;
	}
	void BiosDeSiempre() {}
	void MirarBios() {}
	bool MisBios(std::vector<ForjaAbiertas::MiBios>& b)
	{
		b = s_tiene;
		return true;
	}
	std::string Nombre(const ForjaEnLinea::Vista& v, int i) { return v.persona[i].nombre; }
	std::string Titulo(const ForjaEnLinea::Vista& v) { return v.juego.titulo; }
	std::string PorQue(const ForjaEnLinea::Vista& v) { return "motivo " + std::to_string(static_cast<int>(v.motivo)); }
	ForjaEnLinea::Juego Ficha(const std::string& serie, uint32_t crc, const std::string& titulo, const std::string&)
	{
		ForjaEnLinea::Juego j;
		std::snprintf(j.serie, sizeof(j.serie), "%s", serie.c_str());
		std::snprintf(j.titulo, sizeof(j.titulo), "%s", titulo.c_str());
		j.crc = crc, j.megas = 100;
		return j;
	}
	uint32_t Megas(const std::string&) { return 100; }
	std::string NombreEnLinea() { return "Jugador 1"; }
	std::string EnPantalla(const std::string& n) { return n; }
	bool PonNombre(const std::string&) { return true; }
	static bool s_avisado = false;
	bool Avisado(bool) { return s_avisado; }
	void YaAvisado(bool) { s_avisado = true; }
	std::string PorQue(ForjaAbiertas::Fallo) { return "fallo"; }
	std::string PorQueNo(const ForjaAbiertas::Fila&) { return "puede"; }
	bool HayCortos() { return true; }
	void Invitar(const ForjaEnLinea::Vista& v, bool abierta) // as ForjaSala.cpp
	{
		if (v.anfitrion)
			ForjaAbiertas::Invitar(v.estado == ForjaEnLinea::Estado::Sala && !v.solo_casa ? v.codigo : std::string(), abierta);
	}
	std::string PorQueCorto(ForjaAbiertas::Fallo) { return "corto: fallo"; }
	static std::string s_mi_punto;
	void MiPunto(const std::string& archivo) { s_mi_punto = archivo; }
}

namespace ForjaVolver // 675, 679: what is in the disk
{
	static Recuerdo s_partida;
	static bool s_hay_partida = false;
	bool Billete(Recuerdo&) { return false; }
	bool Partida(Recuerdo& r)
	{
		r = s_partida;
		return s_hay_partida;
	}
	std::string Vuelve(const Recuerdo& r, int usuario, bool abierto, const ForjaAbiertas::MiBios* bios)
	{
		ForjaEnLinea::Casa casa;
		ForjaSala::MiCasa(usuario, casa, bios);
		return ForjaEnLinea::Volver(r.billete, casa, abierto) ? "" : "no";
	}
	std::string Quienes(const Recuerdo& r) { return r.nombres[1]; }
	std::string Dia(int64_t) { return "31/12"; }
}

namespace ForjaVoz // 682: only its rows
{
	Vista s_voz;
	Vista Ver() { return s_voz; }
	void Micro(bool si) { s_voz.micro = si; }
	void Volumen(int) {}
	void Callar(int lugar) { s_voz.persona[lugar & 3].callado = !s_voz.persona[lugar & 3].callado; }
	bool SeAbrio() { return false; }
	std::string TextoMicro(const Vista& v) { return v.micro ? "Sí" : "No"; }
	std::string AyudaMicro(const Vista&) { return {}; }
	const char* AyudaVolumen() { return ""; }
}

static bool s_cabe = true; // 672: the place of the game, main.cpp's
static int s_puntos = 0;
bool ForjaHayPunto() { return true; }
std::string ForjaGuardaPunto() { return s_cabe ? (s_puntos++, std::string()) : std::string("no cabe"); }

#include "sala.inc"

// ------------------------------------------------------------------------------------------------------------------------------- the test

using ms = std::chrono::milliseconds;
using Reloj = std::chrono::steady_clock;
static int s_mal = 0, s_miradas = 0;
#define VA(que) (s_miradas++, (que) ? void() : (s_mal++, void(std::printf("MAL  linea %d: %s\n", __LINE__, #que))))
constexpr const char* kPrueba = "/tmp/forja-sala-juego.bin";
constexpr u32 X = ORBIS_PAD_BUTTON_CROSS, O = ORBIS_PAD_BUTTON_CIRCLE;

static bool Hasta(int limite, const std::function<bool()>& que)
{
	for (const auto fin = Reloj::now() + ms(limite); Reloj::now() < fin; std::this_thread::sleep_for(ms(10)))
		if (que())
			return true;
	return que();
}
static bool Dice(const char* que) // a row of the screen
{
	return s_pantalla.se_ve && std::any_of(s_pantalla.filas.begin(), s_pantalla.filas.end(), [&](const ImportRow& f) { return f.label == que; });
}
static std::string Foco() { return s_pantalla.foco < s_pantalla.filas.size() ? s_pantalla.filas[s_pantalla.foco].label : ""; }
static void Baja(OnlineRoom& sala, const char* hasta) // as a player: to that row
{
	for (int i = 0; i < 20 && Foco() != hasta && s_pantalla.foco > 0; i++)
		sala.PressHere(ORBIS_PAD_BUTTON_UP, 0);
	for (int i = 0; i < 20 && Foco() != hasta; i++)
		sala.PressHere(ORBIS_PAD_BUTTON_DOWN, 0);
}
static bool Aviso(const char* que) { return std::any_of(s_avisos.begin(), s_avisos.end(), [&](const std::string& a) { return a.find(que) != std::string::npos; }); }

static bool Ip(uint8_t ip[4])
{
	const uint8_t una[4] = {127, 0, 0, 1};
	std::memcpy(ip, una, 4);
	return true;
}
// The internet's mirror, here: a room without it only takes people of the same house, and doesn't go to the list.
static bool Resuelve(const char* nombre, uint8_t ip[4]) { return std::strstr(nombre, "cloudflare") && Ip(ip); }
static void Espejo()
{
	const int s = socket(AF_INET, SOCK_DGRAM, 0);
	sockaddr_in a{};
	a.sin_family = AF_INET, a.sin_port = htons(3478), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	VA(bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0);
	for (;;)
	{
		uint8_t d[64];
		sockaddr_in de{};
		socklen_t n = sizeof(de);
		if (recvfrom(s, d, sizeof(d), 0, reinterpret_cast<sockaddr*>(&de), &n) != 20)
			continue;
		const uint8_t que[12] = {0, 1, 0, 8, 0, 1};
		d[0] = 1, d[1] = 1, d[3] = 12;
		std::memcpy(d + 20, que, 6);
		std::memcpy(d + 26, &de.sin_port, 2);
		std::memcpy(d + 28, &de.sin_addr, 4);
		sendto(s, d, 32, 0, reinterpret_cast<const sockaddr*>(&de), n);
	}
}
static bool Espera(uint32_t llevo, int) { return llevo < 20000; }
static constexpr ForjaEnLinea::Acuerdo kIgual = {1, 2, 3, 4, 5, 6};
static int Juega(int cuadros)
{
	if (!ForjaEnLinea::AlJuego(kIgual))
		return 0;
	int n = 0;
	ForjaEnLinea::Mando mio{}, todos[ForjaEnLinea::kLugares];
	for (; n < cuadros && ForjaEnLinea::Cuadro(static_cast<uint32_t>(n), mio, todos); n++)
		std::this_thread::sleep_for(ms(5));
	return n;
}
static bool s_reparte = false; // 672: the host has something for the others
static bool Piezas(const ForjaEnLinea::Juego&, std::vector<ForjaEnvio::Pieza>& piezas)
{
	const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
	if (v.con_tarjeta)
		piezas.push_back({ForjaEnvio::Tipo::Tarjeta, "tarjeta", std::vector<uint8_t>(300000, 7)});
	if (v.con_punto)
		piezas.push_back({ForjaEnvio::Tipo::Estado, "punto", std::vector<uint8_t>(900000, 9)});
	return !piezas.empty();
}
static void PreparaRed()
{
	ForjaEnLinea::Ganchos g;
	g.piezas = s_reparte ? Piezas : nullptr;
	g.mi_ip = Ip, g.resolver = Resuelve, g.esperando = Espera;
	ForjaEnLinea::Preparar(g);
}
// Another console, that goes in with the code. que: 0 plays; 1 leaves in a moment.
static pid_t Amigo(const std::string& codigo, int que)
{
	const pid_t hijo = fork();
	if (hijo)
		return hijo;
	execl("/proc/self/exe", "sala_juego", codigo.c_str(), que ? "1" : "0", nullptr);
	_exit(99);
}
static int SoyAmigo(const char* codigo, bool se_va)
{
	PreparaRed();
	ForjaEnLinea::Casa casa;
	casa.nombre = "Beto", casa.compilacion = FORJA_BUILD_NUMBER, casa.bios = 7;
	ForjaEnLinea::AceptaPunto(true); // 672
	ForjaEnLinea::Entrar(codigo, casa);
	if (!Hasta(5000, [] { return ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Dentro; }))
		return 1;
	ForjaEnLinea::TengoElJuego(true);
	if (se_va)
	{
		std::this_thread::sleep_for(ms(1500));
		ForjaEnLinea::Salir();
		std::this_thread::sleep_for(ms(300));
		return 0;
	}
	if (!Hasta(30000, [] { return ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Empezando; }))
		return 2;
	return Juega(200) == 200 ? 0 : 3;
}
static int Fin(pid_t hijo)
{
	int que = 0;
	waitpid(hijo, &que, 0);
	return WIFEXITED(que) ? WEXITSTATUS(que) : 100;
}

static std::mutex s_llave;
static std::vector<std::string> s_pedidos;
static std::string s_otra_sala, s_codigo_otra;
static bool s_con_v2 = true; // a server that doesn't know the short codes yet
static bool Pedir(const std::string& url, const std::string* post, int& http, std::string& cuerpo, size_t)
{
	std::lock_guard candado(s_llave);
	const std::string ruta = url.substr(url.rfind('/') + 1);
	s_pedidos.push_back((url.find("/v2/") != std::string::npos ? "v2/" : "") + ruta);
	http = 200;
	if (url.find("/v2/") != std::string::npos && !s_con_v2)
		return http = 404, cuerpo = "{\"ok\":0,\"error\":\"no_existe\"}", true;
	if (url.find("/v2/") != std::string::npos)
	{
		const bool esta = post && post->find("K7M2Q") != std::string::npos;
		http = ruta == "entrar" && !esta ? 404 : 200;
		cuerpo = ruta == "corto" ? "{\"ok\":1,\"corto\":\"K7M2Q\",\"llave\":\"" + std::string(64, 'c') + "\",\"caduca_s\":150,\"cada_s\":60}" :
				 ruta != "entrar" ? "{\"ok\":1,\"caduca_s\":150,\"cada_s\":60,\"llaman\":[]}" :
				 esta ? "{\"ok\":1,\"codigo\":\"" + s_codigo_otra + "\"}" : "{\"ok\":0,\"error\":\"no_esta\"}";
		return true;
	}
	cuerpo = ruta == "salas.txt" ? "https://uno.example.com\n" :
			 ruta == "salas"     ? "{\"ok\":1,\"salas\":[" + s_otra_sala + "]}" :
			 ruta == "abrir"     ? "{\"ok\":1,\"id\":\"MIA000000001\",\"llave\":\"" + std::string(64, 'b') + "\",\"caduca_s\":150,\"cada_s\":60}" :
			 ruta == "entrar"    ? "{\"ok\":1,\"codigo\":\"" + s_codigo_otra + "\"}" :
								   "{\"ok\":1,\"caduca_s\":150,\"cada_s\":60,\"llaman\":[]}";
	return true;
}
static bool Pidio(const char* que)
{
	std::lock_guard candado(s_llave);
	return std::find(s_pedidos.begin(), s_pedidos.end(), que) != s_pedidos.end();
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	if (argc == 3)
		_exit(SoyAmigo(argv[1], argv[2][0] == '1'));
	std::thread(Espejo).detach();
	PreparaRed();
	ForjaAbiertas::Ganchos g;
	g.pedir = Pedir;
	ForjaAbiertas::Preparar(g, "https://txt.example.com/salas.txt");
	const Item juego = {"Pelea", "/proc/self/exe", nullptr, false, "SLES-51511", GamePlatform::PS2, 0x1234};
	ForjaEnLinea::Vista v;

	{ // 656: a room with its code, the panel closed, somebody comes in and leaves, another one comes, and everybody starts; 657: this console opens again
		OnlineRoom sala;
		sala.TextHere();
		VA(s_fila == "Jugar en línea este juego" && !sala.Visible());
		sala.OpenHere(juego);
		VA(sala.Visible() && Dice("Crear una sala con código") && Dice("Entrar en la sala de un amigo"));
		VA(Hasta(3000, [&] { sala.TickHere(); return Dice("Crear una sala abierta para todos"); })); // the list answered with the page open
		Baja(sala, "Crear una sala con código");
		VA(sala.PressHere(0, X) == RoomHere::Changed);
		VA(Hasta(5000, [&] { sala.TickHere(); return Dice("Empezar"); }));
		VA(Foco() == "Seguir jugando mientras llegan"); // nobody is there yet
		Baja(sala, "Empezar");
		sala.PressHere(0, X);
		VA(s_pantalla.sub.find("Todavía no") == 0 && Dice("Empezar"));
		Baja(sala, "Seguir jugando mientras llegan");
		sala.PressHere(0, X);
		VA(!sala.Visible() && !s_pantalla.se_ve);
		v = ForjaEnLinea::Ver();
		VA(v.anfitrion && v.estado == ForjaEnLinea::Estado::Sala && !v.codigo.empty());
		sala.TextHere();
		VA(s_fila == "Tu sala en línea:  1 de 2");
		VA(Hasta(3000, [&] { sala.TickHere(); sala.TextHere(); return s_fila_ayuda.find("Código:  K7M2Q") == 0; })); // 645: the short one, in the game too
		const pid_t uno = Amigo(v.codigo, 1);
		VA(Hasta(5000, [&] { sala.TickHere(); return Aviso("Beto entró"); }) && s_avisos.size() == 1);
		VA(!sala.Visible());
		VA(Hasta(5000, [&] { sala.TickHere(); return Aviso("Beto salió de tu sala"); }) && s_avisos.size() == 2);
		VA(Fin(uno) == 0);
		s_avisos.clear();
		const pid_t otro = Amigo(v.codigo, 0);
		VA(Hasta(5000, [&] { sala.TickHere(); return Aviso("Beto entró: tu sala está completa"); }));
		VA(Hasta(3000, [&] { return ForjaEnLinea::Ver().persona[1].tiene_juego; }));
		ForjaVoz::s_voz.hay = ForjaVoz::s_voz.persona[1].micro = true; // 682: the voice, with the game open too
		sala.OpenHere(juego); // the same room, and on what they come for
		VA(Dice("Micrófono") && Dice("Volumen de las voces"));
		Baja(sala, "Micrófono");
		sala.PressHere(0, X);
		VA(ForjaVoz::s_voz.micro && Foco() == "Micrófono");
		ForjaVoz::s_voz.persona[1].micro = false;
		sala.TickHere();
		VA(!Dice("Volumen de las voces") && Foco() == "Micrófono");
		Baja(sala, "Empezar");
		VA(sala.Visible() && Foco() == "Empezar" && ForjaEnLinea::Ver().codigo == v.codigo);
		sala.PressHere(0, X);
		VA(s_pantalla.titulo == "¿Empezar la partida?" && s_pantalla.sub.find("Lo que no guardaste se pierde") != std::string::npos);
		sala.PressHere(0, O); // not yet
		VA(Dice("Seguir jugando mientras llegan") && ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Sala);
		Baja(sala, "Empezar");
		sala.PressHere(0, X);
		VA(sala.PressHere(0, X) == RoomHere::Start && !sala.Visible());
		sala.EndHere(); // the game closes: the room doesn't
		VA(ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Empezando);
		ForjaReabrir::Partida p, q;
		VA(ForjaEnLinea::Suspender(p.pase));
		p.juego = juego.path;
		VA(ForjaReabrir::Guarda(kPrueba, p, FORJA_BUILD_NUMBER, 1000));
		std::this_thread::sleep_for(ms(2000));
		ForjaEnLinea::Casa casa;
		ForjaSala::MiCasa(1, casa);
		VA(ForjaReabrir::Toma(kPrueba, q, FORJA_BUILD_NUMBER, 1003) && q.juego == juego.path && ForjaEnLinea::Reanudar(q.pase, casa));
		VA(Juega(200) == 200);
		VA(Fin(otro) == 0);
		ForjaEnLinea::Salir();
	}
	{ // open to everybody: the warning first; it goes to the list, and out of it when the game ends without a match
		s_pedidos.clear();
		OnlineRoom sala;
		sala.OpenHere(juego);
		VA(Hasta(3000, [&] { sala.TickHere(); return Dice("Crear una sala abierta para todos"); }));
		Baja(sala, "Crear una sala abierta para todos");
		sala.PressHere(0, X);
		VA(s_pantalla.titulo == "Antes de jugar con gente que no conoces");
		sala.PressHere(0, X);
		VA(Hasta(5000, [&] { sala.TickHere(); return Pidio("abrir"); }));
		sala.PressHere(0, O);
		VA(!sala.Visible() && ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Sala);
		sala.EndHere();
		VA(Pidio("cerrar") && ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Cerrado);
	}
	{ // 672: everybody goes on from where this game is; what the card does goes with it
		s_reparte = true;
		PreparaRed();
		OnlineRoom sala;
		sala.OpenHere(juego);
		Baja(sala, "Crear una sala con código");
		sala.PressHere(0, X);
		VA(Hasta(5000, [&] { sala.TickHere(); return Dice("La partida empieza") && !ForjaEnLinea::Ver().codigo.empty(); }));
		const auto empieza = [] {
			for (const ImportRow& f : s_pantalla.filas)
				if (f.label == "La partida empieza")
					return f.value;
			return std::string();
		};
		VA(empieza() == "Desde el principio" && !ForjaEnLinea::Ver().con_punto);
		const pid_t otro = Amigo(ForjaEnLinea::Ver().codigo, 0);
		VA(Hasta(5000, [&] { sala.TickHere(); return ForjaEnLinea::Ver().persona[1].tiene_juego; }));
		Baja(sala, "La partida empieza");
		sala.PressHere(0, X);
		VA(empieza() == "Desde donde vas" && ForjaEnLinea::Ver().con_punto);
		sala.PressHere(0, X);
		VA(empieza() == "Desde el principio");
		sala.PressHere(0, X);
		Baja(sala, "Empezar");
		sala.PressHere(0, X);
		VA(s_pantalla.sub.find("justo donde vas") != std::string::npos);
		s_cabe = false;
		VA(sala.PressHere(0, X) == RoomHere::Changed && sala.Visible() && s_pantalla.sub == "no cabe"); // the room as it was, and the game too
		VA(ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Sala && ForjaEnLinea::Ver().con_punto);
		s_cabe = true;
		Baja(sala, "Empezar");
		sala.PressHere(0, X);
		VA(sala.PressHere(0, X) == RoomHere::Start && s_puntos == 1);
		sala.EndHere();
		ForjaReabrir::Partida p, q;
		VA(ForjaEnLinea::Suspender(p.pase) && p.pase.con_punto == 1 && p.pase.con_tarjeta == 1);
		p.juego = juego.path, p.estado = "/data/ForjaSX2/sala-punto.p2s";
		VA(ForjaReabrir::Guarda(kPrueba, p, FORJA_BUILD_NUMBER, 1000));
		std::this_thread::sleep_for(ms(500));
		ForjaEnLinea::Casa casa;
		ForjaSala::MiCasa(1, casa);
		VA(ForjaReabrir::Toma(kPrueba, q, FORJA_BUILD_NUMBER, 1003) && q.estado == p.estado && ForjaEnLinea::Reanudar(q.pase, casa));
		VA(ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Repartiendo && ForjaEnLinea::Ver().con_punto);
		VA(Hasta(8000, [] { return ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Empezando; }));
		VA(Juega(200) == 200);
		VA(Fin(otro) == 0);
		ForjaEnLinea::Salir();

		OnlineRoom abierta; // and never in a room that strangers can enter
		abierta.OpenHere(juego);
		VA(Hasta(3000, [&] { abierta.TickHere(); return Dice("Crear una sala abierta para todos"); }));
		Baja(abierta, "Crear una sala abierta para todos");
		abierta.PressHere(0, X);
		VA(Hasta(5000, [&] { abierta.TickHere(); return Dice("La partida empieza"); }));
		Baja(abierta, "La partida empieza");
		abierta.PressHere(0, X);
		VA(empieza() == "Desde el principio" && !ForjaEnLinea::Ver().con_punto);
		ForjaEnLinea::ConPunto(true);
		VA(!ForjaEnLinea::Ver().con_punto);
		abierta.EndHere();
		s_reparte = false;
		PreparaRed();
	}
	{ // 702: with two BIOS, the room made from the library asks which one; what the player chose in the settings, or a match of another day, doesn't
		ForjaSala::s_tiene.push_back({9, "Europe v1.60", "/b/eur.bin"});
		ForjaSettings::Values ajustes;
		OnlineRoom::UseBios(ajustes);
		const auto crea = [&](OnlineRoom& sala) {
			sala.Create({juego});
			sala.Press(0, X, {juego});
			VA(s_pantalla.titulo == "¿Quién puede entrar?" && Foco() == "Solo con código");
			sala.Press(0, X, {juego});
		};
		const auto casa = [] { return ForjaSala::s_la_suya; };
		OnlineRoom sala;
		crea(sala);
		VA(s_pantalla.titulo == "¿Con qué BIOS juegan?" && s_pantalla.filas.size() == 2 && Foco() == "Japan v2.20" && s_pantalla.filas[0].value == "La de jugar");
		VA(s_pantalla.filas[1].help == "eur.bin" && s_pantalla.filas[1].value.empty());
		sala.Press(0, O, {juego}); // the page before, where it was
		VA(Foco() == "Solo con código");
		sala.Press(0, X, {juego});
		sala.Press(ORBIS_PAD_BUTTON_DOWN, 0, {juego});
		sala.Press(0, X, {juego});
		VA(ForjaEnLinea::Ver().anfitrion && casa() == 9);
		ForjaEnLinea::Salir();
		std::snprintf(ajustes.bios_play, sizeof(ajustes.bios_play), "eur.bin"); // plays with the European: that one is under the focus
		OnlineRoom::UseBios(ajustes);
		VA(EmuConfig.BaseFilenames.Bios == "eur.bin");
		OnlineRoom otra;
		crea(otra);
		VA(Foco() == "Europe v1.60" && s_pantalla.filas[1].value == "La de jugar");
		otra.Press(0, O, {juego});
		otra.Press(0, O, {juego});
		for (const char* cual : {"usa.bin", "eur.bin", "no-esta.bin"}) // the rooms' own one; a file that isn't there asks again
		{
			std::snprintf(ajustes.bios_rooms, sizeof(ajustes.bios_rooms), "%s", cual);
			OnlineRoom::UseBios(ajustes);
			OnlineRoom fija;
			crea(fija);
			if (*cual == 'n')
			{
				VA(s_pantalla.titulo == "¿Con qué BIOS juegan?" && ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Cerrado);
				continue;
			}
			VA(ForjaEnLinea::Ver().anfitrion && casa() == (*cual == 'u' ? 7u : 9u));
			ForjaEnLinea::Salir();
		}
		std::snprintf(ajustes.bios_rooms, sizeof(ajustes.bios_rooms), "%s", ForjaSettings::SameBios); // never asks
		OnlineRoom::UseBios(ajustes);
		OnlineRoom misma;
		crea(misma);
		VA(ForjaEnLinea::Ver().anfitrion);
		ForjaEnLinea::Salir();
		ajustes = {};
		OnlineRoom::UseBios(ajustes);
		OnlineRoom desde; // from the game: the one that is running
		desde.OpenHere(juego);
		Baja(desde, "Crear una sala con código");
		desde.PressHere(0, X);
		VA(ForjaEnLinea::Ver().anfitrion && casa() == 7);
		desde.EndHere();
		ForjaSala::s_tiene.pop_back();
	}
	{ // 679: the match of another day, from the library: the same room, with its card and from where it was; 675: who was in it calls it with its ticket
		s_reparte = true;
		PreparaRed();
		ForjaVolver::Recuerdo& r = ForjaVolver::s_partida;
		r.juego = ForjaSala::Ficha(juego.serial, juego.crc, juego.name, juego.path);
		r.archivo = juego.path, r.nombres[0] = "Ana", r.nombres[1] = "Beto", r.con_tarjeta = true, r.billete.secreto = 0x123456;
		OnlineRoom::PublishMatches();
		VA(s_online_more == 0);
		ForjaVolver::s_hay_partida = true;
		OnlineRoom::PublishMatches();
		VA(s_online_more == 2 && s_saved_gs == "Seguir la partida del 31/12 con Beto" && s_saved_help_gs.find("Pelea") == 0);
		OnlineRoom sala;
		VA(!sala.GoOn(r, {}) && !sala.Visible()); // its game isn't here
		VA(sala.GoOn(r, {juego}) && sala.Visible());
		VA(Hasta(5000, [&] { std::string path; sala.Starts({juego}, path); return !ForjaEnLinea::Ver().codigo.empty() && Dice("La partida empieza"); }));
		v = ForjaEnLinea::Ver();
		VA(v.con_punto && v.con_tarjeta && v.lugares == 2 && ForjaSala::s_mi_punto == ForjaVolver::kPunto);
		VA(std::any_of(s_pantalla.filas.begin(), s_pantalla.filas.end(), [](const ImportRow& f) { return f.value == "Donde la dejaron el 31/12"; }));
		VA(ForjaEnLinea::MiSecreto() == 0x123456);
		ForjaEnLinea::Salir();
		ForjaVolver::Recuerdo b = r;
		const uint8_t ip[4] = {127, 0, 0, 1};
		std::memcpy(b.billete.ip, ip, 4);
		b.billete.puerto = 41021, b.billete.id = 9, b.yo = 1;
		OnlineRoom otra;
		otra.Return(b);
		VA(otra.Visible() && ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Llamando);
		ForjaEnLinea::Salir();
		s_reparte = false;
		PreparaRed();
	}
	{ // closed by hand, and another one afterwards
		OnlineRoom sala;
		sala.OpenHere(juego);
		Baja(sala, "Crear una sala con código");
		sala.PressHere(0, X);
		VA(Hasta(5000, [&] { sala.TickHere(); return Dice("Cerrar la sala"); }));
		Baja(sala, "Cerrar la sala");
		sala.PressHere(0, X);
		VA(!sala.Visible() && ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Cerrado);
		sala.OpenHere(juego);
		VA(Dice("Crear una sala con código"));
		sala.PressHere(0, O);
		VA(!sala.Visible());
		sala.EndHere();
	}
	{ // 658: into a friend's, with a wrong code and with a good one; and the library afterwards
		unlink(ForjaReabrir::kDestino);
		OnlineRoom sala;
		sala.OpenHere(juego);
		Baja(sala, "Entrar en la sala de un amigo");
		sala.PressHere(0, X);
		VA(s_pantalla.sub == "Este juego se cierra. Lo que no guardaste se pierde" && Foco() == "Escribir el código");
		s_escrito = "ABCD";
		sala.PressHere(0, X);
		VA(sala.TickHere() == RoomHere::Changed && s_pantalla.sub.find("motivo") == 0);
		const uint8_t ip[4] = {127, 0, 0, 1};
		const std::string codigo = ForjaEnLinea::HacerCodigo(ip, 41021, 0x123456);
		s_escrito = codigo;
		sala.PressHere(0, X);
		mkdir("/data", 0755), mkdir("/data/ForjaSX2", 0755); // only in the PC that tests
		VA(sala.TickHere() == RoomHere::GoTo);
		ForjaReabrir::Destino d;
		VA(ForjaReabrir::TomaDestino(ForjaReabrir::kDestino, d, std::time(nullptr)) && d.codigo == codigo);
		sala.EndHere();
		OnlineRoom biblioteca;
		biblioteca.GoIn(d, {juego});
		VA(biblioteca.Visible() && ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Llamando);
		ForjaEnLinea::Salir();
	}
	{ // 645 and 658: into a friend's with the short code, written in the game: a wrong one doesn't close anything; the library asks and calls
		{
			std::lock_guard candado(s_llave);
			const uint8_t ip[4] = {127, 0, 0, 1};
			s_codigo_otra = ForjaEnLinea::HacerCodigo(ip, 41021, 0x123456), s_pedidos.clear();
		}
		OnlineRoom sala;
		sala.OpenHere(juego);
		Baja(sala, "Entrar en la sala de un amigo");
		sala.PressHere(0, X);
		s_escrito = "zzzzz";
		sala.PressHere(0, X);
		VA(sala.TickHere() == RoomHere::Changed && s_pantalla.titulo == "Buscando la sala...");
		sala.PressHere(0, O); // they don't want to wait
		VA(s_pantalla.sub == "Este juego se cierra. Lo que no guardaste se pierde");
		sala.PressHere(0, X);
		VA(Hasta(4000, [&] { sala.TickHere(); return s_pantalla.sub == "corto: fallo"; }) && Dice("Escribir el código"));
		s_escrito = "k7m-2q";
		sala.PressHere(0, X);
		VA(Hasta(4000, [&] { return sala.TickHere() == RoomHere::GoTo; }));
		ForjaReabrir::Destino d;
		VA(ForjaReabrir::TomaDestino(ForjaReabrir::kDestino, d, std::time(nullptr)) && d.codigo == "K7M2Q" && d.id.empty());
		sala.EndHere();
		std::string path;
		OnlineRoom biblioteca;
		biblioteca.GoIn(d, {juego});
		VA(s_pantalla.titulo == "Buscando la sala...");
		VA(Hasta(8000, [&] { biblioteca.Starts({juego}, path); return ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Llamando; }));
		ForjaEnLinea::Salir();
	}
	{ // 645: a server without the short codes: the long one, as always
		ForjaAbiertas::Parar();
		ForjaAbiertas::Preparar(g, "https://txt.example.com/salas.txt");
		s_con_v2 = false;
		OnlineRoom sala;
		sala.OpenHere(juego);
		Baja(sala, "Crear una sala con código");
		sala.PressHere(0, X);
		VA(Hasta(9000, [&] { sala.TickHere(); sala.TextHere(); const std::string c = ForjaEnLinea::Ver().codigo; return !c.empty() && s_fila_ayuda.find(c) != std::string::npos; }));
		VA(Hasta(3000, [&] { sala.TickHere(); return s_pantalla.titulo == "Código:  " + ForjaEnLinea::Ver().codigo; }));
		sala.EndHere();
		s_con_v2 = true;
	}
	{ // 658: into one of the list, by its id
		const std::string sala_json = "{\"id\":\"K7M2Q9X4T1BD\",\"serie\":\"SLES-51511\",\"crc\":4660,\"megas\":100,\"lugares\":2,\"personas\":1,\"compilacion\":211,\"bios\":7,"
									  "\"jugando\":0,\"hace_s\":3,\"nombre\":\"Jugador 2\",\"bios_nombre\":\"\",\"pais\":\"EC\"}";
		const uint8_t ip[4] = {127, 0, 0, 1};
		std::string path;
		ForjaAbiertas::Parar(); // it's another process, that knows no list yet
		ForjaAbiertas::Preparar(g, "https://txt.example.com/salas.txt");
		{
			std::lock_guard candado(s_llave);
			s_otra_sala = sala_json, s_codigo_otra = ForjaEnLinea::HacerCodigo(ip, 41021, 0x123456), s_pedidos.clear();
		}
		OnlineRoom biblioteca;
		biblioteca.GoIn({{}, "K7M2Q9X4T1BD"}, {juego});
		VA(Hasta(8000, [&] { biblioteca.Starts({juego}, path); return ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Llamando; }) && Pidio("entrar"));
		ForjaEnLinea::Salir();
		OnlineRoom tarde;
		tarde.GoIn({{}, "K7M2Q9X4T1XX"}, {juego});
		VA(Hasta(20000, [&] { tarde.Starts({juego}, path); return s_pantalla.sub == "Esa sala ya no está en la lista"; }));
	}
	ForjaAbiertas::Parar();
	unlink(kPrueba);
	std::printf("%s: %d comprobaciones, %d mal\n", s_mal ? "MAL" : "TODO BIEN", s_miradas, s_mal);
	_exit(s_mal != 0);
}
