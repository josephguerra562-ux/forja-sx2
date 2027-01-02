// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (675 to 679 in the app): see ForjaVolverSala.h.
#include "ForjaVolverSala.h"

#include "ForjaLang.h"
#include "ForjaSala.h"
#include "ForjaTarjeta.h"

#include "ForjaParejo.h"
#include "SIO/Memcard/MemoryCardFile.h"
#include "common/Path.h"
#include "ps2/BiosTools.h"
#include "ps4/core/ThreadAffinityPS4.h"

#include <atomic>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <pthread.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern void ProbeLog(const char* format, ...);

namespace ForjaVolver
{
	static Recuerdo s_esta; // the match of this game: the game's thread
	static bool s_hay = false, s_mia = false;
	static int64_t s_escrito = 0;
	static std::mutex s_disco; // the ticket's file
	static std::atomic<bool> s_acabo{false};

	static bool Encendido()
	{
		static const bool si = access(kApagado, F_OK) != 0;
		return si;
	}

	void Empieza(const std::string& archivo)
	{
		s_esta = {};
		s_esta.archivo = archivo;
		s_hay = s_mia = false;
		s_escrito = 0;
		s_acabo = false;
	}

	void Cuida(const ForjaEnLinea::Vista& v)
	{
		using ForjaEnLinea::Estado;
		if (!Encendido() || s_esta.archivo.empty())
			return;
		if (v.estado == Estado::Solo && v.despedida && s_hay)
		{
			s_hay = false;
			s_acabo = true;
			const std::lock_guard uno(s_disco);
			Borra(kBillete);
			return;
		}
		if (v.estado != Estado::Jugando || !v.vuelven)
			return;
		const int64_t ahora = std::time(nullptr);
		ForjaEnLinea::Billete b;
		s_mia = v.anfitrion;
		if (!s_mia && !ForjaEnLinea::MiBillete(b))
			return;
		if (s_mia)
			b.secreto = ForjaEnLinea::MiSecreto();
		s_esta.billete = b;
		s_esta.juego = v.juego;
		s_esta.yo = v.yo;
		s_esta.lugares = v.lugares;
		s_esta.multitap = v.multitap;
		s_esta.con_tarjeta = v.con_tarjeta;
		s_esta.cuando = ahora;
		if (s_esta.bios.empty())
			s_esta.bios = Path::GetFileName(BiosPath); // 702 in the app
		for (int i = 0; i < ForjaEnLinea::kLugares; i++)
			if (v.persona[i].nombre[0])
				s_esta.nombres[i].assign(v.persona[i].nombre, strnlen(v.persona[i].nombre, sizeof(v.persona[i].nombre)));
		if (s_mia || (s_hay && ahora - s_escrito < 300 && ahora >= s_escrito))
			return;
		s_hay = true;
		s_escrito = ahora;
		std::thread([r = s_esta] {
			pthread_setname_np(pthread_self(), "Forja billete");
			PS4ThreadAffinity::PinCurrentThreadToSpareTime("billete de la sala");
			const std::lock_guard uno(s_disco);
			if (!s_acabo && !Guarda(kBillete, r, FORJA_BUILD_NUMBER))
				ProbeLog("Volver (675 in the app): the ticket could not be written\n");
		}).detach();
	}

	bool HayVuelta()
	{
		const ForjaEnLinea::Estado e = ForjaEnLinea::Ver().estado; // Cerrado: it called once, and the room didn't answer
		return s_hay && (e == ForjaEnLinea::Estado::Solo || e == ForjaEnLinea::Estado::Cerrado);
	}
	bool Propia() { return s_mia; }

	bool Billete(Recuerdo& r)
	{
		const std::lock_guard uno(s_disco);
		return Encendido() && Lee(kBillete, r, FORJA_BUILD_NUMBER, std::time(nullptr), kBilleteVale);
	}

	std::string Vuelve(const Recuerdo& r, int usuario, bool abierto, const ForjaAbiertas::MiBios* bios)
	{
		using ForjaLang::T;
		ForjaEnLinea::Casa casa;
		ForjaAbiertas::MiBios suya; // 702 in the app: the one it was played with, that may not be the one of always
		if (!bios && ForjaSala::UnaBios(r.bios, suya))
			bios = &suya;
		if (!ForjaSala::MiCasa(usuario, casa, bios))
			return T("Falta la BIOS de la PS2: cópiala por FTP a /data/ForjaSX2/bios");
		if (ForjaEnLinea::Volver(r.billete, casa, abierto))
			return {};
		const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
		return v.motivo != ForjaEnLinea::Motivo::Ninguno ? ForjaSala::PorQue(v) : std::string(T("Esa partida ya terminó"));
	}

	void DejaPartida()
	{
		if (!Encendido() || !s_mia || s_esta.billete.secreto == 0)
			return;
		s_esta.cuando = std::time(nullptr);
		if (!Guarda(kPartida, s_esta, FORJA_BUILD_NUMBER))
			ProbeLog("Volver (679 in the app): the match could not be written\n");
	}

	bool Partida(Recuerdo& r)
	{
		if (!Encendido() || access(kPunto, F_OK) != 0)
			return false;
		return Lee(kPartida, r, FORJA_BUILD_NUMBER, std::time(nullptr), 0);
	}

	std::string Quienes(const Recuerdo& r)
	{
		std::vector<std::string> otros;
		for (int i = 0; i < r.lugares; i++)
			if (i != r.yo && !r.nombres[i].empty())
				if (std::string n = ForjaSala::EnPantalla(r.nombres[i]); !n.empty())
					otros.push_back(std::move(n));
		std::string t;
		for (size_t i = 0; i < otros.size(); i++)
			t = i == 0 ? otros[i] : i + 1 < otros.size() ? t + ", " + otros[i] : ForjaLang::F(ForjaLang::TF("%s y %s"), t.c_str(), otros[i].c_str());
		return t.empty() ? std::string(ForjaLang::T("el otro jugador")) : t;
	}

	std::string Dia(int64_t cuando)
	{
		const std::time_t t = static_cast<std::time_t>(cuando);
		std::tm local{};
		localtime_r(&t, &local);
		char d[16];
		std::snprintf(d, sizeof(d), "%d/%d", local.tm_mday, local.tm_mon + 1);
		return d;
	}

	static std::thread s_copia;
	static std::atomic<bool> s_copiando{false};
	static std::atomic<uint32_t> s_asegurada{0};

	void AseguraTarjeta()
	{
		const uint32_t entera = g_forja_mcd_entera.load();
		if (entera == s_asegurada || g_forja_mcd_vuelta.load() != entera || s_copiando || !Encendido() || ForjaParejo::g_tarjeta != "en-linea/anfitrion.ps2")
			return;
		EsperaTarjeta(); // it's already done
		s_copiando = true;
		s_copia = std::thread([entera] {
			pthread_setname_np(pthread_self(), "Forja tarjeta");
			PS4ThreadAffinity::PinCurrentThreadToSpareTime("tarjeta de la sala");
			ForjaTarjeta::Bytes copia;
			if (std::FILE* const f = std::fopen((std::string(ForjaTarjeta::kCarpeta) + "/anfitrion.ps2").c_str(), "rb"))
			{
				struct stat info{}; // what it takes, and not the 72 MB that it could: the game is open
				if (fstat(fileno(f), &info) == 0 && info.st_size > 0 && static_cast<uint64_t>(info.st_size) <= ForjaEnvio::Tope(ForjaEnvio::Tipo::Tarjeta))
				{
					copia.resize(static_cast<size_t>(info.st_size));
					if (std::fread(copia.data(), copia.size(), 1, f) != 1)
						copia.clear();
				}
				std::fclose(f);
			}
			if (g_forja_mcd_vuelta.load() == entera) // the game didn't write in it meanwhile; otherwise, the next time
			{
				s_asegurada = entera;
				if (const ForjaTarjeta::Vuelta v = ForjaTarjeta::Asegura(copia); v == ForjaTarjeta::Vuelta::Fallo || v == ForjaTarjeta::Vuelta::Aparte)
					ProbeLog("Card in linea: what was just saved waits for the end of the game (%d)\n", static_cast<int>(v));
			}
			s_copiando = false;
		});
	}

	void EsperaTarjeta()
	{
		if (s_copia.joinable())
			s_copia.join();
	}
} // namespace ForjaVolver
