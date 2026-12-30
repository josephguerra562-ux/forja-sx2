// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

// 362 in the app, "VU1 a mano (Shadow)": what ForjaVU1ManoShadow.cpp (the comparing, arming and counting) and the files with the
// programs (ForjaVU1ManoShadowA.cpp and ForjaVU1ManoShadowB.cpp, one group each, and since the 479 ForjaVU1ManoNfs.cpp, Need for Speed
// Most Wanted's) share. Only those include it.
//
// A program by hand is a Program in its group's table: where it starts, the hashes of the microcode it knows and a function that does the
// whole run on the VURegs and memory it's given (VU1's, or a copy inside a comparison: never touch VU1 itself). The rest is done for it.

#include "Common.h"
#include "VU.h"
#include "VUmicro.h"
#include "ForjaVerticesHechos.h"

#include <immintrin.h>
#include <atomic>
#include <cstring>

#pragma clang fp contract(off)

#define FORJA_HOT inline __attribute__((always_inline))

extern void mVU_XGKICK_(u32 addr); // pcsx2/x86/microVU_Lower.inl

namespace ForjaShadow
{
	// Microcode, by its FNV-1a hash (64 bits, a byte at a time): the game's bytes stay on the PC.
	struct Chunk
	{
		u32 addr, size; // bytes, multiples of 8
		u64 hash;
	};

	// Why a run is left to microVU (told by reason in the log).
	enum Reason : u32
	{
		kCount, // a count of nothing, or more than fits
		kPlace, // the input and the output overlap, or go round the memory's end
		kPath, // a branch of the program this doesn't do
		kNumbers, // numbers it doesn't take (an infinity, a NaN...)
		kState, // the registers aren't as the program before left them (the clip flag's copies...)
		kConfig, // the frame's: extra VU clamping, the I-bit or XGKICK gamefix, another rounding
		kReasons
	};

	// The XGKICKs of a run, in order: the packet's address and contents as the GIF walks them.
	struct KickLog
	{
		u32 n;
		u64 each[24]; // the first ones, to say which differs
		u64 all; // all of them
		u64 quiet; // the same with every NaN alike (575 in the app)
		static constexpr u32 kNans = 512;
		u32 nans; // how many NaNs went out, and which, in order: with the same quiet, each one is in the same place as the other log's
		u32 nan[kNans];
		u64 more; // the ones that don't fit
		void Clear()
		{
			n = nans = 0;
			all = quiet = more = 0;
		}
	};
	void NoteKick(KickLog& log, const u8* mem, u32 addr);
	void NoteDirect(KickLog& log, const u8* packet, u32 addr); // 580 in the app: the same of a packet that isn't in the VU1's memory

	// What the program calls where it has an XGKICK, once everything it wrote before is in memory. addr: the VI, in qwords.
	struct Kicker
	{
		const u8* mem;
		bool live; // on VU1: sent; inside a comparison only noted
		KickLog* log;
		FORJA_HOT void operator()(u32 addr) const
		{
			if (log) [[unlikely]]
				NoteKick(*log, mem, addr);
			if (live)
				mVU_XGKICK_(addr);
		}

		// 580 in the app, "VU1 directo": a program that knows its packets' sizes before it draws writes them, besides in the VU1's memory, where
		// they go to the GS from (PATH1's buffer): without the walk of the tags and without the copy, whose lines are always out of the caches.
		// Reserve: a place for bytes of packets, all of them up to an EOP, one after another; null: as always, with an XGKICK for each one. Up to
		// kSpare more may be written after them (the last vertices, done by fours). Then Sent for each packet, with its XGKICK's VI, and Commit.
		// Only for packets without registers that Gif_HandlerAD_MTVU looks at. Nothing else may be sent in between.
		static constexpr u32 kSpare = 192;
		u8* Reserve(u32 bytes) const;
		FORJA_HOT void Sent(const u8* packet, u32 addr) const
		{
			if (log) [[unlikely]]
				NoteDirect(*log, packet, addr);
		}
		void Commit(u32 bytes, u32 packets) const;
		// 585 in the app: with a place, whether that many strips go in it with their vertices made for the GS (ForjaVerticesHechos.h).
		bool Made(u32 pieces) const;
	};
	extern std::atomic<int> g_directo; // 0: no; 1: yes; 2: yes, and the lines asked from memory kAhead before they're written
	extern std::atomic<int> g_columnas; // 583 in the app: the screen's columns by hand (ForjaVU1ManoBf.cpp); 0, microVU's
	constexpr u32 kAhead = 512;

	constexpr u32 kNotes = 8;
	struct Run
	{
		u32 top, itop; // XTOP, XITOP
		u32 kick_vi; // out: the last XGKICK's VI (comes with the last run's: leave it if there's none)
		u32 div_flag; // out: DivFlag() of the last DIV, SQRT or RSQRT (the same)
		u32 reason; // out, when it returns false
		u32 notes[kNotes]; // out: what the program wants added up in the log (Program::notes says what they are); they come at 0
	};

	// The whole run: memory, every XGKICK in its place, VF, VI, ACC, Q (and pending_q), P, I, the clip flag (VI[REG_CLIP_FLAG] and its
	// four copies), TPC and vu.cycle, as microVU leaves them. Under the VU1's MXCSR if the Program says so. false: nothing written, and the
	// run goes to microVU whole.
	typedef bool (*RunFn)(VURegs& vu, const Kicker& kick, Run& r);

	struct Program
	{
		u32 start; // MSCAL's address, in bytes. The same one may be there more than once, with other microcode (they are looked at in order)
		const char* name; // for the log
		const Chunk* chunks; // all the microcode the run goes through
		u32 count;
		bool fpu; // it has arithmetic: run under the VU1's MXCSR
		RunFn run;
		const char* notes[kNotes]; // for the log; null: not used
		// 479 in the app. true: of the registers, only these are left as microVU leaves them (a bit each), and only they are compared. For a
		// microcode whose programs (all of them inside the chunks) write every other one before they read it; Q, P, I, R, ACC and the flags too.
		bool only_live;
		u32 live_vf, live_vi;
		bool no_clamps; // 481 in the app. true: it doesn't know the VU1 clamps (CHECK_VU_OVERFLOW(1)): with them on, microVU's
	};

	// The groups' tables (they stay as they are for the whole session).
	const Program* ProgramsA(u32& count); // ForjaVU1ManoShadowA.cpp
	const Program* ProgramsB(u32& count); // ForjaVU1ManoShadowB.cpp
	const Program* ProgramsC(u32& count); // ForjaVU1ManoNfs.cpp (479 in the app)
	const Program* ProgramsD(u32& count); // ForjaVU1ManoGta.cpp (481 in the app)
	const Program* ProgramsE(u32& count); // ForjaVU1ManoBf.cpp (572 in the app)
	constexpr u32 kMostPrograms = 80, kMostCode = 0x10000; // in all: programs, and bytes of their chunks

	// ---- The arithmetic, operation by operation as microVU does it (from ForjaVU1Mano.cpp and ForjaVU1Mano2120.cpp, compared on the PS4).

	alignas(16) constexpr u32 k_max[4] = {0x7f7fffff, 0x7f7fffff, 0x7f7fffff, 0x7f7fffff};
	alignas(16) constexpr u32 k_min[4] = {0xff7fffff, 0xff7fffff, 0xff7fffff, 0xff7fffff};
	alignas(16) constexpr u32 k_abs[4] = {0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff};
	alignas(16) constexpr u32 k_sign[4] = {0x80000000, 0x80000000, 0x80000000, 0x80000000};
	alignas(16) constexpr u32 k_xyz[4] = {0xffffffff, 0xffffffff, 0xffffffff, 0};

	FORJA_HOT __m128 Bits(const u32 (&v)[4]) { return _mm_load_ps(reinterpret_cast<const float*>(v)); }
	FORJA_HOT __m128i AsI(__m128 v) { return _mm_castps_si128(v); }
	FORJA_HOT __m128 AsF(__m128i v) { return _mm_castsi128_ps(v); }
	// A qword of the VU1's memory (its 1024 go round).
	FORJA_HOT __m128 Ld(const u8* mem, u32 qw) { return _mm_load_ps(reinterpret_cast<const float*>(mem + (qw & 0x3ff) * 16)); }
	FORJA_HOT void St(u8* mem, u32 qw, __m128 v) { _mm_store_ps(reinterpret_cast<float*>(mem + (qw & 0x3ff) * 16), v); }
	// A register, whole, of the VURegs (VF[n].F, ACC.F).
	FORJA_HOT __m128 Reg(const VECTOR& v) { return _mm_loadu_ps(v.F); }
	FORJA_HOT void SetReg(VECTOR& v, __m128 x) { _mm_storeu_ps(v.F, x); }
	// ILW and ISW's 16 bits (ISW writes the lane's 32: the VI's, zero extended).
	FORJA_HOT u16 LdVI(const u8* mem, u32 qw, u32 lane)
	{
		u16 v;
		std::memcpy(&v, mem + (qw & 0x3ff) * 16 + lane * 4, 2);
		return v;
	}
	FORJA_HOT void StVI(u8* mem, u32 qw, u32 lane, u16 vi)
	{
		const u32 v = vi;
		std::memcpy(mem + (qw & 0x3ff) * 16 + lane * 4, &v, 4);
	}

	template <int L>
	FORJA_HOT __m128 All(__m128 v)
	{
		return _mm_shuffle_ps(v, v, L * 0x55);
	}
	FORJA_HOT u32 LaneU(__m128 v) { return static_cast<u32>(_mm_cvtsi128_si32(AsI(v))); }
	FORJA_HOT __m128 SplatU(u32 v) { return AsF(_mm_set1_epi32(static_cast<int>(v))); }

	// mVUclamp1 on an operand, if the game runs with microVU's clamps (limits = CHECK_VU_OVERFLOW(1); "VU1 rápido", the factory setting,
	// takes them off, and that's how Shadow of the Colossus runs). Which operands: MULx/y/z/w, MULi and MULq the first one, and the second
	// too if the destination is xyzw; SUB (all of its forms) both, only if it's xyzw; MULAx/y/z the first, MULAw the first (and the second if
	// it's xyzw); MADDx/y/z/w and MADDAx/y/z/w the first; ADD, MADD, MSUB, MADDq and MULA without a lane, MAX and MINI none; never I; DIV's
	// quotient, but not when the numerator is vf0.w.
	FORJA_HOT __m128 Limit(__m128 v) { return _mm_max_ps(_mm_min_ps(v, Bits(k_max)), Bits(k_min)); }
	FORJA_HOT __m128 Cl(__m128 v, bool limits) { return limits ? Limit(v) : v; }

	// a + b and a * b with the operands in microVU's order: with two NaNs SSE keeps the first one's bits, and the compiler (and the
	// assembler, to save a byte, unless told {vex3}) turns the intrinsics' operands around as it likes. MADD is AddO(product, ACC), MADDA
	// AddO(ACC, product), the product MulO(Fs, Ft).
	FORJA_HOT __m128 AddO(__m128 a, __m128 b)
	{
		__m128 r;
		__asm__("%{vex3%} vaddps %2, %1, %0" : "=x"(r) : "x"(a), "x"(b));
		return r;
	}
	FORJA_HOT __m128 MulO(__m128 a, __m128 b)
	{
		__m128 r;
		__asm__("%{vex3%} vmulps %2, %1, %0" : "=x"(r) : "x"(a), "x"(b));
		return r;
	}

	// The point by the matrix, a column at a time; the last column by w (vf0.w in the four lanes, or p.w). acc: the accumulator left.
	FORJA_HOT __m128 Xform(__m128 c0, __m128 c1, __m128 c2, __m128 c3, __m128 p, __m128 w, __m128* acc_out = nullptr)
	{
		__m128 acc = MulO(c0, All<0>(p));
		acc = AddO(acc, MulO(c1, All<1>(p)));
		acc = AddO(acc, MulO(c2, All<2>(p)));
		if (acc_out)
			*acc_out = acc;
		return AddO(MulO(c3, w), acc);
	}

	// CLIPw.xyz v, w.w (w: the number in the four lanes): +x -x +y -y +z -z in bits 0-5; the flag is (flag << 6 | these) & 0xffffff.
	FORJA_HOT u32 ClipBits(__m128 v, __m128 w)
	{
		const __m128i fs = AsI(v);
		__m128i t1 = _mm_and_si128(fs, _mm_set1_epi32(0x7f800000));
		t1 = _mm_andnot_si128(_mm_cmpeq_epi32(t1, _mm_setzero_si128()), fs); // denormals (and zeros) as +0
		const __m128i ft = AsI(_mm_and_ps(w, Bits(k_abs)));
		const __m128i neg = _mm_xor_si128(t1, _mm_set1_epi32(static_cast<int>(0x80000000u)));
		const __m128 p = AsF(_mm_cmpgt_epi32(t1, ft)), m = AsF(_mm_cmpgt_epi32(neg, ft));
		return static_cast<u32>(_mm_movemask_ps(_mm_unpacklo_ps(p, m))) | ((static_cast<u32>(_mm_movemask_ps(_mm_unpackhi_ps(p, m))) & 3) << 4);
	}

	// MAX and MINI of any two numbers: by sign and magnitude.
	FORJA_HOT __m128 MaxAny(__m128 fa, __m128 fb)
	{
		const __m128i a = AsI(fa), b = AsI(fb);
		return AsF(_mm_blendv_epi8(_mm_max_epi32(a, b), _mm_min_epi32(a, b), _mm_srai_epi32(_mm_and_si128(a, b), 31)));
	}
	FORJA_HOT __m128 MinAny(__m128 fa, __m128 fb)
	{
		const __m128i a = AsI(fa), b = AsI(fb);
		return AsF(_mm_blendv_epi8(_mm_min_epi32(a, b), _mm_max_epi32(a, b), _mm_srai_epi32(_mm_and_si128(a, b), 31)));
	}

	// ITOF0 and ITOF12; FTOI0 and FTOI4 (cvttps2dq, the lanes over 0x4effffff turned to 0x7fffffff). The integers come and go as __m128.
	FORJA_HOT __m128 Itof0(__m128 v) { return _mm_cvtepi32_ps(AsI(v)); }
	FORJA_HOT __m128 Itof12(__m128 v) { return _mm_mul_ps(_mm_cvtepi32_ps(AsI(v)), _mm_set1_ps(0.000244140625f)); }
	FORJA_HOT __m128 Ftoi0(__m128 v) { return AsF(_mm_xor_si128(_mm_cvttps_epi32(v), _mm_cmpgt_epi32(AsI(v), _mm_set1_epi32(0x4effffff)))); }
	FORJA_HOT __m128 Ftoi4(__m128 v) { return Ftoi0(_mm_mul_ps(v, _mm_set1_ps(16.0f))); }

	// What DIV leaves in microVU's divFlag: by zero, 0 / 0 or neither (microVU_Misc.h's divD and divI). By zero (denormals are zero) the
	// quotient is +-FLT_MAX with the two signs, with the clamps or without them.
	FORJA_HOT u32 DivFlag(u32 num, u32 den) { return (den & 0x7f800000) ? 0 : (num & 0x7f800000) ? 0x2080000 : 0x1040000; }
	// DIV Q, one, den for the four lanes at once, one being vf0.w (its quotient isn't clamped).
	FORJA_HOT __m128 DivOne(__m128 one, __m128 den)
	{
		const __m128 zero = _mm_cmpeq_ps(den, _mm_setzero_ps());
		const __m128 q = _mm_div_ps(one, den);
		return _mm_blendv_ps(q, _mm_or_ps(_mm_and_ps(den, Bits(k_sign)), Bits(k_max)), zero);
	}
} // namespace ForjaShadow
