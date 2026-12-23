// SPDX-FileCopyrightText: 2026 Forja SX2 contributors
// SPDX-License-Identifier: GPL-3.0+

// 415 in the app, [Forja] LecturasGrandes: when a game takes a picture back from the GS. Since the 146 every game's reads "don't wait": they
// get what the GS's own memory has, and what the graphics card drew is not there. For a sun's occlusion or a pixel's color that is fine. For a
// whole picture it is not: Dragon Ball Z Budokai Tenkaichi 4 takes the last frame back and blends it over the next (a hit's trail), and
// what it got was the Z buffer's values as colors: the noise at the start of a fight (2026-12-23).
// With 1, a read of a picture's size (Grande) waits for the graphics card and is right; the small ones go on as before.
// The table is for the log: each kind of read a game makes, once, and how it was answered.

#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <iterator>

namespace ForjaLecturas
{
	inline std::atomic<int> g_modo{0};
	inline bool g_precisa = false; // the GS's thread: the read being answered waits for the graphics card

	struct Tipo
	{
		uint32_t bp, bw, psm, w, h;
		uint64_t veces;
	};
	inline Tipo g_tipos[24];
	inline uint32_t g_n = 0; // the EE's thread
	inline uint64_t g_grandes = 0, g_chicas = 0;

	inline bool Grande(uint32_t w, uint32_t h) { return w * h >= 128 * 128; }

	inline void Olvida()
	{
		g_n = 0;
		g_grandes = g_chicas = 0;
	}

	// The EE's thread, each read (a part of one counts too): true when it has to be right.
	inline bool Mira(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t w, uint32_t h)
	{
		const bool grande = Grande(w, h);
		(grande ? g_grandes : g_chicas)++;
		const bool precisa = grande && g_modo.load(std::memory_order_relaxed) > 0;
		for (uint32_t i = 0; i < g_n; i++)
		{
			Tipo& t = g_tipos[i];
			if (t.bp == bp && t.bw == bw && t.psm == psm && t.w == w && t.h == h)
			{
				if ((++t.veces & 1023) == 0)
					std::printf("[lecturas] %llu of %ux%u from 0x%x (width %u, psm 0x%x)\n", static_cast<unsigned long long>(t.veces), w, h, bp, bw * 64, psm);
				return precisa;
			}
		}
		if (g_n < std::size(g_tipos))
		{
			g_tipos[g_n++] = {bp, bw, psm, w, h, 1};
			std::printf("[lecturas] new: %ux%u from 0x%x (width %u, psm 0x%x): %s\n", w, h, bp, bw * 64, psm,
				precisa ? "waits for the graphics card" : "without waiting");
			std::fflush(stdout);
		}
		return precisa;
	}
} // namespace ForjaLecturas
