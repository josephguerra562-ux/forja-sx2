// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (675 to 679 in the app): the emulator's side of ForjaVolver.h, with the EE out of its loop.
#include "ForjaVolver.h"
#include "ForjaEnvio.h"

#include "Common.h"
#include "ForjaParejo.h"
#include "ForjaPunto.h"
#include "SIO/Memcard/MemoryCardFile.h"

#include <chrono>
#include <cstdio>
#include <unistd.h>

extern void ProbeLog(const char* format, ...);

namespace ForjaVolver
{
	static int Hace(std::chrono::steady_clock::time_point desde)
	{
		return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - desde).count());
	}

	// The file of before stays until this one is whole: it's the one of "Seguir la partida".
	std::string HacePunto(const std::string& archivo, uint32_t compilacion, bool carga, uint32_t& suma)
	{
		const auto t0 = std::chrono::steady_clock::now();
		const std::string nuevo = archivo + ".nuevo";
		suma = 0;
		std::string why = ForjaPunto::Hacer(nuevo, compilacion, 0);
		const int hecho = Hace(t0);
		if (why.empty() && carga)
			why = ForjaPunto::Cargar(nuevo, compilacion, 0);
		const int cargado = Hace(t0);
		if (why.empty() && std::rename(nuevo.c_str(), archivo.c_str()) != 0)
			why = "it can't be renamed";
		if (why.empty())
			suma = ForjaParejo::Todo();
		else
			unlink(nuevo.c_str());
		ProbeLog("Volver (676 in the app): this console's point: %s; made in %d ms, loaded in %d, sum %08x in %d\n", why.empty() ? "done" : why.c_str(), hecho,
			cargado - hecho, suma, Hace(t0) - cargado);
		return why;
	}

	uint32_t TraePunto(ForjaEnvio::Paquete&& paquete, const std::string& archivo, uint32_t compilacion, bool (*tarjeta)(const std::vector<uint8_t>& imagen))
	{
		const auto t0 = std::chrono::steady_clock::now();
		std::string why = "it isn't whole";
		if (std::vector<ForjaEnvio::Pieza> piezas; ForjaEnvio::Abre(std::move(paquete), piezas))
			for (ForjaEnvio::Pieza& p : piezas)
			{
				if (p.tipo == ForjaEnvio::Tipo::Tarjeta)
				{
					FileMcd_EmuClose(); // before the state, that takes out a card that isn't the one it was made with
					const bool puesta = tarjeta && tarjeta(p.datos);
					FileMcd_EmuOpen();
					ProbeLog("Volver (676 in the app): the host's card %s\n", puesta ? "is in" : "could not be written here");
				}
				else if (p.tipo == ForjaEnvio::Tipo::Estado)
				{
					std::FILE* const f = std::fopen(archivo.c_str(), "wb");
					bool bien = f && std::fwrite(p.datos.data(), 1, p.datos.size(), f) == p.datos.size();
					bien = f && std::fclose(f) == 0 && bien;
					why = bien ? std::string() : std::string("no room");
				}
				p.datos = {};
			}
		if (why.empty())
			why = ForjaPunto::Cargar(archivo, compilacion, 0);
		unlink(archivo.c_str());
		const uint32_t suma = why.empty() ? ForjaParejo::Todo() : 0;
		ProbeLog("Volver (676 in the app): the host's point: %s; %d ms, sum %08x\n", why.empty() ? "loaded" : why.c_str(), Hace(t0), suma);
		return suma;
	}

	static bool Lee(const std::string& archivo, size_t tope, std::vector<uint8_t>& datos)
	{
		std::FILE* const f = std::fopen(archivo.c_str(), "rb");
		if (!f)
			return false;
		std::fseek(f, 0, SEEK_END);
		const long n = std::ftell(f);
		std::fseek(f, 0, SEEK_SET);
		bool bien = n > 0 && static_cast<size_t>(n) <= tope;
		if (bien)
		{
			datos.resize(static_cast<size_t>(n));
			bien = std::fread(datos.data(), 1, datos.size(), f) == datos.size();
		}
		std::fclose(f);
		return bien;
	}

	bool PiezasPunto(const std::string& archivo, const std::string& tarjeta, std::vector<ForjaEnvio::Pieza>& piezas)
	{
		if (!tarjeta.empty())
		{
			piezas.push_back({ForjaEnvio::Tipo::Tarjeta, "tarjeta", {}});
			if (!Lee(tarjeta, ForjaEnvio::Tope(ForjaEnvio::Tipo::Tarjeta), piezas.back().datos))
				return false;
		}
		piezas.push_back({ForjaEnvio::Tipo::Estado, "punto", {}});
		return Lee(archivo, ForjaEnvio::Tope(ForjaEnvio::Tipo::Estado), piezas.back().datos);
	}
} // namespace ForjaVolver
