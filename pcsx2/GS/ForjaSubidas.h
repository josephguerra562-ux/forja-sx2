// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 579 in the app: "Subidas por contenido". Some games bring their textures from the RAM again in every frame, always to the same
// few pages of the GS's memory (Battlefield 2: 2,500 uploads a frame to half a megabyte). The texture cache then forgot its Source with every
// upload and, at the next draw, read the texture back from the GS's memory only to find by its hash that it was the one of the frame before.
// Here each upload gets a hash of its bytes as they come (the front takes it while it copies them to the queue), and each block of the GS's
// memory remembers which piece of which upload it holds. A texture whose blocks are all known is named by them, without reading any.
// Whatever else writes the GS's memory goes through ForjaClearOnce's Forget and Reset, which leave those blocks unknown: as always then.
// Only the thread that owns the GS's memory touches this (the back one with "GS en dos hilos"), except Hash<true>, which keeps nothing.
//
// 590 in the app, "Subidas perezosas": with that, three of every four blocks Battlefield 2 uploads are covered by another upload
// before anybody reads them. So an upload of whole blocks isn't written in the GS's memory: its bytes stay where the front of "GS en dos
// hilos" left them (a second queue, only for these, of which the last 2.5 MB run are kept) and its blocks remember where. Whoever is about
// to read blocks calls Need (or NeedBlock); whoever is about to write them already called ForjaClearOnce's Forget or Reset; and an upload
// whose bytes the front needs back is written then. A block covered whole by a newer upload was never written, nor its bytes read: the
// front takes their hash and sends them straight to the memory, out of the caches.
#pragma once

#include "common/Pcsx2Defs.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSXXH.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

namespace ForjaSubidas
{
	extern std::atomic<int> g_on; // GSState.cpp: 0 as before, 1 on, 2 a comparison failed: as before until the next game
	static __fi bool On() { return g_on.load(std::memory_order_relaxed) == 1; }
	extern std::atomic<int> g_lazy; // GSState.cpp: 590 in the app, "Subidas perezosas": 0 they are written as they come, 1 when someone needs them

	struct alignas(64) Counters
	{
		u64 uploads = 0, blocks = 0; // known ones
		u64 same = 0, revived = 0, made = 0; // Sources found: nothing written since; written again with the same; new
		u64 hashes = 0; // texture hashes that didn't need the memory
		u64 checked = 0, wrong = 0;
		u64 late = 0, late_blocks = 0, late_written = 0; // 590: uploads and blocks left for later, and how many of those had to be written
	};
	inline Counters s_count;

	inline constexpr u32 kBlocks = GS_MAX_PAGES * 32;
	inline constexpr u8 kWhole = 0; // Parts: all of the block
	// The mipmaps' last levels and the palettes are smaller than a block: each block is the last upload that wrote it whole, with up to three
	// that wrote parts of it since, the oldest first.
	struct Over
	{
		u64 id[3];
		u8 part[3];
	};
	alignas(64) inline u64 s_id[kBlocks] = {}; // 0: unknown
	alignas(64) inline u8 s_overs[kBlocks] = {};
	alignas(64) inline Over s_over[kBlocks] = {};
	alignas(64) inline u8 s_page[GS_MAX_PAGES] = {}; // some block of the page is known
	inline bool s_own = false; // the write under way is an upload that Uploaded will note

	// The first 4,096 answers and then one of every 256 are worked out from the memory too.
	inline void Checked(bool same)
	{
		s_count.checked++;
		if (!same)
		{
			s_count.wrong++;
			g_on.store(2, std::memory_order_relaxed);
		}
	}

	static __fi u64 Mix(u64 h, u64 v)
	{
		h = (h ^ v) * 0x9E3779B97F4A7C15ull;
		h = (h ^ (h >> 32)) * 0xD6E8FEB86659FD93ull;
		return h ^ (h >> 29);
	}

	// The same for a run of values that are already hashes (blocks' names): one multiplication each.
	static __fi u64 Fold(u64 h, u64 v)
	{
		h = (h + v) * 0x9E3779B97F4A7C15ull;
		return h ^ (h >> 32);
	}

	// The formats whose blocks are whole in memory. The others are written as before and leave their blocks unknown.
	static __fi bool Knows(u32 psm)
	{
		return psm == PSMCT32 || psm == PSMCT16 || psm == PSMCT16S || psm == PSMT8 || psm == PSMT4;
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  590: what is still to be written
	// ---------------------------------------------------------------------------------------------------------------------------------
	void PutBlock(u8* dst, const u8* src, int pitch, u32 psm); // GSLocalMemoryMultiISA.cpp: a whole block, as WriteImage would

	struct Late // an upload
	{
		const u8* data;
		u64 blit; // BITBLTBUF
		s16 x, y, w, h;
		u16 from; // where it starts in the queue of uploads, in 64 bytes
		u16 first; // its first block
		u16 live; // blocks of it still to be written
		u16 needed; // and of those that were
	};
	static_assert(sizeof(Late) == 32);
	inline constexpr u32 kLates = 2048; // Battlefield 2 has 900 or so at a time
	inline constexpr u32 kLateRing = 4u << 20; // the queue of uploads
	inline constexpr u32 kLateBytes = 5u << 19; // of them already run, at most. The biggest one (a GIF packet) is half a megabyte
	alignas(64) inline Late s_late[kLates];
	// Each block's: s_late's number plus 1 (12 bits) and its first byte in Late::data, in 16s (20 bits: every format's block row starts at one).
	// 0: the block is as the memory says.
	alignas(64) inline u32 s_late_block[kBlocks] = {};
	static_assert(kLates < (1u << 12));
	alignas(64) inline u8 s_late_page[GS_MAX_PAGES] = {}; // maybe some block of it
	inline u32 s_late_first = 0, s_late_next = 0;
	// By the block an upload starts at: how it goes there. Writing it later reads bytes that have left the caches, three times what writing it
	// right away takes: below zero, less than one of every three were needed. The front looks at it, and counts what it sends to be written, to
	// try again; a count lost between the two threads only makes that sooner or later.
	alignas(64) inline s8 s_late_score[kBlocks] = {};
	static __fi int LateScore(u32 bn) { return __atomic_load_n(&s_late_score[bn & (kBlocks - 1)], __ATOMIC_RELAXED); }
	static __fi void LateScoreAdd(u32 bn, int add)
	{
		__atomic_store_n(&s_late_score[bn & (kBlocks - 1)], static_cast<s8>(std::clamp(LateScore(bn) + add, -12, 12)), __ATOMIC_RELAXED);
	}
	inline u8* s_late_vm = nullptr; // the GS's memory
	inline std::atomic<bool> s_late_may{false}; // ForjaGsDosHilos.cpp's Settle
	inline bool s_late_now = false; // the upload under way is in that queue
	inline u32 s_late_from = 0; // where

	static __fi bool AnyLate() { return s_late_first != s_late_next; }

	inline void WriteLate(u32 bn)
	{
		const u32 b = std::exchange(s_late_block[bn], 0u);
		Late& l = s_late[(b >> 20) - 1];
		l.live--;
		l.needed++;
		s_count.late_written++;
		const u32 psm = GIFRegBITBLTBUF{l.blit}.DPSM;
		PutBlock(s_late_vm + bn * 256, l.data + ((b & 0xFFFFFu) << 4), l.w * GSLocalMemory::m_psm[psm].trbpp >> 3, psm);
	}
	static __fi void NeedBlock(u32 bn)
	{
		bn &= kBlocks - 1;
		if (s_late_block[bn] != 0) [[unlikely]]
			WriteLate(bn);
	}
	inline void NeedPage(u32 page)
	{
		s_late_page[page] = 0;
		for (u32 bn = page * 32; bn < page * 32 + 32; bn++)
			NeedBlock(bn);
	}
	// The oldest, whatever is left of it.
	inline void FinishLate()
	{
		const Late& l = s_late[s_late_first % kLates];
		const GIFRegBITBLTBUF blit{l.blit};
		const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[blit.DPSM];
		LateScoreAdd(l.first, (l.needed + l.live) * 3 * psm.bs.x * psm.bs.y > l.w * l.h ? 4 : -2);
		if (l.live != 0)
		{
			const u32 rec = s_late_first % kLates + 1;
			const GSOffset off(psm.info, blit.DBP, blit.DBW, blit.DPSM);
			for (int y = l.y; y < l.y + l.h; y += psm.bs.y)
			{
				for (int x = l.x; x < l.x + l.w; x += psm.bs.x)
				{
					const u32 bn = off.bn(x, y) & (kBlocks - 1);
					if (s_late_block[bn] >> 20 == rec)
						WriteLate(bn);
				}
			}
		}
		s_late_first++;
	}
	inline void NeedAll()
	{
		while (AnyLate())
			FinishLate();
	}
	// These pixels are about to be read.
	inline void Need(const GSOffset& off, const GSVector4i& r)
	{
		if (!AnyLate() || r.rempty())
			return;
		if (r.x < 0 || r.y < 0 || r.z > 2048 || r.w > 2048)
		{
			NeedAll();
			return;
		}
		bool some = false;
		off.loopPages(r, [&some](u32 page) { some |= s_late_page[page & (GS_MAX_PAGES - 1)] != 0; });
		if (!some)
			return;
		const GSVector2i bs = GSLocalMemory::m_psm[off.psm()].bs;
		for (int y = r.y & ~(bs.y - 1); y < r.w; y += bs.y)
		{
			for (int x = r.x & ~(bs.x - 1); x < r.z; x += bs.x)
				NeedBlock(off.bn(x, y));
		}
	}
	// The queue of uploads is run up to `to`: from where it has to be kept.
	inline u32 LateFrom(u32 to)
	{
		while (AnyLate())
		{
			const Late& l = s_late[s_late_first % kLates];
			const u32 behind = static_cast<u32>(static_cast<u16>((to >> 6) - l.from)) << 6;
			if (l.live != 0 && behind <= kLateBytes)
				return to - behind;
			FinishLate();
		}
		return to;
	}
	// Is it worth it, there? The front's question, once for each upload.
	static __fi bool WorthBeingLate(const GIFRegBITBLTBUF& blit, int x, int y)
	{
		const u32 bn = GSOffset(GSLocalMemory::m_psm[blit.DPSM].info, blit.DBP, blit.DBW, blit.DPSM).bn(x, y);
		if (LateScore(bn) <= 0)
			return true;
		LateScoreAdd(bn, -1);
		return false;
	}
	// Whole blocks, and not the palettes: the draw behind reads them.
	static __fi bool CanBeLate(const GIFRegBITBLTBUF& blit, int x, int y, int w, int h, u32 bytes)
	{
		if (bytes < 256 || (blit.DPSM == PSMCT32 && bytes <= 1024) || !Knows(blit.DPSM))
			return false;
		const GSVector2i bs = GSLocalMemory::m_psm[blit.DPSM].bs;
		return ((x | w) & (bs.x - 1)) == 0 && ((y | h) & (bs.y - 1)) == 0;
	}

	static __fi void ForgetPage(u32 page)
	{
		page &= GS_MAX_PAGES - 1;
		if (s_late_page[page] != 0) [[unlikely]]
			NeedPage(page); // whoever writes there now, does it on top
		if (s_page[page] == 0)
			return;
		s_page[page] = 0;
		std::memset(&s_id[page * 32], 0, 32 * sizeof(u64));
		std::memset(&s_overs[page * 32], 0, 32);
	}
	inline void ForgetAll()
	{
		NeedAll();
		for (u32 p = 0; p < GS_MAX_PAGES; p++)
			ForgetPage(p);
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  The hash of an upload's bytes. Four lanes of AES rounds: 16 bytes a cycle, what a copy takes anyway.
	// ---------------------------------------------------------------------------------------------------------------------------------
#if defined(__AES__)
	// `away`: the copy goes straight to the memory, for bytes that most times nobody will read (dst aligned to 64, and room up to there).
	template <bool copy, bool away = false>
	__fi u64 Hash(u8* dst, const u8* src, u32 len)
	{
		__m128i a = _mm_set_epi64x(0x243F6A8885A308D3ull, 0x13198A2E03707344ull);
		__m128i b = _mm_set_epi64x(0xA4093822299F31D0ull, 0x082EFA98EC4E6C89ull);
		__m128i c = _mm_set_epi64x(0x452821E638D01377ull, 0xBE5466CF34E90C6Cull);
		__m128i d = _mm_set_epi64x(0xC0AC29B7C97C50DDull, 0x3F84D5B5B5470917ull);
		u32 i = 0;
		for (; i + 64 <= len; i += 64)
		{
			const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
			const __m128i y = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 16));
			const __m128i z = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 32));
			const __m128i w = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 48));
			if constexpr (away)
			{
				_mm_stream_si128(reinterpret_cast<__m128i*>(dst + i), x);
				_mm_stream_si128(reinterpret_cast<__m128i*>(dst + i + 16), y);
				_mm_stream_si128(reinterpret_cast<__m128i*>(dst + i + 32), z);
				_mm_stream_si128(reinterpret_cast<__m128i*>(dst + i + 48), w);
			}
			else if constexpr (copy)
			{
				_mm_store_si128(reinterpret_cast<__m128i*>(dst + i), x);
				_mm_store_si128(reinterpret_cast<__m128i*>(dst + i + 16), y);
				_mm_store_si128(reinterpret_cast<__m128i*>(dst + i + 32), z);
				_mm_store_si128(reinterpret_cast<__m128i*>(dst + i + 48), w);
			}
			a = _mm_aesenc_si128(a, x);
			b = _mm_aesenc_si128(b, y);
			c = _mm_aesenc_si128(c, z);
			d = _mm_aesenc_si128(d, w);
		}
		if (i < len)
		{
			alignas(16) u8 rest[64] = {};
			std::memcpy(rest, src + i, len - i);
			if constexpr (copy)
				std::memcpy(dst + i, src + i, len - i);
			a = _mm_aesenc_si128(a, _mm_load_si128(reinterpret_cast<const __m128i*>(rest)));
			b = _mm_aesenc_si128(b, _mm_load_si128(reinterpret_cast<const __m128i*>(rest + 16)));
			c = _mm_aesenc_si128(c, _mm_load_si128(reinterpret_cast<const __m128i*>(rest + 32)));
			d = _mm_aesenc_si128(d, _mm_load_si128(reinterpret_cast<const __m128i*>(rest + 48)));
		}
		if constexpr (away)
			_mm_sfence(); // before the packet that says where they are
		const __m128i k = _mm_set_epi64x(static_cast<s64>(len * 0x9E3779B97F4A7C15ull), 0x9216D5D98979FB1Bull);
		a = _mm_aesenc_si128(_mm_aesenc_si128(a, k), b);
		c = _mm_aesenc_si128(_mm_aesenc_si128(c, k), d);
		a = _mm_aesenc_si128(_mm_aesenc_si128(a, c), k);
		a = _mm_aesenc_si128(_mm_aesenc_si128(a, k), k);
		return static_cast<u64>(_mm_cvtsi128_si64(a)) ^ static_cast<u64>(_mm_extract_epi64(a, 1));
	}
#else
	template <bool copy, bool away = false>
	__fi u64 Hash(u8* dst, const u8* src, u32 len)
	{
		if constexpr (copy)
			std::memcpy(dst, src, len);
		return GSXXH3_64bits(src, len);
	}
#endif

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  Parts of a block
	// ---------------------------------------------------------------------------------------------------------------------------------
	struct Parts
	{
		static constexpr u32 kMost = 200;
		u32 n = 1; // 0 is the whole block
		u32 key[256] = {}; // a hash table of them
		u8 at[256] = {};
		alignas(32) u64 bits[kMost][8] = {{~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull}}; // the block's 512 half bytes
	};
	inline Parts s_parts;

	// The number of a rectangle of a block, in pixels of the format. `ok` false: no room for one more.
	inline u8 Part(u32 psm, u32 x0, u32 y0, u32 x1, u32 y1, bool& ok)
	{
		const GSLocalMemory::psm_t& p = GSLocalMemory::m_psm[psm];
		if (x0 == 0 && y0 == 0 && x1 >= static_cast<u32>(p.bs.x) && y1 >= static_cast<u32>(p.bs.y))
			return kWhole;
		const u32 key = psm | x0 << 6 | y0 << 11 | x1 << 15 | y1 << 21 | 1u << 31;
		u32 h = (key * 0x9E3779B1u) >> 24;
		for (; s_parts.key[h] != 0; h = (h + 1) & 255)
		{
			if (s_parts.key[h] == key)
				return s_parts.at[h];
		}
		if (s_parts.n == Parts::kMost)
		{
			ok = false;
			return kWhole;
		}
		const u32 i = s_parts.n++;
		const GSOffset off(p.info, 0, 2, psm);
		const u32 half = p.bpp / 4;
		for (u32 y = y0; y < y1; y++)
		{
			for (u32 x = x0; x < x1; x++)
			{
				const u32 at = off.pa(x, y) * half;
				for (u32 j = at; j < at + half; j++)
					s_parts.bits[i][(j >> 6) & 7] |= 1ull << (j & 63);
			}
		}
		s_parts.key[h] = key;
		s_parts.at[h] = static_cast<u8>(i);
		return static_cast<u8>(i);
	}
	static __fi bool Inside(u8 a, u8 b) // a is all in b
	{
		const __m256d x = _mm256_load_pd(reinterpret_cast<const double*>(&s_parts.bits[a][0]));
		const __m256d y = _mm256_load_pd(reinterpret_cast<const double*>(&s_parts.bits[a][4]));
		const __m256d out = _mm256_or_pd(_mm256_andnot_pd(_mm256_load_pd(reinterpret_cast<const double*>(&s_parts.bits[b][0])), x),
			_mm256_andnot_pd(_mm256_load_pd(reinterpret_cast<const double*>(&s_parts.bits[b][4])), y));
		return _mm256_testz_si256(_mm256_castpd_si256(out), _mm256_castpd_si256(out)) != 0;
	}

	inline void Wrote(u32 bn, u8 part, u64 id)
	{
		s_page[bn >> 5] = 1;
		if (part == kWhole)
		{
			s_id[bn] = id;
			s_overs[bn] = 0;
			return;
		}
		Over& o = s_over[bn];
		u32 n = 0;
		for (u32 i = 0; i < s_overs[bn]; i++)
		{
			if (o.part[i] == part || Inside(o.part[i], part))
				continue; // nothing left of it
			o.part[n] = o.part[i];
			o.id[n++] = o.id[i];
		}
		if (n == 3)
		{
			s_id[bn] = 0; // so the pixels of the oldest, not kept, aren't taken for what was under it
			o.part[0] = o.part[1], o.id[0] = o.id[1];
			o.part[1] = o.part[2], o.id[1] = o.id[2];
			n = 2;
		}
		o.part[n] = part;
		o.id[n] = id;
		s_overs[bn] = static_cast<u8>(n + 1);
	}

	// What a part of the block holds: the uploads that show in it, the newest first. 0: some pixel isn't known.
	inline u64 PartName(u32 bn, u8 want)
	{
		const Over& o = s_over[bn];
		__m256d x = _mm256_load_pd(reinterpret_cast<const double*>(&s_parts.bits[want][0]));
		__m256d y = _mm256_load_pd(reinterpret_cast<const double*>(&s_parts.bits[want][4]));
		u64 h = 0;
		for (u32 i = s_overs[bn]; i-- > 0;)
		{
			const __m256d a = _mm256_load_pd(reinterpret_cast<const double*>(&s_parts.bits[o.part[i]][0]));
			const __m256d b = _mm256_load_pd(reinterpret_cast<const double*>(&s_parts.bits[o.part[i]][4]));
			const __m256i seen = _mm256_castpd_si256(_mm256_or_pd(_mm256_and_pd(a, x), _mm256_and_pd(b, y)));
			if (_mm256_testz_si256(seen, seen))
				continue;
			h = Mix(h, o.id[i]);
			x = _mm256_andnot_pd(a, x);
			y = _mm256_andnot_pd(b, y);
			const __m256i left = _mm256_castpd_si256(_mm256_or_pd(x, y));
			if (_mm256_testz_si256(left, left))
				return h | 1;
		}
		return s_id[bn] != 0 ? (Mix(h, s_id[bn]) | 1) : 0;
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  Uploads and textures
	// ---------------------------------------------------------------------------------------------------------------------------------
	// Whether each block of this upload ends up with one piece of it (else, two rows of it land on the same block, or it goes around).
	static __fi bool Plain(const GIFRegBITBLTBUF& blit, int x, int y, int w, int h)
	{
		if (!Knows(blit.DPSM) || w <= 0 || h <= 0 || x + w > 2048 || y + h > 2048)
			return false;
		const GSVector2i pgs = GSLocalMemory::m_psm[blit.DPSM].pgs;
		const int wide = static_cast<int>(blit.DBW) * 64 / pgs.x; // pages
		const int high = (y + h + pgs.y - 1) / pgs.y;
		return wide > 0 && x + w <= wide * pgs.x && wide * high < static_cast<int>(GS_MAX_PAGES);
	}

	// The upload is whole: its blocks' names. It must be called right before writing it. `late`: where its bytes stay, not to write it.
	inline void Uploaded(const GIFRegBITBLTBUF& blit, int x, int y, int w, int h, u64 hash, const u8* late, u8* vm)
	{
		const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[blit.DPSM];
		const GSOffset off(psm.info, blit.DBP, blit.DBW, blit.DPSM);
		const int bw = psm.bs.x, bh = psm.bs.y;
		const u64 seed = Mix(hash, static_cast<u64>(blit.DPSM) | static_cast<u64>(w) << 8);
		const bool whole = ((x | w) & (bw - 1)) == 0 && ((y | h) & (bh - 1)) == 0;
		const bool any = AnyLate();
		s_count.uploads++;
		u32 rec = 0;
		const u32 pitch = static_cast<u32>(w) * psm.trbpp >> 3;
		if (late)
		{
			if (s_late_next - s_late_first == kLates)
				FinishLate();
			rec = s_late_next++ % kLates;
			s_late[rec] = {late, blit.U64, static_cast<s16>(x), static_cast<s16>(y), static_cast<s16>(w), static_cast<s16>(h),
				static_cast<u16>(s_late_from >> 6), static_cast<u16>(off.bn(x, y) & (kBlocks - 1)), static_cast<u16>(w / bw * (h / bh)), 0};
			s_late_vm = vm;
			s_count.late++;
			s_count.late_blocks += s_late[rec++].live;
		}
		if (whole)
		{
			const u32 across = static_cast<u32>(w / bw), down = static_cast<u32>(h / bh);
			const u32 row_step = static_cast<u32>(bh) * pitch >> 4, step = pitch / across >> 4;
			s_count.blocks += across * down;
			for (u32 row = 0; row < down; row++)
			{
				u32 at = late ? rec << 20 | row * row_step : 0;
				const u32 at_step = late ? step : 0;
				u64 id = seed + row * 0xD6E8FEB86659FD93ull; // the upload's hash and the place in there, in blocks
				for (u32 column = 0; column < across; column++, at += at_step, id += 0x9E3779B97F4A7C15ull)
				{
					const u32 bn = off.bn(x + static_cast<int>(column) * bw, y + static_cast<int>(row) * bh) & (kBlocks - 1);
					if (const u32 b = std::exchange(s_late_block[bn], at); b != 0) // nobody needed it
						s_late[(b >> 20) - 1].live--;
					s_late_page[bn >> 5] |= late != nullptr;
					Wrote(bn, kWhole, id | 1);
				}
			}
			return;
		}
		for (int by = y & ~(bh - 1), row = 0; by < y + h; by += bh, row++)
		{
			for (int bx = x & ~(bw - 1), column = 0; bx < x + w; bx += bw, column++)
			{
				const u32 bn = off.bn(bx, by) & (kBlocks - 1);
				const u64 id = Mix(seed, static_cast<u32>(bx - x) | static_cast<u64>(static_cast<u32>(by - y)) << 32) | 1;
				s_count.blocks++;
				if (any)
					NeedBlock(bn);
				bool ok = true;
				const u8 part = Part(blit.DPSM, std::max(x - bx, 0), std::max(y - by, 0), std::min(x + w - bx, bw), std::min(y + h - by, bh), ok);
				if (ok)
					Wrote(bn, part, id);
				else
					ForgetPage(bn >> 5);
			}
		}
	}

	// One level of a texture, on top of `h`: its blocks' names in the order its hash reads them. 0: some block isn't known.
	// `last`: its last block's page, for whoever looks for something else in there.
	inline u64 Level(u64 h, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, u32* last)
	{
		const u32 fmt = TEX0.PSM;
		if (!Knows(fmt) || TEX0.TW > 10 || TEX0.TH > 10 || TEX0.TBP0 >= kBlocks || s_page[TEX0.TBP0 >> 5] == 0)
			return 0;
		const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[fmt];
		const int tw = 1 << TEX0.TW, th = 1 << TEX0.TH;
		const int bw = psm.bs.x, bh = psm.bs.y;
		bool ok = true;
		const u8 want = Part(fmt, 0, 0, std::min(tw, bw), std::min(th, bh), ok);
		if (!ok)
			return 0;
		h = Mix(h, fmt | static_cast<u32>(TEX0.TW) << 8 | static_cast<u32>(TEX0.TH) << 12);
		if (psm.pal == 0 && psm.fmt > 0) // expanded before the hash
			h = Mix(h, TEXA.U64 & 0x000000FF000080FFull);
		const GSOffset off(psm.info, TEX0.TBP0, TEX0.TBW, fmt);
		u32 top = 0;
		for (int y = 0; y < th; y += bh)
		{
			for (int x = 0; x < tw; x += bw)
			{
				const u32 bn = off.bnNoWrap(x, y);
				if (bn >= kBlocks)
					return 0;
				const u64 name = s_overs[bn] == 0 ? s_id[bn] : PartName(bn, want);
				if (name == 0)
					return 0;
				h = Fold(h, name);
				top = std::max(top, bn);
			}
		}
		if (last)
			*last = top >> 5;
		return h | 1;
	}
} // namespace ForjaSubidas
