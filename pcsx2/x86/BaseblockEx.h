// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#include "common/Assertions.h"

// Every potential jump point in the PS2's addressable memory has a BASEBLOCK
// associated with it. So that means a BASEBLOCK for every 4 bytes of PS2
// addressable memory.  Yay!
struct BASEBLOCK
{
	uptr m_pFnptr;

	__inline uptr GetFnptr() const { return m_pFnptr; }
	void __inline SetFnptr(uptr ptr) { m_pFnptr = ptr; }
};

// extra block info (only valid for start of fn)
struct BASEBLOCKEX
{
	uptr fnptr;
	u32 startpc;
	u32 size;    // The size in dwords (equivalent to the number of instructions)
	u32 x86size; // The size in byte of the translated x86 instructions

#ifdef PCSX2_DEVBUILD
	// Could be useful to instrument the block
	//u32 visited; // number of times called
	//u64 ltime; // regs it assumes to have set already
#endif
};

// 419 in the app, "Lista de bloques por trozos". This was one array of all the blocks in the order of their address: each new block moved half
// of it on average to make its place, 1.4 MB with the 118,000 blocks of Grand Theft Auto: San Andreas, 400 times a second while the port made
// its code ahead (memmove, 5 % of the EE's thread and the second level cache of four cores emptied each time), and most of the 5 slow seconds
// after a save state's load (28,000 blocks in Bully). Now the same order in pieces of up to 256 blocks: a new block moves at most its piece.
// The indexes are still the positions in the whole list.
class BaseBlockArray
{
	static constexpr u32 PIECE = 256;
	struct Piece
	{
		BASEBLOCKEX blocks[PIECE];
	};

	std::vector<std::unique_ptr<Piece>> pieces;
	std::vector<std::unique_ptr<Piece>> spare; // of the ones clear() and erase() left
	std::vector<u32> first; // each piece's first startpc
	std::vector<u32> base; // each piece's first index
	u32 _Size = 0;
	mutable size_t recent = 0; // 421 in the app: the piece of the last index asked for: most are the one next to it

	u32 count(size_t piece) const
	{
		return (piece + 1 < base.size() ? base[piece + 1] : _Size) - base[piece];
	}

	std::unique_ptr<Piece> take()
	{
		if (spare.empty())
			return std::make_unique<Piece>();
		std::unique_ptr<Piece> piece = std::move(spare.back());
		spare.pop_back();
		return piece;
	}

	// The last piece that starts at or before startpc (0 if none does). There is one at least.
	size_t piece_of(u32 startpc) const
	{
		const size_t at = std::upper_bound(first.begin(), first.end(), startpc) - first.begin();
		return at ? at - 1 : 0;
	}

	// How many of a piece's blocks start at or before startpc.
	u32 upto(size_t piece, u32 startpc) const
	{
		const BASEBLOCKEX* b = pieces[piece]->blocks;
		return static_cast<u32>(std::upper_bound(b, b + count(piece), startpc, [](u32 pc, const BASEBLOCKEX& block) { return pc < block.startpc; }) - b);
	}

public:
	BASEBLOCKEX* insert(u32 startpc, uptr fnptr)
	{
		if (pieces.empty())
		{
			pieces.push_back(take());
			first.push_back(startpc);
			base.push_back(0);
		}
		size_t piece = piece_of(startpc);
		u32 n = count(piece);
		if (n == PIECE) // full: its second half to a piece of its own
		{
			constexpr u32 half = PIECE / 2;
			std::unique_ptr<Piece> next = take();
			std::memcpy(next->blocks, pieces[piece]->blocks + half, (PIECE - half) * sizeof(BASEBLOCKEX));
			first.insert(first.begin() + piece + 1, next->blocks[0].startpc);
			base.insert(base.begin() + piece + 1, base[piece] + half);
			pieces.insert(pieces.begin() + piece + 1, std::move(next));
			if (startpc >= first[piece + 1])
				piece++;
			n = half;
		}

		BASEBLOCKEX* const blocks = pieces[piece]->blocks;
		const u32 at = upto(piece, startpc);
		pxAssert(at == n || blocks[at].startpc > startpc);
		std::memmove(blocks + at + 1, blocks + at, (n - at) * sizeof(BASEBLOCKEX));
		std::memset(blocks + at, 0, sizeof(BASEBLOCKEX));
		blocks[at].startpc = startpc;
		blocks[at].fnptr = fnptr;
		if (at == 0)
			first[piece] = startpc;
		for (size_t i = piece + 1; i < base.size(); i++)
			base[i]++;
		_Size++;
		return blocks + at;
	}

	// The last block that starts at or before startpc; the first one if none does (as the old binary search); -1 with no blocks.
	int last_index(u32 startpc) const
	{
		if (_Size == 0)
			return -1;
		const size_t piece = piece_of(startpc);
		const u32 n = upto(piece, startpc);
		return static_cast<int>(base[piece] + (n ? n - 1 : 0));
	}

	BASEBLOCKEX& operator[](int idx) const
	{
		const u32 at = static_cast<u32>(idx);
		size_t piece = recent;
		if (piece >= base.size() || at < base[piece] || at - base[piece] >= count(piece))
		{
			piece = std::upper_bound(base.begin(), base.end(), at) - base.begin() - 1;
			recent = piece;
		}
		return pieces[piece]->blocks[at - base[piece]];
	}

	void clear()
	{
		for (std::unique_ptr<Piece>& piece : pieces)
			spare.push_back(std::move(piece));
		pieces.clear();
		first.clear();
		base.clear();
		_Size = 0;
	}

	__fi u32 size() const
	{
		return _Size;
	}

	// The blocks from index `from` up to, not including, `to`.
	void erase(s32 from, s32 to)
	{
		u32 left = static_cast<u32>(to - from);
		size_t piece = std::upper_bound(base.begin(), base.end(), static_cast<u32>(from)) - base.begin() - 1;
		u32 at = static_cast<u32>(from) - base[piece];
		while (left != 0)
		{
			const u32 n = count(piece), gone = std::min(left, n - at);
			BASEBLOCKEX* const blocks = pieces[piece]->blocks;
			std::memmove(blocks + at, blocks + at + gone, (n - at - gone) * sizeof(BASEBLOCKEX));
			for (size_t i = piece + 1; i < base.size(); i++)
				base[i] -= gone;
			_Size -= gone;
			left -= gone;
			if (gone == n) // nothing left in it
			{
				spare.push_back(std::move(pieces[piece]));
				pieces.erase(pieces.begin() + piece);
				first.erase(first.begin() + piece);
				base.erase(base.begin() + piece);
			}
			else
			{
				first[piece] = blocks[0].startpc;
				piece++;
			}
			at = 0;
		}
	}
};

// 419 in the app: the jumps to each address (a std::multimap: a node of its own for each of ~200,000 jumps, found by ~18 steps from node to
// node). Now one list of jumps, chained by address, and a table with where each address's chain starts.
class ForjaBlockLinks
{
	static constexpr u32 NONE = 0xffffffffu;
	struct Jump
	{
		uptr at;
		u32 next;
	};
	struct Slot
	{
		u32 pc, head;
	};
	std::vector<Jump> jumps;
	std::vector<Slot> table;
	u32 used = 0;

	size_t slot_of(u32 pc) const
	{
		const size_t mask = table.size() - 1;
		size_t i = (pc >> 2) * 2654435761u >> 7 & mask;
		while (table[i].head != NONE && table[i].pc != pc)
			i = (i + 1) & mask;
		return i;
	}

public:
	ForjaBlockLinks()
		: table(0x8000, Slot{0, NONE})
	{
	}

	void insert(u32 pc, uptr at)
	{
		if (used * 2 >= table.size())
		{
			std::vector<Slot> old(table.size() * 2, Slot{0, NONE});
			old.swap(table);
			for (const Slot& s : old)
				if (s.head != NONE)
					table[slot_of(s.pc)] = s;
		}
		Slot& s = table[slot_of(pc)];
		if (s.head == NONE)
			used++;
		s.pc = pc;
		jumps.push_back({at, s.head});
		s.head = static_cast<u32>(jumps.size() - 1);
	}

	template <typename F>
	void each(u32 pc, F f) const
	{
		for (u32 i = table[slot_of(pc)].head; i != NONE; i = jumps[i].next)
			f(jumps[i].at);
	}

	void clear()
	{
		jumps.clear();
		if (used)
			std::fill(table.begin(), table.end(), Slot{0, NONE});
		used = 0;
	}
};

class BaseBlocks
{
protected:
	ForjaBlockLinks links; // 419 in the app
	uptr recompiler;
	bool go_on = false; // 423 in the app: a jump to a block that isn't there goes on at the instruction after it (iR5900.cpp, "Salidas cortas")
	BaseBlockArray blocks;

public:
	BaseBlocks()
		: recompiler(0)
	{
	}

	void SetJITCompile(const void *recompiler_, bool go_on_ = false)
	{
		recompiler = reinterpret_cast<uptr>(recompiler_);
		go_on = go_on_;
	}

	BASEBLOCKEX* New(u32 startpc, uptr fnptr);
	int LastIndex(u32 startpc) const;
	//BASEBLOCKEX* GetByX86(uptr ip);

	__fi int Index(u32 startpc) const
	{
		int idx = LastIndex(startpc);

		if (idx == -1)
			return -1;
		const BASEBLOCKEX& b = blocks[idx];
		if ((startpc < b.startpc) || ((b.size) && (startpc >= b.startpc + b.size * 4)))
			return -1;
		else
			return idx;
	}

	__fi BASEBLOCKEX* operator[](int idx)
	{
		if (idx < 0 || idx >= (int)blocks.size())
			return 0;

		return &blocks[idx];
	}

	__fi BASEBLOCKEX* Get(u32 startpc)
	{
		return (*this)[Index(startpc)];
	}

	__fi void Remove(int first, int last)
	{
		pxAssert(first <= last);
		int idx = first;
		do
		{
			pxAssert(idx <= last);

			//u32 startpc = blocks[idx].startpc;
			links.each(blocks[idx].startpc, [this](uptr at) { *(u32*)at = go_on ? NotYet(at) : recompiler - (at + 4); });

			if (IsDevBuild)
			{
				// Clear the first instruction to 0xcc (breakpoint), as a way to assert if some
				// static jumps get left behind to this block.  Note: Do not clear more than the
				// first byte, since this code is called during exception handlers and event handlers
				// both of which expect to be able to return to the recompiled code.

				BASEBLOCKEX effu(blocks[idx]);
				memset((void*)effu.fnptr, 0xcc, 1);
			}
		} while (idx++ < last);

		// TODO: remove links from this block?
		blocks.erase(first, last + 1);
	}

	void Link(u32 pc, s32* jumpptr);

	// With go_on: where a jump to a block that isn't there goes, from the instruction after it. 493 in the app: a call (the function's, with
	// the return's code after it: iR5900.cpp, ForjaCallLink) goes past that code, to the two instructions that find the block.
	static constexpr u32 CALL_NOT_YET = 1 + 5 + 5 + 5;
	static u32 NotYet(uptr at) { return *(const u8*)(at - 1) == 0xe8 ? CALL_NOT_YET : 0; }

	// 421 in the app: removes every block with code in [from, to), and only those (not the ones `keep` says, by their start); `gone` is told
	// each one's start. `longest`: no block of the list is longer than that, in bytes. A long block (the 216's) can hold shorter ones that end
	// before it does, so the first block that ends before `from` is not the end of the search: the one that starts `longest` before it is.
	template <typename Keep, typename Gone>
	u32 RemoveOver(u32 from, u32 to, u32 longest, Keep keep, Gone gone)
	{
		u32 removed = 0;
		int run = -1, i = LastIndex(to - 4);
		for (; i >= 0; i--)
		{
			const BASEBLOCKEX& b = blocks[i];
			if (b.startpc + longest <= from)
				break;
			const bool over = b.startpc < to && b.startpc + b.size * 4 > from && !keep(b.startpc);
			if (over)
			{
				gone(b.startpc);
				removed++;
				if (run < 0)
					run = i;
			}
			else if (run >= 0)
			{
				Remove(i + 1, run);
				run = -1;
			}
		}
		if (run >= 0)
			Remove(i + 1, run);
		return removed;
	}

	__fi void Reset()
	{
		blocks.clear();
		links.clear();
	}
};

#define PC_GETBLOCK_(x, reclut) ((BASEBLOCK*)(reclut[((u32)(x)) >> 16] + (x) * (sizeof(BASEBLOCK) / 4)))

/**
 * Add a page to the recompiler lookup table
 *
 * Will associate `reclut[pagebase + pageidx]` with `mapbase[mappage << 14]`
 * Will associate `hwlut[pagebase + pageidx]` with `pageidx << 16`
 */
static inline void recLUT_SetPage(uptr reclut[0x10000], u32 hwlut[0x10000],
                                  BASEBLOCK* mapbase, uint pagebase, uint pageidx, uint mappage)
{
	// this value is in 64k pages!
	uint page = pagebase + pageidx;

	pxAssert(page < 0x10000);
	reclut[page] = (uptr)&mapbase[((s32)mappage - (s32)page) << 14];
	if (hwlut)
		hwlut[page] = 0u - (pagebase << 16);
}

static_assert(sizeof(BASEBLOCK) == 8, "BASEBLOCK is not 8 bytes");
