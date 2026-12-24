// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (536 in the app): what a memory card file needs besides the PS2's own writes. No PCSX2 headers: tools/memcard/prueba.cpp tests
// it on the PC.
//  - A new card is born formatted. It was born blank (0xFF), as one out of its box: a game that doesn't offer to format it just says that it
//    can't save, and there was no way to format it from the app (15 of 60 players' reports had it so on 2026-12-24). The bytes are the ones
//    that a PS2's own format leaves: checked against two cards that games formatted.
//  - Trozos: the file is written in whole pieces of 16 KB. Writes used to end where the PS2's block ended (8,448 bytes), and from there to
//    the next 16 KB of the file some players' cards had noise the next day, over saves that were right (Joseph's, 2026-10-18 and 11-04;
//    3 of 7 reports with a formatted card).
#pragma once

#include "ForjaMcdRepair.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace ForjaMcdFormat
{
	constexpr size_t Trozo = 16384;
	constexpr size_t Tamano8 = 8 * 1024 * 1024 / 512 * ForjaMcdRepair::PageRaw; // an 8 MB card with its ECC: 528 pieces of 16 KB
	constexpr size_t TamanoPs1 = 128 * 1024;
	constexpr size_t Suma = 0x210, SumaBytes = 8; // PCSX2's own checksum, inside page 1
	// 537 in the app: a new card's. With the blank card's one (0xFF) an older save state took the formatted card for the same as when it was
	// made, didn't eject it, and the game went on with the "unformatted" it had in its memory. Not 0 either: that is no card.
	constexpr char SumaNueva[SumaBytes + 1] = "ForjaSX2";

	// The runs (offset, bytes) of the file to write for these dirty blocks, in whole pieces; the first piece always, for the checksum.
	inline std::vector<std::pair<size_t, size_t>> Tramos(const std::vector<uint8_t>& sucios, size_t bloque, size_t total)
	{
		std::vector<uint8_t> trozos((total + Trozo - 1) / Trozo, 0);
		std::vector<std::pair<size_t, size_t>> tramos;
		if (trozos.empty())
			return tramos;
		trozos[0] = 1;
		for (size_t b = 0; b < sucios.size(); b++)
		{
			if (!sucios[b] || b * bloque >= total)
				continue;
			const size_t fin = std::min((b + 1) * bloque, total);
			for (size_t t = b * bloque / Trozo; t <= (fin - 1) / Trozo; t++)
				trozos[t] = 1;
		}
		for (size_t t = 0; t < trozos.size();)
		{
			if (!trozos[t])
			{
				t++;
				continue;
			}
			size_t e = t;
			while (e < trozos.size() && trozos[e])
				e++;
			tramos.emplace_back(t * Trozo, std::min(e * Trozo, total) - t * Trozo);
			t = e;
		}
		return tramos;
	}

	// An 8 MB PS2 card, formatted and empty.
	inline std::vector<uint8_t> Ps2()
	{
		constexpr uint32_t clusters = 8192, fat = 9, primero = 41, usables = 8135; // clusters of two pages; the FAT's, the first one of data
		std::vector<uint8_t> c(Tamano8, 0xff);
		const auto pagina = [&c](uint32_t p) { return c.data() + static_cast<size_t>(p) * ForjaMcdRepair::PageRaw; };
		const auto pon16 = [](uint8_t* a, uint16_t v) { std::memcpy(a, &v, 2); };
		const auto pon32 = [](uint8_t* a, uint32_t v) { std::memcpy(a, &v, 4); };
		const auto sella = [&](uint32_t p) {
			uint8_t* const a = pagina(p);
			for (unsigned k = 0; k < 4; k++)
				ForjaMcdRepair::Ecc(a + k * 128, a + ForjaMcdRepair::PageData + k * 3);
			std::memset(a + ForjaMcdRepair::PageData + 12, 0, 4);
		};
		uint8_t* const s = pagina(0);
		std::memset(s, 0, 384 + 4);
		std::memcpy(s, "Sony PS2 Memory Card Format 1.2.0.0", 35);
		pon16(s + 40, 512); // bytes of a page
		pon16(s + 42, 2); // pages of a cluster
		pon16(s + 44, 16); // pages of an erase block
		pon16(s + 46, 0xff00);
		pon32(s + 48, clusters);
		pon32(s + 52, primero);
		pon32(s + 56, usables);
		pon32(s + 64, 1023); // the two spare erase blocks
		pon32(s + 68, 1022);
		pon32(s + 80, 8); // the cluster that lists the FAT's
		std::memset(s + 208, 0xff, 128); // no bad blocks
		s[336] = 2; // a PS2 card
		s[337] = 0x2b; // with ECC
		pon32(s + 340, 1024);
		pon32(s + 344, 256);
		pon32(s + 348, 8);
		pon32(s + 352, 0xffffffff);
		pon32(s + 368, 8001);
		pon32(s + 380, 0xffffffff);
		for (uint32_t p = 0; p < 16; p++)
			if (p != Suma / ForjaMcdRepair::PageRaw) // PCSX2's checksum goes there
				sella(p);
		for (uint32_t k = 0; k < 32; k++)
			pon32(pagina(16) + k * 4, fat + k);
		sella(16);
		sella(17);
		for (uint32_t e = 0; e < clusters; e++)
			pon32(pagina(fat * 2 + e / 128) + e % 128 * 4, e == 0 || e >= usables ? 0xffffffff : ForjaMcdRepair::FatFree);
		for (uint32_t p = fat * 2; p < primero * 2; p++)
			sella(p);
		// The root directory: "." with its two entries and "..".
		for (uint32_t k = 0; k < 2; k++)
		{
			uint8_t* const e = pagina(primero * 2 + k);
			static constexpr uint8_t fecha[8] = {0, 0, 0, 0, 1, 1, 2000 & 0xff, 2000 >> 8};
			std::memset(e, 0, ForjaMcdRepair::PageData);
			pon16(e, k == 0 ? 0x8427 : 0xa426);
			pon32(e + 4, k == 0 ? 2 : 0);
			std::memcpy(e + 8, fecha, 8);
			std::memcpy(e + 24, fecha, 8);
			std::memcpy(e + 64, "..", k + 1);
			sella(primero * 2 + k);
		}
		std::memcpy(c.data() + Suma, SumaNueva, SumaBytes);
		return c;
	}

	// The same without its ECC: a card file named .bin or .mc2.
	inline std::vector<uint8_t> SinEcc(const std::vector<uint8_t>& c)
	{
		std::vector<uint8_t> s;
		s.reserve(c.size() / ForjaMcdRepair::PageRaw * ForjaMcdRepair::PageData);
		for (size_t a = 0; a + ForjaMcdRepair::PageRaw <= c.size(); a += ForjaMcdRepair::PageRaw)
			s.insert(s.end(), c.begin() + a, c.begin() + a + ForjaMcdRepair::PageData);
		return s;
	}

	// A PS1 card, formatted and empty.
	inline std::vector<uint8_t> Ps1()
	{
		std::vector<uint8_t> c(TamanoPs1, 0);
		const auto marco = [&c](size_t k) { return c.data() + k * 128; };
		const auto sella = [](uint8_t* a) {
			a[127] = 0;
			for (unsigned i = 0; i < 127; i++)
				a[127] ^= a[i];
		};
		for (const size_t k : {size_t{0}, size_t{63}})
		{
			std::memcpy(marco(k), "MC", 2);
			sella(marco(k));
		}
		for (size_t k = 1; k < 36; k++) // 15 free blocks, then 20 bad sectors that there aren't
		{
			uint8_t* const a = marco(k);
			if (k < 16)
				a[0] = 0xa0;
			else
				std::memset(a, 0xff, 4);
			a[8] = a[9] = 0xff;
			sella(a);
		}
		return c;
	}

	// A card nobody has written to: blank but for PCSX2's checksum.
	inline bool EnBlanco(const std::vector<uint8_t>& c)
	{
		for (size_t i = 0; i < c.size(); i++)
			if (c[i] != 0xff && (i < Suma || i >= Suma + SumaBytes))
				return false;
		return true;
	}
} // namespace ForjaMcdFormat
