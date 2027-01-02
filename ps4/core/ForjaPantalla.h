// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (643 in the app), "Pantalla al día": the delay that isn't of the network. Every picture waits for the TV's next refresh, and the flips go
// in a queue: one picture that comes late once, and from there on each one waits a whole refresh more behind it, because the game makes as many
// as the TV shows and the queue never empties (up to two of them: VulkanVideoOut's Depth). Nothing in the picture tells it: only the buttons.
//
// The flip thread measures how long each picture will wait, and the game begins its frames a little later, some tenths of ms at a time, until the
// one that waits the least of the last ones does so for kGuarda. No picture is left out. A queue also hides the pictures that come late, and
// without it each of those is a refresh with the one before: a game that has them often keeps its queue (kVeces).
// Only the logic: tools/en_linea/pantalla.cpp plays it in the PC.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace ForjaPantalla
{
	constexpr int kVentana = 90, kAntes = 8; // pictures of a look, and the ones before it that were already on their way
	constexpr std::uint32_t kGuarda = 4000, kPaso = 400, kNada = 1000, kMucho = 60000; // us: what is left, what each frame begins later, not worth it, too much
	constexpr std::uint32_t kGrande = 6000, kVeces = 2, kPlazo = 3600; // the ones over so many us, no more than kVeces in kPlazo frames

	inline std::atomic<bool> pedida{false}; // this game wants it (set at its start)
	inline std::atomic<std::uint32_t> mira{0}; // the look that the game's thread wants, 1 on; it never goes back
	inline std::atomic<std::uint64_t> visto{0}; // the last whole one: its number, and the us that the next to the least waited
	inline std::atomic<std::uint32_t> menor{0}, frenado_ms{0}; // for the log

	// How long a picture that is ready now waits: us of the same clock; antes: the flips that go before it; mostrado: when the last one was shown.
	inline std::uint32_t Espera(std::uint64_t ahora, std::uint64_t mostrado, std::uint32_t antes, std::uint32_t periodo)
	{
		if (periodo == 0 || mostrado == 0 || ahora < mostrado)
			return 0;
		return static_cast<std::uint32_t>(periodo - (ahora - mostrado) % periodo) + std::min(antes, 4u) * periodo;
	}

	// The flip thread's, at each flip.
	struct Vigia
	{
		std::uint32_t cual = 0, uno = ~0u, dos = ~0u, tarde = ~0u;
		int van = 0;
		void Cambio(std::uint32_t espera, std::uint32_t periodo)
		{
			if (const std::uint32_t quiere = mira.load(std::memory_order_acquire); quiere != cual)
				cual = quiere, uno = dos = tarde = ~0u, van = 0;
			if (cual == 0 || van > kAntes + kVentana || ++van <= kAntes)
				return;
			if (espera < uno)
				dos = uno, uno = espera;
			else if (espera < dos)
				dos = espera;
			if (espera > periodo / 2)
				tarde = std::min(tarde, espera);
			if (van == kAntes + kVentana) // the next to the least: one alone is a jerk
			{
				van++;
				// Some of them just make it and others just don't: the ones that don't are the measure, and all of them will.
				const std::uint32_t es = dos < kNada && tarde != ~0u ? tarde : dos;
				visto.store(static_cast<std::uint64_t>(cual) << 32 | es, std::memory_order_release);
			}
		}
	};

	// The game's thread, once a frame: the us that it has to begin later.
	struct Freno
	{
		std::uint32_t cual = 0, debe = 0, cuadro = 0, grandes[kVeces] = {}, van = 0;
		std::uint64_t en_total = 0;
		std::uint32_t Cuadro()
		{
			cuadro++;
			if (cual == 0)
				mira.store(cual = std::max(mira.load(std::memory_order_relaxed) + 1, 1u), std::memory_order_release); // never one that the flip thread knows
			const std::uint64_t v = visto.load(std::memory_order_acquire);
			if (debe == 0 && static_cast<std::uint32_t>(v >> 32) == cual)
			{
				const std::uint32_t espera = static_cast<std::uint32_t>(v);
				menor.store(espera, std::memory_order_relaxed);
				if (espera > kGuarda + kNada && espera < kMucho)
					debe = espera - kGuarda;
				if (debe > kGrande)
				{
					if (van >= kVeces && cuadro - grandes[van % kVeces] < kPlazo)
						debe = 0;
					else
						grandes[van++ % kVeces] = cuadro;
				}
				cual++;
				if (debe == 0)
					mira.store(cual, std::memory_order_release);
			}
			if (debe == 0)
				return 0;
			const std::uint32_t us = std::min(debe, kPaso);
			debe -= us;
			en_total += us;
			frenado_ms.store(static_cast<std::uint32_t>(en_total / 1000), std::memory_order_relaxed);
			if (debe == 0) // and another look, from here on
				mira.store(cual, std::memory_order_release);
			return us;
		}
	};

	inline Freno freno; // the game's thread's

	inline void Empieza(bool si) // before the game's first frame
	{
		freno = {};
		menor.store(0);
		frenado_ms.store(0);
		pedida.store(si);
	}
} // namespace ForjaPantalla
