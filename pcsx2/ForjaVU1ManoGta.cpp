// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 481 in the app, "VU1 a mano", group D: the program Grand Theft Auto: San Andreas draws the city with (its 10 KB upload takes two thirds of
// the VU1's time when driving; the game has some thirty more, for people, cars, water...). Known by its microcode's hash.
//
// A run is one strip of up to 80 vertices, one after another: position, texture coordinates and colour from integers (each colour channel has
// the day's in the low byte and the night's in the high one, mixed by the hour), the triangles that look away, and the packet. The game
// says beforehand, in two bits of its memory, if a strip may cross the screen's edges (one of every four), and those go through a clipper,
// triangle by triangle. 0x0000 is an object's first strip (it takes the matrix) and 0x25e8 each
// of the next ones.
//
// As in ForjaVU1ManoNfs.cpp: every operation in the program's order, so the results are the same to the bit. All of the memory is left as
// microVU does, and of the registers the ones that this upload's programs read before they write them (vf2, vf28-vf31, vi12-vi15). The others
// the PS2's program leaves full of the last vertices, so nothing of the game's can count on them after it.

#include "ForjaVU1ManoShadowComun.h"

namespace
{
	using namespace ForjaShadow;

	constexpr u32 kInputEnd = 0x1e6, kFirst = 0x1e6, kSecond = 0x2da, kTables = 974; // qwords: the two input buffers end; the two packets; the game's numbers
	constexpr u32 kSecondClip = 0x289; // the second packet of the strips that go through the clipper, which needs the room after it
	// The program's own addresses, / 8: the strips that don't need the clipper, the ones that do; where 0x25e8 goes on.
	constexpr u32 kDraw = 0x16c, kClip = 0x1fd, kAgain = 0x28;
	constexpr u32 kMost = 81; // vertices of a strip: what fits in each half of the input

	FORJA_HOT __m128 Q(const u8* mem, u32 qw) { return _mm_load_ps(reinterpret_cast<const float*>(mem + qw * 16)); }
	FORJA_HOT void P(u8* mem, u32 qw, __m128 v) { _mm_store_ps(reinterpret_cast<float*>(mem + qw * 16), v); }

	struct Matrix
	{
		__m128 m0, m1, m2, m3, centre; // vf28-vf31, and vf2
	};

	// 0x0000: the matrix, moved half a step and scaled to the packet's units.
	FORJA_HOT Matrix Setup(const u8* mem)
	{
		const __m128 half = _mm_set1_ps(0.5f), zero = _mm_setzero_ps(), scale = Q(mem, 1015);
		const auto column = [&](u32 qw) {
			const __m128 v = Q(mem, qw), w = MulO(All<3>(v), half);
			return _mm_blend_ps(_mm_blend_ps(v, MulO(_mm_sub_ps(v, w), scale), 3), zero, 4);
		};
		Matrix m;
		m.m0 = column(1008);
		m.m1 = column(1009);
		m.m2 = column(1010);
		const __m128 v = Q(mem, 1011), one = _mm_set1_ps(1.0f);
		const __m128 xy = _mm_sub_ps(v, MulO(All<3>(v), half));
		m.m3 = _mm_blend_ps(MulO(_mm_blend_ps(xy, _mm_add_ps(zero, one), 4), scale), v, 8);
		const __m128 c = Q(mem, 1016);
		m.centre = _mm_blend_ps(_mm_blend_ps(c, _mm_add_ps(c, Q(mem, 1017)), 3), zero, 8);
		return m;
	}

	FORJA_HOT void Turn(__m128& a, __m128& b, __m128& c, __m128& d)
	{
		const __m128 t0 = _mm_unpacklo_ps(a, b), t1 = _mm_unpackhi_ps(a, b), t2 = _mm_unpacklo_ps(c, d), t3 = _mm_unpackhi_ps(c, d);
		a = _mm_movelh_ps(t0, t2);
		b = _mm_movehl_ps(t2, t0);
		c = _mm_movelh_ps(t1, t3);
		d = _mm_movehl_ps(t3, t1);
	}

	FORJA_HOT float Lane0(__m128 v) { return _mm_cvtss_f32(v); }
	template <int L>
	FORJA_HOT float Lane(__m128 v)
	{
		return _mm_cvtss_f32(_mm_shuffle_ps(v, v, L));
	}
	FORJA_HOT float Inverse(float den) // DIV Q, vf0.w, den
	{
		return Lane0(DivOne(_mm_set1_ps(1.0f), _mm_set1_ps(den)));
	}
	FORJA_HOT __m128 XYW(__m128 v, __m128 old) { return _mm_blend_ps(v, old, 4); }

	// The strips that may cross the screen's edges, 0x0fe8: each triangle to draw goes to a list of corners (the point and its weight in each of
	// the three vertices), which is cut by the planes it crosses, one after another in the memory; what is left goes to a second list at 0x32c as a
	// strip, and from there to the packet. When that list is full the packet is sent and the strip goes on in the other one.
	struct Clipper
	{
		u8* mem;
		__m128 m0, m1, m2, m3, centre;
		__m128 depth; // vf31 as it is, for its z
		__m128 to_edge; // vf24: what x, y and w are multiplied by to compare them with w
		float kx, ky, near_w, far_w; // vf26.x and .y; vf27.x and .y; vf27.w; vf26.w
		float edge_z; // vf26.z
		u32 flag; // the clip flag
		u32 li, le, lo; // vi3, vi4 and vi8: the list being read, its end and the one being written
		__m128 prev, cur, prev_a; // vf16, vf18 and vf17
		u32 cycles; // the PS2's, by the parts it goes through: about 1 % from microVU's (they only count for the EE's cycle skipping)

		FORJA_HOT __m128 Point(u32 at) const
		{
			const __m128 v = Ld(mem, at);
			const __m128 a = XYW(AddO(m3, MulO(m0, All<0>(v))), m3), b = XYW(AddO(a, MulO(m1, All<1>(v))), a);
			return AddO(MulO(m2, All<2>(v)), b);
		}
		FORJA_HOT __m128 Edge(__m128 p) const // x and y by theirs, z from w
		{
			const __m128 v = MulO(_mm_shuffle_ps(p, p, 0xf4), to_edge); // x y w w
			return _mm_blend_ps(v, AddO(v, _mm_set1_ps(edge_z)), 4);
		}
		FORJA_HOT void Push(u32 bits) { flag = (flag << 6 | bits) & 0xffffff; }
		FORJA_HOT bool Any(u32 mask) const { return (flag & mask) != 0; }
		FORJA_HOT bool AllOut(u32 mask) const { return (flag | mask) == 0xffffff; }

		// 0x1130: the points behind the near plane.
		FORJA_HOT bool Near()
		{
			const __m128 zero = _mm_setzero_ps();
			Push(0);
			le = lo;
			float d0 = Lane<3>(prev), d1 = Lane<3>(cur), den = d1 - d0;
			do
			{
				cycles += 14;
				const float a = d0 - near_w, b = d1 - near_w;
				const __m128 next = Ld(mem, li + 2), cur_a = Ld(mem, li + 1), was = prev;
				li += 2;
				const u32 out = static_cast<u32>(_mm_movemask_ps(_mm_setr_ps(a, b, 0.0f, 0.0f)));
				prev = cur;
				if (out != 3)
				{
					if (out != 0)
					{
						cycles += 10;
						const __m128 q = _mm_set1_ps(Inverse(den)), va = _mm_set1_ps(a), vb = _mm_set1_ps(b);
						const __m128 p = _mm_sub_ps(MulO(was, vb), MulO(cur, va));
						const __m128 x = _mm_blend_ps(MulO(p, q), p, 4), w = MulO(_mm_sub_ps(MulO(prev_a, vb), MulO(cur_a, va)), q);
						St(mem, lo, x);
						St(mem, lo + 1, w);
						lo += 2;
						Push(ClipBits(_mm_blend_ps(MulO(x, to_edge), _mm_set1_ps(0.0f - near_w), 4), All<3>(x)));
					}
					if (!(out & 2))
					{
						St(mem, lo, cur);
						St(mem, lo + 1, cur_a);
						lo += 2;
						Push(ClipBits(Edge(cur), All<3>(cur)));
					}
				}
				d0 = d1;
				d1 = Lane<3>(next);
				den = d1 - Lane<3>(prev);
				cur = _mm_add_ps(next, zero);
				prev_a = cur_a;
			} while (li != le);
			prev = Ld(mem, lo - 2);
			return lo != le;
		}

		// The others: 1 the far one, 2 and 3 y's, 4 and 5 x's.
		template <int Plane>
		FORJA_HOT float Distance(__m128 v) const
		{
			const float w = 0.0f + Lane<3>(v);
			switch (Plane)
			{
				case 1: return 0.0f - Lane<3>(v);
				case 2: return ky * Lane<1>(v) + w;
				case 3: return w - ky * Lane<1>(v);
				case 4: return kx * Lane<0>(v) + w;
				default: return w - kx * Lane<0>(v);
			}
		}
		template <int Plane>
		FORJA_HOT bool Cut()
		{
			const __m128 zero = _mm_setzero_ps();
			prev_a = Ld(mem, lo - 1);
			le = lo;
			float d0 = Distance<Plane>(prev), d1 = Distance<Plane>(cur), den = d1 - d0;
			do
			{
				cycles += 12;
				const float a = d0 + (Plane == 1 ? far_w : 0.0f), b = d1 + (Plane == 1 ? far_w : 0.0f);
				const __m128 next = Ld(mem, li + 2), cur_a = Ld(mem, li + 1), was = _mm_add_ps(prev, zero);
				li += 2;
				prev = _mm_add_ps(cur, zero);
				const u32 out = static_cast<u32>(_mm_movemask_ps(_mm_setr_ps(a, b, 0.0f, 0.0f)));
				St(mem, lo, was);
				if (Plane != 1 || out != 3)
					St(mem, lo + 1, prev_a);
				if (out != 3)
				{
					if (out == 0)
						lo += 2;
					else
					{
						cycles += 8;
						const __m128 q = _mm_set1_ps(Inverse(den)), va = _mm_set1_ps(a), vb = _mm_set1_ps(b);
						if (out == 2)
							lo += 2;
						St(mem, lo, MulO(_mm_sub_ps(MulO(was, vb), MulO(prev, va)), q));
						St(mem, lo + 1, MulO(_mm_sub_ps(MulO(prev_a, vb), MulO(cur_a, va)), q));
						lo += 2;
					}
				}
				d0 = 0.0f + d1;
				d1 = Distance<Plane>(next);
				den = d1 - d0;
				cur = _mm_add_ps(next, zero);
				prev_a = cur_a;
			} while (li != le);
			prev = Ld(mem, lo - 2);
			return lo != le;
		}

		// A triangle that crosses some plane. False: nothing of it is left.
		__attribute__((noinline)) bool Triangle()
		{
			if (AllOut(0x7df7df))
				return false;
			if (Any(0x820820))
			{
				prev_a = Ld(mem, lo - 1);
				if (!Near())
					return false;
			}
			cycles += 8;
			if (!Any(0x7df7df))
				return lo != le;
			if (AllOut(0xbefbef) || (Any(0x410410) && !Cut<1>()))
				return false;
			cycles += 8;
			if (!Any(0x3cf3cf))
				return lo != le;
			if (AllOut(0xdf7df7) || (Any(0x208208) && !Cut<2>()))
				return false;
			cycles += 8;
			if (!Any(0x1c71c7))
				return lo != le;
			if (AllOut(0xefbefb) || (Any(0x104104) && !Cut<3>()))
				return false;
			cycles += 8;
			if (!Any(0x0c30c3))
				return lo != le;
			if (AllOut(0xf7df7d) || (Any(0x082082) && !Cut<4>()))
				return false;
			cycles += 8;
			if (!Any(0x041041))
				return lo != le;
			if (AllOut(0xfbefbe) || !Cut<5>())
				return false;
			return lo != le;
		}

		// 0x1700: what is left of it (le to lo), from both ends to the middle, as a strip. at: its last vertex; to and count: the second list's.
		__attribute__((noinline)) void Fan(u32 at, u32& to, u32& count)
		{
			const __m128 t0 = Ld(mem, at - 5), t1 = Ld(mem, at - 2), t2 = Ld(mem, at + 1), c0 = Ld(mem, at - 4), c1 = Ld(mem, at - 1), c2 = Ld(mem, at + 2);
			const __m128 kill = _mm_set1_ps(2048.0f), last = Ld(mem, at);
			const auto mix = [](__m128 a, __m128 b, __m128 c, __m128 w) { return AddO(MulO(c, All<3>(w)), AddO(MulO(a, All<1>(w)), MulO(b, All<2>(w)))); };
			const auto texture = [&](u32 qw, __m128 w) { St(mem, qw, _mm_blend_ps(_mm_blend_ps(mix(t0, t1, t2, w), last, 8), Ld(mem, qw), 4)); };
			cycles += 2;
			__m128 p = _mm_blend_ps(Ld(mem, le), depth, 4), w = Ld(mem, le + 1);
			le += 2;
			St(mem, to, p);
			__m128 back_w = Ld(mem, --lo), back = _mm_blend_ps(Ld(mem, --lo), depth, 4);
			St(mem, to + 1, _mm_blend_ps(Ld(mem, to + 1), kill, 8));
			to += 3;
			for (;;)
			{
				cycles += 5;
				s32 left = static_cast<s32>(lo) - static_cast<s32>(le);
				St(mem, to, p);
				texture(to + 1, w);
				St(mem, to + 2, mix(c0, c1, c2, w));
				p = _mm_blend_ps(Ld(mem, le), depth, 4);
				w = Ld(mem, le + 1);
				le += 2;
				to += 3;
				count++;
				if (left < 0)
					break;
				cycles += 7;
				left = static_cast<s32>(lo) - static_cast<s32>(le);
				St(mem, to, back);
				texture(to + 1, back_w);
				St(mem, to + 2, mix(c0, c1, c2, back_w));
				back_w = Ld(mem, --lo);
				back = _mm_blend_ps(Ld(mem, --lo), depth, 4);
				to += 3;
				count++;
				if (left < 0)
					break;
			}
			count++;
		}

		// 0x25f8: the second list to the packet.
		FORJA_HOT void Packet(u32 out, u32 end, u32 count)
		{
			const __m128 numbers = Ld(mem, 1014), nz = All<2>(numbers), least = All<3>(centre), one = _mm_set1_ps(1.0f), most = _mm_set1_ps(255.0f);
			const __m128 zero = _mm_setzero_ps(), move = _mm_add_ps(centre, zero), less = _mm_sub_ps(All<3>(move), MulO(All<3>(numbers), nz));
			St(mem, out, _mm_blend_ps(Ld(mem, 1018), AsF(_mm_cvtsi32_si128(static_cast<int>(0x8000 | count))), 1));
			u32 to = out + 1;
			for (u32 at = 0x32c; at != end; at += 3, to += 3)
			{
				const __m128 p = Ld(mem, at), t = Ld(mem, at + 1), q = DivOne(one, All<3>(p));
				const __m128 fog = MaxAny(MinAny(AddO(MulO(p, nz), less), most), least);
				St(mem, to, _mm_blend_ps(MulO(_mm_blend_ps(t, one, 4), q), Ld(mem, to), 8));
				St(mem, to + 1, Ftoi0(Ld(mem, at + 2)));
				St(mem, to + 2, Ftoi4(_mm_blend_ps(AddO(MulO(p, q), move), AddO(fog, t), 8)));
			}
			cycles += 20 + 17 * count;
		}
	};

	// The strip through the clipper.
	__attribute__((noinline)) void RunClipped(VURegs& vu, const Kicker& kick, Run& r, const Matrix& m, u32 top, u32 n)
	{
		u8* const mem = vu.Mem;
		Clipper c;
		c.mem = mem;
		c.m0 = m.m0;
		c.m1 = m.m1;
		c.m2 = m.m2;
		c.m3 = MulO(m.m3, _mm_set1_ps(1.0f));
		c.depth = m.m3;
		c.centre = m.centre;
		const __m128 far = Ld(mem, 1021), near = Ld(mem, 1022);
		c.kx = Lane<1>(far);
		c.ky = Lane<1>(near);
		c.edge_z = 0.0f + Lane<2>(far);
		c.far_w = Lane<3>(far);
		c.near_w = Lane<3>(near);
		c.to_edge = _mm_blend_ps(near, _mm_set1_ps(c.kx), 1);
		c.cycles = 0;
		const __m128 zero = _mm_setzero_ps(), kill = _mm_set1_ps(2048.0f);
		u32 at = top, end = top + 3 * n;
		for (u32 packets = 0; packets < 64; packets++) // 2 or 3 at most: the end, if the numbers were broken and the strip didn't go on
		{
			const u32 out = vu.VI[14].US[0];
			c.cycles += 10;
			__m128 p0 = c.Point(at), p1 = c.Point(at + 3), p2 = c.Point(at + 6);
			__m128i code = _mm_setr_epi32(static_cast<int>(ClipBits(c.Edge(p0), All<3>(p0))), static_cast<int>(ClipBits(c.Edge(p1), All<3>(p1))), 0, 0);
			u32 b0 = static_cast<u32>(_mm_cvtsi128_si32(code)), b1 = static_cast<u32>(_mm_extract_epi32(code, 1)), b2 = ClipBits(c.Edge(p2), All<3>(p2));
			at += 6;
			St(mem, out + 3, _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f));
			St(mem, out + 5, _mm_setr_ps(0.0f, 1.0f, 0.0f, 0.0f));
			St(mem, out + 1, _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f));
			u32 to = 0x32c, count = 0;
			bool start = true;
			for (;;)
			{
				St(mem, out + 4, p0);
				St(mem, out, p1);
				St(mem, out + 2, p2);
				const __m128 next = c.Point(at + 3);
				c.cycles += 19;
				bool again = true;
				if (LdVI(mem, at, 3) == 0)
				{
					c.flag = b0 << 12 | b1 << 6 | b2;
					if (c.flag == 0) [[likely]]
					{
						c.cycles += 5;
						if (start)
						{
							const __m128 t0 = Ld(mem, at - 5), t1 = Ld(mem, at - 2);
							St(mem, to + 2, Ld(mem, at - 4));
							St(mem, to + 1, _mm_blend_ps(_mm_blend_ps(t0, kill, 8), Ld(mem, to + 1), 4));
							St(mem, to + 5, Ld(mem, at - 1));
							St(mem, to + 4, _mm_blend_ps(_mm_blend_ps(t1, kill, 8), Ld(mem, to + 4), 4));
							St(mem, to + 3, p1);
							St(mem, to, p0);
							to += 6;
							count += 2;
						}
						const __m128 w = _mm_mul_ps(Itof0(Ld(mem, at)), _mm_set1_ps(0.0625f));
						St(mem, to, p2);
						St(mem, to + 2, Ld(mem, at + 2));
						St(mem, to + 1, _mm_blend_ps(_mm_blend_ps(Ld(mem, at + 1), w, 8), Ld(mem, to + 1), 4));
						to += 3;
						count++;
						again = false;
					}
					else
					{
						c.prev = _mm_add_ps(p0, zero);
						c.cur = p1;
						c.li = out;
						c.lo = out + 6;
						c.le = 0;
						if (c.Triangle())
							c.Fan(at, to, count);
					}
				}
				start = again;
				p0 = _mm_add_ps(p1, zero);
				p1 = _mm_add_ps(p2, zero);
				p2 = _mm_add_ps(next, zero);
				b0 = b1;
				b1 = b2;
				b2 = ClipBits(c.Edge(next), All<3>(p2));
				at += 3;
				if (to >= 0x3b0 || at == end)
					break;
			}
			if (count < 3)
				break;
			c.Packet(out, to, count);
			kick(out);
			r.kick_vi = out;
			const u16 first = vu.VI[12].US[0];
			vu.VI[12].US[0] = vu.VI[13].US[0];
			vu.VI[13].US[0] = first;
			vu.VI[14].US[0] = vu.VI[12].US[0];
			if (at == end)
				break;
			at -= 6;
		}
		vu.cycle += c.cycles;
	}

	// 0x0140 and what follows, up to the packet.
	template <bool Setup0>
	bool RunCity(VURegs& vu, const Kicker& kick, Run& r)
	{
		u8* const mem = vu.Mem;
		const u32 top = r.top & 0xffff, n = r.itop & 0x3ff;
		const u32 how = LdVI(mem, 1023, 0);
		// Another way through the program: a list of triangles (4), or others that the game hasn't been seen to use.
		const bool cull = LdVI(mem, 1023, 3) != 0;
		const u32 way = Setup0 ? ((how & 3) == 1 ? kDraw : (how & 14) == 10 ? kClip : 0) : LdVI(mem, 1023, 1);
		const bool clip = way == kClip;
		if ((way != kDraw && !clip) || (cull && (how & 4))) [[unlikely]]
		{
			r.reason = kPath;
			return false;
		}
		if (n < 3 || n > kMost) [[unlikely]]
		{
			r.reason = kCount;
			return false;
		}
		const u32 second = clip ? kSecondClip : kSecond;
		const u32 out = Setup0 ? kFirst : vu.VI[14].US[0], other = Setup0 ? second : vu.VI[13].US[0];
		if (top + 3 * n > kInputEnd || (clip ? (out != kFirst && out != kSecondClip) || (other != kFirst && other != kSecondClip) : out < kInputEnd || out + 1 + 3 * n > kTables) || (!Setup0 && vu.VI[15].US[0] != kAgain)) [[unlikely]]
		{
			r.reason = kPlace;
			return false;
		}
		Matrix m;
		if constexpr (Setup0)
		{
			m = Setup(mem);
			StVI(mem, 1023, 1, static_cast<u16>(way));
			SetReg(vu.VF[28], m.m0);
			SetReg(vu.VF[29], m.m1);
			SetReg(vu.VF[30], m.m2);
			SetReg(vu.VF[31], m.m3);
			SetReg(vu.VF[2], m.centre);
			vu.VI[12].US[0] = kFirst;
			vu.VI[13].US[0] = static_cast<u16>(second);
			vu.VI[14].US[0] = kFirst;
		}
		else
		{
			m.m0 = Reg(vu.VF[28]);
			m.m1 = Reg(vu.VF[29]);
			m.m2 = Reg(vu.VF[30]);
			m.m3 = Reg(vu.VF[31]);
			m.centre = Reg(vu.VF[2]);
		}

		const __m128 one = _mm_set1_ps(1.0f), zero = _mm_setzero_ps();
		const __m128 x0 = All<0>(m.m0), y0 = All<1>(m.m0), z0 = All<2>(m.m0), w0 = All<3>(m.m0), x1 = All<0>(m.m1), y1 = All<1>(m.m1), w1 = All<3>(m.m1);
		const __m128 x2 = All<0>(m.m2), y2 = All<1>(m.m2), z2 = All<2>(m.m2), w2 = All<3>(m.m2), x3 = All<0>(m.m3), y3 = All<1>(m.m3), z3 = All<2>(m.m3), w3 = All<3>(m.m3);
		(void)z0;
		alignas(16) float sx[84], sy[84], sz[84];
		u32 keep = 0; // a triangle to draw
		{
			// The colour: the day's by 1 - k, the night's by k, by the light's colour, and the ambient's.
			const __m128 hour = Q(mem, 974), k = _mm_blend_ps(_mm_add_ps(zero, All<0>(hour)), MulO(one, All<1>(hour)), 8);
			const __m128 ambient = MulO(_mm_blend_ps(MulO(Q(mem, 975), All<0>(Q(mem, 1020))), zero, 8), one), light = Q(mem, 1019);
			const __m128 byte = _mm_set1_ps(0.00390625f), whole = _mm_set1_ps(256.0f), most = _mm_set1_ps(255.0f);
			const __m128 unit = _mm_set1_ps(0.0078125f), texel = _mm_set1_ps(0.000244140625f);
			const __m128 bx = _mm_add_ps(x3, one), by = _mm_add_ps(y3, one);
			__m128 lx = zero, ly = zero, lw = zero; // the points of the four before
			const __m128i high = _mm_set1_epi32(0x8000), low = _mm_set1_epi32(0xffff);
			for (u32 i = 0; i < n; i += 4)
			{
				const u32 at = top + 3 * i, here = n - i < 4 ? n - i : 4;
				for (u32 j = 0; j < here; j++)
				{
					const u32 v = at + 3 * j;
					const __m128 t = Q(mem, v + 1), c = Itof0(Q(mem, v + 2));
					P(mem, v + 1, _mm_blend_ps(t, _mm_mul_ps(Itof0(t), texel), 3));
					const __m128 night = Itof0(Ftoi0(_mm_mul_ps(c, byte))), day = _mm_sub_ps(c, _mm_mul_ps(night, whole));
					const __m128 mix = AddO(MulO(night, k), _mm_sub_ps(_mm_add_ps(day, zero), MulO(day, k)));
					P(mem, v + 2, AsF(_mm_min_epi32(AsI(AddO(MulO(mix, light), ambient)), AsI(most))));
				}
				__m128 a = Q(mem, at), b = here > 1 ? Q(mem, at + 3) : a, c = here > 2 ? Q(mem, at + 6) : a, d = here > 3 ? Q(mem, at + 9) : a;
				Turn(a, b, c, d);
				const __m128 x = _mm_mul_ps(Itof0(a), unit), y = _mm_mul_ps(Itof0(b), unit), z = _mm_mul_ps(Itof0(c), unit);
				_mm_store_ps(sx + i, x);
				_mm_store_ps(sy + i, y);
				_mm_store_ps(sz + i, z);
				if (cull)
				{
					// Each triangle's side: the last two points' cross product by the one before them. The screen's x and y (and a step more) and w.
					const __m128 X = AddO(MulO(x2, z), AddO(AddO(bx, MulO(x0, x)), MulO(x1, y)));
					const __m128 Y = AddO(MulO(y2, z), AddO(AddO(by, MulO(y0, x)), MulO(y1, y)));
					const __m128 W = AddO(MulO(w2, z), AddO(AddO(w3, MulO(w0, x)), MulO(w1, y)));
					const auto back1 = [](__m128 now, __m128 before) { return AsF(_mm_alignr_epi8(AsI(now), AsI(before), 12)); };
					const auto back2 = [](__m128 now, __m128 before) { return _mm_shuffle_ps(before, now, 0x4e); };
					const __m128 X1 = back1(X, lx), Y1 = back1(Y, ly), W1 = back1(W, lw), X2 = back2(X, lx), Y2 = back2(Y, ly), W2 = back2(W, lw);
					// The odd ones the other way round: not the sign changed, for the zeros.
					const auto less = [](__m128 p, __m128 q) { return _mm_sub_ps(_mm_blend_ps(p, q, 10), _mm_blend_ps(q, p, 10)); };
					const __m128 cx = less(_mm_mul_ps(Y, W1), _mm_mul_ps(Y1, W)), cy = less(_mm_mul_ps(W, X1), _mm_mul_ps(W1, X)), cz = less(_mm_mul_ps(X, Y1), _mm_mul_ps(X1, Y));
					const __m128 side = AddO(MulO(one, MulO(cy, Y2)), AddO(MulO(cz, W2), MulO(cx, X2)));
					const __m128i away = _mm_and_si128(_mm_srai_epi32(AsI(side), 31), high);
					__m128i w = _mm_or_si128(_mm_and_si128(AsI(d), low), away);
					u32 which = (1u << here) - 1;
					if (i == 0)
					{
						w = _mm_blend_epi16(w, AsI(d), 0x0f);
						which &= ~3u;
					}
					keep |= ~static_cast<u32>(_mm_movemask_ps(side)) & which;
					d = AsF(w);
					lx = X;
					ly = Y;
					lw = W;
				}
				__m128 p0 = x, p1 = y, p2 = z, p3 = d;
				Turn(p0, p1, p2, p3);
				P(mem, at, p0);
				if (here > 1)
					P(mem, at + 3, p1);
				if (here > 2)
					P(mem, at + 6, p2);
				if (here > 3)
					P(mem, at + 9, p3);
			}
		}
		vu.VI[15].US[0] = kAgain;
		vu.VI[REG_TPC].UL = 0x25e8 / 8;
		vu.cycle = (Setup0 ? 72 : 52) + 17 * n + (cull ? 9 + 15 * n : 0); // the PS2's: within 1 % of microVU's
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		if (cull && !keep)
			return true;
		if (clip)
		{
			RunClipped(vu, kick, r, m, top, n);
			return true;
		}
		vu.cycle += 45 + 15 * n + n / 5;

		// 0x0b60: the packet.
		const __m128 numbers = Q(mem, 1014), nz = All<2>(numbers), nw = All<3>(numbers);
		const __m128 wx = MulO(w0, nz), wy = MulO(w1, nz), wz = MulO(w2, nz), wt = MulO(MulO(w3, nz), one);
		const __m128 near = MulO(nw, nz), far = AddO(near, _mm_set1_ps(255.0f)), off = _mm_sub_ps(near, _mm_set1_ps(2048.5f));
		const __m128 cx = _mm_sub_ps(zero, All<0>(m.centre)), cy = _mm_sub_ps(zero, All<1>(m.centre)), cz = _mm_sub_ps(zero, All<2>(m.centre));
		P(mem, out, _mm_blend_ps(Q(mem, 1018), AsF(_mm_cvtsi32_si128(static_cast<int>(0x8000 | n))), 1));
		for (u32 i = 0; i < n; i += 4)
		{
			const u32 at = top + 3 * i, to = out + 1 + 3 * i, here = n - i < 4 ? n - i : 4;
			const __m128 x = _mm_load_ps(sx + i), y = _mm_load_ps(sy + i), z = _mm_load_ps(sz + i);
			const __m128 X = AddO(MulO(x2, z), AddO(AddO(x3, MulO(x0, x)), MulO(x1, y)));
			const __m128 Y = AddO(MulO(y2, z), AddO(AddO(y3, MulO(y0, x)), MulO(y1, y)));
			const __m128 Z = AddO(MulO(z2, z), z3);
			const __m128 W = AddO(MulO(wz, z), AddO(AddO(wt, MulO(wx, x)), MulO(wy, y)));
			const __m128 none = _mm_cmpeq_ps(W, zero);
			const __m128 q = _mm_blendv_ps(_mm_div_ps(nz, W), _mm_or_ps(_mm_and_ps(_mm_xor_ps(nz, W), Bits(k_sign)), Bits(k_max)), none);
			const __m128 fog = MinAny(MaxAny(W, near), far);
			const auto flag = [&](u32 j) { return static_cast<int>(LdVI(mem, at + 3 * (j < here ? j : 0), 3)); };
			const __m128 drawn = AsF(_mm_cmpeq_epi32(_mm_setr_epi32(flag(0), flag(1), flag(2), flag(3)), _mm_setzero_si128()));
			__m128 a = Ftoi4(_mm_sub_ps(MulO(X, q), cx)), b = Ftoi4(_mm_sub_ps(MulO(Y, q), cy)), c = Ftoi4(_mm_sub_ps(MulO(Z, q), cz));
			__m128 d = Ftoi4(_mm_sub_ps(fog, _mm_blendv_ps(off, near, drawn)));
			Turn(a, b, c, d);
			const __m128 xyz[4] = {a, b, c, d}, qs[4] = {All<0>(q), All<1>(q), All<2>(q), All<3>(q)};
			for (u32 j = 0; j < here; j++)
			{
				const u32 v = at + 3 * j, t = to + 3 * j;
				const __m128 st = MulO(_mm_blend_ps(Q(mem, v + 1), one, 4), qs[j]);
				P(mem, t, _mm_blend_ps(st, Q(mem, t), 8));
				P(mem, t + 1, Ftoi0(Q(mem, v + 2)));
				P(mem, t + 2, xyz[j]);
			}
		}
		const u16 first = vu.VI[12].US[0];
		vu.VI[12].US[0] = static_cast<u16>(other);
		vu.VI[13].US[0] = first;
		vu.VI[14].US[0] = static_cast<u16>(other);
		kick(out);
		r.kick_vi = out;
		return true;
	}

	// The first 0x40 bytes are Bully's too, in another program (485): 0x100, so that it isn't hashed whole at each of its uploads.
	const Chunk k_city[] = {{0x0000, 0x10, 0x7d734520e30f35dbull}, {0x0000, 0x100, 0xf921e20755da259dull}, {0x0000, 0x27c8, 0xc1305d6bf9938d66ull}};
	const Program k_programas[] = {
		{0x0000, "gta 0000", k_city, 3, true, RunCity<true>, {}, true, 0xf0000004u, 0xf000, true},
		{0x25e8, "gta 25e8", k_city, 3, true, RunCity<false>, {}, true, 0xf0000004u, 0xf000, true},
	};
} // namespace

const ForjaShadow::Program* ForjaShadow::ProgramsD(u32& count)
{
	count = 2;
	return k_programas;
}
