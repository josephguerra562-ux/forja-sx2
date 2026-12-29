// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <atomic>
#include <smmintrin.h>

extern std::atomic<int> g_forja_gs_lotes; // GSState.cpp: 574 in the app, "Vértices por lotes" and this; 0: as before

// 574 in the app. The indices that VertexKick makes for a strip: triangles (x, x+1, x+2), each one 1, 2 or 3 places after the one before. Then the
// vertices used are all of those from the first to the last, and each is used for the first time in order: no need to go one by one.
// False doesn't mean that they aren't, only that it has to be looked at the long way.
static __fi bool ForjaStripInOrder(const u16* ib, u32 begin, u32 end)
{
	alignas(16) static constexpr u16 not_first[12] = {0, 0xffff, 0xffff, 0, 0xffff, 0xffff, 0, 0xffff, 0xffff, 0, 0xffff, 0xffff};
	const u32 n = end - begin;
	const u16* p = ib + begin;
	if (n < 3 || n % 3 != 0 || p[1] != p[0] + 1 || p[2] != p[0] + 2)
		return false;
	u32 i = 3;
	const __m128i one = _mm_set1_epi16(1), two = _mm_set1_epi16(2);
	__m128i bad = _mm_setzero_si128();
	const auto eight = [&](u32 at, u32 phase) __attribute__((always_inline)) {
		const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + at));
		const __m128i step = _mm_sub_epi16(v, _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + at - 3))); // 1..3 from the triangle before
		const __m128i next = _mm_sub_epi16(v, _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + at - 1))); // and right after its neighbour, if it is not the first
		bad = _mm_or_si128(bad, _mm_subs_epu16(_mm_sub_epi16(step, one), two));
		bad = _mm_or_si128(bad, _mm_and_si128(_mm_xor_si128(next, one), _mm_loadu_si128(reinterpret_cast<const __m128i*>(not_first + phase))));
	};
	for (; i + 24 <= n; i += 24)
	{
		eight(i, 0);
		eight(i + 8, 2);
		eight(i + 16, 1);
	}
	if (n >= 11)
	{
		for (; i + 8 <= n; i += 8)
			eight(i, i % 3);
		if (i < n)
			eight(n - 8, (n - 8) % 3);
		return _mm_testz_si128(bad, bad) != 0;
	}
	bool wrong = false;
	for (; i < n; i += 3)
		wrong |= static_cast<u16>(p[i] - p[i - 3] - 1) > 2 || p[i + 1] != p[i] + 1 || p[i + 2] != p[i] + 2;
	return !wrong;
}
