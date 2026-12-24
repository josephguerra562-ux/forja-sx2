// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 479 in the app, "VU1 a mano", group C: the program Need for Speed Most Wanted draws everything 3D with (all of the game's VU1 microcode is
// one upload of 13 KB, and 95 % of the VU1's time is this program, some 140,000 runs a second in a race). Known by its microcode's hash, so
// another game with the same one gets it too.
//
// A run is one strip of up to 31 vertices, already in lanes of four (x0 x1 x2 x3, y0...): a test of its box, its texture coordinates (and its
// positions) from integers, the points by the matrix, up to four passes with their lights, and a clipper for the triangles that cross an
// edge. microVU goes through it a vertex at a time and with some fifteen jumps to an address in a register; here it goes four vertices at a
// time, and the results are the same to the bit (fp contract off, every sum in the program's order).
//
// What the registers have after the run isn't kept, but for the ones that some program of this microcode reads (vf24-vf31, vi13 and vi14):
// Program::only_live. All of the memory is, scratch included.

#include "ForjaVU1ManoShadowComun.h"

namespace
{
	using namespace ForjaShadow;

	constexpr u32 kPoints = 0x2b8, kNormals = 0x4d, kTexture = 0x1d, kColour = 0x2d, kPosition = 5; // qwords: transformed points; in the input
	constexpr u32 kReflected = 0x284, kFacing = 0x2a4;
	constexpr u32 kPacket = 100; // the two output packets: 0 and 100

	FORJA_HOT __m128 Q(const u8* mem, u32 qw) { return _mm_load_ps(reinterpret_cast<const float*>(mem + qw * 16)); }
	FORJA_HOT void P(u8* mem, u32 qw, __m128 v) { _mm_store_ps(reinterpret_cast<float*>(mem + qw * 16), v); }
	FORJA_HOT void PXYZ(u8* mem, u32 qw, __m128 v) { P(mem, qw, _mm_blend_ps(v, Q(mem, qw), 8)); }
	FORJA_HOT u32 U(const u8* mem, u32 qw, u32 lane)
	{
		u32 v;
		std::memcpy(&v, mem + qw * 16 + lane * 4, 4);
		return v;
	}
	FORJA_HOT void StoreLane(u8* mem, u32 qw, u32 lane, u32 v) { std::memcpy(mem + qw * 16 + lane * 4, &v, 4); }
	FORJA_HOT float AsFloat(u32 v) { return _mm_cvtss_f32(AsF(_mm_cvtsi32_si128(static_cast<int>(v)))); }
	// a * b + c * d + e * f, in that order: MULA, MADDA and MADD, which has the product first (it only shows when both are NaNs: SSE keeps the
	// first one's bits; vertices past the strip's last one are read as they come).
	FORJA_HOT __m128 Dot(__m128 a, __m128 b, __m128 c, __m128 d, __m128 e, __m128 f)
	{
		return AddO(MulO(e, f), AddO(MulO(a, b), MulO(c, d)));
	}
	// MAX with 0 and MINI with a positive number: the bits as integers.
	FORJA_HOT __m128 Max0(__m128 v) { return AsF(_mm_max_epi32(AsI(v), _mm_setzero_si128())); }
	FORJA_HOT __m128 MaxP(__m128 v, float c) { return AsF(_mm_max_epi32(AsI(v), AsI(_mm_set1_ps(c)))); }
	FORJA_HOT __m128 MinP(__m128 v, float c) { return AsF(_mm_min_epi32(AsI(v), AsI(_mm_set1_ps(c)))); }
	// The game's power (and square root): the float's bits as a number, by a, plus b, and back to bits.
	FORJA_HOT __m128 Power(__m128 v, __m128 a, __m128 b) { return Ftoi0(AddO(MulO(Itof0(v), a), b)); }
	FORJA_HOT float Divide(float num, float den)
	{
		if (den == 0.0f) [[unlikely]]
		{
			const u32 s = ((LaneU(_mm_set_ss(num)) ^ LaneU(_mm_set_ss(den))) & 0x80000000u) | 0x7f7fffffu;
			return AsFloat(s);
		}
		return num / den;
	}
	template <int L>
	FORJA_HOT float Lane(__m128 v)
	{
		return _mm_cvtss_f32(_mm_shuffle_ps(v, v, L));
	}

	struct Strip
	{
		u8* mem;
		const Kicker* kick;
		u32 top, n, calls, flags; // the input; its vertices; its groups of four, less one; ITOP and the program's own bits
		u32 out; // the output packet
		u32 last_kick;
		u32 marked; // triangles in the clipper's list
		u8 list[36]; // each one's last vertex
		__m128 m26, m27;
		__m128 m24, m25;
		u32 w13, w15, w16; // vf13.w, vf15.w and vf16.w, which the second pass's first alphas come from
		u32 cycles; // the PS2's, by the parts it goes through: within 3 % of microVU's (they only count for the EE's cycle skipping)

		FORJA_HOT void Kick(u32 addr)
		{
			(*kick)(addr);
			last_kick = addr;
		}
	};

	constexpr u32 kClip = 0x1000, kFromScreen = 0x2000;

	// 0x28b8: the triangles of the list, cut by the planes they cross (Sutherland-Hodgman, with the weights of the three corners), each one a
	// fan of its own. link: the VI the game has the way back in, which stays in the memory.
	__attribute__((noinline)) void Clipper(Strip& s, u32 link)
	{
		static constexpr u32 k_mask[6] = {0x20, 0x10, 0x02, 0x01, 0x08, 0x04};
		static constexpr u16 k_back[6] = {0x568, 0x56b, 0x56e, 0x571, 0x574, 0x577};
		alignas(16) static constexpr float k_corner[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
		u8* const mem = s.mem;
		for (u32 k = 0; k < s.marked; k++)
		{
			const u32 i = s.list[k];
			if (i >= s.n)
				break;
			s.cycles += 37;
			__m128 c[3];
			u32 code[3];
			for (u32 j = 0; j < 3; j++)
			{
				const __m128 p = Q(mem, kPoints + i - 2 + j);
				c[j] = AddO(MulO(s.m27, All<3>(p)), MulO(s.m26, p));
				code[j] = ClipBits(c[j], All<3>(c[j]));
			}
			s.w16 = LaneU(All<3>(c[0])); // vf16's
			if (code[0] & code[1] & code[2])
				continue;
			s.cycles += 52;
			u32 codes = code[0] | code[1] | code[2];
			const u32 base = s.out + 1 + 3 * (i + 1);
			P(mem, 631, AsF(_mm_setr_epi32(static_cast<int>(s.out + 1 + 3 * k), static_cast<int>(kPoints + 3 + s.n), 0, 0)));
			P(mem, 632, AsF(_mm_setr_epi32(static_cast<int>(s.out), kPacket, static_cast<int>(s.flags), static_cast<int>(link))));
			StVI(mem, 633, 3, static_cast<u16>(base));
			u32 at = 0x39d, count = 3;
			for (u32 j = 0; j < 3; j++)
			{
				P(mem, at + j, c[j]);
				P(mem, at + 10 + j, AsF(_mm_insert_epi32(AsI(_mm_load_ps(k_corner[j])), static_cast<int>(code[j]), 3)));
			}
			u32 back = 0;
			for (u32 plane = 0; plane < 6; plane++)
			{
				const u32 mask = k_mask[plane];
				back = k_back[plane];
				if (!(codes & mask))
					continue;
				s.cycles += 23 + 22 * count;
				P(mem, at + count, Q(mem, at));
				P(mem, at + 10 + count, Q(mem, at + 10));
				const u32 to = 0x75a - at;
				u32 made = 0;
				const auto distance = [plane](__m128 v) {
					const float w = Lane<3>(v);
					switch (plane)
					{
						case 0: return w + Lane<2>(v);
						case 1: return w - Lane<2>(v);
						case 2: return w + Lane<0>(v);
						case 3: return w - Lane<0>(v);
						case 4: return w + Lane<1>(v);
						default: return w - Lane<1>(v);
					}
				};
				__m128 v1 = Q(mem, at), a1 = Q(mem, at + 10);
				bool out1 = LdVI(mem, at + 10, 3) & mask;
				for (u32 j = 1; j <= count; j++)
				{
					const __m128 v2 = Q(mem, at + j), a2 = Q(mem, at + 10 + j);
					const bool out2 = LdVI(mem, at + 10 + j, 3) & mask;
					if (out1 != out2)
					{
						// From the one inside towards the one outside.
						const __m128 vi = out1 ? v2 : v1, vo = out1 ? v1 : v2, ai = out1 ? a2 : a1, ao = out1 ? a1 : a2;
						const float di = distance(vi), dn = distance(vo);
						const __m128 q = _mm_set1_ps(Divide(di, di - dn));
						const __m128 v = AddO(MulO(_mm_sub_ps(vo, vi), q), _mm_add_ps(_mm_setzero_ps(), vi));
						const __m128 a = AddO(MulO(_mm_sub_ps(ao, ai), q), _mm_add_ps(_mm_setzero_ps(), ai));
						const u32 bits = ClipBits(v, All<3>(v));
						codes |= bits;
						P(mem, to + made, v);
						P(mem, to + 10 + made, AsF(_mm_insert_epi32(AsI(a), static_cast<int>(bits), 3)));
						made++;
						s.cycles += 22;
					}
					if (!out2)
					{
						P(mem, to + made, v2);
						P(mem, to + 10 + made, AsF(_mm_and_si128(AsI(a2), _mm_setr_epi32(-1, -1, -1, 0xffff))));
						made++;
					}
					v1 = v2;
					a1 = a2;
					out1 = out2;
				}
				at = to;
				count = made;
				if (!count)
					break;
			}
			StVI(mem, 633, 0, static_cast<u16>(back));
			if (!count)
				continue;
			s.cycles += 97 + 24 * count;
			s.Kick(0x273);
			P(mem, 0x3dd, _mm_blend_ps(Q(mem, 630), AsF(_mm_cvtsi32_si128(static_cast<int>(0xffff8000u | count))), 1));
			const __m128 half = _mm_set1_ps(0.5f);
			const __m128 c0 = _mm_add_ps(Itof0(Q(mem, base - 8)), half), c1 = _mm_add_ps(Itof0(Q(mem, base - 5)), half),
						 c2 = _mm_add_ps(Itof0(Q(mem, base - 2)), half);
			__m128 t[3];
			for (u32 j = 0; j < 3; j++)
			{
				t[j] = Q(mem, base - 9 + 3 * j);
				t[j] = _mm_mul_ps(t[j], _mm_set1_ps(Divide(1.0f, Lane<2>(t[j]))));
			}
			s.w13 = U(mem, base - 3, 3);
			u32 to = 0x3de; // up to 9 corners fit; more (28 at the very most, with numbers that aren't) go round the memory, as in the PS2
			const __m128 centre = _mm_setr_ps(524288.0f, 524288.0f, 0.0f, 0.0f);
			for (u32 j = 0; j < count; j++, to += 3)
			{
				__m128 v = Q(mem, at + j);
				const __m128 a = Q(mem, at + 10 + j), ax = All<0>(a), ay = All<1>(a), az = All<2>(a);
				v = AddO(MulO(s.m25, All<3>(v)), MulO(s.m24, v));
				const __m128 q = _mm_set1_ps(Divide(1.0f, Lane<3>(v)));
				const __m128 st = _mm_mul_ps(Dot(t[0], ax, t[1], ay, t[2], az), q);
				P(mem, to & 0x3ff, _mm_movelh_ps(st, _mm_unpacklo_ps(q, _mm_setzero_ps())));
				P(mem, (to + 1) & 0x3ff, Ftoi0(Dot(c0, ax, c1, ay, c2, az)));
				P(mem, (to + 2) & 0x3ff, _mm_blend_ps(AddO(MulO(v, q), centre), _mm_setzero_ps(), 8));
			}
			if (s.flags & kFromScreen)
			{
				s.cycles += 47;
				const __m128 scale = _mm_set1_ps(0.001953125f), less = _mm_mul_ps(scale, _mm_set1_ps(-524288.0f)), move = _mm_mul_ps(scale, Q(mem, 694));
				to = 0x3de;
				for (u32 j = 0; j <= count; j++, to += 3)
				{
					const __m128 st = _mm_sub_ps(_mm_add_ps(_mm_mul_ps(Q(mem, (to + 2) & 0x3ff), scale), less), move);
					PXYZ(mem, to & 0x3ff, _mm_blend_ps(st, _mm_set1_ps(1.0f), 4));
				}
			}
			s.Kick(0x3dd);
		}
		s.Kick(0x273);
	}

	FORJA_HOT void Send(Strip& s, u32 link)
	{
		s.Kick(s.out);
		if (s.flags & kClip)
			Clipper(s, link);
	}

	// 0x0ef0: the positions and the texture coordinates from integers, in their place.
	FORJA_HOT void Positions(Strip& s, float scale)
	{
		u8* const mem = s.mem;
		const __m128 corner = Itof0(Ftoi0(Q(mem, s.top + 2))), k = _mm_set1_ps(scale), one = _mm_set1_ps(1.0f);
		const __m128 less = _mm_sub_ps(corner, one), x = All<0>(less), y = All<1>(less), z = All<2>(less), t = _mm_set1_ps(0.000244140625f);
		u32 p = s.top + kPosition, st = s.top + kTexture;
		for (u32 g = 0; g <= s.n / 4; g++, p += 3, st += 2)
		{
			const __m128 a = Itof0(Q(mem, p)), b = Itof0(Q(mem, p + 1)), c = Itof0(Q(mem, p + 2));
			P(mem, st, _mm_mul_ps(Itof0(Q(mem, st)), t));
			P(mem, st + 1, _mm_mul_ps(Itof0(Q(mem, st + 1)), t));
			P(mem, p, _mm_add_ps(_mm_mul_ps(a, k), x));
			P(mem, p + 1, _mm_add_ps(_mm_mul_ps(b, k), y));
			P(mem, p + 2, _mm_add_ps(_mm_mul_ps(c, k), z));
		}
	}
	// 0x1010: only the texture coordinates.
	FORJA_HOT void Texture(Strip& s)
	{
		u8* const mem = s.mem;
		const __m128 t = AsF(_mm_set1_epi32(0x3980000d));
		u32 st = s.top + kTexture;
		for (u32 g = 0; g <= s.n / 4; g++, st += 2)
		{
			P(mem, st, _mm_mul_ps(Itof0(Q(mem, st)), t));
			P(mem, st + 1, _mm_mul_ps(Itof0(Q(mem, st + 1)), t));
		}
	}

	// 0x16d0: the normals from integers, in their place; and the way each vertex reflects the eye, with how much it faces it.
	void Reflections(Strip& s)
	{
		u8* const mem = s.mem;
		const __m128 eye = Q(mem, 883), ex = All<0>(eye), ey = All<1>(eye), ez = All<2>(eye), k = AsF(_mm_set1_epi32(0x3c010204));
		const __m128 r = Q(mem, 629), ra = All<0>(r), rb = All<1>(r);
		for (u32 g = 0; g < (s.n + 3) / 4; g++)
		{
			const u32 p = s.top + kPosition + 3 * g, n = s.top + kNormals + 3 * g;
			const __m128 x = _mm_sub_ps(Q(mem, p), ex), y = _mm_sub_ps(Q(mem, p + 1), ey), z = _mm_sub_ps(Q(mem, p + 2), ez);
			const __m128 nx = _mm_mul_ps(Itof0(Q(mem, n)), k), ny = _mm_mul_ps(Itof0(Q(mem, n + 1)), k), nz = _mm_mul_ps(Itof0(Q(mem, n + 2)), k);
			P(mem, n, nx);
			P(mem, n + 1, ny);
			P(mem, n + 2, nz);
			const __m128 dx = _mm_mul_ps(x, nx), dy = _mm_mul_ps(y, ny), dz = _mm_mul_ps(z, nz);
			const __m128 d = _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_add_ps(dx, dx), dy), dy), dz), dz);
			__m128 rx = _mm_sub_ps(x, _mm_mul_ps(nx, d)), ry = _mm_sub_ps(y, _mm_mul_ps(ny, d)), rz = _mm_sub_ps(z, _mm_mul_ps(nz, d));
			const __m128 l = Power(Dot(rx, rx, ry, ry, rz, rz), ra, rb);
			rx = _mm_mul_ps(rx, l);
			ry = _mm_mul_ps(ry, l);
			rz = _mm_mul_ps(rz, l);
			P(mem, kReflected + 3 * g, rx);
			P(mem, kReflected + 3 * g + 1, ry);
			P(mem, kReflected + 3 * g + 2, rz);
			P(mem, kFacing + g, MaxP(Dot(rx, nx, ry, ny, rz, nz), 0.01f));
		}
		for (u32 i = 0; i < 6; i++)
			P(mem, 853 + i, Q(mem, 859 + i));
	}

	// 0x10a8: the packet: STQ, RGBA and XYZ of every vertex, and the points as they come out of the matrix. The last lane of XYZ says with its bit
	// 15 which vertices start a strip again: a mask of 23 bits that goes round a register, a bit each.
	FORJA_HOT void Transform(Strip& s, const VURegs& vu)
	{
		u8* const mem = s.mem;
		s.out = kPacket - s.out;
		P(mem, s.out, _mm_blend_ps(Q(mem, 619), AsF(_mm_cvtsi32_si128(static_cast<int>(0x8000 | s.n))), 1));
		const __m128 m0 = Reg(vu.VF[28]), m1 = Reg(vu.VF[29]), m2 = Reg(vu.VF[30]), m3 = _mm_mul_ps(Reg(vu.VF[31]), _mm_set1_ps(1.0f));
		const __m128 xx = All<0>(m0), xy = All<1>(m0), xz = All<2>(m0), xw = All<3>(m0), yx = All<0>(m1), yy = All<1>(m1), yz = All<2>(m1), yw = All<3>(m1);
		const __m128 zx = All<0>(m2), zy = All<1>(m2), zz = All<2>(m2), zw = All<3>(m2), tx = All<0>(m3), ty = All<1>(m3), tz = All<2>(m3), tw = All<3>(m3);
		const __m128 cxa = All<0>(s.m26), cya = All<1>(s.m26), cza = All<2>(s.m26), cwa = All<3>(s.m26);
		const __m128 cxb = All<0>(s.m27), cyb = All<1>(s.m27), czb = All<2>(s.m27), cwb = All<3>(s.m27);
		const __m128 centre = _mm_set1_ps(524288.0f), zero = _mm_setzero_ps(), one = _mm_set1_ps(1.0f);
		const __m128 st_scale = Q(mem, 747), st_move = _mm_mul_ps(st_scale, Q(mem, 746));
		const __m128i mant = _mm_set1_epi32(0x7fffff), expo = _mm_set1_epi32(0x3f800000), steps = _mm_setr_epi32(2, 4, 8, 16);
		const bool clip = s.flags & kClip;
		const u32 pos = s.top + kPosition, tex = s.top + kTexture, col = s.top + kColour;
		u32 mask = U(mem, s.top + 1, s.calls == 7 ? 2 : s.calls == 3 ? 3 : 0);
		const u32 again = s.calls > 3 ? s.calls - 3 : 0; // the group whose last vertex starts with the next mask
		const u32 next = U(mem, s.top + 1, 3);
		u64 outside = 0, hidden = 0;
		u32 to = s.out + 1;
		for (u32 g = 0;; g++, to += 12)
		{
			const __m128 x = Q(mem, pos + 3 * g), y = Q(mem, pos + 3 * g + 1), z = Q(mem, pos + 3 * g + 2);
			const __m128 X = AddO(MulO(zx, z), AddO(AddO(tx, MulO(xx, x)), MulO(yx, y)));
			const __m128 Y = AddO(MulO(zy, z), AddO(AddO(ty, MulO(xy, x)), MulO(yy, y)));
			const __m128 Z = AddO(MulO(zz, z), AddO(AddO(tz, MulO(xz, x)), MulO(yz, y)));
			const __m128 W = AddO(MulO(zw, z), AddO(AddO(tw, MulO(xw, x)), MulO(yw, y)));
			if (clip)
			{
				const __m128i w = AsI(_mm_and_ps(_mm_add_ps(_mm_mul_ps(cwa, W), _mm_mul_ps(cwb, W)), Bits(k_abs)));
				const auto over = [&](__m128 a, __m128 v, __m128 b) {
					return _mm_cmpgt_epi32(AsI(_mm_and_ps(_mm_add_ps(_mm_mul_ps(a, v), _mm_mul_ps(b, W)), Bits(k_abs))), w);
				};
				const __m128i o = _mm_or_si128(_mm_or_si128(over(cxa, X, cxb), over(cya, Y, cyb)), over(cza, Z, czb));
				outside |= static_cast<u64>(_mm_movemask_ps(AsF(o))) << (4 * g);
			}
			const __m128 q = DivOne(one, W);
			const u32 v = (mask << 4) | (((mask >> 1) ^ (mask >> 19)) & 15);
			__m128i bits = _mm_or_si128(_mm_and_si128(_mm_srli_epi32(_mm_mullo_epi32(_mm_set1_epi32(static_cast<int>(v & 0x7ffffff)), steps), 4), mant), expo);
			mask = v & 0x7fffff;
			if (again && g == again)
			{
				mask = ((next << 1) | (((next >> 4) ^ (next >> 22)) & 1)) & 0x7fffff;
				bits = _mm_insert_epi32(bits, static_cast<int>(mask | 0x3f800000), 3);
			}
			// Points.
			const __m128 a0 = _mm_unpacklo_ps(X, Y), a1 = _mm_unpackhi_ps(X, Y), b0 = _mm_unpacklo_ps(Z, W), b1 = _mm_unpackhi_ps(Z, W);
			P(mem, kPoints + 4 * g, _mm_movelh_ps(a0, b0));
			P(mem, kPoints + 4 * g + 1, _mm_movehl_ps(b0, a0));
			P(mem, kPoints + 4 * g + 2, _mm_movelh_ps(a1, b1));
			// On the screen.
			const __m128 sx = AddO(MulO(X, q), centre), sy = AddO(MulO(Y, q), centre), sz = AddO(MulO(Z, q), zero);
			const __m128 c0 = _mm_unpacklo_ps(sx, sy), d0 = _mm_unpacklo_ps(sz, AsF(bits));
			const __m128 st0 = AddO(MulO(Q(mem, tex + 2 * g), st_scale), st_move);
			const __m128 qz = _mm_unpacklo_ps(q, zero), t0 = MulO(_mm_shuffle_ps(st0, st0, _MM_SHUFFLE(2, 3, 1, 0)), _mm_unpacklo_ps(q, q));
			P(mem, to, _mm_movelh_ps(t0, qz));
			P(mem, to + 1, Q(mem, col + 4 * g));
			P(mem, to + 2, _mm_movelh_ps(c0, d0));
			if (clip)
				hidden |= static_cast<u64>(_mm_movemask_ps(AsF(_mm_slli_epi32(bits, 16)))) << (4 * g);
			if (g > s.calls)
				break;
			P(mem, kPoints + 4 * g + 3, _mm_movehl_ps(b1, a1));
			const __m128 t1 = _mm_movehl_ps(qz, t0);
			P(mem, to + 3, (g & 1) ? t1 : _mm_blend_ps(t1, Q(mem, to + 3), 8)); // vertices 1, 9, 17 and 25: the last lane isn't written
			P(mem, to + 4, Q(mem, col + 4 * g + 1));
			P(mem, to + 5, _mm_movehl_ps(d0, c0));
			const __m128 c1 = _mm_unpackhi_ps(sx, sy), d1 = _mm_unpackhi_ps(sz, AsF(bits));
			const __m128 st1 = AddO(MulO(Q(mem, tex + 2 * g + 1), st_scale), st_move);
			const __m128 qy = _mm_unpackhi_ps(q, zero), t2 = MulO(_mm_shuffle_ps(st1, st1, _MM_SHUFFLE(2, 3, 1, 0)), _mm_unpackhi_ps(q, q));
			P(mem, to + 6, _mm_movelh_ps(t2, qy));
			P(mem, to + 7, Q(mem, col + 4 * g + 2));
			P(mem, to + 8, _mm_movelh_ps(c1, d1));
			P(mem, to + 9, _mm_movehl_ps(qy, t2));
			P(mem, to + 10, Q(mem, col + 4 * g + 3));
			P(mem, to + 11, _mm_movehl_ps(d1, c1));
		}
		// 0x2638's marks: a triangle with a corner out of the edges isn't drawn from the packet; it goes to the clipper's list (whose numbers are in
		// the texture coordinates' last lanes). Its packets' tag comes after the lights (Marked).
		if (clip)
		{
			const u32 made = 5 + 4 * s.calls, turns = s.n > 6 ? (s.n + 1) / 4 : 1, end = 2 + 4 * turns;
			hidden &= (1ull << made) - 1;
			for (u32 i = made; i < end; i++)
				hidden |= static_cast<u64>((U(mem, s.out + 1 + 3 * i + 2, 3) >> 15) & 1) << i;
			u64 left = (outside | (outside << 1) | (outside << 2)) & ~hidden & ((1ull << end) - 4);
			s.marked = 0;
			for (; left; left &= left - 1)
				s.list[s.marked++] = static_cast<u8>(__builtin_ctzll(left));
			s.cycles += 28 * turns + s.marked;
		}
	}
	FORJA_HOT void Marked(Strip& s)
	{
		u8* const mem = s.mem;
		P(mem, 630, _mm_blend_ps(Q(mem, 620), AsF(_mm_cvtsi32_si128(static_cast<int>(0xffff8000u | s.n))), 1));
		for (u32 k = 0; k < s.marked; k++)
		{
			StVI(mem, s.out + 1 + 3 * s.list[k] + 2, 3, 0xffff);
			StVI(mem, s.out + 1 + 3 * k, 3, static_cast<u16>(kPoints + 4 + s.list[k]));
		}
		StVI(mem, s.out + 1 + 3 * s.marked, 3, 0x1fff);
	}

	// 0x1928: one light that turns with the eye, on the colours.
	void Shine(Strip& s)
	{
		u8* const mem = s.mem;
		__m128 l = Q(mem, 695);
		const __m128 v = Dot(Q(mem, 612), All<0>(l), Q(mem, 613), All<1>(l), Q(mem, 614), All<2>(l)), p = _mm_mul_ps(v, l);
		const float d = ((Lane<0>(p) + Lane<1>(p)) + Lane<2>(p)) * 2.0f;
		l = _mm_blend_ps(_mm_sub_ps(_mm_mul_ps(l, _mm_set1_ps(d)), v), l, 4);
		const __m128 lx = All<0>(l), ly = All<1>(l), lz = All<2>(l), a = _mm_set1_ps(190.0f), b = _mm_set1_ps(60.0f);
		for (u32 g = 0; g < (s.n + 3) / 4; g++)
		{
			const u32 n = s.top + kNormals + 3 * g, to = s.out + 2 + 12 * g;
			const __m128 f = Max0(MinP(Dot(Q(mem, n), lx, Q(mem, n + 1), ly, Q(mem, n + 2), lz), 1.0f));
			const __m128 c = Ftoi0(_mm_add_ps(b, _mm_mul_ps(a, f)));
			PXYZ(mem, to, All<0>(c));
			PXYZ(mem, to + 3, All<1>(c));
			PXYZ(mem, to + 6, All<2>(c));
			PXYZ(mem, to + 9, All<3>(c));
		}
	}

	// 0x1ac0: one colour for all.
	FORJA_HOT void Flat(Strip& s)
	{
		const __m128 c = Ftoi0(_mm_blend_ps(Q(s.mem, 874), _mm_set1_ps(128.0f), 8));
		for (u32 i = 0; i < (s.n + 3) / 4 * 4; i++)
			P(s.mem, s.out + 2 + 3 * i, c);
	}

	// Four colours, in lanes, to four vertices.
	FORJA_HOT void Colours(u8* mem, u32 to, __m128 r, __m128 g, __m128 b, __m128 a)
	{
		const __m128 rg0 = _mm_unpacklo_ps(r, g), rg1 = _mm_unpackhi_ps(r, g), ba0 = _mm_unpacklo_ps(b, a), ba1 = _mm_unpackhi_ps(b, a);
		P(mem, to, _mm_movelh_ps(rg0, ba0));
		P(mem, to + 3, _mm_movehl_ps(ba0, rg0));
		P(mem, to + 6, _mm_movelh_ps(rg1, ba1));
		P(mem, to + 9, _mm_movehl_ps(ba1, rg1));
	}

	// 0x1b78: the paint: three lights, by a colour that goes with how much the vertex faces the eye.
	void Paint(Strip& s)
	{
		u8* const mem = s.mem;
		const __m128 c0 = Q(mem, 871), c1 = Q(mem, 872), c2 = Q(mem, 873), l0 = Q(mem, 875), l1 = Q(mem, 876), l2 = Q(mem, 877);
		const __m128 a = Q(mem, 853), b = Q(mem, 854);
		// Its vf20-vf23, put away there.
		P(mem, 915, Q(mem, 746));
		P(mem, 916, Q(mem, s.top + kColour + 4 + 4 * s.calls));
		P(mem, 917, _mm_set1_ps(1.0f));
		P(mem, 918, Q(mem, s.top + 1));
		const __m128 k = _mm_set1_ps(128.0f);
		for (u32 g = 0; g < (s.n + 3) / 4; g++)
		{
			const u32 n = s.top + kNormals + 3 * g;
			const __m128 x = Q(mem, n), y = Q(mem, n + 1), z = Q(mem, n + 2), f = Q(mem, kFacing + g);
			const __m128 d0 = Max0(Dot(x, All<0>(l0), y, All<0>(l1), z, All<0>(l2))), d1 = Max0(Dot(x, All<1>(l0), y, All<1>(l1), z, All<1>(l2))),
						 d2 = Max0(Dot(x, All<2>(l0), y, All<2>(l1), z, All<2>(l2)));
			const auto end = [&](__m128 v) { return AsF(_mm_cvttps_epi32(_mm_mul_ps(MinP(Max0(v), 0.99000001f), k))); };
			const __m128 r = _mm_mul_ps(_mm_add_ps(All<0>(a), _mm_mul_ps(All<0>(b), f)), Dot(All<0>(c0), d0, All<0>(c1), d1, All<0>(c2), d2));
			const __m128 gr = _mm_mul_ps(_mm_add_ps(All<1>(a), _mm_mul_ps(All<1>(b), f)), Dot(All<1>(c0), d0, All<1>(c1), d1, All<1>(c2), d2));
			const __m128 bl = _mm_mul_ps(_mm_add_ps(All<2>(a), _mm_mul_ps(All<2>(b), f)), Dot(All<2>(c0), d0, All<2>(c1), d1, All<2>(c2), d2));
			const __m128 al = _mm_add_ps(All<3>(a), _mm_mul_ps(All<3>(b), f));
			Colours(mem, s.out + 2 + 12 * g, end(r), end(gr), end(bl), end(al));
		}
		s.w13 = s.w15 = s.w16 = 0; // small integers: as numbers, 0
	}

	// 0x0d00: the colours by one.
	FORJA_HOT void Tint(Strip& s, __m128 by)
	{
		u32 to = s.out + 2;
		for (u32 i = 0; i < s.n + 2; i++, to += 3)
			P(s.mem, to, Ftoi0(_mm_mul_ps(Itof0(Q(s.mem, to)), by)));
	}

	// The next pass's packet: its tag, and the clipper's. from: the packet before.
	FORJA_HOT u32 NextPacket(Strip& s, u32 tag)
	{
		const __m128 count = AsF(_mm_cvtsi32_si128(static_cast<int>(0xffff8000u | s.n)));
		const u32 from = s.out;
		s.out = kPacket - s.out;
		P(s.mem, s.out, _mm_blend_ps(Q(s.mem, tag), count, 1));
		P(s.mem, 630, _mm_blend_ps(Q(s.mem, tag + 1), count, 1));
		return from;
	}

	// 0x1e10: the shine of the first light, on its own.
	void Highlight(Strip& s)
	{
		u8* const mem = s.mem;
		const __m128 c = Q(mem, 871), l0 = All<0>(Q(mem, 875)), l1 = All<0>(Q(mem, 876)), l2 = All<0>(Q(mem, 877));
		const __m128 a = Q(mem, 855), b = Q(mem, 856), pa = All<3>(a), pb = All<3>(b);
		const u32 from = NextPacket(s, 623);
		const __m128 k = _mm_set1_ps(255.0f);
		const auto end = [&](__m128 v) { return AsF(_mm_cvttps_epi32(_mm_mul_ps(MinP(Max0(v), 1.0f), k))); };
		__m128 alpha = end(AsF(_mm_setr_epi32(static_cast<int>(s.w13), 0, static_cast<int>(s.w15), static_cast<int>(s.w16))));
		for (u32 g = 0; g < (s.n + 3) / 4; g++)
		{
			const u32 n = kReflected + 3 * g, src = from + 1 + 12 * g, dst = s.out + 1 + 12 * g;
			const __m128 d = Power(Max0(Dot(Q(mem, n), l0, Q(mem, n + 1), l1, Q(mem, n + 2), l2)), pa, pb), f = Power(Q(mem, kFacing + g), pa, pb);
			for (u32 v = 0; v < 12; v += 3)
			{
				P(mem, dst + v, Q(mem, src + v));
				P(mem, dst + v + 2, Q(mem, src + v + 2));
			}
			const __m128 r = _mm_mul_ps(_mm_add_ps(All<0>(a), _mm_mul_ps(All<0>(b), f)), _mm_mul_ps(All<0>(c), d));
			const __m128 gr = _mm_mul_ps(_mm_add_ps(All<1>(a), _mm_mul_ps(All<1>(b), f)), _mm_mul_ps(All<1>(c), d));
			const __m128 bl = _mm_mul_ps(_mm_add_ps(All<2>(a), _mm_mul_ps(All<2>(b), f)), _mm_mul_ps(All<2>(c), d));
			Colours(mem, dst + 1, end(r), end(gr), end(bl), alpha);
			alpha = _mm_setzero_ps();
		}
		s.w13 = s.w15 = s.w16 = 0;
	}

	// 0x21b0: what the paint reflects: a texture, by the way the vertex reflects the eye.
	void Mirror(Strip& s)
	{
		u8* const mem = s.mem;
		const u32 from = NextPacket(s, 621);
		const __m128 r = Q(mem, 629), ra = All<0>(r), rb = All<1>(r), a = Q(mem, 857), b = Q(mem, 858), pa = All<3>(a), pb = All<3>(b);
		const __m128 zero = _mm_setzero_ps(), half = _mm_set1_ps(0.5f), one = _mm_set1_ps(1.0f), k = _mm_set1_ps(128.0f);
		const auto row = [&](u32 q) { const __m128 m = Q(mem, q); return _mm_blend_ps(_mm_sub_ps(zero, m), m, 2); };
		const __m128 m0 = row(885), m1 = row(886), m2 = row(887);
		for (u32 g = 0; g < (s.n + 3) / 4; g++)
		{
			const u32 src = from + 1 + 12 * g, dst = s.out + 1 + 12 * g;
			const __m128 x = Q(mem, kReflected + 3 * g), y = Q(mem, kReflected + 3 * g + 1), z = Q(mem, kReflected + 3 * g + 2);
			const __m128 X = Dot(All<0>(m0), x, All<0>(m1), y, All<0>(m2), z), Y = Dot(All<1>(m0), x, All<1>(m1), y, All<1>(m2), z),
						 Z = _mm_add_ps(Dot(All<2>(m0), x, All<2>(m1), y, All<2>(m2), z), one);
			const __m128 xx = _mm_mul_ps(X, X), yy = _mm_mul_ps(Y, Y), zz = _mm_mul_ps(Z, Z);
			// Each of the four adds them in another order.
			const __m128 f0 = _mm_blend_ps(xx, zz, 12), f1 = _mm_blend_ps(yy, xx, 4), f2 = _mm_blend_ps(_mm_blend_ps(zz, yy, 4), xx, 8);
			const __m128 l = Power(_mm_add_ps(_mm_add_ps(f0, f1), f2), ra, rb);
			const __m128 S = _mm_add_ps(half, _mm_mul_ps(_mm_mul_ps(X, l), half)), T = _mm_add_ps(half, _mm_mul_ps(_mm_mul_ps(Y, l), half));
			const __m128 st0 = _mm_unpacklo_ps(S, T), st1 = _mm_unpackhi_ps(S, T);
			const auto tex = [&](u32 v, __m128 st) {
				const __m128 q = Q(mem, src + v);
				P(mem, dst + v, _mm_blend_ps(_mm_mul_ps(st, All<2>(q)), q, 12));
				P(mem, dst + v + 2, Q(mem, src + v + 2));
			};
			tex(0, st0);
			tex(3, _mm_movehl_ps(st0, st0));
			tex(6, st1);
			tex(9, _mm_movehl_ps(st1, st1));
			const __m128 f = MinP(Max0(Power(Q(mem, kFacing + g), pa, pb)), 1.0f);
			const auto end = [&](__m128 v) { return AsF(_mm_cvttps_epi32(_mm_mul_ps(MinP(Max0(v), 1.99f), k))); };
			Colours(mem, dst + 1, end(_mm_add_ps(All<0>(a), _mm_mul_ps(All<0>(b), f))), end(_mm_add_ps(All<1>(a), _mm_mul_ps(All<1>(b), f))),
				end(_mm_add_ps(All<2>(a), _mm_mul_ps(All<2>(b), f))), end(_mm_add_ps(All<3>(a), _mm_mul_ps(All<3>(b), f))));
		}
	}

	// 0x0e60 and 0x0a90: the texture from where the vertex is on the screen, and its colour by a light it reflects.
	void Screen(Strip& s)
	{
		u8* const mem = s.mem;
		const __m128 scale = _mm_set1_ps(0.001953125f), less = _mm_mul_ps(scale, _mm_set1_ps(-524288.0f)), move = _mm_mul_ps(scale, Q(mem, 694));
		u32 to = s.out + 1;
		for (u32 i = 0; i < s.n + 2; i++, to += 3)
			PXYZ(mem, to, _mm_blend_ps(_mm_sub_ps(_mm_add_ps(_mm_mul_ps(Q(mem, to + 2), scale), less), move), _mm_set1_ps(1.0f), 4));
		const __m128 l = Q(mem, 695), h = Q(mem, 692), r = Q(mem, 629), lx = All<0>(l), ly = All<1>(l), lz = All<2>(l), two = _mm_set1_ps(-2.0f);
		const __m128 most = All<2>(Q(mem, 694)), least = _mm_add_ps(_mm_setzero_ps(), All<3>(Q(mem, 694)));
		for (u32 g = 0; g <= s.n / 4; g++)
		{
			const u32 n = s.top + kNormals + 3 * g, at = s.out + 2 + 12 * g;
			__m128 x = Q(mem, n), y = Q(mem, n + 1), z = Q(mem, n + 2);
			const __m128 d = _mm_mul_ps(Dot(x, lx, y, ly, z, lz), two);
			x = _mm_add_ps(_mm_mul_ps(x, d), lx);
			y = _mm_add_ps(_mm_mul_ps(y, d), ly);
			z = _mm_add_ps(_mm_mul_ps(z, d), lz);
			const __m128 e = Power(MaxP(Dot(x, All<0>(h), y, All<1>(h), z, All<2>(h)), 0.11f), All<2>(r), All<3>(r));
			const __m128 c = Ftoi0(MinAny(_mm_add_ps(least, _mm_mul_ps(e, _mm_set1_ps(255.0f))), most));
			PXYZ(mem, at, All<0>(c));
			PXYZ(mem, at + 3, All<1>(c));
			PXYZ(mem, at + 6, All<2>(c));
			PXYZ(mem, at + 9, All<3>(c));
		}
		s.w15 = 0x3f800000;
		s.w16 = LaneU(All<3>(r));
	}

	FORJA_HOT bool End(VURegs& vu, const Strip& s, Run& r)
	{
		vu.VI[13].US[0] = static_cast<u16>(s.out);
		vu.VI[REG_TPC].UL = 0xa90 / 8;
		vu.cycle = s.cycles;
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		r.kick_vi = s.last_kick;
		return true;
	}

	bool RunNfs(VURegs& vu, const Kicker& kick, Run& r)
	{
		u8* const mem = vu.Mem;
		Strip s;
		s.mem = mem;
		s.kick = &kick;
		s.top = r.top & 0xffff;
		s.flags = r.itop & 0x3ff;
		s.out = vu.VI[13].US[0];
		s.last_kick = r.kick_vi;
		s.marked = 0;
		s.w13 = s.w15 = s.w16 = 0;
		s.cycles = 83;
		if (s.flags & 1) [[unlikely]]
		{
			r.reason = kPath;
			return false;
		}
		if (vu.VI[14].US[0] != kPacket || (s.out != 0 && s.out != kPacket) || s.top < 2 * kPacket || s.top + kNormals + 24 > 612) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		s.n = LdVI(mem, s.top, 0);
		s.calls = LdVI(mem, s.top, 1);
		const u32 kinds = LdVI(mem, s.top, 2);
		if (s.n < 1 || s.n > 31 || s.calls > 7 || 4 * s.calls + 5 < s.n) [[unlikely]]
		{
			r.reason = kCount;
			return false;
		}
		s.m24 = Reg(vu.VF[24]);
		s.m25 = Reg(vu.VF[25]);
		s.m26 = Reg(vu.VF[26]);
		s.m27 = Reg(vu.VF[27]);

		// 0x0220: the box's eight corners. With all of them out of the same edge there's nothing to draw; with one out of any, triangles may need the
		// clipper.
		const __m128 low = Q(mem, s.top + 2), high = Q(mem, s.top + 3);
		{
			const __m128 m0 = Reg(vu.VF[28]), m1 = Reg(vu.VF[29]), m2 = Reg(vu.VF[30]), m3 = Reg(vu.VF[31]), size = _mm_sub_ps(high, low);
			const auto edge = [&](__m128 v) { return _mm_add_ps(_mm_mul_ps(s.m26, v), _mm_mul_ps(s.m27, All<3>(v))); };
			const __m128 c = edge(_mm_add_ps(Dot(m0, All<0>(low), m1, All<1>(low), m2, All<2>(low)), _mm_mul_ps(m3, _mm_set1_ps(1.0f))));
			const __m128 e0 = edge(_mm_mul_ps(m0, All<0>(size))), e1 = edge(_mm_mul_ps(m1, All<1>(size))), e2 = edge(_mm_mul_ps(m2, All<2>(size)));
			const __m128 zero = _mm_setzero_ps();
			__m128 a[4], b[4];
			const auto corners = [&](int l, __m128 cl, __m128 l0, __m128 l1, __m128 l2) {
				a[l] = _mm_add_ps(_mm_add_ps(cl, _mm_blend_ps(l0, zero, 5)), _mm_blend_ps(l1, zero, 3));
				b[l] = _mm_add_ps(a[l], l2);
			};
			corners(0, All<0>(c), All<0>(e0), All<0>(e1), All<0>(e2));
			corners(1, All<1>(c), All<1>(e0), All<1>(e1), All<1>(e2));
			corners(2, All<2>(c), All<2>(e0), All<2>(e1), All<2>(e2));
			corners(3, All<3>(c), All<3>(e0), All<3>(e1), All<3>(e2));
			const __m128i wa = AsI(_mm_and_ps(a[3], Bits(k_abs))), wb = AsI(_mm_and_ps(b[3], Bits(k_abs)));
			__m128i any = _mm_setzero_si128(), all = _mm_setzero_si128();
			for (int l = 0; l < 3; l++)
			{
				const __m128 sign = Bits(k_sign);
				const __m128i pa = _mm_cmpgt_epi32(AsI(a[l]), wa), pb = _mm_cmpgt_epi32(AsI(b[l]), wb);
				const __m128i na = _mm_cmpgt_epi32(AsI(_mm_xor_ps(a[l], sign)), wa), nb = _mm_cmpgt_epi32(AsI(_mm_xor_ps(b[l], sign)), wb);
				const __m128i p = _mm_and_si128(pa, pb), n = _mm_and_si128(na, nb);
				any = _mm_or_si128(any, _mm_or_si128(_mm_or_si128(pa, pb), _mm_or_si128(na, nb)));
				// All four lanes: with the two halves together.
				all = _mm_or_si128(all, _mm_and_si128(_mm_and_si128(p, _mm_shuffle_epi32(p, 0x4e)), _mm_shuffle_epi32(_mm_and_si128(p, _mm_shuffle_epi32(p, 0x4e)), 0xb1)));
				all = _mm_or_si128(all, _mm_and_si128(_mm_and_si128(n, _mm_shuffle_epi32(n, 0x4e)), _mm_shuffle_epi32(_mm_and_si128(n, _mm_shuffle_epi32(n, 0x4e)), 0xb1)));
			}
			if (_mm_movemask_epi8(any))
			{
				if (_mm_movemask_epi8(all))
					return End(vu, s, r);
				s.flags |= kClip;
				s.cycles += 80;
			}
		}
		// 0x0440: a strip that looks away, by its cone.
		if (s.flags & 4)
		{
			if (LdVI(mem, s.top + 4, 3) && (s.flags & 0x100) && LdVI(mem, 748, 1) != 1)
			{
				s.cycles += 41;
				const __m128 t0 = Q(mem, 612), t1 = Q(mem, 613), t2 = Q(mem, 614), mid = _mm_mul_ps(_mm_add_ps(high, low), _mm_set1_ps(0.5f));
				__m128 v = _mm_sub_ps(_mm_add_ps(Dot(t0, All<0>(mid), t1, All<1>(mid), t2, All<2>(mid)), _mm_mul_ps(Q(mem, 615), _mm_set1_ps(1.0f))), Q(mem, 693));
				const float length = _mm_cvtss_f32(_mm_sqrt_ss(_mm_dp_ps(v, v, 0x71)));
				v = _mm_mul_ps(v, _mm_set1_ps(length == 0.0f ? _mm_cvtss_f32(Bits(k_max)) : 1.0f / length));
				const __m128 cone = Q(mem, s.top + 4), p = _mm_mul_ps(v, Dot(t0, All<0>(cone), t1, All<1>(cone), t2, All<2>(cone)));
				if (_mm_movemask_ps(_mm_set_ss(((Lane<0>(p) + Lane<1>(p)) + Lane<2>(p)) - Lane<3>(cone))) & 1)
					return End(vu, s, r);
			}
		}
		if (kinds & 4)
		{
			s.cycles += 47 + 13 * (s.n / 4);
			Positions(s, (kinds & 0x10) ? AsFloat(0x3951b717) : 0.00390625f);
		}
		else if (kinds & 1)
		{
			s.cycles += 11 * (s.n / 4);
			Texture(s);
		}
		if (s.flags & 0x1d8)
		{
			s.cycles += 105 + 31 * ((s.n + 3) / 4);
			Reflections(s);
		}
		P(mem, 915, s.m24);
		s.cycles += 176 + 46 * s.calls;
		Transform(s, vu);
		if (s.flags & 8)
		{
			s.cycles += 28 + 26 * ((s.n + 3) / 4);
			Shine(s);
		}
		if (s.flags & 0x20)
		{
			s.cycles += 25 + 7 * ((s.n + 3) / 4);
			Flat(s);
		}
		if (s.flags & 0x80)
		{
			s.cycles += 36 + 151 * ((s.n + 3) / 4); // and the pass of its shine
			Paint(s);
		}
		if (s.flags & kClip)
			Marked(s);
		if (s.flags & 2)
		{
			s.cycles += 71 + 21 * s.n;
			Tint(s, (s.flags & 0x200) ? _mm_setr_ps(1.0f, 1.0f, 1.0f, 2.0f) : Q(mem, 640));
		}
		StoreLane(mem, 741, 1, U(mem, s.top + 1, 1));
		s.Kick(0x2e3);
		Send(s, 0x113);
		if (s.flags & 0x40)
		{
			s.cycles += 57 + 23 * s.n;
			s.flags += kFromScreen;
			s.Kick(0x2ff);
			Screen(s);
			Send(s, 0x124);
			s.Kick(0x282);
		}
		if (s.flags & 0x80)
		{
			Highlight(s);
			s.Kick(0x2f7);
			Send(s, 0x134);
		}
		if (s.flags & 0x100)
		{
			s.cycles += 59 + 109 * ((s.n + 3) / 4);
			Mirror(s);
			const bool other = s.flags & 0x200;
			s.Kick(other ? 0x307 : 0x2f7);
			Send(s, other ? 0x148 : 0x150);
		}
		return End(vu, s, r);
	}

	// What the game runs between the strips: nothing (0x0020: the vertices' buffers take turns), an object's matrices (0x0030, 0x0048, 0x0060 and
	// 0x0078: two of its own and two of the view's) and the two packets that close a list (0x0090).
	FORJA_HOT bool Short(VURegs& vu, u32 last, u32 cycles)
	{
		vu.VI[REG_TPC].UL = (last + 16) / 8;
		vu.cycle = cycles;
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		return true;
	}
	bool RunNothing(VURegs& vu, const Kicker&, Run&) { return Short(vu, 0x20, 2); }
	template <u32 Object, u32 View>
	bool RunMatrices(VURegs& vu, const Kicker&, Run&)
	{
		u8* const mem = vu.Mem;
		const __m128 m0 = Q(mem, View), m1 = Q(mem, View + 1), m2 = Q(mem, View + 2), m3 = Q(mem, View + 3), a = Q(mem, View + 4), b = Q(mem, View + 5);
		for (u32 i = 0; i < 4; i++)
		{
			const __m128 v = Q(mem, Object + i);
			const __m128 p = AddO(MulO(m3, All<3>(v)), AddO(AddO(MulO(m0, All<0>(v)), MulO(m1, All<1>(v))), MulO(m2, All<2>(v))));
			SetReg(vu.VF[28 + i], AddO(MulO(b, All<3>(p)), MulO(a, p)));
			P(mem, 612 + i, v);
		}
		for (u32 i = 0; i < 4; i++)
			SetReg(vu.VF[24 + i], Q(mem, View + 4 + i));
		P(mem, 694, Q(mem, View + 16));
		P(mem, 693, Q(mem, View + 17));
		P(mem, 695, Q(mem, View + 18));
		return Short(vu, 0x198, 36);
	}
	bool RunClose(VURegs& vu, const Kicker& kick, Run& r)
	{
		kick(0x282);
		kick(0x2e3);
		r.kick_vi = 0x2e3;
		return Short(vu, 0x1c8, 10);
	}

	// The first 64 bytes on their own, first: many games have a program at 0x0000, and those are ruled out with them.
	const Chunk k_nfs[] = {{0x0000, 0x40, 0x686d5746e370c04cull}, {0x0000, 0x39f8, 0x526c411442c88ac5ull}};
	const Program k_programas[] = {
		{0x0000, "nfs", k_nfs, 2, true, RunNfs, {}, true, 0xff000000u, 0x6000, true},
		{0x0020, "nfs 0020", k_nfs, 2, false, RunNothing, {}, true, 0xff000000u, 0x6000, true},
		{0x0030, "nfs 0030", k_nfs, 2, true, RunMatrices<0x34d, 0x317>, {}, true, 0xff000000u, 0x6000, true},
		{0x0048, "nfs 0048", k_nfs, 2, true, RunMatrices<0x351, 0x317>, {}, true, 0xff000000u, 0x6000, true},
		{0x0060, "nfs 0060", k_nfs, 2, true, RunMatrices<0x34d, 0x332>, {}, true, 0xff000000u, 0x6000, true},
		{0x0078, "nfs 0078", k_nfs, 2, true, RunMatrices<0x351, 0x332>, {}, true, 0xff000000u, 0x6000, true},
		{0x0090, "nfs 0090", k_nfs, 2, false, RunClose, {}, true, 0xff000000u, 0x6000, true},
	};
} // namespace

const ForjaShadow::Program* ForjaShadow::ProgramsC(u32& count)
{
	count = 7;
	return k_programas;
}
