// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <atomic>
#include <cstring>
#include <smmintrin.h>

// 585 in the app, "Vertices ya hechos". The VU1's programs by hand that write their packets where they're sent from ("VU1 directo", 580) had the
// numbers of each vertex in registers, laid them out as the GIF wants them (64 bytes: ST and Q, RGBA, FOG, XYZ2), and the GS's front thread read
// them, from another core's lines, to make its own 32 bytes: it was the most expensive thing it did. Here they go out as the front wants them
// (GSVertex). Only in what goes to PATH1's buffer: the VU1's memory has the usual packet.
//
// A piece, in place of a GIF tag and its vertices: the mark, the tag as it was, and the vertices. The mark is a tag of a kind that no game sends
// (FLG 3) as long as what follows, with the EOP of the other one: whoever only counts qwords goes over it well. GSState::Transfer knows it always,
// so this can be turned on and off at any time, and what it can't take as it is (or a GS dump) it puts back as it was (Unmake).
//
// "Parejas": nearly all of them come two by two, the same strip again with another texture. All that the second one has of its own is ST and the
// alpha: with kPair, only the first half of its vertices goes (16 bytes: S, T, RGBA, Q), and the rest is read in the first one, in the same packet.
//
// "Tiras sabidas": with the vertices already there, the front still had to look at each of them: which triangles are drawn, the box they take and the
// least and the most of everything (GSVertexTrace). It was two thirds of what a strip cost it. Know does all of it at once (Known), and then there's
// only to copy (GSState::ForjaKnownStrip). g_known says who does it. 1: the front itself, when the piece comes. 2: the VU thread, that sends it with
// the piece (kKnown), between the mark and the vertices: it has them in its first cache, but it's full (200 in the app: the front went from 17.7 to
// 10 ms a frame, and the frames came slower). What it depends on is in the GS's registers (the scissor and XYOFFSET), that the front publishes
// (Limits) each time they change: nearly never. A Known says which ones it was made with.
namespace ForjaHechos
{
	extern std::atomic<int> g_on; // ForjaVU1ManoShadow.cpp; 0: the usual packets
	extern std::atomic<int> g_pairs; // the same; 0: every piece whole
	extern std::atomic<int> g_known; // the same; who looks at the triangles: 0, ForjaStrip8 as it copies; 1, the front, before; 2, the VU thread
	extern std::atomic<u64> g_pieces; // written so (the VU thread's)
	extern std::atomic<u64> g_unmade; // and put back by the GS (its own)

	constexpr u32 kHead = 32; // bytes before the vertices
	constexpr u32 kVertex = 32; // S, T, RGBA, Q; X and Y (16 bits each), Z, 0 (UV), F
	constexpr u32 kMost = 64; // vertices: a bit each in the mark
	constexpr u64 kEop = 0x8000, kLoops = 0x7fff;
	constexpr u64 kFog = 1ull << 46; // the F is the vertices' (if not, it's 0 there and the GS's own goes on)
	constexpr u64 kOddQ = 1ull << 47; // some Q may be 0 or not a number, which the GS changes
	constexpr u64 kMark = 3ull << 58 | 0x9ull << 60 | 0x2a5ull << 48 | 0x0585beefull << 16; // (FLG, NREG, PRIM's bits and the unused ones)
	constexpr u64 kPair = 1ull << 45; // the second one of a pair
	constexpr u64 kKnown = 1ull << 44; // there's a Known between the mark and the vertices (never with kPair: the first one has both)
	constexpr u64 kFixed = ~(kEop | kLoops | kFog | kOddQ | kPair | kKnown);

	// What the front works out from its registers for ForjaStrip8 (GSState::ForjaStripLimits has the explanation).
	struct alignas(16) Limits
	{
		__m128i add_x, add_y, low_x, low_y, high_x, high_y;
		__m128i add, off; // [x, y, x, y], for the box in pixels
		u32 native; // 1: at the PS2's resolution
		u32 csr; // the MXCSR of the thread that would do it: the divisions have to round the same
		u32 zero[2];
	};
	struct Known
	{
		u64 drawn; // a bit for each vertex that ends a triangle that is drawn
		u32 limits; // which ones these are for; 0: none, there's nothing here
		u32 vertices; // of the triangles drawn: the least and the most are of these. 0: they weren't worked out
		s32 box[4]; // of the triangles drawn, in pixels, before the scissor
		__m128i least, most; // X and Y, by 16 bits; Z; 0; F
		struct Strip
		{
			float st_least[2], st_most[2]; // ST by Q
			u32 color_least;
			float q_least;
			u32 color_most;
			float q_most;
		} strip[2]; // this one, and the second one of its pair
	};
	static_assert(sizeof(Known) == 128 && sizeof(Limits) == 144);

	struct alignas(16) Head
	{
		u64 mark;
		u64 hidden; // a bit for each vertex whose triangle isn't drawn (ADC). kPair: the bytes back to the first one's mark, which has them
		u64 tag, regs;
		__fi u32 Count() const { return static_cast<u32>(tag & kLoops); }
		__fi bool Pair() const { return (mark & kPair) != 0; }
		// The one that has the XYZ, F and hidden of this one's vertices.
		__fi const Head& First() const { return *reinterpret_cast<const Head*>(reinterpret_cast<const u8*>(this) - (Pair() ? hidden : 0)); }
		__fi const Known* Told() const { return (mark & kKnown) ? reinterpret_cast<const Known*>(this + 1) : nullptr; }
		__fi const u8* Vertices() const { return reinterpret_cast<const u8*>(this + 1) + ((mark & kKnown) ? sizeof(Known) : 0); }
		__fi u32 Qwords() const { return 2 + ((mark & kKnown) ? sizeof(Known) / 16 : 0) + (Pair() ? 1 : 2) * Count(); }
	};
	static_assert(sizeof(Head) == kHead);

	static __fi bool Is(const void* qword)
	{
		u64 v;
		std::memcpy(&v, qword, 8);
		return (v & kFixed) == kMark;
	}
	// tag, regs: the GIF tag's.
	static __fi void PutHead(void* to, u64 tag, u64 regs, u64 hidden, bool fog, bool odd_q, bool known = false)
	{
		const u64 n = tag & kLoops;
		const Head h = {(kMark | (tag & kEop) | (fog ? kFog : 0) | (odd_q ? kOddQ : 0) | (known ? kKnown : 0)) + 1 + 2 * n + (known ? sizeof(Known) / 16 : 0),
			hidden & (~0ull >> (64 - n)), tag, regs};
		std::memcpy(to, &h, sizeof(h));
	}
	// back: to the first one's.
	static __fi void PutPairHead(void* to, u64 tag, u64 regs, u64 back, bool fog, bool odd_q)
	{
		const Head h = {kMark | kPair | (tag & kEop) | (1 + (tag & kLoops)) | (fog ? kFog : 0) | (odd_q ? kOddQ : 0), back, tag, regs};
		std::memcpy(to, &h, sizeof(h));
	}
	// The lists of registers that go so: STQ, RGBA, FOG or nothing, and XYZ2.
	constexpr u32 kWithFog = 0x5a12, kNoFog = 0x5f12;

	// One vertex, from its four qwords. size: all of it, or its first half.
	static __fi void Make(u8* to, const u8* from, bool fog, u32 size = kVertex)
	{
		const auto word = [from](u32 qw, u32 lane) { u32 v; std::memcpy(&v, from + qw * 16 + lane * 4, 4); return v; };
		const u32 v[8] = {word(0, 0), word(0, 1), (word(1, 0) & 0xff) | (word(1, 1) & 0xff) << 8 | (word(1, 2) & 0xff) << 16 | word(1, 3) << 24, word(0, 2),
			(word(3, 0) & 0xffff) | word(3, 1) << 16, word(3, 2), 0, fog ? word(2, 3) >> 4 & 0xff : 0};
		std::memcpy(to, v, size);
	}
	// A piece's packet as it was, but for the bits that the GIF doesn't look at: 16 + 64 * Count() bytes.
	static __fi void Unmake(u8* to, const u8* piece)
	{
		const Head& h = *reinterpret_cast<const Head*>(piece);
		const Head& first = h.First();
		std::memcpy(to, &h.tag, 16);
		const u8 *from = h.Vertices(), *point = first.Vertices() + 16;
		to += 16;
		for (u32 i = 0; i < h.Count(); i++, from += h.Pair() ? 16 : kVertex, point += kVertex, to += 64)
		{
			u32 v[8];
			std::memcpy(v, from, 16);
			std::memcpy(v + 4, point, 16);
			const u32 q[16] = {v[0], v[1], v[3], 0, v[2] & 0xff, v[2] >> 8 & 0xff, v[2] >> 16 & 0xff, v[2] >> 24, 0, 0, 0, v[7] << 4,
				v[4] & 0xffff, v[4] >> 16, v[5], static_cast<u32>(first.hidden >> i & 1) << 15};
			std::memcpy(to, q, sizeof(q));
		}
	}

	// The limits that the front uses now, by their number (0: none yet), and the last eight different ones. Only the front writes here.
	struct Published
	{
		std::atomic<u32> id;
		Limits k;
	};
	constexpr u32 kPublished = 8;
	extern Published g_published[kPublished];
	extern std::atomic<u32> g_limits;
	// The VU thread's copy of them. 0: there are none, or they are changing right now.
	static __fi u32 Now(Limits& mine, u32& mine_id)
	{
		const u32 id = g_limits.load(std::memory_order_acquire);
		if (id != mine_id) [[unlikely]]
		{
			mine_id = 0;
			if (id == 0)
				return 0;
			const Published& p = g_published[id % kPublished];
			std::memcpy(&mine, &p.k, sizeof(mine));
			std::atomic_thread_fence(std::memory_order_acquire);
			if (p.id.load(std::memory_order_relaxed) != id)
				return 0;
			mine_id = id;
		}
		return id;
	}

	// A strip's Known: the same questions as GSState::ForjaStrip8 (made ones), and what GSState::ForjaRunAdd adds up.
	// a: its vertices; b: the halves of the second one of its pair (Two). It works under the front's MXCSR, and leaves the one it finds (Front: it's
	// that thread, so it's there). n: 4 or more.
	template <bool native, bool Two, bool Front>
	static __noinline void Know(Known& to, u32 id, const Limits& k, const u8* a, const u8* b, u32 n, u64 hidden)
	{
		const auto at = [](const void* p) __attribute__((always_inline)) { return _mm_loadu_si128(static_cast<const __m128i*>(p)); };
		// The points, each coordinate apart. From two before them to seven after them is read too, and what there is doesn't matter.
		alignas(16) u16 apart[2][8 + kMost + 8];
		_mm_store_si128(reinterpret_cast<__m128i*>(apart[0]), _mm_setzero_si128());
		_mm_store_si128(reinterpret_cast<__m128i*>(apart[1]), _mm_setzero_si128());
		u16 *const x = apart[0] + 8, *const y = apart[1] + 8;
		for (u32 i = 0; i < n; i += 8)
		{
			const u8* const p = a + i * kVertex + 16;
			const auto two = [&](u32 l) __attribute__((always_inline)) { // x x' y y'
				if (i + 8 <= n) [[likely]]
					return _mm_unpacklo_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(p + l * kVertex)), _mm_load_si128(reinterpret_cast<const __m128i*>(p + (l + 1) * kVertex)));
				const u32 left = n - 1 - i; // nothing past the last one is read
				return _mm_unpacklo_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(p + (l < left ? l : left) * kVertex)),
					_mm_load_si128(reinterpret_cast<const __m128i*>(p + (l + 1 < left ? l + 1 : left) * kVertex)));
			};
			const __m128i ab = _mm_unpacklo_epi32(two(0), two(2)), cd = _mm_unpacklo_epi32(two(4), two(6));
			_mm_store_si128(reinterpret_cast<__m128i*>(x + i), _mm_unpacklo_epi64(ab, cd));
			_mm_store_si128(reinterpret_cast<__m128i*>(y + i), _mm_unpackhi_epi64(ab, cd));
		}
		u64 drawn = 0;
		__m128i before = _mm_setzero_si128();
		for (u32 i = 0; i < n; i += 8)
		{
			const __m128i x0 = at(x + i), y0 = at(y + i);
			const __m128i same = _mm_and_si128(_mm_cmpeq_epi16(x0, at(x + i - 1)), _mm_cmpeq_epi16(y0, at(y + i - 1))); // two vertices the same
			__m128i bad = _mm_or_si128(same, _mm_alignr_epi8(same, before, 14));
			before = same;
			bad = _mm_or_si128(bad, _mm_and_si128(_mm_cmpeq_epi16(x0, at(x + i - 2)), _mm_cmpeq_epi16(y0, at(y + i - 2))));
			const auto unit = [](__m128i w, __m128i add) __attribute__((always_inline)) {
				w = _mm_adds_epu16(w, add);
				return native ? _mm_srli_epi16(w, 4) : _mm_xor_si128(w, _mm_set1_epi16(-32768));
			};
			const __m128i lx = unit(_mm_min_epu16(_mm_min_epu16(x0, at(x + i - 1)), at(x + i - 2)), k.add_x);
			const __m128i ly = unit(_mm_min_epu16(_mm_min_epu16(y0, at(y + i - 1)), at(y + i - 2)), k.add_y);
			__m128i hx = unit(_mm_max_epu16(_mm_max_epu16(x0, at(x + i - 1)), at(x + i - 2)), k.add_x);
			__m128i hy = unit(_mm_max_epu16(_mm_max_epu16(y0, at(y + i - 1)), at(y + i - 2)), k.add_y);
			if constexpr (!native) // where a pixel begins isn't in it
			{
				const auto open = [](__m128i w) __attribute__((always_inline)) {
					return _mm_adds_epi16(w, _mm_cmpeq_epi16(_mm_and_si128(w, _mm_set1_epi16(15)), _mm_setzero_si128()));
				};
				hx = open(hx);
				hy = open(hy);
				bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpgt_epi16(lx, hx), _mm_cmpgt_epi16(ly, hy)));
			}
			bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpeq_epi16(lx, hx), _mm_cmpeq_epi16(ly, hy))); // empty
			bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpgt_epi16(lx, k.low_x), _mm_cmpgt_epi16(ly, k.low_y)));
			const __m128i yes = _mm_andnot_si128(bad, _mm_and_si128(_mm_cmpgt_epi16(hx, k.high_x), _mm_cmpgt_epi16(hy, k.high_y)));
			drawn |= static_cast<u64>(static_cast<u32>(_mm_movemask_epi8(_mm_packs_epi16(yes, _mm_setzero_si128())))) << i;
		}
		drawn &= ~(hidden | 3) & (~0ull >> (64 - n)); // (the first two have no triangle)
		to.drawn = drawn;
		to.limits = id;
		to.vertices = 0;
		if (drawn == 0)
			return;

		const u32 was = Front ? 0 : _mm_getcsr();
		if constexpr (!Front)
			_mm_setcsr(k.csr);
		__asm__ __volatile__("" : "+r"(a), "+r"(b)); // (the compiler doesn't know that the divisions depend on it)
		const u64 used = drawn | drawn >> 1 | drawn >> 2;
		__m128i half_min = _mm_set1_epi32(-1), half_max = _mm_setzero_si128(), word_min = half_min, word_max = half_max, color_min = half_min, color_max = half_max;
		__m128 st_min = _mm_set1_ps(3.402823466e+38f), st_max = _mm_set1_ps(-3.402823466e+38f), sum = _mm_setzero_ps();
		for (u64 those = used; those != 0;)
		{
			const u32 from = static_cast<u32>(__builtin_ctzll(those));
			const u64 after = those + (1ull << from); // 0: up to the 64th
			u32 run = (after ? static_cast<u32>(__builtin_ctzll(after)) : 64) - from;
			those &= after;
			const u8 *p = a + from * kVertex, *q = Two ? b + from * 16 : nullptr;
			const auto two = [&](size_t first, size_t second) __attribute__((always_inline)) { // two of the strip, or one of each of the pair's
				const __m128i a0 = _mm_load_si128(reinterpret_cast<const __m128i*>(p + first * kVertex));
				const __m128i b0 = _mm_load_si128(reinterpret_cast<const __m128i*>(Two ? q + first * 16 : p + second * kVertex));
				const __m128i high = _mm_unpackhi_epi32(a0, b0); // [colour, colour, Q, Q] (a pair's Qs are the same)
				const __m128i by = _mm_shuffle_epi32(high, _MM_SHUFFLE(3, 3, 2, 2));
				const __m128 st = _mm_div_ps(_mm_castsi128_ps(_mm_unpacklo_epi64(a0, b0)), _mm_castsi128_ps(by));
				sum = _mm_add_ps(sum, st); // (not a number if any of them isn't)
				st_min = _mm_min_ps(st_min, st);
				st_max = _mm_max_ps(st_max, st);
				color_min = _mm_min_epu8(color_min, high);
				color_max = _mm_max_epu8(color_max, high);
				const auto place = [&](const u8* from, __m128i own_q) __attribute__((always_inline)) { // Q goes with Z and the fog: as words they are in the same order
					const __m128i w = _mm_blend_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(from + 16)), own_q, 0x30);
					half_min = _mm_min_epu16(half_min, w);
					half_max = _mm_max_epu16(half_max, w);
					word_min = _mm_min_epu32(word_min, w);
					word_max = _mm_max_epu32(word_max, w);
				};
				place(p + first * kVertex, high);
				if constexpr (!Two)
					place(p + second * kVertex, by);
			};
			if (run & 1)
			{
				two(0, 0);
				p += kVertex;
				q += 16;
			}
			for (run /= 2; run != 0; run--, p += 2 * kVertex)
			{
				two(0, 1);
				if constexpr (Two)
				{
					two(1, 1);
					q += 32;
				}
			}
		}
		if constexpr (!Two)
		{
			st_min = _mm_min_ps(st_min, _mm_movehl_ps(st_min, st_min));
			st_max = _mm_max_ps(st_max, _mm_movehl_ps(st_max, st_max));
			color_min = _mm_min_epu8(color_min, _mm_shuffle_epi32(color_min, _MM_SHUFFLE(1, 1, 1, 1)));
			color_max = _mm_max_epu8(color_max, _mm_shuffle_epi32(color_max, _MM_SHUFFLE(1, 1, 1, 1)));
		}
		__asm__ __volatile__("" : "+x"(st_min), "+x"(st_max), "+x"(sum));
		if constexpr (!Front)
			_mm_setcsr(was);

		// The box of the triangles drawn is their vertices'.
		__m128i box = _mm_add_epi32(_mm_cvtepu16_epi32(_mm_unpacklo_epi32(half_min, half_max)), k.add);
		box = _mm_min_epi32(box, _mm_set1_epi32(0xffff));
		if constexpr (native)
			box = _mm_sub_epi32(_mm_srli_epi32(box, 4), _mm_srai_epi32(k.off, 4));
		else
		{
			const __m128i shut = _mm_and_si128(_mm_cmpeq_epi32(_mm_and_si128(box, _mm_set1_epi32(15)), _mm_setzero_si128()), _mm_cmpgt_epi32(box, _mm_setzero_si128()));
			box = _mm_add_epi32(box, _mm_and_si128(shut, _mm_setr_epi32(0, 0, -1, -1)));
			box = _mm_add_epi32(_mm_srai_epi32(_mm_sub_epi32(box, k.off), 4), _mm_setr_epi32(0, 0, 1, 1));
		}
		_mm_storeu_si128(reinterpret_cast<__m128i*>(to.box), box);
		const __m128i none = _mm_setzero_si128();
		to.least = _mm_blend_epi16(_mm_blend_epi16(word_min, half_min, 0x03), none, 0x30);
		to.most = _mm_blend_epi16(_mm_blend_epi16(word_max, half_max, 0x03), none, 0x30);
		// Without the trace: a coordinate that isn't a number, or a Q under 0 (as words they are the other way round). The front adds it up then.
		if (((_mm_movemask_ps(_mm_cmpunord_ps(sum, sum)) | (_mm_movemask_ps(_mm_castsi128_ps(word_max)) & 4)) & 15) != 0) [[unlikely]]
			return;
		to.vertices = static_cast<u32>(__builtin_popcountll(used));
		// [the color's least, Q's, the color's most, Q's]
		const __m128i q = _mm_unpackhi_epi64(_mm_slli_epi64(word_min, 32), _mm_slli_epi64(word_max, 32));
		for (u32 s = 0; s < (Two ? 2u : 1u); s++)
		{
			__m128* const out = reinterpret_cast<__m128*>(&to.strip[s]);
			out[0] = s ? _mm_movehl_ps(st_max, st_min) : _mm_movelh_ps(st_min, st_max);
			const __m128i c = _mm_unpacklo_epi64(s ? _mm_srli_epi64(color_min, 32) : color_min, s ? _mm_srli_epi64(color_max, 32) : color_max);
			out[1] = _mm_castsi128_ps(_mm_blend_epi16(c, q, 0xcc));
		}
	}

	// The second one of a pair, when the front does it: it comes later, and all that it has of its own is ST and the colours (and Q, that is the same).
	// b: its halves; used: the vertices of some triangle that is drawn. False: without the trace, as above.
	static __noinline bool KnowHalves(Known::Strip& to, const u8* b, u64 used)
	{
		__m128i low = _mm_set1_epi32(-1), high = _mm_setzero_si128(), color_min = low, color_max = high;
		__m128 st_min = _mm_set1_ps(3.402823466e+38f), st_max = _mm_set1_ps(-3.402823466e+38f), sum = _mm_setzero_ps();
		for (u64 those = used; those != 0;)
		{
			const u32 from = static_cast<u32>(__builtin_ctzll(those));
			const u64 after = those + (1ull << from); // 0: up to the 64th
			u32 run = (after ? static_cast<u32>(__builtin_ctzll(after)) : 64) - from;
			those &= after;
			const u8* p = b + from * 16;
			const auto two = [&](size_t second) __attribute__((always_inline)) {
				const __m128i a0 = _mm_load_si128(reinterpret_cast<const __m128i*>(p)), b0 = _mm_load_si128(reinterpret_cast<const __m128i*>(p + second * 16));
				const __m128i rest = _mm_unpackhi_epi32(a0, b0); // [colour, colour, Q, Q]
				const __m128 st = _mm_div_ps(_mm_castsi128_ps(_mm_unpacklo_epi64(a0, b0)), _mm_castsi128_ps(_mm_shuffle_epi32(rest, _MM_SHUFFLE(3, 3, 2, 2))));
				sum = _mm_add_ps(sum, st);
				st_min = _mm_min_ps(st_min, st);
				st_max = _mm_max_ps(st_max, st);
				color_min = _mm_min_epu8(color_min, rest);
				color_max = _mm_max_epu8(color_max, rest);
				low = _mm_min_epu32(low, rest);
				high = _mm_max_epu32(high, rest);
			};
			if (run & 1)
			{
				two(0);
				p += 16;
			}
			for (run /= 2; run != 0; run--, p += 32)
				two(1);
		}
		if ((_mm_movemask_ps(_mm_cmpunord_ps(sum, sum)) | (_mm_movemask_ps(_mm_castsi128_ps(high)) & 12)) != 0) [[unlikely]]
			return false;
		__m128* const out = reinterpret_cast<__m128*>(&to);
		out[0] = _mm_movelh_ps(_mm_min_ps(st_min, _mm_movehl_ps(st_min, st_min)), _mm_max_ps(st_max, _mm_movehl_ps(st_max, st_max)));
		const __m128i c = _mm_unpacklo_epi64(_mm_min_epu8(color_min, _mm_srli_epi64(color_min, 32)), _mm_max_epu8(color_max, _mm_srli_epi64(color_max, 32)));
		const __m128i q = _mm_unpackhi_epi64(_mm_min_epu32(low, _mm_slli_epi64(low, 32)), _mm_max_epu32(high, _mm_slli_epi64(high, 32)));
		out[1] = _mm_castsi128_ps(_mm_blend_epi16(c, q, 0xcc));
		return true;
	}
} // namespace ForjaHechos
