// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

// 235 in the app, "VU1 a mano" ([Forja] VU1AMano). Shadow of the Colossus's hottest VU1 program (MSCAL 0x05b0: the triangle-strip
// transform, ~61 % of the VU1's program time in the heavy zone, ~115,000 runs a second, ~417 cycles each) written by hand. microVU
// emits ~363 x86 instructions for each vertex of its 18-instruction loop (flag instances, register shuffles, clamps of the same
// matrix columns every vertex); the same arithmetic in SSE is ~4 times shorter.
//
// 236: the loop's clipping checks are done here too (0x12e8-0x13b8: a vertex whose triangle has a clip bit gets the ADC bit in its
// FTOI4 .w and its flag stored in the vertex two back's position .w; a triangle wholly outside one plane is culled there). Only a
// batch with a triangle for the clip routine (0x1410, vi8 > 0), overlapping input and output buffers, clip flag instances that
// differ, or a count of 0 or too large goes to microVU, before anything is written. The 235 alone did not win (A/B 2026-12-04:
// microVU's loop is as fast; the 235 took only the small batches and checked 568 bytes of code every run): the 236 checks the code
// only after the game uploads microcode, and takes the batches with clip bits, which are the big ones. The arithmetic is microVU's,
// operation by operation: the same SSE instructions in the same order under the VU1's MXCSR, the same operand clamps (the columns
// of both matrices, the projected position, the texture coordinates, the quotient), MAX/MINI as sign-magnitude integers, FTOI4's
// fix for large values, CLIP's integer compares with denormals as zero, DIV by zero as +/-FLT_MAX. Loads and stores go in the
// program's order. The status and MAC flags the run leaves are not read by any of the game's VU1 programs before their own FMACs
// write them (checked on two dumps), so they're kept close but don't count as a mismatch; the clip flag, Q, TPC, the registers and
// all of VU1 memory do.
//
// The program, from a dump (herramientas/de-las-sesiones/2026-12-04/vu1_a_mano): MSCAL 0x05b0 BAL vi14 -> 0x1140; a header qword at
// TOP (count in .x, output address in .w) copied to the output; per vertex (position, ST as 12-bit fixed point, RGBA as integers)
// x' = M1 * pos (vf1..vf4), clip = M2 * pos (vf5..vf8), Q = 1 / x'.w, out = (ST * Q, RGBA, FTOI4(x'.xyz * Q, fog)), fog =
// clamp(vf17.w + vf17.x * Q, 0, 255), the converted ST and RGBA written back over the input; the loop goes once more than the
// count (the last vertex's math is done and not output); then ISW/ILW of vi6, vi8, vi14 at 1017, XGKICK vi6, JR vi14 -> 0x05c0,
// B -> 0x0598, E-bit at 0x05a0.
//
// 237: two fixes from the 236's test (2026-12-04): a pass through the clipping checks without the culling tests takes 28 cycles, not
// 26 (the packed vertex's .w, written in the branch's delay slot, is stored four cycles later); the status flag's I/D bits are the
// last DIV's and its sticky IS/DS bits take every DIV's (microVU_Flags.inl mVUdivSet), not the incoming ones.
// 238: "VU1 en paralelo" (the 237: the loop on a helper core, retired in order by the VU thread) is gone: on the PS4 it lost
// (2026-12-04: the VU1 13.45 ms a refresh against the 236's 12.20; the waits for the helper and its wake-ups cost more than the
// loop it took, and it froze the game 23 s while loading). The two fixes stay, and so does the run split in its parts (Prep, Main,
// Apply, Mark), as the bench checks them.
//
// 266: "Recorte a mano" ([Forja] VU1AManoRecorte: 0 off, 1 on, 2 A/B through "Copia A/B", B with it). The runs with a triangle for
// the clip routine went to microVU whole: ~9.5 % of the runs, but ~20 % of the VU thread in the heavy zone (264's samples: ~21,000
// tics each against ~1,100 by hand). In the dumps that "routine" is mostly a second pass: the loop marks the output vertex (0x8000 in
// its .w) and counts it; with any marked, 0x1410 loads the guard-band matrix (1004-1007), goes over the n output
// vertices and, for each marked one, 0x16e8 checks 1011.z and the input position's .w (the "behind -z" flag the loop left)
// and the winding of the screen triangle (ITOF12 of the three XYZF, a 2D cross product, its sign against the strip's parity); the
// ones that pass go on (JR vi15), the others go to the real clipper at 0x14f0 (JR vi14), which no dump has ever translated. Then
// 1000-1003 back in vf5-vf8, and the usual end at 0x13d8. Here: Prep works out every marked triangle's checks before anything is
// written (the same arithmetic as Main), and a run with one for the real clipper still goes to microVU whole; the others are done
// here, the second pass's registers read from what Main wrote. The code at 0x1410-0x14f0 and 0x16e8-0x1818 is checked by its
// FNV-1a hash (not the game's bytes: those stay on the PC). Its own comparisons: armed after 64 clean ones, and a mismatch on a run
// with marks turns off only this part. Needs proper testing (the cycles of the second pass are counted, not yet learned).
//
// 331: "Recortador a mano" ([Forja] VU1RecorteMano: 0 off, 1 only compared, 2 used, 3 A/B through "Copia A/B", B with it). The 328
// measured what the 266 sends to microVU: ~12,000 runs a second (8 % of the program's) at 25,500 tics each, 19 % of the VU thread;
// none of 54,574 went on: the real clipper (0x14f0, then 0x2688) runs for ~2.5 triangles of each. Here it is by hand. It copies the
// triangle to a scratch at 0x360 (its ST moved by whole units, 1011.w says which), clips it against five planes in turn (-z, -y, +y, -x,
// +x, Sutherland-Hodgman between two buffers, 0x360 and 0x380) with the guard-band matrix, and for what is left XGKICKs an empty tag at
// 0x3a0, transforms the polygon to 0x3a1 and XGKICKs it. microVU works each edge's two clip transforms again at each plane; by hand a
// vertex's transform and clip bits are worked out once (the program copies the vertex whole, so it's the same number), a plane with no
// vertex outside only passes the list on, the two buffers are written once, before the first XGKICK, with what each qword had last, and
// nothing is clamped (RealClipFast says why). A triangle with a NaN or an infinity, or a polygon too big for its buffer (over 9
// vertices: only with a w below 0), goes edge by edge as in the program (RealClipLiteral). Memory
// and the XGKICKs keep the program's order; every register, the clip flag, Q, I, the ACC and the cycles are worked out too. The
// comparisons also check every XGKICK of the run (address and contents, in order: g_forja_vu1_kick_hook in mVU_XGKICK_). Its own
// arming (256 runs with the real clipper compared without a difference, cycles included) and its own off switch (the first difference).
// With it the 324's probe and its "Huellas solo si se tocaron" are gone (every upload touched the pages); after an upload the code is
// compared with a copy of the bytes that last passed the hashes (kept in memory only), and hashed only if that differs.
// And the DIVs of vf0.w: microVU doesn't clamp a quotient whose numerator is vf0 (microRegAlloc::checkVFClamp); neither do these now
// (it only shows with a NaN w).

#include "Common.h"
#include "VU.h"
#include "VUmicro.h"
#include "ForjaVU1Mano.h"
#include "ForjaVU1Mano05b0.h"

#include <immintrin.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iterator>

#pragma clang fp contract(off)

extern std::atomic<int> g_forja_vu1_ligero; // Gif_Unit.cpp (379 in the app)
std::atomic<int> g_forja_vu1_mano{0};
std::atomic<int> g_forja_vu1_mano_recorte{0}; // 266 in the app, "Recorte a mano" (set by ps4/vm/main.cpp)
std::atomic<int> g_forja_vu1_recorte_real{0}; // 331 in the app, "Recortador a mano" (set by ps4/vm/main.cpp)
void (*g_forja_vu1_kick_hook)(u32 addr) = nullptr; // 331: every XGKICK of microVU's run inside a comparison (mVU_XGKICK_)
extern std::atomic<int> g_forja_copia_ab; // pcsx2/MTVU.cpp (258 in the app, "Copia A/B"): 1 on side B

// pcsx2/x86/microVU.cpp (the end of a run microVU would have done; what the XGKICK and DIV left there).
extern void ForjaVU1ManoEnd(u32 kick_vi, u32 div_flag);
extern u32 ForjaVU1ManoKickVI();
extern u32 ForjaVU1ManoDivFlag();
extern void mVU_XGKICK_(u32 addr); // pcsx2/x86/microVU_Lower.inl
extern std::atomic<u32> g_forja_vu1_micro_gen; // pcsx2/x86/microVU.cpp: bumped when VU1 microcode is cleared or reset

namespace
{
	enum Reason
	{
		kCount, // count 0 or over 339
		kSpan, // the output overlaps the input
		kClipState, // the clip flag instances differ
		kClip, // a triangle for the clip routine at 0x1410 (vi8 > 0)
		kConfig, // extra VU clamping, the I-bit or XGKICK gamefix
		kClipReal, // 266: a marked triangle the second pass would send to the real clipper (0x14f0)
		kClipCode, // 266: the code at 0x1410 or 0x16e8 isn't the one known, or the run reaches 1000-1017
		kReasons
	};
	static const char* const s_reason_names[kReasons] = {"conteo", "solapado", "instancias de recorte", "rutina de recorte", "ajustes",
		"recorte de verdad", "código o memoria del recorte"};

	enum Field
	{
		fMem,
		fVF,
		fVI,
		fACC,
		fQ,
		fI,
		fClip,
		fTPC,
		fKick,
		fFields
	};
	static const char* const s_field_names[fFields] = {"memoria", "VF", "VI", "ACC", "Q", "I", "recorte", "TPC", "XGKICK"};

	struct Result
	{
		u32 n;
		u32 kick_vi;
		u32 div_flag;
		int reason;
		u32 checks; // loop passes on the clipping checks (0x12e8)
		u32 culled; // of those, triangles culled by FCOR
		u32 cyc_extra; // cycles over A + B * count
		bool plain; // no clipping checks: the run A and B are learned from
		u32 marks; // 266: triangles marked for the clip routine (vi8), done here
		bool clip_bad; // 266: the second pass didn't come out as Prep said (never expected)
		// 331, "Recortador a mano"
		bool real; // the second pass went with the real clipper by hand (a run with marks)
		u32 real_tris, real_by[3]; // the triangles clipped, and why: 1011.z, behind -z, the winding
		u32 real_out, real_literal; // of those, the ones with something left (two XGKICKs each); the ones done edge by edge
	};

	constexpr u32 kDivD = 0x2080000; // microVU_Misc.h divD
	constexpr u32 kDivI = 0x1040000; // divI

	alignas(16) const u32 k_maxvals[4] = {0x7f7fffff, 0x7f7fffff, 0x7f7fffff, 0x7f7fffff};
	alignas(16) const u32 k_minvals[4] = {0xff7fffff, 0xff7fffff, 0xff7fffff, 0xff7fffff};

	inline __attribute__((always_inline)) __m128 Bcast(__m128 v, int lane)
	{
		switch (lane)
		{
			case 0: return _mm_shuffle_ps(v, v, 0x00);
			case 1: return _mm_shuffle_ps(v, v, 0x55);
			case 2: return _mm_shuffle_ps(v, v, 0xaa);
			default: return _mm_shuffle_ps(v, v, 0xff);
		}
	}

	// mVUclamp1: MINPS with FLT_MAX, then MAXPS with -FLT_MAX (a NaN becomes +FLT_MAX).
	template <bool CLAMP>
	inline __attribute__((always_inline)) __m128 Clamp(__m128 v)
	{
		if (CLAMP)
			return _mm_max_ps(_mm_min_ps(v, _mm_load_ps(reinterpret_cast<const float*>(k_maxvals))),
				_mm_load_ps(reinterpret_cast<const float*>(k_minvals)));
		return v;
	}

	// 331: a + b with the operands as microVU has them: with a NaN in both the first one's bits stay, and the compiler turns the intrinsic's
	// operands around as it likes (FTOI4 and CLIP then look at the NaN's sign: ~1 in 100,000 of the bench's runs with NaNs came out different).
	inline __attribute__((always_inline)) __m128 AddPs(__m128 a, __m128 b)
	{
		__m128 r;
		__asm__("vaddps %2, %1, %0" : "=x"(r) : "x"(a), "x"(b));
		return r;
	}

	// The point by the matrix, a column at a time through the accumulator (the columns already clamped).
	inline __attribute__((always_inline)) __m128 Xform(__m128 c0, __m128 c1, __m128 c2, __m128 c3, __m128 w1, __m128 pos, __m128* acc_out)
	{
		__m128 acc = _mm_mul_ps(c0, Bcast(pos, 0));
		acc = AddPs(acc, _mm_mul_ps(c1, Bcast(pos, 1)));
		acc = AddPs(acc, _mm_mul_ps(c2, Bcast(pos, 2)));
		if (acc_out)
			*acc_out = acc;
		return AddPs(_mm_mul_ps(c3, w1), acc);
	}

	// CLIPw.xyz v, v.w (microVU_Upper.inl mVU_CLIP): +x -x +y -y +z -z in bits 0-5.
	inline __attribute__((always_inline)) u32 ClipBits(__m128 v)
	{
		const __m128i fs = _mm_castps_si128(v);
		__m128i t1 = _mm_and_si128(fs, _mm_set1_epi32(0x7f800000));
		t1 = _mm_andnot_si128(_mm_cmpeq_epi32(t1, _mm_setzero_si128()), fs); // denormals (and zeros) as +0
		const __m128i ft = _mm_and_si128(_mm_shuffle_epi32(fs, 0xff), _mm_set1_epi32(0x7fffffff));
		const __m128i neg = _mm_xor_si128(t1, _mm_set1_epi32(static_cast<int>(0x80000000u)));
		const __m128 p = _mm_castsi128_ps(_mm_cmpgt_epi32(t1, ft)), m = _mm_castsi128_ps(_mm_cmpgt_epi32(neg, ft));
		// 331: the two masks interleaved first (the bits were put in place one by one)
		return static_cast<u32>(_mm_movemask_ps(_mm_unpacklo_ps(p, m))) | ((static_cast<u32>(_mm_movemask_ps(_mm_unpackhi_ps(p, m))) & 3) << 4);
	}

	template <int LANE>
	inline __attribute__((always_inline)) u32 LaneU(__m128 v)
	{
		return static_cast<u32>(_mm_extract_epi32(_mm_castps_si128(v), LANE));
	}
	inline __attribute__((always_inline)) __m128 SetW(__m128 v, u32 w)
	{
		return _mm_castsi128_ps(_mm_insert_epi32(_mm_castps_si128(v), static_cast<int>(w), 3));
	}

	// ITOF12 (cvtdq2ps, then times 1/4096), ITOF0, FTOI4 (times 16, cvttps2dq, the lanes over 0x4effffff turned to 0x7fffffff).
	inline __attribute__((always_inline)) __m128 Itof12(__m128 v)
	{
		return _mm_mul_ps(_mm_cvtepi32_ps(_mm_castps_si128(v)), _mm_set1_ps(0.000244140625f));
	}
	inline __attribute__((always_inline)) __m128 Itof0(__m128 v) { return _mm_cvtepi32_ps(_mm_castps_si128(v)); }
	inline __attribute__((always_inline)) __m128 Ftoi4(__m128 v)
	{
		const __m128 m = _mm_mul_ps(v, _mm_set1_ps(16.0f));
		const __m128i gt = _mm_cmpgt_epi32(_mm_castps_si128(m), _mm_set1_epi32(0x4effffff));
		return _mm_castsi128_ps(_mm_xor_si128(_mm_cvttps_epi32(m), gt));
	}

	// DIV Q, vf0.w, ft (microVU_Lower.inl mVU_DIV).
	template <bool CLAMP>
	inline __attribute__((always_inline)) u32 Div(u32 fs, u32 ft, u32* div_flag)
	{
		const __m128 vfs = _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(fs)));
		const __m128 vft = _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(ft)));
		if (_mm_movemask_ps(_mm_cmpeq_ss(vft, _mm_setzero_ps())) & 1)
		{
			*div_flag = (_mm_movemask_ps(_mm_cmpeq_ss(vfs, _mm_setzero_ps())) & 1) ? kDivI : kDivD;
			return ((fs ^ ft) & 0x80000000u) | 0x7f7fffffu;
		}
		*div_flag = 0;
		__m128 q = _mm_div_ss(vfs, vft);
		if (CLAMP)
			q = _mm_max_ss(_mm_min_ss(q, _mm_load_ss(reinterpret_cast<const float*>(k_maxvals))),
				_mm_load_ss(reinterpret_cast<const float*>(k_minvals)));
		return static_cast<u32>(_mm_cvtsi128_si32(_mm_castps_si128(q)));
	}

	// 331: DIV Q, vf0.w, v.w, the quotient in the four lanes: microVU never clamps this one (checkVFClamp is false for a register loaded
	// from vf0). one: vf0.w in the four lanes.
	inline __attribute__((always_inline)) __m128 DivW(__m128 one, __m128 v, u32* div_flag)
	{
		const __m128 w = _mm_shuffle_ps(v, v, 0xff);
		if (_mm_movemask_ps(_mm_cmpeq_ss(w, _mm_setzero_ps())) & 1) [[unlikely]]
		{
			*div_flag = (_mm_movemask_ps(_mm_cmpeq_ss(one, _mm_setzero_ps())) & 1) ? kDivI : kDivD;
			const __m128 sign = _mm_and_ps(_mm_xor_ps(one, w), _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(0x80000000u))));
			return Bcast(_mm_or_ps(sign, _mm_load_ps(reinterpret_cast<const float*>(k_maxvals))), 0);
		}
		*div_flag = 0;
		return Bcast(_mm_div_ss(one, w), 0);
	}

	// 331: a * b + c for the fog's MADDq.w with each instruction's operands in microVU's order: with two NaNs the first one's bits stay, and
	// the compiler turns the intrinsics' operands around as it likes (MINI and MAX then look at the NaN's sign).
	inline __attribute__((always_inline)) __m128 FogW(__m128 a, __m128 b, __m128 c)
	{
		__m128 r;
		__asm__("vmulss %2, %1, %0\n\tvaddss %3, %0, %0" : "=&x"(r) : "x"(a), "x"(b), "x"(c));
		return r;
	}
	// MINIi.w with I = 255, then MAXx.w with vf0.x (0): microVU compares the numbers as sign and magnitude, which against one that isn't
	// negative is the order of the signed integers (it was done with VuMin and VuMax, outside the vectors).
	inline __attribute__((always_inline)) __m128 FogRange(__m128 w, __m128 vf0)
	{
		return _mm_castsi128_ps(_mm_max_epi32(_mm_min_epi32(_mm_castps_si128(w), _mm_set1_epi32(0x437f0000)), _mm_castps_si128(vf0)));
	}
	inline __attribute__((always_inline)) __m128 InsertW(__m128 v, __m128 w) { return _mm_insert_ps(v, w, 0x30); } // w's lane 0 to v's .w

	// Two spans of qwords on VU1 memory's ring of 1024 overlap.
	inline __attribute__((always_inline)) bool Overlap(u32 a, u32 la, u32 b, u32 lb)
	{
		return ((b - a) & 1023) < la || ((a - b) & 1023) < lb;
	}

	// The cycles a run takes in microVU: A + B * count (+ the clipping checks' cycles), learned from the comparisons of runs without
	// checks (the defaults: what the 235 learned on the PS4, 2026-12-04: 56 and 18).
	u32 s_cyc_a = 56, s_cyc_b = 18;

	// 237: the run in three parts (the VU thread prepares it, the loop can go to the helper core, the VU thread finishes it).
	struct Plan
	{
		__m128 vf28, acc2; // the prescan's last clip transform (vf28) and its ACC (MADDA of the clip matrix)
		u32 n, hist, checks, culled, cyc_extra;
		u32 marks; // 266: passes that mark their vertex for the clip routine (path 7), vi8 at the end
		u16 top, vi6;
		bool plain;
		bool real; // 331: the marked triangles' checks and clipping are left to ClipReal
		u8 path[340];
		u16 mark_at[340]; // 331, with real: the marked passes, in order
	};

	inline u64 Fnv1a(const u8* p, u32 n)
	{
		u64 h = 0xcbf29ce484222325ull;
		for (u32 i = 0; i < n; i++)
			h = (h ^ p[i]) * 0x100000001b3ull;
		return h;
	}
	struct In // the registers the loop reads (none of them written by the run, but vf29.w)
	{
		__m128 vf0, vf1, vf2, vf3, vf4, vf17, vf29;
	};
	struct Out // what the loop leaves in the registers
	{
		__m128 vf18, vf20, vf21, vf23, vf24, vf25, vf26, vf27, vf29, accw;
		u32 q, div_last, div_or, mac;
		u16 vi1, vi3, vi4, vi5, vi9, vi10;
	};

	// The header (count, output), the checks that send a run to microVU, and the clip transform of every vertex. Under the VU1's MXCSR.
	// 266: clip_ok, "Recorte a mano" for this run: a pass that marks its vertex for the clip routine doesn't send it to microVU.
	// 331: real_ok, "Recortador a mano" for this run: nor does a triangle for the real clipper (unless the run reaches its scratch: then
	// it goes as clip_ok says). Each has its own arming, so either can be on without the other.
	template <bool CLAMP>
	bool Prep(const VURegs& vu, u32 top, bool clip_ok, bool real_ok, Plan& pl, Result& r)
	{
		const u8* const mem = vu.Mem;
		const auto qw = [mem](u32 a) -> const u8* { return mem + (a & 0x3ff) * 16; };
		const auto ld = [&qw](u32 a) -> __m128 { return _mm_loadu_ps(reinterpret_cast<const float*>(qw(a))); };

		// The header at TOP: the count (15 bits) in .x and the output's address in .w.
		const u16 vi11 = static_cast<u16>(top);
		u16 h_x, h_w;
		std::memcpy(&h_x, qw(vi11), 2);
		std::memcpy(&h_w, qw(vi11) + 12, 2);
		const u32 n = h_x & 0x7fff;
		const u16 vi6 = h_w;
		r.n = n;
		if (n == 0 || n > 339)
		{
			r.reason = kCount;
			return false;
		}
		// What the run reads: the header and n + 1 vertices of 3 qwords, and one more position; what it writes besides the input:
		// the header and n vertices from vi6 (and 1017, after the last read).
		if (Overlap(vi11, 3 * n + 5, vi6, 3 * n + 1))
		{
			r.reason = kSpan;
			return false;
		}
		const u32 c0 = vu.micro_clipflags[0];
		if (vu.micro_clipflags[1] != c0 || vu.micro_clipflags[2] != c0 || vu.micro_clipflags[3] != c0)
		{
			r.reason = kClipState;
			return false;
		}

		const __m128 vf0 = _mm_loadu_ps(vu.VF[0].F);
		const __m128 w1 = Bcast(vf0, 3);
		const __m128 m5 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[5].F)), m6 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[6].F));
		const __m128 m7 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[7].F)), m8 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[8].F));

		// 266: what the second pass reads besides the run's output: 1011.z (0 to go on), and 1000-1007 and 1017 must stay out of the
		// run's spans. Output vertex j's XYZF .x/.y as ITOF12 turns them back (Main's FTOI4 of vertex j: M1 * position, times 1/w).
		bool clip_mem = false;
		u16 z1011 = 1;
		bool real = false;
		if (clip_ok || real_ok)
		{
			clip_mem = !Overlap(vi11, 3 * n + 5, 1000, 18) && !Overlap(vi6, 3 * n + 1, 1000, 18);
			std::memcpy(&z1011, qw(1011) + 8, 2);
			// 331: the clipper's scratch is 0x360-0x3da at most (19 vertices, the most five planes can leave): a run that reaches it goes as
			// without real_ok.
			real = real_ok && !Overlap(vi11, 3 * n + 5, 0x360, 1018 - 0x360) && !Overlap(vi6, 3 * n + 1, 0x360, 1018 - 0x360);
		}
		pl.real = real;
		const __m128 c1 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[1].F)), c2 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[2].F));
		const __m128 c3 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[3].F)), c4 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[4].F));
		const auto slot_xy = [&](u32 j) -> __m128 {
			const __m128 v23 = Xform(c1, c2, c3, c4, w1, ld(vi11 + 1 + 3 * j), nullptr);
			u32 df = 0;
			return Itof12(Ftoi4(_mm_mul_ps(Clamp<CLAMP>(v23), DivW(w1, v23, &df))));
		};
		u32 marks = 0;

		// The clip transform of every vertex first (positions are only read; the ISW below writes a position's .w, which neither
		// transform reads). Vertex 0's CLIP is the prologue's (0x1240), vertex k's ends loop pass k (0x12d0 / 0x13b0). Pass k's
		// FCAND 0x3ffff (0x1260) and the checks after it read the clip flag after the CLIPs of vertices 0..k-1: the last one 4 cycles
		// before, where microVU makes a CLIP visible (microVU_Flags.inl: xClip = cycles + 4; findFlagInst), and the one at a
		// block's start is the newest anyway. So the flag those checks see is the history of the run's CLIPs over the clip flag it
		// started with. path[k]: 0 the plain pass; 1 the checks without the culling tests (vi10 >= 0: passes 1 and 2); 2 + j culled by
		// FCOR test j; bit 7: FCAND 0x020820 (a vertex behind -z), stored by the ISW.
		static constexpr u32 k_cull[5] = {0x008208, 0x004104, 0x002082, 0x001041, 0x020820}; // FCOR 0xff7df7 ... 0xfdf7df
		u8* const path = pl.path;
		__m128 vf28 = _mm_setzero_ps(), acc2 = _mm_setzero_ps();
		u32 hist = c0 & 0xffffff;
		u32 checks = 0, culled = 0, cyc_extra = 0;
		for (u32 k = 0; k <= n; k++)
		{
			if (k)
			{
				u8 p = 0;
				if (hist & 0x3ffff)
				{
					checks++;
					if (k <= 2)
					{
						p = 1;
						// 237: 28 cycles: the 15 before the branch, 0x12e8-0x1318 with MTIR's 2-cycle wait for FTOI4, 0x13a8-0x13b0
						// with the 2-cycle wait of the store for the packed vertex's .w (the 236 counted 26: +2 on the PS4)
						cyc_extra += 10;
					}
					else
					{
						u32 j = 0;
						while (j < 5 && (hist & k_cull[j]) != k_cull[j])
							j++;
						if (j == 5)
						{
							// The clip routine's count. 266: the loop marks output vertex k - 1 and counts it (two
							// cycles past test 4's delay slot). The second pass will check it: 1011.z and the flag this pass leaves in the input
							// (hist & 0x020820) send it to the real clipper; then the winding of output vertices k - 3, k - 2, k - 1
							// (0x1738-0x17f8: the cross product's sign against the parity of k).
							if (!clip_ok && !real)
							{
								r.reason = kClip;
								return false;
							}
							if (!clip_mem)
							{
								r.reason = kClipCode;
								return false;
							}
							if (real) // 331: ClipReal checks it, with what Main wrote
								pl.mark_at[marks] = static_cast<u16>(k);
							else
							{
								if (z1011 != 0 || (hist & 0x020820))
								{
									r.reason = kClipReal;
									return false;
								}
								const u32 i = k - 1; // k >= 3 here
								const __m128 a = slot_xy(i - 2), b = slot_xy(i - 1), c = slot_xy(i);
								const __m128 d1 = _mm_sub_ps(b, a), d2 = _mm_sub_ps(c, b);
								const __m128 accx = _mm_mul_ss(d1, _mm_shuffle_ps(d2, d2, 0x55));
								const __m128 res = _mm_sub_ss(accx, _mm_mul_ss(d2, _mm_shuffle_ps(d1, d1, 0x55)));
								if (((_mm_movemask_ps(res) & 1) != 0) != (((i + 1) & 1) != 0))
								{
									r.reason = kClipReal;
									return false;
								}
							}
							p = 7;
							marks++;
							cyc_extra += 25;
						}
						else
						{
							p = static_cast<u8>(2 + j);
							culled++;
							cyc_extra += 11 + 3 * j; // 29 + 3j: three instructions a test
						}
					}
					if (hist & 0x020820)
						p |= 0x80;
				}
				path[k] = p;
			}
			vf28 = Xform(m5, m6, m7, m8, w1, ld(vi11 + 1 + 3 * k), &acc2);
			hist = ((hist << 6) | ClipBits(vf28)) & 0xffffff;
		}
		if (path[n]) // the last pass leaves through 0x13a8 -> 0x13b8, not 0x12d8 B -> 0x13b8
			cyc_extra -= 2;
		// 266: the second pass, counted from its code (not learned yet): 0x1410-0x1458 (10), 8 a vertex (0x1460-0x1488, 0x14a0-0x14a8),
		// 34 more a marked one (two BALs with their delay slots, 0x16e8-0x17c0, the branch and JR vi15 with theirs), 0x14b0-0x14d8 (6).
		// 331: with real, ClipReal counts what each marked one costs.
		if (marks)
			cyc_extra += 16 + 8 * n + (real ? 0 : 34 * marks);
		pl.marks = marks;
		r.marks = marks;
		r.checks = checks;
		r.culled = culled;
		r.cyc_extra = cyc_extra;
		r.plain = checks == 0;
		pl.vf28 = vf28;
		pl.acc2 = acc2;
		pl.n = n;
		pl.hist = hist;
		pl.checks = checks;
		pl.culled = culled;
		pl.cyc_extra = cyc_extra;
		pl.top = vi11;
		pl.vi6 = vi6;
		pl.plain = checks == 0;
		return true;
	}

	inline void LoadIn(const VURegs& vu, In& in)
	{
		in.vf0 = _mm_loadu_ps(vu.VF[0].F);
		in.vf1 = _mm_loadu_ps(vu.VF[1].F);
		in.vf2 = _mm_loadu_ps(vu.VF[2].F);
		in.vf3 = _mm_loadu_ps(vu.VF[3].F);
		in.vf4 = _mm_loadu_ps(vu.VF[4].F);
		in.vf17 = _mm_loadu_ps(vu.VF[17].F);
		in.vf29 = _mm_loadu_ps(vu.VF[29].F);
	}

	// The loop: the header copied to the output, each vertex transformed and output, ST and RGBA converted in place, the clipping
	// checks' ISW .w. Only VU1 memory (the run's input and output) and `o`. Under the VU1's MXCSR (on the helper core too).
	template <bool CLAMP>
	void Main(u8* const mem, const In& in, const Plan& pl, Out& o)
	{
		const auto qw = [mem](u32 a) -> u8* { return mem + (a & 0x3ff) * 16; };
		const auto ld = [&qw](u32 a) -> __m128 { return _mm_loadu_ps(reinterpret_cast<const float*>(qw(a))); };
		const auto st = [&qw](u32 a, __m128 v) { _mm_storeu_ps(reinterpret_cast<float*>(qw(a)), v); };
		const u8* const path = pl.path;
		const u32 n = pl.n;
		const u16 vi11 = pl.top, vi6 = pl.vi6;
		u16 vi1 = 0, vi9 = 0x7fff;

		const __m128 vf0 = in.vf0;
		const __m128 w1 = Bcast(vf0, 3);
		const __m128 m1 = Clamp<CLAMP>(in.vf1), m2 = Clamp<CLAMP>(in.vf2);
		const __m128 m3 = Clamp<CLAMP>(in.vf3), m4 = Clamp<CLAMP>(in.vf4);
		const __m128 vf17 = in.vf17;
		const __m128 tail = _mm_shuffle_ps(vf0, vf0, _MM_SHUFFLE(0, 3, 3, 3)); // the .zw that follow the ST in the output: vf0.w and vf0.x

		// the fog's scale
		const __m128 vf29 = SetW(in.vf29, LaneU<0>(vf17));
		const __m128 vf29w = Bcast(vf29, 3);
		// the fog's start, in the accumulator (.w only)
		const __m128 accw = _mm_mul_ss(Bcast(vf17, 3), w1);

		// the header goes to the output
		__m128 vf26 = ld(vi11);
		st(vi6, vf26);
		u16 vi4 = static_cast<u16>(vi11 + 1), vi5 = static_cast<u16>(vi6 + 1);
		u16 vi3 = static_cast<u16>(n), vi10 = 2;

		// The prologue: vertex 0.
		__m128 vf18 = ld(vi4), vf21 = ld(vi4 + 1), vf20 = ld(vi4 + 2);
		__m128 vf23 = Xform(m1, m2, m3, m4, w1, vf18, nullptr);
		__m128 vf25 = Itof12(vf21);
		u32 div_flag = 0;
		__m128 vq = DivW(w1, vf23, &div_flag);
		u32 div_or = div_flag; // 237: every DIV's sticky IS/DS (mVUdivSet ORs divFlag into the status flag)
		st(vi4 + 1, vf25);
		__m128 vf24 = Itof0(vf20);
		vi4 = static_cast<u16>(vi4 + 3);
		vf25 = _mm_blend_ps(vf25, tail, 0xc);
		st(vi4 - 1, vf24);
		vf26 = _mm_blend_ps(_mm_mul_ps(Clamp<CLAMP>(vf23), vq), vf26, 0x8); // MULq.xyz
		__m128 vf25q = _mm_mul_ps(Clamp<CLAMP>(vf25), vq);
		vf25 = _mm_blend_ps(vf25q, vf25, 0x8);
		vf18 = ld(vi4);
		__m128 vf27 = _mm_setzero_ps(); // written by FTOI4 in every pass before it's read (n >= 1)

		for (u32 k = 1; k <= n; k++)
		{
			// the fog of the vertex before, and this one's ST
			__m128 fog = FogW(vf29w, vq, accw);
			vf21 = ld(vi4 + 1);
			// the point through M1; the RGBA of the vertex before, out; this one's in
			st(vi5 + 1, vf20);
			vf23 = Xform(m1, m2, m3, m4, w1, vf18, nullptr);
			vi10 = static_cast<u16>(vi10 - 1);
			vf20 = ld(vi4 + 2);
			// the ST of the vertex before, out (the fog's upper limit: FogRange, below)
			st(vi5, vf25);
			// ST from fixed point; the next vertex in both lists
			vf25 = Itof12(vf21);
			vi5 = static_cast<u16>(vi5 + 3);
			vi4 = static_cast<u16>(vi4 + 3);
			// RGBA to float; the perspective divide
			vf24 = Itof0(vf20);
			const __m128 q_next = DivW(w1, vf23, &div_flag);
			div_or |= div_flag;
			// the fog within its range; one vertex less
			fog = FogRange(fog, vf0);
			vf26 = InsertW(vf26, fog);
			vi3 = static_cast<u16>(vi3 - 1);
			// the converted ST and RGBA over the input
			st(vi4 - 2, vf25);
			vf25 = _mm_blend_ps(vf25, tail, 0xc);
			st(vi4 - 1, vf24);
			// the screen position in 12.4 fixed point; the next position
			vf27 = Ftoi4(vf26);
			vf18 = ld(vi4);
			if (const u32 p = path[k])
			{
				// the clipping checks: the "behind -z" flag in the input position's .w, and the output's "don't draw" bit (0x8000);
				// vi1 is what the last culling test left (1 with the one that hit)
				const u32 a = p >> 7;
				std::memcpy(qw(static_cast<u32>(vi4) - 6) + 12, &a, 4);
				vi9 = static_cast<u16>(LaneU<3>(vf27) | 0x8000);
				vf27 = SetW(vf27, static_cast<u32>(static_cast<s32>(static_cast<s16>(vi9))));
				// 266: path 7, through every culling test (vi1 0 after the last), marks the output vertex and counts it (Plan::marks)
				const u32 t = p & 0x7f;
				vi1 = static_cast<u16>(t == 1 ? a : t == 7 ? 0 : 1);
				if (t == 7)
				{
					const u32 mark = 0x8000; // vi2
					std::memcpy(qw(static_cast<u32>(vi5) - 3) + 12, &mark, 4);
				}
			}
			else
				vi1 = 0;
			// the point and the ST by 1 / w; the vertex's position, out
			vq = q_next;
			vf26 = _mm_blend_ps(_mm_mul_ps(Clamp<CLAMP>(vf23), vq), vf26, 0x8);
			vf25q = _mm_mul_ps(Clamp<CLAMP>(vf25), vq);
			vf25 = _mm_blend_ps(vf25q, vf25, 0x8);
			st(vi5 - 1, vf27);
		}

		o.vf18 = vf18;
		o.vf20 = vf20;
		o.vf21 = vf21;
		o.vf23 = vf23;
		o.vf24 = vf24;
		o.vf25 = vf25;
		o.vf26 = vf26;
		o.vf27 = vf27;
		o.vf29 = vf29;
		o.accw = accw;
		o.q = LaneU<0>(vq);
		o.div_last = div_flag;
		o.div_or = div_or;
		o.vi1 = vi1;
		o.vi3 = vi3;
		o.vi4 = vi4;
		o.vi5 = vi5;
		o.vi9 = vi9;
		o.vi10 = vi10;
		// The MAC flag: the last operation's (the ST by Q), its zero test under the VU1's MXCSR (denormals as zero).
		const u32 sign = static_cast<u32>(_mm_movemask_ps(vf25q)) & 7;
		const u32 zero = static_cast<u32>(_mm_movemask_ps(_mm_cmpeq_ps(vf25q, _mm_setzero_ps()))) & 7;
		const auto flip3 = [](u32 b) { return ((b & 1) << 3) | ((b & 2) << 1) | ((b & 4) >> 1); }; // x y z -> bits 3 2 1
		o.mac = (flip3(sign) << 4) | flip3(zero);
	}

	// The end: the output's address, the marks and the return address at 1017 (read back there: the same values).
	// 266: with marks the second pass writes the vertices' count there too.
	inline void Write1017(u8* const mem, u16 vi6, u32 marks, u32 n)
	{
		const u32 w6 = vi6, w8 = marks, w14 = 0x5c0 / 8;
		std::memcpy(mem + 1017 * 16 + 4, &w6, 4);
		std::memcpy(mem + 1017 * 16 + 8, &w8, 4);
		std::memcpy(mem + 1017 * 16 + 12, &w14, 4);
		if (marks)
			std::memcpy(mem + 1017 * 16, &n, 4);
	}

	// 266: what the clip routine's second pass leaves in the registers (the last marked vertex's winding test).
	struct ClipOut
	{
		__m128 vf23, vf26, vf27, vf30, vf31, accx;
		u32 mac;
		u16 vi1, vi10, vi11;
	};

	// 266: the second pass (0x1410-0x14d8 with 0x16e8-0x1818) over what Main wrote: the guard-band matrix from 1004-1007; for each
	// output vertex, its mark; the marked ones checked: the flag of 1011.z and the one the loop left in the input position; the screen
	// positions of the triangle's three vertices from fixed point, its two edges, and their cross product's sign against the strip's
	// parity (the vertex's place in the list).
	// False if a check wouldn't pass after all (Prep said it would: never expected) or the marks aren't Prep's.
	bool Clip(const u8* mem, const Plan& pl, const Out& o, ClipOut& c)
	{
		const auto qw = [mem](u32 a) -> const u8* { return mem + (a & 0x3ff) * 16; };
		const auto ld = [&qw](u32 a) -> __m128 { return _mm_loadu_ps(reinterpret_cast<const float*>(qw(a))); };
		const u32 n = pl.n;
		const u16 vi6 = pl.vi6, top = pl.top;
		c.vf23 = o.vf23;
		c.vf26 = o.vf26;
		c.vf27 = o.vf27;
		c.vf30 = c.vf31 = c.accx = _mm_setzero_ps();
		c.mac = o.mac;
		c.vi1 = 0;
		c.vi10 = o.vi10;
		c.vi11 = top;
		u32 marks = 0;
		for (u32 i = 0; i < n; i++)
		{
			std::memcpy(&c.vi1, qw(static_cast<u32>(vi6) + 1 + 3 * i) + 12, 2);
			if (c.vi1 != 0x8000)
				continue;
			marks++;
			const u32 vi5 = static_cast<u32>(vi6) + 1 + 3 * (i + 1), vi4 = static_cast<u32>(top) + 1 + 3 * (i + 1);
			u16 z1011, behind;
			std::memcpy(&z1011, qw(1011) + 8, 2);
			std::memcpy(&behind, qw(vi4 - 3) + 12, 2);
			if (z1011 != 0 || behind != 0)
				return false;
			const __m128 x30 = Itof12(ld(vi5 - 7)), x23 = Itof12(ld(vi5 - 4)), x31 = Itof12(ld(vi5 - 1));
			const __m128 d1 = _mm_sub_ps(x23, x30), d2 = _mm_sub_ps(x31, x23);
			const __m128 accx = _mm_mul_ss(d1, _mm_shuffle_ps(d2, d2, 0x55));
			const __m128 res = _mm_sub_ss(accx, _mm_mul_ss(d2, _mm_shuffle_ps(d1, d1, 0x55)));
			c.vf30 = x30;
			c.vf31 = x31;
			c.vf23 = _mm_move_ss(x23, res);
			c.vf26 = _mm_blend_ps(c.vf26, d1, 0x3);
			c.vf27 = _mm_blend_ps(c.vf27, d2, 0x3);
			c.accx = accx;
			const u32 sign = static_cast<u32>(_mm_movemask_ps(res)) & 1;
			const u32 zero = static_cast<u32>(_mm_movemask_ps(_mm_cmpeq_ss(res, _mm_setzero_ps()))) & 1;
			c.mac = (sign << 7) | (zero << 3); // .x only: sign bit 7, zero bit 3 (Main's layout)
			c.vi10 = static_cast<u16>(i + 1); // n - vi3, vi3 being n - i - 1 there
			c.vi1 = static_cast<u16>(sign ? 2 : 0);
			c.vi11 = static_cast<u16>((i + 1) & 1);
			if ((c.vi1 == 2) != (c.vi11 == 1)) // JR vi14: the real clipper
				return false;
		}
		return marks == pl.marks;
	}

	// 331, "Recortador a mano": the second pass with the real clipper (0x14f0-0x16e0, 0x2688-0x2db8) done here.

	// The XGKICKs of a run by hand: sent (on VU1), and noted when a comparison asks for them.
	struct KickLog // every XGKICK of a run: address and contents, in order
	{
		u32 n;
		u64 each[24]; // the first ones, to say which differs
		u64 all; // all of them
		u64 ticks; // what noting them took: out of the compared runs' times
	};
	inline u64 Mix(u64 h, u64 v)
	{
		h = (h ^ v) * 0x9e3779b97f4a7c15ull;
		return h ^ (h >> 29);
	}
	// The packet at `addr` as the GIF walks it (its tags' NLOOP and format, up to EOP or a whole turn of the memory).
	void NoteKick(KickLog& log, const u8* mem, u32 addr)
	{
		const u64 t0 = __builtin_ia32_rdtsc();
		u32 a = addr & 0x3ff, total = 0;
		u64 h = Mix(0x2545f4914f6cdd1dull, a);
		for (;;)
		{
			u64 tag[2];
			std::memcpy(tag, mem + a * 16, 16);
			const u32 nloop = static_cast<u32>(tag[0]) & 0x7fff, flg = static_cast<u32>(tag[0] >> 58) & 3;
			const u32 nreg = (tag[0] >> 60) ? static_cast<u32>(tag[0] >> 60) : 16;
			const u32 size = 1 + (flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop);
			for (u32 i = 0; i < size && total < 1024; i++, total++)
			{
				u64 q[2];
				std::memcpy(q, mem + ((a + i) & 0x3ff) * 16, 16);
				h = Mix(Mix(h, q[0]), q[1]);
			}
			a = (a + size) & 0x3ff;
			if (((tag[0] >> 15) & 1) != 0 || total >= 1024)
				break;
		}
		if (log.n < 24)
			log.each[log.n] = h;
		log.all = Mix(log.all, h);
		log.n++;
		log.ticks += __builtin_ia32_rdtsc() - t0;
	}
	struct Kicker
	{
		const u8* mem;
		bool live;
		KickLog* log;
		void operator()(u32 addr) const
		{
			if (log)
				NoteKick(*log, mem, addr);
			if (live)
				mVU_XGKICK_(addr);
		}
	};

	// The registers the second pass leaves.
	struct RealOut
	{
		__m128 vf18, vf20, vf21, vf23, vf24, vf25, vf26, vf27, vf28, vf29, vf30, vf31, acc;
		u32 q, i_reg, hist, mac, div_last, div_or;
		u16 vi1, vi7, vi9, vi10, vi11, vi12, vi13;
	};

	template <bool CLAMP>
	struct RealMats
	{
		__m128 g5, g6, g7, g8; // the guard-band matrix (1004-1007), clamped
		__m128 m1, m2, m3, m4; // vf1-vf4, clamped
		__m128 vf0, one, accw, vf17x; // one: vf0.w; accw: the fog's start in the x lane; vf17x: the fog's scale
		u32 vf0w;
	};

	// The five planes: the first vertex's clip bit and the second's as FCGET gives them (vi10, vi12), the turns MR32 gives the
	// distances (vi8: which lane holds the plane's), vf26.x's sign and the cycles of an edge that crosses (microVU's, checked in the bench).
	struct RealPlane
	{
		u16 first, second;
		u8 lane;
		bool plus;
		u8 cross_cycles;
	};
	constexpr RealPlane k_planes[5] = {
		{0x800, 0x20, 2, false, 85}, // -z
		{0x200, 0x08, 1, false, 81}, // -y
		{0x100, 0x04, 1, true, 81}, // +y
		{0x080, 0x02, 0, false, 75}, // -x
		{0x040, 0x01, 0, true, 75}, // +x
	};
	constexpr u32 kPolyA = 0x360, kPolyB = 0x380, kRealTag = 0x3a0;

	inline __attribute__((always_inline)) __m128 Ftoi0(__m128 v)
	{
		const __m128i gt = _mm_cmpgt_epi32(_mm_castps_si128(v), _mm_set1_epi32(0x4effffff));
		return _mm_castsi128_ps(_mm_xor_si128(_mm_cvttps_epi32(v), gt));
	}
	inline __attribute__((always_inline)) __m128 AbsPs(__m128 v)
	{
		return _mm_and_ps(v, _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff)));
	}
	// The MAC flag of an FMAC with its four lanes (Main's layout: sign in bits 4-7, zero in 0-3, x the highest).
	inline u32 MacOf(__m128 v)
	{
		const auto flip4 = [](u32 b) { return ((b & 1) << 3) | ((b & 2) << 1) | ((b & 4) >> 1) | ((b & 8) >> 3); };
		return (flip4(static_cast<u32>(_mm_movemask_ps(v))) << 4) |
			flip4(static_cast<u32>(_mm_movemask_ps(_mm_cmpeq_ps(v, _mm_setzero_ps()))));
	}

	// An edge that crosses a plane (0x2ac8-0x2c80): the two vertices' distances to it (MULx.w, SUBw, MR32, SUB), the DIV, and the new
	// vertex from the inside one towards the outside one. a and b: the clip transforms of the edge's first and second vertices.
	template <bool CLAMP>
	struct Cross
	{
		__m128 t, dist; // MULw's factor; vf27 as ABS leaves it, not yet turned
		u32 q;
		inline __attribute__((always_inline)) Cross(const RealMats<CLAMP>& m, __m128 a, __m128 b, bool entering, int lane, __m128 sign, u32* div_flag)
		{
			const auto from_plane = [sign](__m128 v) {
				const __m128 w = _mm_mul_ss(Clamp<CLAMP>(Bcast(v, 3)), sign);
				const __m128 ws = _mm_shuffle_ps(w, w, 0);
				return Clamp<CLAMP>(_mm_sub_ps(Clamp<CLAMP>(_mm_blend_ps(v, ws, 0x8)), Clamp<CLAMP>(ws)));
			};
			const __m128 da = from_plane(a), db = from_plane(b); // clamped as the subtraction takes them
			const __m128 d = _mm_sub_ps(db, da);
			alignas(16) u32 num[4], den[4];
			_mm_store_ps(reinterpret_cast<float*>(num), entering ? db : da);
			_mm_store_ps(reinterpret_cast<float*>(den), d);
			q = Div<CLAMP>(num[lane], den[lane], div_flag);
			const __m128 qw = AbsPs(_mm_mul_ss(_mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(m.vf0w))),
				_mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(q)))));
			t = _mm_shuffle_ps(qw, qw, 0);
			dist = AbsPs(d);
		}
		inline __attribute__((always_inline)) __m128 operator()(__m128 in, __m128 out) const
		{
			return _mm_add_ps(in, _mm_mul_ps(Clamp<CLAMP>(_mm_sub_ps(Clamp<CLAMP>(out), Clamp<CLAMP>(in))), Clamp<CLAMP>(t)));
		}
		// vf27: turned as the plane's MR32s left the distances, the ABS of vf0.w * Q in .w
		__m128 Vf27(int lane) const
		{
			const __m128 r = lane == 0 ? dist : lane == 1 ? _mm_shuffle_ps(dist, dist, 0x39) : _mm_shuffle_ps(dist, dist, 0x4e);
			return _mm_blend_ps(r, t, 0x8);
		}
	};

	// 0x28b8-0x29f0: the empty tag's XGKICK, the polygon transformed from 0x380 to 0x3a1, and its own. In the program's order.
	template <bool CLAMP, class MATS>
	void RealEmit(u8* const mem, const MATS& m, u32 n, const Kicker& kick, RealOut& c)
	{
		const auto qw = [mem](u32 a) -> u8* { return mem + (a & 0x3ff) * 16; };
		const auto ld = [&qw](u32 a) -> __m128 { return _mm_loadu_ps(reinterpret_cast<const float*>(qw(a))); };
		const auto st = [&qw](u32 a, __m128 v) { _mm_storeu_ps(reinterpret_cast<float*>(qw(a)), v); };
		const auto xf = [&m](__m128 v, __m128* acc) { return Xform(m.m1, m.m2, m.m3, m.m4, Bcast(v, 3), v, acc); };
		const u32 empty = 0x8000, tag = (n & 0xffff) | 0x8000;
		std::memcpy(qw(kRealTag), &empty, 4);
		kick(kRealTag);
		std::memcpy(qw(kRealTag), &tag, 4);
		u32 vi7 = kPolyB, vi8 = kRealTag + 1;
		__m128 acc;
		__m128 vf18 = xf(ld(vi7), &acc), vf21 = ld(vi7 + 1), vf20 = ld(vi7 + 2);
		vi7 += 3;
		__m128 vf24 = Ftoi0(vf20), vf23 = _mm_setzero_ps(), vf25 = c.vf25;
		u32 div = 0;
		__m128 vq = DivW(m.one, vf18, &div);
		c.div_or |= div;
		for (u32 i = 0; i < n; i++)
		{
			vf23 = InsertW(_mm_mul_ps(Clamp<CLAMP>(vf18), vq), FogRange(FogW(m.vf17x, vq, m.accw), m.vf0));
			const __m128 pos = ld(vi7);
			vf20 = ld(vi7 + 2);
			vf25 = _mm_blend_ps(_mm_mul_ps(Clamp<CLAMP>(vf21), vq), vf25, 0x8);
			vf21 = ld(vi7 + 1);
			vi7 += 3;
			vf18 = xf(pos, &acc);
			vi8 += 3;
			st(vi8 - 2, vf24);
			vq = DivW(m.one, vf18, &div);
			c.div_or |= div;
			st(vi8 - 3, vf25);
			vf23 = Ftoi4(vf23);
			vf24 = Ftoi0(vf20);
			st(vi8 - 1, vf23);
		}
		kick(kRealTag);
		c.vf18 = vf18;
		c.vf20 = vf20;
		c.vf21 = vf21;
		c.vf23 = vf23;
		c.vf24 = vf24;
		c.vf25 = vf25;
		c.vf31 = _mm_blend_ps(c.vf31, m.vf17x, 0x8);
		c.acc = acc;
		c.q = LaneU<0>(vq);
		c.div_last = div;
		c.i_reg = 0x437f0000;
		c.mac = MacOf(vf18);
		c.vi7 = static_cast<u16>(vi7);
		c.vi9 = 0;
		c.vi13 = static_cast<u16>(tag);
	}

	// 0x2688 on, edge by edge and in memory as the program does it: only for a polygon that outgrows its buffer (never seen with sane
	// numbers), and in the bench. c: vf26 is the setup's; the scratch's first three vertices are written. Returns the vertices left.
	template <bool CLAMP>
	u32 RealClipLiteral(u8* const mem, const RealMats<CLAMP>& m, RealOut& c, u32& cyc)
	{
		const auto qw = [mem](u32 a) -> u8* { return mem + (a & 0x3ff) * 16; };
		const auto ld = [&qw](u32 a) -> __m128 { return _mm_loadu_ps(reinterpret_cast<const float*>(qw(a))); };
		const auto st = [&qw](u32 a, __m128 v) { _mm_storeu_ps(reinterpret_cast<float*>(qw(a)), v); };
		const auto xf = [&m](__m128 v, __m128* acc) { return Xform(m.g5, m.g6, m.g7, m.g8, Bcast(v, 3), v, acc); };
		u32 vi6 = kPolyA + 9, vi13 = 3;
		for (u32 p = 0; p < 5; p++)
		{
			const RealPlane& pl = k_planes[p];
			u32 vi7 = (p & 1) ? kPolyB : kPolyA;
			c.vf23 = ld(vi7);
			c.vf25 = ld(vi7 + 1);
			c.vf24 = ld(vi7 + 2);
			st(vi6, c.vf23);
			st(vi6 + 1, c.vf25);
			st(vi6 + 2, c.vf24);
			const u32 edges = vi13;
			vi6 = (p & 1) ? kPolyA : kPolyB;
			vi13 = 0;
			const __m128 sign = pl.plus ? _mm_add_ss(m.vf0, m.one) : _mm_sub_ss(m.vf0, m.one);
			c.vf26 = _mm_move_ss(c.vf26, sign);
			const u32 both = pl.first | pl.second;
			cyc += p ? 19 : 0;
			for (u32 e = 0; e < edges; e++)
			{
				c.vf18 = c.vf23;
				c.vf21 = c.vf25;
				c.vf20 = c.vf24;
				vi7 += 3;
				c.vf23 = ld(vi7);
				c.vf25 = ld(vi7 + 1);
				c.vf24 = ld(vi7 + 2);
				c.vf28 = xf(c.vf18, nullptr);
				c.vf29 = xf(c.vf23, &c.acc);
				c.mac = MacOf(c.vf29);
				c.hist = ((c.hist << 12) | (ClipBits(c.vf28) << 6) | ClipBits(c.vf29)) & 0xffffff;
				c.vi1 = static_cast<u16>(c.hist & 0xfff);
				c.vi12 = static_cast<u16>(c.vi1 & both);
				if (c.vi12 == both)
				{
					cyc += 32;
					continue;
				}
				if (c.vi12 == 0)
				{
					cyc += 39;
					st(vi6, c.vf18);
					st(vi6 + 1, c.vf21);
					st(vi6 + 2, c.vf20);
					vi13++;
					vi6 += 3;
					continue;
				}
				cyc += pl.cross_cycles;
				c.vi1 = 1;
				const bool entering = c.vi12 == pl.first;
				const Cross<CLAMP> x(m, c.vf28, c.vf29, entering, pl.lane, sign, &c.div_last);
				c.div_or |= c.div_last;
				c.q = x.q;
				c.vf27 = x.Vf27(pl.lane);
				if (entering)
				{
					c.vf28 = x(c.vf23, c.vf18);
					c.vf29 = x(c.vf25, c.vf21);
					c.vf30 = x(c.vf24, c.vf20);
				}
				else
				{
					st(vi6, c.vf18);
					st(vi6 + 1, c.vf21);
					st(vi6 + 2, c.vf20);
					vi13++;
					vi6 += 3;
					c.vf28 = x(c.vf18, c.vf23);
					c.vf29 = x(c.vf21, c.vf25);
					c.vf30 = x(c.vf20, c.vf24);
				}
				c.mac = MacOf(c.vf30);
				vi13++;
				vi6 += 3;
				st(vi6 - 3, c.vf28);
				st(vi6 - 2, c.vf29);
				st(vi6 - 1, c.vf30);
			}
			c.vi7 = static_cast<u16>(vi7);
			c.vi9 = 0;
			c.vi10 = pl.first;
			c.vi11 = static_cast<u16>(both);
			c.vi13 = static_cast<u16>(vi13);
			if (vi13 == 0)
				break;
		}
		return vi13;
	}

	// The same with each vertex's transform and clip bits worked out once, the lists kept as indices and the two buffers written at the
	// end with what each qword had last. Only for a triangle of finite numbers and with the VU1 rounding towards zero: then nothing here
	// can be a NaN or an infinity (a sum, a product or a quotient that overflows stays at FLT_MAX), so none of microVU's clamps would
	// change a number and none is done. Returns the vertices left, or -1 (nothing written, c untouched) if a plane's list would outgrow its
	// buffer: RealClipLiteral then.
	template <bool CLAMP>
	int RealClipFast(u8* const mem, const RealMats<CLAMP>& m, RealOut& c, u32& cyc_out)
	{
		const auto ld = [mem](u32 a) -> __m128 { return _mm_load_ps(reinterpret_cast<const float*>(mem + a * 16)); };
		const auto xf = [&m](__m128 v) { return Xform(m.g5, m.g6, m.g7, m.g8, Bcast(v, 3), v, nullptr); };
		constexpr u32 kMost = 9; // with the copy of the first after the last: 10 vertices, 30 of the buffer's 32 qwords
		struct Vertex
		{
			__m128 pos, st, col, t;
			u32 bits;
		};
		Vertex v[3 + 5 * 8];
		Vertex* next = v + 3;
		// The lists: the vertices each plane gets (0: the triangle; p + 1: what plane p left), with the first again after the last.
		const Vertex* lists[6][2 * kMost];
		const Vertex* const* list[6];
		u32 count[6];
		u32 seen = 0; // the clip bits of every vertex so far
		for (u32 i = 0; i < 3; i++)
		{
			v[i].pos = ld(kPolyA + 3 * i);
			v[i].st = ld(kPolyA + 3 * i + 1);
			v[i].col = ld(kPolyA + 3 * i + 2);
			v[i].t = xf(v[i].pos);
			v[i].bits = ClipBits(v[i].t);
			seen |= v[i].bits;
			lists[0][i] = v + i;
		}
		lists[0][3] = v;
		list[0] = lists[0];
		count[0] = 3;
		u32 cyc = 0, div_last = c.div_last, div_or = c.div_or, q = c.q;
		__m128 d = _mm_setzero_ps(), t = _mm_setzero_ps(); // the last crossing's distances and factor
		const Vertex* last_new = nullptr; // and its new vertex
		u32 last_lane = 0; // and its plane's lane
		u32 p = 0;
		for (;; p++)
		{
			const RealPlane& pl = k_planes[p];
			const Vertex* const* const in = list[p];
			const u32 n = count[p], bit = pl.second;
			if (!(seen & bit)) // every vertex inside: the list goes on as it is
			{
				list[p + 1] = in;
				count[p + 1] = n;
				cyc += 39 * n;
				if (p == 4)
					break;
				continue;
			}
			const Vertex** const out = lists[p + 1];
			const Vertex** to = out;
			const Vertex* b = in[0];
			u32 b_out = b->bits & bit;
			for (u32 i = 1; i <= n; i++)
			{
				const Vertex* const a = b;
				const u32 a_out = b_out;
				b = in[i];
				b_out = b->bits & bit;
				if (a_out == b_out)
				{
					if (a_out)
					{
						cyc += 32;
						continue;
					}
					cyc += 39;
					*to++ = a;
					continue;
				}
				if (!a_out)
					*to++ = a;
				cyc += pl.cross_cycles;
				// The distances to the plane (x, y or z less w's, or plus them: vf26.x is 1 or -1); the DIV; the new vertex.
				const __m128 wa = Bcast(a->t, 3), wb = Bcast(b->t, 3);
				const __m128 da = pl.plus ? _mm_sub_ps(a->t, wa) : _mm_add_ps(a->t, wa), db = pl.plus ? _mm_sub_ps(b->t, wb) : _mm_add_ps(b->t, wb);
				d = _mm_sub_ps(db, da);
				alignas(16) u32 num[4], den[4];
				_mm_store_ps(reinterpret_cast<float*>(num), a_out ? db : da);
				_mm_store_ps(reinterpret_cast<float*>(den), d);
				q = Div<false>(num[pl.lane], den[pl.lane], &div_last);
				div_or |= div_last;
				t = AbsPs(_mm_mul_ps(_mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(q))), m.one)); // the share of the edge, without its sign
				const Vertex& vin = a_out ? *b : *a;
				const Vertex& vout = a_out ? *a : *b;
				Vertex& nv = *next++;
				nv.pos = _mm_add_ps(vin.pos, _mm_mul_ps(_mm_sub_ps(vout.pos, vin.pos), t));
				nv.st = _mm_add_ps(vin.st, _mm_mul_ps(_mm_sub_ps(vout.st, vin.st), t));
				nv.col = _mm_add_ps(vin.col, _mm_mul_ps(_mm_sub_ps(vout.col, vin.col), t));
				if (p != 4) // nothing looks at the last plane's
				{
					nv.t = xf(nv.pos);
					nv.bits = ClipBits(nv.t);
					seen |= nv.bits;
				}
				last_new = &nv;
				last_lane = pl.lane;
				*to++ = &nv;
			}
			const u32 left = static_cast<u32>(to - out);
			if (left > kMost) // at most 13 from a list of 9: they fit here
				return -1;
			list[p + 1] = out;
			count[p + 1] = left;
			*to = out[0];
			if (left == 0 || p == 4)
				break;
		}
		cyc += 19 * p; // between a plane and the next

		// The registers: the last plane's last edge (from its last vertex to the first again), and the last crossing's.
		const RealPlane& pl = k_planes[p];
		const Vertex* const* const in = list[p];
		const u32 n = count[p], left = count[p + 1];
		const Vertex &s = *in[n - 1], &e = *in[0];
		const u32 both = pl.first | pl.second, fcget = (s.bits << 6) | e.bits;
		c.vf18 = s.pos;
		c.vf21 = s.st;
		c.vf20 = s.col;
		c.vf23 = e.pos;
		c.vf25 = e.st;
		c.vf24 = e.col;
		c.vf26 = _mm_move_ss(c.vf26, pl.plus ? _mm_add_ss(m.vf0, m.one) : _mm_sub_ss(m.vf0, m.one));
		if (last_new)
		{
			c.vf30 = last_new->col;
			d = AbsPs(_mm_blend_ps(d, _mm_setzero_ps(), 0x8)); // SUBw leaves both .w at 0; then as the plane's MR32s turned them
			d = last_lane == 0 ? d : last_lane == 1 ? _mm_shuffle_ps(d, d, 0x39) : _mm_shuffle_ps(d, d, 0x4e);
			c.vf27 = _mm_blend_ps(d, t, 0x8);
		}
		c.vi12 = static_cast<u16>(fcget & both);
		if (c.vi12 != 0 && c.vi12 != both)
		{
			c.vf28 = last_new->pos;
			c.vf29 = last_new->st;
			c.vi1 = 1;
			c.mac = MacOf(last_new->col);
		}
		else
		{
			c.vf28 = s.t;
			c.vf29 = e.t;
			c.vi1 = static_cast<u16>(fcget);
			c.mac = MacOf(e.t);
		}
		if (left == 0) // with something left the output's transform writes it
			(void)Xform(m.g5, m.g6, m.g7, m.g8, Bcast(e.pos, 3), e.pos, &c.acc);
		c.hist = (in[n - 2]->bits << 18) | (s.bits << 12) | fcget; // a list is never of one vertex
		c.q = q;
		c.div_last = div_last;
		c.div_or = div_or;
		c.vi7 = static_cast<u16>(((p & 1) ? kPolyB : kPolyA) + 3 * n);
		c.vi9 = 0;
		c.vi10 = pl.first;
		c.vi11 = static_cast<u16>(both);
		c.vi13 = static_cast<u16>(left);
		cyc_out += cyc;

		// The buffers: list 0 (the setup's), 2 and 4 are at 0x360 and 1, 3 and 5 at 0x380, each with the copy of its first vertex after the
		// last if a plane took it. From the last one back, each place once.
		const auto put = [&](u32 base, int l) {
			float* const to = reinterpret_cast<float*>(mem + base * 16);
			u32 done = 0;
			for (; l >= 0; l -= 2)
			{
				const u32 places = count[l] + (static_cast<u32>(l) <= p ? 1 : 0);
				if (l == 0 && done < 3)
					done = 3; // already there
				for (; done < places; done++)
				{
					const Vertex& w = *list[l][done];
					_mm_store_ps(to + 12 * done, w.pos);
					_mm_store_ps(to + 12 * done + 4, w.st);
					_mm_store_ps(to + 12 * done + 8, w.col);
				}
			}
		};
		const int last = static_cast<int>(p) + 1;
		put(kPolyA, last & ~1);
		put(kPolyB, (last - 1) | 1);
		return static_cast<int>(left);
	}

#ifndef FORJA_REAL_LITERAL
#define FORJA_REAL_LITERAL false // the bench turns it on to try RealClipLiteral with every triangle
#endif

	// The second pass (0x1410-0x14d8), each marked vertex's check (0x16e8) and the ones that don't go on clipped. Under the VU1's MXCSR,
	// after Write1017. Returns the cycles over Prep's count.
	template <bool CLAMP>
	u32 ClipReal(VURegs& vu, const In& in, const Plan& pl, const Out& o, const Kicker& kick, RealOut& c, Result& r)
	{
		u8* const mem = vu.Mem;
		const auto qw = [mem](u32 a) -> u8* { return mem + (a & 0x3ff) * 16; };
		const auto ld = [&qw](u32 a) -> __m128 { return _mm_loadu_ps(reinterpret_cast<const float*>(qw(a))); };
		c.vf18 = o.vf18;
		c.vf20 = o.vf20;
		c.vf21 = o.vf21;
		c.vf23 = o.vf23;
		c.vf24 = o.vf24;
		c.vf25 = o.vf25;
		c.vf26 = o.vf26;
		c.vf27 = o.vf27;
		c.vf28 = pl.vf28;
		c.vf29 = o.vf29;
		c.vf30 = c.vf31 = _mm_setzero_ps(); // written by the first check (there's a marked one)
		c.acc = _mm_blend_ps(pl.acc2, Bcast(o.accw, 0), 0x8);
		c.q = o.q;
		c.i_reg = 0x437f0000;
		c.hist = pl.hist;
		c.mac = o.mac;
		c.div_last = o.div_last;
		c.div_or = o.div_or;
		c.vi1 = o.vi1;
		c.vi7 = vu.VI[7].US[0];
		c.vi9 = 0x7fff; // 0x1448
		c.vi10 = o.vi10;
		c.vi11 = pl.top;
		c.vi12 = vu.VI[12].US[0];
		c.vi13 = vu.VI[13].US[0];

		RealMats<CLAMP> m;
		m.g5 = Clamp<CLAMP>(ld(1004));
		m.g6 = Clamp<CLAMP>(ld(1005));
		m.g7 = Clamp<CLAMP>(ld(1006));
		m.g8 = Clamp<CLAMP>(ld(1007));
		m.m1 = Clamp<CLAMP>(in.vf1);
		m.m2 = Clamp<CLAMP>(in.vf2);
		m.m3 = Clamp<CLAMP>(in.vf3);
		m.m4 = Clamp<CLAMP>(in.vf4);
		m.vf0 = in.vf0;
		m.one = Bcast(in.vf0, 3);
		m.accw = o.accw;
		m.vf17x = Bcast(in.vf17, 0);
		m.vf0w = LaneU<3>(in.vf0);
		u16 z1011, w1011;
		std::memcpy(&z1011, qw(1011) + 8, 2);
		std::memcpy(&w1011, qw(1011) + 12, 2);

		// RealClipFast needs the matrix finite (without CLAMP it may not be: 353 looks at it) and the VU1 rounding towards zero (its default):
		// from finite numbers that rounding never gives an infinity, so there's never a NaN and nothing to clamp either way.
		const __m128i mats = _mm_max_epi32(_mm_max_epi32(_mm_castps_si128(AbsPs(m.g5)), _mm_castps_si128(AbsPs(m.g6))),
			_mm_max_epi32(_mm_castps_si128(AbsPs(m.g7)), _mm_castps_si128(AbsPs(m.g8))));
		const bool fast = (_mm_getcsr() & 0x6000) == 0x6000 && _mm_movemask_epi8(_mm_cmpgt_epi32(mats, _mm_set1_epi32(0x7f7fffff))) == 0;
		u32 cyc = 0;
		for (u32 j = 0; j < pl.marks; j++)
		{
			const u32 i = pl.mark_at[j] - 1u; // the output vertex
			const u32 vi5 = static_cast<u32>(pl.vi6) + 1 + 3 * (i + 1), vi4 = static_cast<u32>(pl.top) + 1 + 3 * (i + 1);
			const __m128 r30 = ld(vi5 - 7), r23 = ld(vi5 - 4), r31 = ld(vi5 - 1);
			c.vf30 = r30;
			c.vf23 = r23;
			c.vf31 = r31;
			cyc += 4; // the two BALs
			if (z1011 != 0)
			{
				cyc += 8;
				r.real_by[0]++;
			}
			else
			{
				c.vf30 = Itof12(r30);
				if (pl.path[i + 1] & 0x80) // the position's .w, from Main's ISW
				{
					cyc += 10;
					r.real_by[1]++;
				}
				else
				{
					cyc += 30;
					const __m128 x23 = Itof12(r23), x31 = Itof12(r31);
					const __m128 d1 = _mm_sub_ps(x23, c.vf30), d2 = _mm_sub_ps(x31, x23);
					const __m128 accx = _mm_mul_ss(d1, _mm_shuffle_ps(d2, d2, 0x55));
					const __m128 res = _mm_sub_ss(accx, _mm_mul_ss(d2, _mm_shuffle_ps(d1, d1, 0x55)));
					const u32 sign = static_cast<u32>(_mm_movemask_ps(res)) & 1;
					const u32 zero = static_cast<u32>(_mm_movemask_ps(_mm_cmpeq_ss(res, _mm_setzero_ps()))) & 1;
					c.vf23 = _mm_move_ss(x23, res);
					c.vf31 = x31;
					c.vf26 = _mm_blend_ps(c.vf26, d1, 0x3);
					c.vf27 = _mm_blend_ps(c.vf27, d2, 0x3);
					c.acc = _mm_move_ss(c.acc, accx);
					c.mac = (sign << 7) | (zero << 3);
					c.vi1 = static_cast<u16>(sign ? 2 : 0);
					c.vi9 = 2;
					c.vi10 = static_cast<u16>(i + 1);
					c.vi11 = static_cast<u16>((i + 1) & 1);
					c.vi12 = 1;
					if ((sign != 0) == (c.vi11 == 1)) // JR vi15: it goes on
						continue;
					r.real_by[2]++;
				}
			}
			r.real_tris++;

			// 0x14f0: the triangle to the scratch: the position with vf0.w, the ST less the whole part of the three's mean (1011.w: 0 both,
			// 1 T, 2 S, else none) with 1 and 0 after it, the colour.
			const __m128 st0 = ld(vi4 - 8), st1 = ld(vi4 - 5), st2 = ld(vi4 - 2);
			__m128 mean = _mm_add_ps(_mm_add_ps(st0, st1), st2);
			mean = _mm_mul_ps(Clamp<CLAMP>(mean), _mm_castsi128_ps(_mm_set1_epi32(0x3eaaaaaa)));
			c.vf26 = Itof0(Ftoi0(_mm_blend_ps(c.vf26, mean, 0x3)));
			c.i_reg = 0x3eaaaaaa;
			const __m128i take_all = _mm_setr_epi32(-1, -1, 0, 0), take_y = _mm_setr_epi32(0, -1, 0, 0), take_x = _mm_setr_epi32(-1, 0, 0, 0);
			const __m128 take = _mm_castsi128_ps(w1011 == 0 ? take_all : w1011 == 1 ? take_y : w1011 == 2 ? take_x : _mm_setzero_si128());
			const __m128 tail = _mm_shuffle_ps(m.vf0, m.vf0, _MM_SHUFFLE(0, 3, 3, 3)); // .z vf0.w, .w vf0.x
			const auto move_st = [&](__m128 s) { return _mm_blend_ps(_mm_blendv_ps(s, _mm_sub_ps(s, c.vf26), take), tail, 0xc); };
			float* const a = reinterpret_cast<float*>(mem + kPolyA * 16);
			__m128i most = _mm_setzero_si128(); // the largest of the nine qwords' numbers, without their signs
			const auto put = [&](u32 at, __m128 q) {
				most = _mm_max_epi32(most, _mm_castps_si128(AbsPs(q)));
				_mm_store_ps(a + 4 * at, q);
			};
			c.vf27 = move_st(st0);
			put(0, _mm_blend_ps(ld(vi4 - 9), m.vf0, 0x8));
			put(1, c.vf27);
			put(2, ld(vi4 - 7));
			put(3, _mm_blend_ps(ld(vi4 - 6), m.vf0, 0x8));
			put(4, move_st(st1));
			put(5, ld(vi4 - 4));
			put(6, _mm_blend_ps(ld(vi4 - 3), m.vf0, 0x8));
			put(7, move_st(st2));
			put(8, ld(vi4 - 1));
			const bool finite = _mm_movemask_epi8(_mm_cmpgt_epi32(most, _mm_set1_epi32(0x7f7fffff))) == 0;
			cyc += w1011 == 0 ? 70 : w1011 == 2 ? 76 : 72; // 0x14f0-0x16e0 and 0x2688-0x26c0 with the first copy

			int left = -1;
			if (finite && fast && !FORJA_REAL_LITERAL)
				left = RealClipFast<CLAMP>(mem, m, c, cyc);
			const bool clean = left >= 0;
			if (!clean)
			{
				r.real_literal++;
				left = static_cast<int>(RealClipLiteral<CLAMP>(mem, m, c, cyc));
			}
			if (left == 0)
			{
				cyc += 4; // the IBEQ to 0x29f8 and its JR
				continue;
			}
			cyc += 39 + 20 * static_cast<u32>(left); // 0x2898-0x2948 (29), 25 the first and 20 each of the others, 0x29e0-0x2a00 (5)
			if (clean) // the polygon's numbers are finite: nothing to clamp
				RealEmit<false>(mem, m, static_cast<u32>(left), kick, c);
			else
				RealEmit<CLAMP>(mem, m, static_cast<u32>(left), kick, c);
			r.real_out++;
		}
		if (pl.mark_at[pl.marks - 1] != pl.n) // the vertices after the last marked one: the last mark read
			std::memcpy(&c.vi1, qw(static_cast<u32>(pl.vi6) + 1 + 3 * (pl.n - 1)) + 12, 2);
		return cyc;
	}

	void SetFlags(VURegs& vu, u32 mac, u32 div_last, u32 div_or);

	// The registers after a second pass with ClipReal.
	void ApplyReal(VURegs& vu, const Plan& pl, const RealOut& c)
	{
		_mm_storeu_ps(vu.VF[18].F, c.vf18);
		_mm_storeu_ps(vu.VF[20].F, c.vf20);
		_mm_storeu_ps(vu.VF[21].F, c.vf21);
		_mm_storeu_ps(vu.VF[23].F, c.vf23);
		_mm_storeu_ps(vu.VF[24].F, c.vf24);
		_mm_storeu_ps(vu.VF[25].F, c.vf25);
		_mm_storeu_ps(vu.VF[26].F, c.vf26);
		_mm_storeu_ps(vu.VF[27].F, c.vf27);
		_mm_storeu_ps(vu.VF[28].F, c.vf28);
		_mm_storeu_ps(vu.VF[29].F, c.vf29);
		_mm_storeu_ps(vu.VF[30].F, c.vf30);
		_mm_storeu_ps(vu.VF[31].F, c.vf31);
		for (int i = 0; i < 4; i++) // the game's other matrix (1000-1003) back
			std::memcpy(vu.VF[5 + i].F, vu.Mem + (1000 + i) * 16, 16);
		_mm_storeu_ps(vu.ACC.F, c.acc);
		vu.VI[1].US[0] = c.vi1;
		vu.VI[2].US[0] = 0x8000;
		vu.VI[3].US[0] = 0;
		vu.VI[4].US[0] = static_cast<u16>(pl.top + 1 + 3 * pl.n);
		vu.VI[5].US[0] = static_cast<u16>(pl.vi6 + 1 + 3 * pl.n);
		vu.VI[6].US[0] = pl.vi6;
		vu.VI[7].US[0] = c.vi7;
		vu.VI[8].US[0] = static_cast<u16>(pl.marks);
		vu.VI[9].US[0] = c.vi9;
		vu.VI[10].US[0] = c.vi10;
		vu.VI[11].US[0] = c.vi11;
		vu.VI[12].US[0] = c.vi12;
		vu.VI[13].US[0] = c.vi13;
		vu.VI[14].US[0] = 0x5c0 / 8;
		vu.VI[15].US[0] = 0x14a0 / 8;
		vu.VI[REG_I].UL = c.i_reg;
		vu.VI[REG_Q].UL = c.q;
		vu.pending_q = c.q;
		SetFlags(vu, c.mac, c.div_last, c.div_or);
	}

	// The registers and the status and MAC flags as microVU leaves them (the status flag from the one the run started with).
	// 266: with c, the clip routine's second pass on top.
	void Apply(VURegs& vu, const Plan& pl, const Out& o, const ClipOut* c)
	{
		_mm_storeu_ps(vu.VF[18].F, o.vf18);
		_mm_storeu_ps(vu.VF[20].F, o.vf20);
		_mm_storeu_ps(vu.VF[21].F, o.vf21);
		_mm_storeu_ps(vu.VF[23].F, o.vf23);
		_mm_storeu_ps(vu.VF[24].F, o.vf24);
		_mm_storeu_ps(vu.VF[25].F, o.vf25);
		_mm_storeu_ps(vu.VF[26].F, o.vf26);
		_mm_storeu_ps(vu.VF[27].F, o.vf27);
		_mm_storeu_ps(vu.VF[28].F, pl.vf28);
		_mm_storeu_ps(vu.VF[29].F, o.vf29);
		_mm_storeu_ps(vu.ACC.F, _mm_blend_ps(pl.acc2, Bcast(o.accw, 0), 0x8));
		vu.VI[1].US[0] = o.vi1;
		vu.VI[2].US[0] = 0x8000;
		vu.VI[3].US[0] = o.vi3;
		vu.VI[4].US[0] = o.vi4;
		vu.VI[5].US[0] = o.vi5;
		vu.VI[6].US[0] = pl.vi6;
		vu.VI[8].US[0] = 0;
		vu.VI[9].US[0] = o.vi9;
		vu.VI[10].US[0] = o.vi10;
		vu.VI[11].US[0] = pl.top;
		vu.VI[14].US[0] = 0x5c0 / 8; // BAL's link
		vu.VI[REG_I].UL = 0x437f0000;
		vu.VI[REG_Q].UL = o.q;
		vu.pending_q = o.q;
		if (c) // 266: the second pass (Clip); the other matrix (1000-1003) and the return address (1017) back
		{
			for (int i = 0; i < 4; i++)
				std::memcpy(vu.VF[5 + i].F, vu.Mem + (1000 + i) * 16, 16);
			_mm_storeu_ps(vu.VF[23].F, c->vf23);
			_mm_storeu_ps(vu.VF[26].F, c->vf26);
			_mm_storeu_ps(vu.VF[27].F, c->vf27);
			_mm_storeu_ps(vu.VF[30].F, c->vf30);
			_mm_storeu_ps(vu.VF[31].F, c->vf31);
			vu.ACC.UL[0] = static_cast<u32>(_mm_cvtsi128_si32(_mm_castps_si128(c->accx)));
			vu.VI[1].US[0] = c->vi1;
			vu.VI[3].US[0] = 0;
			vu.VI[4].US[0] = static_cast<u16>(pl.top + 1 + 3 * pl.n);
			vu.VI[5].US[0] = static_cast<u16>(pl.vi6 + 1 + 3 * pl.n);
			vu.VI[8].US[0] = static_cast<u16>(pl.marks);
			vu.VI[9].US[0] = 2;
			vu.VI[10].US[0] = c->vi10;
			vu.VI[11].US[0] = c->vi11;
			vu.VI[12].US[0] = 1;
			vu.VI[15].US[0] = 0x14a0 / 8; // BAL vi15 -> 0x14e0's link
		}

		SetFlags(vu, c ? c->mac : o.mac, o.div_last, o.div_or);
	}

	void SetFlags(VURegs& vu, u32 mac, u32 div_last, u32 div_or)
	{
		// The MAC flag is the last FMAC's; the status flag keeps its sticky bits and takes that FMAC's zero/sign (microVU clears O/U),
		// the last DIV's I/D and every DIV's IS/DS (237: the 236 kept the incoming I/D). 266: with marks, the last MSUBy.x's.
		vu.VI[REG_MAC_FLAG].UL = mac;
		const u32 sf_in = vu.micro_statusflags[0];
		const u32 sf = (sf_in & 0xfff00000u) | (div_last & 0x000c0000u) | (div_or & 0x03000000u) | (sf_in & 0xff) | (mac & 0xff) |
			((mac & 0xff) << 8);
		u32 status = 0;
		if (sf & 0x0f00) status |= 0x01;
		if (sf & 0xf000) status |= 0x02;
		if (sf & 0x000f) status |= 0x40;
		if (sf & 0x00f0) status |= 0x80;
		status |= (sf & 0xffff0000u) >> 14;
		vu.VI[REG_STATUS_FLAG].UL = status;
		for (int i = 0; i < 4; i++)
		{
			vu.micro_macflags[i] = mac;
			vu.micro_statusflags[i] = sf;
		}
	}

	// The clip flag (exact: the history of the run's CLIPs), TPC and the cycles: known before the loop.
	void Mark(VURegs& vu, const Plan& pl)
	{
		vu.VI[REG_CLIP_FLAG].UL = pl.hist;
		for (int i = 0; i < 4; i++)
			vu.micro_clipflags[i] = pl.hist;
		vu.VI[REG_TPC].UL = 0x5b0 / 8; // after the E-bit's delay slot (0x05a8)
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		vu.cycle = s_cyc_a + s_cyc_b * pl.n + pl.cyc_extra;
	}

	// The whole run here, in the program's order. 331: real_ok, "Recortador a mano"; log, the run's XGKICKs noted (a comparison).
	template <bool CLAMP>
	bool Run05b0(VURegs& vu, u32 top, bool do_kick, bool clip_ok, bool real_ok, KickLog* log, Result& r)
	{
		Plan pl;
		if (!Prep<CLAMP>(vu, top, clip_ok, real_ok, pl, r))
			return false;
		In in;
		LoadIn(vu, in);
		Out o;
		Main<CLAMP>(vu.Mem, in, pl, o);
		Write1017(vu.Mem, pl.vi6, pl.marks, pl.n);
		const Kicker kick{vu.Mem, do_kick, log};
		if (pl.marks && pl.real) // 331: the second pass with the real clipper (its own XGKICKs before the run's)
		{
			RealOut c;
			const u32 cyc = ClipReal<CLAMP>(vu, in, pl, o, kick, c, r);
			pl.cyc_extra += cyc;
			r.cyc_extra += cyc;
			pl.hist = c.hist;
			r.real = true;
			kick(pl.vi6);
			ApplyReal(vu, pl, c);
			Mark(vu, pl);
			r.kick_vi = pl.vi6;
			r.div_flag = c.div_last;
			return true;
		}
		// 266: the second pass (its registers; it writes no memory but 1017.x), before the XGKICK as in the program.
		ClipOut c;
		r.clip_bad = pl.marks != 0 && !Clip(vu.Mem, pl, o, c);
		kick(pl.vi6);
		Apply(vu, pl, o, pl.marks && !r.clip_bad ? &c : nullptr);
		Mark(vu, pl);
		r.kick_vi = pl.vi6;
		r.div_flag = o.div_last;
		return true;
	}
	bool RunHand(VURegs& vu, u32 top, bool do_kick, bool clip_ok, bool real_ok, KickLog* log, Result& r)
	{
		if (CHECK_VU_EXTRA_OVERFLOW(1) || CHECK_VU_SIGN_OVERFLOW(1) || EmuConfig.Gamefixes.IbitHack || EmuConfig.Gamefixes.XgKickHack)
		{
			r.reason = kConfig;
			r.n = 0;
			return false;
		}
		const u32 csr = _mm_getcsr();
		_mm_setcsr(EmuConfig.Cpu.VU1FPCR.bitmask);
		const bool done = CHECK_VU_OVERFLOW(1) ? Run05b0<true>(vu, top, do_kick, clip_ok, real_ok, log, r) :
												 Run05b0<false>(vu, top, do_kick, clip_ok, real_ok, log, r);
		_mm_setcsr(csr);
		return done;
	}

	// 236: the code is compared again only after microcode reaches VU1 (recMicroVU1::Clear / Reset bump the counter, on the VU
	// thread or with it stopped), and once every 65,536 runs anyway. The 235 compared 568 bytes every run: 1.7 % of the VU thread.
	// 1.09: by its chunks' FNV-1a hashes (ForjaVU1Mano05b0.h). 331: first against a copy of the bytes that last passed them (in memory
	// only); hashed again only if they differ (~120 uploads a second in Shadow, all of the same code).
	template <u32 CHUNKS, u32 BYTES>
	struct CodeCheck
	{
		const ForjaVU1ManoTrozo (&chunks)[CHUNKS];
		u32 gen, runs;
		bool ok, have;
		alignas(16) u8 good[BYTES];

		bool Same() const
		{
			u32 at = 0;
			for (const ForjaVU1ManoTrozo& t : chunks)
			{
				if (std::memcmp(VU1.Micro + t.addr, good + at, t.size) != 0)
					return false;
				at += t.size;
			}
			return true;
		}
		bool operator()()
		{
			const u32 g = g_forja_vu1_micro_gen.load(std::memory_order_relaxed);
			if (g == gen && (++runs & 0xffff) != 0)
				return ok;
			gen = g;
			if (have && Same())
				return ok = true;
			for (const ForjaVU1ManoTrozo& t : chunks)
				if (Fnv1a(VU1.Micro + t.addr, t.size) != t.hash)
					return ok = false;
			u32 at = 0;
			for (const ForjaVU1ManoTrozo& t : chunks)
			{
				std::memcpy(good + at, VU1.Micro + t.addr, t.size);
				at += t.size;
			}
			have = true;
			return ok = true;
		}
	};
	template <u32 N>
	constexpr u32 ChunkBytes(const ForjaVU1ManoTrozo (&t)[N])
	{
		u32 n = 0;
		for (u32 i = 0; i < N; i++)
			n += t[i].size;
		return n;
	}
	// The program; 266: the second pass and its check; 331: the real clipper.
	CodeCheck<std::size(s_forja_05b0_code), ChunkBytes(s_forja_05b0_code)> CodeMatches{s_forja_05b0_code, ~0u, 0, false, false, {}};
	CodeCheck<std::size(s_forja_05b0_recorte), ChunkBytes(s_forja_05b0_recorte)> ClipCodeMatches{s_forja_05b0_recorte, ~0u, 0, false, false, {}};
	CodeCheck<std::size(s_forja_05b0_recortador), ChunkBytes(s_forja_05b0_recortador)> RealCodeMatches{
		s_forja_05b0_recortador, ~0u, 0, false, false, {}};

	// The VU thread's tallies.
	struct Stats
	{
		u64 runs, other_code, hand, mvu, reasons[kReasons], hand_checks, hand_culled;
		u64 checked, bad, bad_fields[fFields], cyc_bad, flags_bad, pq_bad;
		u64 ticks_hand, ticks_mvu, ticks_n;
		u32 cyc_hist[17];
		u32 first_n, first_c;
		bool cyc_learned, armed, off;
		// 266, "Recorte a mano": runs with marks done here and their marks; comparisons of runs with marks, the bad ones, second passes
		// that didn't come out as Prep said, cycle misses and their histogram, the time of both on the compared ones.
		u64 hand_clip, hand_marks, clip_checked, clip_bad, clip_wrong, clip_cyc_bad;
		u64 clip_ticks_hand, clip_ticks_mvu, clip_ticks_n;
		u32 clip_cyc_hist[17];
		bool clip_armed, clip_off;
		// 331, "Recortador a mano": runs with a triangle clipped here, the triangles, why (1011.z, behind -z, the winding), the ones with
		// something left and the ones done edge by edge; comparisons of the runs that went with it, the bad ones by field, the ones whose
		// cycles differ; the time of both on the compared ones, and of one run in 64 of those in use (its XGKICKs and ForjaVU1ManoEnd in it).
		u64 real_runs, real_tris, real_by[3], real_out, real_literal;
		u64 real_checked, real_checked_tris, real_bad, real_fields[fFields], real_cyc_bad;
		u64 real_ticks_hand, real_ticks_mvu, real_ticks_n, real_live_ticks, real_live_n, real_cycles;
		bool real_armed, real_off;
		const char* real_why; // what keeps it from being tried at all though it's on (null: nothing does)
	};
	Stats s_st{};
	alignas(64) VURegs s_copy;
	alignas(64) u8 s_mem[0x4000];
	u32 s_pick = 0x9e3779b9u;
	u32 s_logged_bad = 0;
	KickLog s_kicks_hand, s_kicks_mvu; // 331: the XGKICKs of the two runs compared
	void NoteMvuKick(u32 addr) { NoteKick(s_kicks_mvu, VU1.Mem, addr); }
	constexpr u32 kRealClean = 256; // the clean comparisons with the real clipper before it's used

	void Report(int mode)
	{
		Stats& s = s_st;
		const double th = s.ticks_n ? static_cast<double>(s.ticks_hand) / s.ticks_n : 0.0;
		const double tm = s.ticks_n ? static_cast<double>(s.ticks_mvu) / s.ticks_n : 0.0;
		printf("[vu1amano] modo %d%s%s | corridas 0x05b0 %llu, otro código %llu, a mano %llu, al microVU %llu (conteo %llu, solapado %llu, "
			   "instancias de recorte %llu, rutina de recorte %llu, ajustes %llu; a mano con el camino de recorte %llu, triángulos descartados %llu) | comparadas %llu: malas %llu (memoria %llu, VF %llu, VI %llu, ACC %llu, "
			   "Q %llu, I %llu, recorte %llu, TPC %llu, XGKICK %llu), ciclos distintos %llu (A=%u B=%u%s), banderas distintas %llu, "
			   "Q pendiente distinta %llu | por corrida comparada: a mano %.0f tics, microVU %.0f tics (x%.2f)\n",
			mode, s.armed ? ", usando" : "", s.off ? ", APAGADO por diferencia" : "", (unsigned long long)s.runs,
			(unsigned long long)s.other_code, (unsigned long long)s.hand, (unsigned long long)s.mvu,
			(unsigned long long)s.reasons[kCount], (unsigned long long)s.reasons[kSpan], (unsigned long long)s.reasons[kClipState],
			(unsigned long long)s.reasons[kClip], (unsigned long long)s.reasons[kConfig], (unsigned long long)s.hand_checks,
			(unsigned long long)s.hand_culled, (unsigned long long)s.checked,
			(unsigned long long)s.bad, (unsigned long long)s.bad_fields[fMem], (unsigned long long)s.bad_fields[fVF],
			(unsigned long long)s.bad_fields[fVI], (unsigned long long)s.bad_fields[fACC], (unsigned long long)s.bad_fields[fQ],
			(unsigned long long)s.bad_fields[fI], (unsigned long long)s.bad_fields[fClip], (unsigned long long)s.bad_fields[fTPC],
			(unsigned long long)s.bad_fields[fKick], (unsigned long long)s.cyc_bad, s_cyc_a, s_cyc_b,
			s.cyc_learned ? ", aprendidos" : "", (unsigned long long)s.flags_bad, (unsigned long long)s.pq_bad, th, tm,
			th > 0.0 ? tm / th : 0.0);
		printf("[vu1amano] ciclos de microVU menos A+B*conteo (-8..+8):");
		for (int i = 0; i < 17; i++)
			printf(" %u", s.cyc_hist[i]);
		printf("\n");
		// 266, "Recorte a mano"
		const int rc = g_forja_vu1_mano_recorte.load(std::memory_order_relaxed);
		const double ch = s.clip_ticks_n ? static_cast<double>(s.clip_ticks_hand) / s.clip_ticks_n : 0.0;
		const double cm = s.clip_ticks_n ? static_cast<double>(s.clip_ticks_mvu) / s.clip_ticks_n : 0.0;
		printf("[vu1amano] recorte a mano (266): modo %d%s%s | a mano %llu (marcados %llu), al microVU por el recorte de verdad %llu, por código "
			   "o memoria %llu, sin usar (lado A o sin armar) %llu | comparadas %llu: malas %llu, distintas de lo previsto %llu, ciclos distintos %llu "
			   "| por corrida comparada: a mano %.0f tics, microVU %.0f tics (x%.2f) | ciclos de microVU menos lo contado (-8..+8):",
			rc, s.clip_armed ? ", usando" : "", s.clip_off ? ", APAGADO por diferencia" : "", (unsigned long long)s.hand_clip,
			(unsigned long long)s.hand_marks, (unsigned long long)s.reasons[kClipReal], (unsigned long long)s.reasons[kClipCode],
			(unsigned long long)s.reasons[kClip], (unsigned long long)s.clip_checked, (unsigned long long)s.clip_bad,
			(unsigned long long)s.clip_wrong, (unsigned long long)s.clip_cyc_bad, ch, cm, ch > 0.0 ? cm / ch : 0.0);
		for (int i = 0; i < 17; i++)
			printf(" %u", s.clip_cyc_hist[i]);
		printf("\n");
		fflush(stdout);
	}

	// 331, "Recortador a mano": its line, every ~5 s.
	void ReportReal(bool now)
	{
		static std::chrono::steady_clock::time_point s_last;
		static u64 s_last_tsc = 0, s_last_runs = 0, s_last_sent = 0;
		const int mode = g_forja_vu1_recorte_real.load(std::memory_order_relaxed);
		const Stats& s = s_st;
		if (mode == 0 && s.real_checked == 0)
			return;
		const auto t = std::chrono::steady_clock::now();
		const u64 tsc = __builtin_ia32_rdtsc();
		const bool first = s_last_tsc == 0;
		const double secs = first ? 0.0 : std::chrono::duration<double>(t - s_last).count();
		if (!now && !first && secs < 5.0)
			return;
		const auto per = [](u64 a, u64 n) { return n ? static_cast<double>(a) / static_cast<double>(n) : 0.0; };
		const u64 runs = s.real_runs - s_last_runs, sent = s.reasons[kClipReal] - s_last_sent;
		const double live = per(s.real_live_ticks, s.real_live_n), mvu = per(s.real_ticks_mvu, s.real_ticks_n);
		const double saved = (!first && live > 0.0 && mvu > 0.0 && tsc > s_last_tsc) ?
								 100.0 * static_cast<double>(runs) * (mvu - live) / static_cast<double>(tsc - s_last_tsc) : 0.0;
		printf("[vu1amano] recortador a mano (331): modo %d%s | a mano %llu corridas (%.0f/s), al microVU %llu (%.0f/s) | triángulos recortados "
			   "%llu (%.2f por corrida; 1011.z %llu, detrás %llu, giro %llu), con algo que dibujar %llu, borde a borde %llu | comparadas %llu (con "
			   "triángulos recortados %llu): malas %llu (memoria %llu, VF %llu, VI %llu, ACC %llu, Q %llu, I %llu, recorte %llu, TPC %llu, XGKICK "
			   "%llu), ciclos distintos %llu | por corrida comparada: a mano %.0f tics, microVU %.0f (x%.2f), %.0f ciclos; en uso %.0f tics (%llu "
			   "medidas) | ahorra %.1f %% del reloj del hilo\n",
			mode, s.real_off ? ", APAGADO por diferencia" : mode == 0 ? ", apagado" : s.off ? ", SIN USAR: \"VU1 a mano\" (235) se apagó por una diferencia" : s.real_why ? s.real_why : (!s.real_armed || mode == 1) ? ", comparando" :
				mode == 3 ? ", usando en el lado B" : ", usando",
			(unsigned long long)s.real_runs, secs > 0.0 ? static_cast<double>(runs) / secs : 0.0, (unsigned long long)s.reasons[kClipReal],
			secs > 0.0 ? static_cast<double>(sent) / secs : 0.0, (unsigned long long)s.real_tris, per(s.real_tris, s.real_runs),
			(unsigned long long)s.real_by[0], (unsigned long long)s.real_by[1], (unsigned long long)s.real_by[2], (unsigned long long)s.real_out,
			(unsigned long long)s.real_literal, (unsigned long long)s.real_checked, (unsigned long long)s.real_checked_tris,
			(unsigned long long)s.real_bad, (unsigned long long)s.real_fields[fMem], (unsigned long long)s.real_fields[fVF],
			(unsigned long long)s.real_fields[fVI], (unsigned long long)s.real_fields[fACC], (unsigned long long)s.real_fields[fQ],
			(unsigned long long)s.real_fields[fI], (unsigned long long)s.real_fields[fClip], (unsigned long long)s.real_fields[fTPC],
			(unsigned long long)s.real_fields[fKick], (unsigned long long)s.real_cyc_bad, per(s.real_ticks_hand, s.real_ticks_n), mvu,
			s.real_ticks_hand ? static_cast<double>(s.real_ticks_mvu) / static_cast<double>(s.real_ticks_hand) : 0.0,
			per(s.real_cycles, s.real_ticks_n), live, (unsigned long long)s.real_live_n, saved);
		fflush(stdout);
		s_last = t;
		s_last_tsc = tsc;
		s_last_runs = s.real_runs;
		s_last_sent = s.reasons[kClipReal];
	}

	void LogBad(Field f, const Result& r, u32 top, int idx, u32 hand, u32 mvu)
	{
		if (s_logged_bad >= 24)
			return;
		s_logged_bad++;
		printf("[vu1amano] diferencia #%u en %s[%d]: a mano %08x, microVU %08x (conteo %u, TOP %03x, salida %03x, marcados %u)\n", s_logged_bad,
			s_field_names[f], idx, hand, mvu, r.n, top & 0x3ff, r.kick_vi & 0x3ff, r.marks);
		fflush(stdout);
	}

	// The hand run (on s_copy and s_mem) against microVU's (on VU1). Returns true if nothing that matters differs.
	bool Compare(const Result& r, u32 top, u32 mvu_kick)
	{
		Stats& s = s_st;
		bool field_bad[fFields] = {};
		const auto mark = [&](Field f, int idx, u32 a, u32 b) {
			if (!field_bad[f])
				LogBad(f, r, top, idx, a, b);
			field_bad[f] = true;
		};
		if (std::memcmp(s_mem, VU1.Mem, 0x4000) != 0)
		{
			for (u32 i = 0; i < 0x4000; i += 4)
			{
				u32 a, b;
				std::memcpy(&a, s_mem + i, 4);
				std::memcpy(&b, VU1.Mem + i, 4);
				if (a != b)
				{
					mark(fMem, static_cast<int>(i), a, b);
					break;
				}
			}
		}
		for (int v = 0; v < 32; v++)
			for (int l = 0; l < 4; l++)
				if (s_copy.VF[v].UL[l] != VU1.VF[v].UL[l])
					mark(fVF, v * 4 + l, s_copy.VF[v].UL[l], VU1.VF[v].UL[l]);
		for (int v = 1; v < 16; v++)
			if (s_copy.VI[v].US[0] != VU1.VI[v].US[0])
				mark(fVI, v, s_copy.VI[v].US[0], VU1.VI[v].US[0]);
		for (int l = 0; l < 4; l++)
			if (s_copy.ACC.UL[l] != VU1.ACC.UL[l])
				mark(fACC, l, s_copy.ACC.UL[l], VU1.ACC.UL[l]);
		if (s_copy.VI[REG_Q].UL != VU1.VI[REG_Q].UL)
			mark(fQ, 0, s_copy.VI[REG_Q].UL, VU1.VI[REG_Q].UL);
		if (s_copy.VI[REG_I].UL != VU1.VI[REG_I].UL)
			mark(fI, 0, s_copy.VI[REG_I].UL, VU1.VI[REG_I].UL);
		if (s_copy.VI[REG_CLIP_FLAG].UL != VU1.VI[REG_CLIP_FLAG].UL)
			mark(fClip, 4, s_copy.VI[REG_CLIP_FLAG].UL, VU1.VI[REG_CLIP_FLAG].UL);
		for (int i = 0; i < 4; i++)
			if (s_copy.micro_clipflags[i] != VU1.micro_clipflags[i])
				mark(fClip, i, s_copy.micro_clipflags[i], VU1.micro_clipflags[i]);
		if (s_copy.VI[REG_TPC].UL != VU1.VI[REG_TPC].UL)
			mark(fTPC, 0, s_copy.VI[REG_TPC].UL, VU1.VI[REG_TPC].UL);
		if ((r.kick_vi & 0xffff) != (mvu_kick & 0xffff))
			mark(fKick, 0, r.kick_vi, mvu_kick);
		// 331: every XGKICK, address and contents, in order (index 1 and up: which one)
		if (s_kicks_hand.n != s_kicks_mvu.n)
			mark(fKick, 100, s_kicks_hand.n, s_kicks_mvu.n);
		else if (s_kicks_hand.all != s_kicks_mvu.all)
		{
			u32 k = 0;
			while (k < 24 && k < s_kicks_hand.n && s_kicks_hand.each[k] == s_kicks_mvu.each[k])
				k++;
			mark(fKick, static_cast<int>(k + 1), 0, 0);
		}

		bool any = false;
		for (int f = 0; f < fFields; f++)
			if (field_bad[f])
			{
				(r.real ? s.real_fields : s.bad_fields)[f]++;
				any = true;
			}
		if (any) // 266: a run with marks counts against "Recorte a mano" only; 331: one done with the real clipper, against "Recortador a mano"
		{
			if (r.real)
				s.real_bad++;
			else if (r.marks)
				s.clip_bad++;
			else
				s.bad++;
		}

		// Tolerated (nothing reads them before writing them again), only counted.
		if (s_copy.VI[REG_STATUS_FLAG].UL != VU1.VI[REG_STATUS_FLAG].UL || s_copy.VI[REG_MAC_FLAG].UL != VU1.VI[REG_MAC_FLAG].UL ||
			std::memcmp(s_copy.micro_statusflags, VU1.micro_statusflags, 16) != 0 ||
			std::memcmp(s_copy.micro_macflags, VU1.micro_macflags, 16) != 0)
		{
			if (s.flags_bad < 3)
				printf("[vu1amano] banderas: estado a mano %08x/%08x microVU %08x/%08x, MAC a mano %04x microVU %04x/%04x\n",
					s_copy.VI[REG_STATUS_FLAG].UL, s_copy.micro_statusflags[0], VU1.VI[REG_STATUS_FLAG].UL, VU1.micro_statusflags[0],
					s_copy.VI[REG_MAC_FLAG].UL, VU1.VI[REG_MAC_FLAG].UL, VU1.micro_macflags[0]);
			s.flags_bad++;
		}
		if (s_copy.pending_q != VU1.pending_q || s_copy.pending_p != VU1.pending_p || s_copy.VI[REG_P].UL != VU1.VI[REG_P].UL)
		{
			if (s.pq_bad < 3)
				printf("[vu1amano] Q pendiente a mano %08x microVU %08x (Q %08x), P %08x/%08x\n", s_copy.pending_q, VU1.pending_q,
					VU1.VI[REG_Q].UL, VU1.VI[REG_P].UL, VU1.pending_p);
			s.pq_bad++;
		}

		// The cycles: learn A and B (cycles = A + B * count) from the first two counts that differ, then count the misses.
		const u32 c = static_cast<u32>(VU1.cycle);
		if (!s.cyc_learned && r.plain) // learned only from runs without the clipping checks
		{
			if (s.checked == 0 || s.first_n == 0)
			{
				s.first_n = r.n;
				s.first_c = c;
				s_cyc_a = c - s_cyc_b * r.n;
			}
			else if (r.n != s.first_n)
			{
				const s32 dc = static_cast<s32>(c) - static_cast<s32>(s.first_c);
				const s32 dn = static_cast<s32>(r.n) - static_cast<s32>(s.first_n);
				if (dc % dn == 0)
				{
					s_cyc_b = static_cast<u32>(dc / dn);
					s_cyc_a = s.first_c - s_cyc_b * s.first_n;
					s.cyc_learned = true;
				}
			}
		}
		const s32 d = static_cast<s32>(c) - static_cast<s32>(s_cyc_a + s_cyc_b * r.n + r.cyc_extra);
		if (r.real) // 331: a wrong count is a difference too
		{
			s.real_cycles += c;
			if (d != 0 && ++s.real_cyc_bad <= 12)
				printf("[vu1amano] recortador: ciclos microVU %u, contados %u (conteo %u, marcados %u, recortados %u, con algo que dibujar %u)\n", c,
					s_cyc_a + s_cyc_b * r.n + r.cyc_extra, r.n, r.marks, r.real_tris, r.real_out);
			return !any && d == 0;
		}
		if (r.marks) // 266: the runs with the second pass on their own (its cycles are counted from the code, not learned)
		{
			s.clip_cyc_hist[d < -8 ? 0 : d > 8 ? 16 : d + 8]++;
			if (d != 0 && ++s.clip_cyc_bad <= 12)
				printf("[vu1amano] recorte: ciclos microVU %u, contados %u (conteo %u, marcados %u, pasadas con el camino de recorte %u, "
					   "descartados %u)\n",
					c, s_cyc_a + s_cyc_b * r.n + r.cyc_extra, r.n, r.marks, r.checks, r.culled);
			return !any;
		}
		s.cyc_hist[d < -8 ? 0 : d > 8 ? 16 : d + 8]++;
		if (d != 0)
		{
			s.cyc_bad++;
			if (s.cyc_bad <= 16 && s.cyc_learned)
				printf("[vu1amano] ciclos: microVU %u, a mano %u (conteo %u, pasadas con el camino de recorte %u, descartados %u, extra %u)\n",
					c, s_cyc_a + s_cyc_b * r.n + r.cyc_extra, r.n, r.checks, r.culled, r.cyc_extra);
		}
		return !any;
	}
	// A run compared: by hand on a copy, then microVU's on VU1 (the one kept). false: the hand run left it to microVU, which didn't run.
	bool CheckRun(u32 run_cycles, u32 top, int mode, bool clip_on, bool real_on)
	{
		Stats& s = s_st;
		Result r{};
		std::memcpy(&s_copy, &VU1, sizeof(VURegs));
		std::memcpy(s_mem, VU1.Mem, sizeof(s_mem));
		s_copy.Mem = s_mem;
		s_kicks_hand.n = s_kicks_mvu.n = 0;
		s_kicks_hand.all = s_kicks_mvu.all = 0;
		s_kicks_hand.ticks = s_kicks_mvu.ticks = 0;
		const u64 t0 = __builtin_ia32_rdtsc();
		const bool done = RunHand(s_copy, top, false, clip_on, real_on, &s_kicks_hand, r);
		const u64 t1 = __builtin_ia32_rdtsc();
		if (!done)
		{
			s.reasons[r.reason]++;
			s.mvu++;
			return false;
		}
		g_forja_vu1_kick_hook = NoteMvuKick;
		CpuVU1->Execute(run_cycles);
		g_forja_vu1_kick_hook = nullptr;
		const u64 t2 = __builtin_ia32_rdtsc();
		const u64 t_hand = t1 - t0 - s_kicks_hand.ticks, t_mvu = t2 - t1 - s_kicks_mvu.ticks; // without the notes of the XGKICKs
		s.mvu++;
		bool good = Compare(r, top, ForjaVU1ManoKickVI());
		if (r.real) // 331
		{
			s.real_checked++;
			if (r.real_tris) // the time, only of the ones that go to microVU without it
			{
				s.real_checked_tris++;
				s.real_ticks_hand += t_hand;
				s.real_ticks_mvu += t_mvu;
				s.real_ticks_n++;
			}
		}
		else if (r.marks)
		{
			s.clip_checked++;
			s.clip_ticks_hand += t_hand;
			s.clip_ticks_mvu += t_mvu;
			s.clip_ticks_n++;
			if (r.clip_bad)
			{
				s.clip_wrong++;
				good = false;
			}
		}
		else
		{
			s.checked++;
			s.ticks_hand += t_hand;
			s.ticks_mvu += t_mvu;
			s.ticks_n++;
		}
		if (!good && mode == 2)
		{
			if (r.real) // 331: only "Recortador a mano" goes; the rest stays by hand
			{
				s.real_off = true;
				s.real_armed = false;
				printf("[vu1amano] recortador a mano: una diferencia: las corridas con triángulos que recortar vuelven al microVU por esta sesión\n");
				ReportReal(true);
			}
			else if (r.marks) // 266: only "Recorte a mano" goes; the rest stays by hand
			{
				s.clip_off = true;
				s.clip_armed = false;
				printf("[vu1amano] recorte a mano: una diferencia que importa en una corrida con marcados: las corridas con recorte vuelven al "
					   "microVU por esta sesión\n");
			}
			else
			{
				s.off = true;
				s.armed = false;
				printf("[vu1amano] una diferencia que importa: vuelve al microVU por esta sesión\n");
			}
			Report(mode);
		}
		else if (mode == 2 && !s.armed && s.checked >= 256 && s.bad == 0)
		{
			s.armed = true;
			printf("[vu1amano] 256 comparadas sin diferencias que importen: desde ahora a mano\n");
			Report(mode);
		}
		else if (mode == 2 && r.marks && !r.real && !s.clip_armed && !s.clip_off && s.clip_checked >= 64 && s.clip_bad == 0 && s.clip_wrong == 0)
		{
			s.clip_armed = true;
			printf("[vu1amano] recorte a mano: 64 corridas con marcados comparadas sin diferencias que importen: desde ahora a mano\n");
			Report(mode);
		}
		else if (r.real && !s.real_armed && !s.real_off && s.real_checked_tris >= kRealClean && s.real_bad == 0 && s.real_cyc_bad == 0 &&
				 g_forja_vu1_recorte_real.load(std::memory_order_relaxed) >= 2)
		{
			s.real_armed = true;
			printf("[vu1amano] recortador a mano: %u corridas con triángulos recortados comparadas sin ninguna diferencia: desde ahora a mano\n",
				kRealClean);
			ReportReal(true);
		}
		return true;
	}
} // namespace

bool ForjaVU1Mano(u32 run_cycles, u32 top)
{
	Stats& s = s_st;
	const int mode = g_forja_vu1_mano.load(std::memory_order_relaxed);
	s.runs++;
	if ((s.runs & ((1u << 20) - 1)) == 0)
		Report(mode);
	if ((s.runs & 0x3fff) == 0) // 331
		ReportReal(false);
	if (s.off || !CodeMatches())
	{
		if (!s.off)
			s.other_code++;
		return false;
	}
	s_pick = s_pick * 1664525u + 1013904223u;
	// 379 in the app, "VU1 ligero": one in 4,096 once 8,192 came out clean (a comparison costs ~20 runs: ~5 % of the VU thread at 1 in 256).
	const u32 rare = s.checked >= 8192 && g_forja_vu1_ligero.load(std::memory_order_relaxed) ? 20 : 24;
	const bool check_pick = mode == 1 ? (s_pick >> 26) == 0 : (!s.armed || (s_pick >> rare) == 0);
	// 266, "Recorte a mano": on (1), or on side B of "Copia A/B" (2); its code as known; not turned off by a mismatch. Compared runs try
	// it always; the others only once 64 compared runs with marks came out clean.
	const int rc = g_forja_vu1_mano_recorte.load(std::memory_order_relaxed);
	const bool side_b = g_forja_copia_ab.load(std::memory_order_relaxed) == 1;
	const bool clip_side = rc == 1 || (rc == 2 && side_b);
	const bool clip_on = clip_side && !s.clip_off && ClipCodeMatches();
	// 384 in the app: one in 64 until "Recorte a mano" has its 64 clean ones. Of the runs compared, one in 150 is of those, and with one in
	// 4,096 (above) a whole session could end with 63: what waits for it ("VU1 ayudante") never began.
	const bool check = check_pick || (mode == 2 && clip_on && !s.clip_armed && (s_pick >> 26) == 0);
	// 331, "Recortador a mano": on (1 only compared, 2 used), or on side B (3); with "Recorte a mano" on; its code as known; not turned off
	// by a difference. Used once kRealClean compared runs with a triangle clipped came out the same (then it takes every run with marks).
	const int real_mode = g_forja_vu1_recorte_real.load(std::memory_order_relaxed);
	const bool real_want = (real_mode == 3 ? side_b : real_mode != 0) && !s.real_off;
	const bool real_on = real_want && clip_on && RealCodeMatches(); // 353: without the VU1's clamps too (Shadow's: "VU1 rápido"); there only NaNs may come out different, and a difference turns it off
	const bool real_use = real_on && s.real_armed && real_mode >= 2;
	if (real_want != real_on) [[unlikely]]
		s.real_why = s.clip_off ? ", SIN USAR: \"Recorte a mano\" (266) se apagó por una diferencia" :
			clip_on ? ", SIN USAR: el código del recortador no es el conocido" : ", SIN USAR: \"Recorte a mano\" (266) no está en marcha";
	else if (real_on)
		s.real_why = nullptr;
	// While either isn't used yet, half of them as they go without the 331, so that "Recorte a mano" gets its own clean comparisons too (it
	// takes the runs with marks when the 331 is turned off, or on side A).
	if (check)
		return CheckRun(run_cycles, top, mode, clip_on, real_on && ((real_use && s.clip_armed) || (s_pick & 0x10000) != 0));
	if (mode != 2 || !s.armed)
		return false;
	Result r{};
	// 331: one run in 64 timed whole (bits of the same pick apart from the top 8, which here are never all 0)
	const bool timed = real_use && ((s_pick >> 12) & 63) == 0;
	const u64 t0 = timed ? __builtin_ia32_rdtsc() : 0;
	if (!RunHand(VU1, top, true, clip_on && s.clip_armed, real_use, nullptr, r))
	{
		// 331: until it's used, one in 16 of the runs it would take is compared here (one in 64 when it only compares). microVU runs it
		// inside, so true (or the VU thread would run it again and its XGKICKs draw twice).
		if ((r.reason == kClipReal || r.reason == kClip) && real_on && !real_use && ((s_pick >> 18) & (real_mode == 1 ? 63 : 15)) == 0)
			return CheckRun(run_cycles, top, mode, clip_on, true);
		s.reasons[r.reason]++;
		s.mvu++;
		return false;
	}
	s.hand++;
	if (r.checks)
	{
		s.hand_checks++;
		s.hand_culled += r.culled;
	}
	if (r.marks && !r.real_tris) // 266 (331: the runs with a triangle clipped have their own count below)
	{
		s.hand_clip++;
		s.hand_marks += r.marks;
		if (r.clip_bad)
		{
			s.clip_wrong++;
			s.clip_off = true;
			s.clip_armed = false;
			printf("[vu1amano] recorte a mano: el segundo repaso no salió como se previó: las corridas con recorte vuelven al microVU por esta "
				   "sesión\n");
			Report(mode);
		}
	}
	ForjaVU1ManoEnd(r.kick_vi, r.div_flag);
	if (r.real_tris) // 331
	{
		s.real_runs++;
		s.real_tris += r.real_tris;
		for (int i = 0; i < 3; i++)
			s.real_by[i] += r.real_by[i];
		s.real_out += r.real_out;
		s.real_literal += r.real_literal;
		if (timed)
		{
			s.real_live_ticks += __builtin_ia32_rdtsc() - t0;
			s.real_live_n++;
		}
	}
	return true;
}
