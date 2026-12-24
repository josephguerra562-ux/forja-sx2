// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+
//
// 527 in the app: [Forja] RecogerGuiones, "the scripts' garbage before the game runs out of memory".
//
// Bully's missions are Lua 5.0 scripts, and in practice Lua's own collector never runs in the middle of one: the game collects by hand at a
// few moments (the fades between places) and then turns it off, or leaves it for when the scripts hold twice what was alive, 1.4 MB. Until the
// next one everything the scripts drop stays in the game's 11 MB heap, which has 0.2-0.35 MB left on a good day. A mission
// that makes tables in every frame fills it, and the game doesn't survive that: the 526 caught it on the console (Improved Expert Mod, 2026-12-24,
// the player is knocked out and the game loads another place) asking the disc for ever for a file that isn't there, because the stream it
// opened in memory came back null, with 0 bytes free and 250 KB of dropped tables. "60 FPS donde quepa" makes it likelier: the scripts run
// in every frame, so twice as often.
//
// Here, at each vsync: when that heap has little left and there is garbage to win, the collector's threshold goes to 1 and Lua collects at its
// next check, one of its own safe points. It is a word of the game's data, not its code. Once done, the threshold the game had goes back.
//
// Nothing is known by address: the Lua state is found by its shape (a thread whose global state points back to it) and the heap is the one that
// holds it (its start, end, used and total add up).

#pragma once

#include "Common.h"
#include "Memory.h"

#include <algorithm>

namespace ForjaGuiones
{
	// Under LOW bytes left, with GARBAGE or more made since the last collection. HARD: with so little left, whatever there is.
	// LOW measured in the PC's bank (Bully, 12 games each, 60 FPS): the least left with 176 KB is 147-163 KB; with 256, 175-210; with 320, the same.
	static constexpr u32 LOW = 256 * 1024, GARBAGE = 64 * 1024, HARD = 64 * 1024, HARD_GARBAGE = 12 * 1024;
	static constexpr u32 ASKED = 1, OFF = 64u << 20;

	struct State
	{
		u32 lua = 0, global = 0, heap = 0; // addresses in the game's memory
		u32 live = 0; // what was left after the last collection
		u32 saved = 0; // the game's own threshold while ours is there
		u32 asked_blocks = 0, asked_vsyncs = 0;
		bool asked = false;
		// for the log
		u32 collections = 0, longest_wait = 0, least_left = ~0u;
		u64 collected = 0;
	};

	__fi static u32 Word(u32 addr)
	{
		return *reinterpret_cast<const u32*>(eeMem->Main + (addr & 0x01fffffcu));
	}

	__fi static bool Pointer(u32 p)
	{
		return (p & 3) == 0 && p >= 0x00100000u && p < 0x01fffe00u;
	}

	// The main lua_State of Lua 5.0 on the PS2 (lu_byte tt at +4, l_G at +16) and its global_State (strt {hash, nuse, size}, GCthreshold +32,
	// nblocks +36, mainthread +60).
	static bool IsLua(u32 lua)
	{
		if (!Pointer(lua) || (Word(lua + 4) & 0xffu) != 8)
			return false;
		const u32 g = Word(lua + 16);
		if (!Pointer(g) || Word(g + 60) != lua || !Pointer(Word(g)))
			return false;
		const u32 size = Word(g + 8), blocks = Word(g + 36);
		return size >= 32 && size <= 0x40000u && (size & (size - 1)) == 0 && blocks > 0x4000u && blocks < 0x02000000u;
	}

	// The game's heap: {?, start, end, ..., +64 used, +68 total}.
	static bool IsHeap(u32 heap, u32 inside)
	{
		if (heap + 72 >= 0x02000000u)
			return false;
		const u32 start = Word(heap + 4), end = Word(heap + 8);
		if (!Pointer(start) || end <= start || end > 0x02000000u || inside < start || inside >= end || end - start < 0x100000u)
			return false;
		const u32 used = Word(heap + 64), total = Word(heap + 68);
		return total <= end - start && end - start - total < 0x1000u && used <= total && used > total / 4;
	}

	static bool Find(State& s)
	{
		u32 lua = 0;
		for (u32 a = 0x00100000u; a < 0x00900000u && !lua; a += 4)
			if (IsLua(Word(a)))
				lua = Word(a);
		for (u32 a = 0x00100000u; a < 0x00900000u && lua; a += 4)
			if (IsHeap(a, lua))
			{
				s = {};
				s.lua = lua;
				s.global = Word(lua + 16);
				s.heap = a;
				return true; // live stays 0: what is there may be garbage already (a state saved in the middle of a mission)
			}
		return false;
	}

	// At each vsync, on the EE's thread. False when what was found is no longer there (another game, a reset). `look`: only measure.
	static bool Vsync(State& s, bool look)
	{
		if (!IsLua(s.lua) || Word(s.lua + 16) != s.global || !IsHeap(s.heap, s.lua))
			return false;
		const u32 limit = Word(s.global + 32), blocks = Word(s.global + 36), left = Word(s.heap + 68) - Word(s.heap + 64);
		s.least_left = std::min(s.least_left, left);
		if (look && !s.asked)
			return true;
		if (s.asked)
		{
			s.asked_vsyncs++;
			s.longest_wait = std::max(s.longest_wait, s.asked_vsyncs);
			if (limit == ASKED)
				return true;
			// Collected: Lua leaves twice what is alive. The game had it off (1e9 KB): off again.
			s.asked = false;
			s.collections++;
			s.collected += s.asked_blocks > blocks ? s.asked_blocks - blocks : 0;
			s.live = blocks;
			if (s.saved >= OFF && limit < OFF)
				memWrite32(s.global + 32, s.saved);
			return true;
		}
		s.live = std::min(s.live, blocks); // the game collected
		const u32 garbage = blocks - s.live;
		if (limit != ASKED && ((left < LOW && garbage >= GARBAGE) || (left < HARD && garbage >= HARD_GARBAGE)))
		{
			s.saved = limit;
			s.asked = true;
			s.asked_vsyncs = 0;
			s.asked_blocks = blocks;
			memWrite32(s.global + 32, ASKED);
		}
		return true;
	}
} // namespace ForjaGuiones
