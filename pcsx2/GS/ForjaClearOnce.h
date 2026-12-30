// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 378 in the app (test version): "Borrado una vez" ([Forja] GSBorradoUnaVez). A frame's clears also go to the GS's local memory
// (GSRendererHW::ClearGSLocalMemory), megabytes of the same value each frame, while the draws go to the GPU's targets. Each whole page
// remembers the last clear it took (format, mask and value: doing it again leaves the page as it is); whatever writes that page in between
// forgets it. A clear whose pages all remember it has nothing to do.
// Mode: 0 off, 1 only checks (it writes as always), 2 on, comparing the first 4,096 pages and then 1 row in 64. A difference turns it off.
// Only the thread that owns the GS's memory touches this (the back one with "GS en dos hilos").
#pragma once

#include "common/Pcsx2Defs.h"
#include "GS/GSLocalMemory.h"
#include "GS/ForjaSubidas.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

namespace ForjaClearOnce
{
	extern std::atomic<int> g_mode; // GSState.cpp
	inline u64 s_tag[GS_MAX_PAGES] = {}; // 0: unknown
	inline u64 s_written = 0, s_skipped = 0, s_checked = 0, s_wrong = 0, s_resets = 0; // pages; s_resets: times everything was forgotten

	inline void Reset()
	{
		std::memset(s_tag, 0, sizeof(s_tag));
		s_resets++;
		ForjaSubidas::ForgetAll(); // 579: the same calls tell both
	}

	// Something else is about to write these pixels.
	inline void Forget(const GSOffset& off, const GSVector4i& r)
	{
		const bool own = std::exchange(ForjaSubidas::s_own, false); // 579: this one's an upload that says itself what its blocks hold now
		if (r.x < 0 || r.y < 0 || r.z > 2048 || r.w > 2048)
			Reset();
		else if (!r.rempty())
		{
			off.loopPages(r, [own](u32 page) {
				s_tag[page & (GS_MAX_PAGES - 1)] = 0;
				if (!own)
					ForjaSubidas::ForgetPage(page);
			});
		}
	}

	inline u64 Key(u32 format, u32 mask, u32 color)
	{
		return (static_cast<u64>(mask) << 32 | color) * 0x9E3779B97F4A7C15ull ^ (static_cast<u64>(format + 1) << 56 | 1u);
	}

	// `n` whole pages from `page` on, at `mem`: true when they already hold what the clear would leave ((x & keep) | value, by 16 bytes).
	inline bool Done(u32 page, u32 n, u64 key, const GSVector4i* mem, const GSVector4i& keep, const GSVector4i& value)
	{
		const int mode = g_mode.load(std::memory_order_relaxed);
		if (mode <= 0)
			return false;
		bool same = true;
		for (u32 i = 0; i < n; i++)
			same &= s_tag[(page + i) & (GS_MAX_PAGES - 1)] == key;
		if (!same)
		{
			for (u32 i = 0; i < n; i++)
				s_tag[(page + i) & (GS_MAX_PAGES - 1)] = key; // the caller writes them now
			s_written += n;
			return false;
		}
		static u32 s_turn = 0;
		if (mode == 1 || s_checked < 4096 || (++s_turn & 63) == 0)
		{
			s_checked += n;
			const GSVector4i* const end = mem + n * (GS_PAGE_SIZE / 16);
			GSVector4i diff = GSVector4i::zero();
			for (const GSVector4i* p = mem; p != end; p++)
				diff |= ((*p & keep) | value) ^ *p;
			if (!diff.eq(GSVector4i::zero()))
			{
				s_wrong += n;
				s_written += n;
				if (mode == 2)
				{
					g_mode.store(1, std::memory_order_relaxed);
					Reset();
				}
				return false;
			}
		}
		s_skipped += n;
		return mode == 2;
	}

	// 383 in the app: a clear of `n` whole pages from `page` on, at `mem`, one by one: a row of them had to remember it whole. What is written
	// goes around the cache where nothing of the page is kept: nobody reads it soon, and a store brought its line from memory first.
	inline void Pages(u32 page, u32 n, u64 key, GSVector4i* mem, const GSVector4i& keep, const GSVector4i& value)
	{
		constexpr u32 kQw = GS_PAGE_SIZE / 16;
		const bool whole = keep.eq(GSVector4i::zero());
		bool streamed = false;
		for (u32 i = 0; i < n; i++, mem += kQw)
		{
			if (Done((page + i) & (GS_MAX_PAGES - 1), 1, key, mem, keep, value))
				continue;
			ForjaSubidas::ForgetPage(page + i); // 579
			if (whole)
			{
				const __m128i v = value.m;
				__m128i* const p = reinterpret_cast<__m128i*>(mem);
				for (u32 q = 0; q < kQw; q += 4)
				{
					_mm_stream_si128(p + q, v);
					_mm_stream_si128(p + q + 1, v);
					_mm_stream_si128(p + q + 2, v);
					_mm_stream_si128(p + q + 3, v);
				}
				streamed = true;
			}
			else
			{
				for (u32 q = 0; q < kQw; q++)
					mem[q] = (mem[q] & keep) | value;
			}
		}
		if (streamed)
			_mm_sfence();
	}
} // namespace ForjaClearOnce
