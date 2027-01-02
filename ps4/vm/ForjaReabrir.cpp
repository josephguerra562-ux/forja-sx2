// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (657 in the app): see ForjaReabrir.h.
#include "ForjaReabrir.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <vector>

namespace ForjaReabrir
{
	namespace
	{
		constexpr uint32_t kMagia = 0x32524A46; // FJR2
		constexpr size_t kRuta = 1000, kMaximo = 4096;

		struct Cabeza
		{
			uint32_t magia, compilacion;
			int64_t cuando;
			uint16_t juego, estado; // the lengths of the two paths, that come after
			ForjaEnLinea::Pase pase;
			uint32_t suma; // of all the rest, this one as 0
		};
		static_assert(sizeof(Cabeza) == 256);

		uint32_t Suma(const std::vector<uint8_t>& d)
		{
			uint32_t v = 2166136261u;
			for (const uint8_t b : d)
				v = (v ^ b) * 16777619u;
			return v;
		}

		bool Lee(const char* archivo, std::vector<uint8_t>& d)
		{
			std::FILE* const f = std::fopen(archivo, "rb");
			if (!f)
				return false;
			d.resize(kMaximo + 1);
			d.resize(std::fread(d.data(), 1, d.size(), f));
			std::fclose(f);
			unlink(archivo);
			return !d.empty() && d.size() <= kMaximo;
		}

		bool Escribe(const char* archivo, const void* datos, size_t n)
		{
			std::FILE* const f = std::fopen(archivo, "wb");
			if (!f)
				return false;
			bool bien = std::fwrite(datos, 1, n, f) == n && std::fflush(f) == 0;
			fsync(fileno(f)); // the process ends right after
			bien &= std::fclose(f) == 0;
			if (!bien)
				unlink(archivo);
			return bien;
		}

		bool Reciente(int64_t cuando, int64_t ahora) { return cuando <= ahora + 5 && ahora - cuando <= kVale; }

		bool Limpio(const std::string& s, size_t mas) // letters, numbers, - and _: a code or a room's id
		{
			return !s.empty() && s.size() <= mas && std::all_of(s.begin(), s.end(), [](char c) {
				return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
			});
		}
	} // namespace

	bool Guarda(const char* archivo, const Partida& p, uint32_t compilacion, int64_t ahora)
	{
		if (p.juego.empty() || p.juego.size() > kRuta || p.estado.size() > kRuta)
			return false;
		Cabeza c = {};
		c.magia = kMagia;
		c.compilacion = compilacion;
		c.cuando = ahora;
		c.juego = static_cast<uint16_t>(p.juego.size());
		c.estado = static_cast<uint16_t>(p.estado.size());
		c.pase = p.pase;
		std::vector<uint8_t> d(sizeof(c));
		std::memcpy(d.data(), &c, sizeof(c));
		d.insert(d.end(), p.juego.begin(), p.juego.end());
		d.insert(d.end(), p.estado.begin(), p.estado.end());
		c.suma = Suma(d);
		std::memcpy(d.data(), &c, sizeof(c));
		return Escribe(archivo, d.data(), d.size());
	}

	bool Toma(const char* archivo, Partida& p, uint32_t compilacion, int64_t ahora)
	{
		p = {};
		std::vector<uint8_t> d;
		if (!Lee(archivo, d) || d.size() < sizeof(Cabeza))
			return false;
		Cabeza c;
		std::memcpy(&c, d.data(), sizeof(c));
		const uint32_t suma = c.suma;
		c.suma = 0;
		std::memcpy(d.data(), &c, sizeof(c));
		if (c.magia != kMagia || c.compilacion != compilacion || suma != Suma(d) || !Reciente(c.cuando, ahora) || c.juego == 0 || c.juego > kRuta ||
			c.estado > kRuta || d.size() != sizeof(c) + c.juego + c.estado)
			return false;
		p.pase = c.pase;
		const char* const texto = reinterpret_cast<const char*>(d.data()) + sizeof(c);
		p.juego.assign(texto, c.juego);
		p.estado.assign(texto + c.juego, c.estado);
		return p.juego.find('\0') == std::string::npos && p.estado.find('\0') == std::string::npos;
	}

	bool GuardaDestino(const char* archivo, const Destino& destino, int64_t ahora)
	{
		const bool codigo = !destino.codigo.empty();
		if (!Limpio(codigo ? destino.codigo : destino.id, codigo ? 40 : 64))
			return false;
		char linea[160];
		const int n = std::snprintf(linea, sizeof(linea), "%lld %c %s\n", static_cast<long long>(ahora), codigo ? 'c' : 'i',
			(codigo ? destino.codigo : destino.id).c_str());
		return Escribe(archivo, linea, static_cast<size_t>(n));
	}

	bool TomaDestino(const char* archivo, Destino& destino, int64_t ahora)
	{
		destino = {};
		std::vector<uint8_t> d;
		if (!Lee(archivo, d))
			return false;
		d.push_back(0);
		long long cuando = 0;
		char que = 0, cual[80] = {};
		if (std::sscanf(reinterpret_cast<const char*>(d.data()), "%lld %c %79s", &cuando, &que, cual) != 3 || !Reciente(cuando, ahora) ||
			(que != 'c' && que != 'i') || !Limpio(cual, que == 'c' ? 40 : 64))
			return false;
		(que == 'c' ? destino.codigo : destino.id) = cual;
		return true;
	}
} // namespace ForjaReabrir
