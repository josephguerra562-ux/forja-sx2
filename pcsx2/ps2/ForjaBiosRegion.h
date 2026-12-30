// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (Joseph, 2026-12-29: "yo tengo las USA, otros tienen las europeas, pero tenemos el mismo juego: ¿sería posible?"). In a room every
// console has to run the same PS2, and the BIOS is part of it: its modules run and a game can read its version. This looks only at the table of the
// file (ROMDIR: names and sizes) and at checksums, to tell in which parts two of the player's own files differ.
//
// The test, off (bios_hermana=1 in en-linea.ini, in both consoles): in a room's game the copy in memory says it's from the USA, whatever its
// region, and its build's date is left blank. Those are labels. If the rest is the same, byte by byte, the two consoles do run the same PS2 and
// their sums agree; if anything else differs the sums don't, and the room says so as always. Nothing is written to the file.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ForjaBiosRegion
{
	struct Modulo
	{
		std::string nombre;
		size_t desde = 0, bytes = 0, notas = 0; // notas: of its part of EXTINFO
	};

	// The table, checked against the size of what was read; empty: there's none.
	inline std::vector<Modulo> Modulos(const std::vector<uint8_t>& rom)
	{
		std::vector<Modulo> todos;
		size_t en = 0;
		while (en + 16 <= rom.size() && std::memcmp(rom.data() + en, "RESET\0\0\0\0", 10) != 0)
			en += 16;
		size_t desde = 0;
		for (; en + 16 <= rom.size() && rom[en] != 0 && todos.size() < 512; en += 16)
		{
			const uint8_t* const e = rom.data() + en;
			Modulo m;
			m.nombre.assign(reinterpret_cast<const char*>(e), strnlen(reinterpret_cast<const char*>(e), 10));
			m.notas = e[10] | e[11] << 8;
			m.desde = desde;
			m.bytes = static_cast<size_t>(e[12]) | static_cast<size_t>(e[13]) << 8 | static_cast<size_t>(e[14]) << 16 | static_cast<size_t>(e[15]) << 24;
			if (m.desde > rom.size() || m.bytes > rom.size() - m.desde)
				return {};
			desde += (m.bytes + 15) & ~static_cast<size_t>(15);
			todos.push_back(std::move(m));
		}
		return todos;
	}

	// The names of the parts that aren't the same, or what tells that they can't be compared. Empty: the same all through.
	inline std::string Distintos(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
	{
		const std::vector<Modulo> una = Modulos(a), otra = Modulos(b);
		if (una.empty() || una.size() != otra.size() || a.size() != b.size())
			return "(another table)";
		std::string cuales;
		size_t fin = 0;
		for (size_t i = 0; i < una.size(); i++)
		{
			const Modulo &x = una[i], &y = otra[i];
			if (x.nombre != y.nombre || x.bytes != y.bytes || x.desde != y.desde)
				return cuales + (cuales.empty() ? "" : " ") + "(another table from " + x.nombre + ")";
			if (std::memcmp(a.data() + x.desde, b.data() + y.desde, x.bytes) != 0)
				cuales += (cuales.empty() ? "" : " ") + (x.nombre == "-" ? std::string("(a gap)") : x.nombre);
			fin = x.desde + x.bytes;
		}
		if (std::memcmp(a.data() + fin, b.data() + fin, a.size() - fin) != 0)
			cuales += (cuales.empty() ? "" : " ") + std::string("(the end)");
		return cuales;
	}

	// The test's: false if it isn't a shop's PS2 of Japan, the USA, Europe or Asia, and then nothing changes.
	inline bool SinRegion(std::vector<uint8_t>& rom)
	{
		const Modulo *version = nullptr, *notas = nullptr;
		const std::vector<Modulo> todos = Modulos(rom);
		for (const Modulo& m : todos)
		{
			if (m.nombre == "ROMVER" && !version)
				version = &m;
			if (m.nombre == "EXTINFO" && !notas)
				notas = &m;
		}
		if (!version || version->bytes < 14)
			return false;
		uint8_t* const v = rom.data() + version->desde;
		if ((v[4] != 'J' && v[4] != 'A' && v[4] != 'E' && v[4] != 'H') || v[5] != 'C')
			return false;
		uint8_t romver[14];
		std::memcpy(romver, v, sizeof(romver));
		v[4] = 'A';
		if (notas) // the first part's: when it was built, and the name of its file, which has the version in it
		{
			uint8_t* const t = rom.data() + notas->desde;
			const size_t n = todos[0].notas < notas->bytes ? todos[0].notas : notas->bytes;
			for (size_t i = 0x10; i < n && i < 0x1f; i++)
				if (t[i] >= '0' && t[i] <= '9')
					t[i] = '0';
			for (size_t i = 0; i + sizeof(romver) <= n; i++)
				if (std::memcmp(t + i, romver, sizeof(romver)) == 0)
					t[i + 4] = 'A';
		}
		return true;
	}
} // namespace ForjaBiosRegion
