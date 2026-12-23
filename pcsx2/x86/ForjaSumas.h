// SPDX-License-Identifier: GPL-3.0+
#pragma once

#include "common/Pcsx2Types.h"

// Forja SX2, 426 in the app, "Sumas sin saltos" ([Forja] EESumas). The EE's adder keeps a single guard bit: of the operand with the smaller
// exponent, the bits shifted out past it do not count (iFPU.cpp, FPU_ADD_SUB). That was the exponents taken to two integer registers, up to
// four jumps that depend on the data, a mask made with a shift and taken back: some 21 x86 instructions of the 42 written, for 5 % of the
// game's instructions in Bully. Here both masks come from a table, by the difference of the exponents: 8 instructions, no jumps, and the
// same two values go into the same addition. tools/sumas/prueba.cpp checks one against the other.
struct ForjaSumas
{
	// By (exponent of d - exponent of t) & 511; 3 more, for the 16-byte read of the last.
	u32 d[512 + 3];
	u32 t[512 + 3];

	// What the operand with the smaller exponent keeps, `less` below the other.
	static constexpr u32 Mask(int less)
	{
		return less <= 0 ? 0xffffffffu : less >= 25 ? 0x80000000u : 0xffffffffu << (less - 1);
	}

	constexpr ForjaSumas()
		: d{}
		, t{}
	{
		for (int i = 0; i < 512; i++)
		{
			const int diff = i < 256 ? i : i - 512;
			d[i] = Mask(-diff);
			t[i] = Mask(diff);
		}
	}
};

// 445 in the app: one table for both FPU recompilers (iFPU.cpp and iFPUd.cpp, "FPU exacto"), and what picks the exponents.
alignas(64) inline constexpr ForjaSumas s_forja_add_masks;
alignas(16) inline constexpr u32 s_forja_exponent[4] = {0x7f800000, 0x7f800000, 0x7f800000, 0x7f800000};
