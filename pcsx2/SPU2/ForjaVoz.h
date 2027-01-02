// SPDX-FileCopyrightText: 2027 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// Forja SX2 (710 in the app): where a voice reads, many samples later, without going through them one by one. It is what DecodeSamples,
// UpdatePitch and ConsumeSamples (Mixer.cpp) do to the address: each sample reads its block's header and, with 12 samples or less ahead, takes
// one word of four; then the pitch consumes. A sample consumes 4 at most, so after n of them it has taken as many words as it takes to have
// more than 12 ahead, or n if it is still filling up: that is a division, and the words are gone over a block at a time.
// tools/sonido/voz.cpp checks it against the loop, sample by sample.
#pragma once

#include "common/Pcsx2Defs.h"

#include <algorithm>

namespace ForjaVoz
{
	constexpr u8 kFin = 1, kSigue = 2, kInicio = 4; // a block's flags: the last one of a loop, which goes on, and the first one

	struct Estado
	{
		u32 next = 0, inicio = 0; // NextA and LoopStartA
		u32 escrito = 0, leido = 0; // DecPosWrite and DecPosRead
		s32 sp = 0;
		u32 paso = 0; // the pitch, 0x3fff at most
		bool fijo = false; // LoopMode: the game set the loop's start itself
		u8 marcas = 0; // LoopFlags
		// what happened on the way
		bool cruzo = false, acabo = false, calla = false; // it went into another block, by a block with kFin, and by one without kSigue
	};

	// The words taken in the first n samples.
	inline u32 Palabras(const Estado& e, u32 n)
	{
		if (n == 0)
			return 0;
		const u32 leido = e.leido + static_cast<u32>((static_cast<u64>(static_cast<u32>(e.sp)) + static_cast<u64>(n - 1) * e.paso) >> 12);
		const s32 hay = static_cast<s32>(e.escrito - leido);
		return hay > 12 ? 0 : std::min(n, static_cast<u32>(12 - hay) / 4 + 1);
	}

	// n samples on. cabecera(block) -> the block's header (its first 16 bits), or less than 0: it can't be known, and the state is left half way.
	template <typename Cabecera>
	inline bool Avanza(Estado& e, u32 n, const Cabecera& cabecera)
	{
		if (n == 0)
			return true;
		const auto mira = [&](u32 bloque) {
			const s32 c = cabecera(bloque);
			if (c < 0)
				return false;
			e.marcas = static_cast<u8>(c >> 8);
			if ((e.marcas & kInicio) && !e.fijo)
				e.inicio = bloque;
			return true;
		};
		const u32 todas = Palabras(e, n), antes = Palabras(e, n - 1);
		if (!mira(e.next & 0xFFFF8))
			return false;
		for (u32 k = todas; k != 0;)
		{
			const u32 quedan = 8 - (e.next & 7);
			if (k < quedan)
			{
				e.next = (e.next + k) & 0xFFFFF;
				break;
			}
			k -= quedan;
			e.next = (e.next + quedan) & 0xFFFFF;
			e.cruzo = true;
			if (e.marcas & kFin)
			{
				e.acabo = true;
				e.next = e.inicio;
				e.calla |= !(e.marcas & kSigue);
			}
			e.next = (e.next + 1) & 0xFFFFF;
			// The header of the new block is the next sample's. If it was the last one that came into it, nobody has read it.
			if ((k != 0 || antes == todas) && !mira(e.next & 0xFFFF8))
				return false;
		}
		const u64 sp = static_cast<u64>(static_cast<u32>(e.sp)) + static_cast<u64>(n) * e.paso;
		e.escrito += todas * 4;
		e.leido += static_cast<u32>(sp >> 12);
		e.sp = static_cast<s32>(sp & 0xfff);
		return true;
	}
} // namespace ForjaVoz
