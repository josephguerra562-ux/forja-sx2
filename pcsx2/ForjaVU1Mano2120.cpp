// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 347 in the app, "VU1 a mano (Bully)" ([Forja] VU1ManoBully: 0 off, 1 compared with microVU, 2 used once 256 comparisons came out clean,
// 3 the same on side B of "Copia A/B" only). Bully's hottest VU1 microcode by hand: the draw that MSCAL 0x2120 starts (74 % of the VU1's
// program time in the heavy place, ~30,000 runs a second of ~4,000 cycles) and the one its own 0x0000 starts, which is the same after a
// prologue that loads the matrix. The model is ForjaVU1Mano.cpp (Shadow of the Colossus's 0x05b0); nothing in there changes.
//
// The program, from dumps kept on the PC (the plan and the bench: herramientas/de-las-sesiones/2026-12-22/vu1_bully in the lab):
// - Input at TOP (0 or 0xe0): ITOP vertices of 4 qwords, a triangle strip: position, texture, RGBA and a second RGBA, all integers.
//   Constants at 973-1023.
// - 0x0148: three loops of 4 vertices a turn: position and texture to float and / 128 (the texture plus 974.xy); the two colours mixed by
//   973.x and times the light (976 * 1020.x); topped at 255 and times 1019. All written back over the input. Then JR to the draw 1023.y
//   says (the prologue put it there): 0x0b30 the clipped strip, 0x08a0 the plain one.
// - 0x0b30: a triangle at a time, the next vertex transformed and four CLIPs. Nothing out: its vertex goes to a list at 0x322. Something
//   out: Sutherland-Hodgman with barycentric weights against near, far, -y, +y, -x, +x in a scratch at the output buffer, and what is left
//   goes to the list as a zigzag strip. The list is turned into a GIF packet (1/w, fog, FTOI4) and XGKICKed at 30 vertices and at the end.
// - 0x08a0: every vertex transformed and written to the packet; one XGKICK.
//
// What makes it fast here:
// - In the dumps' geometry 70 % of the clipped strip's triangles have the three vertices outside the first plane any of them touches, and
//   the program still walks their three edges (56 to 88 cycles each, 44 % of all of its cycles) to end with nothing. With u and i the OR and
//   the AND of the three clip codes, that is 2 * i > u: 16 triangles are told apart at once, and their cycles added up from a table. What
//   they leave in memory and registers depends on the last ones only: worked out before something reads it, and at the end (Settle).
// - The three loops go in one pass, with the transforms and the clip codes of 4 vertices at a time; so do the packets' divisions.
// - The rest of the triangles go as in the program, edge by edge, without its dead work.
// Nothing is approximate: the arithmetic is microVU's, in its order, under the VU1's MXCSR (towards zero, denormals as zero). The constants
// and the vertices are finite (checked, before anything is written), so with that rounding no number here can be an infinity or a NaN and
// microVU's operand clamps would change none; they are done, if the game runs with them ("VU1 rápido", the factory setting, takes them off),
// where stale data goes into the packet (the list's doubled vertices keep whatever texture and colour was there) and for the vertices past
// the end, which the program reads and leaves in registers.
//
// The runs it doesn't take (told by reason in the log): fewer than 3 vertices or more than 56, the microcode's four other draws, numbers that
// aren't finite, and the like. The comparison is Shadow's: all of the VU1's memory, VF, VI, ACC, Q, P, I, the clip flag, TPC, every
// XGKICK (address and contents, in order) and the cycles; one difference turns it off for the session. The MAC flag isn't worked out: with
// "Banderas muertas" microVU's isn't either, and nothing reads it before its own FMACs. Needs proper testing on the PS4.

#include "Common.h"
#include "VU.h"
#include "VUmicro.h"
#include "ForjaVU1Mano2120.h"

#include <immintrin.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <type_traits>
#include <utility>

#pragma clang fp contract(off)

std::atomic<int> g_forja_vu1_mano_bully{0}; // set by ps4/vm/main.cpp
extern std::atomic<int> g_forja_copia_ab; // pcsx2/MTVU.cpp ("Copia A/B"): 1 on side B
extern void (*g_forja_vu1_kick_hook)(u32 addr); // pcsx2/ForjaVU1Mano.cpp: every XGKICK of microVU's run inside a comparison
extern void ForjaVU1ManoEnd(u32 kick_vi, u32 div_flag); // pcsx2/x86/microVU.cpp (and the next ones)
extern u32 ForjaVU1ManoKickVI();
extern u32 ForjaVU1ManoDivFlag();
extern std::atomic<u32> g_forja_vu1_micro_gen; // bumped when VU1 microcode is cleared or reset
extern void mVU_XGKICK_(u32 addr);

#define FORJA_HOT inline __attribute__((always_inline))

namespace
{
	enum Reason
	{
		kCount, // fewer than 3 vertices, or more than fit
		kPlace, // TOP, or the three output buffers, aren't the program's
		kDraw, // another of the microcode's draws
		kNumbers, // a constant that isn't finite (or a stale lane)
		kState, // the clip flag's copies differ, or vi15 isn't where 0x2120 goes
		kConfig, // extra VU clamping, the I-bit or XGKICK gamefix, another rounding
		kReasons
	};
	static const char* const s_reason_names[kReasons] = {"cuenta", "sitio", "otro dibujo", "números", "estado", "ajustes"};

	enum Field
	{
		fMem,
		fVF,
		fVI,
		fACC,
		fQ,
		fP,
		fI,
		fClip,
		fTPC,
		fKick,
		fCycles,
		fFields
	};
	static const char* const s_field_names[fFields] = {"memoria", "VF", "VI", "ACC", "Q", "P", "I", "recorte", "TPC", "XGKICK", "ciclos"};

	struct Result
	{
		int reason;
		u32 n, kick_vi, kicks, div_flag;
		bool strip, start; // the clipped strip; started at 0x0000
		u32 clean, taken, cut, empty, list; // triangles: outside at once, whole, cut, cut to nothing; vertices sent to the GS
	};

	// The three output buffers (vi12, vi13, vi14 are a turn of these), the list and its limit, in qwords.
	constexpr u32 kStripBuffers[3] = {0x1c0, 0x236, 0x2ac};
	constexpr u32 kPlainBuffers[3] = {0x1c0, 0x26d, 0x31a};
	constexpr u32 kList = 0x322, kListFull = 0x37c;
	constexpr u32 kMost = 56;

	alignas(16) const u32 k_max[4] = {0x7f7fffff, 0x7f7fffff, 0x7f7fffff, 0x7f7fffff};
	alignas(16) const u32 k_min[4] = {0xff7fffff, 0xff7fffff, 0xff7fffff, 0xff7fffff};
	alignas(16) const u32 k_abs[4] = {0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff};
	alignas(16) const u32 k_sign[4] = {0x80000000, 0x80000000, 0x80000000, 0x80000000};
	alignas(16) const u32 k_xyz[4] = {0xffffffff, 0xffffffff, 0xffffffff, 0};
	alignas(16) const u32 k_255[4] = {0x437f0000, 0x437f0000, 0x437f0000, 0x437f0000};
	alignas(16) const u32 k_w2[4] = {0, 0, 0, 0x3f800000}; // the third vertex's weights
	// The fog's range on .w, 0 to 255, as signed integers: the other three lanes are left alone.
	alignas(16) const u32 k_fog_top[4] = {0x7fffffff, 0x7fffffff, 0x7fffffff, 0x437f0000};
	alignas(16) const u32 k_fog_bottom[4] = {0x80000000, 0x80000000, 0x80000000, 0};

	FORJA_HOT __m128 Ld(const u8* mem, u32 qw) { return _mm_load_ps(reinterpret_cast<const float*>(mem + qw * 16)); }
	FORJA_HOT void St(u8* mem, u32 qw, __m128 v) { _mm_store_ps(reinterpret_cast<float*>(mem + qw * 16), v); }
	FORJA_HOT __m128i LdI(const u8* mem, u32 qw) { return _mm_load_si128(reinterpret_cast<const __m128i*>(mem + qw * 16)); }
	FORJA_HOT __m128 Bits(const u32 (&v)[4]) { return _mm_load_ps(reinterpret_cast<const float*>(v)); }
	FORJA_HOT __m128i BitsI(const u32 (&v)[4]) { return _mm_load_si128(reinterpret_cast<const __m128i*>(v)); }
	template <int L>
	FORJA_HOT __m128 All(__m128 v)
	{
		return _mm_shuffle_ps(v, v, L * 0x55);
	}
	FORJA_HOT __m128 Limit(__m128 v) { return _mm_max_ps(_mm_min_ps(v, Bits(k_max)), Bits(k_min)); } // mVUclamp1
	FORJA_HOT __m128 Cl(__m128 v, bool limits) { return limits ? Limit(v) : v; } // the same, if the game runs with microVU's clamps
	FORJA_HOT __m128i AsI(__m128 v) { return _mm_castps_si128(v); }
	FORJA_HOT __m128 AsF(__m128i v) { return _mm_castsi128_ps(v); }
	FORJA_HOT u32 LaneU(__m128 v) { return static_cast<u32>(_mm_cvtsi128_si32(AsI(v))); }
	FORJA_HOT __m128 SplatU(u32 v) { return AsF(_mm_set1_epi32(static_cast<int>(v))); }
	FORJA_HOT int Neg(__m128 v) { return _mm_movemask_ps(v) & 1; }

	// a + b and a * b with the operands in microVU's order: with two NaNs SSE keeps the first one's bits, and the compiler turns the
	// intrinsics' operands around as it likes; so does the assembler to save a byte, unless told {vex3}. Only for the vertices past the end.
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

	// MAX and MINI of any two numbers: by sign and magnitude.
	FORJA_HOT __m128i MaxAny(__m128i a, __m128i b)
	{
		return _mm_blendv_epi8(_mm_max_epi32(a, b), _mm_min_epi32(a, b), _mm_srai_epi32(_mm_and_si128(a, b), 31));
	}
	FORJA_HOT __m128i MinAny(__m128i a, __m128i b)
	{
		return _mm_blendv_epi8(_mm_min_epi32(a, b), _mm_max_epi32(a, b), _mm_srai_epi32(_mm_and_si128(a, b), 31));
	}

	// FTOI0 and FTOI4: cvttps2dq, the lanes over 0x4effffff turned to 0x7fffffff.
	FORJA_HOT __m128i Ftoi0(__m128 v) { return _mm_xor_si128(_mm_cvttps_epi32(v), _mm_cmpgt_epi32(AsI(v), _mm_set1_epi32(0x4effffff))); }
	FORJA_HOT __m128i Ftoi4(__m128 v) { return Ftoi0(_mm_mul_ps(v, _mm_set1_ps(16.0f))); }

	// DIV Q, num, den for numbers that aren't NaN: by zero (denormals are zero) it is +-FLT_MAX with the two signs, which is what the clamp
	// makes of the infinity (microVU does it apart, with its clamps or without them); otherwise the rounding can't pass FLT_MAX.
	FORJA_HOT __m128 Quot(__m128 num, __m128 den) { return Limit(_mm_div_ps(num, den)); }
	// The same for any den (a vertex past the end); limits: with microVU's clamps, and the numerator isn't vf0 (that one's quotient isn't
	// clamped).
	FORJA_HOT u32 QuotAny(u32 num, u32 den, bool limits)
	{
		const __m128 d = AsF(_mm_cvtsi32_si128(static_cast<int>(den)));
		if (_mm_movemask_ps(_mm_cmpeq_ss(d, _mm_setzero_ps())) & 1)
			return ((num ^ den) & 0x80000000u) | 0x7f7fffffu;
		__m128 q = _mm_div_ss(AsF(_mm_cvtsi32_si128(static_cast<int>(num))), d);
		if (limits)
			q = _mm_max_ss(_mm_min_ss(q, Bits(k_max)), Bits(k_min));
		return LaneU(q);
	}

	// What DIV leaves in microVU's divFlag: divD (by zero), divI (0 / 0) or neither (microVU_Misc.h).
	FORJA_HOT u32 DivFlag(u32 num, u32 den) { return (den & 0x7f800000) ? 0 : (num & 0x7f800000) ? 0x2080000 : 0x1040000; }

	inline u64 Fnv1a(const u8* p, u32 n)
	{
		u64 h = 0xcbf29ce484222325ull;
		for (u32 i = 0; i < n; i++)
			h = (h ^ p[i]) * 0x100000001b3ull;
		return h;
	}

	// The XGKICKs of a run by hand: sent (on VU1), and noted when a comparison asks for them (as in ForjaVU1Mano.cpp).
	struct KickLog
	{
		u32 n;
		u64 each[24]; // the first ones, to say which differs
		u64 all; // all of them
	};
	inline u64 Mix(u64 h, u64 v)
	{
		h = (h ^ v) * 0x9e3779b97f4a7c15ull;
		return h ^ (h >> 29);
	}
	void NoteKick(KickLog& log, const u8* mem, u32 addr) // the packet as the GIF walks it
	{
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

	// What a run reads once (all of it before it writes anything).
	struct Batch
	{
		// The matrix by lane (x, y, w), each number in the four: m[l] + a[l] * x + b[l] * y + c[l] * z.
		__m128 m[3], a[3], b[3], c[3];
		__m128 col_a, col_b, col_c, col_m; // the same by column, for one vertex
		__m128 tz; // the transformed z: always vf31.z
		__m128 uv, mix, light, tint; // 974.xy00; 973.x x x 1; vf5; 1019
		// the clipped strip
		__m128 sx, sy, za, zb, near4, far4; // 1021.y, 1022.y, 1022.z, 1021.z, 1022.w, 1021.w
		__m128 scale; // sx sy za 0
		__m128 offset; // 0 0 zb 0
		// the packets
		__m128 centre; // the strip's: vf2.xyz + 0, and the fog's -1014.w * 1014.z
		__m128 nz; // 1014.z
		__m128 v22[4]; // the plain one's: -vf2.xyz and 1014.w * 1014.z, by lane
		__m128 fog_low, fog_high; // vf22.w and vf27.w
		__m128 stale_w[4]; // the ST's .w: vf15-vf18's
		__m128 tag; // 1018
		__m128i tail0[4], tail2[4], tail3[4]; // the 4 vertices the loops read past the end: position and both colours
		u32 n, r4, top, turns; // vertices; rounded up to 4; TOP; loop turns
		// 973.z: the positions come as integers and are stored converted (otherwise they already are floats); 973.w: the colours' three lanes
		// are 12 plus the first; 976.w: lit (otherwise the first colour goes as it is, with an alpha of 255).
		bool whole_positions, twelve, lit;
		bool limits; // microVU's operand clamps (vu1Overflow): "VU1 rápido", the factory setting, runs without them
	};

	alignas(16) const u32 k_uv_mask[4] = {0xffffffff, 0xffffffff, 0, 0};
	FORJA_HOT __m128i Over(__m128 v) { return _mm_cmpgt_epi32(_mm_and_si128(AsI(v), BitsI(k_abs)), BitsI(k_max)); } // infinities and NaNs

	// 0x0000-0x0140, the prologue of the microcode's own 0x0000: the matrix and the centre from memory. Returns the cycles.
	u32 Prologue(VURegs& vu)
	{
		u8* const mem = vu.Mem;
		const __m128 xyw = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, 0, -1));
		const __m128 size = Ld(mem, 1015), half = _mm_set1_ps(0.5f);
		const __m128 xy = Bits(k_uv_mask);
		const auto column = [&](u32 qw) -> __m128 {
			const __m128 v = Ld(mem, qw);
			return _mm_and_ps(_mm_blend_ps(_mm_mul_ps(_mm_sub_ps(v, _mm_mul_ps(All<3>(v), half)), size), v, 0x8), xyw);
		};
		_mm_storeu_ps(vu.VF[28].F, column(1008));
		_mm_storeu_ps(vu.VF[29].F, column(1009));
		_mm_storeu_ps(vu.VF[30].F, column(1010));
		_mm_storeu_ps(vu.VF[31].F, _mm_blend_ps(column(1011), size, 0x4)); // .z: 1 * 1015.z
		vu.VF[25].F[3] = _mm_cvtss_f32(_mm_mul_ss(All<3>(Ld(mem, 1011)), half)); // half of it, left there
		const __m128 centre = Ld(mem, 1016);
		_mm_storeu_ps(vu.VF[2].F, _mm_and_ps(_mm_blend_ps(centre, _mm_add_ps(centre, _mm_and_ps(Ld(mem, 1017), xy)), 0x3), Bits(k_xyz)));
		u16 flags;
		std::memcpy(&flags, mem + 1023 * 16, 2);
		const bool strip = (flags & 2) != 0;
		vu.VI[2].US[0] = flags;
		if (strip)
			vu.VI[6].US[0] = flags & 8;
		const u32 (&buffers)[3] = strip ? kStripBuffers : kPlainBuffers;
		for (int i = 0; i < 3; i++)
			vu.VI[12 + i].US[0] = static_cast<u16>(buffers[i]);
		const u32 draw = strip ? 0xb30 / 8 : 0x8a0 / 8;
		std::memcpy(mem + 1023 * 16 + 4, &draw, 4);
		return strip ? 25 : 22;
	}

	// The checks (nothing written yet: false leaves the run to microVU whole) and what the run reads once. start: from 0x0000, whose
	// prologue goes after the checks. Under the VU1's MXCSR. cyc: up to 0x0148.
	bool Prep(VURegs& vu, u32 top, u32 itop, bool start, Batch& t, Result& r, u32& cyc)
	{
		u8* const mem = vu.Mem;
		const auto no = [&r](Reason why) {
			r.reason = why;
			return false;
		};
		const u32 n = itop & 0x3ff;
		r.n = n;
		if (n < 3 || n > kMost)
			return no(kCount);
		if (top != 0 && top != 0xe0)
			return no(kPlace);
		u32 c1023[4], c973[4], c976[4];
		std::memcpy(c1023, mem + 1023 * 16, 16);
		std::memcpy(c973, mem + 973 * 16, 16);
		std::memcpy(c976, mem + 976 * 16, 16);
		if (start)
		{
			// Bit 1 the clipped strip (with bit 2 off and bit 3 on), else bit 0 the plain one.
			const u32 f = c1023[0] & 0xf;
			if ((f & 2) ? (f & 0xc) != 8 : (f & 1) == 0)
				return no(kDraw);
			r.strip = (f & 2) != 0;
		}
		else
		{
			const u32 draw = c1023[1] & 0xffff;
			if (draw != 0xb30 / 8 && draw != 0x8a0 / 8)
				return no(kDraw);
			r.strip = draw == 0xb30 / 8;
			if (vu.VI[15].US[0] != 0x148 / 8)
				return no(kState);
			const u32 (&buffers)[3] = r.strip ? kStripBuffers : kPlainBuffers;
			u32 i = 0;
			while (i < 3 && vu.VI[12].US[0] != buffers[i])
				i++;
			if (i == 3 || vu.VI[13].US[0] != buffers[(i + 1) % 3] || vu.VI[14].US[0] != buffers[(i + 2) % 3])
				return no(kPlace);
		}
		t.whole_positions = (c973[2] & 0xffff) != 0;
		t.twelve = (c973[3] & 0xffff) != 0;
		t.lit = (c976[3] & 0xffff) != 0;
		const u32 clip = vu.micro_clipflags[0];
		if (vu.micro_clipflags[1] != clip || vu.micro_clipflags[2] != clip || vu.micro_clipflags[3] != clip)
			return no(kState);

		const u32 r4 = (n + 3) & ~3u;
		t.n = n;
		t.r4 = r4;
		t.top = top;
		t.turns = r4 / 4;
		for (u32 l = 0; l < 4; l++)
		{
			t.tail0[l] = LdI(mem, top + 4 * (r4 + l));
			t.tail2[l] = LdI(mem, top + 4 * (r4 + l) + 2);
			t.tail3[l] = LdI(mem, top + 4 * (r4 + l) + 3);
		}
		const __m128 c1014 = Ld(mem, 1014), c1019 = Ld(mem, 1019), c1020 = Ld(mem, 1020), c1021 = Ld(mem, 1021), c1022 = Ld(mem, 1022);
		const __m128 c974 = Ld(mem, 974);
		__m128i bad = _mm_or_si128(Over(c1019), Over(c1020));
		bad = _mm_or_si128(bad, _mm_or_si128(Over(c1021), Over(c1022)));
		bad = _mm_or_si128(bad, Over(_mm_shuffle_ps(c1014, c1014, 0xee)));
		bad = _mm_or_si128(bad, Over(_mm_and_ps(c974, Bits(k_uv_mask))));
		bad = _mm_or_si128(bad, _mm_or_si128(Over(Ld(mem, 973)), Over(Ld(mem, 976))));
		if (start)
		{
			for (u32 i = 1008; i < 1012; i++)
				bad = _mm_or_si128(bad, Over(_mm_blend_ps(Ld(mem, i), _mm_setzero_ps(), 0x4)));
			for (u32 i = 1015; i < 1018; i++)
				bad = _mm_or_si128(bad, Over(_mm_and_ps(Ld(mem, i), Bits(k_xyz))));
		}
		if (!t.whole_positions) [[unlikely]]
			for (u32 i = 0; i < n; i++)
				bad = _mm_or_si128(bad, Over(_mm_and_ps(Ld(mem, top + 4 * i), Bits(k_xyz))));
		if (r.strip && t.lit) // the weights' x is whatever vf17.x and vf19.x hold: the last loop's MINI of two of the vertices past the end
			bad = _mm_or_si128(bad, _mm_and_si128(_mm_setr_epi32(-1, 0, 0, 0),
				_mm_or_si128(Over(AsF(_mm_min_epi32(t.tail2[1], BitsI(k_255)))), Over(AsF(_mm_min_epi32(t.tail2[3], BitsI(k_255)))))));
		// 0 / 0 (1014.z is what the plain draw divides) and the clipper's constants at zero, or so small that a product is: left out, for the
		// signs of their zeros.
		const auto none = [](__m128 lane) { return (LaneU(lane) & 0x7fffffff) < 0x20000000; };
		if (_mm_movemask_epi8(bad) != 0 || none(All<2>(c1014)) ||
			(r.strip && (none(All<2>(c1021)) || none(All<1>(c1021)) || none(All<1>(c1022)))))
			return no(kNumbers);
		if (start)
		{
			// The transformed z is 1015.z, and mustn't be zero; the prologue makes the other three columns' z and vf2.w zero.
			u32 z;
			std::memcpy(&z, mem + 1015 * 16 + 8, 4);
			if ((z & 0x7f800000) == 0)
				return no(kNumbers);
			cyc = Prologue(vu);
		}
		else
		{
			cyc = 2;
			const __m128 v28 = _mm_loadu_ps(vu.VF[28].F), v29 = _mm_loadu_ps(vu.VF[29].F), v30 = _mm_loadu_ps(vu.VF[30].F);
			const __m128 v31 = _mm_loadu_ps(vu.VF[31].F), v2 = _mm_loadu_ps(vu.VF[2].F);
			bad = _mm_or_si128(_mm_or_si128(Over(v28), Over(v29)), _mm_or_si128(Over(v30), Over(v31)));
			bad = _mm_or_si128(bad, Over(v2));
			if (_mm_movemask_epi8(bad) != 0 || (vu.VF[30].UL[2] & 0x7fffffff) != 0 || (vu.VF[31].UL[2] & 0x7f800000) == 0 || vu.VF[2].UL[3] != 0)
				return no(kNumbers);
		}
		r.start = start;

		__m128 v28 = _mm_loadu_ps(vu.VF[28].F), v29 = _mm_loadu_ps(vu.VF[29].F), v30 = _mm_loadu_ps(vu.VF[30].F);
		__m128 v31 = _mm_loadu_ps(vu.VF[31].F);
		const __m128 v2 = _mm_loadu_ps(vu.VF[2].F), zero = _mm_setzero_ps();
		const __m128 nz = All<2>(c1014);
		if (!r.strip) // 0x08c0-0x08f8: the plain draw's .w goes times 1014.z
		{
			const auto turn = [&](__m128 v) { return _mm_blend_ps(_mm_add_ps(v, zero), _mm_mul_ps(v, nz), 0x8); };
			v28 = turn(v28);
			v29 = turn(v29);
			v30 = turn(v30);
			v31 = turn(v31);
		}
		t.col_a = v28;
		t.col_b = v29;
		t.col_c = v30;
		t.col_m = v31;
		const auto split = [](__m128 v, __m128 (&to)[3]) {
			to[0] = All<0>(v);
			to[1] = All<1>(v);
			to[2] = All<3>(v);
		};
		split(v28, t.a);
		split(v29, t.b);
		split(v30, t.c);
		split(v31, t.m);
		t.tz = All<2>(v31);

		t.uv = _mm_and_ps(c974, Bits(k_uv_mask));
		const __m128 x973 = _mm_load_ss(reinterpret_cast<const float*>(mem + 973 * 16));
		const __m128 one = _mm_set1_ps(1.0f);
		__m128 mix = _mm_add_ps(All<0>(x973), zero);
		mix = _mm_move_ss(mix, x973);
		t.mix = _mm_blend_ps(mix, one, 0x8);
		const __m128 lit = _mm_mul_ps(Ld(mem, 976), All<0>(c1020));
		t.light = _mm_blend_ps(_mm_mul_ps(lit, SplatU(0x3b807fed)), one, 0x8);
		t.tint = c1019;
		t.nz = nz;
		t.tag = Ld(mem, 1018);
		if (r.strip)
		{
			t.sx = All<1>(c1021);
			t.sy = All<1>(c1022);
			t.za = All<2>(c1022);
			t.zb = All<2>(c1021);
			t.near4 = All<3>(c1022);
			t.far4 = All<3>(c1021);
			t.scale = _mm_blend_ps(_mm_blend_ps(t.sx, t.sy, 0x2), _mm_blend_ps(t.za, zero, 0x8), 0xc);
			t.offset = _mm_blend_ps(zero, t.zb, 0x4);
			// the centre, and in .w what the fog's clamp takes off
			const __m128 acc = _mm_add_ps(v2, zero);
			t.centre = _mm_blend_ps(acc, _mm_sub_ps(acc, _mm_mul_ps(c1014, nz)), 0x8);
		}
		else
		{
			const __m128 v22 = _mm_blend_ps(_mm_sub_ps(zero, v2), _mm_mul_ps(c1014, nz), 0x8);
			const __m128 high = _mm_add_ps(_mm_mul_ps(All<3>(c1014), nz), SplatU(0x437f0000)); // 255 + 1014.w * 1014.z
			t.v22[0] = All<0>(v22);
			t.v22[1] = All<1>(v22);
			t.v22[2] = All<2>(v22);
			t.v22[3] = t.fog_low = All<3>(v22);
			t.fog_high = high;
			for (u32 l = 0; l < 4; l++)
			{
				const __m128i raw = t.tail2[(l + 3) & 3]; // vf15.w: the last one's as it came; vf16-vf18: the first three's, topped
				t.stale_w[l] = AsF(l == 0 ? raw : _mm_min_epi32(raw, BitsI(k_255)));
			}
			if (!t.lit) [[unlikely]] // vf15 has the last one's position, and vf16-vf18 the last colours
			{
				t.stale_w[0] = AsF(t.tail0[3]);
				t.stale_w[1] = t.stale_w[2] = t.stale_w[3] = _mm_mul_ps(Bits(k_255), c1019);
			}
		}
		return true;
	}

	// The clipped strip's vertices, transformed, with their clip codes: +x -x +y -y far near in bits 0-5.
	struct Verts
	{
		alignas(16) __m128 t[kMost + 8];
		alignas(16) u8 code[kMost + 40];
		u32 odd; // a number the shortcuts don't cover (a negative zero, a code that doesn't match the distance's sign)
	};

	// 0x0148-0x0658 in one pass, 4 vertices a turn, with what the draw needs of them: STRIP, the transforms and codes; else the plain draw's
	// packet (0x08a0-0x0b28) at `out`, and its colours and positions again at `twin`. USUAL: positions as integers, lit, and no "twelve".
	template <bool STRIP, bool USUAL>
	__attribute__((noinline)) void Vertices(u8* const mem, const Batch& t, Verts* v, u32 out, u32 twin)
	{
		const __m128 k128 = _mm_set1_ps(0.0078125f), xyz = Bits(k_xyz);
		__m128i odd = _mm_setzero_si128();
		u8* in = mem + t.top * 16;
		u8* packet = mem + (out + 1) * 16;
		u8* copy = mem + (twin + 1) * 16;
		for (u32 i = 0; i < t.r4; i += 4, in += 4 * 64, packet += 12 * 16, copy += 12 * 16)
		{
			const auto position = [&](u32 q) __attribute__((always_inline)) {
				if (!USUAL && !t.whole_positions)
					return Ld(in, q);
				const __m128 p = _mm_mul_ps(_mm_cvtepi32_ps(LdI(in, q)), k128);
				St(in, q, p);
				return p;
			};
			const __m128 p0 = position(0), p1 = position(4), p2 = position(8), p3 = position(12);
			__m128 x, y, w;
			{
				const __m128 l0 = _mm_unpacklo_ps(p0, p1), l1 = _mm_unpacklo_ps(p2, p3);
				const __m128 h0 = _mm_unpackhi_ps(p0, p1), h1 = _mm_unpackhi_ps(p2, p3);
				const __m128 px = _mm_movelh_ps(l0, l1), py = _mm_movehl_ps(l1, l0), pz = _mm_movelh_ps(h0, h1);
				const auto lane = [&](int l) __attribute__((always_inline)) {
					return _mm_add_ps(_mm_add_ps(_mm_add_ps(t.m[l], _mm_mul_ps(t.a[l], px)), _mm_mul_ps(t.b[l], py)), _mm_mul_ps(t.c[l], pz));
				};
				x = lane(0);
				y = lane(1);
				w = lane(2);
			}
			const auto texture = [&](u32 q) __attribute__((always_inline)) {
				const __m128 s = _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(LdI(in, q)), k128), t.uv);
				St(in, q, s);
				return s;
			};
			const auto colour = [&](u32 q) __attribute__((always_inline)) {
				__m128 a = _mm_cvtepi32_ps(LdI(in, q)), b = _mm_cvtepi32_ps(LdI(in, q + 1));
				if (!USUAL && !t.lit)
				{
					a = _mm_mul_ps(_mm_blend_ps(a, Bits(k_255), 0x8), t.tint);
					St(in, q, a);
					return a;
				}
				if (!USUAL && t.twelve)
				{
					a = _mm_blend_ps(_mm_add_ps(_mm_set1_ps(12.0f), All<0>(a)), a, 0x8);
					b = _mm_blend_ps(_mm_add_ps(_mm_set1_ps(12.0f), All<0>(b)), b, 0x8);
				}
				const __m128 mixed = _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, _mm_and_ps(a, xyz)), t.mix));
				const __m128 c = _mm_mul_ps(AsF(_mm_min_epi32(AsI(_mm_mul_ps(mixed, t.light)), BitsI(k_255))), t.tint);
				St(in, q, c);
				return c;
			};
			if constexpr (STRIP)
			{
				texture(1);
				texture(5);
				texture(9);
				texture(13);
				colour(2);
				colour(6);
				colour(10);
				colour(14);
				const __m128 xy0 = _mm_unpacklo_ps(x, y), xy1 = _mm_unpackhi_ps(x, y);
				const __m128 zw0 = _mm_unpacklo_ps(t.tz, w), zw1 = _mm_unpackhi_ps(t.tz, w);
				v->t[i] = _mm_movelh_ps(xy0, zw0);
				v->t[i + 1] = _mm_movehl_ps(zw0, xy0);
				v->t[i + 2] = _mm_movelh_ps(xy1, zw1);
				v->t[i + 3] = _mm_movehl_ps(zw1, xy1);
				// CLIPw of (x * sx, y * sy, B + A * w): bigger than |w|, or their negatives.
				const __m128 sign = Bits(k_sign);
				const __m128i aw = AsI(_mm_andnot_ps(sign, w));
				const __m128 cx = _mm_mul_ps(x, t.sx), cy = _mm_mul_ps(y, t.sy), cz = _mm_add_ps(t.zb, _mm_mul_ps(t.za, w));
				const __m128i near_out = _mm_cmpgt_epi32(AsI(_mm_xor_ps(cz, sign)), aw), far_out = _mm_cmpgt_epi32(AsI(cz), aw);
				__m128i code = _mm_and_si128(_mm_cmpgt_epi32(AsI(cx), aw), _mm_set1_epi32(0x01));
				code = _mm_or_si128(code, _mm_and_si128(_mm_cmpgt_epi32(AsI(_mm_xor_ps(cx, sign)), aw), _mm_set1_epi32(0x02)));
				code = _mm_or_si128(code, _mm_and_si128(_mm_cmpgt_epi32(AsI(cy), aw), _mm_set1_epi32(0x04)));
				code = _mm_or_si128(code, _mm_and_si128(_mm_cmpgt_epi32(AsI(_mm_xor_ps(cy, sign)), aw), _mm_set1_epi32(0x08)));
				code = _mm_or_si128(code, _mm_and_si128(far_out, _mm_set1_epi32(0x10)));
				code = _mm_or_si128(code, _mm_and_si128(near_out, _mm_set1_epi32(0x20)));
				code = _mm_packus_epi16(_mm_packs_epi32(code, code), code);
				const int four = _mm_cvtsi128_si32(code);
				std::memcpy(v->code + i, &four, 4);
				// The clipper looks at the distances w - near and far - w, not at these two bits: they can only differ by a rounding.
				odd = _mm_or_si128(odd, _mm_xor_si128(near_out, AsI(_mm_sub_ps(w, t.near4))));
				odd = _mm_or_si128(odd, _mm_xor_si128(far_out, AsI(_mm_sub_ps(t.far4, w))));
				odd = _mm_or_si128(odd, _mm_or_si128(_mm_cmpeq_epi32(AsI(x), AsI(sign)), _mm_cmpeq_epi32(AsI(y), AsI(sign))));
				odd = _mm_or_si128(odd, _mm_cmpeq_epi32(AsI(w), AsI(sign)));
			}
			else
			{
				const __m128 q = Quot(t.nz, w);
				const u32 left = t.n - i;
				const auto rgba = [&](u32 l, bool write) __attribute__((always_inline)) {
					const __m128i c = Ftoi0(colour(4 * l + 2));
					if (write)
					{
						St(packet, 3 * l + 1, AsF(c));
						St(copy, 3 * l + 1, AsF(c));
					}
				};
				const __m128 fog = _mm_min_ps(_mm_max_ps(w, t.fog_low), t.fog_high); // finite: only the sign of a zero could differ
				const __m128i fx = Ftoi4(_mm_sub_ps(_mm_mul_ps(x, q), t.v22[0])), fy = Ftoi4(_mm_sub_ps(_mm_mul_ps(y, q), t.v22[1]));
				const __m128i fz = Ftoi4(_mm_sub_ps(_mm_mul_ps(t.tz, q), t.v22[2])), fw = Ftoi4(_mm_sub_ps(fog, t.v22[3]));
				// Here, between what waits for the division and what waits for that: the Jaguar looks 64 instructions ahead, and with each vertex's
				// colour next to its texture and position it sat waiting (llvm-mca for btver2: 180 cycles a turn, this way 154).
				rgba(0, true);
				rgba(1, left > 1);
				rgba(2, left > 2);
				rgba(3, left > 3);
				const __m128i xy0 = _mm_unpacklo_epi32(fx, fy), xy1 = _mm_unpackhi_epi32(fx, fy);
				const __m128i zw0 = _mm_unpacklo_epi32(fz, fw), zw1 = _mm_unpackhi_epi32(fz, fw);
				const auto vertex = [&](u32 l, __m128 q4, __m128i pos, bool write) __attribute__((always_inline)) {
					const __m128 st = _mm_mul_ps(_mm_blend_ps(texture(4 * l + 1), _mm_set1_ps(1.0f), 0x4), q4);
					if (write)
					{
						St(packet, 3 * l, _mm_blend_ps(st, t.stale_w[l], 0x8));
						St(packet, 3 * l + 2, AsF(pos));
						St(copy, 3 * l + 2, AsF(pos));
					}
				};
				vertex(0, All<0>(q), _mm_unpacklo_epi64(xy0, zw0), true);
				vertex(1, All<1>(q), _mm_unpackhi_epi64(xy0, zw0), left > 1);
				vertex(2, All<2>(q), _mm_unpacklo_epi64(xy1, zw1), left > 2);
				vertex(3, All<3>(q), _mm_unpackhi_epi64(xy1, zw1), left > 3);
			}
		}
		if constexpr (STRIP)
			v->odd = static_cast<u32>(_mm_movemask_ps(AsF(odd)));
	}

	// The registers the three loops leave (0x0148-0x0658) that the draw doesn't write whole.
	void LoopRegisters(VURegs& vu, const Batch& t)
	{
		const u8* const mem = vu.Mem;
		const auto put = [&vu](int r, __m128 v) { _mm_storeu_ps(vu.VF[r].F, v); };
		const __m128i top = BitsI(k_255);
		const __m128 c1020 = Ld(mem, 1020);
		put(3, c1020);
		if (!t.lit) [[unlikely]] // 0x0580: another colour loop, and vf4, vf5, vf11 and vf25-vf27 as they were
		{
			put(1, _mm_blend_ps(Ld(mem, 974), Ld(mem, 973), 0x1));
			for (int l = 0; l < 4; l++)
			{
				put(12 + l, AsF(t.tail0[l]));
				put(16 + l, Ld(mem, t.top + 4 * (t.r4 - 4 + static_cast<u32>(l)) + 2));
				put(20 + l, _mm_blend_ps(_mm_cvtepi32_ps(t.tail2[l]), Bits(k_255), 0x8));
			}
			put(24, t.tint);
			return;
		}
		put(1, _mm_blend_ps(t.mix, Ld(mem, 974), 0x8));
		put(4, _mm_blend_ps(_mm_mul_ps(Ld(mem, 976), All<0>(c1020)), _mm_loadu_ps(vu.VF[4].F), 0x8));
		put(5, t.light);
		put(11, _mm_blend_ps(_mm_set1_ps(12.0f), _mm_loadu_ps(vu.VF[11].F), 0x8));
		for (int l = 0; l < 4; l++)
		{
			put(12 + l, AsF(t.tail2[l]));
			put(16 + l, AsF(_mm_min_epi32(t.tail2[l], top)));
			put(24 + l, _mm_cvtepi32_ps(t.tail3[l]));
		}
		put(20, t.tint);
		for (u32 l = 0; l < 3; l++)
			put(21 + static_cast<int>(l), Ld(mem, t.top + 4 * (t.r4 - 3 + l) + 1));
	}

	// The transform of a vertex past the end: its numbers can be anything, so with the clamps and the operands in microVU's order.
	__m128 TransformAny(const Batch& t, __m128 p)
	{
		__m128 acc = _mm_mul_ps(Cl(t.col_m, t.limits), _mm_set1_ps(1.0f));
		const __m128 acc_z = acc;
		acc = AddO(acc, MulO(Cl(t.col_a, t.limits), All<0>(p)));
		acc = AddO(acc, MulO(Cl(t.col_b, t.limits), All<1>(p)));
		acc = _mm_blend_ps(acc, acc_z, 0x4);
		return AddO(MulO(Cl(t.col_c, t.limits), All<2>(p)), acc);
	}

	constexpr u32 kEndCycles = 2; // 0x2110 and its delay slot

	// The end of the plain draw: its registers (the packet is out already). Returns the cycles from 0x08a0.
	u32 PlainEnd(VURegs& vu, const Batch& t, u32 out, u32 twin, Result& r)
	{
		const u8* const mem = vu.Mem;
		const auto put = [&vu](u32 r, __m128 v) { _mm_storeu_ps(vu.VF[r].F, v); };
		const auto old = [&vu](u32 r) { return _mm_loadu_ps(vu.VF[r].F); };
		const u32 n = t.n;
		const __m128 c1014 = Ld(mem, 1014);
		put(1, _mm_blend_ps(old(1), t.tag, 0xe));
		put(23, _mm_blend_ps(t.col_a, old(23), 0x4));
		put(24, _mm_blend_ps(t.col_b, old(24), 0x4));
		put(25, t.col_c);
		put(26, t.col_m);
		put(27, _mm_blend_ps(_mm_blend_ps(old(27), c1014, 0x4), t.fog_high, 0x8));
		const __m128 v22 = _mm_blend_ps(_mm_blend_ps(t.v22[0], t.v22[1], 0x2), _mm_blend_ps(t.v22[2], t.v22[3], 0x8), 0xc);
		put(22, v22);
		_mm_storeu_ps(vu.ACC.F, _mm_mul_ps(t.col_m, _mm_set1_ps(1.0f)));
		const auto at = [&](u32 j, u32 q) { return Ld(mem, t.top + 4 * j + q); };
		const auto packet = [&](u32 j, u32 q) { return Ld(mem, out + 1 + 3 * j + q); };
		// The loop is three vertices ahead of what it writes: n - 1 the last out, n divided, n + 1 transformed, n + 2 loaded.
		const __m128 tn = TransformAny(t, at(n, 0));
		const u32 q = QuotAny(LaneU(All<2>(c1014)), LaneU(All<3>(tn)), t.limits);
		r.div_flag = DivFlag(LaneU(All<2>(c1014)), LaneU(All<3>(tn)));
		const __m128 q4 = SplatU(q);
		const __m128i top = MaxAny(AsI(tn), AsI(t.fog_low));
		put(21, _mm_blend_ps(old(21), AsF(top), 0x8));
		put(3 + (n - 1) % 4, packet(n - 1, 2));
		put(3 + n % 4, _mm_blend_ps(MulO(Cl(tn, t.limits), q4), AsF(MinAny(top, AsI(t.fog_high))), 0x8));
		put(3 + (n + 1) % 4, TransformAny(t, at(n + 1, 0)));
		put(3 + (n + 2) % 4, _mm_blend_ps(at(n + 2, 0), packet(n - 2, 2), 0x8));
		const __m128 one = _mm_set1_ps(1.0f);
		const auto raw_st = [&](u32 j) { return _mm_blend_ps(_mm_blend_ps(at(j, 1), one, 0x4), old(7 + j % 4), 0x8); };
		for (u32 j = n - 1; j < n + 3; j++)
			put(7 + j % 4, raw_st(j));
		put(11 + (n - 1) % 4, packet(n - 1, 1));
		put(11 + n % 4, AsF(Ftoi0(at(n, 2))));
		put(11 + (n + 1) % 4, at(n + 1, 2));
		put(11 + (n + 2) % 4, at(n + 2, 2));
		for (u32 j = n - 3; j < n; j++)
			put(15 + j % 4, packet(j, 0)); // .w: its own stale one
		put(15 + n % 4, _mm_blend_ps(MulO(Cl(_mm_blend_ps(at(n, 1), one, 0x4), t.limits), q4), old(15 + n % 4), 0x8));

		vu.VI[REG_Q].UL = q;
		vu.VI[4].US[0] = static_cast<u16>(twin + 1 + 12 * (n / 4));
		vu.VI[5].US[0] = static_cast<u16>(out + 1 + 3 * n);
		vu.VI[6].US[0] = vu.VI[7].US[0] = static_cast<u16>(t.top + 4 * n);
		vu.VI[8].US[0] = 0x8000;
		vu.VI[9].US[0] = static_cast<u16>(n | 0x8000);
		return 30 + 11 * n + n / 4 + 7;
	}

	// The clipped strip (0x0b30).
	struct Strip
	{
		VURegs& vu;
		u8* const mem;
		const Batch& t;
		Verts& v;
		const Kicker& kick;
		Result& r;
		u32 out, twin, next; // vi14, vi12, vi13
		u32 vi7, vi9; // the list: where the next goes, and how many
		u32 cyc;
		u32 hist; // the clip flag after the last triangle cut
		u16 vi3, vi4, vi8;
		u32 entry, from; // the first triangle since 0x0b30; the first since the last one cut
		u64 near_out, other_out, whole; // the triangles outside at once (by near, by another plane) and the whole ones, a bit each
		__m128 den; // the last DIV's divisor

		FORJA_HOT u8* Scratch() const { return mem + out * 16; }
		FORJA_HOT __m128 Tex(u32 i) const { return Ld(mem, t.top + 4 * i + 1); }
		FORJA_HOT __m128 Col(u32 i) const { return Ld(mem, t.top + 4 * i + 2); }
		FORJA_HOT void Put(int reg, __m128 value) { _mm_storeu_ps(vu.VF[reg].F, value); }
		FORJA_HOT __m128 Get(int reg) const { return _mm_loadu_ps(vu.VF[reg].F); }
		FORJA_HOT __m128 Code(__m128 p) const // the numbers CLIP looks at: x * sx, y * sy, B + A * w
		{
			const __m128 v = _mm_mul_ps(_mm_shuffle_ps(p, p, _MM_SHUFFLE(3, 3, 1, 0)), t.scale);
			return _mm_blend_ps(v, _mm_add_ps(v, t.offset), 0x4);
		}
	};

	// What an edge loop has in its registers at its last edge (what it leaves behind if nothing is drawn after).
	struct Edge
	{
		__m128 prev, cur, next, wprev, wcur; // positions and weights; next: the vertex after cur
		__m128 dp, dc; // the distances of prev and cur (vf7)
		__m128 x, y; // vf6: cur's and next's before the plane is added
		__m128 den; // vf20: the distances' difference
		bool in_p, in_c; // inside
	};

	FORJA_HOT __m128 Lerp(__m128 prev, __m128 dc, __m128 cur, __m128 dp) { return _mm_sub_ps(_mm_mul_ps(prev, dc), _mm_mul_ps(cur, dp)); }
	FORJA_HOT __m128 WMinus(__m128 a, __m128 b) { return _mm_sub_ss(All<3>(a), All<3>(b)); }

	// vf6's numbers for a plane: 4 far (-w; the loop adds far), 3 -y, 2 +y, 1 -x, 0 +x.
	template <int P>
	FORJA_HOT __m128 Dist(const Batch& t, __m128 p)
	{
		const __m128 w = All<3>(p);
		if constexpr (P == 4)
			return _mm_sub_ss(_mm_setzero_ps(), w);
		else if constexpr (P >= 2)
		{
			const __m128 y = _mm_mul_ss(All<1>(p), t.sy);
			return P == 3 ? _mm_add_ss(w, y) : _mm_sub_ss(w, y);
		}
		else
		{
			const __m128 x = _mm_mul_ss(p, t.sx);
			return P == 1 ? _mm_add_ss(w, x) : _mm_sub_ss(w, x);
		}
	}

	// The registers of a loop's last edge. PLANE: 5 near, 4 to 0 the rest.
	void EdgeRegisters(Strip& s, const Edge& e, bool near_loop)
	{
		const __m128 dp = All<0>(e.dp), dc = All<0>(e.dc);
		s.Put(6, _mm_blend_ps(_mm_unpacklo_ps(e.x, e.y), s.Get(6), 0xc));
		s.Put(7, _mm_blend_ps(_mm_unpacklo_ps(e.dp, e.dc), s.Get(7), 0xc));
		s.Put(8, e.next);
		s.Put(19, e.wcur);
		const __m128 from_prev = _mm_mul_ps(e.prev, dc);
		const bool some_in = e.in_p || e.in_c;
		__m128 acc = from_prev;
		if (near_loop)
		{
			s.Put(9, _mm_blend_ps(s.Code(e.cur), s.Get(9), 0x8));
			s.Put(20, _mm_blend_ps(s.Get(20), All<3>(_mm_sub_ps(e.next, e.cur)), 0x8));
			acc = _mm_blend_ps(acc, _mm_add_ps(_mm_setzero_ps(), s.t.zb), 0x4);
		}
		else
			s.Put(20, _mm_blend_ps(s.Get(20), All<0>(_mm_sub_ss(e.y, e.x)), 0x2));
		if (some_in)
			acc = _mm_mul_ps(e.wprev, dc);
		if (some_in || !near_loop)
		{
			__m128 x = _mm_sub_ps(from_prev, _mm_mul_ps(e.cur, dp));
			if (e.in_p != e.in_c)
				x = _mm_mul_ps(x, All<0>(Quot(_mm_set1_ps(1.0f), e.den)));
			s.Put(22, near_loop ? _mm_blend_ps(x, s.Get(22), 0x4) : x);
		}
		_mm_storeu_ps(s.vu.ACC.F, acc);
		s.den = e.den;
	}

	// A triangle outside at once, as its three edges leave the registers and the scratch.
	void CleanNear(Strip& s, u32 k, __m128 stale6)
	{
		const __m128 a = s.v.t[k], c = s.v.t[k + 2];
		Edge e;
		e.prev = c;
		e.cur = a;
		e.next = stale6;
		e.wprev = Bits(k_w2);
		e.wcur = Ld(s.Scratch(), 5);
		e.dp = _mm_sub_ss(All<3>(c), s.t.near4);
		e.dc = _mm_sub_ss(All<3>(a), s.t.near4);
		e.x = All<3>(a);
		e.y = _mm_add_ss(_mm_setzero_ps(), All<3>(stale6));
		e.den = WMinus(a, c);
		e.in_p = e.in_c = false;
		EdgeRegisters(s, e, true);
		s.Put(16, a);
		s.Put(17, e.wcur);
		s.Put(18, _mm_add_ps(stale6, _mm_setzero_ps()));
	}
	template <int P>
	void CleanOther(Strip& s, u32 k)
	{
		const __m128 a = s.v.t[k], b = s.v.t[k + 1], c = s.v.t[k + 2], zero = _mm_setzero_ps();
		Edge e;
		e.prev = c;
		e.cur = a;
		e.next = b;
		e.wprev = Bits(k_w2);
		e.wcur = Ld(s.Scratch(), 5);
		const __m128 dc = Dist<P>(s.t, c), da = Dist<P>(s.t, a);
		e.x = _mm_add_ss(zero, da);
		e.y = Dist<P>(s.t, b);
		e.dp = _mm_add_ss(dc, P == 4 ? s.t.far4 : zero);
		e.dc = _mm_add_ss(da, P == 4 ? s.t.far4 : zero);
		e.den = _mm_sub_ss(da, _mm_add_ss(zero, dc));
		e.in_p = e.in_c = false;
		EdgeRegisters(s, e, false);
		s.Put(20, _mm_blend_ps(s.Get(20), All<3>(_mm_sub_ps(b, a)), 0x8)); // near's first one, in the delay slot of the branch over it
		s.Put(16, a);
		s.Put(17, e.wcur);
		s.Put(18, b);
		if (P != 0) // the next plane's first instruction is the branch's delay slot
			s.vu.ACC.F[1] = _mm_cvtss_f32(All<3>(b));
		St(s.Scratch(), 6, c);
		if (P != 4)
			St(s.Scratch(), 7, Bits(k_w2));
	}
	void CleanOther(Strip& s, u32 k)
	{
		const u32 u = s.v.code[k] | s.v.code[k + 1] | s.v.code[k + 2];
		if (u & 0x10)
			CleanOther<4>(s, k);
		else if (u & 0x08)
			CleanOther<3>(s, k);
		else if (u & 0x04)
			CleanOther<2>(s, k);
		else if (u & 0x02)
			CleanOther<1>(s, k);
		else
			CleanOther<0>(s, k);
	}

	FORJA_HOT u64 Span(u32 a, u32 b) { return b > a ? (~0ull >> (64 - (b - a))) << a : 0; } // bits a to b - 1
	FORJA_HOT int Last(u64 v) { return v ? 63 - __builtin_clzll(v) : -1; }

	// The triangles skipped between two cuts are all of one kind (whole, or outside by the same plane): each leaves two of its vertices to the
	// next one, and the first plane that throws out or crosses that one is decided by them. So what the last of them leaves is what they all do.
	// The whole ones leave nothing in vf6 and vf7 to look after: the list has 3 vertices or more then, and sending it writes both.

	// Before a triangle that is cut: what those skipped since the last one left where it (or a comparison) can see it.
	FORJA_HOT void SettleFor(Strip& s, u32 k, bool near_cut)
	{
		const u64 span = Span(s.from, k);
		// Those outside another plane: near's loop reads the scratch's +6, and its first new vertices carry vf22.z to it. The other planes'
		// loops read nothing of theirs, and start by writing the scratch's +6 and +7 (some vertex is inside the first plane they look at).
		if (const u64 other = near_cut ? s.other_out & span : 0)
			CleanOther(s, static_cast<u32>(Last(other)));
		// Nothing of those outside near: the cut after them is by near too, and writes all they left.
	}

	// Everything up to triangle `end` (not included) in the registers and the scratch: before the list is sent, and at the end.
	void Settle(Strip& s, u32 end)
	{
		const u64 span = Span(s.from, end);
		if (span)
		{
			const int near = Last(s.near_out & span), other = Last(s.other_out & span);
			if (near >= 0) // the scratch's +6 is still the last cut's
				CleanNear(s, static_cast<u32>(near), Ld(s.Scratch(), 6));
			else if (other >= 0)
				CleanOther(s, static_cast<u32>(other));
			// The last triangle's vertices.
			const u32 k = end - 1;
			St(s.Scratch(), 0, s.v.t[k + 1]);
			St(s.Scratch(), 2, s.v.t[k + 2]);
			St(s.Scratch(), 4, s.v.t[k]);
			const bool whole_last = ((s.whole >> k) & 1) != 0;
			s.vi3 = static_cast<u16>(whole_last ? s.out : s.out + 6);
			s.vi4 = s.vi8 = static_cast<u16>(s.out + 6); // a whole one: vi4 is another's, but then the packet writes it
			s.hist = (static_cast<u32>(s.v.code[k]) << 12) | (static_cast<u32>(s.v.code[k + 1]) << 6) | s.v.code[k + 2];
			if (near == static_cast<int>(k))
				s.hist = (s.hist << 6) & 0xffffff;
			if (whole_last)
				s.Put(16, s.v.t[k]);
		}
		s.from = end;
	}

	// 0x1358-0x1400: a whole triangle: its last vertex to the list (with a copy of the first and the other two if the strip was cut before).
	FORJA_HOT void Take(Strip& s, u32 k, bool broken)
	{
		u8* to = s.mem + s.vi7 * 16;
		const __m128* const t = s.v.t;
		if (broken)
		{
			St(to, 0, t[k]);
			St(to, 3, t[k]);
			St(to, 4, s.Tex(k));
			St(to, 5, s.Col(k));
			St(to, 6, t[k + 1]);
			St(to, 7, s.Tex(k + 1));
			St(to, 8, s.Col(k + 1));
			to += 9 * 16;
			s.vi7 += 9;
			s.vi9 += 3;
			s.cyc += 16;
		}
		St(to, 0, t[k + 2]);
		St(to, 1, s.Tex(k + 2));
		St(to, 2, s.Col(k + 2));
		s.vi7 += 3;
		s.vi9++;
		s.cyc += 9 + 2 + 7 + 4 + 2;
	}

	// A plane's loop over the polygon's edges (0x0d70, 0x0e60, 0x0f58, 0x1050, 0x1148): in, the polygon; o, where the new one goes (right
	// after it). v16, v17, v18: the last vertex, its weights and the first one, as the loop finds them, and as the next one does.
	template <int P>
	FORJA_HOT void Loop(Strip& s, const u8*& in, u8*& o, __m128& v16, __m128& v17, __m128& v18, __m128& v21, Edge& e, u32& cyc)
	{
		const __m128 zero = _mm_setzero_ps(), plane = P == 4 ? s.t.far4 : zero;
		const u8* const stop = o;
		__m128 prev = _mm_add_ps(v16, zero), cur = _mm_add_ps(v18, zero), wprev = v17;
		__m128 x = Dist<P>(s.t, v16), y = Dist<P>(s.t, v18);
		__m128 dp = _mm_add_ss(x, plane), dc = _mm_add_ss(y, plane);
		int out_p = Neg(dp), out_c = Neg(dc);
		__m128 next, wcur, den;
		for (;;)
		{
			next = Ld(in, 2);
			wcur = Ld(in, 1);
			in += 2 * 16;
			den = _mm_sub_ss(y, x);
			if (out_p & out_c)
			{
				St(o, 0, prev);
				if (P != 4)
					St(o, 1, wprev);
				cyc += P == 4 ? 9 : 10;
			}
			else
			{
				const __m128 dc4 = All<0>(dc), dp4 = All<0>(dp);
				v21 = Lerp(wprev, dc4, wcur, dp4);
				if (out_p | out_c)
				{
					const __m128 q = All<0>(Quot(_mm_set1_ps(1.0f), den));
					const __m128 made = _mm_mul_ps(Lerp(prev, dc4, cur, dp4), q);
					v21 = _mm_mul_ps(v21, q);
					if (out_c)
					{
						St(o, 0, prev);
						St(o, 1, wprev);
						o += 2 * 16;
						cyc += P == 4 ? 19 : 20;
					}
					else
						cyc += P == 4 ? 20 : 21;
					St(o, 0, made);
					St(o, 1, v21);
				}
				else
				{
					St(o, 0, prev);
					St(o, 1, wprev);
					cyc += 12;
				}
				o += 2 * 16;
			}
			const __m128 ynext = Dist<P>(s.t, next);
			if (in == stop)
			{
				e.prev = prev;
				e.cur = cur;
				e.next = next;
				e.wprev = wprev;
				e.wcur = wcur;
				e.dp = dp;
				e.dc = dc;
				e.x = _mm_add_ss(zero, y);
				e.y = ynext;
				e.den = den;
				e.in_p = !out_p;
				e.in_c = !out_c;
				break;
			}
			prev = cur;
			wprev = wcur;
			cur = _mm_add_ps(next, zero);
			x = _mm_add_ss(zero, y);
			y = ynext;
			dp = _mm_add_ss(x, plane);
			dc = _mm_add_ss(y, plane);
			out_p = out_c;
			out_c = Neg(dc);
		}
		v16 = Ld(o - 2 * 16, 0);
		v17 = wcur;
		v18 = _mm_add_ps(next, zero);
		cyc += P == 0 ? 0 : 2; // the last plane's loop goes on to 0x11f0
		s.vi4 = static_cast<u16>((stop - s.mem) / 16);
	}

	// 0x0c38-0x1350: a triangle with something outside, plane by plane, and what is left of it to the list. Returns false if nothing is.
	bool Cut(Strip& s, u32 k, bool broken)
	{
		const Batch& t = s.t;
		u32 cyc = 0; // not s.cyc: for the compiler any store to the scratch could be over it, and it would go to memory every time
		const __m128 zero = _mm_setzero_ps();
		u8* const sc = s.Scratch();
		const __m128 a = s.v.t[k], b = s.v.t[k + 1], c = s.v.t[k + 2];
		const u32 ca = s.v.code[k], cb = s.v.code[k + 1], cc = s.v.code[k + 2];
		St(sc, 4, a);
		St(sc, 0, b);
		St(sc, 2, c);
		cyc += 9 + 2;
		u32 any = ca | cb | cc, all = 0; // of the last four CLIPs: here the oldest is vf0's
		s.hist = (ca << 12) | (cb << 6) | cc;
		const u8* in = sc;
		u8* o = sc + 6 * 16;
		__m128 v16 = _mm_add_ps(a, zero), v17 = Ld(sc, 5), v18 = b, v21 = zero;
		bool wrote21 = false, near_loop = false, near_made = false;
		Edge en, e;
		const Edge* last = nullptr;
		__m128 v20 = zero, x22 = s.Get(22);

		cyc += 2;
		if (any & 0x20) // near: 0x0c58, always the triangle's three edges
		{
			near_loop = true;
			cyc += 1;
			const __m128 pv[4] = {v16, b, _mm_add_ps(c, zero), v16}, wv[4] = {v17, Ld(sc, 1), Bits(k_w2), v17};
			const u32 cv[4] = {ca, cb, cc, ca};
			const __m128 wa = _mm_add_ss(zero, All<3>(a)), wb = _mm_add_ss(zero, All<3>(b)), wc = _mm_add_ss(zero, All<3>(c));
			const __m128 dv[4] = {All<0>(_mm_sub_ss(wa, t.near4)), All<0>(_mm_sub_ss(wb, t.near4)), All<0>(_mm_sub_ss(wc, t.near4)),
				All<0>(_mm_sub_ss(wa, t.near4))};
			const int out[4] = {Neg(dv[0]), Neg(dv[1]), Neg(dv[2]), Neg(dv[0])};
			u32 hist = s.hist << 6;
			for (u32 i = 0; i < 3; i++)
			{
				if (i == 2)
					en.next = Ld(sc, 6);
				if (out[i] & out[i + 1])
				{
					cyc += 11;
					continue;
				}
				const __m128 dp = dv[i], dc = dv[i + 1];
				x22 = _mm_blend_ps(Lerp(pv[i], dc, pv[i + 1], dp), x22, 0x4);
				if (out[i] | out[i + 1])
				{
					const __m128 q = All<0>(Quot(_mm_set1_ps(1.0f), WMinus(pv[i + 1], pv[i])));
					x22 = _mm_blend_ps(_mm_mul_ps(x22, q), x22, 0x4);
					v21 = _mm_mul_ps(Lerp(wv[i], dc, wv[i + 1], dp), q);
					wrote21 = near_made = true;
					v20 = _mm_blend_ps(_mm_mul_ps(x22, t.scale), _mm_sub_ps(zero, t.near4), 0x4);
					St(o, 0, x22);
					St(o, 1, v21);
					o += 2 * 16;
					// the new vertex's clip code
					const __m128i aw = _mm_and_si128(AsI(All<3>(x22)), BitsI(k_abs));
					const __m128 up = AsF(_mm_cmpgt_epi32(AsI(v20), aw)), down = AsF(_mm_cmpgt_epi32(AsI(_mm_xor_ps(v20, Bits(k_sign))), aw));
					hist = (hist << 6) | static_cast<u32>(_mm_movemask_ps(_mm_unpacklo_ps(up, down))) |
						((static_cast<u32>(_mm_movemask_ps(_mm_unpackhi_ps(up, down))) & 3) << 4);
					if (out[i + 1])
					{
						cyc += 22;
						continue;
					}
					cyc += 24;
				}
				else
					cyc += 13;
				St(o, 0, pv[i + 1]);
				St(o, 1, wv[i + 1]);
				o += 2 * 16;
				hist = (hist << 6) | cv[i + 1];
			}
			cyc += 2;
			en.prev = pv[2];
			en.cur = pv[3];
			en.wprev = wv[2];
			en.wcur = wv[3];
			en.dp = dv[2];
			en.dc = dv[3];
			en.x = wa;
			en.y = _mm_add_ss(zero, All<3>(en.next));
			en.den = WMinus(pv[3], pv[2]);
			en.in_p = !out[2];
			en.in_c = !out[3];
			last = &en;
			s.hist = hist & 0xffffff;
			any = (hist | (hist >> 6) | (hist >> 12) | (hist >> 18)) & 63;
			all = hist & (hist >> 6) & (hist >> 12) & (hist >> 18) & 63;
			in = sc + 6 * 16;
			s.vi4 = static_cast<u16>(s.out + 6);
			v16 = Ld(o - 2 * 16, 0);
			v18 = _mm_add_ps(en.next, zero);
		}

		// How it ends with nothing left: 0 after near's loop, 1 after another's, 2 after +x's, 3 at a plane with every CLIP outside it.
		enum
		{
			kNear,
			kLoop,
			kLast,
			kAll,
			kDrawn
		} end = kDrawn;
		int at = -1; // the plane, for kAll
		const auto run = [&](auto plane) __attribute__((always_inline)) {
			constexpr int P = decltype(plane)::value;
			cyc += 1;
			const u8* const start = o;
			Loop<P>(s, in, o, v16, v17, v18, v21, e, cyc);
			wrote21 = wrote21 || o != start; // something inside at some edge
			last = &e;
			return o != start;
		};
		if (near_loop && o == in)
			end = kNear;
		else
		{
			do
			{
				cyc += 3; // 0x0d30
				if (!(any & 0x1f))
					break;
				cyc += 2; // 0x0d48
				if (all & 0x10)
				{
					end = kAll;
					at = 4;
					break;
				}
				cyc += 2; // 0x0d58
				v17 = Ld(o - 16, 0);
				if ((any & 0x10) && !run(std::integral_constant<int, 4>()))
				{
					end = kLoop;
					break;
				}
				const auto plane = [&](auto p) __attribute__((always_inline)) { // true: it ends here
					constexpr int P = decltype(p)::value;
					constexpr u32 bit = 1u << P;
					cyc += 1 + 2;
					if (!(any & (2 * bit - 1)))
						return true;
					cyc += 2;
					if (all & bit)
					{
						end = kAll;
						at = P;
						return true;
					}
					cyc += 2;
					v17 = Ld(o - 16, 0);
					if (!(any & bit))
						return false;
					if (!run(p))
					{
						end = P == 0 ? kLast : kLoop;
						return true;
					}
					return false;
				};
				if (plane(std::integral_constant<int, 3>()) || plane(std::integral_constant<int, 2>()) || plane(std::integral_constant<int, 1>()))
					break;
				(void)plane(std::integral_constant<int, 0>());
			} while (false);
		}
		s.vi3 = static_cast<u16>((in - s.mem) / 16);
		s.vi8 = static_cast<u16>((o - s.mem) / 16);

		if (end != kDrawn)
		{
			// Nothing left: the registers as the last loop and the tests after it left them.
			if (near_loop)
			{
				EdgeRegisters(s, en, true);
				s.Put(22, x22);
				if (near_made)
					s.Put(20, _mm_blend_ps(v20, s.Get(20), 0x8));
			}
			else
				s.Put(20, _mm_blend_ps(s.Get(20), All<3>(_mm_sub_ps(b, a)), 0x8)); // 0x0c50, in the delay slot of the branch over near
			if (last == &e)
				EdgeRegisters(s, e, false);
			if (wrote21)
				s.Put(21, v21);
			if (end == kLoop)
				s.vu.ACC.F[1] = _mm_cvtss_f32(_mm_add_ss(zero, All<3>(v18)));
			else if (end == kLast)
			{
				v16 = e.cur;
				v18 = Ld(s.mem, s.vi7 - 3);
				cyc += 2;
			}
			else if (end == kAll)
			{
				const auto test = [&](auto p) {
					constexpr int P = decltype(p)::value;
					s.Put(6, _mm_blend_ps(_mm_unpacklo_ps(Dist<P>(t, v16), Dist<P>(t, v18)), s.Get(6), 0xc));
					if (P != 4)
						_mm_storeu_ps(s.vu.ACC.F, _mm_blend_ps(_mm_loadu_ps(s.vu.ACC.F), _mm_add_ps(zero, _mm_unpacklo_ps(All<3>(v16), All<3>(v18))), 0x3));
				};
				if (at == 4)
					test(std::integral_constant<int, 4>());
				else if (at == 3)
					test(std::integral_constant<int, 3>());
				else if (at == 2)
					test(std::integral_constant<int, 2>());
				else if (at == 1)
					test(std::integral_constant<int, 1>());
				else
					test(std::integral_constant<int, 0>());
			}
			if (end == kLoop)
				cyc += 1; // the next plane's first instruction, in the delay slot
			s.Put(16, v16);
			s.Put(17, v17);
			s.Put(18, v18);
			cyc += 1 + 4 + 2;
			s.cyc += cyc;
			return false;
		}

		// 0x11f0-0x1350: the polygon to the list, one from the start and one from the end in turn, with a copy of the first before (and of
		// the list's last, if the strip goes on) and of the last after. The copies are only positions.
		const u32 vertices = static_cast<u32>(o - in) / 32;
		u8* to = s.mem + s.vi7 * 16;
		const __m128 last_pos = Ld(to - 3 * 16, 0);
		cyc += 2 + 2;
		if (!broken)
		{
			St(to, 0, last_pos);
			to += 3 * 16;
			s.vi9++;
			cyc += 3;
		}
		const __m128 ta = s.Tex(k), tb = s.Tex(k + 1), tc = s.Tex(k + 2), oa = s.Col(k), ob = s.Col(k + 1), oc = s.Col(k + 2);
		const __m128 z = s.t.tz;
		__m128 tex = zero, col = zero, acc = zero, pos = zero;
		const auto emit = [&](u32 i) __attribute__((always_inline)) {
			const __m128 w = Ld(in, 2 * i + 1), wy = All<1>(w), wz = All<2>(w), ww = All<3>(w);
			pos = _mm_blend_ps(Ld(in, 2 * i), z, 0x4);
			tex = _mm_add_ps(_mm_mul_ps(tc, ww), _mm_add_ps(_mm_mul_ps(ta, wy), _mm_mul_ps(tb, wz)));
			acc = _mm_add_ps(_mm_mul_ps(oa, wy), _mm_mul_ps(ob, wz));
			col = _mm_add_ps(_mm_mul_ps(oc, ww), acc);
			St(to, 3, pos);
			St(to, 4, tex);
			St(to, 5, col);
			to += 3 * 16;
		};
		St(to, 0, _mm_blend_ps(Ld(in, 0), z, 0x4));
		const u32 half = vertices / 2;
		for (u32 i = 0; i < half; i++)
		{
			emit(i);
			emit(vertices - 1 - i);
		}
		if (vertices & 1)
			emit(half);
		St(to, 3, pos);
		to += 6 * 16;
		s.vi7 = static_cast<u32>(to - s.mem) / 16;
		s.vi9 += vertices + 2;
		cyc += 15 + 8 * (vertices - half) + 10 * half + 5 + 1 + 4 + 2;
		// The registers: the next of each end, loaded and not used.
		const u32 front = half + (vertices & 1), back = vertices - 1 - half;
		s.Put(6, ta);
		s.Put(7, tb);
		s.Put(8, tc);
		s.Put(9, oa);
		s.Put(10, ob);
		s.Put(11, oc);
		s.Put(16, tex);
		s.Put(17, col);
		s.Put(18, last_pos);
		s.Put(19, last->wcur);
		s.Put(20, _mm_blend_ps(Ld(in, 2 * front), z, 0x4));
		s.Put(21, Ld(in, 2 * back + 1));
		s.Put(22, Ld(in, 2 * front + 1));
		_mm_storeu_ps(s.vu.ACC.F, acc);
		s.den = last->den;
		s.cyc += cyc;
		return true;
	}

	// 0x1460-0x1488 and 0x2130-0x2328: the list to a packet at vi14 (its colours and positions at vi12 too), XGKICK, and the buffers turn.
	__attribute__((noinline)) void Send(Strip& s)
	{
		u8* const mem = s.mem;
		const Batch& t = s.t;
		const u32 m = s.vi9;
		const u8* from = mem + kList * 16;
		u8* packet = mem + (s.out + 1) * 16;
		u8* copy = mem + (s.twin + 1) * 16;
		const __m128 one = _mm_set1_ps(1.0f);
		St(mem, s.out, _mm_blend_ps(t.tag, AsF(_mm_cvtsi32_si128(static_cast<int>(m | 0x8000))), 0x1));
		for (u32 i = 0; i < m; i += 4, from += 12 * 16, packet += 12 * 16, copy += 12 * 16)
		{
			const __m128 p0 = Ld(from, 0), p1 = Ld(from, 3), p2 = Ld(from, 6), p3 = Ld(from, 9);
			const __m128 w = _mm_shuffle_ps(_mm_unpackhi_ps(p0, p1), _mm_unpackhi_ps(p2, p3), 0xee);
			const __m128 q = Quot(one, w);
			const u32 left = m - i;
			const auto colour = [&](u32 l) __attribute__((always_inline)) { // while the division goes on
				const __m128i rgba = Ftoi0(Ld(from, 3 * l + 2));
				St(packet, 3 * l + 1, AsF(rgba));
				St(copy, 3 * l + 1, AsF(rgba));
			};
			colour(0);
			if (left > 1)
				colour(1);
			if (left > 2)
				colour(2);
			if (left > 3)
				colour(3);
			const auto vertex = [&](u32 l, __m128 p, __m128 q4) __attribute__((always_inline)) {
				__m128 v = _mm_add_ps(_mm_mul_ps(p, _mm_blend_ps(q4, t.nz, 0x8)), t.centre);
				v = AsF(_mm_max_epi32(_mm_min_epi32(AsI(v), BitsI(k_fog_top)), BitsI(k_fog_bottom)));
				const __m128 st = Ld(from, 3 * l + 1);
				const __m128i xyzf = Ftoi4(v);
				St(packet, 3 * l, _mm_blend_ps(_mm_mul_ps(Cl(_mm_blend_ps(st, one, 0x4), t.limits), q4), st, 0x8));
				St(packet, 3 * l + 2, AsF(xyzf));
				St(copy, 3 * l + 2, AsF(xyzf));
			};
			vertex(0, p0, All<0>(q));
			if (left > 1)
				vertex(1, p1, All<1>(q));
			if (left > 2)
				vertex(2, p2, All<2>(q));
			if (left > 3)
				vertex(3, p3, All<3>(q));
		}

		// The registers: the loop is two vertices ahead (m divided, m + 1 loaded), and those two can be anything.
		const auto list = [&](u32 j, u32 q) { return Ld(mem, kList + 3 * j + q); };
		const auto out = [&](u32 j, u32 q) { return Ld(mem, s.out + 1 + 3 * j + q); };
		const auto fog = [&](u32 j) { return AddO(MulO(Cl(list(j, 0), t.limits), t.nz), t.centre); };
		const auto put = [&s](u32 reg, __m128 v) { s.Put(static_cast<int>(reg), v); };
		for (u32 j = m - 2; j < m; j++)
		{
			put(3 + j % 4, out(j, 2));
			put(7 + j % 4, out(j, 0));
			put(11 + j % 4, out(j, 1));
		}
		for (u32 j = m - 2; j < m + 2; j++)
			put(15 + j % 4, _mm_blend_ps(s.Get(static_cast<int>(15 + j % 4)), fog(j), 0x8));
		const u32 qm = QuotAny(0x3f800000, LaneU(All<3>(list(m, 0))), false);
		const __m128i f = _mm_max_epi32(_mm_min_epi32(AsI(fog(m)), BitsI(k_255)), _mm_setzero_si128());
		put(3 + m % 4, _mm_blend_ps(AddO(MulO(list(m, 0), SplatU(qm)), t.centre), AsF(f), 0x8));
		put(7 + m % 4, _mm_blend_ps(list(m, 1), one, 0x4));
		put(11 + m % 4, list(m, 2));
		put(3 + (m + 1) % 4, list(m + 1, 0));
		put(7 + (m + 1) % 4, _mm_blend_ps(list(m + 1, 1), out(m - 3, 0), 0x4));
		put(11 + (m + 1) % 4, list(m + 1, 2));
		s.Put(23, _mm_blend_ps(s.Get(23), Ld(mem, 1014), 0xc));
		_mm_storeu_ps(s.vu.ACC.F, t.centre);
		s.vu.VI[REG_Q].UL = qm;
		s.r.div_flag = DivFlag(0x3f800000, LaneU(All<3>(list(m, 0))));
		s.vu.VI[4].US[0] = static_cast<u16>(s.twin + 1 + 12 * (m / 4));
		s.vu.VI[5].US[0] = static_cast<u16>(s.out + 1 + 3 * m);
		s.vu.VI[6].US[0] = static_cast<u16>(s.vi7);

		s.kick(s.out);
		s.r.kick_vi = s.out;
		s.r.kicks++;
		s.r.list += m;
		s.cyc += 2 + 17 + 11 * m + m / 4 + 2 + 4;
		const u32 used = s.twin;
		s.twin = s.next;
		s.next = s.out;
		s.out = used;
	}

	// 0x0b30-0x0be8, and again after a packet: the weights of the first two vertices (their .x is what vf17 and vf19 had).
	FORJA_HOT void Enter(Strip& s, u32 k)
	{
		u8* const sc = s.Scratch();
		const __m128 v17 = _mm_blend_ps(_mm_setr_ps(0.0f, 1.0f, 0.0f, 0.0f), s.Get(17), 0x1);
		const __m128 v19 = _mm_blend_ps(_mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f), s.Get(19), 0x1);
		St(sc, 1, v19);
		St(sc, 3, Bits(k_w2));
		St(sc, 5, v17);
		s.Put(17, v17);
		s.Put(19, v19);
		s.vi7 = kList;
		s.vi9 = 0;
		s.entry = s.from = k;
		s.cyc += 24;
	}

	// The clipped strip after the loops. Returns its cycles (from 0x0b30 to 0x2110).
	void RunStrip(Strip& s)
	{
		const Batch& t = s.t;
		const u32 tris = t.n - 2, n = t.n;
		u8* const mem = s.mem;

		// 16 triangles at a time: outside at once (2 * (a & b & c) > a | b | c), whole (a | b | c is 0), or to be cut; and the cycles of the
		// first by the plane that throws them out: 56 near, 58 far, 68 -y, 75 +y, 82 -x, 88 +x.
		u64 near_out = 0, other_out = 0, whole = 0;
		{
			const __m128i cost_low = _mm_setr_epi8(0, 88, 82, 82, 75, 75, 75, 75, 68, 68, 68, 68, 68, 68, 68, 68);
			__m128i sum = _mm_setzero_si128();
			for (u32 i = 0; i < tris; i += 16)
			{
				const __m128i a = _mm_load_si128(reinterpret_cast<const __m128i*>(s.v.code + i));
				const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.v.code + i + 1));
				const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.v.code + i + 2));
				const __m128i u = _mm_or_si128(_mm_or_si128(a, b), c), both = _mm_and_si128(_mm_and_si128(a, b), c);
				__m128i out = _mm_cmpgt_epi8(_mm_add_epi8(both, both), u);
				if (tris - i < 16)
					out = _mm_and_si128(out, _mm_cmpgt_epi8(_mm_set1_epi8(static_cast<char>(tris - i)),
											 _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15)));
				const __m128i over15 = _mm_cmpgt_epi8(u, _mm_set1_epi8(15)), over31 = _mm_cmpgt_epi8(u, _mm_set1_epi8(31));
				__m128i cost = _mm_shuffle_epi8(cost_low, _mm_and_si128(u, _mm_set1_epi8(15)));
				cost = _mm_blendv_epi8(cost, _mm_set1_epi8(58), over15);
				cost = _mm_blendv_epi8(cost, _mm_set1_epi8(56), over31);
				sum = _mm_add_epi64(sum, _mm_sad_epu8(_mm_and_si128(cost, out), _mm_setzero_si128()));
				const u32 all_out = static_cast<u32>(_mm_movemask_epi8(out)), near = static_cast<u32>(_mm_movemask_epi8(_mm_and_si128(out, over31)));
				near_out |= static_cast<u64>(near) << i;
				other_out |= static_cast<u64>(all_out & ~near) << i;
				whole |= static_cast<u64>(static_cast<u32>(_mm_movemask_epi8(_mm_cmpeq_epi8(u, _mm_setzero_si128())))) << i;
			}
			if (s.v.odd) [[unlikely]] // every triangle as the program does it
				near_out = other_out = 0;
			else
				s.cyc += static_cast<u32>(_mm_cvtsi128_si32(sum)) + static_cast<u32>(_mm_extract_epi32(sum, 2));
		}
		const u64 span = Span(0, tris);
		whole &= span;
		s.near_out = near_out;
		s.other_out = other_out;
		s.whole = whole;
		s.r.clean += static_cast<u32>(__builtin_popcountll(near_out | other_out));
		s.r.taken += static_cast<u32>(__builtin_popcountll(whole));

		// Vertex n (past the end) is read when the triangle before the last ends, or at 0x0be8 if a packet went out then. With TOP 0xe0 and 56
		// vertices it is the first qword of the first output buffer: that triangle's scratch, if that's where it is.
		__m128 past = _mm_setzero_ps();
		bool have_past = false;
		const auto read_past = [&] {
			have_past = true;
			past = (t.top + 4 * n == s.out && s.entry != tris - 1) ? s.v.t[tris - 1] : Ld(mem, t.top + 4 * n);
			if (s.v.odd && t.top + 4 * n == s.out && s.entry == tris - 2) [[unlikely]] // the first triangle's goes there with its -0s
				past = TransformAny(t, Ld(mem, t.top + 4 * (tris - 1)));
		};
		Enter(s, 0);
		bool full = false; // the last triangle filled the list: 0x1430 and 0x1438 don't run
		bool cut_before = false; // the last triangle done was cut (or thrown out)
		u64 todo = span & ~(near_out | other_out);
		// With odd numbers, 0x0b30's transforms aren't those the strip goes on with (from the second on a zero is added, which turns a -0 into 0).
		const auto raw = [&](u32 k) {
			for (u32 i = k; i < k + 3; i++)
				s.v.t[i] = TransformAny(t, Ld(mem, t.top + 4 * i));
		};
		const auto plus_zero = [&](u32 k) {
			for (u32 i = k; i < k + 3; i++)
				s.v.t[i] = _mm_add_ps(s.v.t[i], _mm_setzero_ps());
		};
		if (s.v.odd) [[unlikely]]
		{
			for (u32 i = 0; i < n; i++)
				s.v.t[i] = _mm_add_ps(s.v.t[i], _mm_setzero_ps());
			raw(0);
		}
		u32 before = ~0u; // the last triangle that left the strip whole
		while (todo)
		{
			const u32 k = static_cast<u32>(__builtin_ctzll(todo));
			todo &= todo - 1;
			if (k == tris - 1)
				read_past();
			const bool broken = before != k - 1 || k == s.entry;
			if ((whole >> k) & 1)
			{
				Take(s, k, broken);
				before = k;
				cut_before = false;
			}
			else
			{
				SettleFor(s, k, ((s.v.code[k] | s.v.code[k + 1] | s.v.code[k + 2]) & 0x20) != 0);
				s.r.cut++;
				if (!Cut(s, k, broken))
					s.r.empty++;
				s.from = k + 1;
				cut_before = true;
			}
			if (s.v.odd && k == s.entry) [[unlikely]]
			{
				if (!cut_before) // its scratch, with the numbers as they were
				{
					Settle(s, k + 1);
					s.Put(16, _mm_add_ps(s.v.t[k], _mm_setzero_ps()));
				}
				plus_zero(k);
			}
			if (s.vi7 >= kListFull) [[unlikely]]
			{
				s.cyc -= 2; // 0x1430-0x1438
				if (k == tris - 1)
				{
					full = true;
					break;
				}
				Settle(s, k + 1);
				s.cyc += 4;
				Send(s);
				s.cyc += 2;
				Enter(s, k + 1);
				if (s.v.odd) [[unlikely]]
					raw(k + 1);
			}
		}
		if (!have_past)
			read_past();
		const bool last_cut = s.from == tris;
		Settle(s, tris);

		// What every triangle leaves, for the last one: the next three vertices and their codes, and the one after them, just loaded.
		const __m128 zero = _mm_setzero_ps();
		const __m128 tn = TransformAny(t, past);
		{
			const u32 k = tris - 1;
			__m128 code1 = _mm_add_ps(s.Code(s.v.t[k + 1]), zero);
			const __m128 code2 = _mm_add_ps(s.Code(s.v.t[k + 2]), zero);
			if (s.entry == k) // the first triangle's own numbers come straight from the product: a -0 stays
				code1 = s.Code(s.v.odd ? TransformAny(t, Ld(mem, t.top + 4 * (k + 1))) : s.v.t[k + 1]);
			s.Put(1, _mm_blend_ps(t.tag, code1, 0x1));
			const __m128 v25 = s.Get(25);
			s.Put(23, _mm_blend_ps(code2, _mm_add_ps(v25, zero), 0x8));
			const __m128 scaled = MulO(Cl(tn, t.limits), t.scale);
			__m128 z = MulO(t.za, All<3>(tn));
			if (!full)
				z = _mm_add_ps(z, t.zb);
			s.Put(25, _mm_blend_ps(_mm_blend_ps(scaled, z, 0x4), v25, 0x8));
			s.Put(3, _mm_add_ps(s.v.t[k + 1], zero));
			s.Put(4, _mm_add_ps(s.v.t[k + 2], zero));
			s.Put(5, _mm_add_ps(tn, zero));
			s.Put(15, Ld(mem, t.top + 4 * (n + 1)));
			if (!full)
			{
				s.Put(18, s.Get(4));
				s.hist = (s.hist << 6) & 0xffffff;
			}
			else if (!last_cut)
				s.Put(18, s.v.t[k + 1]);
			s.Put(24, _mm_blend_ps(t.scale, s.Get(24), 0x8));
			const __m128 c1021 = Ld(mem, 1021), c1022 = Ld(mem, 1022);
			s.Put(26, _mm_blend_ps(c1021, t.sx, 0x1));
			s.Put(27, _mm_blend_ps(c1022, t.sy, 0x1));
		}
		s.cyc += 4; // 0x1440
		s.vu.VI[1].US[0] = kList;
		s.vu.VI[3].US[0] = s.vi3;
		s.vu.VI[7].US[0] = static_cast<u16>(s.vi7);
		s.vu.VI[10].US[0] = s.vu.VI[11].US[0] = static_cast<u16>(t.top + 4 * n);
		if (s.vi9 >= 3)
		{
			s.vu.VI[2].US[0] = 0x8000;
			s.vu.VI[8].US[0] = 0x1470 / 8;
			s.vu.VI[9].US[0] = static_cast<u16>(s.vi9 | 0x8000);
			Send(s);
		}
		else
		{
			s.vu.VI[2].US[0] = 0xc0;
			s.vu.VI[4].US[0] = s.vi4;
			s.vu.VI[5].US[0] = static_cast<u16>(s.vi9 - 3);
			s.vu.VI[8].US[0] = s.vi8;
			s.vu.VI[9].US[0] = static_cast<u16>(s.vi9);
			s.vu.VI[REG_Q].UL = LaneU(Quot(_mm_set1_ps(1.0f), s.den));
			s.r.div_flag = DivFlag(0x3f800000, LaneU(s.den));
		}
		s.vu.VI[REG_CLIP_FLAG].UL = s.hist;
		for (int i = 0; i < 4; i++)
			s.vu.micro_clipflags[i] = s.hist;
	}

	// A run here, in the program's order. false: left to microVU, nothing written.
	__attribute__((noinline)) bool Run(VURegs& vu, u32 top, u32 itop, bool start, const Kicker& kick, Result& r)
	{
		Batch t;
		t.limits = CHECK_VU_OVERFLOW(1);
		u32 cyc = 0;
		if (!Prep(vu, top, itop, start, t, r, cyc))
			return false;
		u8* const mem = vu.Mem;
		const u32 twin = vu.VI[12].US[0], next = vu.VI[13].US[0], out = vu.VI[14].US[0];
		cyc += t.lit ? 64 + (t.twelve ? 69 : 60) * t.turns : 46 + 34 * t.turns;
		if (!t.whole_positions)
			cyc -= 2;
		const bool usual = t.whole_positions && t.lit && !t.twelve;
		u32 new12 = next, new13 = out, new14 = twin;
		if (r.strip)
		{
			Verts v;
			std::memset(v.code + t.r4, 0, sizeof(v.code) - t.r4);
			(usual ? Vertices<true, true> : Vertices<true, false>)(mem, t, &v, 0, 0);
			LoopRegisters(vu, t);
			Strip s{vu, mem, t, v, kick, r, out, twin, next, 0, 0, cyc, 0, 0, 0, 0, 0, 0, 0, 0, 0, _mm_set1_ps(1.0f)};
			RunStrip(s);
			cyc = s.cyc;
			new12 = s.twin;
			new13 = s.next;
			new14 = s.out;
		}
		else
		{
			(usual ? Vertices<false, true> : Vertices<false, false>)(mem, t, nullptr, out, twin);
			St(mem, out, _mm_blend_ps(t.tag, AsF(_mm_cvtsi32_si128(static_cast<int>(t.n | 0x8000))), 0x1));
			LoopRegisters(vu, t);
			cyc += PlainEnd(vu, t, out, twin, r);
			kick(out);
			r.kick_vi = out;
			r.kicks = 1;
			r.list = t.n;
			vu.VI[1].US[0] = vu.VI[11].US[0] = static_cast<u16>(top);
			vu.VI[3].US[0] = static_cast<u16>(top + 4 * t.r4 + 0x10);
			vu.VI[10].US[0] = static_cast<u16>(top + 4 * t.n);
		}
		vu.VI[12].US[0] = static_cast<u16>(new12);
		vu.VI[13].US[0] = static_cast<u16>(new13);
		vu.VI[14].US[0] = static_cast<u16>(new14);
		vu.VI[15].US[0] = 0x148 / 8;
		vu.VI[REG_I].UL = 0x437f0000;
		vu.pending_q = vu.VI[REG_Q].UL;
		vu.VI[REG_TPC].UL = 0x2120 / 8;
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		vu.cycle = cyc + kEndCycles;
		return true;
	}

	bool RunHand(VURegs& vu, u32 top, u32 itop, bool start, bool live, KickLog* log, Result& r)
	{
		// With microVU's clamps (vu1Overflow) or without them, but not its extra ones; the rounding towards zero with denormals as zero.
		const u32 mxcsr = EmuConfig.Cpu.VU1FPCR.bitmask;
		if (CHECK_VU_EXTRA_OVERFLOW(1) || CHECK_VU_SIGN_OVERFLOW(1) || EmuConfig.Gamefixes.IbitHack ||
			EmuConfig.Gamefixes.XgKickHack || (mxcsr & 0xe040) != 0xe040)
		{
			r.reason = kConfig;
			static bool s_told = false;
			if (!s_told)
			{
				s_told = true;
				printf("[vu1bully] ajustes que no sabe: límites extra %d, límites con signo %d, IbitHack %d, XgKickHack %d, MXCSR %04x\n",
					CHECK_VU_EXTRA_OVERFLOW(1) ? 1 : 0, CHECK_VU_SIGN_OVERFLOW(1) ? 1 : 0, EmuConfig.Gamefixes.IbitHack ? 1 : 0,
					EmuConfig.Gamefixes.XgKickHack ? 1 : 0, mxcsr);
				fflush(stdout);
			}
			return false;
		}
		const Kicker kick{vu.Mem, live, log};
		r.kick_vi = ForjaVU1ManoKickVI(); // a run without an XGKICK leaves the one before
		const u32 csr = _mm_getcsr();
		_mm_setcsr(mxcsr);
		const bool done = Run(vu, top, itop, start, kick, r);
		_mm_setcsr(csr);
		return done;
	}

	// The code this knows, by its FNV-1a hash (the game's bytes stay on the PC), looked at again whenever VU1 microcode was cleared or
	// uploaded, and every 65536 runs anyway (as in ForjaVU1Mano.cpp).
	struct Chunk
	{
		u32 addr, size;
		u64 hash;
	};
	constexpr Chunk s_draw_code[] = {
		{0x0148, 1296, 0xc76bc0b157bb6902ull}, // the three loops
		{0x08a0, 656, 0x70956a1fff89fba4ull}, // the plain draw
		{0x0b30, 2416, 0x5132a6bef77128ceull}, // the clipped strip
		{0x2110, 16, 0x10ab2bb7d8343bcaull}, // the end
		{0x2120, 16, 0x2aa116029d0c7d60ull}, // the start
		{0x2130, 512, 0x16b54a54e46bb8ebull}, // the list to a packet
	};
	constexpr Chunk s_start_code[] = {{0x0000, 328, 0xc4d6fd298a6f8b9full}}; // the matrix, before the first draw
	template <u32 N>
	constexpr u32 ChunkBytes(const Chunk (&t)[N])
	{
		u32 n = 0;
		for (u32 i = 0; i < N; i++)
			n += t[i].size;
		return n;
	}
	u64 s_code_looks = 0; // times the whole code was compared
	template <u32 CHUNKS, u32 BYTES>
	struct CodeCheck
	{
		const Chunk (&chunks)[CHUNKS];
		u32 gen, runs;
		bool ok, have;
		alignas(16) u8 good[BYTES];

		bool Same() const
		{
			u32 at = 0;
			for (const Chunk& t : chunks)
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
			s_code_looks++;
			if (have) // seen once with the right hash: with other bytes it's another draw's (four of them take turns)
				return ok = Same();
			for (const Chunk& t : chunks)
				if (Fnv1a(VU1.Micro + t.addr, t.size) != t.hash)
					return ok = false;
			u32 at = 0;
			for (const Chunk& t : chunks)
			{
				std::memcpy(good + at, VU1.Micro + t.addr, t.size);
				at += t.size;
			}
			have = true;
			return ok = true;
		}
	};
	CodeCheck<std::size(s_draw_code), ChunkBytes(s_draw_code)> DrawCode{s_draw_code, ~0u, 0, false, false, {}};
	CodeCheck<std::size(s_start_code), ChunkBytes(s_start_code)> StartCode{s_start_code, ~0u, 0, false, false, {}};

	// The VU thread's tallies.
	struct Stats
	{
		u64 runs, other_code, hand, started, strips, reasons[kReasons]; // hand: done here; started: of those, from 0x0000
		u64 clean, taken, cut, empty, kicks, list;
		u64 checked, checked_strips, checked_cut, bad, fields[fFields], other_mac, other_status, other_q;
		u64 ticks_hand, ticks_mvu, live_ticks, live_n;
		// microVU's while it does all the runs (mode 1, and side A in mode 3). In mode 2 it only does the compared ones: on the PS4 (359)
		// those take twice as long, its code out of the caches, and the first 256 also have its compiling.
		u64 warm_ticks, warm_n;
		bool armed, off;
	};
	Stats s_st{}, s_was{};
	alignas(64) VURegs s_copy;
	alignas(64) u8 s_mem[0x4000];
	u32 s_pick = 0x6c078965u, s_logged = 0;
	KickLog s_kicks_hand, s_kicks_mvu;
	void NoteMvuKick(u32 addr) { NoteKick(s_kicks_mvu, VU1.Mem, addr); }
	constexpr u32 kArm = 256; // clean comparisons before it is used
	// And before one run in 1024 is compared, instead of one in 256: a comparison takes ~17 runs' time (the copies, and microVU with its code
	// out of the caches: 71,000 ticks on the PS4 in the 359), ~7 % of all the time this takes at one in 256.
	constexpr u32 kTrust = 4096;

	// The log's line, every ~5 s (or now, when something changes). The counts are since the game's start, the rates since the last line.
	void Report(bool now)
	{
		static std::chrono::steady_clock::time_point s_last;
		static u64 s_last_tsc = 0;
		const Stats& s = s_st;
		const auto t = std::chrono::steady_clock::now();
		const u64 tsc = __builtin_ia32_rdtsc();
		const bool first = s_last_tsc == 0;
		const double secs = first ? 0.0 : std::chrono::duration<double>(t - s_last).count();
		if (!now && !first && secs < 5.0)
			return;
		static u64 s_last_looks = 0;
		const int mode = g_forja_vu1_mano_bully.load(std::memory_order_relaxed);
		const auto ull = [](u64 v) { return static_cast<unsigned long long>(v); };
		const auto per = [](u64 a, u64 n) { return n ? static_cast<double>(a) / static_cast<double>(n) : 0.0; };
		const auto rate = [&](u64 a, u64 b) { return secs > 0.0 ? static_cast<double>(a - b) / secs : 0.0; };
		const double live = per(s.live_ticks, s.live_n), mvu = per(s.ticks_mvu, s.checked), warm = per(s.warm_ticks, s.warm_n);
		const double saved = (!first && live > 0.0 && warm > 0.0 && tsc > s_last_tsc) ?
								 100.0 * static_cast<double>(s.hand - s_was.hand) * (warm - live) / static_cast<double>(tsc - s_last_tsc) : 0.0;
		u64 left = 0;
		for (const u64 r : s.reasons)
			left += r;
		printf("[vu1bully] modo %d%s | corridas %llu (%.0f/s): a mano %llu (%.0f/s; desde 0x0000 %llu, con recorte %llu), otro código %llu, al "
			   "microVU %llu (",
			mode, s.off ? ", APAGADO por diferencia" : s.armed ? (mode == 3 ? ", usando en el lado B" : ", usando") : ", comparando", ull(s.runs),
			rate(s.runs, s_was.runs), ull(s.hand), rate(s.hand, s_was.hand), ull(s.started), ull(s.strips), ull(s.other_code), ull(left));
		for (int i = 0; i < kReasons; i++)
			printf("%s%s %llu", i ? ", " : "", s_reason_names[i], ull(s.reasons[i]));
		printf(") | comparadas %llu (con recorte %llu, con triángulos cortados %llu): malas %llu", ull(s.checked), ull(s.checked_strips),
			ull(s.checked_cut), ull(s.bad));
		if (s.bad)
		{
			printf(" (");
			for (int i = 0; i < fFields; i++)
				printf("%s%s %llu", i ? ", " : "", s_field_names[i], ull(s.fields[i]));
			printf(")");
		}
		printf("; toleradas: otra MAC %llu, otro estado %llu, otra Q anterior %llu | por corrida comparada: a mano %.0f tics, microVU "
			   "%.0f (x%.2f) | "
			   "en uso %.0f tics (%llu medidas), microVU haciéndolas todas %.0f (%llu medidas)",
			ull(s.other_mac), ull(s.other_status), ull(s.other_q), per(s.ticks_hand, s.checked), mvu,
			s.ticks_hand ? static_cast<double>(s.ticks_mvu) / static_cast<double>(s.ticks_hand) : 0.0, live, ull(s.live_n), warm,
			ull(s.warm_n));
		if (live > 0.0 && warm > 0.0)
			printf(": ahorra %.1f %% del reloj del hilo", saved);
		printf("\n");
		const u64 strips = s.strips - s_was.strips, tris = (s.clean - s_was.clean) + (s.taken - s_was.taken) + (s.cut - s_was.cut);
		const auto part = [&](u64 a, u64 b) { return tris ? 100.0 * static_cast<double>(a - b) / static_cast<double>(tris) : 0.0; };
		printf("[vu1bully] triángulos por corrida con recorte %.1f: fuera de una vez %.1f %%, enteros %.1f %%, cortados %.1f %% (quedan en nada "
			   "%.1f %%) | XGKICK por corrida %.2f, vértices al GS %.1f | subidas de microcódigo vistas %.0f/s\n",
			per(tris, strips), part(s.clean, s_was.clean), part(s.taken, s_was.taken), part(s.cut, s_was.cut), part(s.empty, s_was.empty),
			per(s.kicks - s_was.kicks, s.hand - s_was.hand), per(s.list - s_was.list, s.hand - s_was.hand), rate(s_code_looks, s_last_looks));
		fflush(stdout);
		s_last = t;
		s_last_tsc = tsc;
		s_last_looks = s_code_looks;
		s_was = s;
	}

	void LogBad(Field f, const Result& r, u32 top, int idx, u32 hand, u32 mvu)
	{
		if (s_logged >= 24)
			return;
		s_logged++;
		printf("[vu1bully] diferencia #%u en %s[%d]: a mano %08x, microVU %08x (%s, desde %s, vértices %u, TOP %03x, fuera %u, enteros %u, "
			   "cortados %u, XGKICK %u)\n",
			s_logged, s_field_names[f], idx, hand, mvu, r.strip ? "con recorte" : "directo", r.start ? "0x0000" : "0x2120", r.n, top & 0x3ff,
			r.clean, r.taken, r.cut, r.kicks);
		fflush(stdout);
	}

	// The run by hand (on s_copy and s_mem) against microVU's (on VU1). true: the same.
	bool Compare(const Result& r, u32 top)
	{
		Stats& s = s_st;
		bool wrong[fFields] = {};
		const auto mark = [&](Field f, int idx, u32 a, u32 b) {
			if (!wrong[f])
				LogBad(f, r, top, idx, a, b);
			wrong[f] = true;
		};
		if (std::memcmp(s_mem, VU1.Mem, 0x4000) != 0)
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
		const auto same = [&](Field f, int idx, u32 a, u32 b) {
			if (a != b)
				mark(f, idx, a, b);
		};
		same(fQ, 0, s_copy.VI[REG_Q].UL, VU1.VI[REG_Q].UL);
		same(fP, 0, s_copy.VI[REG_P].UL, VU1.VI[REG_P].UL);
		same(fP, 1, s_copy.pending_p, VU1.pending_p);
		same(fI, 0, s_copy.VI[REG_I].UL, VU1.VI[REG_I].UL);
		same(fClip, 4, s_copy.VI[REG_CLIP_FLAG].UL, VU1.VI[REG_CLIP_FLAG].UL);
		for (int i = 0; i < 4; i++)
			same(fClip, i, s_copy.micro_clipflags[i], VU1.micro_clipflags[i]);
		same(fTPC, 0, s_copy.VI[REG_TPC].UL, VU1.VI[REG_TPC].UL);
		same(fCycles, 0, static_cast<u32>(s_copy.cycle), static_cast<u32>(VU1.cycle));
		same(fKick, 0, r.kick_vi & 0xffff, ForjaVU1ManoKickVI() & 0xffff);
		same(fKick, 1, r.div_flag, ForjaVU1ManoDivFlag());
		if (s_kicks_hand.n != s_kicks_mvu.n)
			mark(fKick, 100, s_kicks_hand.n, s_kicks_mvu.n);
		else if (s_kicks_hand.all != s_kicks_mvu.all)
		{
			u32 k = 0;
			while (k < 24 && k < s_kicks_hand.n && s_kicks_hand.each[k] == s_kicks_mvu.each[k])
				k++;
			mark(fKick, static_cast<int>(k + 2), 0, 0); // which one
		}
		bool any = false;
		for (int f = 0; f < fFields; f++)
			if (wrong[f])
			{
				s.fields[f]++;
				any = true;
			}
		if (any)
			s.bad++;
		// Tolerated, only counted: nothing reads them before writing them (pending_q is the Q before the last one).
		if (s_copy.pending_q != VU1.pending_q)
			s.other_q++;
		if (s_copy.VI[REG_MAC_FLAG].UL != VU1.VI[REG_MAC_FLAG].UL || std::memcmp(s_copy.micro_macflags, VU1.micro_macflags, 16) != 0)
			s.other_mac++;
		if (s_copy.VI[REG_STATUS_FLAG].UL != VU1.VI[REG_STATUS_FLAG].UL ||
			std::memcmp(s_copy.micro_statusflags, VU1.micro_statusflags, 16) != 0)
			s.other_status++;
		return !any;
	}

	// A run compared: by hand on a copy, then microVU's on VU1 (the one kept). false: this doesn't do it, and microVU didn't run.
	bool CheckRun(u32 run_cycles, u32 top, u32 itop, bool start, int mode)
	{
		Stats& s = s_st;
		Result r{};
		std::memcpy(static_cast<void*>(&s_copy), &VU1, sizeof(VURegs));
		std::memcpy(s_mem, VU1.Mem, sizeof(s_mem));
		s_copy.Mem = s_mem;
		s_kicks_hand.n = s_kicks_mvu.n = 0;
		s_kicks_hand.all = s_kicks_mvu.all = 0;
		const u64 t0 = __builtin_ia32_rdtsc();
		const bool done = RunHand(s_copy, top, itop, start, false, &s_kicks_hand, r);
		const u64 t1 = __builtin_ia32_rdtsc();
		if (!done)
		{
			s.reasons[r.reason]++;
			return false;
		}
		g_forja_vu1_kick_hook = NoteMvuKick;
		CpuVU1->Execute(run_cycles);
		g_forja_vu1_kick_hook = nullptr;
		const u64 t2 = __builtin_ia32_rdtsc();
		s.checked++;
		s.checked_strips += r.strip;
		s.checked_cut += r.cut != 0;
		s.ticks_hand += t1 - t0;
		s.ticks_mvu += t2 - t1;
		if (mode == 1 && s.checked > kArm)
		{
			s.warm_ticks += t2 - t1;
			s.warm_n++;
		}
		if (!Compare(r, top))
		{
			if (mode >= 2) // mode 1 goes on comparing: the count tells how often (as in ForjaVU1Mano.cpp)
			{
				s.off = true;
				s.armed = false;
				printf("[vu1bully] una diferencia: todo vuelve al microVU por esta sesión\n");
				Report(true);
			}
		}
		else if (mode >= 2 && !s.armed && s.bad == 0 && s.checked >= kArm)
		{
			s.armed = true;
			printf("[vu1bully] %u corridas comparadas sin ninguna diferencia: desde ahora a mano%s\n", kArm, mode == 3 ? " (en el lado B)" : "");
			Report(true);
		}
		return true;
	}
} // namespace

bool ForjaVU1ManoBully(u32 run_cycles, u32 top, u32 itop, u32 start_pc)
{
	Stats& s = s_st;
	const int mode = g_forja_vu1_mano_bully.load(std::memory_order_relaxed);
	const bool start = start_pc == 0;
	top &= 0x3ff;
	if ((start && !StartCode()) || !DrawCode()) // the microcode of another draw (or of another game)
	{
		s.other_code++;
		return false;
	}
	s.runs++;
	if ((s.runs & 0x3fff) == 0)
		Report(false);
	if (s.off)
		return false;
	s_pick = s_pick * 1664525u + 1013904223u;
	if (mode == 3 && s.armed && g_forja_copia_ab.load(std::memory_order_relaxed) != 1) // side A: microVU's, whole
	{
		if (((s_pick >> 12) & 63) != 0)
			return false;
		const u64 t0 = __builtin_ia32_rdtsc(); // one in 64, to know what it takes
		CpuVU1->Execute(run_cycles);
		s.warm_ticks += __builtin_ia32_rdtsc() - t0;
		s.warm_n++;
		return true;
	}
	if (mode == 1 ? (s_pick >> 26) == 0 : (!s.armed || (s_pick >> (s.checked < kTrust ? 24 : 22)) == 0))
		return CheckRun(run_cycles, top, itop, start, mode);
	if (mode == 1)
		return false;
	Result r{};
	const bool timed = ((s_pick >> 12) & 63) == 0; // one in 64, whole
	const u64 t0 = timed ? __builtin_ia32_rdtsc() : 0;
	if (!RunHand(VU1, top, itop, start, true, nullptr, r))
	{
		s.reasons[r.reason]++;
		return false;
	}
	ForjaVU1ManoEnd(r.kick_vi, r.div_flag);
	s.hand++;
	s.started += r.start;
	s.strips += r.strip;
	s.clean += r.clean;
	s.taken += r.taken;
	s.cut += r.cut;
	s.empty += r.empty;
	s.kicks += r.kicks;
	s.list += r.list;
	if (timed)
	{
		s.live_ticks += __builtin_ia32_rdtsc() - t0;
		s.live_n++;
	}
	return true;
}
