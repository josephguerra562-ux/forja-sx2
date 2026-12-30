// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 574 in the app, "Vértices por lotes": the PACKED packets of vertices, a whole packet at a time. The end of GSState.cpp includes this.
// Each register of each vertex was a call through a table, to functions that the linker leaves anywhere: when three of them fell on the same
// lines of the PS4's instruction cache (32 KB, two ways) they threw each other out for every vertex, and the same game went from 20 to 16
// frames a second from one build to the next (Battlefield 2). Here a strip or a list is one loop, with everything in registers. What comes out
// is the same to the byte. /data/ForjaSX2/vm-gs-lotes-no: as before.

// 585 in the app, "Sprites de una vez": the lists that bring a whole sprite, that have no vertex per turn or have two: ST RGBA XYZ2 ST XYZ2
// (Battlefield 2: 80 at a time), UV XYZ2 UV XYZ2 and RGBA XYZ2 XYZ2.
static constexpr struct
{
	u64 regs;
	u32 n;
} s_forja_sprite_regs[4] = {{0, 0}, {0x0502050102ull, 5}, {0x05030503ull, 4}, {0x050501ull, 3}};

// If the list of registers is a vertex per turn (ST/UV, RGBA, FOG and NOP, each once at most, and XYZ2 or XYZF2 at the end), where each one is.
// Q comes from this same turn's ST: ST has to go before RGBA (or not be there).
bool GSState::ForjaFormatOf(u64 regs, u32 nreg, ForjaFormat& f)
{
	f = {};
	f.regs = regs;
	f.of = static_cast<u8>(nreg);
	for (u32 kind = 1; kind <= 3; kind++) // 585
	{
		if (nreg == s_forja_sprite_regs[kind].n && ((regs ^ s_forja_sprite_regs[kind].regs) & (0x0f0f0f0f0f0f0f0full >> (64 - nreg * 8))) == 0)
			f.sprites = static_cast<u8>(kind);
	}
	// The same several times in a list (UV, XYZ2, UV, XYZ2): it's the short one, with more turns.
	u32 times = 1;
	for (u32 p = 1; p * 2 <= nreg; p++)
	{
		if (nreg % p == 0 && ((regs ^ (regs >> (p * 8))) & (~0ull >> (64 - (nreg - p) * 8))) == 0)
		{
			times = nreg / p;
			nreg = p;
			break;
		}
	}
	f.nreg = static_cast<u8>(nreg);
	f.times = static_cast<u8>(times);
	u32 seen = 0;
	for (u32 i = 0; i < nreg; i++)
	{
		const u32 r = (regs >> (i * 8)) & 0xf;
		if (r == GIF_REG_NOP)
			continue;
		if ((seen & (1u << r)) != 0 || (seen & ((1u << GIF_REG_XYZF2) | (1u << GIF_REG_XYZ2))) != 0)
			return false; // twice, or something after the vertex
		switch (r)
		{
			case GIF_REG_STQ:
				if (seen & (1u << GIF_REG_RGBA))
					return false;
				f.st = static_cast<s8>(i);
				break;
			case GIF_REG_RGBA: f.rgba = static_cast<s8>(i); break;
			case GIF_REG_UV: f.uv = static_cast<s8>(i); break;
			case GIF_REG_FOG: f.fog = static_cast<s8>(i); break;
			case GIF_REG_XYZF2:
			case GIF_REG_XYZ2: f.xyz = static_cast<s8>(i); break;
			default: return false;
		}
		seen |= 1u << r;
	}
	const auto has = [seen](u32 r) { return (seen & (1u << r)) != 0; };
	if (!has(GIF_REG_XYZF2) && !has(GIF_REG_XYZ2))
		return false;
	f.has_st = has(GIF_REG_STQ);
	f.has_rgba = has(GIF_REG_RGBA);
	f.has_uv = has(GIF_REG_UV);
	f.has_fog = has(GIF_REG_FOG);
	f.f2 = has(GIF_REG_XYZF2);
	f.good = true;
	// The usual ones (ForjaTriangles): ST or UV, RGBA, maybe FOG or NOP, and the vertex.
	f.fast = (nreg == 3 || nreg == 4) && f.has_rgba && f.rgba == 1 && f.has_st != f.has_uv && (f.has_st ? f.st : f.uv) == 0 && f.xyz == static_cast<s8>(nreg - 1) &&
			 !(f.f2 && f.has_fog);
	return true;
}

// What CheckFlushes would do now is nothing, and it will go on being nothing until another register comes.
__fi bool GSState::ForjaNothingToCut() const
{
	return m_forja_franja == 0 && !m_forja_ab.expect && !m_forja_pares.expect && (m_dirty_gs_regs == 0 || m_index->tail == 0);
}

// 575 in the app. With "Auto Flush" (354 of the list's games: God of War, San Andreas, Black, Battlefield 2...) VertexKick looks before each
// triangle for a draw over its own texture (HandleAutoFlush). For triangles that begins by asking the registers alone (IsAutoFlushDraw: always no
// with "Sprites Only"), and a packet of vertices doesn't change them: asked once for the whole packet. true: nothing to look for in it.
__noinline bool GSState::ForjaNoAutoFlush(u32 prim)
{
	int tex_layer = 0;
	return !IsAutoFlushDraw(prim, tex_layer, true); // (585: a sprite's that looks like a shuffle is a no too: if the registers say no, no)
}

// VertexKick, a draw's first triangle: the registers it begins with.
// 579 in the app, "Traza en la tira": a strip has just written these vertices, one after another, all of them of some triangle of this many
// indices: they are still in the first cache, and when the draw goes (ForjaNoteDraw) they aren't. What FindMinMax takes of each.
// 588 in the app, "Misma malla sabida": an A/B run's piece goes over the one before (a material and its light, the same triangles twice), and the
// thread behind read both again to be sure of it: 192,000 vertices a frame of Battlefield 2, out of this core's cache. Here both are at hand, and
// the positions are compared while the divisions of the trace last. It's the same question (ForjaParesSameMesh), whole: only a yes is noted, and
// only when the pieces are the same from their first index; the rest is asked behind as before.
static __fi bool ForjaSameIndices(const u16* RESTRICT a, const u16* RESTRICT b, u32 n)
{
	const __m128i delta = _mm_set1_epi16(static_cast<s16>(b[0] - a[0]));
	__m128i differ = _mm_setzero_si128();
	u32 j = 0;
	const auto eight = [&](u32 at) __attribute__((always_inline)) {
		const __m128i d = _mm_sub_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(b + at)), _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + at)));
		differ = _mm_or_si128(differ, _mm_xor_si128(d, delta));
	};
	if (n < 8)
	{
		u16 some = 0;
		for (; j < n; j++)
			some |= static_cast<u16>(static_cast<u16>(b[j] - a[j]) ^ static_cast<u16>(b[0] - a[0]));
		return some == 0;
	}
	for (; j + 8 <= n; j += 8)
		eight(j);
	eight(n - 8);
	return _mm_testz_si128(differ, differ);
}

__noinline void GSState::ForjaRunAdd(u32 first, u32 vertices, u32 indices)
{
	GSVertexTrace::ForjaRunning& run = m_forja_running[m_forja_ab_tag != 0];
	if (m_index->tail == indices) // a draw's first
		m_forja_running[0].indices = m_forja_running[1].indices = 0;
	constexpr u32 kWanted = 1u << 3 | 1u << 4, kAll = kWanted | 1u << 8; // IIP and TME, without FST
	if ((m_env.PRIM.U32[0] & kAll) != kWanted || GSConfig.UserHacks_DrawBuffering) [[unlikely]]
	{
		run.indices |= 1u << 31; // (never whole)
		return;
	}
	const __m128i ones = _mm_set1_epi32(-1), zero = _mm_setzero_si128();
	const bool fresh = run.indices == 0;
	__m128i half_min = fresh ? ones : run.half_min, half_max = fresh ? zero : run.half_max, word_min = fresh ? ones : run.word_min, word_max = fresh ? zero : run.word_max;
	__m128i color_min = fresh ? ones : run.color_min, color_max = fresh ? zero : run.color_max, nan = fresh ? zero : run.nan;
	__m128 st_min = fresh ? _mm_set1_ps(FLT_MAX) : run.st_min, st_max = fresh ? _mm_set1_ps(-FLT_MAX) : run.st_max;
	__m128 q_min = _mm_set1_ps(FLT_MAX), q_max = _mm_set1_ps(-FLT_MAX); // (this strip's)
	const __m128i* v = reinterpret_cast<const __m128i*>(m_vertex->buff + first);
	const __m128i* const end = v + vertices * 2;
	// 588: this strip's place in the piece before, while the ones in front of it were the same too (and with nothing in between)
	const bool notes = g_forja_gs_same_known.load(std::memory_order_relaxed) != 0;
	ForjaAbSeg& seg = m_forja_ab.segs.empty() ? m_forja_ab.first : m_forja_ab.segs.back();
	const u16* const ib = m_index->buff;
	const u32 at = m_index->tail - indices, done = at - seg.start;
	bool same = false;
	u32 before = 0; // that place's first index
	ptrdiff_t away = 0; // its vertices, from these (with nothing to compare, themselves)
	if (notes && done == seg.same && m_forja_ab.segs.size() >= 2)
	{
		const ForjaAbSeg& a = (&seg)[-1];
		const u32 all = seg.start - a.start;
		if (all <= 65535 && done + indices <= all)
		{
			before = a.start + done;
			const u32 a0 = ib[before];
			same = done == 0 || (ib[at - 1] + 1u == first && static_cast<u16>(first - a0) == static_cast<u16>(ib[seg.start] - ib[a.start]));
			away = same ? (static_cast<ptrdiff_t>(a0) - static_cast<ptrdiff_t>(first)) * 2 : 0;
		}
	}
	__m128i differ = zero;
	for (size_t next = 4 - 2 * (vertices & 1); v < end; v += next, next = 4) // two at a time (if they are odd, the second twice)
	{
		const __m128i a0 = _mm_load_si128(v), a1 = _mm_load_si128(v + 1), b0 = _mm_load_si128(v + 2), b1 = _mm_load_si128(v + 3);
		const __m128 q = _mm_shuffle_ps(_mm_castsi128_ps(a0), _mm_castsi128_ps(b0), _MM_SHUFFLE(3, 3, 3, 3));
		const __m128 st = _mm_div_ps(_mm_castsi128_ps(_mm_unpacklo_epi64(a0, b0)), q);
		nan = _mm_or_si128(nan, _mm_castps_si128(_mm_cmpunord_ps(st, st)));
		st_min = _mm_min_ps(st_min, st);
		st_max = _mm_max_ps(st_max, st);
		q_min = _mm_min_ps(q_min, q);
		q_max = _mm_max_ps(q_max, q);
		color_min = _mm_min_epu8(_mm_min_epu8(color_min, a0), b0);
		color_max = _mm_max_epu8(_mm_max_epu8(color_max, a0), b0);
		differ = _mm_or_si128(differ, _mm_or_si128(_mm_xor_si128(a1, _mm_load_si128(v + away + 1)), _mm_xor_si128(b1, _mm_load_si128(v + away + 3))));
		half_min = _mm_min_epu16(_mm_min_epu16(half_min, a1), b1);
		half_max = _mm_max_epu16(_mm_max_epu16(half_max, a1), b1);
		word_min = _mm_min_epu32(_mm_min_epu32(word_min, a1), b1);
		word_max = _mm_max_epu32(_mm_max_epu32(word_max, a1), b1);
	}
	run.half_min = half_min;
	run.half_max = half_max;
	run.word_min = word_min;
	run.word_max = word_max;
	run.color_min = color_min;
	run.color_max = color_max;
	run.nan = nan;
	run.st_min = st_min;
	run.st_max = st_max;
	run.q_min = fresh ? q_min : _mm_min_ps(run.q_min, q_min);
	run.q_max = fresh ? q_max : _mm_max_ps(run.q_max, q_max);
	run.vertices = (fresh ? 0 : run.vertices) + vertices;
	run.indices += indices;
	if (same && _mm_cvtsi128_si64(differ) == 0 && ForjaSameIndices(ib + before, ib + at, indices))
	{
		seg.same_fog = (done == 0 || seg.same_fog != 0) && (_mm_extract_epi32(differ, 3) & 0xff) == 0;
		seg.same = static_cast<u16>(done + indices);
	}
	// And where its vertices are and how far they go (ForjaFundeLevels), for nobody to look at them behind.
	if (notes && done == seg.traced && done + indices <= 65535 && (done == 0 || seg.first + seg.vertices == static_cast<int>(first)) && _mm_testz_si128(nan, nan))
	{
		__m128 least = _mm_min_ss(q_min, _mm_movehl_ps(q_min, q_min)), most = _mm_max_ss(q_max, _mm_movehl_ps(q_max, q_max));
		if (done != 0)
		{
			least = _mm_min_ss(least, _mm_load_ss(&seg.q_min));
			most = _mm_max_ss(most, _mm_load_ss(&seg.q_max));
		}
		_mm_store_ss(&seg.q_min, least);
		_mm_store_ss(&seg.q_max, most);
		seg.first = static_cast<u16>(done == 0 ? first : seg.first);
		seg.vertices = static_cast<u16>(done == 0 ? vertices : seg.vertices + vertices);
		seg.traced = static_cast<u16>(done + indices);
		const GSVertex* const z = m_vertex->buff + first; // 595: these three are enough to say so of nearly any
		seg.steep |= static_cast<u32>((z[0].XYZ.Z ^ z[1].XYZ.Z) | (z[0].XYZ.Z ^ z[vertices - 1].XYZ.Z)) != 0;
	}
}

// 585 in the app, "Traza en la copia": of a strip that comes made (ForjaVerticesHechos.h) there's nothing to do for each vertex but to copy it, and
// ForjaRunAdd went over them again right after. In one go the copy fits while each division lasts. And a pair's second strip has the positions and
// the triangles of the first one by construction: they aren't looked at again, nor compared (588) to know that they are the same mesh.
// 588's question, before anything is written: the strip that this one, the next one in the indices, would have to be the same as. null: none.
__fi GSState::ForjaAbSeg* GSState::ForjaRunMate(u32 first, u32 indices, u32& before)
{
	if (m_forja_ab.segs.size() < 2 || g_forja_gs_same_known.load(std::memory_order_relaxed) == 0)
		return nullptr;
	ForjaAbSeg& seg = m_forja_ab.segs.back();
	const ForjaAbSeg& a = (&seg)[-1];
	const u16* const ib = m_index->buff;
	const u32 at = m_index->tail, done = at - seg.start, all = seg.start - a.start;
	if (done != seg.same || all > 65535 || done + indices > all)
		return nullptr;
	before = a.start + done;
	if (done != 0 && (ib[at - 1] + 1u != first || static_cast<u16>(first - ib[before]) != static_cast<u16>(ib[seg.start] - ib[a.start])))
		return nullptr;
	return &seg;
}

// What ForjaRunAdd leaves, from a strip's own (its indices are in the draw's already).
__fi void GSState::ForjaRunMerge(const GSVertexTrace::ForjaRunning& own, u32 first)
{
	ForjaAbSeg& seg = m_forja_ab.segs.empty() ? m_forja_ab.first : m_forja_ab.segs.back();
	const u32 done = m_index->tail - own.indices - seg.start;
	if (g_forja_gs_same_known.load(std::memory_order_relaxed) != 0 && done == seg.traced && done + own.indices <= 65535 &&
		(done == 0 || seg.first + seg.vertices == static_cast<int>(first)) && _mm_testz_si128(own.nan, own.nan)) // 588
	{
		const float least = _mm_cvtss_f32(_mm_min_ss(own.q_min, _mm_movehl_ps(own.q_min, own.q_min)));
		const float most = _mm_cvtss_f32(_mm_max_ss(own.q_max, _mm_movehl_ps(own.q_max, own.q_max)));
		seg.q_min = done == 0 ? least : std::min(least, seg.q_min);
		seg.q_max = done == 0 ? most : std::max(most, seg.q_max);
		seg.first = static_cast<u16>(done == 0 ? first : seg.first);
		seg.vertices = static_cast<u16>(done == 0 ? own.vertices : seg.vertices + own.vertices);
		seg.traced = static_cast<u16>(done + own.indices);
		seg.steep |= _mm_extract_epi32(_mm_xor_si128(own.word_min, own.word_max), 1) != 0; // 595
	}
	GSVertexTrace::ForjaRunning& run = m_forja_running[m_forja_ab_tag != 0];
	if (m_index->tail == own.indices) // a draw's first
		m_forja_running[0].indices = m_forja_running[1].indices = 0;
	if (run.indices == 0)
	{
		run = own;
		return;
	}
	run.half_min = _mm_min_epu16(run.half_min, own.half_min);
	run.half_max = _mm_max_epu16(run.half_max, own.half_max);
	run.word_min = _mm_min_epu32(run.word_min, own.word_min);
	run.word_max = _mm_max_epu32(run.word_max, own.word_max);
	run.color_min = _mm_min_epu8(run.color_min, own.color_min);
	run.color_max = _mm_max_epu8(run.color_max, own.color_max);
	run.nan = _mm_or_si128(run.nan, own.nan);
	run.st_min = _mm_min_ps(run.st_min, own.st_min);
	run.st_max = _mm_max_ps(run.st_max, own.st_max);
	run.q_min = _mm_min_ps(run.q_min, own.q_min);
	run.q_max = _mm_max_ps(run.q_max, own.q_max);
	run.vertices += own.vertices;
	run.indices += own.indices;
}

__noinline void GSState::ForjaRunJoin(const GSVertexTrace::ForjaRunning& own, u32 first)
{
	ForjaRunMerge(own, first);
}

__noinline void GSState::ForjaDrawBegins()
{
	const int ctx = m_env.PRIM.CTXT;
	std::memcpy(&m_prev_env, &m_env, 88);
	std::memcpy(&m_prev_env.CTXT[ctx], &m_env.CTXT[ctx], 96);
	std::memcpy(&m_prev_env.CTXT[ctx].offset, &m_env.CTXT[ctx].offset, sizeof(m_env.CTXT[ctx].offset));
	std::memcpy(&m_prev_env.CTXT[ctx].scissor, &m_env.CTXT[ctx].scissor, sizeof(m_env.CTXT[ctx].scissor));
	m_dirty_gs_regs = 0;
	m_backed_up_ctx = m_env.PRIM.CTXT;
}

// The loop's masks, behind a pointer that the compiler can't see through (nor with LTO): there are more of them than registers, and it would rather
// keep them there and send the triangle's box to the stack and back.
struct ForjaLoteMasks
{
	__m128i fog, xyz, corners, sign_bits;
};
static const ForjaLoteMasks s_forja_lote_masks = {_mm_setr_epi32(0, 0, 0, 0xff), _mm_setr_epi8(0, 1, 4, 5, 8, 9, 10, 11, -1, -1, -1, -1, -1, -1, -1, -1), _mm_setr_epi32(1, 1, -1, -1),
	_mm_set1_epi32(static_cast<int>(0x80000000u))};

// A vertex as ST/UV+RGBA(+FOG)+XYZ handlers leave it in m_v, from its registers.
template <bool f2, bool has_uv, bool has_fog, bool nan, u32 step>
static __fi void ForjaVertexOf(const GIFPackedReg* RESTRICT r, __m128i rz, __m128i rest, __m128i st_same, __m128i q_same, __m128i& m0, __m128i& m1, const ForjaLoteMasks& k)
{
	const __m128i rgba = _mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(&r[1])), _mm_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
	m1 = rest;
	if constexpr (has_uv)
	{
		const __m128i w = _mm_and_si128(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&r[0])), _mm_set1_epi32(0x3fff));
		m1 = _mm_or_si128(m1, _mm_shuffle_epi8(w, _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 4, 5, -1, -1, -1, -1)));
		m0 = _mm_unpacklo_epi64(st_same, _mm_unpacklo_epi32(rgba, q_same));
	}
	else
	{
		__m128i q = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&r[0].U64[1]));
		q = _mm_or_si128(q, _mm_and_si128(_mm_cmpeq_epi32(q, _mm_setzero_si128()), _mm_castps_si128(_mm_set1_ps(FLT_MIN))));
		if constexpr (nan)
			q = _mm_castps_si128(_mm_blendv_ps(_mm_castsi128_ps(q), _mm_set1_ps(FLT_MAX), _mm_cmpunord_ps(_mm_castsi128_ps(q), _mm_castsi128_ps(q))));
		m0 = _mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&r[0])), _mm_unpacklo_epi32(rgba, q));
	}
	if constexpr (has_fog)
		m1 = _mm_or_si128(m1, _mm_and_si128(_mm_srli_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(&r[2])), 4), k.fog));
	if constexpr (f2)
	{
		const __m128i zf = _mm_and_si128(_mm_srli_epi32(rz, 4), _mm_setr_epi32(0, 0, 0x00ffffff, 0xff));
		m1 = _mm_or_si128(m1, _mm_or_si128(_mm_shuffle_epi8(rz, _mm_setr_epi8(0, 1, 4, 5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1)),
								  _mm_shuffle_epi8(zf, _mm_setr_epi8(-1, -1, -1, -1, 8, 9, 10, 11, -1, -1, -1, -1, 12, 13, 14, 15))));
	}
	else
		m1 = _mm_or_si128(m1, _mm_shuffle_epi8(rz, k.xyz));
}

// A strip, as ForjaTriangles below. Once it has two vertices, the triangle is always the last three ones written (head is tail - 2), and after
// one drawn next is tail: only the end of the buffer moves. What a draw begins with is noted after the loop, that has no calls in it: nothing here
// looks at m_prev_env, and no register changes on the way.
template <bool native, bool f2, bool has_uv, bool has_fog, bool nan, u32 step>
__noinline const GIFPackedReg* GSState::ForjaStrip(const GIFPackedReg* RESTRICT r, const GIFPackedReg* const r_end)
{
	constexpr size_t VS = sizeof(GSVertex);
	const ForjaLoteMasks* masks = &s_forja_lote_masks;
	__asm__("" : "+r"(masks));
	const ForjaLoteMasks& k = *masks;
	const u32 count = static_cast<u32>((r_end - r) / step);
	while (m_vertex->tail + count + 4 >= m_max_vertex_count)
		GrowVertexBuffer();

	GSVertexBuff& vb = *m_vertex;
	GSIndexBuff& ib = *m_index;
	u8* const v = reinterpret_cast<u8*>(vb.buff);
	const u16* const idx_first = ib.buff + ib.tail;
	u16* RESTRICT idx = ib.buff + ib.tail;
	u8* p = v + vb.tail * VS; // where the next vertex goes
	u8* next = v + vb.next * VS;
	const u8* const full = v + MaxVerticesForPrim(GS_TRIANGLESTRIP) * VS;
	u32 have = vb.tail - vb.head; // 0, 1 or 2
	const GIFPackedReg* const r_was = r;

	const __m128i signs = _mm_setr_epi32(1, 1, -1, -1);
	const u32 xt = vb.xy_tail;
	__m128i a0 = _mm_sign_epi32(vb.xy[(xt - 1) & 3].m, signs), a1 = _mm_sign_epi32(vb.xy[(xt - 2) & 3].m, signs), a2 = _mm_sign_epi32(vb.xy[(xt - 3) & 3].m, signs);
	const __m128i off = _mm_sign_epi32(m_xyof.m, _mm_setr_epi32(-1, -1, 1, 1));
	const GSVector4i& sc = m_context->scissor.cull;
	const __m128i cull = m_scissor_invalid ? _mm_set1_epi32(0x3fffffff) : _mm_setr_epi32(-sc.z, -sc.w, sc.x - 1, sc.y - 1);
	const u32 tag = m_forja_ab_tag;
	const __m128i rest = _mm_setr_epi32(0, 0, has_uv ? 0 : static_cast<int>(m_v.UV), static_cast<int>((has_fog || f2 ? 0 : m_v.FOG) | tag));
	const __m128i st_same = _mm_loadl_epi64(&m_v.m[0]);
	const __m128i q_same = _mm_cvtsi32_si128(static_cast<int>(std::bit_cast<u32>(m_q)));
	__m128i all = _mm_set1_epi32(0x7fffffff);

	const auto take = [&]() __attribute__((always_inline)) {
		const __m128i rz = _mm_load_si128(reinterpret_cast<const __m128i*>(&r[step - 1]));
		__m128i m0, m1;
		ForjaVertexOf<f2, has_uv, has_fog, nan, step>(r, rz, rest, st_same, q_same, m0, m1, k);
		_mm_store_si128(reinterpret_cast<__m128i*>(p), m0);
		_mm_store_si128(reinterpret_cast<__m128i*>(p + 16), m1);
		a2 = a1;
		a1 = a0;
		a0 = _mm_add_epi32(_mm_sign_epi32(_mm_shuffle_epi8(rz, _mm_setr_epi8(0, 1, -1, -1, 4, 5, -1, -1, 0, 1, -1, -1, 4, 5, -1, -1)), k.corners), off);
		p += VS;
		r += step;
	};
	for (; have < 2 && r < r_end; have++)
		take();
	if (r < r_end) do
	{
		take();
		if (r[-1].U32[3] & 0x8000)
			continue;
		__m128i box = _mm_min_epi32(_mm_min_epi32(a0, a1), a2);
		if constexpr (native)
			box = _mm_sub_epi32(_mm_and_si128(_mm_add_epi32(box, _mm_setr_epi32(15, 15, 16, 16)), _mm_set1_epi32(~15)), _mm_setr_epi32(0, 0, 1, 1));
		else
			box = _mm_sub_epi32(box, _mm_and_si128(_mm_cmpeq_epi32(_mm_and_si128(box, _mm_set1_epi32(15)), _mm_setzero_si128()), _mm_setr_epi32(0, 0, -1, -1)));
		const __m128i flat = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi64(a0, a1), _mm_cmpeq_epi64(a1, a2)), _mm_cmpeq_epi64(a0, a2));
		const __m128i in = _mm_and_si128(_mm_add_epi32(box, cull), _mm_add_epi32(box, _mm_shuffle_epi32(box, 0x4e)));
		if (!_mm_testc_si128(_mm_andnot_si128(flat, in), k.sign_bits)) // inside the scissor, not empty and no two vertices the same
			continue;
		const u8* const three = p - 3 * VS;
		if (next < three) // what was left out doesn't stay in between
		{
			for (size_t i = 0; i < 3 * VS; i += 16)
				_mm_store_si128(reinterpret_cast<__m128i*>(next + i), _mm_load_si128(reinterpret_cast<const __m128i*>(three + i)));
			p = next + 3 * VS;
		}
		const u32 first = static_cast<u32>((p - v) / VS) - 3;
		const u32 two = first * 0x10001u + 0x10000u;
		std::memcpy(idx, &two, 4);
		idx[2] = static_cast<u16>(first + 2);
		idx += 3;
		next = p;
		all = _mm_min_epi32(all, box);
		if (p >= full) [[unlikely]]
			break;
	} while (r < r_end);

	vb.tail = static_cast<u32>((p - v) / VS);
	vb.head = vb.tail - have;
	vb.next = static_cast<u32>((next - v) / VS);
	const u32 xe = vb.xy_tail = xt + static_cast<u32>((r - r_was) / step);
	_mm_store_si128(&vb.xy[(xe - 1) & 3].m, _mm_sign_epi32(a0, signs));
	_mm_store_si128(&vb.xy[(xe - 2) & 3].m, _mm_sign_epi32(a1, signs));
	_mm_store_si128(&vb.xy[(xe - 3) & 3].m, _mm_sign_epi32(a2, signs));
	if (idx != idx_first)
	{
		if (ib.tail == 0)
			ForjaDrawBegins();
		const GSVector4i rect = GSVector4i(_mm_sign_epi32(all, signs)).sra32<4>() + GSVector4i(0, 0, 1, 1);
		temp_draw_rect = (ib.tail == 0 ? rect : temp_draw_rect.runion(rect)).rintersect(m_context->scissor.in);
		ib.tail += static_cast<u32>(idx - idx_first);
		if (!has_uv && m_forja_role == ForjaFront && g_forja_gs_run_trace.load(std::memory_order_relaxed) != 0) // 579
			ForjaRunAdd(idx_first[0], idx[-1] + 1u - idx_first[0], static_cast<u32>(idx - idx_first));
	}
	std::memcpy(&m_v, p - VS, VS);
	m_v.FOG &= ~tag;
	if constexpr (!has_uv)
		m_q = m_v.RGBAQ.Q;
	return r;
}

// 579 in the app, "Tiras de a ocho": the same strip in two steps. First, eight positions at a time, which vertices end a triangle that is drawn (a bit
// each, no jumps); then only the vertices that some of those use are converted and written, one after another. Off the screen, face down or left out
// by the game's program goes four of every ten of Battlefield 2's vertices: those are never read past their position, nor written and taken back.
// The packet's lines come from the core that wrote them: they are asked for ahead (a line of 64 bytes for each vertex).
// The pixels: L(x) = (x + 15 + d) >> 4, with d what XYOFFSET lacks to be a whole pixel, is where a triangle begins if x is its least corner, and one
// past where it ends if it's the most. 16 bits are enough, saturated, while the scissor's edges are inside the 4,096 pixels. When not native the
// units are sixteenths, less 32,768.
static u32 ForjaPublish(const ForjaHechos::Limits& l)
{
	static u32 last = 0; // (only one thread at a time makes these)
	u32 id = 0;
	for (const ForjaHechos::Published& p : ForjaHechos::g_published)
		if (const u32 its = p.id.load(std::memory_order_relaxed); its != 0 && std::memcmp(&p.k, &l, sizeof(l)) == 0)
			id = its;
	if (id == 0)
	{
		id = ++last;
		ForjaHechos::Published& p = ForjaHechos::g_published[id % ForjaHechos::kPublished];
		p.id.store(0, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		std::memcpy(&p.k, &l, sizeof(l));
		p.id.store(id, std::memory_order_release);
	}
	ForjaHechos::g_limits.store(id, std::memory_order_release);
	return id;
}

template <bool native>
__noinline bool GSState::ForjaStripLimitsFor()
{
	ForjaStripLimits& k = m_forja_strip_limits;
	const GSVector4i cull = m_context->scissor.cull;
	const s32 ofx = m_xyof.I32[0], ofy = m_xyof.I32[1], dx = -ofx & 15, dy = -ofy & 15;
	k.cull = cull.m;
	k.xyof = m_xyof.m;
	k.off_x = ofx + dx;
	k.off_y = ofy + dy;
	// What box + cull < 0 says in ForjaStrip: the least corner under cull.z, the most over cull.x - 1.
	const auto low = [](s32 at) { return (native ? (at + 15) >> 4 : at) - 1; };
	const auto high = [](s32 at) { return native ? ((at - 1) >> 4) + 1 : at; };
	const s32 lx = low(cull.z + k.off_x), ly = low(cull.w + k.off_y), hx = high(cull.x - 1 + k.off_x), hy = high(cull.y - 1 + k.off_y);
	constexpr s32 TOP = native ? 4095 : 65535, BOTTOM = native ? -32768 : 0, ZERO = native ? 0 : 32768;
	const bool good = std::max({lx, ly, hx, hy}) < TOP && std::min({lx, ly, hx, hy}) >= BOTTOM;
	k.kind = (native ? 1 : 2) * (good ? 1 : -1);
	if (!good)
		return false;
	k.add_x = _mm_set1_epi16(static_cast<s16>((native ? 15 : 0) + dx));
	k.add_y = _mm_set1_epi16(static_cast<s16>((native ? 15 : 0) + dy));
	k.low_x = _mm_set1_epi16(static_cast<s16>(lx - ZERO));
	k.low_y = _mm_set1_epi16(static_cast<s16>(ly - ZERO));
	k.high_x = _mm_set1_epi16(static_cast<s16>(hx - ZERO));
	k.high_y = _mm_set1_epi16(static_cast<s16>(hy - ZERO));
	// 585, "Tiras sabidas": and for the VU thread, that looks at the triangles by itself with the last ones it finds here.
	ForjaHechos::Limits l;
	std::memset(&l, 0, sizeof(l));
	l.add_x = k.add_x;
	l.add_y = k.add_y;
	l.low_x = k.low_x;
	l.low_y = k.low_y;
	l.high_x = k.high_x;
	l.high_y = k.high_y;
	const s32 more = native ? 15 : 0;
	l.add = _mm_setr_epi32(more + dx, more + dy, more + dx, more + dy);
	l.off = _mm_setr_epi32(k.off_x, k.off_y, k.off_x, k.off_y);
	l.native = native;
	l.csr = _mm_getcsr() & ~0x3fu; // (without what has happened)
	k.all = l;
	k.published = ForjaPublish(l);
	return true;
}

// The last ones of a page, copied: nothing past them is read.
static __noinline const u8* ForjaPageEnd(u8* to, const u8* q, u32 n, size_t size)
{
	for (u32 i = 0; i < 8; i++)
		_mm_store_si128(reinterpret_cast<__m128i*>(to + i * size), _mm_load_si128(reinterpret_cast<const __m128i*>(q + std::min(i, n - 1) * size)));
	return to;
}

// i in each of three words.
static constexpr struct ForjaThrees
{
	alignas(64) u64 of[64] = {};
	constexpr ForjaThrees()
	{
		for (u64 i = 0; i < 64; i++)
			of[i] = i * 0x0000000100010001ull;
	}
} s_forja_threes;

// 585 in the app, step 2: the vertices come made (ForjaVerticesHechos.h), and their mark is m_forja_made_head. Gives back r if it can't take them.
// Step 1: the second one of a pair; which triangles are drawn, and their box, are the first one's if the context is like its.
template <bool native, bool f2, bool has_uv, bool has_fog, bool nan, u32 step>
__noinline const GIFPackedReg* GSState::ForjaStrip8(const GIFPackedReg* RESTRICT r, const GIFPackedReg* const r_end)
{
	constexpr size_t VS = sizeof(GSVertex);
	constexpr size_t IN = step * sizeof(GIFPackedReg);
	constexpr bool made = step <= 2, pair = step == 1;
	constexpr size_t PS = made ? VS : IN; // from a vertex's XYZ to the next one's
	constexpr size_t AHEAD = 12 * PS, AHEAD_PAIR = 320;
	static_assert(!made || (!f2 && !has_uv && !has_fog && ForjaHechos::kVertex == VS));
	const ForjaHechos::Head& head = *(made ? m_forja_made_head : nullptr);
	const ForjaHechos::Head& first_head = *(pair ? &head.First() : &head);
	const u8* const points = (pair ? first_head.Vertices() : reinterpret_cast<const u8*>(r)) + PS - 16; // the XYZs
	const u32 count = static_cast<u32>((r_end - r) / step);
	const ForjaStripLimits& k = m_forja_strip_limits;
	bool good = k.kind == (native ? 1 : 2);
	{
		const __m128i other = _mm_or_si128(_mm_xor_si128(k.cull, m_context->scissor.cull.m), _mm_xor_si128(k.xyof, m_xyof.m));
		if (!_mm_testz_si128(other, other) || (!good && k.kind != (native ? -1 : -2))) [[unlikely]]
			good = ForjaStripLimitsFor<native>();
	}
	const u32 xt = m_vertex->xy_tail;
	const __m128i was1 = _mm_add_epi32(m_vertex->xy[(xt - 1) & 3].m, m_xyof.m), was2 = _mm_add_epi32(m_vertex->xy[(xt - 2) & 3].m, m_xyof.m);
	if (count < 4 || !good || g_forja_gs_strip8.load(std::memory_order_relaxed) == 0 || m_scissor_invalid ||
		m_vertex->tail + count >= MaxVerticesForPrim(GS_TRIANGLESTRIP) ||
		!_mm_testz_si128(_mm_or_si128(was1, was2), _mm_set1_epi32(static_cast<int>(0xffff0000u)))) [[unlikely]] // (XYOFFSET changed since)
	{
		if constexpr (made)
			return r;
		else
			return ForjaStrip<native, f2, has_uv, has_fog, nan, step>(r, r_end);
	}
	while (m_vertex->tail + count + 4 >= m_max_vertex_count)
		GrowVertexBuffer();

	GSVertexBuff& vb = *m_vertex;
	GSIndexBuff& ib = *m_index;
	u8* const v = reinterpret_cast<u8*>(vb.buff);
	u16* RESTRICT idx = ib.buff + ib.tail;
	const u16* const idx_first = idx;
	const u32 have = vb.tail - vb.head; // 0, 1 or 2
	u8* p = v + vb.tail * VS; // where the next vertex goes
	u32 loose = vb.tail - std::min(vb.next, vb.tail); // written and of no triangle yet
	if (loose > have) [[unlikely]] // what was left out doesn't stay in between
	{
		u8* const to = v + vb.next * VS;
		for (u32 i = 0; i < have * VS; i += 16)
			_mm_store_si128(reinterpret_cast<__m128i*>(to + i), _mm_load_si128(reinterpret_cast<const __m128i*>(p - have * VS + i)));
		p = to + have * VS;
		loose = have;
	}

	__m128i xp = _mm_insert_epi16(_mm_slli_si128(was2, 12), _mm_cvtsi128_si32(was1), 7); // [...., x of the one before the last, x of the last]
	__m128i yp = _mm_insert_epi16(_mm_slli_si128(_mm_srli_si128(was2, 4), 12), _mm_extract_epi16(was1, 2), 7);
	__m128i ep = _mm_cmpeq_epi16(_mm_slli_si128(xp, 2), xp);
	ep = _mm_and_si128(ep, _mm_cmpeq_epi16(_mm_slli_si128(yp, 2), yp));
	__m128i least_x = _mm_set1_epi16(native ? -1 : 0x7fff), least_y = least_x, most_x = _mm_set1_epi16(native ? 0 : -32768), most_y = most_x;

	const u32 tag = m_forja_ab_tag;
	const bool own_fog = made ? (head.mark & ForjaHechos::kFog) != 0 : has_fog || f2;
	const __m128i rest = _mm_setr_epi32(0, 0, has_uv ? 0 : static_cast<int>(m_v.UV), static_cast<int>((own_fog ? 0 : m_v.FOG) | tag));
	const __m128i st_same = _mm_loadl_epi64(&m_v.m[0]);
	const __m128i q_same = _mm_cvtsi32_si128(static_cast<int>(std::bit_cast<u32>(m_q)));

	constexpr u64 ONE = 0x0000000100010001ull;
	const u8 *in = reinterpret_cast<const u8*>(r), *in_xyz = points;
	u32 skip = 2 - have; // the first ones, which have no two vertices before
	bool again = false, traced = false; // (made) with what the first one of the pair found; and with its trace in own
	GSVertexTrace::ForjaRunning own;
	for (u32 left = count; left != 0;)
	{
		const u32 n = left <= 64 ? left : left < 66 ? 56 : 64; // (never one alone at the end)
		u64 drawn = 0;
		const u8* out = reinterpret_cast<const u8*>(reinterpret_cast<uintptr_t>(p) & ~static_cast<uintptr_t>(63));
		u32 at = 0;
		if constexpr (pair)
		{
			const ForjaMadeSeen& seen = m_forja_made_seen;
			const __m128i other = _mm_or_si128(_mm_xor_si128(k.cull, seen.cull), _mm_xor_si128(k.xyof, seen.xyof));
			if (seen.piece == &first_head && seen.kind == k.kind && have == 0 && _mm_testz_si128(other, other)) [[likely]]
			{
				again = true;
				drawn = seen.drawn;
				least_x = seen.box[0];
				least_y = seen.box[1];
				most_x = seen.box[2];
				most_y = seen.box[3];
				for (; at < n; at += 4)
				{
					__builtin_prefetch(in + AHEAD_PAIR + at * IN, 0, 3); // (its first ones came with the first strip's: AHEAD; and here, what follows)
					__builtin_prefetch(out + at * (VS / 2), 1, 3);
				}
			}
		}
		for (; at < n; at += 8)
		{
			const u8* q = in_xyz + at * PS;
			alignas(16) u8 apart[7 * PS + 16];
			if (at + 8 > n && ((reinterpret_cast<uintptr_t>(q + 7 * PS) ^ reinterpret_cast<uintptr_t>(q + (n - at - 1) * PS)) & ~static_cast<uintptr_t>(4095)) != 0) [[unlikely]]
				q = ForjaPageEnd(apart, q, n - at, PS);
			for (size_t i = 0; i < 8 * PS; i += 64)
				__builtin_prefetch(q + AHEAD + i, 0, 3);
			__builtin_prefetch(out, 1, 3); // and where these go: the back read those lines last (ForjaGsDosHilos.cpp, "Vertices en su sitio")
			__builtin_prefetch(out + 64, 1, 3);
			out += 128;
			const auto two = [&](size_t i) __attribute__((always_inline)) { // x x' y y' z z' w w', by halves of words
				if constexpr (made)
					return _mm_unpacklo_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(q + i * PS)), _mm_load_si128(reinterpret_cast<const __m128i*>(q + (i + 1) * PS)));
				return _mm_blend_epi16(_mm_slli_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(q + (i + 1) * PS)), 16),
					_mm_load_si128(reinterpret_cast<const __m128i*>(q + i * PS)), 0x55);
			};
			const __m128i a = two(0), b = two(2), c = two(4), d = two(6);
			const __m128i ab = _mm_unpacklo_epi32(a, b), cd = _mm_unpacklo_epi32(c, d);
			const __m128i x = _mm_unpacklo_epi64(ab, cd), y = _mm_unpackhi_epi64(ab, cd);
			__m128i bad; // ADC: the highest bit of each (the only one that counts)
			if constexpr (made)
			{
				const __m128i each = _mm_setr_epi16(1, 2, 4, 8, 16, 32, 64, 128);
				bad = _mm_cmpeq_epi16(_mm_and_si128(_mm_set1_epi16(static_cast<s16>(first_head.hidden >> at & 0xff)), each), each);
			}
			else
				bad = _mm_unpackhi_epi64(_mm_unpackhi_epi32(a, b), _mm_unpackhi_epi32(c, d));
			const __m128i x1 = _mm_alignr_epi8(x, xp, 14), x2 = _mm_alignr_epi8(x, xp, 12), y1 = _mm_alignr_epi8(y, yp, 14), y2 = _mm_alignr_epi8(y, yp, 12);
			xp = x;
			yp = y;
			const __m128i e = _mm_and_si128(_mm_cmpeq_epi16(x, x1), _mm_cmpeq_epi16(y, y1)); // two vertices the same
			bad = _mm_or_si128(bad, _mm_or_si128(e, _mm_alignr_epi8(e, ep, 14)));
			bad = _mm_or_si128(bad, _mm_and_si128(_mm_cmpeq_epi16(x, x2), _mm_cmpeq_epi16(y, y2)));
			ep = e;
			const auto unit = [](__m128i w, __m128i add) __attribute__((always_inline)) {
				w = _mm_adds_epu16(w, add);
				return native ? _mm_srli_epi16(w, 4) : _mm_xor_si128(w, _mm_set1_epi16(-32768));
			};
			const __m128i lx = unit(_mm_min_epu16(_mm_min_epu16(x, x1), x2), k.add_x), ly = unit(_mm_min_epu16(_mm_min_epu16(y, y1), y2), k.add_y);
			__m128i hx = unit(_mm_max_epu16(_mm_max_epu16(x, x1), x2), k.add_x), hy = unit(_mm_max_epu16(_mm_max_epu16(y, y1), y2), k.add_y);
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
			const __m128i in_high = _mm_and_si128(_mm_cmpgt_epi16(hx, k.high_x), _mm_cmpgt_epi16(hy, k.high_y));
			__m128i yes = _mm_andnot_si128(_mm_srai_epi16(bad, 15), in_high);
			if (at + 8 > n || skip != 0) [[unlikely]]
			{
				static constexpr s16 some[24] = {0, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0};
				yes = _mm_and_si128(yes, _mm_loadu_si128(reinterpret_cast<const __m128i*>(some + 8 - skip)));
				skip = 0;
				if (at + 8 > n)
					yes = _mm_and_si128(yes, _mm_loadu_si128(reinterpret_cast<const __m128i*>(some + 16 - (n - at))));
			}
			drawn |= static_cast<u64>(_mm_movemask_epi8(_mm_packs_epi16(yes, _mm_setzero_si128()))) << at;
			if constexpr (native)
			{
				const __m128i shut = _mm_xor_si128(yes, _mm_set1_epi16(-1));
				least_x = _mm_min_epu16(least_x, _mm_or_si128(lx, shut));
				least_y = _mm_min_epu16(least_y, _mm_or_si128(ly, shut));
				most_x = _mm_max_epi16(most_x, _mm_and_si128(hx, yes));
				most_y = _mm_max_epi16(most_y, _mm_and_si128(hy, yes));
			}
			else
			{
				least_x = _mm_min_epi16(least_x, _mm_blendv_epi8(_mm_set1_epi16(0x7fff), lx, yes));
				least_y = _mm_min_epi16(least_y, _mm_blendv_epi8(_mm_set1_epi16(0x7fff), ly, yes));
				most_x = _mm_max_epi16(most_x, _mm_blendv_epi8(_mm_set1_epi16(-32768), hx, yes));
				most_y = _mm_max_epi16(most_y, _mm_blendv_epi8(_mm_set1_epi16(-32768), hy, yes));
			}
		}

		if constexpr (made && !pair)
		{
			if (have == 0) [[likely]]
				m_forja_made_seen = {&head, k.xyof, k.cull, {least_x, least_y, most_x, most_y}, drawn, k.kind};
		}

		// The two before: they go on if a triangle uses them.
		if (loose != 0 && (drawn & 1) == 0)
		{
			if ((drawn & 2) == 0)
				p -= loose * VS;
			else if (loose == 2)
			{
				for (size_t i = 0; i < VS; i += 16)
					_mm_store_si128(reinterpret_cast<__m128i*>(p - 2 * VS + i), _mm_load_si128(reinterpret_cast<const __m128i*>(p - VS + i)));
				p -= VS;
			}
		}

		u8* const first = p;
		u64 tri = (static_cast<u64>((p - v) / VS) - 2) * ONE + 0x0000000200010000ull;
		__m128i odd = _mm_setzero_si128();
		u64 need = drawn | (drawn >> 1) | (drawn >> 2) | (3ull << (n - 2));
		if constexpr (made)
		{
			// There's nothing to make of each vertex: the ones that stay, by the runs they come in, and then each run's triangles.
			__m128i half_min = _mm_set1_epi32(-1), half_max = _mm_setzero_si128(), word_min = half_min, word_max = half_max;
			__m128i color_min = half_min, color_max = half_max, nans = half_max;
			__m128 st_min = _mm_set1_ps(FLT_MAX), st_max = _mm_set1_ps(-FLT_MAX), q_min = st_min, q_max = st_max;
			// Look: 0, copy them; 1, and take their trace, as ForjaRunAdd; 2, but for the positions.
			const auto copy = [&]<int Look>(u64 those) __attribute__((always_inline)) {
				while (those != 0)
				{
					const u32 from = static_cast<u32>(__builtin_ctzll(those));
					const u64 after = those + (1ull << from); // 0: up to the 64th
					const u32 run = (after ? static_cast<u32>(__builtin_ctzll(after)) : 64) - from;
					const u8 *half = in + from * IN, *point = in_xyz + from * PS;
					u8* const end = p + run * VS;
					const auto one = [&](size_t i, __m128i& m0, __m128i& m1) __attribute__((always_inline)) {
						m0 = _mm_load_si128(reinterpret_cast<const __m128i*>(half + i * IN));
						m1 = _mm_or_si128(rest, _mm_load_si128(reinterpret_cast<const __m128i*>(point + i * PS)));
						_mm_store_si128(reinterpret_cast<__m128i*>(p + i * VS), m0);
						_mm_store_si128(reinterpret_cast<__m128i*>(p + i * VS + 16), m1);
					};
					if constexpr (Look != 0)
					{
						for (size_t next = 2 - (run & 1); p != end; p += next * VS, half += next * IN, point += next * PS, next = 2) // two at a time (if they are odd, the first alone)
						{
							__m128i a0, a1, b0, b1;
							one(0, a0, a1);
							if (next == 2) [[likely]]
								one(1, b0, b1);
							else
								b0 = a0, b1 = a1;
							const __m128 q = _mm_shuffle_ps(_mm_castsi128_ps(a0), _mm_castsi128_ps(b0), _MM_SHUFFLE(3, 3, 3, 3));
							const __m128 st = _mm_div_ps(_mm_castsi128_ps(_mm_unpacklo_epi64(a0, b0)), q);
							nans = _mm_or_si128(nans, _mm_castps_si128(_mm_cmpunord_ps(st, st)));
							st_min = _mm_min_ps(st_min, st);
							st_max = _mm_max_ps(st_max, st);
							q_min = _mm_min_ps(q_min, q);
							q_max = _mm_max_ps(q_max, q);
							color_min = _mm_min_epu8(_mm_min_epu8(color_min, a0), b0);
							color_max = _mm_max_epu8(_mm_max_epu8(color_max, a0), b0);
							if constexpr (Look == 1)
							{
								half_min = _mm_min_epu16(_mm_min_epu16(half_min, a1), b1);
								half_max = _mm_max_epu16(_mm_max_epu16(half_max, a1), b1);
								word_min = _mm_min_epu32(_mm_min_epu32(word_min, a1), b1);
								word_max = _mm_max_epu32(_mm_max_epu32(word_max, a1), b1);
							}
						}
					}
					else
					{
						for (; p != end; p += VS, half += IN, point += PS)
						{
							__m128i m0, m1;
							one(0, m0, m1);
						}
					}
					for (u64 each = drawn >> from & (~0ull >> (64 - run)); each != 0; each &= each - 1)
					{
						const u64 t = tri + s_forja_threes.of[__builtin_ctzll(each)];
						std::memcpy(idx, &t, 8); // (the fourth isn't needed: the next one covers it)
						idx += 3;
					}
					tri += s_forja_threes.of[run - 1] + ONE;
					those &= after;
				}
			};
			constexpr u32 kWanted = 1u << 3 | 1u << 4, kAll = kWanted | 1u << 8; // ForjaRunAdd's
			ForjaMadeSeen& seen = m_forja_made_seen;
			if (drawn != 0 && have == 0 && m_forja_role == ForjaFront && g_forja_gs_run_trace.load(std::memory_order_relaxed) != 0 &&
				g_forja_gs_copy_trace.load(std::memory_order_relaxed) != 0 && (m_env.PRIM.U32[0] & kAll) == kWanted && (head.mark & ForjaHechos::kOddQ) == 0 &&
				(!pair || (again && seen.boxed && seen.run_indices != 0 && seen.own_fog == own_fog))) [[likely]]
			{
				const u64 used = drawn | (drawn >> 1) | (drawn >> 2); // all but maybe the last two, and from the first one that stays
				const u32 start = static_cast<u32>((p - v) / VS), indices = 3 * static_cast<u32>(__builtin_popcountll(drawn));
				u32 before = 0;
				ForjaAbSeg* const mate = ForjaRunMate(start, indices, before);
				traced = true;
				if (pair && mate && before == seen.run_at && indices == seen.run_indices && ib.buff[before] == seen.run_first) [[likely]]
				{
					const bool same_fog = own_fog || ((static_cast<u32>(_mm_extract_epi32(rest, 3)) ^ seen.fog) & 0xff) == 0;
					mate->same_fog = (mate->same == 0 || mate->same_fog != 0) && same_fog ? 1 : 0;
					mate->same = static_cast<u16>(mate->same + indices);
				}
				else if (mate) // as any other, if it begins like that one
				{
					u64 here, there;
					std::memcpy(&here, in_xyz + __builtin_ctzll(used) * PS, 8);
					std::memcpy(&there, v + ib.buff[before] * VS + 16, 8);
					traced = here != there;
				}
				if (traced)
				{
					copy.template operator()<pair ? 2 : 1>(used);
					copy.template operator()<0>(need & ~used);
					if constexpr (pair)
					{
						const __m128i was = _mm_setr_epi32(0, 0, 0, static_cast<int>(seen.fog)), now = _mm_and_si128(rest, _mm_setr_epi32(0, 0, 0, -1));
						half_min = seen.run_box[0];
						half_max = seen.run_box[1];
						word_min = _mm_or_si128(_mm_xor_si128(seen.run_box[2], was), now);
						word_max = _mm_or_si128(_mm_xor_si128(seen.run_box[3], was), now);
					}
					own.half_min = half_min;
					own.half_max = half_max;
					own.word_min = word_min;
					own.word_max = word_max;
					own.color_min = color_min;
					own.color_max = color_max;
					own.nan = nans;
					own.st_min = st_min;
					own.st_max = st_max;
					own.q_min = q_min;
					own.q_max = q_max;
					own.vertices = static_cast<u32>(__builtin_popcountll(used));
					own.indices = indices;
				}
			}
			if (!traced)
				copy.template operator()<0>(need);
			if constexpr (!pair)
			{
				if (have == 0) [[likely]]
				{
					seen.run_at = ib.tail;
					seen.run_indices = static_cast<u32>(idx - idx_first);
					seen.run_first = idx_first[0];
					seen.fog = static_cast<u32>(_mm_extract_epi32(rest, 3));
					seen.own_fog = own_fog;
					seen.boxed = traced;
					if (traced)
					{
						seen.run_box[0] = half_min;
						seen.run_box[1] = half_max;
						seen.run_box[2] = word_min;
						seen.run_box[3] = word_max;
					}
				}
			}
		}
		else
		{
			for (; need != 0; need &= need - 1)
			{
				const u64 i = static_cast<u64>(__builtin_ctzll(need));
				const GIFPackedReg* const s = reinterpret_cast<const GIFPackedReg*>(in + i * IN);
				const __m128i rz = _mm_load_si128(reinterpret_cast<const __m128i*>(in_xyz + i * PS));
				__m128i m0, m1;
				if constexpr (has_uv)
					ForjaVertexOf<f2, has_uv, has_fog, false, step>(s, rz, rest, st_same, q_same, m0, m1, s_forja_lote_masks);
				else
				{
					m0 = _mm_blend_epi16(_mm_shuffle_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(&s[0])), _MM_SHUFFLE(2, 2, 1, 0)),
						_mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(&s[1])), _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, 0, 4, 8, 12, -1, -1, -1, -1)), 0x30);
					// Q = 0 or not a number, once for all of them: twice its bits less one leaves both at the top.
					odd = _mm_max_epu32(odd, _mm_add_epi32(_mm_add_epi32(m0, m0), _mm_set1_epi32(-1)));
					m1 = rest;
					if constexpr (has_fog)
						m1 = _mm_or_si128(m1, _mm_and_si128(_mm_srli_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(&s[2])), 4), _mm_setr_epi32(0, 0, 0, 0xff)));
					if constexpr (f2)
					{
						const __m128i zf = _mm_and_si128(_mm_srli_epi32(rz, 4), _mm_setr_epi32(0, 0, 0x00ffffff, 0xff));
						m1 = _mm_or_si128(m1, _mm_or_si128(_mm_shuffle_epi8(rz, _mm_setr_epi8(0, 1, 4, 5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1)),
												  _mm_shuffle_epi8(zf, _mm_setr_epi8(-1, -1, -1, -1, 8, 9, 10, 11, -1, -1, -1, -1, 12, 13, 14, 15))));
					}
					else
						m1 = _mm_or_si128(m1, _mm_shuffle_epi8(rz, _mm_setr_epi8(0, 1, 4, 5, 8, 9, 10, 11, -1, -1, -1, -1, -1, -1, -1, -1)));
				}
				_mm_store_si128(reinterpret_cast<__m128i*>(p), m0);
				_mm_store_si128(reinterpret_cast<__m128i*>(p + 16), m1);
				p += VS;
				std::memcpy(idx, &tri, 8); // written always, kept if the triangle is drawn (the fourth isn't needed: the next one covers it)
				tri += ONE;
				u16* const more = idx + 3;
				idx = ((drawn >> i) & 1) != 0 ? more : idx;
			}
		}
		if constexpr (!has_uv)
		{
			if (made ? (head.mark & ForjaHechos::kOddQ) != 0 : static_cast<u32>(_mm_extract_epi32(odd, 3)) >= 0xff000000u) [[unlikely]]
			{
				for (u8* f = first; f < p; f += VS)
				{
					GSVertex& w = *reinterpret_cast<GSVertex*>(f);
					const u32 q = std::bit_cast<u32>(w.RGBAQ.Q);
					if (q == 0)
						w.RGBAQ.Q = FLT_MIN;
					else if (nan && (q & 0x7fffffffu) > 0x7f800000u)
						w.RGBAQ.Q = FLT_MAX;
				}
			}
		}
		loose = drawn != 0 ? std::min<u32>(n - 1 - (63 - static_cast<u32>(__builtin_clzll(drawn))), 2) : 2;
		in += n * IN;
		in_xyz += n * PS;
		left -= n;
	}

	vb.tail = static_cast<u32>((p - v) / VS);
	vb.head = vb.tail - 2;
	vb.next = vb.tail - loose;
	const u32 xe = vb.xy_tail = xt + count;
	for (u32 i = 1; i <= 3; i++)
	{
		const GSVector4i w = GSVector4i::load<true>(in_xyz - i * PS);
		const s32 x = static_cast<s32>(w.U32[0] & 0xffff), y = static_cast<s32>(made ? w.U32[0] >> 16 : w.U32[1] & 0xffff);
		vb.xy[(xe - i) & 3] = GSVector4i(x, y, x, y).sub32(m_xyof);
	}
	if (idx != idx_first)
	{
		if (ib.tail == 0)
			ForjaDrawBegins();
		const auto least = [](__m128i w) { return _mm_cvtsi128_si32(_mm_minpos_epu16(native ? w : _mm_xor_si128(w, _mm_set1_epi16(-32768)))) & 0xffff; };
		const auto most = [](__m128i w) { return (~_mm_cvtsi128_si32(_mm_minpos_epu16(_mm_xor_si128(w, _mm_set1_epi16(native ? -1 : 0x7fff))))) & 0xffff; };
		const s32 ox = k.off_x, oy = k.off_y;
		GSVector4i rect;
		if constexpr (native)
			rect = GSVector4i(least(least_x) - (ox >> 4), least(least_y) - (oy >> 4), most(most_x) - (ox >> 4), most(most_y) - (oy >> 4));
		else
			rect = GSVector4i((least(least_x) - ox) >> 4, (least(least_y) - oy) >> 4, ((most(most_x) - ox) >> 4) + 1, ((most(most_y) - oy) >> 4) + 1);
		temp_draw_rect = (ib.tail == 0 ? rect : temp_draw_rect.runion(rect)).rintersect(m_context->scissor.in);
		ib.tail += static_cast<u32>(idx - idx_first);
		if (traced)
			ForjaRunJoin(own, idx_first[0]);
		else if (!has_uv && m_forja_role == ForjaFront && g_forja_gs_run_trace.load(std::memory_order_relaxed) != 0) // 579
			ForjaRunAdd(idx_first[0], idx[-1] + 1u - idx_first[0], static_cast<u32>(idx - idx_first));
	}
	std::memcpy(&m_v, p - VS, VS);
	m_v.FOG &= ~tag;
	if constexpr (!has_uv)
		m_q = m_v.RGBAQ.Q;
	return r_end;
}

// Strips and lists of triangles, from r to r_end: the same as VertexKick one by one, with everything in the CPU's registers. Each triangle's box
// has its lower corner's signs changed, so joining boxes is only a minimum. Whoever calls knows that no register asks for a cut.
// Gives back how far it got: r_end, or less if the draw filled up (VERTEXCOUNT).
template <u32 prim, bool native, bool f2, bool has_uv, bool has_fog, bool nan, u32 step>
__noinline const GIFPackedReg* GSState::ForjaTriangles(const GIFPackedReg* RESTRICT r, const GIFPackedReg* const r_end)
{
	static_assert(prim == GS_TRIANGLELIST);
	constexpr size_t VS = sizeof(GSVertex);
	constexpr u64 ONE = 0x0000000100010001ull;
	const u32 count = static_cast<u32>((r_end - r) / step);
	while (m_vertex->tail + count + 4 >= m_max_vertex_count)
		GrowVertexBuffer();

	GSVertexBuff& vb = *m_vertex;
	GSIndexBuff& ib = *m_index;
	u8* const RESTRICT v = reinterpret_cast<u8*>(vb.buff);
	const u16* const idx_first = ib.buff + ib.tail;
	u16* RESTRICT idx = ib.buff + ib.tail;
	bool started = ib.tail != 0;
	size_t head = vb.head * VS, tail = vb.tail * VS, next = vb.next * VS;
	u64 tri = vb.head * ONE + 0x0000000200010000ull;
	const GIFPackedReg* const r_was = r;

	const __m128i signs = _mm_setr_epi32(1, 1, -1, -1);
	const u32 xt = vb.xy_tail;
	__m128i a0 = _mm_sign_epi32(vb.xy[(xt - 1) & 3].m, signs), a1 = _mm_sign_epi32(vb.xy[(xt - 2) & 3].m, signs), a2 = _mm_sign_epi32(vb.xy[(xt - 3) & 3].m, signs);
	const __m128i off = _mm_sign_epi32(m_xyof.m, _mm_setr_epi32(-1, -1, 1, 1));
	const GSVector4i& sc = m_context->scissor.cull;
	const __m128i cull = m_scissor_invalid ? _mm_set1_epi32(0x3fffffff) : _mm_setr_epi32(-sc.z, -sc.w, sc.x - 1, sc.y - 1);
	const u32 tag = m_forja_ab_tag;
	const __m128i rest = _mm_setr_epi32(0, 0, has_uv ? 0 : static_cast<int>(m_v.UV), static_cast<int>((has_fog || f2 ? 0 : m_v.FOG) | tag));
	const __m128i st_same = _mm_loadl_epi64(&m_v.m[0]);
	const __m128i q_same = _mm_cvtsi32_si128(static_cast<int>(std::bit_cast<u32>(m_q)));
	__m128i all = _mm_set1_epi32(0x7fffffff);
	size_t at;
	do
	{
		const __m128i rz = _mm_load_si128(reinterpret_cast<const __m128i*>(&r[step - 1]));
		const __m128i rgba = _mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(&r[1])), _mm_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
		__m128i m0, m1 = rest;
		if constexpr (has_uv)
		{
			const __m128i w = _mm_and_si128(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&r[0])), _mm_set1_epi32(0x3fff));
			m1 = _mm_or_si128(m1, _mm_shuffle_epi8(w, _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 4, 5, -1, -1, -1, -1)));
			m0 = _mm_unpacklo_epi64(st_same, _mm_unpacklo_epi32(rgba, q_same));
		}
		else
		{
			__m128i q = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&r[0].U64[1]));
			q = _mm_or_si128(q, _mm_and_si128(_mm_cmpeq_epi32(q, _mm_setzero_si128()), _mm_castps_si128(_mm_set1_ps(FLT_MIN))));
			if constexpr (nan)
				q = _mm_castps_si128(_mm_blendv_ps(_mm_castsi128_ps(q), _mm_set1_ps(FLT_MAX), _mm_cmpunord_ps(_mm_castsi128_ps(q), _mm_castsi128_ps(q))));
			m0 = _mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&r[0])), _mm_unpacklo_epi32(rgba, q));
		}
		if constexpr (has_fog)
			m1 = _mm_or_si128(m1, _mm_and_si128(_mm_srli_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(&r[2])), 4), _mm_setr_epi32(0, 0, 0, 0xff)));
		if constexpr (f2)
		{
			const __m128i zf = _mm_and_si128(_mm_srli_epi32(rz, 4), _mm_setr_epi32(0, 0, 0x00ffffff, 0xff));
			m1 = _mm_or_si128(m1, _mm_or_si128(_mm_shuffle_epi8(rz, _mm_setr_epi8(0, 1, 4, 5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1)),
									  _mm_shuffle_epi8(zf, _mm_setr_epi8(-1, -1, -1, -1, 8, 9, 10, 11, -1, -1, -1, -1, 12, 13, 14, 15))));
		}
		else
			m1 = _mm_or_si128(m1, _mm_shuffle_epi8(rz, _mm_setr_epi8(0, 1, 4, 5, 8, 9, 10, 11, -1, -1, -1, -1, -1, -1, -1, -1)));
		_mm_store_si128(reinterpret_cast<__m128i*>(v + tail), m0);
		_mm_store_si128(reinterpret_cast<__m128i*>(v + tail + 16), m1);
		a2 = a1;
		a1 = a0;
		a0 = _mm_add_epi32(_mm_sign_epi32(_mm_shuffle_epi8(rz, _mm_setr_epi8(0, 1, -1, -1, 4, 5, -1, -1, 0, 1, -1, -1, 4, 5, -1, -1)), signs), off);
		at = tail;
		tail += VS;
		r += step;
		if (tail - head < 3 * VS)
			continue;
		if ((r[-1].U32[3] & 0x8000) == 0)
		{
			__m128i box = _mm_min_epi32(_mm_min_epi32(a0, a1), a2);
			if constexpr (native)
				box = _mm_sub_epi32(_mm_and_si128(_mm_add_epi32(box, _mm_setr_epi32(15, 15, 16, 16)), _mm_set1_epi32(~15)), _mm_setr_epi32(0, 0, 1, 1));
			else
				box = _mm_sub_epi32(box, _mm_and_si128(_mm_cmpeq_epi32(_mm_and_si128(box, _mm_set1_epi32(15)), _mm_setzero_si128()), _mm_setr_epi32(0, 0, -1, -1)));
			const __m128i flat = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi64(a0, a1), _mm_cmpeq_epi64(a1, a2)), _mm_cmpeq_epi64(a0, a2));
			const __m128i in = _mm_and_si128(_mm_add_epi32(box, cull), _mm_add_epi32(box, _mm_shuffle_epi32(box, 0x4e)));
			if (_mm_movemask_ps(_mm_castsi128_ps(_mm_andnot_si128(flat, in))) == 0xf)
			{
				if (!started) [[unlikely]]
				{
					ForjaDrawBegins();
					started = true;
				}
				if constexpr (prim == GS_TRIANGLESTRIP)
				{
					if (next < head) // what was left out doesn't stay in between
					{
						for (size_t k = 0; k < 3 * VS; k += 16)
							_mm_store_si128(reinterpret_cast<__m128i*>(v + next + k), _mm_load_si128(reinterpret_cast<const __m128i*>(v + head + k)));
						tri -= ((head - next) / VS) * ONE;
						head = next;
						tail = next + 3 * VS;
					}
				}
				std::memcpy(idx, &tri, 8); // (the fourth isn't needed: the next one covers it)
				idx += 3;
				next = head + 3 * VS;
				all = _mm_min_epi32(all, box);
				if constexpr (prim == GS_TRIANGLESTRIP)
				{
					head += VS;
					tri += ONE;
				}
				else
				{
					head = next;
					tri += 3 * ONE;
				}
				if (tail >= MaxVerticesForPrim(prim) * VS) [[unlikely]]
					break;
				continue;
			}
		}
		if constexpr (prim == GS_TRIANGLESTRIP)
		{
			head += VS;
			tri += ONE;
		}
		else
			tail = head;
	} while (r < r_end);

	vb.head = static_cast<u32>(head / VS);
	vb.tail = static_cast<u32>(tail / VS);
	vb.next = static_cast<u32>(next / VS);
	const u32 xe = vb.xy_tail = xt + static_cast<u32>((r - r_was) / step);
	_mm_store_si128(&vb.xy[(xe - 1) & 3].m, _mm_sign_epi32(a0, signs));
	_mm_store_si128(&vb.xy[(xe - 2) & 3].m, _mm_sign_epi32(a1, signs));
	_mm_store_si128(&vb.xy[(xe - 3) & 3].m, _mm_sign_epi32(a2, signs));
	if (idx != idx_first)
	{
		const GSVector4i rect = GSVector4i(_mm_sign_epi32(all, signs)).sra32<4>() + GSVector4i(0, 0, 1, 1);
		temp_draw_rect = (ib.tail == 0 ? rect : temp_draw_rect.runion(rect)).rintersect(m_context->scissor.in);
		ib.tail += static_cast<u32>(idx - idx_first);
		if (!has_uv && m_forja_role == ForjaFront && g_forja_gs_run_trace.load(std::memory_order_relaxed) != 0) // 579
			ForjaRunAdd(idx_first[0], idx[-1] + 1u - idx_first[0], static_cast<u32>(idx - idx_first));
	}
	std::memcpy(&m_v, v + at, VS);
	m_v.FOG &= ~tag;
	if constexpr (!has_uv)
		m_q = m_v.RGBAQ.Q;
	return r;
}

// From a format and a primitive to the loop above. False: none of this is for it. checks: CheckFlushes vertex by vertex, as the loose handlers do
// (the ST+RGBA+XYZ ones look once, when they begin, and already did).
template <u32 prim, bool nan>
bool GSState::ForjaBatch(const GIFPackedReg* RESTRICT r, u32 n, const ForjaFormat& f, bool checks)
{
	const u32 step = f.nreg;
	if (!f.fast || !g_forja_gs_lotes.load(std::memory_order_relaxed) || GSConfig.UserHacks_DrawBuffering || GSConfig.UserHacks_Limit24BitDepth != GSLimit24BitDepth::Disabled ||
		(PRIM->AA1 && IsCoverageAlphaSupported()) || (f.has_uv && m_fpGIFPackedRegHandlers[GIF_REG_UV] != &GSState::GIFPackedRegHandlerUV))
		return false;
	if constexpr (prim == GS_TRIANGLESTRIP)
	{
		if (m_vertex->tail - m_vertex->head > 2) [[unlikely]] // never, as VertexKick, ApplyPRIM and FlushPrimRestart leave a strip
			return false;
	}
	typedef const GIFPackedReg* (GSState::*Fn)(const GIFPackedReg* RESTRICT, const GIFPackedReg*);
#define FORJA_T(NAT, UV) \
	ForjaLoop<prim, NAT, false, UV, false, nan, 3>(), ForjaLoop<prim, NAT, true, UV, false, nan, 3>(), ForjaLoop<prim, NAT, false, UV, false, nan, 4>(), \
		ForjaLoop<prim, NAT, true, UV, false, nan, 4>(), ForjaLoop<prim, NAT, false, UV, true, nan, 4>()
	static constexpr Fn fn[4][5] = {{FORJA_T(false, false)}, {FORJA_T(true, false)}, {FORJA_T(false, true)}, {FORJA_T(true, true)}};
#undef FORJA_T
	const Fn go = fn[(f.has_uv ? 2 : 0) | (m_nativeres ? 1 : 0)][step == 3 ? (f.f2 ? 1 : 0) : f.has_fog ? 4 : f.f2 ? 3 : 2];
	const GIFPackedReg* const r_end = r + n * step;
	while (r < r_end)
	{
		if (checks && !ForjaNothingToCut())
		{
			const GIFPackedReg* p = r;
			if (GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) == GSUtil::GetPrimClass(m_env.PRIM.PRIM) && !(m_dirty_gs_regs & (1 << DIRTY_REG_XYOFFSET)))
			{
				// The first vertices that don't draw cut nothing: they go with what there was. (579: or, a strip's, with what comes, in one go: the
				// cut leaves nothing of them behind either way.)
				while (p < r_end && (p[step - 1].U32[3] & 0x8000))
					p += step;
				if (p != r && (prim != GS_TRIANGLESTRIP || p == r_end || g_forja_gs_strip8.load(std::memory_order_relaxed) == 0))
				{
					r = (this->*go)(r, p);
					if (r == r_end)
						break;
				}
			}
			// The cut, with this vertex half there (its XYZ is missing), as when the registers come one by one.
			if (f.has_st)
				GIFPackedRegHandlerSTQ(p + f.st);
			else
				GIFPackedRegHandlerUV(p + f.uv);
			GIFPackedRegHandlerRGBA(p + f.rgba);
			if (f.has_fog)
				GIFPackedRegHandlerFOG(p + f.fog);
			CheckFlushes();
		}
		r = (this->*go)(r, r_end);
		if (m_vertex->tail >= MaxVerticesForPrim(prim) && m_index->tail != 0 && m_vertex->next == m_vertex->tail)
			Flush(VERTEXCOUNT);
	}
	return true;
}

// 585 in the app, "Tiras sabidas": a strip with everything known (ForjaHechos::Known) for the registers there are now, because it came so from the VU
// thread or because it's asked here. What is left is to copy the vertices that stay and write the indices. The same as ForjaStrip8 to the byte.
// pair: the second one, whose Known is the first one's.
template <bool pair>
__noinline bool GSState::ForjaKnownStrip(const u8* piece)
{
	const ForjaHechos::Head& head = *reinterpret_cast<const ForjaHechos::Head*>(piece);
	const ForjaHechos::Head& first = head.First();
	const ForjaHechos::Known* known = first.Told();
	const ForjaStripLimits& k = m_forja_strip_limits;
	GSVertexBuff& vb = *m_vertex;
	GSIndexBuff& ib = *m_index;
	const u32 n = head.Count();
	if (k.kind != (m_nativeres ? 1 : 2) || vb.tail != vb.head || vb.next < vb.tail || m_scissor_invalid ||
		vb.tail + n >= MaxVerticesForPrim(GS_TRIANGLESTRIP)) [[unlikely]]
		return false;
	const __m128i other = _mm_or_si128(_mm_xor_si128(k.cull, m_context->scissor.cull.m), _mm_xor_si128(k.xyof, m_xyof.m));
	if (!_mm_testz_si128(other, other)) [[unlikely]]
		return false;
	// The two before don't count here, but ForjaStrip8 leaves these to the usual way, that keeps more vertices (of no triangle): the same then.
	const __m128i was = _mm_or_si128(_mm_add_epi32(vb.xy[(vb.xy_tail - 1) & 3].m, m_xyof.m), _mm_add_epi32(vb.xy[(vb.xy_tail - 2) & 3].m, m_xyof.m));
	if (!_mm_testz_si128(was, _mm_set1_epi32(static_cast<int>(0xffff0000u)))) [[unlikely]] // (XYOFFSET changed since)
		return false;
	const bool here = !known || known->limits == 0 || known->limits != k.published;
	if (here)
	{
		if (ForjaHechos::g_known.load(std::memory_order_relaxed) != 1 || n < 4 || ((head.mark | first.mark) & ForjaHechos::kOddQ) != 0) [[unlikely]]
			return false;
		if (!pair || m_forja_known_of != &first || m_forja_known.limits != k.published)
		{
			(m_nativeres ? ForjaHechos::Know<true, false, true> : ForjaHechos::Know<false, false, true>)(m_forja_known, k.published, k.all, first.Vertices(), nullptr, n, first.hidden);
			m_forja_known_of = &first;
		}
		known = &m_forja_known;
	}
	while (vb.tail + n + 4 >= m_max_vertex_count)
		GrowVertexBuffer();

	constexpr size_t VS = sizeof(GSVertex), IN = pair ? 16 : VS; // from a vertex's first half to the next one's
	constexpr u64 ONE = 0x0000000100010001ull;
	const u8 *const halves = head.Vertices(), *const points = first.Vertices() + 16;
	const u64 drawn = known->drawn, used = drawn | drawn >> 1 | drawn >> 2; // (the vertices of some triangle)
	const u32 start = vb.tail, indices = 3 * static_cast<u32>(__builtin_popcountll(drawn));
	u8* const v = reinterpret_cast<u8*>(vb.buff);
	u8* p = v + start * VS;
	u16* const idx_first = ib.buff + ib.tail;
	{ // what comes after this one, and where it will go: as ForjaStrip8
		const u8 *ahead = halves + (pair ? 320 : 12 * VS), *const until = ahead + n * IN;
		const u8* out = p;
		do
		{
			__builtin_prefetch(ahead, 0, 3);
			__builtin_prefetch(ahead + 64, 0, 3);
			__builtin_prefetch(out, 1, 3);
			__builtin_prefetch(out + 64, 1, 3);
			ahead += 128;
			out += 128;
		} while (ahead < until);
	}

	const u32 tag = m_forja_ab_tag;
	const bool own_fog = (head.mark & ForjaHechos::kFog) != 0;
	const __m128i rest = _mm_setr_epi32(0, 0, static_cast<int>(m_v.UV), static_cast<int>((own_fog ? 0 : m_v.FOG) | tag));
	ForjaMadeSeen& seen = m_forja_made_seen;

	// The trace, and 588's question (ForjaRunMate) before anything is written.
	constexpr u32 kWanted = 1u << 3 | 1u << 4, kAll = kWanted | 1u << 8; // ForjaRunAdd's
	const bool trace = drawn != 0 && m_forja_role == ForjaFront && g_forja_gs_run_trace.load(std::memory_order_relaxed) != 0;
	bool traced = trace && known->vertices != 0 && g_forja_gs_copy_trace.load(std::memory_order_relaxed) != 0 && (m_env.PRIM.U32[0] & kAll) == kWanted;
	if (pair && here && traced)
		traced = ForjaHechos::KnowHalves(m_forja_known.strip[1], halves, used);
	if (traced)
	{
		u32 before = 0;
		ForjaAbSeg* const mate = ForjaRunMate(start, indices, before);
		if (pair && mate && seen.known == &first && before == seen.run_at && indices == seen.run_indices && ib.buff[before] == seen.run_first) [[likely]]
		{
			// By construction it's the first one's mesh. The FOG is the same too unless it's the GS's own, and that one has changed since.
			const bool same_fog = own_fog || ((m_v.FOG ^ seen.fog) & 0xff) == 0;
			mate->same_fog = (mate->same == 0 || mate->same_fog != 0) && same_fog ? 1 : 0;
			mate->same = static_cast<u16>(mate->same + indices);
		}
		else if (mate) // as any other, if it begins like that one
		{
			u64 here, there;
			std::memcpy(&here, points + __builtin_ctzll(used) * VS, 8);
			std::memcpy(&there, v + ib.buff[before] * VS + 16, 8);
			traced = here != there;
		}
	}

	// The vertices that stay, by the runs they come in, two at a time (one more may be written: there's room, and the next ones go over it), and each
	// run's triangles.
	u16* RESTRICT idx = idx_first;
	u64 tri = (static_cast<u64>(start) - 2) * ONE + 0x0000000200010000ull;
	for (u64 those = used | (3ull << (n - 2)); those != 0;)
	{
		const u32 from = static_cast<u32>(__builtin_ctzll(those));
		const u64 after = those + (1ull << from); // 0: up to the 64th
		const u32 run = (after ? static_cast<u32>(__builtin_ctzll(after)) : 64) - from;
		const u8 *half = halves + from * IN, *point = points + from * VS;
		u8* const next = p + run * VS;
		do
		{
			const auto one = [&](size_t i) __attribute__((always_inline)) {
				_mm_store_si128(reinterpret_cast<__m128i*>(p + i * VS), _mm_load_si128(reinterpret_cast<const __m128i*>(half + i * IN)));
				_mm_store_si128(reinterpret_cast<__m128i*>(p + i * VS + 16),
					_mm_or_si128(rest, _mm_load_si128(reinterpret_cast<const __m128i*>((pair ? point : half + 16) + i * VS))));
			};
			one(0);
			one(1);
			half += 2 * IN;
			if constexpr (pair)
				point += 2 * VS;
			p += 2 * VS;
		} while (p < next);
		p = next;
		for (u64 each = drawn >> from & (~0ull >> (64 - run)); each != 0; each &= each - 1)
		{
			const u64 t = tri + s_forja_threes.of[__builtin_ctzll(each)];
			std::memcpy(idx, &t, 8); // (the fourth isn't needed: the next one covers it)
			idx += 3;
		}
		tri += s_forja_threes.of[run - 1] + ONE;
		those &= after;
	}

	if constexpr (!pair)
	{
		seen.known = &first;
		seen.run_at = ib.tail;
		seen.run_indices = indices;
		seen.run_first = idx_first[0];
		seen.fog = m_v.FOG;
	}
	vb.tail = static_cast<u32>((p - v) / VS);
	vb.head = vb.tail - 2;
	vb.next = vb.tail - (drawn != 0 ? std::min<u32>(n - 1 - (63 - static_cast<u32>(__builtin_clzll(drawn))), 2) : 2);
	const u32 xe = vb.xy_tail = vb.xy_tail + n;
	const u8* const last = points + n * VS;
	for (u32 i = 1; i <= 3; i++)
	{
		const __m128i xy = _mm_cvtepu16_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(last - i * VS)));
		vb.xy[(xe - i) & 3] = GSVector4i(_mm_unpacklo_epi64(xy, xy)).sub32(m_xyof);
	}
	if (drawn != 0) [[likely]]
	{
		if (ib.tail == 0)
			ForjaDrawBegins();
		const GSVector4i rect = GSVector4i::load<false>(known->box);
		temp_draw_rect = (ib.tail == 0 ? rect : temp_draw_rect.runion(rect)).rintersect(m_context->scissor.in);
		ib.tail += indices;
		if (traced)
		{
			const ForjaHechos::Known::Strip& strip = known->strip[pair];
			const __m128 st = _mm_load_ps(strip.st_least), other_half = _mm_load_ps(reinterpret_cast<const float*>(&strip.color_least)); // [color, Q, color, Q]
			GSVertexTrace::ForjaRunning own;
			own.half_min = own.word_min = _mm_or_si128(rest, known->least);
			own.half_max = own.word_max = _mm_or_si128(rest, known->most);
			own.color_min = _mm_castps_si128(_mm_movelh_ps(other_half, other_half)); // (in the third of the four)
			own.color_max = _mm_castps_si128(other_half);
			own.nan = _mm_setzero_si128();
			own.st_min = _mm_movelh_ps(st, st);
			own.st_max = _mm_movehl_ps(st, st);
			own.q_min = _mm_shuffle_ps(other_half, other_half, _MM_SHUFFLE(1, 1, 1, 1));
			own.q_max = _mm_shuffle_ps(other_half, other_half, _MM_SHUFFLE(3, 3, 3, 3));
			own.indices = indices;
			own.vertices = known->vertices;
			ForjaRunMerge(own, idx_first[0]);
		}
		else if (trace)
			ForjaRunAdd(idx_first[0], idx[-1] + 1u - idx_first[0], indices);
	}
	std::memcpy(&m_v, p - VS, VS);
	m_v.FOG &= ~tag;
	m_q = m_v.RGBAQ.Q;
	return true;
}

// And one that doesn't.
template <u32 step>
__noinline const GIFPackedReg* GSState::ForjaLookAtStrip(const GIFPackedReg* r, const GIFPackedReg* r_end)
{
	return m_nativeres ? ForjaStrip8<true, false, false, false, true, step>(r, r_end) : ForjaStrip8<false, false, false, false, true, step>(r, r_end);
}

// 585 in the app, "Vertices ya hechos": a strip that the VU1 left made, as ForjaBatch does with the usual ones. False: nothing is done with it, or
// nothing but the cut that comes before it, and it has to go the other way.
__fi bool GSState::ForjaMadeStrip(const u8* piece)
{
	if (m_fpForjaVerticesNow[0] != m_fpForjaVertices[GS_TRIANGLESTRIP][0] || !g_forja_gs_lotes.load(std::memory_order_relaxed) ||
		g_forja_gs_strip8.load(std::memory_order_relaxed) == 0 || GSConfig.UserHacks_DrawBuffering || GSConfig.UserHacks_Limit24BitDepth != GSLimit24BitDepth::Disabled ||
		(PRIM->AA1 && IsCoverageAlphaSupported()) || m_vertex->tail - m_vertex->head > 2 || (m_forja_auto_flush && !ForjaNoAutoFlush(GS_TRIANGLESTRIP))) [[unlikely]]
		return false;
	const ForjaHechos::Head& head = *reinterpret_cast<const ForjaHechos::Head*>(piece);
	const u32 n = head.Count(), size = head.Pair() ? 1 : 2;
	const GIFPackedReg* const r = reinterpret_cast<const GIFPackedReg*>(head.Vertices());
	const GIFPackedReg* const r_end = r + size * n;
	const auto go = [&]() __attribute__((always_inline)) {
		if (size == 1 ? ForjaKnownStrip<true>(piece) : ForjaKnownStrip<false>(piece)) [[likely]]
			return r_end;
		m_forja_made_head = &head;
		return size == 1 ? ForjaLookAtStrip<1>(r, r_end) : ForjaLookAtStrip<2>(r, r_end);
	};
	if (!ForjaNothingToCut())
	{
		const bool wait = GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) == GSUtil::GetPrimClass(m_env.PRIM.PRIM) && !(m_dirty_gs_regs & (1 << DIRTY_REG_XYOFFSET));
		const u64 shown = ~head.First().hidden & (~0ull >> (64 - n));
		if (wait && shown == 0)
			return go() == r_end;
		// The cut, with the first vertex that draws half there (its XYZ is missing).
		const u32 which = wait ? static_cast<u32>(__builtin_ctzll(shown)) : 0;
		std::memcpy(&m_v.m[0], r + size * which, 16);
		const u32 q = std::bit_cast<u32>(m_v.RGBAQ.Q);
		if (q == 0) [[unlikely]]
			m_v.RGBAQ.Q = FLT_MIN;
		else if ((q & 0x7fffffffu) > 0x7f800000u) [[unlikely]]
			m_v.RGBAQ.Q = FLT_MAX;
		m_q = m_v.RGBAQ.Q;
		if (head.mark & ForjaHechos::kFog)
			m_v.FOG = (reinterpret_cast<const GSVertex*>(head.First().Vertices()) + which)->FOG;
		CheckFlushes();
	}
	if (go() != r_end) [[unlikely]]
		return false;
	if (m_vertex->tail >= MaxVerticesForPrim(GS_TRIANGLESTRIP) && m_index->tail != 0 && m_vertex->next == m_vertex->tail)
		Flush(VERTEXCOUNT);
	return true;
}

// A piece of these, from its mark. Gives back its qwords.
__noinline u32 GSState::ForjaMade(const u8* mem, u32 size)
{
	static_assert(sizeof(GSVertex) == ForjaHechos::kVertex && offsetof(GSVertex, ST) == 0 && offsetof(GSVertex, RGBAQ) == 8 && offsetof(GSVertex, XYZ) == 16 &&
				  offsetof(GSVertex, UV) == 24 && offsetof(GSVertex, FOG) == 28);
	const ForjaHechos::Head& head = *reinterpret_cast<const ForjaHechos::Head*>(mem);
	const u32 n = head.Count(), qwc = head.Qwords();
	if (!head.Pair())
		m_forja_made_seen.piece = m_forja_made_seen.known = m_forja_known_of = nullptr;
	if (size < qwc || n == 0 || n > ForjaHechos::kMost) [[unlikely]] // never: the VU1 sends them whole
		return size;
	GIFPath& path = m_path[3];
	alignas(16) u8 whole[16 + 64 * ForjaHechos::kMost];
#if !defined(PCSX2_GS_RENDERER_PROBE)
	if (m_dump) [[unlikely]] // a dump has the usual packets only
	{
		ForjaHechos::Unmake(whole, mem);
		Transfer<3>(whole, 1 + 4 * n);
		return qwc;
	}
#endif
	// What is left of the tag is the usual one's (a saved state has it): what SetTag and its loops leave.
	path.tag.U64[0] = head.tag;
	path.nloop = 0;
	path.nreg = 4;
	path.reg = 0;
	path.type = GIFPath::TYPE_UNKNOWN;
	path.regs = GSVector4i(_mm_cvtsi32_si128(static_cast<int>((head.regs & 0xf) | (head.regs & 0xf0) << 4 | (head.regs & 0xf00) << 8 | (head.regs & 0xf000) << 12)));
	m_q = 1.0f;
	if (path.tag.PRE)
		ApplyPRIM(path.tag.PRIM);
	if (ForjaMadeStrip(mem)) [[likely]]
		return qwc;
	ForjaHechos::g_unmade.store(ForjaHechos::g_unmade.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	ForjaHechos::Unmake(whole, mem);
	const GIFTag tag = path.tag;
	reinterpret_cast<GIFTag*>(whole)->PRE = 0; // (already done)
	Transfer<3>(whole, 1 + 4 * n);
	path.tag = tag;
	return qwc;
}

// A packet of one of the formats above with any primitive: the usual handlers, called straight.
template <u32 prim, bool auto_flush, bool f2>
void GSState::ForjaVertices(const GIFPackedReg* RESTRICT r, u32 n, const ForjaFormat& f)
{
	if constexpr (prim == GS_TRIANGLESTRIP || prim == GS_TRIANGLELIST)
	{
		if ((!auto_flush || ForjaNoAutoFlush(prim)) && ForjaBatch<prim, true>(r, n, f, true)) [[likely]]
			return;
	}
	const GIFPackedRegHandler uv = m_fpGIFPackedRegHandlers[GIF_REG_UV]; // the one that ResetHandlers chose
	do
	{
		if (f.has_st)
			GIFPackedRegHandlerSTQ(r + f.st);
		if (f.has_uv)
			(this->*uv)(r + f.uv);
		if (f.has_rgba)
			GIFPackedRegHandlerRGBA(r + f.rgba);
		if (f.has_fog)
			GIFPackedRegHandlerFOG(r + f.fog);
		if constexpr (f2)
			GIFPackedRegHandlerXYZF2<prim, 0, auto_flush>(r + f.xyz);
		else
			GIFPackedRegHandlerXYZ2<prim, 0, auto_flush>(r + f.xyz);
		r += f.nreg;
	} while (--n > 0);
}

// 585 in the app, "Sprites de una vez". Each register went through its own function, and each sprite asked again if it was drawing over its own
// texture. Here it's the strip's loop with two vertices: only what is drawn gets written. What comes out is the same to the byte.
template <bool native, u32 kind>
__noinline const GIFPackedReg* GSState::ForjaSpriteLoop(const GIFPackedReg* RESTRICT r, const GIFPackedReg* const r_end)
{
	constexpr u32 step = s_forja_sprite_regs[kind].n, at0 = kind == 1 ? 2 : 1, at1 = step - 1; // where its two XYZ2 are
	const ForjaLoteMasks* masks = &s_forja_lote_masks;
	__asm__("" : "+r"(masks));
	const ForjaLoteMasks& k = *masks;
	const u32 count = static_cast<u32>((r_end - r) / step);
	while (std::min(m_vertex->tail + count * 2, MaxVerticesForPrim(GS_SPRITE)) + 4 >= m_max_vertex_count)
		GrowVertexBuffer();

	GSVertexBuff& vb = *m_vertex;
	GSIndexBuff& ib = *m_index;
	const u16* const idx_first = ib.buff + ib.tail;
	u16* RESTRICT idx = ib.buff + ib.tail;
	u32 at = vb.tail;
	__m128i* p = reinterpret_cast<__m128i*>(vb.buff + at);

	const __m128i signs = _mm_setr_epi32(1, 1, -1, -1);
	const __m128i off = _mm_sign_epi32(m_xyof.m, _mm_setr_epi32(-1, -1, 1, 1));
	const GSVector4i& sc = m_context->scissor.cull;
	const __m128i cull = m_scissor_invalid ? _mm_set1_epi32(0x3fffffff) : _mm_setr_epi32(-sc.z, -sc.w, sc.x - 1, sc.y - 1);
	const u32 tag = m_forja_ab_tag;
	const __m128i rest = _mm_setr_epi32(0, 0, kind == 2 ? 0 : static_cast<int>(m_v.UV), static_cast<int>(m_v.FOG | tag));
	const __m128i m0_was = _mm_load_si128(&m_v.m[0]);
	const __m128i q_was = _mm_cvtsi32_si128(static_cast<int>(std::bit_cast<u32>(m_q)));
	const __m128i colors = _mm_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
	__m128i all = _mm_set1_epi32(0x7fffffff);

	const auto corner = [&](__m128i rz) __attribute__((always_inline)) {
		return _mm_add_epi32(_mm_sign_epi32(_mm_shuffle_epi8(rz, _mm_setr_epi8(0, 1, -1, -1, 4, 5, -1, -1, 0, 1, -1, -1, 4, 5, -1, -1)), k.corners), off);
	};
	const auto q_of = [](const GIFPackedReg& st) __attribute__((always_inline)) { // GIFPackedRegHandlerSTQ's
		__m128i q = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&st.U64[1]));
		q = _mm_or_si128(q, _mm_and_si128(_mm_cmpeq_epi32(q, _mm_setzero_si128()), _mm_castps_si128(_mm_set1_ps(FLT_MIN))));
		return _mm_castps_si128(_mm_blendv_ps(_mm_castsi128_ps(q), _mm_set1_ps(FLT_MAX), _mm_cmpunord_ps(_mm_castsi128_ps(q), _mm_castsi128_ps(q))));
	};
	const auto uv_of = [](const GIFPackedReg& uv) __attribute__((always_inline)) {
		const __m128i w = _mm_and_si128(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&uv)), _mm_set1_epi32(0x3fff));
		return _mm_shuffle_epi8(w, _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 4, 5, -1, -1, -1, -1));
	};
	// What m_v.m[0] is with the first vertex and with the second one, that brings no color and keeps the first one's with its Q.
	const auto colored = [&](const GIFPackedReg* RESTRICT s, __m128i& m0, __m128i& m1) __attribute__((always_inline)) {
		if constexpr (kind == 2)
			m0 = m1 = m0_was;
		else
		{
			const __m128i rgba = _mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(&s[kind == 1 ? 1 : 0])), colors);
			const __m128i rgbaq = _mm_unpacklo_epi32(rgba, kind == 1 ? q_of(s[0]) : q_was);
			m0 = _mm_unpacklo_epi64(kind == 1 ? _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&s[0])) : m0_was, rgbaq);
			m1 = _mm_unpacklo_epi64(kind == 1 ? _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&s[3])) : m0_was, rgbaq);
		}
	};

	const GIFPackedReg* s = r;
	do
	{
		_mm_prefetch(reinterpret_cast<const char*>(s) + 512, _MM_HINT_T0); // (the core that wrote them has them)
		const __m128i z0 = _mm_load_si128(reinterpret_cast<const __m128i*>(&s[at0])), z1 = _mm_load_si128(reinterpret_cast<const __m128i*>(&s[at1]));
		s += step;
		if (s[-1].U32[3] & 0x8000)
			continue;
		__m128i box = _mm_min_epi32(corner(z0), corner(z1));
		if constexpr (native)
			box = _mm_sub_epi32(_mm_and_si128(_mm_add_epi32(box, _mm_setr_epi32(15, 15, 16, 16)), _mm_set1_epi32(~15)), _mm_setr_epi32(0, 0, 1, 1));
		else
			box = _mm_sub_epi32(box, _mm_and_si128(_mm_cmpeq_epi32(_mm_and_si128(box, _mm_set1_epi32(15)), _mm_setzero_si128()), _mm_setr_epi32(0, 0, -1, -1)));
		const __m128i in = _mm_and_si128(_mm_add_epi32(box, cull), _mm_add_epi32(box, _mm_shuffle_epi32(box, 0x4e)));
		if (!_mm_testc_si128(in, k.sign_bits)) // inside the scissor and not empty
			continue;
		all = _mm_min_epi32(all, box);
		__m128i c0, c1, e0 = _mm_or_si128(rest, _mm_shuffle_epi8(z0, k.xyz)), e1 = _mm_or_si128(rest, _mm_shuffle_epi8(z1, k.xyz));
		colored(s - step, c0, c1);
		if constexpr (kind == 2)
		{
			e0 = _mm_or_si128(e0, uv_of(s[-4]));
			e1 = _mm_or_si128(e1, uv_of(s[-2]));
		}
		_mm_store_si128(p, c0);
		_mm_store_si128(p + 1, e0);
		_mm_store_si128(p + 2, c1);
		_mm_store_si128(p + 3, e1);
		p += 4;
		const u32 two = at * 0x10001u + 0x10000u;
		std::memcpy(idx, &two, 4);
		idx += 2;
		at += 2;
		if (at >= MaxVerticesForPrim(GS_SPRITE)) [[unlikely]]
			break;
	} while (s < r_end);

	const u32 done = static_cast<u32>((s - r) / step);
	const u32 xe = vb.xy_tail += done * 2;
	for (u32 i = 0; i < std::min(done, 2u); i++)
	{
		_mm_store_si128(&vb.xy[(xe - 1 - i * 2) & 3].m, _mm_sign_epi32(corner(_mm_load_si128(reinterpret_cast<const __m128i*>(s - (i + 1) * step + at1))), signs));
		_mm_store_si128(&vb.xy[(xe - 2 - i * 2) & 3].m, _mm_sign_epi32(corner(_mm_load_si128(reinterpret_cast<const __m128i*>(s - (i + 1) * step + at0))), signs));
	}
	if (idx != idx_first)
	{
		vb.head = vb.tail = vb.next = at;
		if (ib.tail == 0)
			ForjaDrawBegins();
		const GSVector4i rect = GSVector4i(_mm_sign_epi32(all, signs)).sra32<4>() + GSVector4i(0, 0, 1, 1);
		temp_draw_rect = (ib.tail == 0 ? rect : temp_draw_rect.runion(rect)).rintersect(m_context->scissor.in);
		ib.tail += static_cast<u32>(idx - idx_first);
	}
	// The registers, as the last one leaves them.
	const GIFPackedReg* const last = s - step;
	__m128i c0, c1;
	colored(last, c0, c1);
	__m128i e1 = _mm_or_si128(_mm_andnot_si128(_mm_setr_epi32(0, 0, 0, static_cast<int>(tag)), rest), _mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(&last[at1])), k.xyz));
	if constexpr (kind == 2)
		e1 = _mm_or_si128(e1, uv_of(last[2]));
	_mm_store_si128(&m_v.m[0], c1);
	_mm_store_si128(&m_v.m[1], e1);
	if constexpr (kind == 1)
		m_q = _mm_cvtss_f32(_mm_castsi128_ps(q_of(last[3])));
	return s;
}

// n turns of one of those lists, the whole packet. false: nothing is done with it, it goes the other way.
__noinline bool GSState::ForjaSprites(const GIFPackedReg* RESTRICT r, u32 n, u32 kind)
{
	if (g_forja_gs_sprites.load(std::memory_order_relaxed) == 0 || m_fpForjaVerticesNow[0] != m_fpForjaVertices[GS_SPRITE][0] || GSConfig.UserHacks_DrawBuffering ||
		GSConfig.UserHacks_Limit24BitDepth != GSLimit24BitDepth::Disabled || (PRIM->AA1 && IsCoverageAlphaSupported()) ||
		(kind == 2 && m_fpGIFPackedRegHandlers[GIF_REG_UV] != &GSState::GIFPackedRegHandlerUV) || (m_forja_auto_flush && !ForjaNoAutoFlush(GS_SPRITE)))
		return false;
	typedef const GIFPackedReg* (GSState::*Fn)(const GIFPackedReg* RESTRICT, const GIFPackedReg*);
	static constexpr Fn fn[2][3] = {{&GSState::ForjaSpriteLoop<false, 1>, &GSState::ForjaSpriteLoop<false, 2>, &GSState::ForjaSpriteLoop<false, 3>},
		{&GSState::ForjaSpriteLoop<true, 1>, &GSState::ForjaSpriteLoop<true, 2>, &GSState::ForjaSpriteLoop<true, 3>}};
	const Fn go = fn[m_nativeres ? 1 : 0][kind - 1];
	const u32 step = s_forja_sprite_regs[kind].n;
	const GIFPackedReg* const r_end = r + n * step;
	while (r < r_end)
	{
		if (!ForjaNothingToCut() || m_vertex->tail != m_vertex->head) // the one that brings the cut, or that completes another: as before
		{
			for (u32 i = 0; i < step; i++, r++)
				(this->*m_fpGIFPackedRegHandlers[(s_forja_sprite_regs[kind].regs >> (i * 8)) & 0xf])(r);
			continue;
		}
		r = (this->*go)(r, r_end);
		if (m_vertex->tail >= MaxVerticesForPrim(GS_SPRITE) && m_index->tail != 0 && m_vertex->next == m_vertex->tail)
			Flush(VERTEXCOUNT);
	}
	return true;
}
