// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app): see ForjaSala.h.

#include "ForjaSala.h"

#include "CoverDownload.h"
#include "ForjaEnvio.h"
#include "ForjaLaboratorio.h"
#include "ForjaImportar.h"
#include "ForjaLang.h"
#include "ForjaTarjeta.h"
#include "ForjaVolver.h"
#include "UPnPPS4.h"

#include "DEV9/AdapterUtils.h"
#include "ForjaGameProfile.h"
#include "ForjaParejo.h"
#include "Config.h"
#include "common/Path.h"
#include "INISettingsInterface.h"
#include "ps2/BiosTools.h"
#include "ps4/core/ThreadAffinityPS4.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <orbis/UserService.h>
#include <pthread.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>

extern void ProbeLog(const char* format, ...);
bool Ps4ResolveHost(const char* host, u8 out_ip[4]); // AdapterUtilsPS4.cpp

namespace ForjaSala
{
	using ForjaEnLinea::Motivo;
	using ForjaEnLinea::Vista;

	static bool MiIp(uint8_t ip[4])
	{
		const auto address = AdapterUtils::GetAdapterIP(nullptr);
		if (!address)
			return false;
		std::memcpy(ip, address->bytes, 4);
		return true;
	}

	// The router is asked from loose threads, one thing at a time and in order.
	static std::mutex s_router;
	static std::atomic<unsigned> s_salas{0};
	static bool s_mapeado = false; // the router has the port open, whether or not it leads anywhere

	static void CerrarPuerto(uint16_t puerto)
	{
		std::thread([puerto, esta = s_salas.load()] {
			pthread_setname_np(pthread_self(), "Forja router");
			PS4ThreadAffinity::PinCurrentThreadToHelpers("en linea router");
			const std::lock_guard uno(s_router);
			if (s_salas == esta && s_mapeado) // otherwise another room is using it already
				s_mapeado = false, UPnP::UnmapUdpPort(puerto);
		}).detach();
	}

	static void AbrirPuerto(uint16_t puerto)
	{
		std::thread([puerto, esta = ++s_salas] {
			pthread_setname_np(pthread_self(), "Forja router");
			PS4ThreadAffinity::PinCurrentThreadToHelpers("en linea router");
			const std::lock_guard uno(s_router);
			uint8_t ip[4];
			char text[20] = {};
			if (MiIp(ip))
				std::snprintf(text, sizeof(text), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
			const UPnP::MapResult r = text[0] ? UPnP::MapUdpPort(puerto, text) : UPnP::MapResult{};
			s_mapeado |= r.mapped;
			// A router whose own address is another house's network (the company's) opens a door that leads nowhere.
			const bool useful = r.mapped && (r.externalIP.empty() || !UPnP::IsUnreachableFromInternet(r.externalIP));
			ProbeLog("En linea: the router %s\n", useful ? "opened the port" : r.mapped ? "opened the port, but its address can't be reached from outside" :
			                                                                             "didn't open the port");
			if (s_salas == esta)
				ForjaEnLinea::PuertoAbierto(useful);
		}).detach();
	}

	// "Salas abiertas": the server's address isn't in the program. It's a line of the project's page, that can change or be left empty.
	static constexpr const char* kDonde = "https://raw.githubusercontent.com/josephguerra562-ux/forja-sx2/main/ps4/online/salas.txt";
	static constexpr const char* kMio = "/data/ForjaSX2/en-linea.ini";
	static ForjaAbiertas::Mio s_mio; // the library's thread
	static std::atomic<bool> s_avisos{true}; // 646 in the app: its copy for the menu's drawing
	static bool s_cortos = true, s_sin_avisos = false; // 645 and 646: without their files
	static std::unique_ptr<PS4CoverHttp::Session> s_sesion; // the one of that server

	static bool Pedir(const std::string& url, const std::string* post, int& http, std::string& cuerpo, size_t maximo)
	{
		if (!s_sesion)
			s_sesion = std::make_unique<PS4CoverHttp::Session>("ForjaSX2", 6);
		std::vector<unsigned char> bytes;
		const bool bien = s_sesion->Ask(url, post, http, bytes, maximo);
		cuerpo.assign(bytes.begin(), bytes.end());
		std::fill(bytes.begin(), bytes.end(), 0); // it can have a room's code
		return bien;
	}

	// The lab's own server (servidor_salas/local.mjs, in the PC): only a build made at home, on a PS4 with the lab's folder.
	static bool DePrueba(std::string& base)
	{
		if (FORJA_BUILD_CASA == 0 || !ForjaLab::FolderExists())
			return false;
		std::FILE* const f = std::fopen((std::string(ForjaLab::Folder) + "/salas.txt").c_str(), "rb");
		if (!f)
			return false;
		char texto[1024];
		const size_t n = std::fread(texto, 1, sizeof(texto), f);
		std::fclose(f);
		return ForjaAbiertas::LeerDireccion({texto, n}, true, base);
	}

	static void PrepararAbiertas()
	{
		uint32_t azar = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count() * 2654435761ull >> 13);
		if (std::FILE* const f = std::fopen("/dev/urandom", "rb"))
		{
			if (std::fread(&azar, sizeof(azar), 1, f) != 1)
				azar ^= 0x5bd1e995;
			std::fclose(f);
		}
		s_mio = ForjaAbiertas::LeerMio(kMio, azar);
		if (!s_mio.guardado && !ForjaAbiertas::GuardarMio(kMio, s_mio)) // the same number from the first day
			ProbeLog("En linea: %s could not be written\n", kMio);
		g_forja_bios_sister = s_mio.hermana;
		s_avisos = s_mio.avisos;
		s_cortos = access("/data/ForjaSX2/vm-salas-corto-no", F_OK) != 0;
		s_sin_avisos = access("/data/ForjaSX2/vm-salas-aviso-no", F_OK) == 0;
		ForjaAbiertas::Ganchos g;
		g.pedir = Pedir;
		g.soltar = [] { s_sesion.reset(); };
		g.registro = [](const char* line) { ProbeLog("%s\n", line); };
		g.hilo = [] {
			pthread_setname_np(pthread_self(), "Forja salas");
			PS4ThreadAffinity::PinCurrentThreadToSpareTime("salas abiertas"); // 646 in the app: it asks with a game running too
		};
		g.de_prueba = DePrueba;
		g.bios = MisBios;
		g.avisadas = "/data/ForjaSX2/salas-avisadas.txt";
		g.vuelta = [](const std::string& codigo) {
			ProbeLog("En linea: a guest asks to be called: %s\n", ForjaEnLinea::Vuelta(codigo) ? "calling" : "not of this room");
		};
		ForjaAbiertas::Preparar(g, kDonde);
	}

	// 653 in the app: the card that this player has in the first slot for that game; empty: none.
	static std::string CualTarjeta(const std::string& serie, uint32_t crc)
	{
		std::string cual = "Mcd001.ps2";
		bool puesta = true;
		INISettingsInterface suyos(ForjaGameProfile::PlayerPath(serie, crc));
		if (suyos.Load())
		{
			suyos.GetStringValue("MemoryCards", "Slot1_Filename", &cual);
			suyos.GetBoolValue("MemoryCards", "Slot1_Enable", &puesta);
		}
		return puesta ? cual : std::string();
	}

	constexpr const char* kPuntoAjeno = "/data/ForjaSX2/sala-punto-recibido.p2s"; // 672 in the app
	static std::string s_mi_punto, s_punto;

	static bool LeePunto(std::vector<uint8_t>& datos)
	{
		std::FILE* const f = s_mi_punto.empty() ? nullptr : std::fopen(s_mi_punto.c_str(), "rb");
		if (!f)
			return false;
		std::fseek(f, 0, SEEK_END);
		const long n = std::ftell(f);
		std::fseek(f, 0, SEEK_SET);
		bool bien = n > 0 && static_cast<size_t>(n) <= ForjaEnvio::Tope(ForjaEnvio::Tipo::Estado);
		if (bien)
		{
			datos.resize(static_cast<size_t>(n));
			bien = std::fread(datos.data(), 1, datos.size(), f) == datos.size();
		}
		std::fclose(f);
		return bien;
	}

	static bool Piezas(const ForjaEnLinea::Juego& juego, std::vector<ForjaEnvio::Pieza>& piezas)
	{
		const Vista v = ForjaEnLinea::Ver();
		ForjaEnvio::Pieza una;
		una.nombre = "tarjeta"; // its file's name is this player's
		if (v.con_tarjeta && ForjaTarjeta::Lee(CualTarjeta(juego.serie, juego.crc), una.datos))
			piezas.push_back(std::move(una));
		if (v.con_punto)
		{
			una = {ForjaEnvio::Tipo::Estado, "punto", {}};
			if (!LeePunto(una.datos))
				return false;
			piezas.push_back(std::move(una));
		}
		return !piezas.empty();
	}

	static bool GuardaPunto(const std::vector<uint8_t>& datos)
	{
		std::FILE* const f = std::fopen(kPuntoAjeno, "wb");
		bool bien = f && std::fwrite(datos.data(), 1, datos.size(), f) == datos.size();
		if (f)
			bien &= std::fclose(f) == 0;
		if (!bien)
			unlink(kPuntoAjeno);
		return bien;
	}

	void MiPunto(const std::string& archivo) { s_mi_punto = archivo; }
	const std::string& Punto() { return s_punto; }

	void OlvidaPunto()
	{
		if (s_punto == kPuntoAjeno)
			unlink(kPuntoAjeno);
		s_punto.clear();
	}

	static std::string s_mia_de_invitado; // 677 in the app: this guest's copy: of which game, and of what day

	static std::string DeQueDia(const std::string& titulo, uint32_t fecha)
	{
		const std::time_t t = fecha ? static_cast<std::time_t>(fecha) : std::time(nullptr);
		std::tm local{};
		localtime_r(&t, &local);
		char dia[16];
		std::strftime(dia, sizeof(dia), "%d-%m-%Y", &local);
		return titulo.substr(0, 40) + " " + dia;
	}

	bool TarjetaDeVuelta(const std::vector<uint8_t>& imagen)
	{
		const std::string serie = s_mia_de_invitado.substr(0, s_mia_de_invitado.find('\n'));
		return !s_mia_de_invitado.empty() && ForjaTarjeta::DelInvitado(serie, imagen, s_mia_de_invitado.substr(serie.size() + 1)) == ForjaParejo::g_tarjeta;
	}

	std::string Tarjeta(const std::string& serie, uint32_t crc, const std::string& titulo)
	{
		ForjaEnvio::Paquete paquete;
		s_punto.clear();
		const std::string cual = DeQueDia(titulo, ForjaEnLinea::Ver().fecha);
		s_mia_de_invitado = serie + "\n" + cual;
		if (ForjaEnLinea::Ver().vuelvo) // 676 in the app: the host's comes with the match's point, once the game is open
		{
			mkdir(ForjaImportar::CardsFolder, 0777);
			mkdir(ForjaTarjeta::kCarpeta, 0777);
			return ForjaEnLinea::Ver().con_tarjeta ? ForjaTarjeta::DeInvitado(serie, cual) : std::string();
		}
		if (!ForjaEnLinea::Reparto(paquete))
		{
			ProbeLog("Card in linea: this match has none\n");
			return {};
		}
		std::string copia;
		std::vector<ForjaEnvio::Pieza> piezas;
		const Vista v = ForjaEnLinea::Ver();
		if (v.anfitrion)
		{
			for (const ForjaEnvio::Ficha& f : paquete.fichas)
				if (f.tipo == static_cast<uint8_t>(ForjaEnvio::Tipo::Tarjeta))
					copia = ForjaTarjeta::DelAnfitrion(CualTarjeta(serie, crc), serie, f.suma);
				else
					s_punto = s_mi_punto;
		}
		else if (ForjaEnvio::Abre(std::move(paquete), piezas))
		{
			for (const ForjaEnvio::Pieza& p : piezas)
				if (p.tipo == ForjaEnvio::Tipo::Tarjeta)
					copia = ForjaTarjeta::DelInvitado(serie, p.datos, cual);
				else if (GuardaPunto(p.datos))
					s_punto = kPuntoAjeno;
		}
		if (v.con_tarjeta)
			ProbeLog("Card in linea: %s\n", copia.empty() ? "it could not be written here" : copia.c_str());
		if (v.con_punto)
			ProbeLog("Punto comun (672 in the app): %s\n", s_punto.empty() ? "it could not be written here" : s_punto.c_str());
		return copia;
	}

	void DevuelveTarjeta(bool cerrada)
	{
		using ForjaTarjeta::Vuelta;
		// Without 677 nothing is put in the card while the game is open: then what was saved goes in whole, as in 652
		const Vuelta vuelta = ForjaTarjeta::Devuelve(cerrada || access(ForjaVolver::kApagado, F_OK) == 0);
		if (vuelta != Vuelta::Aparte && vuelta != Vuelta::AMedias && vuelta != Vuelta::Fallo)
			return;
		if (std::FILE* const f = std::fopen("/data/ForjaSX2/ultimo-error.txt", "w"))
		{
			std::fprintf(f, "forja-en-linea:%s\n", vuelta == Vuelta::Fallo ?
				ForjaLang::T("Lo que guardaron en línea todavía no está en tu memory card: libera espacio en la PS4 y abre Forja otra vez") :
				vuelta == Vuelta::AMedias ? ForjaLang::T("Forja se cerró mientras el juego guardaba: en tu memory card está lo anterior, y lo último quedó aparte, en Importar una partida") :
				ForjaLang::T("Tu memory card cambió durante la partida: lo que guardaron en línea quedó aparte, en Importar una partida"));
			std::fclose(f);
		}
	}

	std::string AlQuedarSolo(const Vista& v)
	{
		if (ForjaParejo::g_tarjeta.empty())
			return ForjaLang::T("No hay memory card: lo que juegues ahora no se guarda.");
		return v.anfitrion ? ForjaLang::T("Lo que guardes sigue yendo a tu memory card.") :
		                     ForjaLang::T("Lo que guardes queda en una copia aparte: la verás en Importar una partida.");
	}

	void Preparar(void (*frenar)(uint32_t), bool (*esperando)(uint32_t, int))
	{
		ForjaEnLinea::Ganchos g;
		g.resolver = [](const char* name, uint8_t ip[4]) { return Ps4ResolveHost(name, ip); };
		g.mi_ip = MiIp;
		g.registro = [](const char* line) { ProbeLog("%s\n", line); };
		g.abrir_puerto = AbrirPuerto;
		g.cerrar_puerto = CerrarPuerto;
		g.frenar = frenar;
		g.esperando = esperando;
		g.hilo = [] {
			pthread_setname_np(pthread_self(), "Forja en linea");
			PS4ThreadAffinity::PinCurrentThreadToHelpers("en linea");
		};
		if (access("/data/ForjaSX2/vm-linea-tarjeta-no", F_OK) != 0) // 653 in the app
			g.piezas = Piezas;
		g.piezas_vuelta = [](const ForjaEnLinea::Juego&, std::vector<ForjaEnvio::Pieza>& piezas) { // 675 in the app
			const std::string& tarjeta = ForjaParejo::g_tarjeta;
			return ForjaVolver::PiezasPunto(ForjaVolver::kPunto, tarjeta.empty() ? tarjeta : Path::Combine(EmuFolders::MemoryCards, tarjeta), piezas);
		};
		ForjaEnLinea::Preparar(g);
		PrepararAbiertas();
	}

	static std::mutex s_bios_llave;
	static std::vector<ForjaAbiertas::MiBios> s_bios;
	static bool s_bios_vistas = false;

	void MirarBios()
	{
		static bool vistas = false; // the library's thread
		if (std::exchange(vistas, true))
			return;
		std::thread([] {
			pthread_setname_np(pthread_self(), "Forja BIOS");
			PS4ThreadAffinity::PinCurrentThreadToHelpers("en linea BIOS");
			std::vector<ForjaAbiertas::MiBios> todas;
			for (ForjaBios& una : ForjaBiosAll())
			{
				ProbeLog("En linea: BIOS %s, sum %08X%s\n", una.name.c_str(), una.sum, g_forja_bios_sister ? " (without its region)" : "");
				todas.push_back({una.sum, std::move(una.name), std::move(una.path)});
			}
			const std::lock_guard candado(s_bios_llave);
			s_bios = std::move(todas);
			s_bios_vistas = true;
		}).detach();
	}

	bool MisBios(std::vector<ForjaAbiertas::MiBios>& bios)
	{
		const std::lock_guard candado(s_bios_llave);
		bios = s_bios;
		return s_bios_vistas;
	}

	void BiosDeSiempre() { g_forja_bios_room.clear(); }

	bool UnaBios(const std::string& archivo, ForjaAbiertas::MiBios& bios)
	{
		if (archivo.empty() || archivo.find('/') != std::string::npos)
			return false;
		bios.archivo = Path::Combine(EmuFolders::Bios, archivo);
		return ForjaBiosLook(bios.suma, bios.nombre, bios.archivo);
	}

	bool MiCasa(int usuario, ForjaEnLinea::Casa& casa, const ForjaAbiertas::MiBios* con)
	{
		casa.compilacion = static_cast<uint16_t>(FORJA_BUILD_NUMBER);
		std::string bios;
		BiosDeSiempre();
		if (con)
		{
			casa.bios = con->suma;
			bios = con->nombre;
			g_forja_bios_room = con->archivo;
		}
		else if (!ForjaBiosLook(casa.bios, bios))
			return false;
		std::snprintf(casa.bios_nombre, sizeof(casa.bios_nombre), "%s", bios.c_str());
		char name[32] = {};
		if (!s_mio.nombre.empty())
			casa.nombre = s_mio.nombre;
		else if (sceUserServiceGetUserName(usuario, name, sizeof(name)) == 0)
			casa.nombre = name;
		return true;
	}

	std::string Nombre(const Vista& v, int lugar)
	{
		if (lugar < 0 || lugar >= ForjaEnLinea::kLugares)
			return ForjaLang::T("el otro jugador");
		const std::string nombre = EnPantalla(v.persona[lugar].nombre);
		return !nombre.empty() ? nombre : ForjaLang::F(ForjaLang::TF("Jugador %d"), lugar + 1);
	}

	std::string Titulo(const Vista& v) { return ForjaAbiertas::Limpia(v.juego.titulo, sizeof(v.juego.titulo) - 1); }

	std::string NombreEnLinea()
	{
		return !s_mio.nombre.empty() ? s_mio.nombre : ForjaLang::F("Jugador %04d", s_mio.numero);
	}

	std::string EnPantalla(const std::string& nombre)
	{
		std::string limpio = ForjaAbiertas::Limpia(nombre, ForjaAbiertas::kNombre); // a stranger's
		int numero = 0, fin = 0;
		if (std::sscanf(limpio.c_str(), "Jugador %4d%n", &numero, &fin) == 1 && static_cast<size_t>(fin) == limpio.size() && numero >= 1000)
			return ForjaLang::F(ForjaLang::TF("Jugador %d"), numero);
		return limpio;
	}

	bool PonNombre(const std::string& nombre)
	{
		const std::string era = std::exchange(s_mio.nombre, std::string());
		if (const std::string limpio = ForjaAbiertas::Limpia(nombre, ForjaAbiertas::kNombre);
			limpio != NombreEnLinea() && limpio != EnPantalla(NombreEnLinea()))
			s_mio.nombre = limpio;
		if (s_mio.nombre == era)
			return true;
		return ForjaAbiertas::GuardarMio(kMio, s_mio);
	}

	bool Avisado(bool abre) { return s_mio.avisado >= (abre ? 2 : 1); }

	void YaAvisado(bool abre)
	{
		s_mio.avisado = std::max(s_mio.avisado, abre ? 2 : 1);
		if (!ForjaAbiertas::GuardarMio(kMio, s_mio))
			ProbeLog("En linea: %s could not be written\n", kMio);
	}

	std::string PorQue(ForjaAbiertas::Fallo fallo)
	{
		using ForjaAbiertas::Fallo;
		using ForjaLang::T;
		switch (fallo)
		{
			case Fallo::Ninguno: return {};
			case Fallo::SinServidor: return T("Las salas abiertas todavía no están disponibles. Con un código sí se puede jugar");
			case Fallo::Despacio: return T("Demasiados intentos seguidos: espera unos minutos");
			case Fallo::OtraDireccion: return T("Tu internet sale por varias direcciones: esta sala solo vale con código");
			case Fallo::NoEsta: return T("Esa sala ya se cerró");
			case Fallo::Llena: return T("Esa sala ya está llena.");
			case Fallo::YaEmpezo: return T("Esa partida ya empezó.");
			case Fallo::OtraVersion: return T("La sala usa otra versión de Forja: tengan todos la misma.");
			case Fallo::YaTienesDos: return T("Desde tu casa ya hay dos salas abiertas: esta solo vale con código");
			case Fallo::Lleno: return T("Ahora hay demasiadas salas abiertas: prueba en un rato");
			default: return T("La lista de salas no contesta. Con un código sí se puede jugar");
		}
	}

	std::string PorQueNo(const ForjaAbiertas::Fila& fila)
	{
		using ForjaAbiertas::Puede;
		using ForjaLang::F;
		using ForjaLang::T;
		using ForjaLang::TF;
		switch (fila.puede)
		{
			case Puede::Si: return T("Puedes entrar");
			case Puede::YaEmpezo: return T("Ya empezó");
			case Puede::Llena: return T("Llena");
			case Puede::SinJuego: return F(TF("No tienes ese juego (%s)"), fila.sala.serie.c_str());
			case Puede::OtraCopia: return F(TF("Tu copia es de otra región o versión: piden la %s"), fila.sala.serie.c_str());
			case Puede::OtraVersion: return T("Usa otra versión de Forja");
			default:
				return fila.sala.bios_nombre.empty() ? std::string(T("No tienen la misma BIOS de PS2: todos necesitan la misma.")) :
				                                       F(TF("Usa la BIOS %s y tú tienes otra"), fila.sala.bios_nombre.c_str());
		}
	}

	bool HayCortos() { return s_cortos; }

	void Invitar(const Vista& v, bool abierta)
	{
		if (!s_cortos || !v.anfitrion)
			return;
		const bool espera = v.estado == ForjaEnLinea::Estado::Sala && !v.solo_casa; // of a code that is only good at home, the server can't say anything
		ForjaAbiertas::Invitar(espera ? v.codigo : std::string(), abierta);
	}

	std::string PorQueCorto(ForjaAbiertas::Fallo fallo)
	{
		using ForjaAbiertas::Fallo;
		using ForjaLang::T;
		switch (fallo)
		{
			case Fallo::NoEsta: return T("Ese código no existe o la sala ya se cerró. Revisa las letras");
			case Fallo::Despacio: return T("Demasiados intentos seguidos: espera unos minutos");
			default: return T("El código corto no se pudo buscar. Pídele a tu amigo el largo, que le sale en la sala");
		}
	}

	bool ConAvisos() { return s_avisos; }

	bool PonAvisos(bool si)
	{
		s_avisos = s_mio.avisos = si;
		return ForjaAbiertas::GuardarMio(kMio, s_mio);
	}

	void Avisar(std::vector<ForjaAbiertas::MiJuego>&& juegos)
	{
		if (s_sin_avisos || !s_avisos || juegos.empty())
		{
			ForjaAbiertas::Avisar(false);
			return;
		}
		MirarBios();
		ForjaAbiertas::Yo yo;
		yo.compilacion = FORJA_BUILD_NUMBER;
		yo.juegos = std::move(juegos);
		ForjaAbiertas::Avisar(true, yo);
	}

	bool DiAviso(bool jugando)
	{
		using ForjaLang::F;
		using ForjaLang::TF;
		ForjaAbiertas::Aviso a;
		if (!ForjaAbiertas::VerAviso(a))
			return false;
		const std::string quien = EnPantalla(a.nombre), donde = jugando ? ForjaLang::T("L3+R3 para ver la lista") : ForjaLang::T("Entra en En línea > Salas abiertas");
		ForjaNotify((a.cuantas > 1 ? F(TF("Abrieron %d salas de juegos que tienes"), a.cuantas) :
						F(TF("%s abrió una sala de %s"), quien.empty() ? "?" : quien.c_str(), a.titulo.c_str())) + ". " + donde,
			"new open rooms of games that are here");
		return true;
	}

	std::string PorQue(const Vista& v)
	{
		using ForjaLang::F;
		using ForjaLang::T;
		using ForjaLang::TF;
		const std::string quien = Nombre(v, v.de_quien);
		switch (v.motivo)
		{
			case Motivo::SinRed: return T("La PS4 no tiene conexión a la red.");
			case Motivo::CodigoMal: return T("Ese código no es de una sala. Revisa las letras.");
			case Motivo::OtraVersion: return T("La sala usa otra versión de Forja: tengan todos la misma.");
			case Motivo::SalaLlena: return T("Esa sala ya está llena.");
			case Motivo::YaEmpezo: // with the game running, it was playing and the others didn't wait
				return v.estado == ForjaEnLinea::Estado::Solo ? T("Los demás siguieron la partida sin ti.") : T("Esa partida ya empezó.");
			case Motivo::SeFueLaSala: return T("La sala se cerró: quien la creó salió o perdió la conexión.");
			case Motivo::SeFueElOtro: return F(TF("%s salió o perdió la conexión."), quien.c_str());
			case Motivo::OtrosAjustes: return F(TF("El juego de %s quedó con otros ajustes de velocidad. Reinicien Forja y prueben otra vez."), quien.c_str());
			case Motivo::OtraBios:
			{
				const std::string suya(v.su_bios, strnlen(v.su_bios, sizeof(v.su_bios)));
				return ForjaAbiertas::EsBios(suya) ? F(TF("La sala usa la BIOS %s y tú tienes otra: todos necesitan la misma."), suya.c_str()) :
				                                     std::string(T("No tienen la misma BIOS de PS2: todos necesitan la misma."));
			}
			case Motivo::OtroDisco: return F(TF("La copia del juego de %s es distinta: usen todos el mismo archivo."), quien.c_str());
			case Motivo::OtraMemoria: return F(TF("El juego de %s abrió en otro modo de memoria. Reinicien Forja y prueben otra vez."), quien.c_str());
			case Motivo::SinPunto: return T("No se pudo seguir desde donde iba la partida. Creen otra sala y empiecen desde el principio.");
			case Motivo::OtraTarjeta: return T("La memory card no quedó igual en todas las consolas. Creen otra sala y prueben otra vez.");
			case Motivo::OtroIdioma: return F(TF("El juego de %s quedó en otro idioma."), quien.c_str());
			case Motivo::TardoMucho: return F(TF("%s tardó demasiado en abrir el juego."), quien.c_str());
			case Motivo::TeSacaron: return T("Quien creó la sala te sacó.");
			case Motivo::SinJuego: return T("Saliste de la sala: hace falta tener el juego.");
			case Motivo::SeSepararon: return T("Las partidas dejaron de ser iguales: vuelvan a la biblioteca y creen otra sala, todos con el mismo archivo del juego.");
			default: return T("Saliste de la sala.");
		}
	}

	uint32_t Megas(const std::string& archivo)
	{
		struct stat info{};
		return stat(archivo.c_str(), &info) == 0 ? static_cast<uint32_t>(info.st_size >> 20) : 0;
	}

	ForjaEnLinea::Juego Ficha(const std::string& serie, uint32_t crc, const std::string& titulo, const std::string& archivo)
	{
		ForjaEnLinea::Juego j;
		std::snprintf(j.serie, sizeof(j.serie), "%s", serie.c_str());
		j.crc = crc;
		j.megas = Megas(archivo);
		size_t n = std::min(titulo.size(), sizeof(j.titulo) - 1);
		while (n < titulo.size() && n > 0 && (static_cast<unsigned char>(titulo[n]) & 0xc0) == 0x80) // not half a letter
			n--;
		std::memcpy(j.titulo, titulo.data(), n);
		return j;
	}
} // namespace ForjaSala
