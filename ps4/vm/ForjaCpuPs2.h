// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 628 in the app (asked for by the players, 2026-12-31: mods and home-made programs): the steps of the "Velocidad del CPU de la PS2" row, with 150, 180, 200
// and 300 % over the 130 % where it ended. Only the numbers: no PS4 headers.
// Up to 130 % a step is PCSX2's EECycleRate (-6..1). Over it, EECycleRate stays at 1 and [Forja] EEPorciento says the real per cent, the way the
// games' own factory profiles already go up to 300 (403, 406): the code of the game changes speed without being made again, and the CPU
// automático comes down from it as from the 130.
#pragma once

#include <algorithm>
#include <iterator>

namespace ForjaCpuPs2
{
	constexpr int Porcientos[] = {27, 31, 36, 50, 60, 75, 100, 130, 150, 180, 200, 300};
	constexpr int Menor = -6, Igual = 0, PasoDe130 = 1, Mayor = 5; // the steps: 0 is the PS2's own speed
	static_assert(Mayor - Menor + 1 == static_cast<int>(std::size(Porcientos)));

	constexpr int Limitar(int paso, bool con_altas) { return std::clamp(paso, Menor, con_altas ? Mayor : PasoDe130); }
	constexpr int Porciento(int paso) { return Porcientos[std::clamp(paso, Menor, Mayor) - Menor]; }
	constexpr int CycleRate(int paso) { return std::clamp(paso, Menor, PasoDe130); } // what goes in EECycleRate
	constexpr int Fijo(int paso) { return paso > PasoDe130 ? Porciento(paso) : 0; } // and in EEPorciento: 0, nothing

	// The step of what a game runs with. EECycleRate 2 and 3 (180 and 300 %) come from PCSX2's database in a few games. A per cent written by hand
	// takes the step that is not over it.
	constexpr int Paso(int cycle_rate, int fijo)
	{
		if (cycle_rate >= 3)
			return Mayor;
		if (cycle_rate == 2)
			return PasoDe130 + 2;
		if (cycle_rate < PasoDe130 || fijo <= 130)
			return std::max(cycle_rate, Menor);
		int paso = PasoDe130;
		while (paso < Mayor && Porciento(paso + 1) <= fijo)
			paso++;
		return paso;
	}
} // namespace ForjaCpuPs2
