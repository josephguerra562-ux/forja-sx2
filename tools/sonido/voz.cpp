// SPDX-FileCopyrightText: 2027 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// ForjaVoz.h against the SPU2's own loop (Mixer.cpp), sample by sample, over a made-up memory:
//   clang++ -std=c++20 -O2 -I. -Ipcsx2 tools/sonido/voz.cpp -o voz && ./voz [cases]
#include "pcsx2/SPU2/ForjaVoz.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using ForjaVoz::Estado;

static std::vector<s16> s_mem(0x100000);

// As DecodeSamples + UpdatePitch + ConsumeSamples do it (and ForjaReplayStoppedVoice up to the 709).
static void Uno(Estado& e)
{
	e.marcas = static_cast<u8>(s_mem[e.next & 0xFFFF8] >> 8);
	if ((e.marcas & 4) && !e.fijo)
		e.inicio = e.next & 0xFFFF8;
	if (static_cast<int>(e.escrito - e.leido) <= 12)
	{
		e.escrito += 4;
		e.next = (e.next + 1) & 0xFFFFF;
		if ((e.next & 7) == 0)
		{
			if (e.marcas & 1)
			{
				e.acabo = true;
				e.next = e.inicio;
				e.calla |= !(e.marcas & 2);
			}
			e.next = (e.next + 1) & 0xFFFFF;
			e.cruzo = true;
		}
	}
	e.sp += static_cast<s32>(e.paso);
	e.leido += static_cast<u32>(e.sp >> 12);
	e.sp &= 0xfff;
}

static bool Igual(const Estado& a, const Estado& b)
{
	return a.next == b.next && a.inicio == b.inicio && a.escrito == b.escrito && a.leido == b.leido && a.sp == b.sp && a.marcas == b.marcas &&
		   a.cruzo == b.cruzo && a.acabo == b.acabo && a.calla == b.calla;
}

int main(int argc, char** argv)
{
	const long casos = argc > 1 ? std::atol(argv[1]) : 400000;
	std::mt19937 g(7);
	const auto d = [&g](u32 n) { return static_cast<u32>(g() % n); };
	long malos = 0, pasos = 0;
	double lento = 0, rapido = 0;
	const auto cabecera = [](u32 b) { return static_cast<s32>(static_cast<u16>(s_mem[b])); };
	for (long c = 0; c < casos; c++)
	{
		if (c % 2000 == 0) // another memory: few loops, many, or any bits at all
		{
			const u32 clase = d(3);
			for (u32 b = 0; b < s_mem.size(); b += 8)
				s_mem[b] = static_cast<s16>(clase == 2 ? g() : d(clase ? 3 : 40) ? 0x0200 : d(8) << 8);
		}
		Estado e;
		const bool nueva = d(4) == 0; // just keyed on
		e.next = d(50) ? d(0x100000) : 0xFFFF0 + d(16);
		if ((e.next & 7) == 0 && d(20))
			e.next++;
		e.inicio = d(3) ? (e.next & 0xFFFF8) - 8 * std::min(e.next >> 3, d(6)) : d(0x20000) * 8;
		e.leido = nueva ? 0 : g();
		e.escrito = nueva ? 0 : e.leido + d(20);
		e.sp = nueva ? 0 : d(0x1000);
		static constexpr u32 pasos_de[] = {0, 1, 0x400, 0xfff, 0x1000, 0x1001, 0x2000, 0x3ffe, 0x3fff};
		e.paso = d(2) ? pasos_de[d(9)] : d(0x4000);
		e.fijo = d(3) == 0;
		e.marcas = static_cast<u8>(d(8));
		Estado a = e, b = e;
		const u32 total = d(5) ? d(600) : d(30) ? d(12) : 20000;
		const auto t0 = std::chrono::steady_clock::now();
		for (u32 i = 0; i < total; i++)
			Uno(a);
		const auto t1 = std::chrono::steady_clock::now();
		for (u32 quedan = total; quedan != 0 || total == 0;) // in one go, or in any pieces
		{
			const u32 n = d(2) ? quedan : std::min(quedan, 1 + d(200));
			if (!ForjaVoz::Avanza(b, n, cabecera))
				std::abort();
			quedan -= n;
			if (total == 0)
				break;
		}
		rapido += std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
		lento += std::chrono::duration<double>(t1 - t0).count();
		pasos += total;
		if (!Igual(a, b) && malos++ < 5)
			std::printf("MAL caso %ld: n=%u paso=%x next %x -> %x y no %x, inicio %x / %x, marcas %x / %x, escrito %u / %u, leido %u / %u, sp %x / %x\n", c, total, e.paso,
				e.next, b.next, a.next, b.inicio, a.inicio, b.marcas, a.marcas, b.escrito, a.escrito, b.leido, a.leido, b.sp, a.sp);
	}
	std::printf("%ld casos, %ld muestras: %ld distintos; %.2f ns la muestra una a una, %.3f de golpe\n", casos, pasos, malos, lento * 1e9 / pasos, rapido * 1e9 / pasos);
	return malos != 0;
}
