// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (569 in the app): see ForjaSala.h.

#include "ForjaSala.h"

#include "ForjaLang.h"
#include "UPnPPS4.h"

#include "DEV9/AdapterUtils.h"
#include "ps2/BiosTools.h"
#include "ps4/core/ThreadAffinityPS4.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <orbis/UserService.h>
#include <pthread.h>
#include <sys/stat.h>
#include <thread>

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
		ForjaEnLinea::Preparar(g);
	}

	bool MiCasa(int usuario, ForjaEnLinea::Casa& casa)
	{
		casa.compilacion = static_cast<uint16_t>(FORJA_BUILD_NUMBER);
		std::string bios;
		if (!ForjaBiosLook(casa.bios, bios))
			return false;
		std::snprintf(casa.bios_nombre, sizeof(casa.bios_nombre), "%s", bios.c_str());
		char name[32] = {};
		if (sceUserServiceGetUserName(usuario, name, sizeof(name)) == 0)
			casa.nombre = name;
		return true;
	}

	std::string Nombre(const Vista& v, int lugar)
	{
		if (lugar < 0 || lugar >= ForjaEnLinea::kLugares)
			return ForjaLang::T("el otro jugador");
		return v.persona[lugar].nombre[0] ? std::string(v.persona[lugar].nombre) : ForjaLang::F(ForjaLang::TF("Jugador %d"), lugar + 1);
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
				return v.su_bios[0] ? F(TF("La sala usa la BIOS %s y tú tienes otra: todos necesitan la misma."), v.su_bios) :
				                      std::string(T("No tienen la misma BIOS de PS2: todos necesitan la misma."));
			case Motivo::OtroDisco: return F(TF("La copia del juego de %s es distinta: usen todos el mismo archivo."), quien.c_str());
			case Motivo::OtraMemoria: return F(TF("El juego de %s abrió en otro modo de memoria. Reinicien Forja y prueben otra vez."), quien.c_str());
			case Motivo::OtroIdioma: return F(TF("El juego de %s quedó en otro idioma."), quien.c_str());
			case Motivo::TardoMucho: return F(TF("%s tardó demasiado en abrir el juego."), quien.c_str());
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
