// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 574 in the app, "Vértices por lotes": the PACKED packets of vertices, a whole packet at a time. The end of GSState.cpp includes this.
// Each register of each vertex was a call through a table, to functions that the linker leaves anywhere: when three of them fell on the same
// lines of the PS4's instruction cache (32 KB, two ways) they threw each other out for every vertex, and the same game went from 20 to 16
// frames a second from one build to the next (Battlefield 2). Here a strip or a list is one loop, with everything in registers. What comes out
// is the same to the byte. /data/ForjaSX2/vm-gs-lotes-no: as before.

// If the list of registers is a vertex per turn (ST/UV, RGBA, FOG and NOP, each once at most, and XYZ2 or XYZF2 at the end), where each one is.
// Q comes from this same turn's ST: ST has to go before RGBA (or not be there).
bool GSState::ForjaFormatOf(u64 regs, u32 nreg, ForjaFormat& f)
{
	f = {};
	f.regs = regs;
	f.of = static_cast<u8>(nreg);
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
	return !IsAutoFlushDraw(prim, tex_layer);
}

// VertexKick, a draw's first triangle: the registers it begins with.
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
	}
	std::memcpy(&m_v, p - VS, VS);
	m_v.FOG &= ~tag;
	if constexpr (!has_uv)
		m_q = m_v.RGBAQ.Q;
	return r;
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
			if (GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) == GSUtil::GetPrimClass(m_env.PRIM.PRIM) && !(m_dirty_gs_regs & (1 << DIRTY_REG_XYOFFSET)))
			{
				// The first vertices that don't draw cut nothing: they go with what there was.
				const GIFPackedReg* p = r;
				while (p < r_end && (p[step - 1].U32[3] & 0x8000))
					p += step;
				if (p != r)
				{
					r = (this->*go)(r, p);
					if (r == r_end)
						break;
				}
			}
			// The cut, with this vertex half there (its XYZ is missing), as when the registers come one by one.
			if (f.has_st)
				GIFPackedRegHandlerSTQ(r + f.st);
			else
				GIFPackedRegHandlerUV(r + f.uv);
			GIFPackedRegHandlerRGBA(r + f.rgba);
			if (f.has_fog)
				GIFPackedRegHandlerFOG(r + f.fog);
			CheckFlushes();
		}
		r = (this->*go)(r, r_end);
		if (m_vertex->tail >= MaxVerticesForPrim(prim) && m_index->tail != 0 && m_vertex->next == m_vertex->tail)
			Flush(VERTEXCOUNT);
	}
	return true;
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
