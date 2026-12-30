// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "GS/GS.h"
#include "GS/GSDrawingContext.h"
#include "GS/MultiISA.h"
#include "GSVertex.h"
#include "GS/Renderers/SW/GSVertexSW.h"
#include "GS/Renderers/HW/GSVertexHW.h"
#include "GSFunctionMap.h"

class GSState;
class GSVertexTrace;

MULTI_ISA_DEF(class GSVertexTraceFMM;)
MULTI_ISA_DEF(void GSVertexTracePopulateFunctions(GSVertexTrace& vt);)

class alignas(32) GSVertexTrace final : public GSAlignedClass<32>
{
	MULTI_ISA_FRIEND(GSVertexTraceFMM)

public:
	struct Vertex
	{
		GSVector4i c;
		GSVector4 p, t;
	};
	struct VertexAlpha
	{
		int min, max;

		// Separate inference for depth if using AA1 coverage alpha, since edges don't write depth.
		int depth_min, depth_max;

		bool valid;
	};
	bool m_accurate_stq = false;

protected:
	const GSState* m_state;

	typedef void (*FindMinMaxPtr)(GSVertexTrace& vt, const void* vertex, const u16* index, int count);

	FindMinMaxPtr m_fmm[2][2][2][2][4];

public:
	GS_PRIM_CLASS m_primclass = GS_INVALID_CLASS;

	Vertex m_min = {};
	Vertex m_max = {};
	VertexAlpha m_alpha = {}; // source alpha range after tfx, GSRenderer::GetAlphaMinMax() updates it

	union
	{
		u32 value;
		struct { u32 r:4, g:4, b:4, a:4, x:1, y:1, z:1, f:1, s:1, t:1, q:1, _pad:1; };
		struct { u32 rgba:16, xyzf:4, stq:4; };
	} m_eq = {};

	union
	{
		struct
		{
			u32 s : 1;
			u32 t : 1;
			u32 _pad : 1;
			u32 q : 1;
			u32 _pad2 : 28;
		};
		u32 value;
	} nan = {};

	union
	{
		struct { u32 mmag:1, mmin:1, linear:1, opt_linear:1; };
	} m_filter = {};

	GSVector2 m_lod = {}; // x = min, y = max

public:
	GSVertexTrace(const GSState* state);

	void Update(const void* vertex, const u16* index, int v_count, int i_count, GS_PRIM_CLASS primclass);

	bool IsLinear() const { return m_filter.opt_linear; }
	bool IsRealLinear() const { return m_filter.linear; }

	void CorrectDepthTrace(const void* vertex, int count);

	// 378 in the app, "Traza delante" (GS/ForjaGsDosHilos.cpp): what Update leaves, worked out by the front thread for the back one.
	struct ForjaResult
	{
		Vertex min, max;
		GSVector2 lod;
		u32 eq, nan, filter;
		u32 primclass;
		u32 accurate_stq;
		u32 pad;
	};
	// 579 in the app, "Traza en la tira" (ForjaLotes.inl, GSState::ForjaRunAdd): the least and the most of a draw's vertices, taken strip by strip
	// when they have just been written. Smooth triangles with S, T and Q only.
	struct alignas(16) ForjaRunning
	{
		__m128i half_min, half_max, word_min, word_max; // of XYZ, UV and FOG as they are, by 16 bits (X, Y) and by 32 (Z, FOG)
		__m128i color_min, color_max, nan;
		__m128 st_min, st_max, q_min, q_max; // of two vertices
		u32 indices = 0; // how many of the draw's they are: if it has more, they aren't all here
		u32 vertices = 0;
		bool Whole(u32 n) const { return indices == n && n != 0 && _mm_testz_si128(nan, nan); }
	};
	const ForjaRunning* m_forja_running = nullptr; // the next Update takes these instead of looking at the vertices
	void ForjaRunDone(const ForjaRunning& a, bool color);
	bool m_forja_flat = false; // 573: CorrectDepthTrace went through every vertex of the buffer, used or not
	u32 m_forja_once_draws = 0, m_forja_once_saved = 0; // not yet in g_forja_gs_vt_once_draws and _saved
	u32 m_forja_used_given = 0; // 574 in the app: m_forja_used_buffer has the next Update's list already, this many
	bool ForjaWantsUsed() const;
	u16* m_forja_used_buffer = nullptr; // Update's list of used vertices, when two threads trace (null: the shared one)
	void ForjaGive(ForjaResult& r) const;
	void ForjaTake(const ForjaResult& r, bool tme);
	bool ForjaSame(const ForjaResult& r, bool tme) const;
};
