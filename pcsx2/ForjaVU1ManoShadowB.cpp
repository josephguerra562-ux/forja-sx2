// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 362 in the app, "VU1 a mano (Shadow)", group B: Shadow of the Colossus's VU1 programs that start at 0x0598 and 0x0920 (the vertices moved by
// bones), 0x0970 (their second pass), 0x0080 and 0x0020 (two that only set the state). The frame is ForjaVU1ManoShadow.cpp; how a program
// looks, ForjaVU1ManoShadowComun.h.
//
// 0x0598 and 0x0920, the same routine (0x10e0). Input at TOP, n vertices of 5 qwords: position, normal, ST (the two in fixed point), RGBA
// (integers) and the bones: in each lane a matrix (the whole part, 4 qwords each from 0) and its weight (the rest), and in .w how many, 1 to 3;
// the program adds one more, always of weight 0. For each vertex: position and normal by the bones, written back over the input; the screen
// (vf1-vf4) and 1/w, the fog, the light (vf13-vf16, and the colours at 988-991) by its RGBA; the clip flag (vf5-vf8); three qwords out.
// By hand the bones go a vertex at a time and the rest four at a time, which is where the time was: one division for the four.
//
// The program looks at every vertex's clip flag with the two before it: a triangle wholly outside one plane is dropped (its ADC bit), one that
// isn't is marked, and with something marked a second pass (0x1528) looks at each one's winding and sends the ones that face us to a clipper
// (0x15b8, 0x2e00). That clipper isn't here: a run with a triangle for it goes to microVU whole, told before anything is written (the dumps
// have none).
//
// 0x0970 draws again what 0x0920 left (its transformed vertices, over the input), with a texture by the angle between the normal and the
// line of sight.
//
// Nothing is approximate: the arithmetic is microVU's, operation by operation, under the VU1's MXCSR (towards zero, denormals as zero). The
// numbers that reach the vertices are checked, before anything is written, to be finite: with that rounding no sum or product of finite numbers
// is an infinity or a NaN, so microVU's operand clamps (the game runs without them) would change nothing and the order of the operands doesn't
// matter. The sums of zeros that only decide a zero's sign are left out where nothing can see it; a vertex that comes out with a negative zero
// (only by underflow) isn't taken. The exception is the vertex past the last one, whatever is there: the program loads it and leaves
// it half done in the registers, and it's done as microVU would, operand by operand.

#include "ForjaVU1ManoShadowComun.h"

namespace
{
	using namespace ForjaShadow;

	constexpr u32 kMost = 20; // vertices of a run (the double buffer at 0x200 and 0x265 holds no more)
	constexpr u32 kAbove = 928; // from here on, the constants: neither the input nor the output gets here

	FORJA_HOT __m128 L4(const u8* p) { return _mm_load_ps(reinterpret_cast<const float*>(p)); }
	FORJA_HOT void S4(u8* p, __m128 v) { _mm_store_ps(reinterpret_cast<float*>(p), v); }
	FORJA_HOT __m128 One4(const float* p) { return _mm_broadcast_ss(p); }
	FORJA_HOT __m128 One4(const u8* p) { return _mm_broadcast_ss(reinterpret_cast<const float*>(p)); }
	FORJA_HOT u32 L32(const u8* p)
	{
		u32 v;
		std::memcpy(&v, p, 4);
		return v;
	}
	FORJA_HOT __m128 MaxI(__m128 a, __m128 b) { return AsF(_mm_max_epi32(AsI(a), AsI(b))); }
	FORJA_HOT __m128 MinI(__m128 a, __m128 b) { return AsF(_mm_min_epi32(AsI(a), AsI(b))); }
	FORJA_HOT __m128 MaxU(__m128 a, __m128 b) { return AsF(_mm_max_epu32(AsI(a), AsI(b))); }
	FORJA_HOT __m128 Mag(__m128 v) { return _mm_and_ps(v, Bits(k_abs)); }
	// Any lane of v (magnitudes: no signs) that is an infinity or a NaN.
	FORJA_HOT bool NotFinite(__m128 v) { return _mm_movemask_ps(AsF(_mm_cmpgt_epi32(AsI(v), _mm_set1_epi32(0x7f7fffff)))) != 0; }

	// (x y z w) of four vertices and back.
	FORJA_HOT void Turn(__m128& a, __m128& b, __m128& c, __m128& d)
	{
		const __m128 t0 = _mm_unpacklo_ps(a, b), t1 = _mm_unpacklo_ps(c, d), t2 = _mm_unpackhi_ps(a, b), t3 = _mm_unpackhi_ps(c, d);
		a = _mm_movelh_ps(t0, t1);
		b = _mm_movehl_ps(t1, t0);
		c = _mm_movelh_ps(t2, t3);
		d = _mm_movehl_ps(t3, t2);
	}
	FORJA_HOT void TurnXyz(__m128 a, __m128 b, __m128 c, __m128 d, __m128& x, __m128& y, __m128& z)
	{
		const __m128 t0 = _mm_unpacklo_ps(a, b), t1 = _mm_unpacklo_ps(c, d);
		x = _mm_movelh_ps(t0, t1);
		y = _mm_movehl_ps(t1, t0);
		z = _mm_movelh_ps(_mm_unpackhi_ps(a, b), _mm_unpackhi_ps(c, d));
	}

	// A lane of a matrix (its columns' floats, c) times (x, y, z, 1), for four vertices, added up in the program's order.
	template <int L>
	FORJA_HOT __m128 Row(const float* c, __m128 x, __m128 y, __m128 z)
	{
		__m128 a = _mm_mul_ps(One4(c + L), x);
		a = _mm_add_ps(a, _mm_mul_ps(One4(c + 4 + L), y));
		a = _mm_add_ps(a, _mm_mul_ps(One4(c + 8 + L), z));
		return _mm_add_ps(a, One4(c + 12 + L));
	}

	FORJA_HOT bool SameClips(const VURegs& vu)
	{
		const u32 c = vu.micro_clipflags[0];
		return vu.micro_clipflags[1] == c && vu.micro_clipflags[2] == c && vu.micro_clipflags[3] == c;
	}
	FORJA_HOT void EndRun(VURegs& vu, u32 end, u32 cycles) // end: the address of the instruction with the E bit
	{
		vu.VI[REG_TPC].UL = (end + 16) / 8;
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		vu.cycle = cycles;
	}

	// ---- 0x0080 and 0x0020: copies.

	// 0x0080 with 0x0558 of the first upload (fixed geometry): vf17 from two places, 1011.x to 1011.w, 1008 to 928, and an XGKICK.
	bool Run0080U1(VURegs& vu, const Kicker& kick, Run& r)
	{
		u8* const mem = vu.Mem;
		const u16 vi10 = LdVI(mem, 1011, 0);
		const __m128 vf26 = L4(mem + 1008 * 16);
		vu.VI[10].US[0] = vi10;
		vu.VI[9].US[0] = 0x3f4;
		SetReg(vu.VF[26], vf26);
		SetReg(vu.VF[17], _mm_blend_ps(L4(mem + 976 * 16), L4(mem + 996 * 16), 0x6));
		StVI(mem, 1011, 3, vi10);
		S4(mem + 928 * 16, vf26);
		kick(0x3f4);
		r.kick_vi = 0x3f4;
		EndRun(vu, 0x05a0, 13);
		return true;
	}
	// The same start in the second one (vertices moved by bones).
	bool Run0080U2(VURegs& vu, const Kicker& kick, Run& r)
	{
		u8* const mem = vu.Mem;
		const __m128 vf26 = L4(mem + 1008 * 16);
		vu.VI[9].US[0] = 0x3f4;
		SetReg(vu.VF[26], vf26);
		SetReg(vu.VF[17], L4(mem + 976 * 16));
		S4(mem + 928 * 16, vf26);
		kick(0x3f4);
		r.kick_vi = 0x3f4;
		EndRun(vu, 0x0588, 12);
		return true;
	}
	template <u32 END>
	bool Run0020(VURegs& vu, const Kicker&, Run&)
	{
		u8* const mem = vu.Mem;
		const __m128 vf26 = L4(mem + 1008 * 16);
		vu.VI[4].US[0] = 0x3f1;
		vu.VI[5].US[0] = 0x3a0;
		SetReg(vu.VF[26], vf26);
		S4(mem + 928 * 16, vf26);
		EndRun(vu, END, 11);
		return true;
	}

	// ---- The second pass over the marked vertices, 0x1528 and its check at 0x16c0.

	struct Second
	{
		__m128 vf23, vf30, vf31, d1, d2, accx; // the last check's; d1 and d2: vf26.xy and vf27.xy
		u16 vi1, vi10;
		u32 marks;
	};
	// The winding of three output vertices as the check sees it (their XYZF in s): its sign, against the parity of the third one's place
	// (at + 1). true: it goes on; false: to the clipper.
	FORJA_HOT bool Winding(Second& s, u32 at)
	{
		s.vf30 = Itof12(s.vf30);
		s.vf23 = Itof12(s.vf23);
		s.vf31 = Itof12(s.vf31);
		s.d1 = _mm_sub_ps(s.vf23, s.vf30);
		s.d2 = _mm_sub_ps(s.vf31, s.vf23);
		s.accx = _mm_mul_ss(s.d1, _mm_movehdup_ps(s.d2)); // what the accumulator is left with
		const __m128 v = _mm_sub_ss(s.accx, _mm_mul_ss(s.d2, _mm_movehdup_ps(s.d1))); // MSUBy.x
		s.vf23 = _mm_move_ss(s.vf23, v);
		const u32 sign = static_cast<u32>(_mm_movemask_ps(v)) & 1;
		s.vi1 = static_cast<u16>(sign * 2);
		s.vi10 = static_cast<u16>(at + 1);
		return sign == ((at + 1) & 1);
	}
	// The whole pass, only reading (what it looks at, 0x0970 doesn't write). false: a triangle for the clipper, or a mark on one of the first
	// two vertices: 0x0920 never leaves one, and its triangle would have the output's header in it, which 0x0970 writes.
	__attribute__((noinline)) bool SecondPass(const u8* mem, u32 top, u32 out, u32 n, Second& s)
	{
		s.marks = 0;
		const bool all = LdVI(mem, 1011, 2) != 0;
		for (u32 i = 0; i < n; i++)
		{
			s.vi1 = LdVI(mem, out + 1 + 3 * i, 3);
			if (s.vi1 != 0x8000)
				continue;
			s.marks++;
			if (i < 2 || all || LdVI(mem, top + 1 + 5 * i, 3) != 0)
				return false;
			s.vf30 = Ld(mem, out + 3 * i - 3);
			s.vf23 = Ld(mem, out + 3 * i);
			s.vf31 = Ld(mem, out + 3 * i + 3);
			if (!Winding(s, i))
				return false;
		}
		return true;
	}
	// Its registers (vf26.zw and vf27.zw stay), 1017.x and its cycles.
	__attribute__((noinline)) u32 SecondEnd(VURegs& vu, u32 n, const Second& s)
	{
		StVI(vu.Mem, 1017, 0, static_cast<u16>(n));
		SetReg(vu.VF[23], s.vf23);
		SetReg(vu.VF[30], s.vf30);
		SetReg(vu.VF[31], s.vf31);
		SetReg(vu.VF[26], _mm_blend_ps(Reg(vu.VF[26]), s.d1, 0x3));
		SetReg(vu.VF[27], _mm_blend_ps(Reg(vu.VF[27]), s.d2, 0x3));
		SetReg(vu.ACC, _mm_move_ss(Reg(vu.ACC), s.accx));
		vu.VI[1].US[0] = s.vi1;
		vu.VI[9].US[0] = 2;
		vu.VI[10].US[0] = s.vi10;
		vu.VI[11].US[0] = s.vi10 & 1;
		vu.VI[12].US[0] = 1;
		vu.VI[15].US[0] = 0x1598 / 8;
		return 8 + 8 * n + 38 * s.marks;
	}

	// ---- 0x10e0.

	struct Skinned
	{
		__m128 pos[kMost + 4], nor[kMost + 4]; // vf23 and vf24 of every vertex; the last one repeated up to a multiple of 4
		__m128 x[kMost / 4], y[kMost / 4], z[kMost / 4]; // the positions, by lanes
		__m128 q[kMost / 4]; // 1 / the screen's w
		u8 code[kMost + 4]; // the CLIP of every vertex, if some isn't 0
		u32 turns; // of the bones' loop, in all
		bool out; // some vertex is outside a plane
	};

	// A vertex as the program does it, whatever its bones: for the ones with a weight in the term that is always 0, or a matrix 0 with
	// something in its last row.
	__attribute__((noinline)) void SkinAny(const u8* mem, const u8* in, u32 turns, __m128& pos_out, __m128& nor_out)
	{
		const __m128 vf0 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f), one = _mm_set1_ps(1.0f);
		const __m128 v = L4(in), n = Itof12(L4(in + 16)), w = L4(in + 64);
		alignas(16) s32 at[4];
		alignas(16) float f[4];
		_mm_store_si128(reinterpret_cast<__m128i*>(at), _mm_cvttps_epi32(w));
		_mm_store_ps(f, _mm_sub_ps(w, _mm_cvtepi32_ps(_mm_cvttps_epi32(w))));
		__m128 pos = vf0, nor = vf0;
		for (u32 k = 0; k <= turns; k++)
		{
			const u8* const m = mem + ((static_cast<u32>(at[k]) << 6) & 0x3fc0);
			const __m128 weight = _mm_setr_ps(f[k], f[k], f[k], 1.0f);
			const __m128 p = Xform(L4(m), L4(m + 16), L4(m + 32), L4(m + 48), v, one);
			const __m128 q = Xform(L4(m), L4(m + 16), L4(m + 32), vf0, n, All<3>(n));
			pos = _mm_add_ps(pos, _mm_mul_ps(p, weight));
			nor = _mm_blend_ps(_mm_add_ps(nor, _mm_mul_ps(q, weight)), vf0, 0x8);
		}
		pos_out = pos;
		nor_out = nor;
	}

	// The same for the usual vertex: TURNS bones, and then matrix 0 with a weight of 0, which only adds its last row (0, 0, 0, d: last_w) to
	// the position's w. The normal's w isn't worked out here.
	template <u32 TURNS>
	FORJA_HOT void SkinUsual(const u8* mem, const u8* in, __m128 last_w, __m128& pos_out, __m128& nor_out, __m128& low)
	{
		const __m128 w = L4(in + 64);
		const __m128i at = _mm_cvttps_epi32(w);
		const __m128 f = _mm_blend_ps(_mm_sub_ps(w, _mm_cvtepi32_ps(at)), _mm_set1_ps(1.0f), 0x8); // the w isn't weighted
		const __m128 vx = One4(in), vy = One4(in + 4), vz = One4(in + 8);
		const __m128 vn = Itof12(L4(in + 16));
		const __m128 nx = All<0>(vn), ny = All<1>(vn), nz = All<2>(vn);
		__m128 pos = _mm_blend_ps(_mm_setzero_ps(), _mm_set1_ps(1.0f), 0x8), nor = _mm_setzero_ps(); // vf0 both
		const auto term = [&](u32 index, __m128 weight) __attribute__((always_inline)) {
			const u8* const m = mem + ((index << 6) & 0x3fc0);
			__m128 p = _mm_mul_ps(vx, L4(m)), q = _mm_mul_ps(nx, L4(m));
			p = _mm_add_ps(p, _mm_mul_ps(vy, L4(m + 16)));
			q = _mm_add_ps(q, _mm_mul_ps(ny, L4(m + 16)));
			p = _mm_add_ps(p, _mm_mul_ps(vz, L4(m + 32)));
			q = _mm_add_ps(q, _mm_mul_ps(nz, L4(m + 32)));
			p = _mm_add_ps(p, L4(m + 48));
			pos = _mm_add_ps(pos, _mm_mul_ps(p, weight));
			nor = _mm_add_ps(nor, _mm_mul_ps(q, weight));
		};
		term(static_cast<u32>(_mm_cvtsi128_si32(at)), _mm_shuffle_ps(f, f, 0xc0));
		if (TURNS > 1)
			term(static_cast<u32>(_mm_extract_epi32(at, 1)), _mm_shuffle_ps(f, f, 0xd5));
		if (TURNS > 2)
			term(static_cast<u32>(_mm_extract_epi32(at, 2)), _mm_shuffle_ps(f, f, 0xea));
		if (TURNS > 1) // a sum of 0 and one number can't be a negative zero; of more, by underflow
			low = MinI(low, MinI(pos, nor));
		pos_out = _mm_add_ps(pos, last_w);
		nor_out = nor;
	}

	// The two matrices as the game has them (every dump): vf1-vf4 a screen's (x: a, 0, b, 0; y: 0, c, d, 0; z: 0, 0, e, f; w: 0, 0, 1, 0) and
	// vf5-vf8 a clip's (x: a, 0, 0, 0; y: 0, b, 0, 0; z: 0, 0, c, d; w: 0, 0, 1, 0). Then the products by 0 are left out below (PLAIN): they
	// could only change the sign of a zero, which neither the integers nor the CLIP nor 1 / w (never of 0) can tell.
	FORJA_HOT bool PlainMatrices(const VURegs& vu)
	{
		constexpr u32 m = 0x7fffffff, all = 0xffffffff;
		alignas(16) static constexpr u32 k_not_x[4] = {0, m, m, m}, k_not_y[4] = {m, 0, m, m}, k_not_z[4] = {m, m, 0, m}, k_not_zw[4] = {m, m, 0, 0};
		alignas(16) static constexpr u32 k_w[4] = {0, 0, 0, all}, k_one_w[4] = {0, 0, 0, 0x3f800000};
		const __m128 v3 = Reg(vu.VF[3]), v7 = Reg(vu.VF[7]);
		__m128 o = _mm_and_ps(_mm_or_ps(Reg(vu.VF[1]), Reg(vu.VF[5])), Bits(k_not_x));
		o = _mm_or_ps(o, _mm_and_ps(_mm_or_ps(Reg(vu.VF[2]), Reg(vu.VF[6])), Bits(k_not_y)));
		o = _mm_or_ps(o, _mm_and_ps(_mm_or_ps(Reg(vu.VF[4]), Reg(vu.VF[8])), Bits(k_not_z)));
		o = _mm_or_ps(o, _mm_and_ps(v7, Bits(k_not_zw)));
		o = _mm_or_ps(o, _mm_and_ps(_mm_or_ps(_mm_xor_ps(v3, Bits(k_one_w)), _mm_xor_ps(v7, Bits(k_one_w))), Bits(k_w)));
		return _mm_testz_si128(AsI(o), AsI(o)) != 0;
	}

	// The CLIP of four vertices and their 1 / w (here because the division takes a while, and the next four's bones don't need it).
	// least_w: the least of the w's magnitudes. With a 0 microVU's quotient is FLT_MAX, and near it 16 / w doesn't fit: never seen, not taken.
	template <bool PLAIN>
	FORJA_HOT void ClipFour(const float* screen, const float* clip, Skinned& s, u32 i, __m128& big, __m128& least_w)
	{
		__m128 x, y, z;
		TurnXyz(s.pos[i], s.pos[i + 1], s.pos[i + 2], s.pos[i + 3], x, y, z);
		s.x[i / 4] = x;
		s.y[i / 4] = y;
		s.z[i / 4] = z;
		const __m128 cx = PLAIN ? _mm_mul_ps(One4(clip), x) : Row<0>(clip, x, y, z), cy = PLAIN ? _mm_mul_ps(One4(clip + 5), y) : Row<1>(clip, x, y, z);
		const __m128 cz = PLAIN ? _mm_add_ps(_mm_mul_ps(One4(clip + 10), z), One4(clip + 14)) : Row<2>(clip, x, y, z), cw = PLAIN ? z : Row<3>(clip, x, y, z);
		const __m128 aw = Mag(cw), most = MaxI(MaxI(Mag(cx), Mag(cy)), Mag(cz));
		big = MaxI(big, MaxI(aw, most)); // a position that isn't finite shows in some of them
		const __m128 w = PLAIN ? z : Row<3>(screen, x, y, z);
		s.q[i / 4] = _mm_div_ps(_mm_set1_ps(1.0f), w);
		least_w = MinI(least_w, Mag(w));
		if (_mm_movemask_ps(AsF(_mm_cmpgt_epi32(AsI(most), AsI(aw)))) == 0) [[likely]]
			return;
		if (!s.out)
			std::memset(s.code, 0, sizeof(s.code));
		s.out = true;
		__m128 a = cx, b = cy, c = cz, d = cw;
		Turn(a, b, c, d);
		s.code[i] = static_cast<u8>(ClipBits(a, All<3>(a)));
		s.code[i + 1] = static_cast<u8>(ClipBits(b, All<3>(b)));
		s.code[i + 2] = static_cast<u8>(ClipBits(c, All<3>(c)));
		s.code[i + 3] = static_cast<u8>(ClipBits(d, All<3>(d)));
	}

	// Every position and normal through its bones, and every CLIP. false: something this doesn't take (reason).
	template <bool PLAIN>
	__attribute__((noinline)) bool Skin(const u8* mem, const u8* in, u32 n, u32 limit, const float* screen, const float* clip, Skinned& s, u32& reason)
	{
		const __m128 one = _mm_set1_ps(1.0f), zero = _mm_setzero_ps();
		const bool plain = ((L32(mem + 12) | L32(mem + 28) | L32(mem + 44)) << 1) == 0; // matrix 0's last row
		const __m128 last_w = _mm_blend_ps(zero, L4(mem + 48), 0x8);
		// What is looked at after the loop: the largest weight; the largest magnitude (matrix 0's to begin with); the least of the positions and
		// normals as integers, where a negative zero is the least there is.
		__m128 weights = zero, low = zero, least_w = Bits(k_max);
		__m128 big = MaxI(MaxI(Mag(L4(mem)), Mag(L4(mem + 16))), MaxI(Mag(L4(mem + 32)), Mag(L4(mem + 48))));
		u32 all_turns = 0;
		s.out = false;
		for (u32 i = 0; i < n; i += 4)
		{
			for (u32 k = i; k < i + 4; k++, in += 80)
			{
				if (k >= n) [[unlikely]]
				{
					s.pos[k] = s.pos[k - 1];
					s.nor[k] = s.nor[k - 1];
					continue;
				}
				const u32 turns = L32(in + 76);
				if (turns - 1 > 2) [[unlikely]]
				{
					reason = kCount;
					return false;
				}
				all_turns += turns;
				weights = MaxU(weights, L4(in + 64)); // until it's looked at, an address only has to stay in the memory
				__m128 pos, nor;
				if (!plain || (turns != 3 && L32(in + 64 + 4 * turns) != 0)) [[unlikely]]
				{
					SkinAny(mem, in, turns, s.pos[k], s.nor[k]);
					pos = s.pos[k];
					nor = s.nor[k];
				}
				else if (turns == 1)
					SkinUsual<1>(mem, in, last_w, pos, nor, low);
				else if (turns == 2)
					SkinUsual<2>(mem, in, last_w, pos, nor, low);
				else
					SkinUsual<3>(mem, in, last_w, pos, nor, low);
				s.pos[k] = pos;
				s.nor[k] = _mm_blend_ps(nor, one, 0x8);
				big = MaxI(big, Mag(_mm_blend_ps(nor, pos, 0x8))); // the position's xyz are looked at in the CLIP
			}
			ClipFour<PLAIN>(screen, clip, s, i, big, least_w);
		}
		s.turns = all_turns;
		const __m128i odd = _mm_or_si128(_mm_cmpeq_epi32(AsI(low), AsI(Bits(k_sign))), _mm_cmpgt_epi32(_mm_set1_epi32(0x01800000), AsI(least_w)));
		if (NotFinite(big) || _mm_movemask_ps(AsF(odd)) != 0)
		{
			reason = kNumbers;
			return false;
		}
		// Every weight a number from 0 to the matrices' limit (as integers: the order of the numbers that aren't negative).
		const __m128 most_weight = SplatU(LaneU(_mm_set_ss(static_cast<float>(limit))) - 1);
		if (_mm_movemask_ps(AsF(_mm_cmpeq_epi32(AsI(MaxU(weights, most_weight)), AsI(most_weight)))) != 0xf)
		{
			reason = kPlace;
			return false;
		}
		return true;
	}

	// What the checks at 0x1400 do with every vertex, when some has a clip bit in its last three CLIPs.
	struct Checked
	{
		u8 path[kMost]; // 0 none; 1 no culling tests (the first two); 2 dropped; 3 marked; bit 7: something behind -z
		u32 marks, cycles, hist;
		u16 vi1;
		int last; // the last vertex through them; -1: none
	};
	__attribute__((noinline)) bool Check(const VURegs& vu, const Skinned& s, u32 n, Checked& c)
	{
		static constexpr u32 k_drop[5] = {0x020820, 0x008208, 0x004104, 0x002082, 0x001041}; // the three outside one plane, one by one
		u32 hist = vu.micro_clipflags[0] & 0xffffff;
		c.marks = c.cycles = 0;
		c.vi1 = 0;
		c.last = -1;
		const bool all = LdVI(vu.Mem, 1011, 2) != 0;
		for (u32 i = 0; i < n; i++)
		{
			hist = ((hist << 6) | (s.out ? s.code[i] : 0u)) & 0xffffff;
			c.path[i] = 0;
			c.vi1 = 0;
			if ((hist & 0x3ffff) == 0)
				continue;
			c.last = static_cast<int>(i);
			const bool behind = (hist & 0x020820) != 0;
			u8 p = 1;
			c.cycles += 6;
			if (i < 2)
				c.vi1 = behind;
			else
			{
				u32 j = 0;
				while (j < 5 && (hist & k_drop[j]) != k_drop[j])
					j++;
				if (j < 5)
				{
					p = 2;
					c.vi1 = 1;
					c.cycles += 3 * (j + 1);
				}
				else
				{
					p = 3;
					c.marks++;
					c.cycles += 17;
					if (all || behind)
						return false;
					// Its triangle's winding, with the XYZF the loop will write.
					Second t;
					const auto xyzf = [&](u32 k) {
						const __m128 v = Xform(Reg(vu.VF[1]), Reg(vu.VF[2]), Reg(vu.VF[3]), Reg(vu.VF[4]), s.pos[k], _mm_set1_ps(1.0f));
						return Ftoi4(_mm_mul_ps(v, DivOne(_mm_set1_ps(1.0f), All<3>(v))));
					};
					t.vf30 = xyzf(i - 2);
					t.vf23 = xyzf(i - 1);
					t.vf31 = xyzf(i);
					if (!Winding(t, i))
						return false;
				}
			}
			c.path[i] = static_cast<u8>(p | (behind ? 0x80 : 0));
		}
		if (c.path[n - 1]) // from 0x14b8 straight to 0x14c8
			c.cycles -= 2;
		c.hist = hist;
		return true;
	}

	// The checks' writes, over what the loop left: the ADC bit, the flag behind -z in the input and the mark.
	__attribute__((noinline)) void CheckedWrites(u8* in, u8* out, u32 n, const Checked& c)
	{
		for (u32 i = 0; i < n; i++, in += 80, out += 48)
		{
			const u32 p = c.path[i];
			if (p == 0)
				continue;
			const u32 behind = p >> 7, adc = (L32(out + 44) & 0xffff) | 0x8000, mark = 0x8000;
			std::memcpy(in + 12, &behind, 4);
			std::memcpy(out + 44, &adc, 4);
			if ((p & 0x7f) == 3)
				std::memcpy(out + 12, &mark, 4);
		}
	}

	// Four vertices (i on, of which there are left: the rest are worked out, not written) from their skinned positions and normals to what the
	// program leaves in the input and the output: in, its 5 qwords for each; out, its 3.
	template <bool PLAIN>
	FORJA_HOT void DrawFour(const float* screen, const float* light, const float* colours, __m128 vf17, const Skinned& s, u32 i, u32 left, u8* in, u8* out)
	{
		const __m128 one = _mm_set1_ps(1.0f), zero = _mm_setzero_ps(), top = _mm_set1_ps(255.0f);
		// The light: the normal by vf13-vf16 (whose w are 0, 0, 0, 1), what is above 0 by the colours; then by the RGBA (its A by 1).
		__m128 nx, ny, nz;
		TurnXyz(s.nor[i], s.nor[i + 1], s.nor[i + 2], s.nor[i + 3], nx, ny, nz);
		const __m128 lx = MaxI(Row<0>(light, nx, ny, nz), zero), ly = MaxI(Row<1>(light, nx, ny, nz), zero), lz = MaxI(Row<2>(light, nx, ny, nz), zero);
		__m128 a = Row<0>(colours, lx, ly, lz);
		__m128 b = Row<1>(colours, lx, ly, lz);
		__m128 c = Row<2>(colours, lx, ly, lz);
		__m128 d = one;
		Turn(a, b, c, d);
		const auto shade = [&](u32 k, __m128 v) __attribute__((always_inline)) {
			u8* const vi = in + 80 * k;
			const __m128 rgba = MinI(_mm_mul_ps(v, _mm_cvtepi32_ps(_mm_load_si128(reinterpret_cast<const __m128i*>(vi + 48)))), top);
			S4(vi + 48, rgba);
			S4(out + 48 * k + 16, AsF(_mm_cvttps_epi32(rgba)));
			S4(vi, s.pos[i + k]);
			S4(vi + 16, s.nor[i + k]);
		};
		shade(0, a);
		if (left > 1)
			shade(1, b);
		if (left > 2)
			shade(2, c);
		if (left > 3)
			shade(3, d);

		// The screen and the fog. By Q and then by 16 (to fixed point) is by 16 Q at once: 16 Q is exact, and what underflows or overflows one way and
		// not the other is 0 or out of the integers all the same.
		const __m128 x = s.x[i / 4], y = s.y[i / 4], z = s.z[i / 4], q = s.q[i / 4];
		const __m128 k16 = _mm_set1_ps(16.0f), q16 = _mm_mul_ps(q, k16);
		const auto coord = [&](__m128 v) __attribute__((always_inline)) {
			v = _mm_mul_ps(v, q16);
			return AsF(_mm_xor_si128(_mm_cvttps_epi32(v), _mm_cmpgt_epi32(AsI(v), _mm_set1_epi32(0x4effffff))));
		};
		a = coord(PLAIN ? _mm_add_ps(_mm_mul_ps(One4(screen), x), _mm_mul_ps(One4(screen + 8), z)) : Row<0>(screen, x, y, z));
		b = coord(PLAIN ? _mm_add_ps(_mm_mul_ps(One4(screen + 5), y), _mm_mul_ps(One4(screen + 9), z)) : Row<1>(screen, x, y, z));
		c = coord(PLAIN ? _mm_add_ps(_mm_mul_ps(One4(screen + 10), z), One4(screen + 14)) : Row<2>(screen, x, y, z));
		d = MaxI(MinI(_mm_add_ps(_mm_mul_ps(All<0>(vf17), q), All<3>(vf17)), top), zero);
		d = AsF(_mm_cvttps_epi32(_mm_mul_ps(d, k16)));
		Turn(a, b, c, d);
		S4(out + 32, a);
		if (left > 1)
			S4(out + 80, b);
		if (left > 2)
			S4(out + 128, c);
		if (left > 3)
			S4(out + 176, d);

		// ST by Q, with a Q and a 0.
		const __m128 t0 = Itof12(L4(in + 32)), t1 = Itof12(L4(in + 112)), t2 = Itof12(L4(in + 192)), t3 = Itof12(L4(in + 272));
		const __m128 z01 = _mm_unpacklo_ps(q, zero), z23 = _mm_unpackhi_ps(q, zero);
		const __m128 st01 = _mm_mul_ps(_mm_movelh_ps(t0, t1), _mm_unpacklo_ps(q, q)), st23 = _mm_mul_ps(_mm_movelh_ps(t2, t3), _mm_unpackhi_ps(q, q));
		S4(in + 32, t0);
		S4(out, _mm_movelh_ps(st01, z01));
		if (left > 1)
		{
			S4(in + 112, t1);
			S4(out + 48, _mm_shuffle_ps(st01, z01, 0xee));
		}
		if (left > 2)
		{
			S4(in + 192, t2);
			S4(out + 96, _mm_movelh_ps(st23, z23));
		}
		if (left > 3)
		{
			S4(in + 272, t3);
			S4(out + 144, _mm_shuffle_ps(st23, z23, 0xee));
		}
	}

	template <bool PLAIN>
	__attribute__((noinline)) void DrawAll(const VURegs& vu, __m128 vf17, const Skinned& s, u32 n, u8* in, u8* out)
	{
		const float* const colours = reinterpret_cast<const float*>(vu.Mem + 988 * 16);
		u32 i = 0;
		for (; i + 4 <= n; i += 4, in += 320, out += 192)
			DrawFour<PLAIN>(vu.VF[1].F, vu.VF[13].F, colours, vf17, s, i, 4, in, out);
		if (i < n)
			DrawFour<PLAIN>(vu.VF[1].F, vu.VF[13].F, colours, vf17, s, i, n - i, in, out);
	}

	// first: 0x0920 (its own start before the routine); if not, 0x0598. link: vi14, where the routine goes back; end: where the program ends.
	__attribute__((noinline)) bool Draw(VURegs& vu, const Kicker& kick, Run& r, bool first, u32 link, u32 end)
	{
		u8* const mem = vu.Mem;
		const u32 top = r.top & 0xffff;
		if (top >= kAbove) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		u8* const in = mem + top * 16;
		const __m128 head = L4(in);
		const u32 n = LaneU(head) & 0x7fff, vi6 = LdVI(mem, top, 3);
		if (n - 1 >= kMost) [[unlikely]]
		{
			r.reason = kCount;
			return false;
		}
		// The input with the vertex past it, and the output: apart, under the constants; the matrices, under the two.
		const u32 past = top + 1 + 5 * n, out_end = vi6 + 1 + 3 * n;
		if (past + 5 > kAbove || out_end > kAbove || top < 4 || vi6 < 4 || (vi6 < past + 5 && top < out_end)) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		if (!SameClips(vu)) [[unlikely]]
		{
			r.reason = kState;
			return false;
		}
		// The matrix the vertex past the last one asks for is read halfway through the last one, whose writes aren't all done: not from there.
		const __m128 w_past = Ld(mem, past + 4), i_past = Ftoi0(w_past);
		const u32 m_past = (LaneU(i_past) & 0xff) * 4;
		if ((m_past + 4 > past - 5 && m_past < past) || (m_past + 4 > out_end - 3 && m_past < out_end)) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		// The constants: finite.
		const float* const colours = reinterpret_cast<const float*>(mem + 988 * 16);
		const __m128 vf17 = first ? L4(mem + 976 * 16) : Reg(vu.VF[17]);
		{
			__m128 m = Mag(vf17), l = Mag(Reg(vu.VF[13]));
			for (int i = 1; i <= 8; i++)
				m = MaxI(m, Mag(Reg(vu.VF[i])));
			for (int i = 14; i <= 16; i++)
				l = MaxI(l, Mag(Reg(vu.VF[i])));
			for (int i = 0; i < 4; i++)
				m = MaxI(m, Mag(_mm_load_ps(colours + 4 * i)));
			if (NotFinite(MaxI(m, _mm_and_ps(l, Bits(k_xyz))))) [[unlikely]]
			{
				r.reason = kNumbers;
				return false;
			}
		}
		Skinned s;
		const bool plain = PlainMatrices(vu);
		if (!(plain ? Skin<true> : Skin<false>)(mem, in + 16, n, (top < vi6 ? top : vi6) / 4, vu.VF[1].F, vu.VF[5].F, s, r.reason)) [[unlikely]]
			return false;
		Checked c;
		const u32 before = vu.micro_clipflags[0] & 0xffffff;
		const bool checks = s.out || (before & 0xfff) != 0;
		if (!checks)
		{
			c.hist = n < 4 ? (before << (6 * n)) & 0xffffff : 0;
			c.cycles = c.marks = 0;
			c.vi1 = 0;
			c.last = -1;
		}
		else if (!Check(vu, s, n, c))
		{
			r.reason = kPath;
			return false;
		}

		// From here on it's done here.
		if (first)
		{
			kick(0x3f4);
			S4(mem + 928 * 16, L4(mem + 1008 * 16));
		}
		S4(mem + vi6 * 16, head);
		(plain ? DrawAll<true> : DrawAll<false>)(vu, vf17, s, n, in + 16, mem + vi6 * 16 + 16);

		// The registers: the last vertex's, from what it left in memory, and the one past it, half done.
		const bool lim = CHECK_VU_OVERFLOW(1);
		const u8 *const i_last = mem + (past - 5) * 16, *const o_last = mem + (out_end - 3) * 16;
		const __m128 vf0 = Reg(vu.VF[0]), vf25 = L4(o_last), vf10 = L4(o_last + 32);
		const u32 q = static_cast<u32>(_mm_extract_epi32(AsI(vf25), 2));
		SetReg(vu.VF[9], L4(i_last + 48));
		SetReg(vu.VF[10], vf10);
		SetReg(vu.VF[11], L4(o_last + 16));
		SetReg(vu.VF[25], vf25);
		for (int i = 13; i <= 15; i++)
			vu.VF[i].UL[3] = 0;
		vu.VF[16].UL[3] = 0x3f800000;
		if (first)
			SetReg(vu.VF[17], vf17);
		if (checks) // before the matrix below: it can be anywhere, also over what the vertices before the last one were marked with
		{
			if (c.last >= 0) // the last checked one's fog, with the ADC bit
				vu.VI[13].US[0] = static_cast<u16>(L32(mem + (vi6 + 3 + 3 * static_cast<u32>(c.last)) * 16 + 12) | 0x8000);
			CheckedWrites(in + 16, mem + vi6 * 16 + 16, n, c);
		}
		{
			const __m128 p = Ld(mem, past), f_past = Itof0(i_past);
			const __m128 m0 = Ld(mem, m_past), m1 = Ld(mem, m_past + 1), m2 = Ld(mem, m_past + 2), m3 = Ld(mem, m_past + 3);
			__m128 acc;
			SetReg(vu.VF[31], Xform(Cl(m0, lim), Cl(m1, lim), Cl(m2, lim), Cl(m3, lim), p, All<3>(vf0), &acc));
			SetReg(vu.ACC, acc);
			SetReg(vu.VF[12], p);
			SetReg(vu.VF[18], p);
			SetReg(vu.VF[19], Itof12(Ld(mem, past + 1)));
			SetReg(vu.VF[20], Itof0(Ld(mem, past + 3)));
			SetReg(vu.VF[21], Ld(mem, past + 2));
			SetReg(vu.VF[22], _mm_sub_ps(Cl(w_past, lim), Cl(f_past, lim)));
			SetReg(vu.VF[26], _mm_shuffle_ps(i_past, i_past, 0x4e));
			SetReg(vu.VF[27], m0);
			SetReg(vu.VF[28], m1);
			SetReg(vu.VF[29], m2);
			SetReg(vu.VF[30], m3);
		}
		SetReg(vu.VF[23], vf0);
		SetReg(vu.VF[24], vf0);
		vu.VI[1].US[0] = c.vi1;
		vu.VI[2].US[0] = 0x8000;
		vu.VI[3].US[0] = 0;
		vu.VI[4].US[0] = static_cast<u16>(past);
		vu.VI[5].US[0] = static_cast<u16>(out_end);
		vu.VI[6].US[0] = static_cast<u16>(vi6);
		vu.VI[8].US[0] = static_cast<u16>(c.marks);
		vu.VI[9].US[0] = static_cast<u16>(static_cast<u32>(_mm_extract_epi32(AsI(i_past), 1)) * 4);
		vu.VI[10].US[0] = static_cast<u16>(2 - n);
		vu.VI[11].US[0] = static_cast<u16>(top);
		vu.VI[12].US[0] = static_cast<u16>(_mm_extract_epi32(AsI(w_past), 3));
		vu.VI[14].US[0] = static_cast<u16>(link / 8);
		vu.VI[REG_I].UL = 0x437f0000;
		vu.VI[REG_Q].UL = q;
		vu.pending_q = q;
		vu.VI[REG_CLIP_FLAG].UL = c.hist;
		for (int i = 0; i < 4; i++)
			vu.micro_clipflags[i] = c.hist;
		StVI(mem, 1017, 1, static_cast<u16>(vi6));
		StVI(mem, 1017, 2, static_cast<u16>(c.marks));
		StVI(mem, 1017, 3, static_cast<u16>(link / 8));
		u32 cycles = (first ? 59 : 57) + 49 * n + 12 * s.turns + c.cycles;
		if (c.marks) [[unlikely]]
		{
			Second t;
			SecondPass(mem, top, vi6, n, t); // Check already did it: none for the clipper
			cycles += SecondEnd(vu, n, t);
		}
		kick(vi6);
		r.kick_vi = vi6;
		r.div_flag = 0; // no w was 0
		r.notes[0] = n;
		r.notes[1] = s.turns;
		r.notes[2] = checks;
		r.notes[3] = c.marks;
		EndRun(vu, end, cycles);
		return true;
	}
	bool Run0598(VURegs& vu, const Kicker& kick, Run& r) { return Draw(vu, kick, r, false, 0x05a8, 0x0588); }
	bool Run0920(VURegs& vu, const Kicker& kick, Run& r) { return Draw(vu, kick, r, true, 0x0950, 0x0950); }
	bool Run09b8(VURegs& vu, const Kicker& kick, Run& r) { return Draw(vu, kick, r, true, 0x09e8, 0x09e8); } // 396: the same, before 0x0a08

	// ---- 0x0970: over what 0x0920 left.

	struct Shine // by lanes, four vertices in each
	{
		__m128 st[kMost / 4], st_q[kMost / 4]; // the texture, S and T the same; and by the Q in the output
		__m128 alpha[kMost / 4], alpha_i[kMost / 4]; // the A by vf17.y, and as an integer
	};

	bool Run0970(VURegs& vu, const Kicker& kick, Run& r)
	{
		u8* const mem = vu.Mem;
		const u32 top = r.top & 0xffff;
		if (top >= kAbove) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		u8* const in = mem + (top + 1) * 16;
		const __m128 head = L4(mem + top * 16);
		const u32 n = LaneU(head) & 0x7fff, vi6 = LdVI(mem, top, 3), vi8 = LdVI(mem, 1017, 2);
		if (n - 1 >= kMost) [[unlikely]]
		{
			r.reason = kCount;
			return false;
		}
		const u32 past = top + 1 + 5 * n, out_end = vi6 + 1 + 3 * n;
		if (past + 5 > kAbove || out_end > kAbove || top < 4 || vi6 < 4 || (vi6 < past + 5 && top < out_end)) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		u8* const out = mem + (vi6 + 1) * 16;
		Second t;
		if (vi8 != 0) [[unlikely]] // 0x0920 marked something: the second pass again, over the same
		{
			if (!SecondPass(mem, top, vi6, n, t))
			{
				r.reason = kPath;
				return false;
			}
			if (t.marks == 0)
			{
				r.reason = kState;
				return false;
			}
		}

		const __m128 one = _mm_set1_ps(1.0f), half = _mm_set1_ps(0.5f);
		const __m128 vf24 = Reg(vu.VF[24]), vf17 = Reg(vu.VF[17]), base = L4(mem + 1010 * 16);
		Shine s;
		__m128 big = _mm_setzero_ps();
		for (u32 i = 0; i < n; i += 4)
		{
			const u32 left = n - i; // the ones past the last are the last again
			const u8 *const p0 = in + 80 * i, *const p1 = left > 1 ? p0 + 80 : p0, *const p2 = left > 2 ? p1 + 80 : p1, *const p3 = left > 3 ? p2 + 80 : p2;
			const u8 *const o0 = out + 48 * i, *const o1 = left > 1 ? o0 + 48 : o0, *const o2 = left > 2 ? o1 + 48 : o1, *const o3 = left > 3 ? o2 + 48 : o2;
			const auto lane = [](const u8* a, const u8* b, const u8* c, const u8* d) __attribute__((always_inline)) {
				const auto one_of = [](const u8* p) { return _mm_load_ss(reinterpret_cast<const float*>(p)); };
				return _mm_movelh_ps(_mm_unpacklo_ps(one_of(a), one_of(b)), _mm_unpacklo_ps(one_of(c), one_of(d)));
			};
			__m128 x, y, z, nx, ny, nz;
			TurnXyz(L4(p0), L4(p1), L4(p2), L4(p3), x, y, z);
			TurnXyz(L4(p0 + 16), L4(p1 + 16), L4(p2 + 16), L4(p3 + 16), nx, ny, nz);
			// The line of sight: the position plus vf24 (0x0920 leaves it at 0), by the inverse of its length.
			x = _mm_add_ps(x, All<0>(vf24));
			y = _mm_add_ps(y, All<1>(vf24));
			z = _mm_add_ps(z, All<2>(vf24));
			const __m128 square = _mm_add_ps(_mm_mul_ps(x, x), _mm_add_ps(_mm_mul_ps(y, y), _mm_mul_ps(z, z)));
			const __m128 q = DivOne(one, _mm_sqrt_ps(square));
			// Its cosine with the normal, from -1..1 to 0..1.
			__m128 c = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(y, q), ny), _mm_mul_ps(_mm_mul_ps(z, q), nz));
			c = _mm_add_ps(c, _mm_mul_ps(_mm_mul_ps(x, q), nx));
			c = _mm_mul_ps(_mm_add_ps(c, one), half);
			const __m128 cq = _mm_mul_ps(c, lane(o0 + 8, o1 + 8, o2 + 8, o3 + 8));
			const __m128 a = _mm_mul_ps(lane(p0 + 60, p1 + 60, p2 + 60, p3 + 60), All<1>(vf17));
			s.st[i / 4] = c;
			s.st_q[i / 4] = cq;
			s.alpha[i / 4] = a;
			s.alpha_i[i / 4] = Ftoi0(a);
			big = MaxI(big, MaxI(Mag(cq), Mag(a))); // whatever isn't finite up there shows here
		}
		if (NotFinite(big)) [[unlikely]]
		{
			r.reason = kNumbers;
			return false;
		}

		// From here on it's done here. The last vertex's registers first, while its numbers are where they were.
		const __m128 vf0 = _mm_blend_ps(_mm_setzero_ps(), one, 0x8), vf27 = _mm_setr_ps(1.0f, 0.0f, 0.0f, 0.0f);
		const __m128 vf28 = _mm_setr_ps(0.0f, 1.0f, 0.0f, 0.0f), vf29 = _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f);
		{
			const u8* const p = in + 80 * (n - 1);
			__m128 v = Xform(vf27, vf28, vf29, vf24, L4(p), one), acc;
			const __m128 normal = Xform(vf27, vf28, vf29, vf0, L4(p + 16), one, &acc), v2 = _mm_mul_ps(v, v);
			const __m128 length = _mm_sqrt_ss(_mm_add_ss(v2, _mm_add_ss(All<1>(v2), All<2>(v2)))), q = All<0>(DivOne(one, length));
			v = _mm_mul_ps(v, q);
			__m128 c = _mm_mul_ps(v, normal);
			const __m128 sum = _mm_add_ss(_mm_add_ss(All<1>(c), All<2>(c)), c);
			c = _mm_blend_ps(All<0>(sum), c, 0x4);
			SetReg(vu.VF[23], _mm_blend_ps(v, Reg(vu.VF[23]), 0x8));
			SetReg(vu.VF[25], _mm_blend_ps(c, Reg(vu.VF[25]), 0x8));
			SetReg(vu.ACC, acc);
			vu.VI[REG_Q].UL = LaneU(q);
			vu.pending_q = LaneU(q);
			r.div_flag = DivFlag(0x3f800000, LaneU(length));
		}
		__m128 vf31 = L4(mem + (out_end - 3) * 16); // its z and w; the xy, those the loop writes
		vf31 = _mm_shuffle_ps(One4(reinterpret_cast<const float*>(s.st_q) + n - 1), vf31, 0xe4);
		kick(0x3f6);
		S4(mem + 928 * 16, L4(mem + 1009 * 16));
		S4(mem + vi6 * 16, head);
		{
			const __m128 colour = Ftoi0(base), tail = _mm_setr_ps(1.0f, 0.0f, 1.0f, 0.0f);
			u8 *i5 = in, *o3 = out;
			for (u32 i = 0; i < n; i += 4, i5 += 320, o3 += 192)
			{
				const u32 left = n - i;
				const __m128 c = s.st[i / 4], cq = s.st_q[i / 4], a = s.alpha[i / 4], ai = s.alpha_i[i / 4];
				const __m128 c01 = _mm_unpacklo_ps(c, c), c23 = _mm_unpackhi_ps(c, c), q01 = _mm_unpacklo_ps(cq, cq), q23 = _mm_unpackhi_ps(cq, cq);
				const auto xy = [&](u32 k) { return reinterpret_cast<__m64*>(o3 + 48 * k); }; // the output's z and w (Q and the mark) stay
				S4(i5 + 32, _mm_movelh_ps(c01, tail));
				S4(i5 + 48, _mm_insert_ps(base, a, 0x30));
				_mm_storel_pi(xy(0), q01);
				S4(o3 + 16, _mm_insert_ps(colour, ai, 0x30));
				if (left > 1)
				{
					S4(i5 + 112, _mm_shuffle_ps(c01, tail, 0x4e));
					S4(i5 + 128, _mm_insert_ps(base, a, 0x70));
					_mm_storeh_pi(xy(1), q01);
					S4(o3 + 64, _mm_insert_ps(colour, ai, 0x70));
				}
				if (left > 2)
				{
					S4(i5 + 192, _mm_movelh_ps(c23, tail));
					S4(i5 + 208, _mm_insert_ps(base, a, 0xb0));
					_mm_storel_pi(xy(2), q23);
					S4(o3 + 112, _mm_insert_ps(colour, ai, 0xb0));
				}
				if (left > 3)
				{
					S4(i5 + 272, _mm_shuffle_ps(c23, tail, 0x4e));
					S4(i5 + 288, _mm_insert_ps(base, a, 0xf0));
					_mm_storeh_pi(xy(3), q23);
					S4(o3 + 160, _mm_insert_ps(colour, ai, 0xf0));
				}
			}
		}

		const u8 *const i_last = mem + (past - 5) * 16, *const o_last = mem + (out_end - 3) * 16;
		SetReg(vu.VF[18], _mm_blend_ps(L4(mem + past * 16), Reg(vu.VF[18]), 0x8));
		SetReg(vu.VF[19], _mm_blend_ps(L4(mem + (past + 1) * 16), Reg(vu.VF[19]), 0x8));
		SetReg(vu.VF[20], L4(o_last + 16));
		SetReg(vu.VF[26], L4(i_last + 48));
		SetReg(vu.VF[27], vf27);
		SetReg(vu.VF[28], vf28);
		SetReg(vu.VF[29], vf29);
		SetReg(vu.VF[30], L4(i_last + 32));
		SetReg(vu.VF[31], vf31);
		vu.VI[2].US[0] = 0x8000;
		vu.VI[3].US[0] = 0;
		vu.VI[4].US[0] = static_cast<u16>(past);
		vu.VI[5].US[0] = static_cast<u16>(out_end);
		vu.VI[6].US[0] = static_cast<u16>(vi6);
		vu.VI[8].US[0] = static_cast<u16>(vi8);
		vu.VI[9].US[0] = 0x3f6;
		vu.VI[10].US[0] = 0x7fff;
		vu.VI[11].US[0] = static_cast<u16>(top);
		vu.VI[14].US[0] = 0x0998 / 8;
		vu.VI[REG_I].UL = 0x3f000000;
		StVI(mem, 1017, 1, static_cast<u16>(vi6));
		StVI(mem, 1017, 2, static_cast<u16>(vi8));
		StVI(mem, 1017, 3, 0x0998 / 8);
		u32 cycles = 51 + 67 * n;
		if (vi8 != 0) [[unlikely]]
			cycles += SecondEnd(vu, n, t);
		kick(vi6);
		r.kick_vi = vi6;
		r.notes[0] = n;
		r.notes[1] = vi8;
		EndRun(vu, 0x0910, cycles);
		return true;
	}

	// ---- 0x0a08 (396 in the app): over what 0x09b8 left, as 0x0970 but with the texture by the normal's x and y alone.

	bool Run0a08(VURegs& vu, const Kicker& kick, Run& r)
	{
		u8* const mem = vu.Mem;
		const u32 top = r.top & 0xffff;
		if (top >= kAbove) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		u8* const in = mem + (top + 1) * 16;
		const __m128 head = L4(mem + top * 16);
		const u32 n = LaneU(head) & 0x7fff, vi6 = LdVI(mem, top, 3), vi8 = LdVI(mem, 1017, 2);
		if (n - 1 >= kMost) [[unlikely]]
		{
			r.reason = kCount;
			return false;
		}
		const u32 past = top + 1 + 5 * n, out_end = vi6 + 1 + 3 * n;
		if (past + 5 > kAbove || out_end > kAbove || top < 4 || vi6 < 4 || (vi6 < past + 5 && top < out_end)) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		u8* const out = mem + (vi6 + 1) * 16;
		Second t;
		if (vi8 != 0) [[unlikely]] // 0x09b8 marked something: the second pass again, over the same
		{
			if (!SecondPass(mem, top, vi6, n, t))
			{
				r.reason = kPath;
				return false;
			}
			if (t.marks == 0)
			{
				r.reason = kState;
				return false;
			}
		}

		const __m128 one = _mm_set1_ps(1.0f), half = _mm_set1_ps(0.5f);
		const __m128 vf17 = Reg(vu.VF[17]), alpha = All<1>(vf17), base = L4(mem + 1010 * 16), colour = Ftoi0(base);
		// A look first, only reading: whatever isn't finite shows here (the normal's z too: the program multiplies it by 0).
		__m128 big = _mm_setzero_ps();
		for (u32 i = 0; i < n; i++)
		{
			const u8 *const p = in + 80 * i, *const o = out + 48 * i;
			const __m128 st = _mm_mul_ps(_mm_add_ps(L4(p + 16), one), half);
			big = MaxI(big, _mm_and_ps(Mag(_mm_mul_ps(st, _mm_blend_ps(All<2>(L4(o)), one, 0x4))), Bits(k_xyz)));
			big = MaxI(big, Mag(_mm_mul_ss(_mm_load_ss(reinterpret_cast<const float*>(p + 60)), alpha)));
		}
		if (NotFinite(big)) [[unlikely]]
		{
			r.reason = kNumbers;
			return false;
		}

		// From here on it's done here. ACC: the last vertex's normal by the identity.
		const __m128 vf0 = _mm_blend_ps(_mm_setzero_ps(), one, 0x8), vf27 = _mm_setr_ps(1.0f, 0.0f, 0.0f, 0.0f);
		const __m128 vf28 = _mm_setr_ps(0.0f, 1.0f, 0.0f, 0.0f), vf29 = _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f);
		{
			__m128 acc;
			Xform(vf27, vf28, vf29, vf0, L4(in + 80 * (n - 1) + 16), one, &acc);
			SetReg(vu.ACC, acc);
		}
		kick(0x3f6);
		S4(mem + 928 * 16, L4(mem + 1009 * 16));
		S4(mem + vi6 * 16, head);
		const __m128 tail = _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f);
		for (u32 i = 0; i < n; i++)
		{
			u8 *const p = in + 80 * i, *const o = out + 48 * i;
			const __m128 a = _mm_mul_ss(_mm_load_ss(reinterpret_cast<const float*>(p + 60)), alpha), q = L4(o);
			const __m128 st = _mm_blend_ps(_mm_mul_ps(_mm_add_ps(L4(p + 16), one), half), tail, 0xc);
			S4(p + 48, _mm_insert_ps(base, a, 0x30));
			S4(p + 32, st);
			S4(o + 16, _mm_insert_ps(colour, Ftoi0(a), 0x30));
			S4(o, _mm_blend_ps(_mm_mul_ps(st, All<2>(q)), q, 0xc));
		}

		const u8 *const i_last = mem + (past - 5) * 16, *const o_last = mem + (out_end - 3) * 16;
		SetReg(vu.VF[19], _mm_blend_ps(L4(mem + (past + 1) * 16), Reg(vu.VF[19]), 0x8));
		SetReg(vu.VF[20], L4(o_last + 16));
		SetReg(vu.VF[26], L4(i_last + 48));
		SetReg(vu.VF[27], vf27);
		SetReg(vu.VF[28], vf28);
		SetReg(vu.VF[29], vf29);
		SetReg(vu.VF[30], L4(i_last + 32));
		SetReg(vu.VF[31], L4(o_last));
		vu.VI[2].US[0] = 0x8000;
		vu.VI[3].US[0] = 0;
		vu.VI[4].US[0] = static_cast<u16>(past);
		vu.VI[5].US[0] = static_cast<u16>(out_end);
		vu.VI[6].US[0] = static_cast<u16>(vi6);
		vu.VI[8].US[0] = static_cast<u16>(vi8);
		vu.VI[9].US[0] = 0x3f6;
		vu.VI[10].US[0] = 0x7fff;
		vu.VI[11].US[0] = static_cast<u16>(top);
		vu.VI[14].US[0] = 0x0a30 / 8;
		vu.VI[REG_I].UL = 0x3f000000;
		StVI(mem, 1017, 1, static_cast<u16>(vi6));
		StVI(mem, 1017, 2, static_cast<u16>(vi8));
		StVI(mem, 1017, 3, 0x0a30 / 8);
		u32 cycles = 50 + 26 * n;
		if (vi8 != 0) [[unlikely]]
			cycles += SecondEnd(vu, n, t);
		kick(vi6);
		r.kick_vi = vi6;
		r.notes[0] = n;
		r.notes[1] = vi8;
		EndRun(vu, 0x09a8, cycles);
		return true;
	}

	// ---- The tables.

	const Chunk k_0080_u1[] = {{0x0080, 16, 0xe90fab8620a5af86ull}, {0x0558, 88, 0x360a3fc5a577af89ull}};
	const Chunk k_0080_u2[] = {{0x0080, 16, 0xe90fab8620a5af86ull}, {0x0558, 64, 0xbb2af290243e4d95ull}};
	const Chunk k_0020_u1[] = {{0x0020, 16, 0x9bbf85a850f89370ull}, {0x01a8, 56, 0xe3da66c74ca87fa4ull}};
	const Chunk k_0020_u2[] = {{0x0020, 16, 0xcf9bf9d791f69f2eull}, {0x01b8, 56, 0xe3da66c74ca87fa4ull}};
	const Chunk k_0598[] = {{0x0598, 16, 0x941b7e4ba67e1963ull}, {0x05a8, 16, 0x1e69ac2d07974e76ull}, {0x0588, 16, 0x9e3946b85581fdd5ull},
		{0x10e0, 1096, 0x5d8da0bd75e2a98bull}, {0x1528, 144, 0x7970950674b2a9beull}, {0x16c0, 336, 0x5db40b669c321281ull}};
	const Chunk k_0920[] = {{0x0920, 64, 0xeb73894473be46dfull}, {0x10e0, 1096, 0x5d8da0bd75e2a98bull}, {0x1528, 144, 0x7970950674b2a9beull},
		{0x16c0, 336, 0x5db40b669c321281ull}};
	const Chunk k_0970[] = {{0x0970, 56, 0x3c20b2ff51e2acffull}, {0x0910, 16, 0x9e3946b85581fdd5ull}, {0x0d10, 448, 0x0fe5149445537a81ull},
		{0x14c8, 96, 0x150753ffde04b60full}, {0x1528, 144, 0x7970950674b2a9beull}, {0x16c0, 336, 0x5db40b669c321281ull}};

	const Chunk k_09b8[] = {{0x09b8, 64, 0x69cce96cc5b86290ull}, {0x10e0, 1096, 0x5d8da0bd75e2a98bull}, {0x1528, 144, 0x7970950674b2a9beull},
		{0x16c0, 336, 0x5db40b669c321281ull}};
	const Chunk k_0a08[] = {{0x0a08, 56, 0x6eb289e7d7839e46ull}, {0x09a8, 16, 0x9e3946b85581fdd5ull}, {0x0ed0, 312, 0xd9a73b4e9efc8211ull},
		{0x14c8, 96, 0x150753ffde04b60full}, {0x1528, 144, 0x7970950674b2a9beull}, {0x16c0, 336, 0x5db40b669c321281ull}};

	const Program k_programs[] = {
		{0x0080, "0080 (fija)", k_0080_u1, 2, false, Run0080U1, {}},
		{0x0080, "0080 (huesos)", k_0080_u2, 2, false, Run0080U2, {}},
		{0x0020, "0020 (fija)", k_0020_u1, 2, false, Run0020<0x01d0>, {}},
		{0x0020, "0020 (huesos)", k_0020_u2, 2, false, Run0020<0x01e0>, {}},
		{0x0598, "0598", k_0598, 6, true, Run0598, {"vértices", "huesos", "con recorte", "marcados"}},
		{0x0920, "0920", k_0920, 4, true, Run0920, {"vértices", "huesos", "con recorte", "marcados"}},
		{0x0970, "0970", k_0970, 6, true, Run0970, {"vértices", "marcados"}},
		{0x09b8, "09b8", k_09b8, 4, true, Run09b8, {"vértices", "huesos", "con recorte", "marcados"}},
		{0x0a08, "0a08", k_0a08, 6, true, Run0a08, {"vértices", "marcados"}},
	};
} // namespace

const ForjaShadow::Program* ForjaShadow::ProgramsB(u32& count)
{
	count = sizeof(k_programs) / sizeof(k_programs[0]);
	return k_programs;
}
