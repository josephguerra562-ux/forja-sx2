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
// 26 (the MFIR.w vf27 in the branch's delay slot is read by the SQ at 0x13b0 four cycles later); the status flag's I/D bits are the
// last DIV's and its sticky IS/DS bits take every DIV's (microVU_Flags.inl mVUdivSet), not the incoming ones.
// 238: "VU1 en paralelo" (the 237: the loop on a helper core, retired in order by the VU thread) is gone: on the PS4 it lost
// (2026-12-04: the VU1 13.45 ms a refresh against the 236's 12.20; the waits for the helper and its wake-ups cost more than the
// loop it took, and it froze the game 23 s while loading). The two fixes stay, and so does the run split in its parts (Prep, Main,
// Apply, Mark), as the bench checks them.
//
// 266: "Recorte a mano" ([Forja] VU1AManoRecorte: 0 off, 1 on, 2 A/B through "Copia A/B", B with it). The runs with a triangle for
// the clip routine went to microVU whole: ~9.5 % of the runs, but ~20 % of the VU thread in the heavy zone (264's samples: ~21,000
// tics each against ~1,100 by hand). In the dumps that "routine" is mostly a second pass: 0x13a0 marks the output vertex (ISW.w vi2,
// i.e. 0x8000, at -3(vi5)) and counts it in vi8; with vi8 > 0, 0x1410 loads the guard-band matrix (1004-1007), goes over the n output
// vertices and, for each marked one, 0x16e8 checks 1011.z and the input position's .w (the "behind -z" flag the ISW at 0x1300 left)
// and the winding of the screen triangle (ITOF12 of the three XYZF, a 2D cross product, its sign against the strip's parity); the
// ones that pass go on (JR vi15), the others go to the real clipper at 0x14f0 (JR vi14), which no dump has ever translated. Then
// 1000-1003 back in vf5-vf8, and the usual end at 0x13d8. Here: Prep works out every marked triangle's checks before anything is
// written (the same arithmetic as Main), and a run with one for the real clipper still goes to microVU whole; the others are done
// here, the second pass's registers read from what Main wrote. The code at 0x1410-0x14f0 and 0x16e8-0x1818 is checked by its
// FNV-1a hash (not the game's bytes: those stay on the PC). Its own comparisons: armed after 64 clean ones, and a mismatch on a run
// with marks turns off only this part. Needs proper testing (the cycles of the second pass are counted, not yet learned).

#include "Common.h"
#include "VU.h"
#include "VUmicro.h"
#include "ForjaVU1Mano.h"
#include "ForjaVU1Mano05b0.h"

#include <immintrin.h>
#include <atomic>
#include <cstdio>
#include <cstring>

#pragma clang fp contract(off)

std::atomic<int> g_forja_vu1_mano{0};
std::atomic<int> g_forja_vu1_mano_recorte{0}; // 266 in the app, "Recorte a mano" (set by ps4/vm/main.cpp)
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

	// MULAx ACC, c0, p.x; MADDAy ACC, c1, p.y; MADDAz ACC, c2, p.z; MADDw out, c3, vf0.w (the columns already clamped).
	inline __attribute__((always_inline)) __m128 Xform(__m128 c0, __m128 c1, __m128 c2, __m128 c3, __m128 w1, __m128 pos, __m128* acc_out)
	{
		__m128 acc = _mm_mul_ps(c0, Bcast(pos, 0));
		acc = _mm_add_ps(acc, _mm_mul_ps(c1, Bcast(pos, 1)));
		acc = _mm_add_ps(acc, _mm_mul_ps(c2, Bcast(pos, 2)));
		if (acc_out)
			*acc_out = acc;
		return _mm_add_ps(_mm_mul_ps(c3, w1), acc);
	}

	// CLIPw.xyz v, v.w (microVU_Upper.inl mVU_CLIP): +x -x +y -y +z -z in bits 0-5.
	inline __attribute__((always_inline)) u32 ClipBits(__m128 v)
	{
		const __m128i fs = _mm_castps_si128(v);
		__m128i t1 = _mm_and_si128(fs, _mm_set1_epi32(0x7f800000));
		t1 = _mm_andnot_si128(_mm_cmpeq_epi32(t1, _mm_setzero_si128()), fs); // denormals (and zeros) as +0
		const __m128i ft = _mm_and_si128(_mm_shuffle_epi32(fs, 0xff), _mm_set1_epi32(0x7fffffff));
		const __m128i neg = _mm_xor_si128(t1, _mm_set1_epi32(static_cast<int>(0x80000000u)));
		const u32 p = static_cast<u32>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(t1, ft))));
		const u32 m = static_cast<u32>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(neg, ft))));
		return (p & 1) | ((m & 1) << 1) | ((p & 2) << 1) | ((m & 2) << 2) | ((p & 4) << 2) | ((m & 4) << 3);
	}

	// MIN_MAX_SS / MIN_MAX_PS: the floats compared as sign-magnitude numbers.
	inline __attribute__((always_inline)) s32 VuKey(u32 b) { return static_cast<s32>(b ^ (static_cast<u32>(static_cast<s32>(b) >> 31) >> 1)); }
	inline __attribute__((always_inline)) u32 VuMin(u32 a, u32 b) { return VuKey(a) < VuKey(b) ? a : b; }
	inline __attribute__((always_inline)) u32 VuMax(u32 a, u32 b) { return VuKey(a) > VuKey(b) ? a : b; }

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
		u8 path[340];
	};

	// 266: the second pass's code, by its FNV-1a hash (from the dumps of 2026-12-04: herramientas/de-las-sesiones/2026-12-11).
	constexpr u32 kClipA0 = 0x1410, kClipA1 = 0x14f0, kClipB0 = 0x16e8, kClipB1 = 0x1818;
	constexpr u64 kClipHashA = 0x4bf3a96a8767e122ull, kClipHashB = 0x6c1a339f482a6796ull;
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
	template <bool CLAMP>
	bool Prep(const VURegs& vu, u32 top, bool clip_ok, Plan& pl, Result& r)
	{
		const u8* const mem = vu.Mem;
		const auto qw = [mem](u32 a) -> const u8* { return mem + (a & 0x3ff) * 16; };
		const auto ld = [&qw](u32 a) -> __m128 { return _mm_loadu_ps(reinterpret_cast<const float*>(qw(a))); };

		// XTOP vi4; ILWR.x vi3, (vi4); ILWR.w vi6, (vi4); IAND vi3, 0x7fff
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
		if (clip_ok)
		{
			clip_mem = !Overlap(vi11, 3 * n + 5, 1000, 18) && !Overlap(vi6, 3 * n + 1, 1000, 18);
			std::memcpy(&z1011, qw(1011) + 8, 2);
		}
		const __m128 c1 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[1].F)), c2 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[2].F));
		const __m128 c3 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[3].F)), c4 = Clamp<CLAMP>(_mm_loadu_ps(vu.VF[4].F));
		const auto slot_xy = [&](u32 j) -> __m128 {
			const __m128 v23 = Xform(c1, c2, c3, c4, w1, ld(vi11 + 1 + 3 * j), nullptr);
			u32 df = 0;
			const u32 qj = Div<CLAMP>(LaneU<3>(vf0), LaneU<3>(v23), &df);
			return Itof12(Ftoi4(_mm_mul_ps(Clamp<CLAMP>(v23), _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(qj))))));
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
						// with the SQ's 2-cycle wait for the MFIR.w vf27 in IBGEZ's delay slot (the 236 counted 26: +2 on the PS4)
						cyc_extra += 10;
					}
					else
					{
						u32 j = 0;
						while (j < 5 && (hist & k_cull[j]) != k_cull[j])
							j++;
						if (j == 5)
						{
							// vi8++: the clip routine. 266: 0x1398 ISW.w vi2, -3(vi5) marks output vertex k - 1 and 0x13a0 counts it (two
							// cycles past test 4's delay slot). The second pass will check it: 1011.z and the flag this pass's ISW leaves
							// (hist & 0x020820) send it to the real clipper; then the winding of output vertices k - 3, k - 2, k - 1
							// (0x1738-0x17f8: the cross product's sign against the parity of k).
							if (!clip_ok)
							{
								r.reason = kClip;
								return false;
							}
							if (!clip_mem)
							{
								r.reason = kClipCode;
								return false;
							}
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
		if (marks)
			cyc_extra += 16 + 8 * n + 34 * marks;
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
		const u32 vf0w = LaneU<3>(vf0), vf0x = LaneU<0>(vf0);
		const u32 i_reg = 0x437f0000; // LOI 255

		// MR32.w vf29, vf17
		const __m128 vf29 = SetW(in.vf29, LaneU<0>(vf17));
		const __m128 vf29w = Bcast(vf29, 3);
		// MULA.w ACC, vf17, vf0 (ACC.w only)
		const __m128 accw = _mm_mul_ss(Bcast(vf17, 3), w1);

		// LQI vf26, (vi4++); SQI vf26, (vi5++)
		__m128 vf26 = ld(vi11);
		st(vi6, vf26);
		u16 vi4 = static_cast<u16>(vi11 + 1), vi5 = static_cast<u16>(vi6 + 1);
		u16 vi3 = static_cast<u16>(n), vi10 = 2;

		// The prologue: vertex 0.
		__m128 vf18 = ld(vi4), vf21 = ld(vi4 + 1), vf20 = ld(vi4 + 2);
		__m128 vf23 = Xform(m1, m2, m3, m4, w1, vf18, nullptr);
		__m128 vf25 = Itof12(vf21);
		u32 div_flag = 0;
		u32 q = Div<CLAMP>(vf0w, LaneU<3>(vf23), &div_flag);
		u32 div_or = div_flag; // 237: every DIV's sticky IS/DS (mVUdivSet ORs divFlag into the status flag)
		st(vi4 + 1, vf25);
		__m128 vf24 = Itof0(vf20);
		vi4 = static_cast<u16>(vi4 + 3);
		vf25 = _mm_castsi128_ps(_mm_insert_epi32(_mm_insert_epi32(_mm_castps_si128(vf25), static_cast<int>(vf0w), 2), static_cast<int>(vf0x), 3));
		st(vi4 - 1, vf24);
		__m128 vq = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(q)));
		vf26 = _mm_blend_ps(_mm_mul_ps(Clamp<CLAMP>(vf23), vq), vf26, 0x8); // MULq.xyz
		__m128 vf25q = _mm_mul_ps(Clamp<CLAMP>(vf25), vq);
		vf25 = _mm_blend_ps(vf25q, vf25, 0x8);
		vf18 = ld(vi4);
		__m128 vf27 = _mm_setzero_ps(); // written by FTOI4 in every pass before it's read (n >= 1)

		for (u32 k = 1; k <= n; k++)
		{
			// MADDq.w vf26, vf29, Q | LQ vf21, 1(vi4)
			vf26 = _mm_blend_ps(vf26, Bcast(_mm_add_ss(_mm_mul_ss(vf29w, vq), accw), 0), 0x8);
			vf21 = ld(vi4 + 1);
			// MULAx..MADDw vf23 (M1) | SQ vf20, 1(vi5); vi10--; FCAND (0 on this path); LQ vf20, 2(vi4)
			st(vi5 + 1, vf20);
			vf23 = Xform(m1, m2, m3, m4, w1, vf18, nullptr);
			vi10 = static_cast<u16>(vi10 - 1);
			vf20 = ld(vi4 + 2);
			// MINIi.w vf26, vf26, I | SQ vf25, 0(vi5)
			vf26 = SetW(vf26, VuMin(LaneU<3>(vf26), i_reg));
			st(vi5, vf25);
			// ITOF12 vf25, vf21 | vi5 += 3; vi4 += 3
			vf25 = Itof12(vf21);
			vi5 = static_cast<u16>(vi5 + 3);
			vi4 = static_cast<u16>(vi4 + 3);
			// ITOF0 vf24, vf20 | DIV Q, vf0.w, vf23.w
			vf24 = Itof0(vf20);
			const u32 q_next = Div<CLAMP>(vf0w, LaneU<3>(vf23), &div_flag);
			div_or |= div_flag;
			// MAXx.w vf26, vf26, vf0.x | vi3--
			vf26 = SetW(vf26, VuMax(LaneU<3>(vf26), vf0x));
			vi3 = static_cast<u16>(vi3 - 1);
			// SQ vf25, -2(vi4); MR32.zw vf25, vf0; SQ vf24, -1(vi4)
			st(vi4 - 2, vf25);
			vf25 = _mm_castsi128_ps(_mm_insert_epi32(_mm_insert_epi32(_mm_castps_si128(vf25), static_cast<int>(vf0w), 2), static_cast<int>(vf0x), 3));
			st(vi4 - 1, vf24);
			// FTOI4 vf27, vf26 | IBNE vi1 -> 0x12e8; MULA.w | LQ vf18, 0(vi4)
			vf27 = Ftoi4(vf26);
			vf18 = ld(vi4);
			if (const u32 p = path[k])
			{
				// MTIR vi9, vf27.w; FCAND vi1, 0x020820; ISW.w vi1, -6(vi4); IOR vi9, vi9, vi2; IBGEZ vi10; MFIR.w vf27, vi9;
				// FCOR vi1, ... (the culling test that hit sets vi1 to 1)
				const u32 a = p >> 7;
				std::memcpy(qw(static_cast<u32>(vi4) - 6) + 12, &a, 4);
				vi9 = static_cast<u16>(LaneU<3>(vf27) | 0x8000);
				vf27 = SetW(vf27, static_cast<u32>(static_cast<s32>(static_cast<s16>(vi9))));
				// 266: path 7, through every FCOR test (vi1 0 after the last), then ISW.w vi2, -3(vi5) and vi8++ (Plan::marks)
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
			// WAITQ; MULq.xyz vf26, vf23, Q; MULq.xyz vf25, vf25, Q; CLIP | SQ vf27, -1(vi5)
			q = q_next;
			vq = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(q)));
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
		o.q = q;
		o.div_last = div_flag;
		o.div_or = div_or;
		o.vi1 = vi1;
		o.vi3 = vi3;
		o.vi4 = vi4;
		o.vi5 = vi5;
		o.vi9 = vi9;
		o.vi10 = vi10;
		// The MAC flag: the last FMAC's (MULq.xyz vf25), its zero test under the VU1's MXCSR (denormals as zero).
		const u32 sign = static_cast<u32>(_mm_movemask_ps(vf25q)) & 7;
		const u32 zero = static_cast<u32>(_mm_movemask_ps(_mm_cmpeq_ps(vf25q, _mm_setzero_ps()))) & 7;
		const auto flip3 = [](u32 b) { return ((b & 1) << 3) | ((b & 2) << 1) | ((b & 4) >> 1); }; // x y z -> bits 3 2 1
		o.mac = (flip3(sign) << 4) | flip3(zero);
	}

	// B -> 0x13b8: ISW.y vi6, ISW.z vi8, ISW.w vi14 at 1017 (ILW reads them back: the same values).
	// 266: vi8 is the marks' count, and with marks the second pass's ISW.x vi3, 1017(vi0) writes the count there too.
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

	// 266: the second pass (0x1410-0x14d8 with 0x16e8-0x1818) over what Main wrote: LQ vf5-vf8 from 1004-1007; ILWR.x vi3, (vi11);
	// vi5 = vi6 + 1; vi4 = vi11 + 1; vi9 = 0x7fff; ISW.x vi3, 1017; then for each output vertex ILWR.w vi1, (vi5), and the marked
	// ones (vi1 == vi2) checked: ILW.z vi10, 1011; ILW.w vi11, -3(vi4); LQ vf30, -7(vi5); LQ vf23, -4(vi5); LQ vf31, -1(vi5); ITOF12
	// of the three; SUB.xy vf26, vf23, vf30; SUB.xy vf27, vf31, vf23; ILW.x vi10, 1017; vi9 = 2; MULAy.x ACC, vf26, vf27.y; vi12 = 1;
	// MSUBy.x vf23, vf27, vf26.y; ISUB vi10, vi10, vi3; FSAND vi1, 0x002 (the MSUB's sign, 4 cycles on); IAND vi11, vi10, vi12.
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
		if (c) // 266: the second pass (Clip); 0x14b0: LQ vf5-vf8 from 1000-1003 again; vi14 back from 1017 at 0x13e8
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

		// The MAC flag is the last FMAC's; the status flag keeps its sticky bits and takes that FMAC's zero/sign (microVU clears O/U),
		// the last DIV's I/D and every DIV's IS/DS (237: the 236 kept the incoming I/D). 266: with marks, the last MSUBy.x's.
		const u32 mac = c ? c->mac : o.mac;
		vu.VI[REG_MAC_FLAG].UL = mac;
		const u32 sf_in = vu.micro_statusflags[0];
		const u32 sf = (sf_in & 0xfff00000u) | (o.div_last & 0x000c0000u) | (o.div_or & 0x03000000u) | (sf_in & 0xff) | (mac & 0xff) |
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

	// The whole run here, in the program's order.
	template <bool CLAMP>
	bool Run05b0(VURegs& vu, u32 top, bool do_kick, bool clip_ok, Result& r)
	{
		Plan pl;
		if (!Prep<CLAMP>(vu, top, clip_ok, pl, r))
			return false;
		In in;
		LoadIn(vu, in);
		Out o;
		Main<CLAMP>(vu.Mem, in, pl, o);
		Write1017(vu.Mem, pl.vi6, pl.marks, pl.n);
		// 266: the second pass (its registers; it writes no memory but 1017.x), before the XGKICK as in the program.
		ClipOut c;
		r.clip_bad = pl.marks != 0 && !Clip(vu.Mem, pl, o, c);
		if (do_kick)
			mVU_XGKICK_(pl.vi6);
		Apply(vu, pl, o, pl.marks && !r.clip_bad ? &c : nullptr);
		Mark(vu, pl);
		r.kick_vi = pl.vi6;
		r.div_flag = o.div_last;
		return true;
	}
	bool RunHand(VURegs& vu, u32 top, bool do_kick, bool clip_ok, Result& r)
	{
		if (CHECK_VU_EXTRA_OVERFLOW(1) || CHECK_VU_SIGN_OVERFLOW(1) || EmuConfig.Gamefixes.IbitHack || EmuConfig.Gamefixes.XgKickHack)
		{
			r.reason = kConfig;
			r.n = 0;
			return false;
		}
		const u32 csr = _mm_getcsr();
		_mm_setcsr(EmuConfig.Cpu.VU1FPCR.bitmask);
		const bool done = CHECK_VU_OVERFLOW(1) ? Run05b0<true>(vu, top, do_kick, clip_ok, r) : Run05b0<false>(vu, top, do_kick, clip_ok, r);
		_mm_setcsr(csr);
		return done;
	}

	// 236: the code is compared again only after microcode reaches VU1 (recMicroVU1::Clear / Reset bump the counter, on the VU
	// thread or with it stopped), and once every 65,536 runs anyway. The 235 compared 568 bytes every run: 1.7 % of the VU thread.
	u32 s_code_gen = ~0u;
	bool s_code_ok = false;
	u32 s_code_runs = 0;

	bool CodeMatches()
	{
		const u32 gen = g_forja_vu1_micro_gen.load(std::memory_order_relaxed);
		if (gen == s_code_gen && (++s_code_runs & 0xffff) != 0)
			return s_code_ok;
		s_code_gen = gen;
		s_code_ok = true;
		for (const ForjaVU1ManoTrozo& t : s_forja_05b0_code) // 1.09: by their FNV-1a hashes (ForjaVU1Mano05b0.h)
			if (Fnv1a(VU1.Micro + t.addr, t.size) != t.hash)
			{
				s_code_ok = false;
				break;
			}
		return s_code_ok;
	}

	// 266: the second pass's code, checked the same way (its hashes, after microcode reaches VU1, and every 65,536 runs).
	u32 s_clip_code_gen = ~0u, s_clip_code_runs = 0;
	bool s_clip_code_ok = false;

	bool ClipCodeMatches()
	{
		const u32 gen = g_forja_vu1_micro_gen.load(std::memory_order_relaxed);
		if (gen == s_clip_code_gen && (++s_clip_code_runs & 0xffff) != 0)
			return s_clip_code_ok;
		s_clip_code_gen = gen;
		s_clip_code_ok = Fnv1a(VU1.Micro + kClipA0, kClipA1 - kClipA0) == kClipHashA && Fnv1a(VU1.Micro + kClipB0, kClipB1 - kClipB0) == kClipHashB;
		return s_clip_code_ok;
	}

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
	};
	Stats s_st{};
	alignas(64) VURegs s_copy;
	alignas(64) u8 s_mem[0x4000];
	u32 s_pick = 0x9e3779b9u;
	u32 s_logged_bad = 0;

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

		bool any = false;
		for (int f = 0; f < fFields; f++)
			if (field_bad[f])
			{
				s.bad_fields[f]++;
				any = true;
			}
		if (any) // 266: a run with marks counts against "Recorte a mano" only
		{
			if (r.marks)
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
} // namespace

bool ForjaVU1Mano(u32 run_cycles, u32 top)
{
	Stats& s = s_st;
	const int mode = g_forja_vu1_mano.load(std::memory_order_relaxed);
	s.runs++;
	if ((s.runs & ((1u << 20) - 1)) == 0)
		Report(mode);
	if (s.off || !CodeMatches())
	{
		if (!s.off)
			s.other_code++;
		return false;
	}
	s_pick = s_pick * 1664525u + 1013904223u;
	const bool check = mode == 1 ? (s_pick >> 26) == 0 : (!s.armed || (s_pick >> 24) == 0);
	// 266, "Recorte a mano": on (1), or on side B of "Copia A/B" (2); its code as known; not turned off by a mismatch. Compared runs try
	// it always; the others only once 64 compared runs with marks came out clean.
	const int rc = g_forja_vu1_mano_recorte.load(std::memory_order_relaxed);
	const bool clip_side = rc == 1 || (rc == 2 && g_forja_copia_ab.load(std::memory_order_relaxed) == 1);
	const bool clip_on = clip_side && !s.clip_off && ClipCodeMatches();
	Result r{};
	if (check)
	{
		std::memcpy(&s_copy, &VU1, sizeof(VURegs));
		std::memcpy(s_mem, VU1.Mem, sizeof(s_mem));
		s_copy.Mem = s_mem;
		const u64 t0 = __builtin_ia32_rdtsc();
		const bool done = RunHand(s_copy, top, false, clip_on, r);
		const u64 t1 = __builtin_ia32_rdtsc();
		if (!done)
		{
			s.reasons[r.reason]++;
			s.mvu++;
			return false;
		}
		CpuVU1->Execute(run_cycles);
		const u64 t2 = __builtin_ia32_rdtsc();
		s.mvu++;
		bool good = Compare(r, top, ForjaVU1ManoKickVI());
		if (r.marks)
		{
			s.clip_checked++;
			s.clip_ticks_hand += t1 - t0;
			s.clip_ticks_mvu += t2 - t1;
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
			s.ticks_hand += t1 - t0;
			s.ticks_mvu += t2 - t1;
			s.ticks_n++;
		}
		if (!good && mode == 2)
		{
			if (r.marks) // 266: only "Recorte a mano" goes; the rest stays by hand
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
		else if (mode == 2 && r.marks && !s.clip_armed && !s.clip_off && s.clip_checked >= 64 && s.clip_bad == 0 && s.clip_wrong == 0)
		{
			s.clip_armed = true;
			printf("[vu1amano] recorte a mano: 64 corridas con marcados comparadas sin diferencias que importen: desde ahora a mano\n");
			Report(mode);
		}
		return true;
	}
	if (mode != 2 || !s.armed)
		return false;
	if (!RunHand(VU1, top, true, clip_on && s.clip_armed, r))
	{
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
	if (r.marks) // 266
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
	return true;
}
