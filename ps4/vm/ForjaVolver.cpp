// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (675 to 679 in the app): see ForjaVolver.h.
#include "ForjaVolver.h"
#include "ForjaEnvio.h"

#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <vector>

namespace ForjaVolver
{
	bool EnElPunto(const Manos& manos, uint32_t& desde)
	{
		using ForjaEnLinea::Paso;
		if (!ForjaEnLinea::Ver().vuelvo)
			ForjaEnLinea::Parado(manos.hace());
		for (;;)
		{
			ForjaEnvio::Paquete paquete;
			switch (ForjaEnLinea::Ahora(desde, paquete))
			{
				case Paso::Sigue:
					return true;
				case Paso::Fin:
					return false;
				case Paso::Trae:
					ForjaEnLinea::Parado(manos.trae(std::move(paquete)));
					break;
				case Paso::Espera:
					manos.espera(ForjaEnLinea::Ver());
					break;
			}
		}
	}

	namespace
	{
		constexpr uint32_t kMagia = 0x32564A46; // FJV2
		constexpr size_t kRuta = 1000;

		struct Hoja
		{
			uint32_t magia, compilacion;
			int64_t cuando;
			ForjaEnLinea::Billete billete;
			ForjaEnLinea::Juego juego;
			char nombres[ForjaEnLinea::kLugares][20];
			uint8_t yo, lugares, multitap, con_tarjeta;
			uint32_t ruta; // the length of the game's path, that comes after
			char bios[128];
			uint32_t nada, suma; // of all the rest, this one as 0
		};
		static_assert(sizeof(Hoja) == 344);

		uint32_t Suma(const std::vector<uint8_t>& d)
		{
			uint32_t v = 2166136261u;
			for (const uint8_t b : d)
				v = (v ^ b) * 16777619u;
			return v;
		}
	} // namespace

	bool Guarda(const char* archivo, const Recuerdo& r, uint32_t compilacion)
	{
		if (r.archivo.empty() || r.archivo.size() > kRuta)
			return false;
		Hoja h = {};
		h.magia = kMagia;
		h.compilacion = compilacion;
		h.cuando = r.cuando;
		h.billete = r.billete;
		h.juego = r.juego;
		for (int i = 0; i < ForjaEnLinea::kLugares; i++)
			std::snprintf(h.nombres[i], sizeof(h.nombres[i]), "%s", r.nombres[i].c_str());
		h.yo = static_cast<uint8_t>(r.yo);
		h.lugares = static_cast<uint8_t>(r.lugares);
		h.multitap = static_cast<uint8_t>(r.multitap);
		h.con_tarjeta = r.con_tarjeta;
		if (r.bios.size() < sizeof(h.bios))
			std::memcpy(h.bios, r.bios.data(), r.bios.size());
		h.ruta = static_cast<uint32_t>(r.archivo.size());
		std::vector<uint8_t> d(sizeof(h));
		std::memcpy(d.data(), &h, sizeof(h));
		d.insert(d.end(), r.archivo.begin(), r.archivo.end());
		h.suma = Suma(d);
		std::memcpy(d.data(), &h, sizeof(h));
		const std::string nuevo = std::string(archivo) + ".nuevo";
		std::FILE* const f = std::fopen(nuevo.c_str(), "wb");
		if (!f)
			return false;
		bool bien = std::fwrite(d.data(), 1, d.size(), f) == d.size() && std::fflush(f) == 0 && fsync(fileno(f)) == 0;
		bien = std::fclose(f) == 0 && bien;
		if (!bien || std::rename(nuevo.c_str(), archivo) != 0)
		{
			unlink(nuevo.c_str());
			return false;
		}
		return true;
	}

	bool Lee(const char* archivo, Recuerdo& r, uint32_t compilacion, int64_t ahora, int64_t vale)
	{
		r = {};
		std::FILE* const f = std::fopen(archivo, "rb");
		if (!f)
			return false;
		std::vector<uint8_t> d(sizeof(Hoja) + kRuta + 1);
		d.resize(std::fread(d.data(), 1, d.size(), f));
		std::fclose(f);
		Hoja h = {};
		bool bien = d.size() > sizeof(h);
		if (bien)
		{
			std::memcpy(&h, d.data(), sizeof(h));
			const uint32_t suma = h.suma;
			h.suma = 0;
			std::memcpy(d.data(), &h, sizeof(h));
			bien = h.magia == kMagia && h.compilacion == compilacion && suma == Suma(d) && h.ruta > 0 && h.ruta <= kRuta && d.size() == sizeof(h) + h.ruta &&
			       h.lugares >= 2 && h.lugares <= ForjaEnLinea::kLugares && h.yo < ForjaEnLinea::kLugares && h.multitap <= 3 && h.con_tarjeta <= 1 &&
			       h.juego.serie[0] != 0 && h.billete.secreto != 0 && h.billete.secreto <= 0xFFFFFFF && (vale == 0 || (h.cuando <= ahora + 300 && ahora - h.cuando <= vale));
		}
		if (bien)
		{
			r.archivo.assign(reinterpret_cast<const char*>(d.data()) + sizeof(h), h.ruta);
			bien = r.archivo[0] == '/' && r.archivo.find('\0') == std::string::npos;
		}
		if (!bien)
		{
			r = {};
			unlink(archivo);
			return false;
		}
		r.billete = h.billete;
		r.juego = h.juego;
		r.juego.serie[sizeof(r.juego.serie) - 1] = r.juego.titulo[sizeof(r.juego.titulo) - 1] = 0;
		for (int i = 0; i < ForjaEnLinea::kLugares; i++)
			r.nombres[i].assign(h.nombres[i], strnlen(h.nombres[i], sizeof(h.nombres[i]) - 1));
		r.yo = h.yo;
		r.lugares = h.lugares;
		r.multitap = h.multitap;
		r.con_tarjeta = h.con_tarjeta;
		r.cuando = h.cuando;
		r.bios.assign(h.bios, strnlen(h.bios, sizeof(h.bios) - 1));
		return true;
	}

	void Borra(const char* archivo) { unlink(archivo); }
} // namespace ForjaVolver
