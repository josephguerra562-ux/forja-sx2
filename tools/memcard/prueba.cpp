// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 536 in the app: tests ForjaMcdFormat.h on the PC. With a card of 8 MB that a PS2 or a game formatted, it compares what a format writes.
//   g++ -O2 -std=c++20 -I pcsx2/SIO/Memcard tools/memcard/prueba.cpp -o prueba && ./prueba [Mcd001.ps2] [new card to write]
#include "ForjaMcdFormat.h"

#include <cstdio>
#include <random>

using namespace ForjaMcdFormat;

int main(int argc, char** argv)
{
	int mal = 0;
	const auto di = [&mal](const char* que, bool bien) {
		std::printf("%-78s %s\n", que, bien ? "ok" : "WRONG");
		mal += !bien;
	};
	std::vector<uint8_t> ps2 = Ps2();
	di("PS2: 8,650,752 bytes, whole pieces of 16 KB", ps2.size() == 8650752 && ps2.size() % Trozo == 0);
	{
		std::vector<uint8_t> copia = ps2;
		int cambios = 0;
		const auto r = ForjaMcdRepair::Repair(copia.data(), copia.size(), [&](uint32_t, uint32_t) { cambios++; });
		di("PS2: the repair of compilation 97 knows it and has nothing to do", r.looked && !r.erased && !r.ecc_fixed && !cambios && copia == ps2);
		di("a formatted card isn't blank, one of 0xFF is, also with a checksum in it",
			!EnBlanco(ps2) && EnBlanco(std::vector<uint8_t>(Tamano8, 0xff)) && [] {
				std::vector<uint8_t> v(Tamano8, 0xff);
				std::memset(&v[Suma], 0x5a, SumaBytes);
				const bool si = EnBlanco(v);
				v[Tamano8 - 1] = 0;
				return si && !EnBlanco(v);
			}());
	}
	{
		const std::vector<uint8_t> s = SinEcc(ps2);
		bool igual = s.size() == 8 * 1024 * 1024;
		for (size_t p = 0; igual && p < 16384; p++)
			igual = std::memcmp(&s[p * 512], &ps2[p * 528], 512) == 0;
		di("PS2 without ECC: 8 MB, each page's 512 bytes", igual);
		di("its checksum is neither the blank card's nor no card's", std::memcmp(&ps2[Suma], SumaNueva, SumaBytes) == 0);
	}
	const std::vector<uint8_t> ps1 = Ps1();
	{
		bool sumas = ps1.size() == TamanoPs1 && ps1.size() % Trozo == 0;
		for (size_t k = 0; k < 64; k++)
		{
			uint8_t x = 0;
			for (size_t i = 0; i < 127; i++)
				x ^= ps1[k * 128 + i];
			sumas = sumas && x == ps1[k * 128 + 127];
		}
		di("PS1: 128 KB, each frame's checksum, MC and 15 free blocks", sumas && ps1[0] == 'M' && ps1[1] == 'C' && ps1[127] == 0x0e && ps1[128] == 0xa0 &&
			ps1[15 * 128] == 0xa0 && ps1[128 + 127] == 0xa0 && ps1[16 * 128] == 0xff);
	}
	std::mt19937 rng(536);
	bool cubre = true, justo = true, orden = true;
	for (int caso = 0; caso < 20000; caso++)
	{
		const size_t bloque = 8448, total = caso % 3 ? Tamano8 : TamanoPs1;
		std::vector<uint8_t> sucios((total + bloque - 1) / bloque, 0);
		const int n = rng() % 12;
		for (int k = 0; k < n; k++)
			for (size_t b = rng() % sucios.size(), e = std::min(sucios.size(), b + 1 + rng() % 5); b < e; b++)
				sucios[b] = 1;
		std::vector<uint8_t> trozos((total + Trozo - 1) / Trozo, 0);
		size_t ultimo = 0;
		for (const auto& [off, len] : Tramos(sucios, bloque, total))
		{
			orden = orden && off % Trozo == 0 && len % Trozo == 0 && len > 0 && off + len <= total && (ultimo == 0 || off > ultimo);
			ultimo = off + len;
			for (size_t t = off / Trozo; t < (off + len) / Trozo; t++)
				trozos[t] = 1;
		}
		std::vector<uint8_t> hacen(trozos.size(), 0);
		hacen[0] = 1;
		for (size_t i = 0; i < total; i += 64)
			if (sucios[i / bloque])
			{
				cubre = cubre && trozos[i / Trozo];
				hacen[i / Trozo] = 1;
			}
		justo = justo && hacen == trozos;
	}
	di("what is written covers each dirty block", cubre);
	di("and only the pieces they touch and the first one", justo);
	di("in whole pieces, in order, inside the file", orden);
	if (argc > 1)
	{
		std::vector<uint8_t> v(Tamano8);
		std::FILE* f = std::fopen(argv[1], "rb");
		const bool leida = f && std::fread(v.data(), v.size(), 1, f) == 1;
		if (f)
			std::fclose(f);
		di("the card to compare with was read", leida);
		constexpr size_t P = ForjaMcdRepair::PageRaw;
		const auto igual = [&](size_t a, size_t b) { return std::memcmp(&v[a * P], &ps2[a * P], (b - a) * P) == 0; };
		di("its superblock is the same, byte by byte", igual(0, 1));
		di("the rest of the first block too", igual(2, 16));
		di("and the list of the FAT", igual(16, 18));
		bool libres = true;
		for (size_t e = 0; e < 8192; e++)
		{
			const size_t en = (18 + e / 128) * P + e % 128 * 4;
			const uint32_t a = ForjaMcdRepair::ReadU32(&v[en]), b = ForjaMcdRepair::ReadU32(&ps2[en]);
			libres = libres && (a == b || (e < 8135 && (a & 0x80000000)));
		}
		di("its FAT differs only in clusters with files", libres);
		di("the root's two first entries: same mode and name", std::memcmp(&v[82 * P], &ps2[82 * P], 2) == 0 && std::memcmp(&v[83 * P], &ps2[83 * P], 8) == 0 &&
			std::memcmp(&v[82 * P + 64], &ps2[82 * P + 64], 32) == 0 && std::memcmp(&v[83 * P + 64], &ps2[83 * P + 64], 32) == 0);
	}
	if (argc > 2)
		if (std::FILE* f = std::fopen(argv[2], "wb"))
		{
			di("new card written", std::fwrite(ps2.data(), ps2.size(), 1, f) == 1);
			std::fclose(f);
		}
	return mal ? 1 : 0;
}
