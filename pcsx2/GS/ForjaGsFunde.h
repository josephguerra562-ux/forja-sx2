// Forja SX2 (579 in the app), "Material y luz en un dibujo" ([Forja] GSFunde).
// Many PS2 games light a mesh by drawing it twice: the material (slot A) and, over the very same triangles, a second pass (slot B) that
// multiplies what is there by a light map, blends a detail or adds a shine. Battlefield 2 sends every object in dozens of pieces, A1 B1 A2 B2 ...
// One draw can do both: the pixel shader works out the two colours and what the two blends leave, and the target is read once.
//
// This file only says, by the registers, whether two passes can be one (Rules) and, by the ranges of their alphas, whether nothing would have
// been clamped between them (Ranges). The front thread asks the first to know what to join, the back asks both to know how to draw it.
#pragma once

#include "GS/GSDrawingContext.h"
#include "GS/GSRegs.h"

#include <algorithm>
#include <cmath>

namespace ForjaFunde
{
	// The run as it is sent (GSHWDrawConfig::Funde).
	struct Piece
	{
		u32 index; // the first pass's first index
		u32 nindex;
		u32 a, b; // each pass's first vertex
		u32 nvertex;
		u16 seg_a, seg_b; // 588 in the app: the run's segment (ForjaAbSeg) that has the least and the most Q of each pass's vertices, or kNoSegment
	};
	constexpr u16 kNoSegment = 0xffff;
	// A piece's first mipmap level in each pass (the first's in the low half), where a vertex has its UV, which no run looks at: it goes by ST.
	using Levels = u32;
	constexpr u32 kNoSecond = ~0u; // Piece::b of a first pass that has no second one: its half of the vertices goes in zeros, with a Q of 0
	struct Part
	{
		u32 kind; // GSHWDrawConfig::Funde::Kind
		u32 first, count; // of the pieces' indices, put together
	};

	// A blend as Cs * ks + Cd * kd, with ks = ks_c * C + ks_1 and kd = kd_c * C + kd_1; C is the source's alpha or FIX, 1.0 = 128.
	struct Blend
	{
		s8 ks_c, ks_1, kd_c, kd_1;
		bool fix;
		u8 fix_value;
		bool ReadsTarget() const { return kd_c != 0 || kd_1 != 0; }
	};

	// False when it reads the target's alpha (C = Ad).
	inline bool Classify(const GIFRegPRIM& prim, const GSDrawingContext& c, Blend& out)
	{
		if (!prim.ABE)
		{
			out = {0, 1, 0, 0, false, 0};
			return true;
		}
		const GIFRegALPHA& f = c.ALPHA;
		out.ks_c = static_cast<s8>((f.A == 0) - (f.B == 0));
		out.kd_c = static_cast<s8>((f.A == 1) - (f.B == 1));
		out.ks_1 = static_cast<s8>(f.D == 0);
		out.kd_1 = static_cast<s8>(f.D == 1);
		out.fix = f.C == 2;
		out.fix_value = static_cast<u8>(f.FIX);
		return f.C != 1 || (out.ks_c == 0 && out.kd_c == 0);
	}

	// By the registers alone. A leaves its Z where it draws and nothing in its test depends on its colour, so B, the same triangles, passes exactly
	// where A did; what B's alpha test leaves out is up to the shader, pixel by pixel. (That the triangles are the same is for who joins them, and
	// that an alpha test of A lets everything through, by its range, for the renderer: ForjaFundeMake.)
	// 589 in the app: and with the same depth test in both. After an A that always draws, a B that asks passes by the Z that A's last triangle left and
	// writes its own as it goes, which neither one draw nor the piece's two passes do.
	inline bool Rules(const GIFRegPRIM& pa, const GSDrawingContext& a, const GIFRegPRIM& pb, const GSDrawingContext& b)
	{
		Blend x;
		return pa.TME && pb.TME && !pa.AA1 && !pb.AA1 && pa.FST == pb.FST && (!a.TEST.ATE || a.TEST.ATST != ATST_NEVER) && !a.TEST.DATE &&
			   !b.TEST.DATE && a.TEST.ZTE && b.TEST.ZTE && (a.TEST.ZTST == ZTST_GEQUAL || a.TEST.ZTST == ZTST_ALWAYS) &&
			   b.TEST.ZTST == a.TEST.ZTST && !a.ZBUF.ZMSK &&
			   a.ZBUF.ZBP == b.ZBUF.ZBP && a.ZBUF.PSM == b.ZBUF.PSM && a.FRAME.U64 == b.FRAME.U64 && a.SCISSOR.U64 == b.SCISSOR.U64 &&
			   a.XYOFFSET.U64 == b.XYOFFSET.U64 && a.FBA.U64 == b.FBA.U64 && Classify(pa, a, x) && Classify(pb, b, x);
	}

	// Whether A then B is the sum of both with nothing clamped on the way: every factor in 0..1 where the hardware blends, and what A leaves never
	// over the top. alpha: the least and the most of each slot's source alpha, 128 = 1.0.
	inline bool Ranges(const Blend& a, int a_min, int a_max, const Blend& b, int b_min, int b_max)
	{
		const auto ends = [](int c, int k1, int lo, int hi, int& least, int& most) {
			const int p = c * lo + k1 * 128, q = c * hi + k1 * 128;
			least = std::min(p, q);
			most = std::max(p, q);
		};
		if (a.fix)
			a_min = a_max = a.fix_value;
		if (b.fix)
			b_min = b_max = b.fix_value;
		int as0, as1, ad0, ad1, bs0, bs1, bd0, bd1;
		ends(a.ks_c, a.ks_1, a_min, a_max, as0, as1);
		ends(a.kd_c, a.kd_1, a_min, a_max, ad0, ad1);
		ends(b.ks_c, b.ks_1, b_min, b_max, bs0, bs1);
		ends(b.kd_c, b.kd_1, b_min, b_max, bd0, bd1);
		if (as0 < 0 || ad0 < 0 || bs0 < 0 || bd0 < 0)
			return false;
		if (!b.ReadsTarget()) // B covers A
			return true;
		// The most A leaves: its two factors at the same alpha (they go against each other in the usual blend).
		const int s0 = (a.ks_c + a.kd_c) * a_min + (a.ks_1 + a.kd_1) * 128, s1 = (a.ks_c + a.kd_c) * a_max + (a.ks_1 + a.kd_1) * 128;
		return std::max(s0, s1) <= 128 && ad1 * bd1 <= 128 * 128;
	}

	// The first mipmap level a draw takes with the nearest one: Draw's sum (GSRendererHW.cpp), by its LODs (GSVertexTrace's, before any clamp).
	inline u32 FirstLevel(float lod_min, float lod_max, u32 last)
	{
		if (!(lod_max > 0.0f))
			return 0;
		if (static_cast<int>(lod_min) >= static_cast<int>(last))
			return last;
		const double up = static_cast<double>(lod_min) + (std::ceil(lod_min) < lod_max ? 0.0625 + 0.01 : 0.0625) + 0.5; // (rounds up: never under 0)
		return up < 1.0 ? 0u : std::min(static_cast<u32>(up), last);
	}

	// Whether the hardware can blend the pass by itself with its two outputs: the source's factor not negative (what goes over the top is clamped by
	// both), the target's in 0..1.
	inline bool Alone(const Blend& x, int lo, int hi)
	{
		if (x.fix)
			lo = hi = x.fix_value;
		const int s0 = x.ks_c * lo + x.ks_1 * 128, s1 = x.ks_c * hi + x.ks_1 * 128, d0 = x.kd_c * lo + x.kd_1 * 128, d1 = x.kd_c * hi + x.kd_1 * 128;
		return std::min(s0, s1) >= 0 && std::min(d0, d1) >= 0 && std::max(d0, d1) <= 128;
	}

	// Its own colour and nothing of the target, by its alpha's range (the usual blend with an alpha of 128).
	inline bool Covers(const Blend& x, int lo, int hi)
	{
		if (x.fix)
			lo = hi = x.fix_value;
		return x.kd_c * lo + x.kd_1 * 128 == 0 && x.kd_c * hi + x.kd_1 * 128 == 0 && x.ks_c * lo + x.ks_1 * 128 == 128 && x.ks_c * hi + x.ks_1 * 128 == 128;
	}
} // namespace ForjaFunde
